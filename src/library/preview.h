#pragma once

// The catalog's previews of NAS clips (was crates/library/src/preview.rs):
// where they are. Making them comes with the media work (step 7).

#include "library/footage.h"
#include "library/probe.h"

#include <QString>
#include <cstdint>
#include <optional>
#include <utility>

namespace ghostrun::library::preview {

/// Previews' height (their short side), unless the clip is smaller.
inline constexpr std::uint32_t Height = 540;

/// Where this machine keeps previews: `<data dir>/catalog`.
QString dir();
/// Where the preview of the clip (its original's path and size) goes.
QString previewPath(const QString &dir, const QString &clip, std::uint64_t size);
/// Where its audio goes.
QString audioPath(const QString &dir, const QString &clip, std::uint64_t size);
/// Where previews are kept on the NAS, for every machine.
std::optional<QString> sharedDir(const Roots &roots);
/// The clip's preview to read: this machine's, else the NAS's (while it's mounted).
std::optional<QString> find(const Roots &roots, const QString &clip, std::uint64_t size);
/// Whether the clip has a preview on this machine.
bool here(const Roots &roots, const QString &clip, std::uint64_t size);
/// About 540 lines of the stored frame, or the clip's own size if that's
/// smaller; even numbers.
std::pair<std::uint32_t, std::uint32_t> previewSize(const MediaInfo &info);

} // namespace ghostrun::library::preview
