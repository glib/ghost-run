#pragma once

// The catalog's previews of NAS clips (was crates/library/src/preview.rs): a
// small H.264 copy and 16 kHz mono audio of each, named by the original's
// name and size, made once and shared through the NAS.

#include "base/error.h"
#include "library/footage.h"
#include "library/probe.h"
#include "library/scan.h"

#include <QString>
#include <cstdint>
#include <functional>
#include <optional>
#include <utility>

namespace ghostrun::library {
struct Clip;
}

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

/// How `ensure` got a preview (or a proxy).
enum class Got : std::uint8_t {
    /// This machine had it.
    Here,
    /// Copied from the NAS.
    Fetched,
    /// Made now (and put on the NAS).
    Made,
};

/// The clip's preview on this machine: the one it has, else a copy of the
/// NAS's, else one made now and put on the NAS.
Result<std::pair<QString, Got>> ensure(const Roots &roots, const Clip &clip, std::size_t threads,
    const Cancel &cancel, const std::function<void(double)> &progress);
/// Puts this machine's preview of the clip on the NAS if it isn't there yet;
/// whether it copied one.
Result<bool> share(const Roots &roots, const Clip &clip);
/// Copies `from` to a hidden partial file beside `to`, then renames it into place.
Result<void> copyIntoPlace(const QString &from, const QString &to);
/// Checks `preview` is a preview of the clip: same frames, rate, timecode
/// and rotation, at the preview size.
Result<void> verify(const QString &clipPath, const MediaInfo &clip, const QString &preview);
/// Makes the preview and audio of `clip` in `dir` from its local copy if it
/// has one, else the original; returns the preview's path.
Result<QString> make(const QString &dir, const Clip &clip, std::size_t threads, const Cancel &cancel,
    const std::function<void(double)> &progress);

} // namespace ghostrun::library::preview
