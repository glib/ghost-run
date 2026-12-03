#include "library/update.h"

#include "base/json.h"
#include "ingest/paths.h"
#include "library/http.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QRegularExpression>
#include <QSysInfo>
#include <algorithm>
#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>
#include <tuple>
#include <unistd.h>

namespace ghostrun::library::update {

namespace paths = ghostrun::ingest::paths;

namespace {

/// The most a download may be: a release is about 30 MB.
constexpr qint64 MaxDownload = qint64 {500} << 20;

bool numeric(const QString &id)
{
    return !id.isEmpty() && std::ranges::all_of(id, [](QChar c) { return c.isDigit() && c.unicode() < 128; });
}

/// semver's identifier ordering: numbers by value, below words, which go
/// by ASCII; a list that runs out first is lower.
std::strong_ordering compareIds(const QStringList &a, const QStringList &b)
{
    for (qsizetype i = 0; i < std::min(a.size(), b.size()); ++i) {
        const QString &x = a[i];
        const QString &y = b[i];
        const bool nx = numeric(x);
        const bool ny = numeric(y);
        std::strong_ordering o = std::strong_ordering::equal;
        if (nx && ny) {
            // Compare by value without overflowing: fewer digits is smaller.
            QString sx = x;
            QString sy = y;
            while (sx.size() > 1 && sx.startsWith(QLatin1Char('0'))) {
                sx.remove(0, 1);
            }
            while (sy.size() > 1 && sy.startsWith(QLatin1Char('0'))) {
                sy.remove(0, 1);
            }
            o = sx.size() <=> sy.size();
            if (std::is_eq(o)) {
                o = std::strong_order(sx.compare(sy), 0);
            }
            if (std::is_eq(o)) {
                o = x.size() <=> y.size();
            }
        } else if (nx != ny) {
            o = nx ? std::strong_ordering::less : std::strong_ordering::greater;
        } else {
            o = std::strong_order(x.compare(y), 0);
        }
        if (!std::is_eq(o)) {
            return o;
        }
    }
    return a.size() <=> b.size();
}

/// Dot-separated identifiers of letters, digits and hyphens.
std::optional<QStringList> identifiers(const QString &text, bool noLeadingZeros)
{
    static const QRegularExpression valid(QStringLiteral("^[0-9A-Za-z-]+$"));
    QStringList ids = text.split(QLatin1Char('.'));
    for (const QString &id : ids) {
        if (!valid.match(id).hasMatch()) {
            return std::nullopt;
        }
        if (noLeadingZeros && numeric(id) && id.size() > 1 && id.startsWith(QLatin1Char('0'))) {
            return std::nullopt;
        }
    }
    return ids;
}

std::optional<std::uint64_t> number(const QString &text)
{
    if (!numeric(text) || (text.size() > 1 && text.startsWith(QLatin1Char('0')))) {
        return std::nullopt;
    }
    bool ok = false;
    const qulonglong n = text.toULongLong(&ok);
    return ok ? std::optional<std::uint64_t>(n) : std::nullopt;
}

QString arch()
{
#if defined(__x86_64__)
    return QStringLiteral("x86_64");
#elif defined(__aarch64__)
    return QStringLiteral("aarch64");
#else
    return QSysInfo::currentCpuArchitecture();
#endif
}

QByteArray agent(const Version &current)
{
    return QByteArrayLiteral("ghost-run/") + current.toString().toUtf8();
}

/// A required text field of GitHub's answer.
Result<QString> text(const Json &v, const char *name)
{
    const auto s = v[name].string();
    if (!s) {
        return fail(QStringLiteral("missing field `%1`").arg(QLatin1StringView(name)));
    }
    return *s;
}

Result<std::vector<Asset>> assets(const Json &release)
{
    const Json::Array *list = release["assets"].array();
    if (list == nullptr) {
        return fail(QStringLiteral("missing field `assets`"));
    }
    std::vector<Asset> out;
    out.reserve(list->size());
    for (const Json &a : *list) {
        GR_LET(name, text(a, "name"));
        GR_LET(url, text(a, "browser_download_url"));
        out.push_back(Asset {name, url});
    }
    return out;
}

/// Copies `from` to `to`, replacing it.
Result<void> copyOver(const QString &from, const QString &to)
{
    QFile::remove(to);
    QFile src(from);
    if (!src.copy(to)) {
        return fail(src.errorString());
    }
    return {};
}

} // namespace

std::optional<Version> Version::parse(const QString &text)
{
    QString rest = text;
    Version v;
    if (const qsizetype plus = rest.indexOf(QLatin1Char('+')); plus >= 0) {
        auto build = identifiers(rest.mid(plus + 1), false);
        if (!build) {
            return std::nullopt;
        }
        v.build = *build;
        rest.truncate(plus);
    }
    if (const qsizetype dash = rest.indexOf(QLatin1Char('-')); dash >= 0) {
        auto pre = identifiers(rest.mid(dash + 1), true);
        if (!pre) {
            return std::nullopt;
        }
        v.pre = *pre;
        rest.truncate(dash);
    }
    const QStringList parts = rest.split(QLatin1Char('.'));
    if (parts.size() != 3) {
        return std::nullopt;
    }
    const auto major = number(parts[0]);
    const auto minor = number(parts[1]);
    const auto patch = number(parts[2]);
    if (!major || !minor || !patch) {
        return std::nullopt;
    }
    v.major = *major;
    v.minor = *minor;
    v.patch = *patch;
    return v;
}

QString Version::toString() const
{
    QString out = QStringLiteral("%1.%2.%3").arg(major).arg(minor).arg(patch);
    if (!pre.isEmpty()) {
        out += QLatin1Char('-') + pre.join(QLatin1Char('.'));
    }
    if (!build.isEmpty()) {
        out += QLatin1Char('+') + build.join(QLatin1Char('.'));
    }
    return out;
}

std::strong_ordering operator<=>(const Version &a, const Version &b)
{
    if (auto o = std::tie(a.major, a.minor, a.patch) <=> std::tie(b.major, b.minor, b.patch);
        !std::is_eq(o)) {
        return o;
    }
    // A pre-release comes before its release.
    if (a.pre.isEmpty() != b.pre.isEmpty()) {
        return a.pre.isEmpty() ? std::strong_ordering::greater : std::strong_ordering::less;
    }
    if (auto o = compareIds(a.pre, b.pre); !std::is_eq(o)) {
        return o;
    }
    return compareIds(a.build, b.build);
}

QString tarballName(const Version &version)
{
    return QStringLiteral("ghost-run-%1-%2-linux.tar.gz").arg(version.toString(), arch());
}

QString base()
{
    const QString env = qEnvironmentVariable("GHOST_RUN_UPDATES");
    return qEnvironmentVariableIsSet("GHOST_RUN_UPDATES") ? env : QString::fromLatin1(GithubApi);
}

Version parseVersion(const QString &text)
{
    QString t = text.trimmed();
    while (t.startsWith(QLatin1Char('v'))) {
        t.remove(0, 1);
    }
    return Version::parse(t).value_or(Version {});
}

bool isReleaseBuild(const Version &current)
{
    return current.build.isEmpty() && current.pre.isEmpty();
}

Result<std::optional<Release>> check(const QString &base, const Version &current)
{
    http::Request req;
    req.url = QStringLiteral("%1/repos/%2/releases/latest").arg(base, QLatin1StringView(Repo));
    req.headers = {{"Accept", "application/vnd.github+json"}, {"User-Agent", agent(current)}};
    auto reply = http::send(req);
    if (!reply) {
        return std::unexpected(context(reply.error(), QStringLiteral("couldn't reach GitHub")));
    }
    if (reply->status == 404) {
        return std::optional<Release>(); // no release yet
    }
    if (!reply->ok()) {
        return fail(QStringLiteral("GitHub said %1: %2")
                .arg(reply->status)
                .arg(QString::fromUtf8(reply->body).trimmed()));
    }
    QString why;
    const auto json = Json::parse(reply->body, &why);
    if (!json) {
        return fail(QStringLiteral("reading GitHub's answer: %1").arg(why));
    }
    auto release = [&]() -> Result<std::optional<Release>> {
        GR_LET(tag, text(*json, "tag_name"));
        GR_LET(page, text(*json, "html_url"));
        GR_LET(list, assets(*json));
        if ((*json)["draft"].boolean().value_or(false) || (*json)["prerelease"].boolean().value_or(false)) {
            return std::optional<Release>();
        }
        QString plainTag = tag;
        while (plainTag.startsWith(QLatin1Char('v'))) {
            plainTag.remove(0, 1);
        }
        const auto version = Version::parse(plainTag);
        if (!version) {
            return std::optional<Release>();
        }
        // Build metadata doesn't order versions; compare without it.
        Version plain = current;
        plain.build.clear();
        if (*version <= plain) {
            return std::optional<Release>();
        }
        auto find = [&](const QString &name) -> std::optional<Asset> {
            for (const Asset &a : list) {
                if (a.name == name) {
                    return a;
                }
            }
            return std::nullopt;
        };
        const auto tarball = find(tarballName(*version));
        const auto sums = find(QLatin1StringView(Sums));
        if (!tarball || !sums) {
            return std::optional<Release>();
        }
        return std::optional<Release>(
            Release {*version, (*json)["body"].string().value_or(QString()), page, *tarball, *sums});
    }();
    if (!release) {
        return std::unexpected(context(release.error(), QStringLiteral("reading GitHub's answer")));
    }
    return release;
}

Result<QString> download(const Release &release, const Version &current, const QString &staging)
{
    http::Request sumsReq;
    sumsReq.url = release.sums.url;
    sumsReq.headers = {{"User-Agent", agent(current)}};
    auto sumsReply = http::send(sumsReq);
    if (!sumsReply || !sumsReply->ok()) {
        const QString why
            = sumsReply ? QStringLiteral("status %1").arg(sumsReply->status) : sumsReply.error().message;
        return fail(QStringLiteral("downloading SHA256SUMS: %1").arg(why));
    }
    std::optional<QString> want;
    for (const QString &line : QString::fromUtf8(sumsReply->body).split(QLatin1Char('\n'))) {
        const qsizetype space = line.indexOf(QRegularExpression(QStringLiteral("\\s")));
        if (space < 0) {
            continue;
        }
        QString name = line.mid(space + 1).trimmed();
        while (name.startsWith(QLatin1Char('*'))) {
            name.remove(0, 1);
        }
        if (name == release.tarball.name) {
            want = line.left(space).toLower();
            break;
        }
    }
    if (!want) {
        return fail(QStringLiteral("SHA256SUMS doesn't list %1").arg(release.tarball.name));
    }

    if (!QDir().mkpath(staging)) {
        return fail(QStringLiteral("creating %1").arg(staging));
    }
    const QString tarball = paths::join(staging, release.tarball.name);
    QFile file(tarball);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        return fail(QStringLiteral("writing %1: %2").arg(tarball, file.errorString()));
    }
    QCryptographicHash hasher(QCryptographicHash::Sha256);
    qint64 total = 0;
    http::Request req;
    req.url = release.tarball.url;
    req.headers = {{"User-Agent", agent(current)}};
    req.sink = [&](const QByteArray &chunk) -> Result<void> {
        total += chunk.size();
        if (total > MaxDownload) {
            return fail(QStringLiteral("the download is too big"));
        }
        hasher.addData(chunk);
        if (file.write(chunk) != chunk.size()) {
            return fail(QStringLiteral("writing %1: %2").arg(tarball, file.errorString()));
        }
        return {};
    };
    auto reply = http::send(req);
    const bool flushed = file.flush() && ::fsync(file.handle()) == 0;
    file.close();
    if (!reply || !reply->ok() || !flushed) {
        QFile::remove(tarball);
        const QString why = !reply ? reply.error().message
            : !reply->ok()         ? QStringLiteral("status %1").arg(reply->status)
                                   : QStringLiteral("couldn't write it");
        return fail(QStringLiteral("downloading %1: %2").arg(release.tarball.name, why));
    }
    if (QString::fromLatin1(hasher.result().toHex()) != *want) {
        QFile::remove(tarball);
        return fail(QStringLiteral("%1 doesn't match its checksum").arg(release.tarball.name));
    }

    QString dir = paths::join(staging, release.version.toString());
    if (QFileInfo::exists(dir) && !QDir(dir).removeRecursively()) {
        return fail(QStringLiteral("emptying %1").arg(dir));
    }
    if (!QDir().mkpath(dir)) {
        return fail(QStringLiteral("creating %1").arg(dir));
    }
    QProcess tar;
    tar.start(QStringLiteral("tar"),
        {QStringLiteral("-xzf"), tarball, QStringLiteral("-C"), dir, QStringLiteral("--strip-components=1"),
            QStringLiteral("--no-same-owner")});
    const bool started = tar.waitForStarted(-1);
    if (started) {
        tar.waitForFinished(-1);
    }
    QFile::remove(tarball);
    if (!started) {
        return fail(QStringLiteral("running tar: %1").arg(tar.errorString()));
    }
    if (tar.exitStatus() != QProcess::NormalExit || tar.exitCode() != 0) {
        return fail(QStringLiteral("couldn't unpack %1: %2")
                .arg(release.tarball.name, QString::fromUtf8(tar.readAllStandardError()).trimmed()));
    }
    for (const char *name : Binaries) {
        if (!QFileInfo(paths::join(dir, QStringLiteral("bin/") + QLatin1StringView(name))).isFile()) {
            return fail(QStringLiteral("the release has no %1").arg(QLatin1StringView(name)));
        }
    }
    return dir;
}

Result<void> tryRun(const QString &staged, const Version &version)
{
    QProcess p;
    p.start(paths::join(staged, QStringLiteral("bin/ghost-run")), {QStringLiteral("--version")});
    if (!p.waitForStarted(-1)) {
        return fail(QStringLiteral("couldn't start the new version: %1").arg(p.errorString()));
    }
    p.waitForFinished(-1);
    const QString out = QString::fromUtf8(p.readAllStandardOutput());
    if (p.exitStatus() != QProcess::NormalExit || p.exitCode() != 0) {
        return fail(
            QStringLiteral("the new version doesn't start here (built for a newer Fedora than this box?): %1")
                .arg(QString::fromUtf8(p.readAllStandardError()).trimmed()));
    }
    const QStringList words = out.split(QRegularExpression(QStringLiteral("\\s+")), Qt::SkipEmptyParts);
    const QString said = words.isEmpty() ? QString() : words.last();
    if (parseVersion(said) != version) {
        return fail(QStringLiteral("the new version says it's %1, not %2").arg(said, version.toString()));
    }
    return {};
}

QString plainNotes(const QString &markdown)
{
    QStringList lines;
    for (QString line : markdown.split(QLatin1Char('\n'))) {
        if (line.endsWith(QLatin1Char('\r'))) {
            line.chop(1);
        }
        line.replace(QStringLiteral("**"), QString());
        QString heading = line;
        while (heading.startsWith(QLatin1Char('#'))) {
            heading.remove(0, 1);
        }
        if (line.startsWith(QLatin1Char('#')) && heading.startsWith(QLatin1Char(' '))) {
            lines << heading.mid(1) + QLatin1Char(':');
        } else if (line.startsWith(QLatin1String("- "))) {
            lines << QStringLiteral("• ") + line.mid(2);
        } else {
            lines << line;
        }
    }
    return lines.join(QLatin1Char('\n')).replace(QStringLiteral("\n\n•"), QStringLiteral("\n•")).trimmed();
}

std::optional<QString> installDir(const QString &exe)
{
    for (const auto &c : paths::components(exe)) {
        if (c.part == paths::Part::Normal && c.name == QLatin1String("target")) {
            return std::nullopt;
        }
    }
    const auto dir = paths::parent(exe);
    if (!dir || paths::fileName(*dir) != QStringLiteral("bin")) {
        return std::nullopt;
    }
    const QString probe = paths::join(*dir, QStringLiteral(".ghost-run-write-test"));
    QFile f(probe);
    const bool writable = f.open(QIODevice::WriteOnly);
    f.close();
    QFile::remove(probe);
    return writable ? dir : std::nullopt;
}

Result<void> install(const QString &staged, const QString &bin)
{
    for (const char *name : Binaries) {
        const QString n = QLatin1StringView(name);
        const QString fresh = paths::join(bin, QLatin1Char('.') + n + QStringLiteral(".new"));
        if (auto r = copyOver(paths::join(staged, QStringLiteral("bin/") + n), fresh); !r) {
            return std::unexpected(context(r.error(), QStringLiteral("copying %1 into %2").arg(n, bin)));
        }
        if (::chmod(QFile::encodeName(fresh).constData(), 0755) != 0) {
            return std::unexpected(context(osError(errno), QStringLiteral("making %1 runnable").arg(fresh)));
        }
        const int fd = ::open(QFile::encodeName(fresh).constData(), O_RDONLY | O_CLOEXEC);
        if (fd < 0 || ::fsync(fd) != 0) {
            const int err = errno;
            if (fd >= 0) {
                ::close(fd);
            }
            return std::unexpected(context(osError(err), QStringLiteral("writing %1").arg(fresh)));
        }
        ::close(fd);
        if (::rename(QFile::encodeName(fresh).constData(), QFile::encodeName(paths::join(bin, n)).constData())
            != 0) {
            return std::unexpected(context(osError(errno), QStringLiteral("replacing %1").arg(n)));
        }
    }
    const QString icon = paths::join(paths::join(staged, QStringLiteral("share")), QLatin1StringView(Icon));
    const auto prefix = paths::parent(bin);
    if (prefix && QFileInfo(icon).isFile()) {
        const QString to
            = paths::join(paths::join(*prefix, QStringLiteral("share")), QLatin1StringView(Icon));
        if (const auto dir = paths::parent(to); dir && !QDir().mkpath(*dir)) {
            return fail(QStringLiteral("creating %1").arg(*dir));
        }
        GR_TRY(copyOver(icon, to));
    }
    return {};
}

} // namespace ghostrun::library::update
