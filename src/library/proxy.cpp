#include "library/proxy.h"

#include "ingest/paths.h"
#include "library/preview.h"
#include "library/store.h"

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
