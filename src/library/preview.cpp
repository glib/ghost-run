#include "library/preview.h"

#include "ingest/paths.h"
#include "library/settings.h"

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
    const QString local = previewPath(roots.catalog, clip, size);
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

} // namespace ghostrun::library::preview
