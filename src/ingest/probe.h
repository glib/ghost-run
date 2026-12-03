#pragma once

// What ffprobe says about a file, as the journal keeps it (was the data half
// of crates/ingest/src/media.rs).

#include "base/error.h"
#include "base/json.h"

#include <QString>
#include <QStringList>
#include <cstdint>
#include <optional>
#include <vector>

namespace ghostrun::ingest {

/// The conversion an editing copy gets; a batch made with another can't be resumed.
inline constexpr auto Profile = "primary-motion-video-copy/all-audio-pcm_s24le/mov/full-decode/v1";

struct Stream {
    std::uint32_t index = 0;
    QString codecType;
    QString codecName = QStringLiteral("unknown");
    std::optional<std::uint64_t> width;
    std::optional<std::uint64_t> height;
    std::optional<QString> pixFmt;
    std::optional<QString> sampleRate;
    std::optional<std::uint64_t> channels;
    std::optional<QString> channelLayout;
    std::optional<QString> avgFrameRate;
    std::optional<QString> duration;
    std::optional<QString> startTime;
    Json disposition;
    Json tags;
    Json sideDataList;
    std::optional<QString> colorRange;
    std::optional<QString> colorSpace;
    std::optional<QString> colorTransfer;
    std::optional<QString> colorPrimaries;
};

struct Probe {
    std::vector<Stream> streams;
    Json format;

    /// The motion video: the first video stream that isn't cover art.
    [[nodiscard]] const Stream *video() const;
    [[nodiscard]] std::vector<const Stream *> audio() const;
    /// The container's duration in seconds, or 0.
    [[nodiscard]] double duration() const;
    /// Bytes an editing copy may take, with room to spare.
    [[nodiscard]] std::uint64_t estimate(std::uint64_t sourceSize) const;
    [[nodiscard]] QStringList notices() const;
};

/// A finite number from ffprobe's text, as Rust's `str::parse::<f64>` reads it.
std::optional<double> number(const std::optional<QString> &text);
/// A rate like "60000/1001".
std::optional<double> rate(const QString &text);

Json toJson(const Probe &probe);
Result<Probe> probeFromJson(const Json &json);

} // namespace ghostrun::ingest
