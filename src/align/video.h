#pragma once

// Reading a clip as small greyscale frames with ffmpeg. Decoding a long 4K
// clip takes a while, so the result is cached by the file's path, size and
// modification time (a reference clip is read once, however many runs use
// it). The cache files and their names are the Rust tool's, so both share one.

#include "align/align.h"

#include <optional>

namespace ghostrun::align {

inline constexpr std::size_t Width = 64;
inline constexpr std::size_t Height = 36;

/// Error kinds from `readFrames` besides `render::probe`'s.
enum VideoErrorKind { DecodeError = 310 };

/// Every frame of `path`, 64 × 36 greyscale, numbered as in the clip.
/// `cache`: a directory to keep and reuse decoded clips in.
Result<Frames> readFrames(const QString &path, const std::optional<QString> &cache);

/// The default cache directory: `rtimer` in the user's cache folder.
std::optional<QString> defaultCacheDir();

/// `<dir>/<hash of path, size, mtime>.frames`, or none if the file can't be read.
std::optional<QString> cachePath(const QString &dir, const QString &path);
bool saveFrames(const QString &file, const Frames &frames);
std::optional<Frames> loadFrames(const QString &file, double fps);

} // namespace ghostrun::align
