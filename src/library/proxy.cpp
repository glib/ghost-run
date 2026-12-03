#include "library/proxy.h"

#include "ingest/paths.h"
#include "library/ffmpeg.h"
#include "library/preview.h"
#include "library/store.h"

#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <algorithm>
#include <thread>

namespace ghostrun::library::proxy {

namespace paths = ingest::paths;

namespace {

/// Rust's `{:?}` of an `Option<String>`.
QString debugOpt(const std::optional<QString> &v)
{
    return v ? QStringLiteral("Some(%1)").arg(paths::debug(*v)) : QStringLiteral("None");
}

} // namespace

QString proxyPath(const QString &clip)
{
    const QString stem = paths::stem(clip).value_or(QString());
    const QString dir = paths::parent(clip).value_or(QStringLiteral("."));
    return paths::join(paths::join(dir, QLatin1String(Folder)), stem + QStringLiteral(".mov"));
}

std::pair<std::uint32_t, std::uint32_t> proxySize(const MediaInfo &info)
{
    return preview::previewSize(info);
}

std::pair<std::uint32_t, std::uint32_t> oldSize(const MediaInfo &info)
{
    return {info.width / 4 * 2, info.height / 4 * 2};
}

Result<void> verify(const QString &clipPath, const MediaInfo &clip, const QString &proxy)
{
    auto probed = probe::probe(proxy);
    if (!probed) {
        return std::unexpected(probed.error());
    }
    const MediaInfo &p = *probed;
    const auto want = proxySize(clip);
    if (std::pair(p.width, p.height) != want && std::pair(p.width, p.height) != oldSize(clip)) {
        return fail(QStringLiteral("proxy is %1x%2, expected %3x%4")
                .arg(p.width)
                .arg(p.height)
                .arg(want.first)
                .arg(want.second));
    }
    if (p.fpsNum != clip.fpsNum || p.fpsDen != clip.fpsDen) {
        return fail(QStringLiteral("proxy runs at %1/%2 fps, the clip at %3/%4")
                .arg(p.fpsNum)
                .arg(p.fpsDen)
                .arg(clip.fpsNum)
                .arg(clip.fpsDen));
    }
    if (p.timecode != clip.timecode) {
        return fail(QStringLiteral("proxy timecode %1 doesn't match the clip's %2")
                .arg(debugOpt(p.timecode), debugOpt(clip.timecode)));
    }
    if (p.rotation != clip.rotation) {
        return fail(QStringLiteral("proxy rotation %1 doesn't match the clip's %2")
                .arg(p.rotation)
                .arg(clip.rotation));
    }
    auto wantFrames = probe::frames(clipPath, clip);
    if (!wantFrames) {
        return std::unexpected(wantFrames.error());
    }
    auto gotFrames = probe::frames(proxy, p);
    if (!gotFrames) {
        return std::unexpected(gotFrames.error());
    }
    if (*wantFrames != *gotFrames) {
        return fail(QStringLiteral("proxy has %1 frames, the clip %2").arg(*gotFrames).arg(*wantFrames));
    }
    return {};
}

std::optional<QString> localPath(const Roots &roots, const Clip &clip)
{
    if (roots.onNas(clip.path)) {
        const auto copy = roots.localCopy(clip.path);
        return copy ? std::optional<QString>(proxyPath(*copy)) : std::nullopt;
    }
    return proxyPath(clip.path);
}

bool isProxyOrPartial(const QString &path)
{
    const QString name = paths::fileName(path).value_or(QString());
    if (name.endsWith(QLatin1String(".partial.mov"))) {
        return true;
    }
    const auto parent = paths::parent(path);
    return parent && paths::fileName(*parent) == QLatin1String(Folder);
}

} // namespace ghostrun::library::proxy

// ---- Making them ----

namespace ghostrun::library::proxy {

namespace {

/// Threads one proxy job keeps busy well (decode, scale and ProRes).
constexpr std::size_t ThreadsPerJob = 4;
/// At most this many at once: past it, the disk is the limit.
constexpr std::size_t MaxJobs = 8;
/// Measured for a 4K 10-bit HEVC clip: about 420 MB a job plus 46 MB a decoder thread.
constexpr std::uint64_t JobMb4k = 420;
constexpr std::uint64_t ThreadMb4k = 46;

/// `MemAvailable` from `/proc/meminfo`, in bytes.
std::optional<std::uint64_t> availableMemory()
{
    QFile f(QStringLiteral("/proc/meminfo"));
    if (!f.open(QIODevice::ReadOnly)) {
        return std::nullopt;
    }
    for (const QByteArray &line : f.readAll().split('\n')) {
        if (line.startsWith("MemAvailable:")) {
            const auto parts = line.simplified().split(' ');
            bool ok = false;
            const auto kb = parts.size() > 1 ? parts[1].toULongLong(&ok) : 0;
            return ok ? std::optional<std::uint64_t>(kb * 1024) : std::nullopt;
        }
    }
    return std::nullopt;
}

bool isFile(const QString &path)
{
    return QFileInfo(path).isFile();
}

QString partialOf(const QString &out)
{
    const QString dir = paths::parent(out).value_or(QString());
    return paths::join(dir, QStringLiteral(".%1.partial.mov").arg(paths::stem(out).value_or(QString())));
}

/// Whether `proxy` is the size proxies are made now, not an older half-size one.
bool isSmall(const MediaInfo &clip, const QString &proxy)
{
    const auto p = probe::probe(proxy);
    return p && std::pair(p->width, p->height) == proxySize(clip);
}

} // namespace

Plan plan(std::uint32_t width, std::uint32_t height, std::size_t clips)
{
    return planFor(
        width, height, clips, std::max(1U, std::thread::hardware_concurrency()), availableMemory());
}

Plan planFor(std::uint32_t width, std::uint32_t height, std::size_t clips, std::size_t cores,
    std::optional<std::uint64_t> available)
{
    cores = std::max<std::size_t>(cores, 1);
    const double area
        = std::max(static_cast<double>(width) * static_cast<double>(height) / (3840.0 * 2160.0), 0.05);
    const auto mb = [&](std::size_t threads) -> std::uint64_t {
        return static_cast<std::uint64_t>(static_cast<double>(JobMb4k + ThreadMb4k * threads) * area) * 1024
            * 1024;
    };
    const std::uint64_t budget = available ? *available / 2 : UINT64_MAX;
    std::size_t jobs = std::min(
        std::clamp<std::size_t>(cores / ThreadsPerJob, 1, MaxJobs), std::max<std::size_t>(clips, 1));
    while (jobs > 1 && jobs * mb(cores / jobs) > budget) {
        --jobs;
    }
    return Plan {jobs, std::max<std::size_t>(cores / jobs, 1)};
}

Result<QString> make(
    const QString &clipPath, const MediaInfo &clip, const Cancel &cancel, const Progress &progress)
{
    return makeWith(clipPath, clip, 0, cancel, progress);
}

Result<QString> makeWith(const QString &clipPath, const MediaInfo &clip, std::size_t threads,
    const Cancel &cancel, const Progress &progress)
{
    return makeTo(clipPath, clip, proxyPath(clipPath), threads, cancel, progress);
}

Result<QString> makeTo(const QString &clipPath, const MediaInfo &clip, const QString &out,
    std::size_t threads, const Cancel &cancel, const Progress &progress)
{
    GR_TRY(ffmpeg::createDirAll(paths::parent(out).value_or(QString())));
    const QString partial = partialOf(out);
    const auto counted = probe::frames(clipPath, clip);
    const std::optional<std::int64_t> total
        = counted && *counted > 0 ? std::optional<std::int64_t>(*counted) : std::nullopt;
    const auto [w, h] = proxySize(clip);
    const QString threadsArg = QString::number(threads);
    const QString scale = threads > 0 ? QStringLiteral("scale=%1:%2:threads=%3").arg(w).arg(h).arg(threads)
                                      : QStringLiteral("scale=%1:%2").arg(w).arg(h);
    QStringList args {QStringLiteral("-hide_banner"), QStringLiteral("-nostdin"), QStringLiteral("-y"),
        QStringLiteral("-loglevel"), QStringLiteral("error")};
    if (threads > 0) {
        args << QStringLiteral("-threads") << threadsArg;
    }
    // Keep the frames as stored, with the rotation flag carried over.
    args << QStringLiteral("-noautorotate") << QStringLiteral("-i") << clipPath << QStringLiteral("-map")
         << QStringLiteral("0:v:0") << QStringLiteral("-map") << QStringLiteral("0:a?")
         << QStringLiteral("-vf") << scale;
    if (threads > 0) {
        args << QStringLiteral("-threads") << threadsArg;
    }
    args << QStringLiteral("-c:v") << QStringLiteral("prores_aw") << QStringLiteral("-profile:v")
         << QStringLiteral("0") << QStringLiteral("-vendor") << QStringLiteral("apl0")
         << QStringLiteral("-c:a")
         << QStringLiteral("pcm_s16le")
         // One output frame per input frame, so frame numbers match the clip's.
         << QStringLiteral("-fps_mode") << QStringLiteral("passthrough") << QStringLiteral("-progress")
         << QStringLiteral("pipe:1") << QStringLiteral("-nostats");
    if (clip.timecode) {
        args << QStringLiteral("-timecode") << *clip.timecode;
    }
    args << partial;
    if (auto r = ffmpeg::run(args, total, cancel, progress); !r) {
        ffmpeg::removeFile(partial);
        return std::unexpected(r.error());
    }
    // FFmpeg 7 carries the rotation flag through a re-encode with
    // -noautorotate; FFmpeg 8 drops it. Put it back with a lossless remux.
    if (clip.rotation != 0) {
        const auto p = probe::probe(partial);
        if (p && p->rotation != clip.rotation) {
            if (auto r = setRotation(partial, clip); !r) {
                ffmpeg::removeFile(partial);
                return fail(QStringLiteral("could not set the proxy's rotation: %1").arg(r.error().message));
            }
        }
    }
    if (auto r = verify(clipPath, clip, partial); !r) {
        ffmpeg::removeFile(partial);
        return fail(QStringLiteral("the new proxy didn't match the clip: %1").arg(r.error().message));
    }
    GR_TRY(ffmpeg::rename(partial, out));
    progress(1.0);
    return out;
}

std::optional<QString> sharedDir(const Roots &roots)
{
    if (!roots.nas) {
        return std::nullopt;
    }
    return paths::join(paths::join(*roots.nas, QStringLiteral(".ghost-run")), QStringLiteral("proxies"));
}

QString sharedPath(const QString &dir, const QString &clip, std::uint64_t size)
{
    return paths::join(dir, sharedName(clip, size));
}

QString sharedName(const QString &clip, std::uint64_t size)
{
    return QStringLiteral("%1.%2.mov").arg(paths::fileName(clip).value_or(QString())).arg(size);
}

QSet<QString> sharedNames(const Roots &roots)
{
    QSet<QString> out;
    const auto dir = sharedDir(roots);
    if (!dir || !roots.nasOnline) {
        return out;
    }
    QDirIterator it(*dir, QDir::Files | QDir::Hidden | QDir::System);
    while (it.hasNext()) {
        const QFileInfo entry = it.nextFileInfo();
        if (entry.isSymLink() && !entry.exists()) {
            continue;
        }
        const QString name = entry.fileName();
        // Ones still being made or copied are hidden (".<name>.partial…").
        if (!name.startsWith(QLatin1Char('.')) && name.endsWith(QLatin1String(".mov"))) {
            out.insert(name);
        }
    }
    return out;
}

std::optional<QString> onNas(const Roots &roots, const Clip &clip)
{
    const auto dir = sharedDir(roots);
    if (!dir || !roots.nasOnline || !roots.onNas(clip.path)) {
        return std::nullopt;
    }
    QString p = sharedPath(*dir, clip.path, clip.size);
    return isFile(p) ? std::optional<QString>(std::move(p)) : std::nullopt;
}

Result<bool> share(const Roots &roots, const Clip &clip)
{
    const auto dir = sharedDir(roots);
    const auto local = localPath(roots, clip);
    if (!dir || !roots.nasOnline || !roots.onNas(clip.path) || !local || !isFile(*local) || !clip.info) {
        return false;
    }
    const QString shared = sharedPath(*dir, clip.path, clip.size);
    if (isFile(shared) || !isSmall(*clip.info, *local)) {
        return false;
    }
    GR_TRY(ffmpeg::createDirAll(*dir));
    GR_TRY(preview::copyIntoPlace(*local, shared));
    return true;
}

Result<std::pair<QString, preview::Got>> ensure(
    const Roots &roots, const Clip &clip, std::size_t threads, const Cancel &cancel, const Progress &progress)
{
    if (!clip.info) {
        return fail(QStringLiteral("the clip couldn't be read"));
    }
    const auto local = localPath(roots, clip);
    if (!local) {
        return fail(QStringLiteral("a NAS clip's proxy goes in the local folder, and none is set"));
    }
    if (isFile(*local)) {
        return std::pair(*local, preview::Got::Here);
    }
    if (const auto shared = onNas(roots, clip)) {
        GR_TRY(ffmpeg::createDirAll(paths::parent(*local).value_or(QString())));
        GR_TRY(preview::copyIntoPlace(*shared, *local));
        return std::pair(*local, preview::Got::Fetched);
    }
    QString source;
    if (const auto copy = roots.localCopy(clip.path); copy && isFile(*copy)) {
        source = *copy;
    } else {
        if (roots.onNas(clip.path) && !roots.nasOnline) {
            return fail(
                QStringLiteral("the NAS isn't mounted, so %1's proxy can't be made").arg(clip.name()));
        }
        source = clip.path;
    }
    GR_LET(made, makeTo(source, *clip.info, *local, threads, cancel, progress));
    // Best effort: a machine that can't write to the share still has its own.
    (void)share(roots, clip);
    return std::pair(made, preview::Got::Made);
}

Result<QString> makeShared(
    const Roots &roots, const Clip &clip, std::size_t threads, const Cancel &cancel, const Progress &progress)
{
    if (!clip.info) {
        return fail(QStringLiteral("the clip couldn't be read"));
    }
    const auto dir = sharedDir(roots);
    if (!dir || !roots.nasOnline || !roots.onNas(clip.path)) {
        return fail(QStringLiteral("the NAS isn't mounted"));
    }
    QString out = sharedPath(*dir, clip.path, clip.size);
    if (isFile(out)) {
        return out;
    }
    // One here already (the small size) is copied up instead.
    GR_LET(shared, share(roots, clip));
    if (shared) {
        return out;
    }
    const auto copy = roots.localCopy(clip.path);
    const QString source = copy && isFile(*copy) ? *copy : clip.path;
    return makeTo(source, *clip.info, out, threads, cancel, progress);
}

Result<void> setRotation(const QString &partial, const MediaInfo &clip)
{
    // `with_extension("rotating.mov")`.
    const QString tmp = paths::withFileName(
        partial, paths::stem(partial).value_or(QString()) + QStringLiteral(".rotating.mov"));
    QStringList args {QStringLiteral("-hide_banner"), QStringLiteral("-nostdin"), QStringLiteral("-y"),
        QStringLiteral("-loglevel"), QStringLiteral("error"),
        // ffprobe's rotation and this option use the same angle convention.
        QStringLiteral("-display_rotation"), QString::number(clip.rotation), QStringLiteral("-i"), partial,
        QStringLiteral("-map"), QStringLiteral("0:v"), QStringLiteral("-map"), QStringLiteral("0:a?"),
        QStringLiteral("-c"), QStringLiteral("copy")};
    if (clip.timecode) {
        args << QStringLiteral("-timecode") << *clip.timecode;
    }
    args << tmp;
    GR_LET(out, ffmpeg::output(QStringLiteral("ffmpeg"), args));
    if (!out.ok) {
        ffmpeg::removeFile(tmp);
        return fail(QString::fromUtf8(out.err).trimmed());
    }
    return ffmpeg::rename(tmp, partial);
}

void cleanPartial(const QString &clipPath)
{
    ffmpeg::removeFile(partialOf(proxyPath(clipPath)));
}

Result<void> checkFfmpeg()
{
    GR_LET(out,
        ffmpeg::output(
            QStringLiteral("ffmpeg"), {QStringLiteral("-hide_banner"), QStringLiteral("-encoders")}));
    if (!out.out.contains("prores_aw")) {
        return fail(QStringLiteral("this FFmpeg has no ProRes encoder (prores_aw)"));
    }
    return {};
}

} // namespace ghostrun::library::proxy
