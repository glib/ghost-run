#pragma once

// Tracks: which courses are ridden most lately, and how each is going — the
// personal best and how long it has stood, the latest run against it, every
// counted run over time, and the sector losing most against its fastest.
// Built on the leaderboard, so a run counts here exactly when it counts there.

#include "timer/board.h"
#include "timer/database.h"

#include <QDateTime>
#include <optional>
#include <vector>

namespace ghostrun::timer::tracks {

/// "Lately": runs in this many days count towards a course's order.
inline constexpr int RecentDays = 56;
/// Sector gaps average this many of the latest counted runs.
inline constexpr std::size_t RecentRuns = 5;

struct Best {
    QString runId;
    double lapSeconds = 0;
    std::optional<QDateTime> when;
    bool operator==(const Best &) const = default;
};

struct CourseSummary {
    Course course;
    /// Every run on it, counted or not.
    std::size_t runs = 0;
    /// Runs in the last `RecentDays`.
    std::size_t recentRuns = 0;
    std::optional<QDateTime> lastRidden;
    std::optional<Best> best;
    /// The latest counted run's lap minus the best (0 when it is the best).
    std::optional<double> latestGap;
};

/// A counted run on the trend chart.
struct Point {
    QString runId;
    QDateTime when;
    double lapSeconds = 0;
    /// Faster than every run before it.
    bool newBest = false;
};

struct SectorGap {
    /// 1-based.
    std::size_t sector = 0;
    double fastest = 0;
    /// Mean of the latest `RecentRuns` counted runs.
    double recentMean = 0;
    double gap = 0;
};

/// When a run was ridden: its capture time (or date) in UTC.
std::optional<QDateTime> riddenAt(const RunRecord &run);
/// Every course, ridden most lately first (then most recently, then by name).
std::vector<CourseSummary> riddenMost(const TimerDatabase &db, const QDateTime &now);
/// A course's counted runs in the order ridden, marking each new best.
std::vector<Point> history(const CourseBoard &board, const std::vector<RunRecord> &runs);
/// Each sector's fastest counted time against the latest runs' mean, biggest gap first.
std::vector<SectorGap> sectorGaps(const CourseBoard &board, const std::vector<RunRecord> &runs);

} // namespace ghostrun::timer::tracks
