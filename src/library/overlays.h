#pragma once

// Where rendered overlays go, and telling them apart from footage (was
// crates/library/src/overlays.rs). A clip's overlay is `<stem>.overlay.mov`,
// in the overlay folder chosen in Settings, else in an `Overlays` folder
// beside the clip. Scans skip both.

#include <QString>
#include <optional>

namespace ghostrun::library::overlays {

/// The folder beside each clip that overlays go in by default.
inline constexpr auto Folder = "Overlays";

/// Where `clip`'s overlay goes: in `folder` if one is chosen, else beside it.
QString overlayPath(const QString &clip, const std::optional<QString> &folder);
/// Whether `path` is a rendered overlay.
bool isOverlay(const QString &path);

} // namespace ghostrun::library::overlays
