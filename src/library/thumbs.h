#pragma once

// Small thumbnails of clips for the Import page, and filmstrips for the
// Library's hover (was crates/library/src/thumbs.rs): PNGs 90 pixels high,
// cached in `$XDG_CACHE_HOME/ghost-run/thumbs` by path, size and
// modification time. The cache names differ from the Rust app's (it hashed
// with Rust's own hasher), so each app makes its own.

#include "base/error.h"

#include <QString>
#include <cstddef>
#include <cstdint>

namespace ghostrun::library::thumbs {

inline constexpr std::uint32_t Height = 90;
/// How many frames a filmstrip has.
inline constexpr std::size_t StripFrames = 8;

/// `$XDG_CACHE_HOME/ghost-run/thumbs` (default `~/.cache/…`).
QString cacheDir();
/// The clip's thumbnail (a second in, else the first frame), made if it isn't cached yet.
Result<QString> thumbnail(const QString &clip, const QString &cache);
/// The clip's filmstrip: `StripFrames` frames from the middle of each equal
/// part of its `seconds` (at most a second before the end), side by side.
Result<QString> filmstrip(const QString &clip, double seconds, const QString &cache);

} // namespace ghostrun::library::thumbs
