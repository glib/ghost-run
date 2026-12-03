#include "library/auto.h"

#include "align/align.h"
#include "align/video.h"
#include "ingest/paths.h"
#include "timer/commit.h"
#include "timer/markers.h"
#include "timer/stats.h"

#include <QFileInfo>
#include <algorithm>

namespace ghostrun::library::automarkers {

namespace paths = ingest::paths;

QStringList Placement::toCheck() const
{
    std::vector<std::pair<std::int64_t, QString>> names;
    for (const auto &[name, c] : confidence) {
        if (c < CheckBelow) {
            if (const auto it = markers.find(name); it != markers.end()) {
                names.emplace_back(it->second, name);
            }
        }
    }
    std::ranges::sort(names);
    QStringList out;
    for (const auto &n : names) {
        out << n.second;
    }
    return out;
}

QString Placement::quality() const
{
    if (matchCost < 0.3) {
        return QStringLiteral("good");
    }
    return matchCost < PoorMatch ? QStringLiteral("fair") : QStringLiteral("poor");
}

QString footage(const Clip &clip)
{
    return clip.framesFrom();
}

std::optional<Clip> runClip(const timer::RunRecord &run, const std::vector<Clip> &clips)
{
    if (run.sourcePath && !run.sourcePath->isEmpty()) {
        const QString &path = *run.sourcePath;
        // Timed on the clip, or on a NAS original's local copy.
        for (const Clip &c : clips) {
            if (paths::same(c.path, path) || (c.local && paths::same(*c.local, path))) {
                return c;
            }
        }
        if (const QString real = QFileInfo(path).canonicalFilePath(); !real.isEmpty()) {
            for (const Clip &c : clips) {
                if (QFileInfo(c.path).canonicalFilePath() == real) {
                    return c;
                }
            }
        }
        if (QFileInfo(path).isFile()) {
            Clip c;
            c.path = path;
            return c;
        }
    }
    for (const Clip &c : clips) {
        if (timer::originalName(c.name()) == run.filename) {
            return c;
        }
    }
    return std::nullopt;
}

Result<std::optional<Reference>> reference(const timer::TimerDatabase &db, const timer::Course &course,
    Library &library, const std::vector<Clip> &clips)
{
    GR_LET(chosen, library.reference(course.id));
    const auto stats = timer::computeCourseStats(course, db.runs);
    std::vector<std::pair<const timer::RunRecord *, double>> runs;
    runs.reserve(stats.eligibleRuns.size());
    for (const auto &r : stats.eligibleRuns) {
        runs.emplace_back(r.run, r.timing.lapSeconds);
    }
    std::ranges::stable_sort(
        runs, [](const auto &a, const auto &b) { return std::is_lt(std::strong_order(a.second, b.second)); });
    if (chosen) {
        const auto it = std::ranges::find_if(runs, [&](const auto &r) { return r.first->id == *chosen; });
        if (it != runs.end()) {
            const auto first = *it;
            runs.erase(it);
            runs.insert(runs.begin(), first);
        }
    }
    GR_LET(names, timer::expectedMarkerNames(course));
    for (const auto &[run, lap] : runs) {
        const auto clip = runClip(*run, clips);
        if (!clip) {
            continue;
        }
        const auto snapshot = timer::parseMarkerSnapshot(timer::rawMarkers(run->markerFrames), course);
        if (!snapshot.ok()) {
            continue;
        }
        Reference r;
        r.courseId = course.id;
        r.runId = run->id;
        r.lapSeconds = lap;
        r.footage = footage(*clip);
        for (const QString &n : names) {
            r.markers.emplace_back(n, snapshot.snapshot->frames.at(n));
        }
        r.chosen = chosen == run->id;
        return std::optional<Reference>(std::move(r));
    }
    return std::optional<Reference>();
}

Result<std::vector<Reference>> references(
    const timer::TimerDatabase &db, Library &library, const std::vector<Clip> &clips)
{
    std::vector<Reference> out;
    for (const timer::Course &course : db.courses) {
        GR_LET(r, reference(db, course, library, clips));
        if (r) {
            out.push_back(std::move(*r));
        }
    }
    return out;
}

Result<Placement> place(
    const Reference &reference, const QString &footage, const std::optional<QString> &cache)
{
    GR_LET(referenceFrames,
        withContext(align::readFrames(reference.footage, cache),
            QStringLiteral("reading the reference run %1 (%2)").arg(reference.runId, reference.footage)));
    GR_LET(clipFrames, align::readFrames(footage, cache));
    GR_LET(alignment, align::align(referenceFrames, reference.markers, clipFrames));
    Placement p;
    p.courseId = reference.courseId;
    p.referenceRun = reference.runId;
    for (const auto &m : alignment.markers) {
        p.markers[m.name] = m.frame;
        p.confidence[m.name] = m.confidence;
    }
    p.matchCost = alignment.matchCost;
    return p;
}

Result<std::vector<Placement>> matchCourses(
    const std::vector<Reference> &references, const QString &footage, const std::optional<QString> &cache)
{
    if (references.empty()) {
        return fail(QStringLiteral(
            "no course has a run to match against yet: time one run on each course by hand first"));
    }
    std::vector<Placement> placements;
    std::optional<Error> firstError;
    for (const Reference &reference : references) {
        auto p = place(reference, footage, cache);
        if (p) {
            placements.push_back(std::move(*p));
        } else if (!firstError) {
            firstError = p.error();
        }
    }
    if (placements.empty()) {
        return std::unexpected(*firstError);
    }
    std::ranges::stable_sort(placements, [](const Placement &a, const Placement &b) {
        return std::is_lt(std::strong_order(a.matchCost, b.matchCost));
    });
    return placements;
}

std::optional<QString> cacheDir()
{
    return align::defaultCacheDir();
}

} // namespace ghostrun::library::automarkers
