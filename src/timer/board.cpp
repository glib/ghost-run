#include "timer/board.h"

#include "timer/capturetime.h"
#include "timer/markers.h"
#include "timer/order.h"
#include "timer/stats.h"
#include "timer/timing.h"

#include <QDateTime>
#include <QTimeZone>
#include <algorithm>

namespace ghostrun::timer {

namespace {

QString when(const RunRecord &run)
{
    // A capture time made up from the date (end of that day) says nothing more.
    if (run.captureTimeSource == QStringLiteral("date_fallback")) {
        return run.date;
    }
    if (run.captureTime) {
        if (auto n = capture_time::normalize(*run.captureTime); n && *n) {
            const QDateTime t = QDateTime::fromString(**n, Qt::ISODate);
            if (t.isValid()) {
                return t.toTimeZone(QTimeZone::systemTimeZone()).toString(QStringLiteral("yyyy-MM-dd HH:mm"));
            }
            return **n;
        }
    }
    return run.date;
}

} // namespace

CourseBoard courseBoard(const Course &course, const std::vector<RunRecord> &runs)
{
    const CourseStats stats = computeCourseStats(course, runs);
    const auto sectors = std::size_t(std::max<std::int64_t>(course.sectorCount, 0));
    std::optional<double> best;
    if (stats.bestLap) {
        best = stats.bestLap->timing.lapSeconds;
    }
    CourseBoard board;
    board.course = course;
    for (const auto &run : runs) {
        if (run.courseId != course.id) {
            continue;
        }
        BoardRow row;
        std::optional<TimingResult> timing;
        const auto snapshot = parseMarkerSnapshot(rawMarkers(run.markerFrames), course);
        if (!snapshot.ok()) {
            row.status = RunStatus::Invalid;
            row.invalidReason = snapshot.message();
        } else if (auto t = computeTiming(*snapshot.snapshot, course, run.sourceFps); !t) {
            row.status = RunStatus::Invalid;
            row.invalidReason = t.error().message;
        } else {
            timing = std::move(*t);
            row.status = !run.committed ? RunStatus::NotCommitted
                                        : (run.ignored ? RunStatus::Ignored : RunStatus::Counted);
        }
        for (std::size_t i = 0; i < sectors; ++i) {
            row.sectors.push_back(
                timing ? std::optional<double>(timing->sectors[i].durationSeconds) : std::nullopt);
            row.fastest.push_back(row.status == RunStatus::Counted && i < stats.fastestSectors.size()
                && stats.fastestSectors[i].run->id == run.id);
        }
        if (timing) {
            row.lapSeconds = timing->lapSeconds;
            if (best) {
                row.deltaBest = timing->lapSeconds - *best;
            }
        }
        row.runId = run.id;
        row.when = when(run);
        row.filename = run.filename;
        board.rows.push_back(std::move(row));
    }
    std::stable_sort(board.rows.begin(), board.rows.end(), [](const BoardRow &a, const BoardRow &b) {
        const bool ua = a.status != RunStatus::Counted;
        const bool ub = b.status != RunStatus::Counted;
        if (ua != ub) {
            return !ua;
        }
        int c = 0;
        if (a.status == RunStatus::Counted && a.lapSeconds && b.lapSeconds) {
            c = totalCmp(*a.lapSeconds, *b.lapSeconds);
            if (c == 0) {
                c = cmp3(a.when, b.when);
            }
        } else {
            c = cmp3(b.when, a.when);
        }
        if (c == 0) {
            c = cmp3(a.runId, b.runId);
        }
        return c < 0;
    });
    std::size_t rank = 0;
    for (auto &row : board.rows) {
        if (row.status == RunStatus::Counted) {
            row.rank = ++rank;
        }
    }
    if (stats.bestLap) {
        board.bestLap = std::pair { stats.bestLap->run->id, stats.bestLap->timing.lapSeconds };
    }
    board.optimalSeconds = stats.optimalSeconds;
    return board;
}

} // namespace ghostrun::timer
