#include "app/renderqueue.h"

#include "app/libraryworker.h"
#include "library/auto.h"
#include "library/overlays.h"
#include "render/encode.h"
#include "render/job.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <algorithm>

namespace ghostrun::app::renders {

namespace {

QString tr(const char *text)
{
    return QCoreApplication::translate("JobsDrawer", text);
}

const timer::RunRecord *findRun(const timer::TimerDatabase &db, const QString &id)
{
    const auto it = std::ranges::find_if(db.runs, [&](const timer::RunRecord &r) { return r.id == id; });
    return it != db.runs.end() ? &*it : nullptr;
}

} // namespace

void queue(std::vector<Item> &items, const QStringList &ids, const std::optional<timer::TimerDatabase> &db)
{
    for (const QString &id : ids) {
        const auto it = std::ranges::find_if(items, [&](const Item &i) { return i.runId == id; });
        if (it != items.end()) {
            if (it->status != Status::Rendering) {
                it->status = Status::Queued;
                it->detail.clear();
            }
            continue;
        }
        Item item;
        item.runId = id;
        if (db) {
            if (const auto *run = findRun(*db, id)) {
                if (auto course = db->courseById(run->courseId)) {
                    item.course = (*course)->name;
                }
            }
        }
        items.push_back(std::move(item));
    }
}

QString wantedFingerprint(const timer::RunRecord &run, bool ghost)
{
    const QString fp = run.fingerprint.value_or(QString());
    return ghost ? fp + QStringLiteral("+ghost") : fp;
}

bool isCurrent(const library::Rendered &done, const timer::RunRecord &run, bool ghost)
{
    return QFileInfo::exists(done.overlay) && done.fingerprint == wantedFingerprint(run, ghost);
}

QStringList unrendered(
    const timer::TimerDatabase &db, const QHash<QString, library::Rendered> &renders, bool ghost)
{
    QStringList out;
    for (const timer::RunRecord &r : db.runs) {
        if (!r.committed || r.ignored) {
            continue;
        }
        const auto done = renders.constFind(r.id);
        if (done == renders.constEnd() || !isCurrent(*done, r, ghost)) {
            out << r.id;
        }
    }
    return out;
}

std::pair<std::vector<library::Rendered>, QStringList> splitRendered(const QStringList &ids,
    const timer::TimerDatabase &db, const QHash<QString, library::Rendered> &renders, bool ghost)
{
    std::vector<library::Rendered> ready;
    QStringList stale;
    for (const QString &id : ids) {
        const auto *run = findRun(db, id);
        const auto done = renders.constFind(id);
        if (run != nullptr && done != renders.constEnd() && isCurrent(*done, *run, ghost)) {
            ready.push_back(*done);
        } else {
            stale << id;
        }
    }
    return {ready, stale};
}

QString summary(const std::vector<Item> &items)
{
    const auto count = [&](auto pred) { return std::ranges::count_if(items, pred); };
    const auto done = count([](const Item &i) { return i.status == Status::Done; });
    const auto failed = count([](const Item &i) { return i.status == Status::Failed; });
    const auto waiting
        = count([](const Item &i) { return i.status == Status::Queued || i.status == Status::Stopped; });
    QStringList parts;
    if (done > 0) {
        parts << tr("%1 rendered").arg(done);
    }
    if (failed > 0) {
        parts << tr("%1 failed").arg(failed);
    }
    if (waiting > 0) {
        parts << tr("%1 waiting").arg(waiting);
    }
    return parts.isEmpty() ? QString() : parts.join(QStringLiteral(", ")) + QLatin1Char('.');
}

QString activityText(const std::vector<Item> &items)
{
    const auto count = [&](auto pred) { return std::ranges::count_if(items, pred); };
    const auto left
        = count([](const Item &i) { return i.status == Status::Queued || i.status == Status::Rendering; });
    const auto failed = count([](const Item &i) { return i.status == Status::Failed; });
    const auto done = count([](const Item &i) { return i.status == Status::Done; });
    if (left > 0) {
        return tr("%1 to render").arg(left);
    }
    if (failed > 0) {
        return tr("%1 failed").arg(failed);
    }
    if (done > 0) {
        return tr("%1 done").arg(done);
    }
    return {};
}

QString folderText(const library::AppSettings &settings)
{
    const QString compare = settings.comparison == library::Comparison::Optimal ? tr("the optimal lap so far")
                                                                                : tr("the best lap so far");
    const QString ghost = settings.ghost ? tr(", with the ghost") : QString();
    const QString place = settings.overlayFolder
        ? tr("go to %1").arg(QDir::toNativeSeparators(*settings.overlayFolder))
        : tr("go in an Overlays folder beside each clip");
    return tr("Overlays compare with %1%2, and %3.").arg(compare, ghost, place);
}

QString itemText(const Item &item)
{
    QString text;
    switch (item.status) {
    case Status::Queued:
        text = tr("Waiting");
        break;
    case Status::Rendering:
        text = tr("Rendering…");
        break;
    case Status::Done:
        text = item.detail;
        break;
    case Status::Failed:
        text = tr("Failed: %1").arg(item.detail);
        break;
    case Status::Stopped:
        text = tr("Stopped");
        break;
    }
    if (item.clip) {
        return QStringLiteral("%1 · %2").arg(QFileInfo(*item.clip).fileName(), text);
    }
    return text;
}

QString startsAt(const library::Rendered &rendered)
{
    return tr("Starts at clip frame %1 (timecode %2)").arg(rendered.firstFrame).arg(rendered.timecode);
}

Result<Job> prepare(const library::AppSettings &settings, const QString &runId)
{
    if (!settings.runDatabase) {
        return fail(tr("no run database is chosen (Settings)"));
    }
    auto db = timer::TimerDatabase::load(*settings.runDatabase);
    if (!db) {
        return fail(tr("the run database: %1").arg(db.error().message));
    }
    const auto *run = findRun(*db, runId);
    if (run == nullptr) {
        return fail(tr("the run is no longer in the database"));
    }
    const auto mode = settings.comparison == library::Comparison::Optimal ? timer::ComparisonMode::Optimal
                                                                          : timer::ComparisonMode::BestLap;
    auto payload = timer::overlayPayload(*db, timer::SelectedRun::fromRun(*run), mode);
    if (!payload) {
        return fail(tr("can't make its overlay: %1").arg(payload.error().message));
    }
    auto clips = library::Library::openDefault().and_then([](library::Library l) { return l.clips(); });
    if (!clips) {
        return fail(clips.error().message);
    }
    const auto clip = library::automarkers::runClip(*run, *clips);
    if (!clip) {
        return fail(tr("its clip wasn't found: add its folder in Settings, or check it's still there"));
    }
    const auto local = librarypage::roots().localCopy(clip->path);
    return Job {runId, std::move(*payload), clip->path,
        library::overlays::overlayPath(local.value_or(clip->path), settings.overlayFolder),
        wantedFingerprint(*run, settings.ghost), settings.ghost};
}

Result<library::Rendered> render(
    const Job &job, const std::atomic<bool> &cancel, const std::function<void(double)> &progress)
{
    auto info = render::probe(job.clip);
    if (!info) {
        return fail(tr("%1 can't be read: %2").arg(job.clip, info.error().message));
    }
    if (const QString dir = QFileInfo(job.out).path(); !QDir().mkpath(dir)) {
        return fail(tr("could not create %1").arg(dir));
    }
    render::Spec spec;
    spec.payload = &job.payload;
    spec.out = job.out;
    spec.source = &*info;
    spec.style.ghost = job.ghost;
    auto report = render::render(
        spec,
        [&progress](std::uint64_t done, std::uint64_t total) {
            progress(total > 0 ? static_cast<double>(done) / static_cast<double>(total) : 0);
        },
        cancel);
    if (!report) {
        return fail(report.error().kind, report.error().message);
    }
    library::Rendered rendered {job.runId, job.clip, job.out, report->first, report->timecode,
        job.fingerprint, QDateTime::currentMSecsSinceEpoch()};
    auto recorded = library::Library::openDefault().and_then(
        [&](library::Library l) { return l.setRendered(rendered); });
    if (!recorded) {
        return fail(tr("rendered, but not recorded in the library: %1").arg(recorded.error().message));
    }
    return rendered;
}

} // namespace ghostrun::app::renders
