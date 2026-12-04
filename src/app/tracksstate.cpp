#include "app/tracksstate.h"

#include "timer/timing.h"

#include <QCoreApplication>
#include <QLocale>
#include <QStringList>
#include <algorithm>
#include <cmath>

namespace ghostrun::app::trackspage {

using timer::tracks::CourseSummary;

namespace {

QString tr(const char *text)
{
    return QCoreApplication::translate("TracksPage", text);
}

QString seconds3(double s)
{
    return QString::number(s, 'f', 3);
}

QString effortDay(const QDateTime &t)
{
    return QLocale::c().toString(t.date(), QStringLiteral("d MMM yyyy"));
}

} // namespace

QString time(double seconds)
{
    return timer::formatDuration(seconds).value_or(QStringLiteral("?"));
}

Result<std::optional<double>> parseTarget(const QString &text)
{
    const QString trimmed = text.trimmed();
    if (trimmed.isEmpty()) {
        return std::optional<double>();
    }
    const auto bad = [&] { return fail(tr("“%1” isn't a time: type it like 2:31.4").arg(trimmed)); };
    double seconds = 0;
    for (const QString &part : trimmed.split(QLatin1Char(':'))) {
        bool ok = false;
        const double n = part.trimmed().toDouble(&ok);
        if (!ok) {
            return bad();
        }
        seconds = seconds * 60 + n;
    }
    if (!std::isfinite(seconds) || seconds <= 0) {
        return bad();
    }
    return std::optional(seconds);
}

QString stood(qint64 days)
{
    if (days <= 0) {
        return tr("set today");
    }
    if (days == 1) {
        return tr("stood 1 day");
    }
    if (days < 60) {
        return tr("stood %1 days").arg(days);
    }
    return tr("stood %1 months").arg(days / 30);
}

QString pbText(const CourseSummary *summary, const QDateTime &now)
{
    if (summary == nullptr || !summary->best) {
        return tr("No counted runs yet");
    }
    const auto &best = *summary->best;
    QString text = tr("PB <b>%1</b>").arg(time(best.lapSeconds));
    if (best.when) {
        text += QStringLiteral(" · ") + stood(best.when->secsTo(now) / 86400);
    }
    return text;
}

QString latestText(const CourseSummary *summary)
{
    if (summary == nullptr || !summary->latestGap) {
        return {};
    }
    const double gap = *summary->latestGap;
    if (gap <= 0) {
        return tr("Latest run is your PB");
    }
    return tr("Latest <b>+%1 s</b> off your PB").arg(seconds3(gap));
}

QString targetText(std::optional<double> target, const CourseSummary *summary)
{
    if (!target) {
        return tr("No target");
    }
    const auto *best = summary != nullptr && summary->best ? &*summary->best : nullptr;
    if (best == nullptr) {
        return tr("Target %1").arg(time(*target));
    }
    if (best->lapSeconds <= *target) {
        return tr("Target %1 · <b>beaten</b>").arg(time(*target));
    }
    return tr("Target %1 · <b>%2 s</b> to go").arg(time(*target), seconds3(best->lapSeconds - *target));
}

QString gapsText(const std::vector<timer::tracks::SectorGap> &gaps)
{
    QStringList losing;
    for (const auto &g : gaps) {
        if (g.gap >= 0.005) {
            losing << QStringLiteral("S%1 +%2 s").arg(g.sector).arg(g.gap, 0, 'f', 2);
        }
    }
    if (losing.isEmpty()) {
        return gaps.empty() ? QString() : tr("Lately you're matching your fastest time in every sector.");
    }
    QString text = tr("Where you lose time lately: <b>%1</b>").arg(losing.front());
    for (qsizetype i = 1; i < losing.size(); ++i) {
        text += QStringLiteral(", ") + losing.at(i);
    }
    return text + tr(" on your fastest (mean of your last %1 runs)").arg(timer::tracks::RecentRuns);
}

QString pointText(const timer::tracks::Point &point)
{
    QString text = QStringLiteral("%1 · %2").arg(
        point.when.toLocalTime().toString(QStringLiteral("yyyy-MM-dd HH:mm")), time(point.lapSeconds));
    if (point.newBest) {
        text += tr(" · new PB");
    }
    return text;
}

QString summaryText(const timer::CourseBoard &board)
{
    const auto runs = board.rows.size();
    const auto sectors = board.course.sectorCount;
    QStringList parts {QStringLiteral("%1 %2 · %3 %4")
            .arg(runs)
            .arg(runs == 1 ? tr("run") : tr("runs"))
            .arg(sectors)
            .arg(sectors == 1 ? tr("sector") : tr("sectors"))};
    if (board.bestLap) {
        parts << tr("Best lap %1 (%2)").arg(time(board.bestLap->second), board.bestLap->first);
    }
    if (board.optimalSeconds) {
        parts << tr("Optimal %1").arg(time(*board.optimalSeconds));
    }
    const auto counted = std::ranges::count_if(
        board.rows, [](const timer::BoardRow &r) { return r.status == timer::RunStatus::Counted; });
    if (static_cast<std::size_t>(counted) < runs) {
        parts << tr("%1 not counted").arg(runs - static_cast<std::size_t>(counted));
    }
    return parts.join(QStringLiteral("  ·  "));
}

QString courseDetail(const CourseSummary &course)
{
    QStringList parts;
    if (course.best) {
        parts << tr("PB %1").arg(time(course.best->lapSeconds));
    }
    if (course.recentRuns == 0) {
        parts << (course.runs == 0 ? tr("no runs yet") : tr("not ridden lately"));
    } else if (course.recentRuns == 1) {
        parts << tr("1 run lately");
    } else {
        parts << tr("%1 runs lately").arg(course.recentRuns);
    }
    return parts.join(QStringLiteral(" · "));
}

QString segmentLine(const QString &name, const std::vector<const library::strava::Effort *> &efforts)
{
    QStringList parts {tr("Strava segment “%1”").arg(name)};
    const auto best = std::ranges::min_element(
        efforts, [](const auto *a, const auto *b) { return a->elapsedSeconds < b->elapsedSeconds; });
    if (best != efforts.end()) {
        parts << tr("best %1 (%2)").arg(time((*best)->elapsedSeconds), effortDay((*best)->startLocal));
    }
    if (!efforts.empty()) {
        const auto *latest = efforts.back();
        parts << tr("latest %1 (%2)").arg(time(latest->elapsedSeconds), effortDay(latest->startLocal));
    }
    parts << QStringLiteral("%1 %2")
                 .arg(efforts.size())
                 .arg(efforts.size() == 1 ? tr("effort") : tr("efforts"));
    return parts.join(QStringLiteral("  ·  "));
}

QString count(std::size_t n)
{
    return n == 1 ? tr("1 run") : tr("%1 runs").arg(n);
}

std::optional<QString> pickCourse(
    const timer::TimerDatabase &db, const std::optional<QString> &current, const QDateTime &now)
{
    if (current && std::ranges::any_of(db.courses, [&](const auto &c) { return c.id == *current; })) {
        return current;
    }
    const auto order = timer::tracks::riddenMost(db, now);
    if (order.empty()) {
        return std::nullopt;
    }
    return order.front().course.id;
}

} // namespace ghostrun::app::trackspage
