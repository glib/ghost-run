#include "library/scan.h"

#include "ingest/catalog.h"
#include "ingest/paths.h"
#include "library/overlays.h"
#include "library/preview.h"
#include "library/proxy.h"

#include <QFileInfo>
#include <QRegularExpression>
#include <QSet>
#include <QStringDecoder>
#include <QTimeZone>
#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <sys/stat.h>

namespace ghostrun::library::scan {

namespace paths = ingest::paths;
namespace fs = std::filesystem;

namespace {

/// Video files by extension (any case).
const QStringList Video {QStringLiteral("mp4"), QStringLiteral("mov"), QStringLiteral("m4v"),
    QStringLiteral("mxf"), QStringLiteral("mkv"), QStringLiteral("avi"), QStringLiteral("mts"),
    QStringLiteral("m2ts")};

/// Folders that hold copies, caches or backups rather than footage. Resolve
/// writes the last four; `Proxy` is where proxies go, `Overlays` overlays.
const QStringList SkipDirs {QLatin1String(proxy::Folder), QLatin1String(overlays::Folder),
    QStringLiteral("CacheClip"), QStringLiteral("ProxyMedia"), QStringLiteral(".gallery"),
    QStringLiteral("Resolve Project Backups")};

/// A name as UTF-8 text, or nothing when it isn't UTF-8.
std::optional<QString> utf8(const std::string &bytes)
{
    QStringDecoder decode(QStringDecoder::Utf8);
    QString text = decode(QByteArrayView(bytes.data(), static_cast<qsizetype>(bytes.size())));
    if (decode.hasError()) {
        return std::nullopt;
    }
    return text;
}

void consider(const fs::path &path, QStringList &found)
{
    const auto text = utf8(path.native());
    if (!text || proxy::isProxyOrPartial(*text) || overlays::isOverlay(*text)) {
        return;
    }
    const QString ext = paths::extension(*text).value_or(QString()).toLower();
    if (Video.contains(ext)) {
        found << *text;
    }
}

/// walkdir with `filter_entry`: hidden entries and skipped folders aren't
/// entered or listed; symlinks aren't followed; unreadable entries are passed over.
void walk(const fs::path &dir, const Cancel &cancel, QStringList &found)
{
    std::error_code ec;
    fs::directory_iterator it(dir, ec);
    if (ec) {
        return;
    }
    for (const fs::directory_entry &entry : it) {
        if (cancel.requested()) {
            return;
        }
        const QString name = QString::fromStdString(entry.path().filename().string());
        const fs::file_status status = entry.symlink_status(ec);
        if (ec) {
            continue;
        }
        if (name.startsWith(QLatin1Char('.')) || (fs::is_directory(status) && SkipDirs.contains(name))) {
            continue;
        }
        if (fs::is_directory(status)) {
            walk(entry.path(), cancel, found);
        } else if (fs::is_regular_file(status)) {
            consider(entry.path(), found);
        }
    }
}

/// chrono's "%Y%m%d%H%M%S" on 14 digits.
std::optional<QDateTime> stamp(const QString &digits)
{
    const auto n = [&](qsizetype at, qsizetype len) { return digits.mid(at, len).toInt(); };
    const QDate date(n(0, 4), n(4, 2), n(6, 2));
    const QTime time(n(8, 2), n(10, 2), n(12, 2));
    if (!date.isValid() || !time.isValid()) {
        return std::nullopt;
    }
    return QDateTime(date, time, QTimeZone::UTC);
}

const auto Format = QStringLiteral("yyyy-MM-dd HH:mm:ss");

/// Whether a catalogued clip's modification time is still `modifiedNs` (on
/// the NAS, within `NasTimeSlackNs`).
bool sameTime(const Clip &clip, std::int64_t modifiedNs, const Roots &roots)
{
    if (clip.modifiedNs == modifiedNs) {
        return true;
    }
    const auto diff = clip.modifiedNs > modifiedNs
        ? static_cast<std::uint64_t>(clip.modifiedNs) - static_cast<std::uint64_t>(modifiedNs)
        : static_cast<std::uint64_t>(modifiedNs) - static_cast<std::uint64_t>(clip.modifiedNs);
    return roots.onNas(clip.path) && diff < NasTimeSlackNs;
}

bool exists(const QString &path)
{
    return QFileInfo::exists(path);
}

/// The proxy's state after a scan: a recorded proxy that has gone missing is
/// missing; one that has appeared is checked before it counts. An original
/// on the NAS has its proxy beside where its local copy goes, with or
/// without the copy (decision 0009).
ProxyState proxyState(const Clip &clip, const Roots &roots)
{
    const auto path = proxy::localPath(roots, clip);
    if (!path) {
        return ProxyState::missing();
    }
    // Checked against the copy if it's here, else the original.
    const QString source = clip.local.value_or(clip.path);
    if (clip.proxy.kind == ProxyState::Kind::Ready && exists(clip.proxy.text)
        && paths::same(clip.proxy.text, *path)) {
        return clip.proxy;
    }
    if (clip.info && exists(*path)) {
        if (auto ok = proxy::verify(source, *clip.info, *path); !ok) {
            return ProxyState::failed(QStringLiteral("existing proxy doesn't match: ") + ok.error().message);
        }
        return ProxyState::ready(*path);
    }
    if (clip.proxy.kind == ProxyState::Kind::Failed) {
        return clip.proxy;
    }
    return ProxyState::missing();
}

} // namespace

QStringList find(const QStringList &folders, const Cancel &cancel)
{
    QStringList found;
    for (const QString &folder : folders) {
        const fs::path root(QFile::encodeName(folder).toStdString());
        std::error_code ec;
        // walkdir follows the root itself when it's a link.
        const fs::file_status status = fs::status(root, ec);
        if (ec) {
            continue;
        }
        if (fs::is_directory(status)) {
            walk(root, cancel, found);
        } else if (fs::is_regular_file(status)) {
            consider(root, found);
        }
        if (cancel.requested()) {
            return found;
        }
    }
    const QSet<QString> all(found.begin(), found.end());
    found.removeIf([&](const QString &p) { return all.contains(p + QStringLiteral(".mov")); });
    std::ranges::sort(found, [](const QString &a, const QString &b) { return paths::compare(a, b) < 0; });
    found.erase(
        std::ranges::unique(found, [](const QString &a, const QString &b) { return paths::same(a, b); })
            .begin(),
        found.end());
    return found;
}

Result<ScanReport> scan(const QStringList &folders, const Roots &roots, Library &library,
    const Cancel &cancel, const std::function<void(const Progress &)> &progress)
{
    progress(Looking {0});
    GR_TRY(library.rekey());
    // For the other machines sharing the catalog.
    if (auto noted = library.noteLocalRoot(roots.local); !noted) {
        std::fprintf(
            stderr, "This machine's local root wasn't recorded: %s\n", qPrintable(noted.error().message));
    }
    QStringList found = find(folders, cancel);
    // While the NAS is offline, its clips stay as last catalogued. So do
    // clips stored under a footage root this machine hasn't set (a shared
    // catalog's): it can't look for them.
    GR_LET(known, library.clips());
    std::vector<Clip> offline;
    for (Clip &c : known) {
        if ((!roots.nasOnline && roots.onNas(c.path)) || !c.path.startsWith(QLatin1Char('/'))) {
            offline.push_back(std::move(c));
        }
    }
    // A local copy is listed as its original, when that's in the Library.
    QSet<QString> originals;
    for (const QString &p : found) {
        if (roots.onNas(p)) {
            originals.insert(p);
        }
    }
    for (const Clip &c : offline) {
        if (roots.onNas(c.path)) {
            originals.insert(c.path);
        }
    }
    found.removeIf([&](const QString &p) {
        const auto o = roots.originalOf(p);
        return o && originals.contains(*o);
    });
    for (const Clip &c : offline) {
        if (roots.onNas(c.path)) {
            Clip clip = c;
            place(clip, roots);
            GR_TRY(library.upsert(clip));
        }
    }
    ScanReport report;
    report.found = static_cast<std::size_t>(found.size());
    for (qsizetype i = 0; i < found.size(); ++i) {
        if (cancel.requested()) {
            return report;
        }
        const QString &path = found[i];
        struct stat st {};
        if (::stat(QFile::encodeName(path).constData(), &st) != 0) {
            continue;
        }
        const std::int64_t ns
            = static_cast<std::int64_t>(st.st_mtim.tv_sec) * 1'000'000'000 + st.st_mtim.tv_nsec;
        const std::int64_t modifiedNs = ns < 0 ? 0 : ns;
        const auto size = static_cast<std::uint64_t>(st.st_size);
        GR_LET(had, library.get(path));
        // A read-only catalog can't take new clips; the ones it has still get
        // this machine's part updated.
        if (!had && library.readOnly()) {
            continue;
        }
        Clip clip;
        if (had && had->size == size && sameTime(*had, modifiedNs, roots)) {
            clip = *had;
        } else {
            progress(Probing {static_cast<std::size_t>(i), static_cast<std::size_t>(found.size()), path});
            report.probed += 1;
            auto probed = probe::probe(path);
            std::optional<MediaInfo> info;
            if (probed) {
                info = *probed;
            }
            auto [when, source] = recorded(path, info, modifiedNs);
            clip.path = path;
            clip.size = size;
            clip.modifiedNs = modifiedNs;
            clip.recorded = when;
            clip.recordedSource = source;
            if (!probed) {
                clip.probeError = probed.error().message;
            }
            clip.info = info;
        }
        if (!clip.info) {
            report.unreadable += 1;
        }
        place(clip, roots);
        GR_TRY(library.upsert(clip));
    }
    if (!cancel.requested()) {
        QSet<QString> keep(found.begin(), found.end());
        for (const Clip &c : offline) {
            keep.insert(c.path);
        }
        GR_LET(removed, library.retain(keep));
        report.removed = removed;
    }
    return report;
}

void place(Clip &clip, const Roots &roots)
{
    if (roots.onNas(clip.path)) {
        const auto copy = roots.localCopy(clip.path);
        clip.local = copy && QFileInfo(*copy).isFile() ? copy : std::nullopt;
        clip.preview = preview::find(roots, clip.path, clip.size);
    } else {
        clip.local.reset();
        clip.preview.reset();
    }
    clip.proxy = proxyState(clip, roots);
}

std::pair<std::optional<QString>, QString> recorded(
    const QString &path, const std::optional<MediaInfo> &info, std::int64_t modifiedNs)
{
    const QString name = paths::fileName(path).value_or(QString());
    static const QRegularExpression Stamp(QStringLiteral(R"((?:^|[^0-9])(20\d{6})_?(\d{6})(?:[^0-9]|$))"));
    if (const auto m = Stamp.match(name); m.hasMatch()) {
        if (const auto t = stamp(m.captured(1) + m.captured(2))) {
            return {t->toString(Format), QStringLiteral("filename")};
        }
    }
    if (info && info->creationTime) {
        if (const auto t = ingest::rfc3339(*info->creationTime)) {
            // Cameras write their local clock and call it UTC; show it as written.
            return {t->toUTC().toString(Format), QStringLiteral("metadata")};
        }
    }
    const std::int64_t secs
        = modifiedNs >= 0 ? modifiedNs / 1'000'000'000 : (modifiedNs + 1) / 1'000'000'000 - 1;
    const QDateTime modified = QDateTime::fromSecsSinceEpoch(secs, QTimeZone::LocalTime);
    return {modified.toString(Format), QStringLiteral("modified")};
}

} // namespace ghostrun::library::scan
