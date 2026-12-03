#pragma once

// What the timer overlay shows for a clip: the live timer, a row per sector
// and the lap, each against the comparison (the best lap, or the optimal lap
// of the fastest sectors), and the best/optimal lap. Comparisons are
// chronological: a clip is compared only with runs captured before it, and
// never with its own stored run.

#include "base/error.h"
#include "timer/models.h"

#include <array>
#include <optional>
#include <vector>

namespace ghostrun::timer {

struct TimerDatabase;

/// Prefix of the overlay's name in Resolve (`Resolve Timer - course - run`).
inline constexpr const char *GeneratedNamePrefix = "Resolve Timer";

/// The clip being timed.
struct SelectedRun {
    QString courseId;
    QString filename;
    double sourceFps = 0;
    std::vector<RawMarker> markers;
    std::optional<QString> clipId;
    std::optional<QString> runDate;
    std::optional<QString> captureTime;
    std::optional<QString> captureTimeSource;
    std::optional<QString> sourcePath;

    /// A stored run, to render its overlay.
    static SelectedRun fromRun(const RunRecord &run);
};

enum class ComparisonMode { BestLap, Optimal };
QString comparisonModeName(ComparisonMode mode);

struct OverlayRow {
    /// `S1`..`Sn`, then `LAP`.
    QString label;
    double durationSeconds = 0;
    /// Negative is faster than the comparison.
    std::optional<double> deltaSeconds;
    /// The clip frame the row's time is known at (its end marker).
    std::int64_t revealFrame = 0;
};

struct OverlayPayload {
    QString courseId;
    std::optional<QString> runId;
    std::int64_t startFrame = 0;
    std::int64_t finishFrame = 0;
    double sourceFps = 0;
    MarkerFrames markerFrames;
    std::vector<std::optional<double>> sectorReferenceSeconds;
    std::optional<double> bestLapSeconds;
    std::optional<double> optimalLapSeconds;
    ComparisonMode comparisonMode = ComparisonMode::BestLap;

    [[nodiscard]] std::size_t sectorCount() const { return sectorReferenceSeconds.size(); }
    [[nodiscard]] double lapSeconds() const;
    [[nodiscard]] std::optional<double> lapReferenceSeconds() const;
    /// `Resolve Timer - <course> - <run id, else marker hash>`.
    [[nodiscard]] QString generatedName() const;
    /// One row per sector, then the lap.
    [[nodiscard]] std::vector<OverlayRow> rows() const;
    /// The overlay as text, as it reads at the finish (`overlay-text`).
    [[nodiscard]] QString finalText() const;
    /// The live timer at clip frame `frame`: zero before the start, held after the finish.
    [[nodiscard]] double elapsedSeconds(std::int64_t frame) const;
    /// The live gap to the comparison lap at `frame` (negative is ahead),
    /// taking the ghost to ride each sector at an even pace.
    [[nodiscard]] std::optional<double> ghostGap(std::int64_t frame) const;
};

Result<OverlayPayload> overlayPayload(
    const TimerDatabase &database, const SelectedRun &selected, ComparisonMode mode);

/// `M:SS.mmm` of a non-negative duration.
QString duration(double seconds);
/// `+S.mmm` / `-S.mmm`, or `--.---` with nothing to compare with.
QString deltaText(std::optional<double> delta);
/// RGBA 0–1: grey nothing to compare, green faster, red slower, amber level.
std::array<float, 4> deltaColor(std::optional<double> delta);

} // namespace ghostrun::timer
