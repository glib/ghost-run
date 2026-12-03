#pragma once

// What ffprobe says about a clip (was crates/library/src/probe.rs): enough to
// list it, time it and check its proxy. Stored in the catalog as serde's JSON.

#include "base/error.h"
#include "base/json.h"

#include <QString>
#include <cstdint>
#include <optional>

namespace ghostrun::library {

struct MediaInfo {
    QString codec;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    /// Frame rate as a fraction (`30000/1001`).
    std::uint32_t fpsNum = 0;
    std::uint32_t fpsDen = 0;
    /// Video frames, from the container (or counted when it doesn't say).
    std::optional<std::int64_t> frames;
    std::optional<double> durationSeconds;
    std::optional<QString> timecode;
    /// Display rotation in degrees (DJI cameras mounted upside down say -180).
    std::int32_t rotation = 0;
    /// The container's `creation_time` tag, as written.
    std::optional<QString> creationTime;
    bool hasAudio = false;

    [[nodiscard]] double fps() const;
    bool operator==(const MediaInfo &) const = default;
};

/// serde's JSON for it, field for field.
Json toJson(const MediaInfo &info);
/// serde's reading of that JSON; fails on any other shape.
Result<MediaInfo> mediaInfoFromJson(const Json &json);

namespace probe {

/// Runs ffprobe on `path`.
Result<MediaInfo> probe(const QString &path);
/// What ffprobe's JSON says.
Result<MediaInfo> parse(const Json &json);
/// Counts the video packets (one per frame), for containers that don't say.
Result<std::int64_t> countFrames(const QString &path);
/// The clip's frame count, counting packets when the container doesn't say.
Result<std::int64_t> frames(const QString &path, const MediaInfo &info);

} // namespace probe

} // namespace ghostrun::library
