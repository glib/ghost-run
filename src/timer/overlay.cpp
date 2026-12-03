#include "timer/overlay.h"

#include "timer/capturetime.h"
#include "timer/database.h"
#include "timer/markers.h"
#include "timer/matching.h"
#include "timer/stats.h"
#include "timer/timing.h"

#include <QStringList>
#include <algorithm>
#include <cmath>

namespace ghostrun::timer {

SelectedRun SelectedRun::fromRun(const RunRecord &run)
{
    SelectedRun s;
    s.courseId = run.courseId;
    s.filename = run.filename;
    s.sourceFps = run.sourceFps;
    s.markers = rawMarkers(run.markerFrames);
    s.clipId = run.clipId;
    s.runDate = run.date;
    s.captureTime = run.captureTime;
    s.captureTimeSource = run.captureTimeSource;
    s.sourcePath = run.sourcePath;
    return s;
}

QString comparisonModeName(ComparisonMode mode)
{
    return mode == ComparisonMode::BestLap ? QStringLiteral("best_lap") : QStringLiteral("optimal");
}

namespace {

bool given(const std::optional<QString> &s)
{
    return s && !s->isEmpty();
}

Result<QString> selectedRunDate(const SelectedRun &selected, const RunRecord *existing)
{
    if (given(selected.runDate)) {
        return *selected.runDate;
    }
    auto t = capture_time::normalize(selected.captureTime.value_or(QString()));
    if (!t) {
        return std::unexpected(t.error());
    }
    if (*t) {
        return (*t)->left(10);
    }
    if (existing != nullptr) {
        return existing->date;
    }
    return localToday();
}

/// The time the clip is compared as of: its own, else its stored run's,
/// else the end of its date.
Result<std::optional<QString>> selectedEffectiveCaptureTime(
    const SelectedRun &selected, const RunRecord *existing)
{
    if (!given(selected.captureTime) && !given(selected.runDate) && existing != nullptr) {
        return capture_time::effective(existing->captureTime, existing->date);
    }
    auto t = capture_time::normalize(selected.captureTime.value_or(QString()));
    if (!t) {
        return std::unexpected(t.error());
    }
    if (*t) {
        return *t;
    }
    auto date = selectedRunDate(selected, existing);
    if (!date) {
        return std::unexpected(date.error());
    }
    return capture_time::fromDate(*date);
}

} // namespace

Result<OverlayPayload> overlayPayload(
    const TimerDatabase &database, const SelectedRun &selected, ComparisonMode mode)
{
    auto course = database.courseById(selected.courseId);
    if (!course) {
        return std::unexpected(course.error());
    }
    const auto snapshot = parseMarkerSnapshot(selected.markers, **course);
    if (!snapshot.ok()) {
        return fail(snapshot.message());
    }
    auto timing = computeTiming(*snapshot.snapshot, **course, selected.sourceFps);
    if (!timing) {
        return std::unexpected(timing.error());
    }
    const RunRecord *matching = findMatchingRun(
        database.runs, (*course)->id, selected.filename, snapshot.snapshot->frames, selected.clipId);
    auto asOf = selectedEffectiveCaptureTime(selected, matching);
    if (!asOf) {
        return std::unexpected(asOf.error());
    }
    StatsOptions options;
    if (matching != nullptr) {
        options.excludeRunId = matching->id;
    }
    options.asOfCaptureTime = *asOf;
    const CourseStats stats = computeCourseStats(**course, database.runs, options);
    const auto count = std::size_t(std::max<std::int64_t>((*course)->sectorCount, 0));

    std::vector<std::optional<double>> bestSectors(count);
    std::optional<double> bestLap;
    if (stats.bestLap) {
        bestSectors.clear();
        for (const auto &s : stats.bestLap->timing.sectors) {
            bestSectors.emplace_back(s.durationSeconds);
        }
        bestLap = stats.bestLap->timing.lapSeconds;
    }
    std::vector<std::optional<double>> optimalSectors;
    for (std::int64_t n = 1; n <= (*course)->sectorCount; ++n) {
        std::optional<double> v;
        // A later entry wins, as when Python built a dict.
        for (auto it = stats.fastestSectors.rbegin(); it != stats.fastestSectors.rend(); ++it) {
            if (it->sector == n) {
                v = it->durationSeconds;
                break;
            }
        }
        optimalSectors.push_back(v);
    }

    OverlayPayload p;
    p.courseId = (*course)->id;
    if (matching != nullptr) {
        p.runId = matching->id;
    }
    p.startFrame = snapshot.snapshot->frames.at(QStringLiteral("Start"));
    p.finishFrame = snapshot.snapshot->frames.at(QStringLiteral("Finish"));
    p.sourceFps = selected.sourceFps;
    p.sectorReferenceSeconds = mode == ComparisonMode::BestLap ? bestSectors : optimalSectors;
    p.markerFrames = snapshot.snapshot->frames;
    p.bestLapSeconds = bestLap;
    p.optimalLapSeconds = stats.optimalSeconds;
    p.comparisonMode = mode;
    return p;
}

double OverlayPayload::lapSeconds() const
{
    return double(finishFrame - startFrame) / sourceFps;
}

std::optional<double> OverlayPayload::lapReferenceSeconds() const
{
    return comparisonMode == ComparisonMode::BestLap ? bestLapSeconds : optimalLapSeconds;
}

QString OverlayPayload::generatedName() const
{
    const QString identity = given(runId) ? *runId : markerSnapshotHash(markerFrames);
    return QStringLiteral("%1 - %2 - %3").arg(QString::fromLatin1(GeneratedNamePrefix), courseId, identity);
}

std::vector<OverlayRow> OverlayPayload::rows() const
{
    const auto count = std::int64_t(sectorCount());
    std::vector<OverlayRow> out;
    for (std::int64_t sector = 1; sector <= count; ++sector) {
        const auto start = markerFrames.at(sectorStartMarker(sector));
        const auto end = markerFrames.at(sectorEndMarker(sector, count));
        OverlayRow row;
        row.label = QStringLiteral("S%1").arg(sector);
        row.durationSeconds = double(end - start) / sourceFps;
        if (const auto &r = sectorReferenceSeconds[std::size_t(sector - 1)]) {
            row.deltaSeconds = row.durationSeconds - *r;
        }
        row.revealFrame = end;
        out.push_back(std::move(row));
    }
    OverlayRow lap;
    lap.label = QStringLiteral("LAP");
    lap.durationSeconds = lapSeconds();
    if (const auto r = lapReferenceSeconds()) {
        lap.deltaSeconds = lap.durationSeconds - *r;
    }
    lap.revealFrame = finishFrame;
    out.push_back(std::move(lap));
    return out;
}

QString OverlayPayload::finalText() const
{
    QStringList lines { QStringLiteral("LIVE        %1").arg(duration(lapSeconds())) };
    for (const auto &row : rows()) {
        lines << QStringLiteral("%1 %2   %3")
                     .arg(row.label.leftJustified(11), duration(row.durationSeconds).rightJustified(8),
                         deltaText(row.deltaSeconds).rightJustified(7));
    }
    if (bestLapSeconds) {
        lines << QStringLiteral("BEST        %1").arg(duration(*bestLapSeconds));
    }
    if (optimalLapSeconds) {
        lines << QStringLiteral("OPTIMAL     %1").arg(duration(*optimalLapSeconds));
    }
    return lines.join(QLatin1Char('\n'));
}

double OverlayPayload::elapsedSeconds(std::int64_t frame) const
{
    return double(std::max<std::int64_t>(std::min(frame, finishFrame) - startFrame, 0)) / sourceFps;
}

std::optional<double> OverlayPayload::ghostGap(std::int64_t frame) const
{
    if (frame < startFrame) {
        return std::nullopt;
    }
    for (const auto &r : sectorReferenceSeconds) {
        if (!r) {
            return std::nullopt;
        }
    }
    frame = std::min(frame, finishFrame);
    const auto count = std::int64_t(sectorCount());
    double ghost = 0.0;
    for (std::int64_t sector = 1; sector <= count; ++sector) {
        const auto a = markerFrames.find(sectorStartMarker(sector));
        const auto b = markerFrames.find(sectorEndMarker(sector, count));
        if (a == markerFrames.end() || b == markerFrames.end()) {
            return std::nullopt;
        }
        const double reference = *sectorReferenceSeconds[std::size_t(sector - 1)];
        if (frame <= b->second || sector == count) {
            const double part = b->second > a->second
                ? std::clamp(double(frame - a->second) / double(b->second - a->second), 0.0, 1.0)
                : 1.0;
            ghost += reference * part;
            return elapsedSeconds(frame) - ghost;
        }
        ghost += reference;
    }
    return std::nullopt;
}

QString duration(double seconds)
{
    return formatDuration(std::fmax(seconds, 0.0)).value_or(QString());
}

QString deltaText(std::optional<double> delta)
{
    return delta ? formatDelta(*delta) : QStringLiteral("--.---");
}

std::array<float, 4> deltaColor(std::optional<double> delta)
{
    if (!delta) {
        return { 0.72F, 0.75F, 0.8F, 1.0F };
    }
    if (*delta < 0.0) {
        return { 0.2F, 1.0F, 0.45F, 1.0F };
    }
    if (*delta > 0.0) {
        return { 1.0F, 0.3F, 0.25F, 1.0F };
    }
    return { 1.0F, 0.76F, 0.18F, 1.0F };
}

} // namespace ghostrun::timer
