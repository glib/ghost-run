// Strava sign-in and sync, and updates from GitHub's releases, against
// stand-in servers on this machine (ported from the tests in
// crates/library/src/{strava,update}.rs, decision 0010, step 8).

#include "library/http.h"
#include "library/store.h"
#include "library/strava.h"
#include "library/update.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QTemporaryDir>
#include <QTest>
#include <arpa/inet.h>
#include <functional>
#include <memory>
#include <mutex>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>

using namespace ghostrun;
using namespace ghostrun::library;
using namespace std::chrono_literals;

namespace {

template<class T> T must(Result<T> r, const char *what = "")
{
    if (!r) {
        qFatal("%s: %s", what, qPrintable(r.error().message));
    }
    if constexpr (!std::is_void_v<T>) {
        return std::move(*r);
    }
}

/// Reads until `fd` has sent a whole request: its path and body.
std::pair<QString, QByteArray> readRequest(int fd)
{
    QByteArray in;
    char buf[4096];
    qsizetype end = -1;
    while ((end = in.indexOf("\r\n\r\n")) < 0) {
        const ssize_t n = ::read(fd, buf, sizeof buf);
        if (n <= 0) {
            return {};
        }
        in.append(buf, n);
    }
    const QByteArray head = in.left(end);
    qsizetype length = 0;
    for (const QByteArray &line : head.split('\n')) {
        if (line.toLower().startsWith("content-length:")) {
            length = line.mid(15).trimmed().toLongLong();
        }
    }
    QByteArray body = in.mid(end + 4);
    while (body.size() < length) {
        const ssize_t n = ::read(fd, buf, sizeof buf);
        if (n <= 0) {
            break;
        }
        body.append(buf, n);
    }
    const QString path = QString::fromUtf8(head.split('\n').value(0).split(' ').value(1));
    return {path, body};
}

void writeAll(int fd, const QByteArray &bytes)
{
    qsizetype done = 0;
    while (done < bytes.size()) {
        const ssize_t n
            = ::write(fd, bytes.constData() + done, static_cast<std::size_t>(bytes.size() - done));
        if (n <= 0) {
            return;
        }
        done += n;
    }
}

/// A stand-in server: answers each request from `route` (path and body →
/// status and body) and records the paths asked for.
class Fake {
public:
    using Route = std::function<std::pair<int, QByteArray>(const QString &path, const QByteArray &body)>;

    explicit Fake(Route route)
        : m_route(std::move(route))
    {
        m_fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
        sockaddr_in addr {};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        socklen_t len = sizeof addr;
        if (::bind(m_fd, reinterpret_cast<sockaddr *>(&addr), len) != 0 || ::listen(m_fd, 16) != 0
            || ::getsockname(m_fd, reinterpret_cast<sockaddr *>(&addr), &len) != 0) {
            qFatal("can't listen");
        }
        base = QStringLiteral("http://127.0.0.1:%1").arg(ntohs(addr.sin_port));
        m_thread = std::thread([this] { serve(); });
    }
    ~Fake()
    {
        ::shutdown(m_fd, SHUT_RDWR);
        ::close(m_fd);
        m_thread.join();
    }
    Fake(const Fake &) = delete;
    Fake &operator=(const Fake &) = delete;
    Fake(Fake &&) = delete;
    Fake &operator=(Fake &&) = delete;

    QStringList asked()
    {
        const std::scoped_lock lock(m_mutex);
        return m_asked;
    }
    QList<QByteArray> bodies()
    {
        const std::scoped_lock lock(m_mutex);
        return m_bodies;
    }

    QString base;

private:
    void serve()
    {
        while (true) {
            const int fd = ::accept4(m_fd, nullptr, nullptr, SOCK_CLOEXEC);
            if (fd < 0) {
                return;
            }
            const auto [path, body] = readRequest(fd);
            {
                const std::scoped_lock lock(m_mutex);
                m_asked << path;
                m_bodies << body;
            }
            const auto [status, reply] = m_route(path, body);
            writeAll(fd,
                QByteArrayLiteral("HTTP/1.1 ") + QByteArray::number(status)
                    + QByteArrayLiteral(
                        " X\r\nContent-Type: application/json\r\nX-RateLimit-Limit: 100,1000\r\n"
                        "X-RateLimit-Usage: 10,50\r\nContent-Length: ")
                    + QByteArray::number(reply.size()) + QByteArrayLiteral("\r\nConnection: close\r\n\r\n")
                    + reply);
            ::shutdown(fd, SHUT_WR);
            ::close(fd);
        }
    }

    Route m_route;
    int m_fd = -1;
    std::thread m_thread;
    std::mutex m_mutex;
    QStringList m_asked;
    QList<QByteArray> m_bodies;
};

/// A GET of `path` from a port on this machine, as a browser would ask.
void browse(quint16 port, const QByteArray &path)
{
    const int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        qFatal("no socket");
    }
    sockaddr_in addr {};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(port);
    if (::connect(fd, reinterpret_cast<sockaddr *>(&addr), sizeof addr) == 0) {
        writeAll(
            fd, QByteArrayLiteral("GET ") + path + QByteArrayLiteral(" HTTP/1.1\r\nHost: localhost\r\n\r\n"));
        char buf[1024];
        while (::read(fd, buf, sizeof buf) > 0) { }
    }
    ::close(fd);
}

Clip clip(const char *name, const char *recorded)
{
    Clip c;
    c.path = QStringLiteral("/nas/") + QString::fromUtf8(name);
    c.size = 1;
    c.recorded = QString::fromUtf8(recorded);
    return c;
}

update::Version version(const char *text)
{
    const auto v = update::Version::parse(QString::fromUtf8(text));
    if (!v) {
        qFatal("not a version: %s", text);
    }
    return *v;
}

QByteArray releaseJson(const QString &base, const QString &tag)
{
    QString v = tag;
    v.remove(0, 1);
    const QString name = update::tarballName(version(qPrintable(v)));
    return QStringLiteral("{\"tag_name\":\"%1\",\"body\":\"- feat: a thing\",\"html_url\":\"%2/page\","
                          "\"assets\":[{\"name\":\"%3\",\"browser_download_url\":\"%2/dl/%3\"},"
                          "{\"name\":\"SHA256SUMS\",\"browser_download_url\":\"%2/dl/SHA256SUMS\"}]}")
        .arg(tag, base, name)
        .toUtf8();
}

/// A release tarball whose `ghost-run --version` says `version`.
QByteArray tarball(const QString &version)
{
    QTemporaryDir dir;
    const QString root = dir.filePath(QStringLiteral("ghost-run-") + version);
    QDir().mkpath(root + QStringLiteral("/bin"));
    const QString icon = root + QStringLiteral("/share/") + QLatin1StringView(update::Icon);
    QDir().mkpath(QFileInfo(icon).path());
    for (const char *name : update::Binaries) {
        const QString path = root + QStringLiteral("/bin/") + QLatin1StringView(name);
        QFile f(path);
        if (!f.open(QIODevice::WriteOnly)) {
            qFatal("can't open a test file");
        }
        f.write(QStringLiteral("#!/bin/sh\necho \"%1 %2\"\n").arg(QLatin1StringView(name), version).toUtf8());
        f.close();
        ::chmod(QFile::encodeName(path).constData(), 0755);
    }
    QFile i(icon);
    if (!i.open(QIODevice::WriteOnly)) {
        qFatal("can't open a test file");
    }
    i.write("<svg/>");
    i.close();
    const QString out = dir.filePath(QStringLiteral("t.tar.gz"));
    if (QProcess::execute(QStringLiteral("tar"),
            {QStringLiteral("-czf"), out, QStringLiteral("-C"), dir.path(),
                QStringLiteral("ghost-run-") + version})
        != 0) {
        qFatal("tar failed");
    }
    QFile f(out);
    if (!f.open(QIODevice::ReadOnly)) {
        qFatal("can't open a test file");
    }
    return f.readAll();
}

/// A stand-in GitHub with `tag` as its latest release.
std::unique_ptr<Fake> serve(
    const QString &tag, const QByteArray &tar, const std::optional<QString> &sum = std::nullopt)
{
    const QString hash = sum.value_or(
        QString::fromLatin1(QCryptographicHash::hash(tar, QCryptographicHash::Sha256).toHex()));
    QString plain = tag;
    plain.remove(0, 1);
    const QString name = update::tarballName(version(qPrintable(plain)));
    auto base = std::make_shared<QString>();
    auto fake
        = std::make_unique<Fake>([=](const QString &path, const QByteArray &) -> std::pair<int, QByteArray> {
              if (path == QStringLiteral("/repos/%1/releases/latest").arg(QLatin1StringView(update::Repo))) {
                  return {200, releaseJson(*base, tag)};
              }
              if (path == QStringLiteral("/dl/SHA256SUMS")) {
                  return {200, QStringLiteral("%1  %2\n").arg(hash, name).toUtf8()};
              }
              if (path == QStringLiteral("/dl/") + name) {
                  return {200, tar};
              }
              return {404, {}};
          });
    *base = fake->base;
    return fake;
}

} // namespace

class TestLibraryNet : public QObject {
    Q_OBJECT

private slots:
    void connectingTradesTheCodeForTokensKeptPrivate()
    {
        Fake fake([](const QString &, const QByteArray &) -> std::pair<int, QByteArray> {
            return {200,
                QByteArrayLiteral("{\"access_token\":\"A\",\"refresh_token\":\"R\",\"expires_at\":4102444800,"
                                  "\"athlete\":{\"firstname\":\"Sam\",\"lastname\":\"Rider\"}}")};
        });
        std::thread browser;
        QString opened;
        auto tokens = must(
            strava::connect(fake.base, QStringLiteral("123"), QStringLiteral("s3cret"), 10s,
                [&](const QString &url) {
                    opened = url;
                    // The browser comes back with a code.
                    QString redirect
                        = url.section(QStringLiteral("redirect_uri="), 1).section(QLatin1Char('&'), 0, 0);
                    redirect.replace(QStringLiteral("%3A"), QStringLiteral(":"))
                        .replace(QStringLiteral("%2F"), QStringLiteral("/"));
                    const auto port = static_cast<quint16>(
                        redirect.section(QLatin1Char(':'), 2).section(QLatin1Char('/'), 0, 0).toUInt());
                    browser = std::thread([port] {
                        browse(port, "/favicon.ico");
                        browse(port, "/ghost-run?state=&code=abc&scope=read");
                    });
                }),
            "connecting");
        browser.join();
        QVERIFY2(opened.contains(QLatin1String("client_id=123"))
                && opened.contains(QLatin1String("activity:read_all")),
            qPrintable(opened));
        QCOMPARE(fake.asked(), QStringList {QStringLiteral("/oauth/token")});
        const QByteArray body = fake.bodies().value(0);
        QVERIFY2(body.contains("code=abc") && body.contains("client_secret=s3cret"), body.constData());
        QCOMPARE(tokens.athlete, QStringLiteral("Sam Rider"));

        QTemporaryDir dir;
        const QString path = dir.filePath(QStringLiteral("strava.json"));
        must(tokens.save(path));
        struct stat st {};
        QCOMPARE(::stat(QFile::encodeName(path).constData(), &st), 0);
        QCOMPARE(st.st_mode & 0777, 0600U);
        QCOMPARE(must(strava::Tokens::load(path)), std::optional(tokens));
        QVERIFY(!strava::connect(fake.base, QString(), QString(), 1s, [](const QString &) { }));
    }

    void syncingListsActivitiesAndReadsTheOnesWithClips()
    {
        Fake fake([](const QString &path, const QByteArray &) -> std::pair<int, QByteArray> {
            if (path.startsWith(QLatin1String("/oauth/token"))) {
                return {200, "{\"access_token\":\"A2\",\"refresh_token\":\"R2\",\"expires_at\":4102444800}"};
            }
            std::optional<QString> page;
            for (const QString &kv : path.split(QLatin1Char('&'))) {
                if (kv.startsWith(QLatin1String("page="))) {
                    page = kv.mid(5);
                }
            }
            if (page == QStringLiteral("1")) {
                return {200,
                    "[{\"id\":1,\"name\":\"Morning laps\",\"sport_type\":\"MountainBikeRide\","
                    "\"start_date_local\":\"2026-11-24T09:00:00Z\",\"elapsed_time\":7200,\"distance\":20000,"
                    "\"total_elevation_gain\":800},"
                    "{\"id\":2,\"name\":\"Commute\",\"sport_type\":\"Ride\",\"start_date_local\":\"2026-11-"
                    "25T08:00:00Z\","
                    "\"elapsed_time\":1200,\"distance\":5000,\"total_elevation_gain\":30}]"};
            }
            if (page) {
                return {200, "[]"};
            }
            if (path.startsWith(QLatin1String("/api/v3/activities/1/streams"))) {
                return {200,
                    "{\"time\":{\"data\":[0,1,2,3]},\"velocity_smooth\":{\"data\":[5,10,15,10]},"
                    "\"altitude\":{\"data\":[100,102,101,105]},\"distance\":{\"data\":[0,10,25,35]},"
                    "\"latlng\":{\"data\":[[49.7,-123.1],[49.7,-123.1],[49.7,-123.1],[49.7,-123.1]]}}"};
            }
            if (path.startsWith(QLatin1String("/api/v3/activities/1"))) {
                return {200,
                    "{\"segment_efforts\":[{\"segment\":{\"id\":77,\"name\":\"Ridge DH\"},"
                    "\"start_date_local\":\"2026-11-24T09:30:05Z\",\"elapsed_time\":95}]}"};
            }
            return {500, "unexpected"};
        });
        QTemporaryDir dir;
        const QString path = dir.filePath(QStringLiteral("strava.json"));
        // Run out: refreshed first, and the new ones saved.
        must(strava::Tokens {QStringLiteral("1"), QStringLiteral("s"), QStringLiteral("old"),
            QStringLiteral("R"), 0, QString()}
                .save(path));
        auto library = must(Library::open(dir.filePath(QStringLiteral("l.sqlite3"))));
        auto client = must(strava::Client::open(fake.base, path));
        QVERIFY(client);
        const std::vector<Clip> clips {clip("A.MP4", "2026-11-24 09:30:00")};
        const auto report = must(strava::sync(library, *client, clips, strava::DetailBudget), "sync");
        QCOMPARE(report, (strava::SyncReport {2, 1, 0}));
        QCOMPARE(report.text(), QStringLiteral("Strava: 2 new activities, 1 with clips read in detail."));
        QCOMPARE(must(strava::Tokens::load(path))->refreshToken, QStringLiteral("R2"));
        QCOMPARE(client->usage, (std::optional<std::pair<std::uint32_t, std::uint32_t>>({100, 10})));
        // Only the activity with a clip was read in detail.
        const QStringList asked = fake.asked();
        for (const QString &p : asked) {
            QVERIFY2(!p.contains(QLatin1String("activities/2")), qPrintable(asked.join(QLatin1Char(' '))));
        }
        const auto index = must(strava::index(library));
        QCOMPARE(index.activities.size(), std::size_t {2});
        QCOMPARE(index.efforts.at(0).name, QStringLiteral("Ridge DH"));
        QCOMPARE(index.streams.at(1).velocity, (std::vector<double> {5.0, 10.0, 15.0, 10.0}));

        // Again: nothing new; the list asks from a week before the newest.
        const auto again = must(strava::sync(library, *client, clips, strava::DetailBudget));
        QCOMPARE(again, strava::SyncReport {});
        QVERIFY(fake.asked().last().contains(QLatin1String("&after=")));
        must(strava::clear(library));
        QVERIFY(must(strava::activities(library)).empty());

        // Disconnecting forgets the tokens.
        must(client->disconnect());
        QVERIFY(!QFileInfo::exists(path));
        QVERIFY(fake.asked().last().startsWith(QLatin1String("/oauth/deauthorize")));
    }

    void stravaSaysWhyItFailed()
    {
        Fake fake([](const QString &, const QByteArray &) -> std::pair<int, QByteArray> {
            return {401, "{\"message\":\"Authorization Error\"}"};
        });
        QTemporaryDir dir;
        const QString path = dir.filePath(QStringLiteral("strava.json"));
        must(strava::Tokens {QStringLiteral("1"), QStringLiteral("s"), QStringLiteral("A"),
            QStringLiteral("R"), 4102444800, QString()}
                .save(path));
        auto client = must(strava::Client::open(fake.base, path));
        const auto r = client->get(QStringLiteral("/athlete"));
        QVERIFY(!r);
        QCOMPARE(
            r.error().message, QStringLiteral("Strava answered 401: {\"message\":\"Authorization Error\"}"));
        QVERIFY(!must(strava::Client::open(fake.base, dir.filePath(QStringLiteral("none.json")))));
    }

    void formsAreEncoded()
    {
        QCOMPARE(http::form({{QStringLiteral("a b"), QStringLiteral("x/y:é~")}}),
            QByteArray("a%20b=x%2Fy%3A%C3%A9~"));
    }

    void versions()
    {
        QCOMPARE(update::parseVersion(QStringLiteral("v1.2.3")), version("1.2.3"));
        QCOMPARE(update::parseVersion(QStringLiteral("junk")), version("0.0.0"));
        QVERIFY(update::isReleaseBuild(update::parseVersion(QStringLiteral("1.2.3"))));
        QVERIFY(!update::isReleaseBuild(update::parseVersion(QStringLiteral("1.2.3+4.gabc123"))));
        QVERIFY(version("1.2.3-rc.1") < version("1.2.3"));
        QVERIFY(version("1.2.3-rc.2") < version("1.2.3-rc.10"));
        QVERIFY(version("1.2.3-1") < version("1.2.3-a"));
        QVERIFY(version("1.10.0") > version("1.9.9"));
        QVERIFY(version("1.2.3") < version("1.2.3+1"));
        QCOMPARE(version("1.2.3-rc.1+4.gabc").toString(), QStringLiteral("1.2.3-rc.1+4.gabc"));
        QVERIFY(!update::Version::parse(QStringLiteral("1.02.3")));
        QVERIFY(!update::Version::parse(QStringLiteral("1.2")));
    }

    void offersOnlyNewerReleases()
    {
        auto fake = serve(QStringLiteral("v1.3.0"), {}, QStringLiteral("0"));
        const auto r = must(update::check(fake->base, update::parseVersion(QStringLiteral("1.2.9"))));
        QVERIFY(r);
        QCOMPARE(r->version, version("1.3.0"));
        QCOMPARE(r->notes, QStringLiteral("- feat: a thing"));
        QVERIFY(r->tarball.url.endsWith(update::tarballName(r->version)));
        // A build of a later commit than 1.3.0 is still 1.3.0.
        QVERIFY(!must(update::check(fake->base, update::parseVersion(QStringLiteral("1.3.0+2.gabc")))));
        QVERIFY(!must(update::check(fake->base, update::parseVersion(QStringLiteral("1.3.0")))));
        QVERIFY(!must(update::check(fake->base, update::parseVersion(QStringLiteral("2.0.0")))));
    }

    void noReleaseYet()
    {
        Fake fake([](const QString &, const QByteArray &) -> std::pair<int, QByteArray> {
            return {404, "{\"message\":\"Not Found\"}"};
        });
        QVERIFY(!must(update::check(fake.base, update::parseVersion(QStringLiteral("1.0.0")))));
    }

    void downloadsChecksAndInstalls()
    {
        auto fake = serve(QStringLiteral("v1.3.0"), tarball(QStringLiteral("1.3.0")));
        const auto current = update::parseVersion(QStringLiteral("1.2.0"));
        const auto release = must(update::check(fake->base, current));
        QVERIFY(release);
        QTemporaryDir tmp;
        const QString staged
            = must(update::download(*release, current, tmp.filePath(QStringLiteral("staging"))), "download");
        must(update::tryRun(staged, release->version), "tryRun");
        QVERIFY(!update::tryRun(staged, version("9.0.0")));

        const QString bin = tmp.filePath(QStringLiteral("prefix/bin"));
        QDir().mkpath(bin);
        {
            QFile old(bin + QStringLiteral("/ghost-run"));
            if (!old.open(QIODevice::WriteOnly)) {
                qFatal("can't open a test file");
            }
            old.write("old");
        }
        QCOMPARE(update::installDir(bin + QStringLiteral("/ghost-run")), std::optional(bin));
        must(update::install(staged, bin), "install");
        QFile fresh(bin + QStringLiteral("/ghost-run"));
        QVERIFY(fresh.open(QIODevice::ReadOnly));
        QVERIFY(fresh.readAll().contains("ghost-run 1.3.0"));
        QVERIFY(QFileInfo(bin + QStringLiteral("/rtimer")).isFile());
        struct stat st {};
        QCOMPARE(::stat(QFile::encodeName(bin + QStringLiteral("/ghost-run")).constData(), &st), 0);
        QCOMPARE(st.st_mode & 0777, 0755U);
        QVERIFY(QFileInfo(tmp.filePath(QStringLiteral("prefix/share/")) + QLatin1StringView(update::Icon))
                .isFile());
        QVERIFY(!QFileInfo::exists(bin + QStringLiteral("/.ghost-run.new")));
    }

    void refusesABadChecksum()
    {
        auto fake = serve(
            QStringLiteral("v1.3.0"), tarball(QStringLiteral("1.3.0")), QStringLiteral("00").repeated(32));
        const auto current = update::parseVersion(QStringLiteral("1.2.0"));
        const auto release = must(update::check(fake->base, current));
        QTemporaryDir tmp;
        const auto e = update::download(*release, current, tmp.path());
        QVERIFY(!e);
        QVERIFY2(e.error().message.contains(QLatin1String("checksum")), qPrintable(e.error().message));
        QVERIFY(!QFileInfo::exists(tmp.filePath(release->tarball.name)));
    }

    void notesAsPlainText()
    {
        const QString md = QStringLiteral(
            "### New\n\n- **updates:** updates itself (#70)\n- more\n\n### Fixes\n\n- a fix\n");
        QCOMPARE(update::plainNotes(md),
            QStringLiteral("New:\n• updates: updates itself (#70)\n• more\n\nFixes:\n• a fix"));
    }

    void onlyInstalledBinariesUpdate()
    {
        QCOMPARE(update::installDir(QStringLiteral("/x/target/release/ghost-run")), std::nullopt);
        QCOMPARE(update::installDir(QStringLiteral("/nonexistent/bin/ghost-run")), std::nullopt);
        QTemporaryDir tmp;
        QCOMPARE(update::installDir(tmp.filePath(QStringLiteral("ghost-run"))), std::nullopt);
    }
};

QTEST_GUILESS_MAIN(TestLibraryNet)
#include "test_library_net.moc"
