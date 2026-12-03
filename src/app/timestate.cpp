#include "app/timestate.h"

#include "timer/matching.h"
#include "timer/timing.h"

#include <QCoreApplication>
#include <algorithm>
#include <cmath>

namespace ghostrun::app::timepage {

namespace {

QString tr(const char *text)
{
    return QCoreApplication::translate("TimePage", text);
}

/// Whole frames in a second, at least one.
std::int64_t perSecond(double fps)
{
    return std::max<std::int64_t>(1, std::llround(fps));
}

} // namespace

std::int64_t target(const Step &step, std::int64_t position, std::int64_t frames, double fps)
{
    switch (step.kind) {
    case Step::Kind::First:
        return 0;
    case Step::Kind::Last:
        return frames - 1;
    case Step::Kind::By:
        break;
    }
    return position + (step.seconds ? step.by * perSecond(fps) : step.by);
}

QString clock(double seconds)
{
    return timer::formatDuration(std::max(seconds, 0.0)).value_or(QString());
}

QString ordinal(std::size_t n)
{
    const char *suffix = "th";
    if (n % 100 < 11 || n % 100 > 13) {
        switch (n % 10) {
        case 1:
            suffix = "st";
            break;
        case 2:
            suffix = "nd";
            break;
        case 3:
            suffix = "rd";
            break;
        default:
            break;
        }
    }
    return QString::number(n) + QLatin1String(suffix);
}

const timer::Course *course(const State &state)
{
    if (!state.course || !state.db) {
        return nullptr;
    }
    const auto &courses = state.db->courses;
    const auto it = std::ranges::find(courses, *state.course, &timer::Course::id);
    return it == courses.end() ? nullptr : &*it;
}

std::optional<timer::Preview> currentPreview(const State &state)
{
    const timer::Course *c = course(state);
    if (c == nullptr || !state.open) {
        return std::nullopt;
    }
    return timer::preview(*c, state.db->runs, state.markers, state.open->info.fps(), state.runId);
}

std::optional<QString> keepCourse(const timer::TimerDatabase *db, const std::optional<QString> &chosen)
{
    if (db == nullptr) {
        return chosen;
    }
    const auto known = [db](const QString &id) {
        return std::ranges::find(db->courses, id, &timer::Course::id) != db->courses.end();
    };
    if (chosen && known(*chosen)) {
        return chosen;
    }
    // The course timed most recently (the last of equals, as Rust's max_by_key).
    const timer::RunRecord *latest = nullptr;
    QString latestTime;
    for (const timer::RunRecord &run : db->runs) {
        if (!known(run.courseId)) {
            continue;
        }
        QString time = timer::runOrderTime(run);
        if (latest == nullptr || time >= latestTime) {
            latest = &run;
            latestTime = std::move(time);
        }
    }
    if (latest != nullptr) {
        return latest->courseId;
    }
    if (!db->courses.empty()) {
        return db->courses.front().id;
    }
    return std::nullopt;
}

QString courseLabel(const timer::Course &course)
{
    return QStringLiteral("%1 (%2 %3)")
        .arg(course.name)
        .arg(course.sectorCount)
        .arg(course.sectorCount == 1 ? QStringLiteral("sector") : QStringLiteral("sectors"));
}

std::int64_t opened(
    State &state, Open open, const std::optional<library::Draft> &draft, const timer::RunRecord *run)
{
    state.runId = run != nullptr ? std::optional(run->id) : std::nullopt;
    if (draft) {
        state.course = draft->courseId;
        state.markers = draft->frames;
        state.confidence = draft->confidence;
        state.source = draft->source;
        state.unsaved = true;
    } else if (run != nullptr) {
        state.course = run->courseId;
        state.markers = run->markerFrames;
        state.confidence.clear();
        state.source = QStringLiteral("hand");
        state.unsaved = false;
    } else {
        state.markers.clear();
        state.confidence.clear();
        state.source = QStringLiteral("hand");
        state.unsaved = false;
    }
    const auto start = state.markers.find(QStringLiteral("Start"));
    const std::int64_t first
        = std::clamp<std::int64_t>(start == state.markers.end() ? 0 : start->second, 0, open.frames - 1);
    state.open = std::move(open);
    state.position = -1;
    return first;
}

QString openedStatus(const State &state, bool fromDraft)
{
    if (fromDraft) {
        return tr("Carrying on with the markers you placed last time (not committed yet).");
    }
    if (state.runId) {
        return tr("This clip is %1: its markers are loaded.").arg(*state.runId);
    }
    const Open &open = *state.open;
    const library::Clip &clip = open.clip;
    if (open.view == clip.path) {
        return tr("No proxy yet: frames come from the original, which is slower. Make one in the Library "
                  "for quick stepping.");
    }
    if (clip.proxy.kind == library::ProxyState::Kind::Ready && clip.proxy.text == open.view) {
        return tr("Reading frames from the proxy.");
    }
    if (clip.preview == open.view) {
        return tr("Reading frames from the catalog's preview (the original is on the NAS).");
    }
    return tr("Reading frames from the local copy.");
}

MarkerText markerText(const State &state, const QString &name)
{
    const double fps = state.open ? state.open->info.fps() : 30.0;
    MarkerText text;
    if (const auto at = state.markers.find(name); at != state.markers.end()) {
        text.subtitle = tr("frame %1 · %2").arg(at->second).arg(clock(static_cast<double>(at->second) / fps));
    } else {
        text.subtitle = tr("not set");
    }
    if (const auto sure = state.confidence.find(name); sure != state.confidence.end()) {
        text.subtitle += tr(" · auto, %1% sure").arg(std::llround(sure->second * 100.0));
        if (sure->second < library::automarkers::CheckBelow) {
            text.subtitle += tr(": check it");
            text.check = true;
        }
    }
    return text;
}

std::vector<TimingRow> timingRows(const timer::Preview &preview)
{
    std::vector<TimingRow> rows;
    // One sector is the lap: it's shown once.
    if (preview.sectors.size() > 1) {
        for (const timer::SectorPreview &sector : preview.sectors) {
            TimingRow row {tr("Sector %1").arg(sector.sector), {}, {}, sector.deltaBest, sector.fastest};
            if (sector.seconds) {
                row.time = clock(*sector.seconds);
                row.delta = sector.deltaBest ? timer::formatDelta(*sector.deltaBest) : QString();
            } else {
                row.time = sector.outOfOrder ? tr("out of order") : QStringLiteral("—");
            }
            rows.push_back(std::move(row));
        }
    }
    TimingRow lap {tr("Lap"), {}, {}, preview.deltaBest, false};
    if (preview.lapSeconds) {
        lap.time = clock(*preview.lapSeconds);
        lap.delta = preview.deltaBest ? timer::formatDelta(*preview.deltaBest) : QString();
    } else {
        lap.time = preview.lapOutOfOrder ? tr("out of order") : QStringLiteral("—");
    }
    rows.push_back(std::move(lap));
    return rows;
}

QString verdict(const timer::Preview &preview)
{
    QString text;
    if (preview.complete) {
        if (preview.rank) {
            const auto [rank, of] = *preview.rank;
            text = rank == 1 && of > 1 ? tr("Fastest lap on this course.")
                                       : tr("Would be %1 of %2 on this course.").arg(ordinal(rank)).arg(of);
        }
    } else if (preview.bestLapSeconds) {
        text = tr("Best lap here: %1.").arg(clock(*preview.bestLapSeconds));
    } else {
        text = tr("No runs on this course yet.");
    }
    const bool outOfOrder
        = preview.lapOutOfOrder || std::ranges::any_of(preview.sectors, &timer::SectorPreview::outOfOrder);
    if (outOfOrder) {
        text += tr(" Markers must go Start, S1…, Finish, in order.");
    }
    return text.trimmed();
}

QString nextLabel(const std::optional<timer::Preview> &preview)
{
    if (preview && preview->next) {
        return tr("Set %1 here").arg(*preview->next);
    }
    return tr("All markers set");
}

QString commitLabel(const State &state)
{
    if (!state.runId) {
        return tr("Commit run");
    }
    return state.unsaved ? tr("Update run") : tr("Committed");
}

QString commitTip(const State &state)
{
    return state.runId ? tr("Save these markers to %1").arg(*state.runId)
                       : tr("Save these markers as a new run");
}

bool canCommit(const State &state, const std::optional<timer::Preview> &preview)
{
    return preview && preview->complete && state.unsaved && state.db;
}

QString discardLabel(const State &state)
{
    return state.runId ? tr("Discard changes") : tr("Clear markers");
}

QString referenceText(const State &state)
{
    if (state.reference) {
        const auto &r = *state.reference;
        return tr("Reference: %1 (%2, %3)")
            .arg(r.runId, clock(r.lapSeconds), r.chosen ? tr("chosen") : tr("best lap with footage"));
    }
    if (state.db) {
        return tr("No run on this course to place markers from yet: time one by hand first.");
    }
    return {};
}

bool canUseAsReference(const State &state)
{
    if (!state.runId || !state.db || state.unsaved) {
        return false;
    }
    const bool onCourse = std::ranges::any_of(state.db->runs,
        [&](const timer::RunRecord &r) { return r.id == *state.runId && r.courseId == state.course; });
    const bool already = state.reference && state.reference->runId == *state.runId;
    return onCourse && !already;
}

void setMarker(State &state, const QString &name, std::optional<std::int64_t> frame)
{
    if (frame) {
        state.markers[name] = *frame;
    } else {
        state.markers.erase(name);
    }
    // A marker placed by hand has no confidence, and the run is now hand-timed.
    state.confidence.erase(name);
    if (state.confidence.empty()) {
        state.source = QStringLiteral("hand");
    }
    state.unsaved = true;
}

bool changeCourse(State &state, const QString &id)
{
    if (state.course == id) {
        return false;
    }
    state.course = id;
    if (const timer::Course *c = course(state)) {
        state.markers = timer::keepForCourse(state.markers, *c);
        state.unsaved = true;
    }
    return true;
}

std::optional<library::Draft> draftToKeep(const State &state)
{
    if (!state.unsaved || !state.course) {
        return std::nullopt;
    }
    return library::Draft {*state.course, state.markers, state.confidence, state.source};
}

AutoOutcome placed(const Result<library::automarkers::Placement> &result)
{
    if (!result) {
        return {std::nullopt, tr("Markers not placed: %1").arg(result.error().message)};
    }
    return {*result, {}};
}

AutoOutcome matched(const Result<std::vector<library::automarkers::Placement>> &result,
    const std::map<QString, QString> &courseNames)
{
    if (!result) {
        return {std::nullopt, tr("Markers not placed: %1").arg(result.error().message)};
    }
    if (result->empty()) {
        return {std::nullopt, tr("Markers not placed: no course has a reference run yet.")};
    }
    const auto name = [&](const QString &id) {
        const auto it = courseNames.find(id);
        return it == courseNames.end() ? id : it->second;
    };
    const auto &best = result->front();
    QString next;
    if (result->size() > 1) {
        const auto &second = result->at(1);
        next = tr(" (next closest: %1, %2)").arg(name(second.courseId)).arg(second.matchCost, 0, 'f', 2);
    }
    if (best.matchCost >= library::automarkers::PoorMatch) {
        return {std::nullopt,
            tr("No course matched well (closest: %1, %2)%3. Is the run in this clip? Pick the course and "
               "place the markers by hand.")
                .arg(name(best.courseId))
                .arg(best.matchCost, 0, 'f', 2)
                .arg(next)};
    }
    return {best, tr("Looks like %1%2. ").arg(name(best.courseId), next)};
}

std::optional<std::int64_t> usePlacement(State &state, const library::automarkers::Placement &placement)
{
    state.course = placement.courseId;
    state.markers = placement.markers;
    state.confidence = placement.confidence;
    state.source = QStringLiteral("auto");
    state.unsaved = true;
    const auto start = state.markers.find(QStringLiteral("Start"));
    return start == state.markers.end() ? std::nullopt : std::optional(start->second);
}

QString placedStatus(const QString &note, const library::automarkers::Placement &placement)
{
    const QStringList check = placement.toCheck();
    const QString advice = check.isEmpty()
        ? tr("Step through each marker to be sure, then commit.")
        : tr("Check %1 by eye, then commit.").arg(check.join(QStringLiteral(", ")));
    const QString quality = placement.quality() == QLatin1String("poor")
        ? tr("poor: is the run in this clip?")
        : placement.quality();
    return tr("%1Placed from %2: match %3 (%4). %5")
        .arg(note, placement.referenceRun, quality)
        .arg(placement.matchCost, 0, 'f', 2)
        .arg(advice);
}

QString commitStatus(const QString &id, const std::optional<timer::Preview> &preview)
{
    QString lap;
    if (preview && preview->lapSeconds) {
        const QString delta = preview->deltaBest
            ? tr(", %1 on the best").arg(timer::formatDelta(*preview->deltaBest))
            : QString();
        lap = tr(": lap %1%2").arg(clock(*preview->lapSeconds), delta);
    }
    return tr("Saved as %1%2. The previous database is in the backups folder beside it.").arg(id, lap);
}

} // namespace ghostrun::app::timepage
