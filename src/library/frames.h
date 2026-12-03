#pragma once

// Single frames for the frame viewer (was crates/library/src/frames.rs), by
// frame number, decoded with ffmpeg and turned upright as the clip's
// rotation flag says.

#include "base/error.h"
#include "library/probe.h"

#include <QByteArray>
#include <QString>
#include <cstdint>
#include <utility>

namespace ghostrun::library::frames {

struct Frame {
    std::int64_t index = 0;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    /// RGBA, `width * 4` bytes a row.
    QByteArray rgba;
    bool operator==(const Frame &) const = default;
};

/// The size a frame is shown at: upright, at most `maxHeight` tall, even.
std::pair<std::uint32_t, std::uint32_t> displaySize(const MediaInfo &info, std::uint32_t maxHeight);
/// Frame `index` (0 = the first) of the video at `path`, described by `info`.
Result<Frame> readFrame(
    const QString &path, const MediaInfo &info, std::int64_t index, std::uint32_t maxHeight);

} // namespace ghostrun::library::frames
