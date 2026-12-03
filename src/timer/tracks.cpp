#include "timer/tracks.h"

#include "timer/matching.h"
#include "timer/order.h"

#include <QHash>
#include <QRegularExpression>
#include <QTimeZone>
#include <algorithm>

namespace ghostrun::timer::tracks {

namespace {

/// Rust's `DateTime::parse_from_rfc3339` for the forms run order times take.
std::optional<QDateTime> parseRfc3339(const QString &s)
{
    // RFC 3339 needs a full date, time and zone.
    static const QRegularExpression re(
        QStringLiteral(R"(\A\d{4}-\d{2}-\d{2}[Tt ]\d{2}:\d{2}:\d{2}(\.\d+)?([Zz]|[+-]\d{2}:\d{2})\z)"));
    if (!re.match(s).hasMatch()) {
        return std::nullopt;
    }
    QString iso = s;
    iso[10] = QLatin1Char('T');
    const QDateTime t = QDateTime::fromString(iso.toUpper(), Qt::ISODateWithMs);
    if (!t.isValid()) {
        return std::nullopt;
    }
    return t.toUTC();
}

int cmpOptTime(const std::optional<QDateTime> &a, const std::optional<QDateTime> &b)
{
    // Rust orders None before Some.
    if (!a || !b) {
        return a ? 1 : (b ? -1 : 0);
    }
    return cmp3(*a, *b);
}

} // namespace

std::optional<QDateTime> riddenAt(const RunRecord &run)
{
    return parseRfc3339(runOrderTime(run));
}

std::vector<CourseSummary> riddenMost(const TimerDatabase &db, const QDateTime &now)
{
    const QDateTime since = now.addDays(-RecentDays);
    std::vector<CourseSummary> out;
    for (const auto &course : db.courses) {
        CourseSummary s;
        s.course = course;
        std::vector<QDateTime> times;
        for (const auto &r : db.runs) {
            if (r.courseId != course.id) {
                continue;
            }
            ++s.runs;
            if (auto t = riddenAt(r)) {
                times.push_back(*t);
            }
        }
        const CourseBoard board = courseBoard(course, db.runs);
        const auto points = history(board, db.runs);
        if (board.bestLap) {
            Best b;
            b.runId = board.bestLap->first;
            b.lapSeconds = board.bestLap->second;
            if (const RunRecord *r = db.runById(b.runId)) {
                b.when = riddenAt(*r);
            }
            s.best = b;
        }
        if (!points.empty() && s.best) {
            s.latestGap = points.back().lapSeconds - s.best->lapSeconds;
        }
        s.recentRuns = std::size_t(
            std::count_if(times.begin(), times.end(), [&](const QDateTime &t) { return t >= since; }));
        if (!times.empty()) {
            s.lastRidden = *std::max_element(times.begin(), times.end());
        }
        out.push_back(std::move(s));
    }
    std::stable_sort(out.begin(), out.end(), [](const CourseSummary &a, const CourseSummary &b) {
        if (a.recentRuns != b.recentRuns) {
            return a.recentRuns > b.recentRuns;
        }
        if (const int c = cmpOptTime(b.lastRidden, a.lastRidden); c != 0) {
            return c < 0;
        }
        return a.course.name < b.course.name;
    });
    return out;
}

std::vector<Point> history(const CourseBoard &board, const std::vector<RunRecord> &runs)
{
    QHash<QString, const RunRecord *> byId;
    // The last run of an id wins, as in a Rust HashMap built by collect().
    for (const auto &r : runs) {
        byId.insert(r.id, &r);
    }
    std::vector<Point> points;
    for (const auto &row : board.rows) {
        if (row.status != RunStatus::Counted || !row.lapSeconds) {
            continue;
        }
        const RunRecord *r = byId.value(row.runId);
        if (r == nullptr) {
            continue;
        }
        const auto when = riddenAt(*r);
        if (!when) {
            continue;
        }
        points.push_back({ row.runId, *when, *row.lapSeconds, false });
    }
    std::stable_sort(points.begin(), points.end(), [](const Point &a, const Point &b) {
        if (a.when != b.when) {
            return a.when < b.when;
        }
        return a.runId < b.runId;
    });
    double best = std::numeric_limits<double>::infinity();
    for (auto &p : points) {
        if (p.lapSeconds < best) {
            best = p.lapSeconds;
            p.newBest = true;
        }
    }
    return points;
}

std::vector<SectorGap> sectorGaps(const CourseBoard &board, const std::vector<RunRecord> &runs)
{
    const auto points = history(board, runs);
    QStringList latest;
    for (auto it = points.rbegin(); it != points.rend() && std::size_t(latest.size()) < RecentRuns; ++it) {
        latest << it->runId;
    }
    std::vector<const BoardRow *> counted;
    for (const auto &r : board.rows) {
        if (r.status == RunStatus::Counted) {
            counted.push_back(&r);
        }
    }
    const auto sectors = std::size_t(std::max<std::int64_t>(board.course.sectorCount, 0));
    std::vector<SectorGap> gaps;
    for (std::size_t i = 0; i < sectors; ++i) {
        std::optional<double> fastest;
        std::vector<double> recent;
        for (const auto *r : counted) {
            if (i >= r->sectors.size() || !r->sectors[i]) {
                continue;
            }
            const double v = *r->sectors[i];
            if (!fastest || totalCmp(v, *fastest) < 0) {
                fastest = v;
            }
            if (latest.contains(r->runId)) {
                recent.push_back(v);
            }
        }
        if (!fastest || recent.empty()) {
            continue;
        }
        double sum = 0.0;
        for (double v : recent) {
            sum += v;
        }
        const double mean = sum / double(recent.size());
        gaps.push_back({ i + 1, *fastest, mean, mean - *fastest });
    }
    std::stable_sort(gaps.begin(), gaps.end(), [](const SectorGap &a, const SectorGap &b) {
        if (const int c = totalCmp(b.gap, a.gap); c != 0) {
            return c < 0;
        }
        return a.sector < b.sector;
    });
    return gaps;
}

} // namespace ghostrun::timer::tracks
