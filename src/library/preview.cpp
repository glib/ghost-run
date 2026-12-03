#include "library/preview.h"

#include "ingest/paths.h"
#include "library/ffmpeg.h"
#include "library/proxy.h"
#include "library/settings.h"
#include "library/store.h"

#include <QFile>
#include <QFileInfo>
#include <algorithm>
#include <cmath>

namespace ghostrun::library::preview {

namespace paths = ingest::paths;

namespace {

QString base(const QString &clip, std::uint64_t size)
{
    return paths::fileName(clip).value_or(QString()) + QLatin1Char('.') + QString::number(size);
}

bool isFile(const QString &path)
{
    return QFileInfo(path).isFile();
}

/// Rust's `{:?}` of an `Option<String>`.
QString debugOpt(const std::optional<QString> &v)
{
    return v ? QStringLiteral("Some(%1)").arg(paths::debug(*v)) : QStringLiteral("None");
}

} // namespace

QString dir()
{
    return paths::join(dataDir(), QStringLiteral("catalog"));
}

QString previewPath(const QString &dir, const QString &clip, std::uint64_t size)
{
    return paths::join(dir, base(clip, size) + QStringLiteral(".preview.mov"));
}

QString audioPath(const QString &dir, const QString &clip, std::uint64_t size)
{
    return paths::join(dir, base(clip, size) + QStringLiteral(".wav"));
}

std::optional<QString> sharedDir(const Roots &roots)
{
    if (!roots.nas) {
        return std::nullopt;
    }
    return paths::join(*roots.nas, QStringLiteral(".ghost-run/previews"));
}

std::optional<QString> find(const Roots &roots, const QString &clip, std::uint64_t size)
{
    QString local = previewPath(roots.catalog, clip, size);
    if (isFile(local)) {
        return local;
    }
    const auto shared = sharedDir(roots);
    if (!shared || !roots.nasOnline) {
        return std::nullopt;
    }
    const QString there = previewPath(*shared, clip, size);
    return isFile(there) ? std::optional<QString>(there) : std::nullopt;
}

bool here(const Roots &roots, const QString &clip, std::uint64_t size)
{
    return isFile(previewPath(roots.catalog, clip, size));
}

std::pair<std::uint32_t, std::uint32_t> previewSize(const MediaInfo &info)
{
    const std::uint32_t shortSide = std::min(info.height, info.width);
    if (shortSide <= Height) {
        return {info.width / 2 * 2, info.height / 2 * 2};
    }
    const double scale = static_cast<double>(Height) / static_cast<double>(shortSide);
    // Rust's `(v * scale).round() as u32`: half away from zero, saturating.
    const auto even = [&](std::uint32_t v) {
        const double r = std::round(static_cast<double>(v) * scale);
        const auto n = r <= 0 ? 0U : r >= 4294967295.0 ? 4294967295U : static_cast<std::uint32_t>(r);
        return std::max<std::uint32_t>(n / 2 * 2, 2);
    };
    return {even(info.width), even(info.height)};
}

Result<std::pair<QString, Got>> ensure(const Roots &roots, const Clip &clip, std::size_t threads,
    const Cancel &cancel, const std::function<void(double)> &progress)
{
    QString local = previewPath(roots.catalog, clip.path, clip.size);
    if (isFile(local)) {
        return std::pair(local, Got::Here);
    }
    if (const auto dir = sharedDir(roots); dir && roots.nasOnline) {
        const QString shared = previewPath(*dir, clip.path, clip.size);
        if (isFile(shared)) {
            GR_TRY(ffmpeg::createDirAll(roots.catalog));
            const QString wav = audioPath(*dir, clip.path, clip.size);
            if (isFile(wav)) {
                GR_TRY(copyIntoPlace(wav, audioPath(roots.catalog, clip.path, clip.size)));
            }
            GR_TRY(copyIntoPlace(shared, local));
            return std::pair(local, Got::Fetched);
        }
    }
    GR_LET(made, make(roots.catalog, clip, threads, cancel, progress));
    // Best effort: a machine that can't write to the share still has its own.
    (void)share(roots, clip);
    return std::pair(made, Got::Made);
}

Result<bool> share(const Roots &roots, const Clip &clip)
{
    const auto dir = sharedDir(roots);
    if (!dir || !roots.nasOnline) {
        return false;
    }
    const QString local = previewPath(roots.catalog, clip.path, clip.size);
    const QString shared = previewPath(*dir, clip.path, clip.size);
    if (!isFile(local) || isFile(shared)) {
        return false;
    }
    GR_TRY(ffmpeg::createDirAll(*dir));
    const QString wav = audioPath(roots.catalog, clip.path, clip.size);
    if (isFile(wav)) {
        GR_TRY(copyIntoPlace(wav, audioPath(*dir, clip.path, clip.size)));
    }
    GR_TRY(copyIntoPlace(local, shared));
    return true;
}

Result<void> copyIntoPlace(const QString &from, const QString &to)
{
    const auto dir = paths::parent(to);
    if (!dir) {
        return fail(QStringLiteral("no folder"));
    }
    const QString partial
        = paths::join(*dir, QStringLiteral(".%1.partial").arg(paths::fileName(to).value_or(QString())));
    QFile::remove(partial);
    QFile source(from);
    if (!source.copy(partial)) {
        QFile::remove(partial);
        return fail(QStringLiteral("copying %1 to %2: %3").arg(from, *dir, source.errorString()));
    }
    if (auto r = ffmpeg::rename(partial, to); !r) {
        QFile::remove(partial);
        return r;
    }
    return {};
}

Result<void> verify(const QString &clipPath, const MediaInfo &clip, const QString &preview)
{
    GR_LET(p, probe::probe(preview));
    const auto want = previewSize(clip);
    if (std::pair(p.width, p.height) != want) {
        return fail(QStringLiteral("preview is %1x%2, expected %3x%4")
                .arg(p.width)
                .arg(p.height)
                .arg(want.first)
                .arg(want.second));
    }
    if (p.fpsNum != clip.fpsNum || p.fpsDen != clip.fpsDen) {
        return fail(QStringLiteral("preview runs at %1/%2 fps, the clip at %3/%4")
                .arg(p.fpsNum)
                .arg(p.fpsDen)
                .arg(clip.fpsNum)
                .arg(clip.fpsDen));
    }
    if (p.timecode != clip.timecode) {
        return fail(QStringLiteral("preview timecode %1 doesn't match %2")
                .arg(debugOpt(p.timecode), debugOpt(clip.timecode)));
    }
    if (p.rotation != clip.rotation) {
        return fail(
            QStringLiteral("preview rotation %1 doesn't match %2").arg(p.rotation).arg(clip.rotation));
    }
    GR_LET(wantFrames, probe::frames(clipPath, clip));
    GR_LET(gotFrames, probe::frames(preview, p));
    if (wantFrames != gotFrames) {
        return fail(QStringLiteral("preview has %1 frames, the clip %2").arg(gotFrames).arg(wantFrames));
    }
    return {};
}

Result<QString> make(const QString &dir, const Clip &clip, std::size_t threads, const Cancel &cancel,
    const std::function<void(double)> &progress)
{
    const QString &original = clip.path;
    const QString source = clip.editable();
    if (!clip.info) {
        return fail(QStringLiteral("the clip couldn't be read"));
    }
    const MediaInfo &info = *clip.info;
    GR_TRY(ffmpeg::createDirAll(dir));
    QString out = previewPath(dir, original, clip.size);
    const QString wav = audioPath(dir, original, clip.size);
    const QString partial
        = paths::join(dir, QStringLiteral(".%1.partial.mov").arg(base(original, clip.size)));
    const QString partialWav
        = paths::join(dir, QStringLiteral(".%1.partial.wav").arg(base(original, clip.size)));
    const auto counted = probe::frames(source, info);
    const std::optional<std::int64_t> total
        = counted && *counted > 0 ? std::optional<std::int64_t>(*counted) : std::nullopt;
    const auto [w, h] = previewSize(info);
    const QString threadsArg = QString::number(threads);
    const QString gop = QString::number(static_cast<std::int64_t>(std::max(std::round(info.fps()), 1.0)));

    QStringList args {QStringLiteral("-hide_banner"), QStringLiteral("-nostdin"), QStringLiteral("-y"),
        QStringLiteral("-loglevel"), QStringLiteral("error")};
    if (threads > 0) {
        args << QStringLiteral("-threads") << threadsArg;
    }
    args << QStringLiteral("-noautorotate") << QStringLiteral("-i") << source;
    // The preview: video only, a key frame a second so a frame is never far.
    args << QStringLiteral("-map") << QStringLiteral("0:v:0") << QStringLiteral("-an")
         << QStringLiteral("-vf") << QStringLiteral("scale=%1:%2").arg(w).arg(h) << QStringLiteral("-c:v")
         << QStringLiteral("libx264") << QStringLiteral("-preset") << QStringLiteral("veryfast")
         << QStringLiteral("-crf") << QStringLiteral("26") << QStringLiteral("-pix_fmt")
         << QStringLiteral("yuv420p") << QStringLiteral("-g") << gop << QStringLiteral("-fps_mode")
         << QStringLiteral("passthrough");
    if (threads > 0) {
        args << QStringLiteral("-threads") << threadsArg;
    }
    if (info.timecode) {
        args << QStringLiteral("-timecode") << *info.timecode;
    }
    args << partial;
    if (info.hasAudio) {
        args << QStringLiteral("-map") << QStringLiteral("0:a:0") << QStringLiteral("-vn")
             << QStringLiteral("-ac") << QStringLiteral("1") << QStringLiteral("-ar")
             << QStringLiteral("16000") << QStringLiteral("-c:a") << QStringLiteral("pcm_s16le")
             << partialWav;
    }
    args << QStringLiteral("-progress") << QStringLiteral("pipe:1") << QStringLiteral("-nostats");
    const auto clean = [&] {
        ffmpeg::removeFile(partial);
        ffmpeg::removeFile(partialWav);
    };
    if (auto r = ffmpeg::run(args, total, cancel, progress); !r) {
        clean();
        return std::unexpected(r.error());
    }
    const auto checked = [&]() -> Result<void> {
        if (info.rotation != 0) {
            const auto p = probe::probe(partial);
            if (p && p->rotation != info.rotation) {
                GR_TRY(withContext(
                    proxy::setRotation(partial, info), QStringLiteral("setting the preview's rotation")));
            }
        }
        return withContext(
            verify(source, info, partial), QStringLiteral("the preview didn't match the clip"));
    }();
    if (!checked) {
        clean();
        return std::unexpected(checked.error());
    }
    if (cancel.requested()) {
        clean();
        return fail(QStringLiteral("cancelled"));
    }
    if (info.hasAudio) {
        GR_TRY(ffmpeg::rename(partialWav, wav));
    }
    GR_TRY(ffmpeg::rename(partial, out));
    progress(1.0);
    return out;
}

} // namespace ghostrun::library::preview
