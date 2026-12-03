#pragma once

// Places a new clip's markers from a reference run: the same course ridden
// before, with its markers already placed. The new clip's footage is lined up
// with the reference run's, and each reference marker lands where the new
// clip passes the same spot (was crates/timer-align).
//
// 1. Both clips are read as small greyscale frames (`Frames`, 64 × 36).
// 2. Coarse: about ten frames a second of the reference run (Start − 1 s to
//    Finish + 1 s) are aligned with the whole new clip by dynamic time
//    warping. Either run may be up to 3× faster than the other at any point,
//    and the run may start anywhere in the clip.
// 3. Fine: each marker is moved to the frame where a short window of frames
//    around it matches the reference best, allowing for the two runs' speeds
//    there.
//
// Frames are compared by correlation, so a change of exposure between the
// two days doesn't matter; what they show does. The maths is Rust's, in the
// same order and precision, so both place the same frames.

#include "base/error.h"

#include <QByteArray>
#include <QString>
#include <cstdint>
#include <utility>
#include <vector>

namespace ghostrun::align {

/// Small greyscale frames, one byte a pixel, frame after frame.
struct Frames {
    std::size_t width = 0;
    std::size_t height = 0;
    double fps = 0;
    std::vector<std::uint8_t> data;

    [[nodiscard]] std::size_t size() const { return data.size() / std::max<std::size_t>(width * height, 1); }
    [[nodiscard]] const std::uint8_t *frame(std::size_t i) const { return data.data() + i * width * height; }
};

/// A placed marker: its frame in the new clip and how sure the match is.
struct PlacedMarker {
    QString name;
    std::int64_t frame = 0;
    /// 0–1: how much better the chosen frame matches than the frames around
    /// it. Low values are worth checking by eye.
    double confidence = 0;
};

struct Alignment {
    std::vector<PlacedMarker> markers;
    /// Mean difference along the matched footage: 0 is identical, 1 unrelated.
    /// High values suggest the run isn't in the clip.
    double matchCost = 0;
};

enum AlignErrorKind { MarkerOutsideReference = 300, ClipTooShort, NoMarkers };

/// Places `markers` (name, reference frame; in order along the course) in `clip`.
Result<Alignment> align(const Frames &reference, const std::vector<std::pair<QString, std::int64_t>> &markers,
    const Frames &clip);

} // namespace ghostrun::align
