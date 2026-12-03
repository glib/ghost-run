#pragma once

// Rendering a run's overlay to a file: the frames from a second before Start
// to a few seconds after Finish, split across ffmpeg processes as `plan`
// allows, joined, and given the clip's timecode so it lines up with the clip
// in an editor. Used by `rtimer render` and the app (was job.rs).
//
// A `.mov` is written to a hidden `.<name>.partial.mov` beside it and renamed
// when complete, so a stopped or failed render never leaves a file that looks
// finished.

#include "render/encode.h"
#include "render/frame.h"

#include <atomic>
#include <functional>

namespace ghostrun::render {

/// What to render.
struct Spec {
    const timer::OverlayPayload *payload = nullptr;
    /// `.mov` for ProRes 4444 with alpha; a `%05d` pattern for an image sequence.
    QString out;
    /// The clip the overlay goes over, probed (its size, rate and timecode are used).
    const SourceInfo *source = nullptr;
    /// The frame size without a source.
    std::pair<std::uint32_t, std::uint32_t> size {3840, 2160};
    /// Seconds of empty frames before Start.
    double preRoll = 1.0;
    /// Seconds the final times stay up after Finish.
    double hold = 5.0;
    /// ffmpeg processes and threads each; unset plans them from cores and memory.
    std::optional<std::size_t> jobs;
    std::optional<std::size_t> threads;
    Style style;
};

/// What was rendered.
struct Report {
    /// Clip frames covered, inclusive.
    std::int64_t first = 0;
    std::int64_t last = 0;
    /// The first frame's timecode.
    QString timecode;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    FrameRate rate;
    Plan plan;
    double seconds = 0;

    [[nodiscard]] std::int64_t frames() const { return last - first + 1; }
};

/// Checks the run's fps is the clip's (59.94 matches 60000/1001).
Result<void> checkFps(double fps, FrameRate rate);

/// A rate as people write it: 29.97, 59.94, 23.976, 50.
QString trim(double fps);

/// Called with (done, total) as frames are drawn, from the encoding threads.
using Progress = std::function<void(std::uint64_t, std::uint64_t)>;

/// Renders `spec`; setting `cancel` stops it.
Result<Report> render(const Spec &spec, const Progress &progress, const std::atomic<bool> &cancel);

/// Writes clip frame `n` alone, as an image (or a one-frame video).
Result<void> still(const Spec &spec, std::int64_t n);

/// `<dir>/.<name>.partial.mov`.
QString partialPath(const QString &out);

/// `count` frames from `first` in `jobs` contiguous stretches.
std::vector<std::pair<std::int64_t, std::int64_t>> split(
    std::int64_t first, std::int64_t count, std::size_t jobs);

} // namespace ghostrun::render
