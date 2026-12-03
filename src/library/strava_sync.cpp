// Signing in to Strava and syncing from it (the first half of
// crates/library/src/strava.rs): OAuth through the browser with a redirect
// back to a port on this machine, tokens kept readable by the owner only,
// and the sync that lists activities and reads those with clips in detail.

#include "ingest/paths.h"
#include "library/http.h"
#include "library/settings.h"
#include "library/strava.h"

#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QTcpServer>
#include <QTcpSocket>
#include <QThread>
#include <algorithm>
#include <cerrno>
#include <fcntl.h>
#include <unistd.h>

namespace ghostrun::library::strava {

namespace paths = ghostrun::ingest::paths;

namespace {

/// A required text field, as serde reads one.
Result<QString> stringField(const Json &v, const char *name)
{
    const Json *f = v.get(QLatin1StringView(name));
    if (f == nullptr) {
        return fail(QStringLiteral("missing field `%1`").arg(QLatin1StringView(name)));
    }
    auto s = f->string();
    if (!s) {
        return fail(QStringLiteral("invalid type for `%1`: expected a string").arg(QLatin1StringView(name)));
    }
    return *s;
}

Result<std::int64_t> intField(const Json &v, const char *name)
{
    const Json *f = v.get(QLatin1StringView(name));
    if (f == nullptr) {
        return fail(QStringLiteral("missing field `%1`").arg(QLatin1StringView(name)));
    }
    auto n = f->i64();
    if (!n) {
        return fail(QStringLiteral("invalid type for `%1`: expected i64").arg(QLatin1StringView(name)));
    }
    return *n;
}

/// "Strava answered 401: …" or "couldn't reach Strava: …".
Result<Json> answer(const Result<http::Reply> &reply)
{
    if (!reply) {
        return fail(QStringLiteral("couldn't reach Strava: %1").arg(reply.error().message));
    }
    if (!reply->ok()) {
        return fail(QStringLiteral("Strava answered %1: %2")
                .arg(reply->status)
                .arg(QString::fromUtf8(reply->body).left(200)));
    }
    QString why;
    auto json = Json::parse(reply->body, &why);
    if (!json) {
        return fail(QStringLiteral("reading Strava's answer: %1").arg(why));
    }
    return *json;
}

/// What `/oauth/token` hands back: new tokens, and who the athlete is.
struct TokenReply {
    QString accessToken;
    QString refreshToken;
    std::int64_t expiresAt = 0;
    QString athlete;
};

Result<TokenReply> tokenReply(const Json &v)
{
    GR_LET(access, stringField(v, "access_token"));
    GR_LET(refresh, stringField(v, "refresh_token"));
    GR_LET(expires, intField(v, "expires_at"));
    QString athlete;
    if (const Json *a = v.get(QLatin1StringView("athlete")); a != nullptr && a->object() != nullptr) {
        athlete = ((*a)["firstname"].string().value_or(QString()) + QLatin1Char(' ')
            + (*a)["lastname"].string().value_or(QString()))
                      .trimmed();
    }
    return TokenReply {access, refresh, expires, athlete};
}

Result<TokenReply> postToken(const QString &base, const std::vector<std::pair<QString, QString>> &fields)
{
    http::Request req;
    req.url = base + QStringLiteral("/oauth/token");
    req.method = "POST";
    req.body = http::form(fields);
    GR_LET(json, answer(http::send(req)));
    return tokenReply(json);
}

Result<Tokens> exchange(
    const QString &base, const QString &clientId, const QString &clientSecret, const QString &code)
{
    GR_LET(reply,
        postToken(base,
            {{QStringLiteral("client_id"), clientId}, {QStringLiteral("client_secret"), clientSecret},
                {QStringLiteral("code"), code},
                {QStringLiteral("grant_type"), QStringLiteral("authorization_code")}}));
    return Tokens {
        clientId, clientSecret, reply.accessToken, reply.refreshToken, reply.expiresAt, reply.athlete};
}

/// The `code` from the one request Strava's page redirects the browser to.
Result<QString> waitForCode(QTcpServer &server, std::chrono::milliseconds timeout)
{
    QElapsedTimer clock;
    clock.start();
    while (true) {
        bool timedOut = false;
        if (!server.waitForNewConnection(100, &timedOut)) {
            if (!timedOut) {
                return fail(QStringLiteral("listening for Strava's answer: %1").arg(server.errorString()));
            }
            if (clock.durationElapsed() > timeout) {
                return fail(QStringLiteral("no answer from Strava's page within %1 s")
                        .arg(std::chrono::duration_cast<std::chrono::seconds>(timeout).count()));
            }
            continue;
        }
        std::unique_ptr<QTcpSocket> socket(server.nextPendingConnection());
        if (!socket) {
            continue;
        }
        while (!socket->canReadLine() && socket->waitForReadyRead(5000)) { }
        const QString line = QString::fromUtf8(socket->readLine());
        const QString target = line.split(QLatin1Char(' '), Qt::SkipEmptyParts).value(1);
        const QString query
            = target.contains(QLatin1Char('?')) ? target.section(QLatin1Char('?'), 1) : QString();
        auto param = [&](const QString &name) -> std::optional<QString> {
            for (const QString &kv : query.split(QLatin1Char('&'))) {
                if (kv.startsWith(name + QLatin1Char('='))) {
                    return kv.mid(name.size() + 1);
                }
            }
            return std::nullopt;
        };
        auto reply = [&](const QByteArray &text) {
            socket->write(text);
            socket->waitForBytesWritten(2000);
            socket->disconnectFromHost();
            if (socket->state() != QAbstractSocket::UnconnectedState) {
                socket->waitForDisconnected(1000);
            }
        };
        const auto code = param(QStringLiteral("code"));
        const auto error = param(QStringLiteral("error"));
        if (!code && !error) {
            // Something else asking (a favicon): keep waiting.
            reply(QByteArrayLiteral("HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\n\r\n"));
            continue;
        }
        const QByteArray body = code
            ? QByteArrayLiteral("Ghost Run is connected to Strava. You can close this tab.")
            : QByteArrayLiteral("Strava said no, so Ghost Run isn't connected. You can close this tab.");
        reply(
            QByteArrayLiteral("HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=utf-8\r\nContent-Length: ")
            + QByteArray::number(body.size()) + QByteArrayLiteral("\r\nConnection: close\r\n\r\n") + body);
        if (code) {
            return *code;
        }
        return fail(QStringLiteral("Strava said no (%1)").arg(*error));
    }
}

std::optional<Activity> activityFrom(const Json &v)
{
    const auto id = v["id"].i64();
    const auto start = v["start_date_local"].string();
    if (!id || !start) {
        return std::nullopt;
    }
    const auto startLocal = localTime(*start);
    if (!startLocal) {
        return std::nullopt;
    }
    return Activity {*id, v["name"].string().value_or(QString()),
        v["sport_type"].string().value_or(v["type"].string().value_or(QString())), *startLocal,
        v["elapsed_time"].i64().value_or(0), v["distance"].number().value_or(0.0),
        v["total_elevation_gain"].number().value_or(0.0)};
}

/// The first number of "100,1000": the 15-minute figure.
std::optional<std::uint32_t> first(const std::optional<QByteArray> &header)
{
    if (!header) {
        return std::nullopt;
    }
    bool ok = false;
    const uint n = header->split(',').value(0).trimmed().toUInt(&ok);
    return ok ? std::optional<std::uint32_t>(n) : std::nullopt;
}

} // namespace

Result<std::optional<Tokens>> Tokens::load(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        if (!file.exists()) {
            return std::optional<Tokens>();
        }
        return fail(QStringLiteral("reading %1: %2").arg(path, file.errorString()));
    }
    QString why;
    const auto json = Json::parse(file.readAll(), &why);
    if (!json || json->object() == nullptr) {
        return fail(QStringLiteral("reading %1: %2")
                .arg(path, why.isEmpty() ? QStringLiteral("not an object") : why));
    }
    Tokens t;
    GR_LET(id, stringField(*json, "client_id"));
    GR_LET(secret, stringField(*json, "client_secret"));
    GR_LET(access, stringField(*json, "access_token"));
    GR_LET(refresh, stringField(*json, "refresh_token"));
    GR_LET(expires, intField(*json, "expires_at"));
    t.clientId = id;
    t.clientSecret = secret;
    t.accessToken = access;
    t.refreshToken = refresh;
    t.expiresAt = expires;
    if (json->get(QLatin1StringView("athlete")) != nullptr) {
        GR_LET(athlete, stringField(*json, "athlete"));
        t.athlete = athlete;
    }
    return std::optional<Tokens>(std::move(t));
}

Result<void> Tokens::save(const QString &path) const
{
    if (const auto dir = paths::parent(path); dir && !dir->isEmpty() && !QDir().mkpath(*dir)) {
        return fail(QStringLiteral("creating %1").arg(*dir));
    }
    const QString tmp
        = (path.endsWith(QLatin1String(".json")) ? path.chopped(5) : path) + QStringLiteral(".json.partial");
    const Json json(Json::Object {{QStringLiteral("client_id"), clientId},
        {QStringLiteral("client_secret"), clientSecret}, {QStringLiteral("access_token"), accessToken},
        {QStringLiteral("refresh_token"), refreshToken}, {QStringLiteral("expires_at"), Json(expiresAt)},
        {QStringLiteral("athlete"), athlete}});
    const QByteArray bytes = json.pretty();
    // A file left over from before may be readable by others: start afresh.
    QFile::remove(tmp);
    const int fd = ::open(QFile::encodeName(tmp).constData(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) {
        return std::unexpected(context(osError(errno), QStringLiteral("writing %1").arg(tmp)));
    }
    bool ok = ::write(fd, bytes.constData(), static_cast<std::size_t>(bytes.size())) == bytes.size();
    ok = ::fsync(fd) == 0 && ok;
    const int err = errno;
    ::close(fd);
    if (!ok) {
        return std::unexpected(context(osError(err), QStringLiteral("writing %1").arg(tmp)));
    }
    if (::rename(QFile::encodeName(tmp).constData(), QFile::encodeName(path).constData()) != 0) {
        return std::unexpected(context(osError(errno), QStringLiteral("writing %1").arg(path)));
    }
    return {};
}

QString tokensPath()
{
    return paths::join(dataDir(), QStringLiteral("strava.json"));
}

QString authorizeUrl(const QString &base, const QString &clientId, const QString &redirect)
{
    return QStringLiteral("%1/oauth/"
                          "authorize?client_id=%2&redirect_uri=%3&response_type=code&approval_prompt=auto&"
                          "scope=read,activity:read_all")
        .arg(base, http::encode(clientId), http::encode(redirect));
}

Result<Tokens> connect(const QString &base, const QString &clientId, const QString &clientSecret,
    std::chrono::milliseconds timeout, const std::function<void(const QString &url)> &open)
{
    if (clientId.trimmed().isEmpty() || clientSecret.trimmed().isEmpty()) {
        return fail(QStringLiteral("enter your Strava app's client ID and secret first"));
    }
    QTcpServer server;
    if (!server.listen(QHostAddress::LocalHost, 0)) {
        return fail(QStringLiteral("listening for Strava's answer: %1").arg(server.errorString()));
    }
    const QString redirect = QStringLiteral("http://localhost:%1/ghost-run").arg(server.serverPort());
    open(authorizeUrl(base, clientId.trimmed(), redirect));
    GR_LET(code, waitForCode(server, timeout));
    return exchange(base, clientId.trimmed(), clientSecret.trimmed(), code);
}

Result<std::optional<Client>> Client::open(const QString &base, const QString &path)
{
    GR_LET(tokens, Tokens::load(path));
    if (!tokens) {
        return std::optional<Client>();
    }
    Client c;
    c.m_base = base;
    c.m_tokens = std::move(*tokens);
    c.m_path = path;
    return std::optional<Client>(std::move(c));
}

Result<QString> Client::token()
{
    if (m_tokens.expiresAt - 60 > QDateTime::currentSecsSinceEpoch()) {
        return m_tokens.accessToken;
    }
    GR_LET(reply,
        postToken(m_base,
            {{QStringLiteral("client_id"), m_tokens.clientId},
                {QStringLiteral("client_secret"), m_tokens.clientSecret},
                {QStringLiteral("refresh_token"), m_tokens.refreshToken},
                {QStringLiteral("grant_type"), QStringLiteral("refresh_token")}}));
    m_tokens.accessToken = reply.accessToken;
    m_tokens.refreshToken = reply.refreshToken;
    m_tokens.expiresAt = reply.expiresAt;
    GR_TRY(m_tokens.save(m_path));
    return m_tokens.accessToken;
}

Result<Json> Client::get(const QString &path)
{
    GR_LET(token, this->token());
    http::Request req;
    req.url = m_base + QStringLiteral("/api/v3") + path;
    req.headers.emplace_back("Authorization", QByteArrayLiteral("Bearer ") + token.toUtf8());
    auto reply = http::send(req);
    if (reply) {
        // "100,1000" and "12,340": the 15-minute and daily limits and usage.
        const auto limit = first(reply->header("X-RateLimit-Limit"));
        const auto used = first(reply->header("X-RateLimit-Usage"));
        if (limit && used) {
            usage = std::pair {*limit, *used};
        }
    }
    return answer(reply);
}

bool Client::room() const
{
    return !usage || usage->second + 5 < usage->first;
}

Result<void> Client::disconnect()
{
    if (auto token = this->token()) {
        http::Request req;
        req.url = m_base + QStringLiteral("/oauth/deauthorize");
        req.method = "POST";
        req.body = http::form({{QStringLiteral("access_token"), *token}});
        (void)http::send(req);
    }
    QFile file(m_path);
    if (file.exists() && !file.remove()) {
        return fail(QStringLiteral("removing %1: %2").arg(m_path, file.errorString()));
    }
    return {};
}

QString SyncReport::text() const
{
    QStringList parts {QStringLiteral("%1 new %2")
            .arg(newActivities)
            .arg(newActivities == 1 ? QStringLiteral("activity") : QStringLiteral("activities"))};
    if (detailed > 0) {
        parts << QStringLiteral("%1 with clips read in detail").arg(detailed);
    }
    if (waiting > 0) {
        parts << QStringLiteral("%1 more next time (Strava's rate limit)").arg(waiting);
    }
    return QStringLiteral("Strava: %1.").arg(parts.join(QStringLiteral(", ")));
}

Result<SyncReport> sync(Library &library, Client &client, const std::vector<Clip> &clips, std::size_t budget)
{
    SyncReport report;
    GR_LET(known, activities(library));
    // A week back from the newest known, for activities uploaded late.
    std::optional<std::int64_t> after;
    for (const Activity &a : known) {
        const std::int64_t t = a.startLocal.toSecsSinceEpoch() - (std::int64_t {7} * 24 * 60 * 60);
        after = after ? std::max(*after, t) : t;
    }
    for (int page = 1; page <= 50; ++page) {
        QString path = QStringLiteral("/athlete/activities?per_page=100&page=%1").arg(page);
        if (after) {
            path += QStringLiteral("&after=%1").arg(*after);
        }
        GR_LET(listed, client.get(path));
        const Json::Array *list = listed.array();
        if (list == nullptr) {
            return fail(QStringLiteral("Strava's activity list"));
        }
        if (list->empty()) {
            break;
        }
        for (const Json &v : *list) {
            const auto a = activityFrom(v);
            if (!a) {
                continue;
            }
            if (std::ranges::none_of(known, [&](const Activity &k) { return k.id == a->id; })) {
                ++report.newActivities;
            }
            GR_TRY(setActivity(library, *a));
        }
    }
    GR_LET(done, detailed(library));
    GR_LET(all, activities(library));
    std::vector<Activity> wanted;
    for (Activity &a : all) {
        if (std::ranges::find(done, a.id) != done.end()) {
            continue;
        }
        if (std::ranges::any_of(clips, [&](const Clip &c) {
                const auto t = recorded(c);
                return t && a.covers(*t);
            })) {
            wanted.push_back(std::move(a));
        }
    }
    std::ranges::stable_sort(
        wanted, [](const Activity &x, const Activity &y) { return y.startLocal < x.startLocal; });
    for (const Activity &a : wanted) {
        if (report.detailed >= budget || !client.room()) {
            ++report.waiting;
            continue;
        }
        GR_LET(streams,
            client.get(
                QStringLiteral("/activities/%1/streams?keys=time,latlng,velocity_smooth,heartrate,altitude,"
                               "distance&key_by_type=true")
                    .arg(a.id)));
        GR_LET(detail, client.get(QStringLiteral("/activities/%1?include_all_efforts=true").arg(a.id)));
        std::vector<Effort> efforts;
        if (const Json::Array *list = detail["segment_efforts"].array()) {
            efforts.reserve(list->size());
            for (const Json &e : *list) {
                const auto segment = e["segment"]["id"].i64();
                const auto start = e["start_date_local"].string();
                const auto elapsed = e["elapsed_time"].number();
                const auto startLocal = start ? localTime(*start) : std::nullopt;
                if (segment && startLocal && elapsed) {
                    efforts.push_back(Effort {a.id, *segment,
                        e["segment"]["name"].string().value_or(QString()), *startLocal, *elapsed});
                }
            }
        }
        GR_TRY(setDetail(library, a.id, Streams::fromStrava(streams), efforts));
        ++report.detailed;
    }
    return report;
}

} // namespace ghostrun::library::strava
