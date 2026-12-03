#pragma once

// A course's leaderboard: every run on it, ranked by lap, with sector times,
// the gap to the best lap, and why a run doesn't count if it doesn't.

#include "timer/models.h"

#include <optional>
#include <vector>

namespace ghostrun::timer {

enum class RunStatus { Counted, Ignored, NotCommitted, Invalid };

struct BoardRow {
    QString runId;
    /// When ridden: capture time in this computer's zone (`YYYY-MM-DD HH:MM`), else the date.
    QString when;
    QString filename;
    /// 1 = fastest; only counted runs are ranked.
    std::optional<std::size_t> rank;
    std::optional<double> lapSeconds;
    std::optional<double> deltaBest;
    std::vector<std::optional<double>> sectors;
    std::vector<bool> fastest;
    RunStatus status = RunStatus::Counted;
    /// Why an invalid run doesn't time this course.
    QString invalidReason;
    bool operator==(const BoardRow &) const = default;
};

struct CourseBoard {
    Course course;
    /// Counted runs fastest first, then the rest newest first.
    std::vector<BoardRow> rows;
    std::optional<std::pair<QString, double>> bestLap;
    std::optional<double> optimalSeconds;
};

CourseBoard courseBoard(const Course &course, const std::vector<RunRecord> &runs);

} // namespace ghostrun::timer
