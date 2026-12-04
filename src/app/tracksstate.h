#pragma once

// The Tracks page's words (were in crates/app/src/runs_page.rs and
// tracks_view.rs): a course's personal best and how long it has stood, the
// latest run against it, the target, where time is lost lately, the
// leaderboard's summary and the Strava segment line. Kept apart from the
// widgets so they can be tested on their own.

#include "base/error.h"
#include "library/strava.h"
#include "timer/board.h"
#include "timer/tracks.h"

#include <QDateTime>
#include <QString>
#include <optional>
#include <vector>

namespace ghostrun::app::trackspage {

/// A lap time as the board shows it (`2:31.400`), or "?".
QString time(double seconds);
/// A target typed like a lap time (`2:31.4`, `151.4`, `1:02:03`); empty is none.
Result<std::optional<double>> parseTarget(const QString &text);
/// How long a best has stood after `days` whole days.
QString stood(qint64 days);
/// The personal best line (rich text).
QString pbText(const timer::tracks::CourseSummary *summary, const QDateTime &now);
/// The latest run against the best (rich text; empty without one).
QString latestText(const timer::tracks::CourseSummary *summary);
/// The target and how far off it the best is (rich text).
QString targetText(std::optional<double> target, const timer::tracks::CourseSummary *summary);
/// Where the latest runs lose time against each sector's fastest (rich text;
/// empty without sectors).
QString gapsText(const std::vector<timer::tracks::SectorGap> &gaps);
/// A point's tooltip: when, its lap, and whether it was a new best.
QString pointText(const timer::tracks::Point &point);
/// Runs, sectors, best and optimal laps, and how many don't count.
QString summaryText(const timer::CourseBoard &board);
/// A course in the list, under its name: its PB and how often it's ridden lately.
QString courseDetail(const timer::tracks::CourseSummary &course);
/// A course's Strava segment: its name, the best and latest efforts and how many.
QString segmentLine(const QString &name, const std::vector<const library::strava::Effort *> &efforts);
/// "1 run", "3 runs".
QString count(std::size_t n);
/// The course to show: `current` if it's still there, else the one ridden most lately.
std::optional<QString> pickCourse(
    const timer::TimerDatabase &db, const std::optional<QString> &current, const QDateTime &now);

} // namespace ghostrun::app::trackspage
