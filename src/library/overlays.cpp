#include "library/overlays.h"

#include "ingest/paths.h"

namespace ghostrun::library::overlays {

namespace paths = ingest::paths;

namespace {
const auto Suffix = QLatin1StringView(".overlay.mov");
}

QString overlayPath(const QString &clip, const std::optional<QString> &folder)
{
    const QString stem = paths::stem(clip).value_or(QString());
    const QString dir
        = folder ? *folder : paths::join(paths::parent(clip).value_or(QString()), QLatin1String(Folder));
    return paths::join(dir, stem + Suffix);
}

bool isOverlay(const QString &path)
{
    const auto name = paths::fileName(path);
    return name && name->toLower().endsWith(Suffix);
}

} // namespace ghostrun::library::overlays
