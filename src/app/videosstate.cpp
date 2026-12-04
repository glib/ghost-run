#include "app/videosstate.h"

#include "library/hydrate.h"
#include "library/kinds.h"
#include "timer/board.h"

#include <QCoreApplication>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonObject>
#include <QSet>
#include <algorithm>
#include <cmath>
#include <tuple>

namespace ghostrun::app::videospage {

using library::Clip;
using library::Library;
using library::videos::Item;
using library::videos::OnTimeline;
using library::videos::Status;
using library::videos::Use;
using library::videos::Video;
using librarypage::plural;

namespace {

QString tr(const char *text)
{
    return QCoreApplication::translate("Videos", text);
}

QString counted(std::size_t n)
{
    return QStringLiteral("%1 %2").arg(n).arg(plural(n, tr("clip"), tr("clips")));
}

QJsonValue nullable(const std::optional<QString> &text)
{
    return text ? QJsonValue(*text) : QJsonValue(QJsonValue::Null);
}

std::vector<Use> usesOf(std::int64_t video, const std::vector<Item> &items)
{
    std::vector<Use> uses;
    uses.reserve(items.size());
    for (const Item &i : items) {
        uses.push_back(Use {video, i.clip, i.firstFrame, i.frames});
    }
    return uses;
}

} // namespace

QHash<QString, librarypage::RunInfo> countedRuns(const timer::TimerDatabase &db)
{
    QSet<QString> counted;
    for (const timer::RunRecord &r : db.runs) {
        if (r.committed && !r.ignored) {
            counted.insert(r.id);
        }
    }
    auto runs = librarypage::runsByClip(db);
    for (auto it = runs.begin(); it != runs.end();) {
        it = counted.contains(it->id) ? std::next(it) : runs.erase(it);
    }
    return runs;
}

bool matches(const QString &search, const QStringList &texts)
{
    return search.isEmpty()
        || std::ranges::any_of(texts, [&](const QString &t) { return t.toLower().contains(search); });
}

QString listLine(const Video &video, const QHash<QString, QString> &kinds)
{
    const auto n = static_cast<std::size_t>(
        std::ranges::count_if(video.items, [](const Item &i) { return !i.card.has_value(); }));
    QString text = QStringLiteral("%1 · %2").arg(library::videos::label(video.status), counted(n));
    if (const auto kind = kinds.constFind(video.kind); kind != kinds.cend()) {
        text = QStringLiteral("%1 · %2").arg(*kind, text);
    }
    return text;
}

QString itemText(const Item &item, const Clip *clip, const librarypage::RunInfo *run)
{
    QStringList parts;
    if (clip == nullptr) {
        parts << tr("not in the Library now");
    } else if (clip->recorded) {
        parts << clip->recorded->left(16);
    }
    const double fps = clip != nullptr && clip->info ? std::max(clip->info->fps(), 1.0) : 30.0;
    const auto seconds = static_cast<std::int64_t>(std::llround(static_cast<double>(item.frames) / fps));
    parts << QStringLiteral("%1:%2").arg(seconds / 60).arg(seconds % 60, 2, 10, QLatin1Char('0'));
    if (run != nullptr) {
        parts << (run->course.isEmpty() ? tr("timed") : run->course);
    }
    return parts.join(QStringLiteral(" · "));
}

QString cardText(const library::videos::Card &card)
{
    QStringList parts {card.text};
    if (!card.subtitle.isEmpty()) {
        parts << card.subtitle;
    }
    parts << tr("%1 s").arg(card.seconds);
    return parts.join(QStringLiteral(" · "));
}

QString resolveText(const Video &video, std::size_t used, bool readBack)
{
    if (!video.project || !video.timeline) {
        return tr("Not built yet");
    }
    return tr("Project %1, timeline %2 · %3 %4")
        .arg(*video.project, *video.timeline, counted(used),
            readBack ? tr("on the timeline when last read") : tr("as built"));
}

QString missingText(const QStringList &missing)
{
    if (missing.isEmpty()) {
        return {};
    }
    if (missing.size() == 1) {
        return tr(", and %1, which isn't in it").arg(missing.first());
    }
    return tr(", and %1 files that aren't in it (%2…)").arg(missing.size()).arg(missing.first());
}

bool isDate(const QString &text)
{
    return text.size() == 10 && QDate::fromString(text, Qt::ISODate).isValid();
}

Video withStatus(Video video, Status status, const QDate &today)
{
    if (status == Status::Published && !video.published) {
        video.published = today.toString(Qt::ISODate);
    }
    video.status = status;
    return video;
}

std::vector<Choice> runChoices(const timer::TimerDatabase &db)
{
    QHash<QString, double> laps;
    for (const timer::Course &c : db.courses) {
        for (const timer::BoardRow &row : timer::courseBoard(c, db.runs).rows) {
            if (row.lapSeconds) {
                laps.insert(row.runId, *row.lapSeconds);
            }
        }
    }
    std::vector<const timer::RunRecord *> runs;
    for (const timer::RunRecord &r : db.runs) {
        if (r.committed && !r.ignored) {
            runs.push_back(&r);
        }
    }
    std::ranges::stable_sort(runs, [](const timer::RunRecord *a, const timer::RunRecord *b) {
        return std::tie(b->date, b->captureTime) < std::tie(a->date, a->captureTime);
    });
    std::vector<Choice> out;
    out.reserve(runs.size());
    for (const timer::RunRecord *r : runs) {
        const auto course = db.courseById(r->courseId);
        QString text = QStringLiteral("%1 · %2").arg(course ? (*course)->name : r->courseId, r->date);
        if (const auto lap = laps.constFind(r->id); lap != laps.cend()) {
            text += QStringLiteral(" · ") + library::kinds::lapText(*lap);
        }
        out.push_back({r->id, text});
    }
    return out;
}

std::vector<Choice> courseChoices(const timer::TimerDatabase &db)
{
    std::vector<Choice> out;
    for (const timer::Course &c : db.courses) {
        const auto n = static_cast<std::size_t>(std::ranges::count_if(db.runs,
            [&](const timer::RunRecord &r) { return r.committed && !r.ignored && r.courseId == c.id; }));
        if (n > 0) {
            out.push_back({c.id,
                QStringLiteral("%1 (%2 %3)").arg(c.name).arg(n).arg(plural(n, tr("run"), tr("runs")))});
        }
    }
    return out;
}

std::vector<Choice> tagChoices(const library::organise::Catalog &catalog)
{
    std::vector<Choice> out;
    for (const auto &[tag, n] : catalog.allTags()) {
        out.push_back({tag, QStringLiteral("%1 (%2)").arg(tag, counted(n))});
    }
    return out;
}

std::vector<Choice> collectionChoices(const library::organise::Catalog &catalog)
{
    std::vector<Choice> out;
    out.reserve(catalog.collections.size());
    for (const auto &c : catalog.collections) {
        out.push_back({QString::number(c.id),
            QStringLiteral("%1 (%2)").arg(c.name, counted(static_cast<std::size_t>(c.clips.size())))});
    }
    return out;
}

std::vector<Choice> rideChoices(const library::organise::Catalog &catalog, const std::vector<Clip> &clips)
{
    std::vector<Choice> out;
    for (const auto &r : catalog.rides(clips)) {
        out.push_back({r.id,
            QStringLiteral("%1 (%2)").arg(r.title(), counted(static_cast<std::size_t>(r.clips.size())))});
    }
    return out;
}

std::vector<Choice> featureChoices(const library::organise::Catalog &catalog)
{
    std::vector<Choice> out;
    out.reserve(catalog.features.size());
    for (const auto &f : catalog.features) {
        const std::size_t n = f.attempts.size();
        out.push_back({QString::number(f.id),
            QStringLiteral("%1 (%2 %3)").arg(f.name).arg(n).arg(plural(n, tr("attempt"), tr("attempts")))});
    }
    return out;
}

Result<Read> readTimeline(const resolve::Bridge &bridge, const std::optional<QString> &project,
    const std::optional<QString> &timeline)
{
    GR_LET(reply,
        bridge.request(QJsonObject {
            {QStringLiteral("command"), QStringLiteral("read_timeline")},
            {QStringLiteral("project"), nullable(project)},
            {QStringLiteral("timeline"), nullable(timeline)},
        }));
    const QJsonValue items = reply.value(QStringLiteral("items"));
    if (!items.isArray()) {
        return fail(tr("Resolve's reply had no items"));
    }
    Read read {reply.value(QStringLiteral("project")).toString(),
        reply.value(QStringLiteral("timeline")).toString(), {}};
    for (const auto &v : items.toArray()) {
        const QJsonObject i = v.toObject();
        const QJsonValue path = i.value(QStringLiteral("path"));
        const QJsonValue first = i.value(QStringLiteral("first_frame"));
        const QJsonValue frames = i.value(QStringLiteral("frames"));
        if (path.isString() && first.isDouble() && frames.isDouble()) {
            read.found.push_back({path.toString(), first.toInteger(), frames.toInteger()});
        }
    }
    return read;
}

Result<QString> recordTimeline(const resolve::Bridge &bridge, std::int64_t id)
{
    GR_LET(library, Library::openDefault());
    GR_LET(video, library::videos::video(library, id));
    if (!video) {
        return fail(tr("that video isn't in the catalog any more"));
    }
    GR_LET(read, readTimeline(bridge, video->project, video->timeline));
    GR_LET(clips, library.clips());
    const auto [items, missing] = library::videos::matchTimeline(clips, read.found);
    const auto uses = usesOf(id, items);
    GR_TRY(library::videos::setUsage(library, id, QStringLiteral("timeline"), uses));
    return tr("Read %1: %2 from the Library%3.")
        .arg(video->timeline.value_or(tr("its timeline")), counted(uses.size()), missingText(missing));
}

Result<std::pair<std::int64_t, QString>> linkFound(
    Library &library, const QString &project, const QString &timeline, const std::vector<OnTimeline> &found)
{
    GR_LET(clips, library.clips());
    const auto [items, missing] = library::videos::matchTimeline(clips, found);
    GR_LET(videos, library::videos::videos(library));
    const auto existing = std::ranges::find_if(
        videos, [&](const Video &v) { return v.project == project && v.timeline == timeline; });
    Video video;
    if (existing != videos.end()) {
        video = *existing;
    } else {
        GR_LET(id, library::videos::newVideo(library, timeline, QStringLiteral("clips")));
        GR_LET(made, library::videos::video(library, id));
        if (!made) {
            return fail(tr("the new video went missing"));
        }
        video = std::move(*made);
    }
    video.project = project;
    video.timeline = timeline;
    if (video.status == Status::Planned) {
        video.status = Status::InResolve;
    }
    GR_TRY(library::videos::saveVideo(library, video));
    if (video.items.empty()) {
        // Each clip once, where it first comes.
        QSet<QString> seen;
        std::vector<Item> firsts;
        for (const Item &i : items) {
            if (!seen.contains(i.clip)) {
                seen.insert(i.clip);
                firsts.push_back(i);
            }
        }
        GR_TRY(library::videos::setItems(library, video.id, firsts));
    }
    const auto uses = usesOf(video.id, items);
    GR_TRY(library::videos::setUsage(library, video.id, QStringLiteral("timeline"), uses));
    return std::pair {video.id,
        tr("Linked %1 in %2: %3 from the Library%4.")
            .arg(timeline, project, counted(uses.size()), missingText(missing))};
}

Result<std::vector<Clip>> freeableClips(Library &library, std::int64_t id, const library::Roots &roots)
{
    GR_LET(videos, library::videos::videos(library));
    GR_LET(usage, library::videos::usage(library));
    const QSet<QString> keys = library::videos::freeable(id, videos, usage);
    GR_LET(clips, library.clips());
    std::vector<Clip> out;
    for (Clip &c : clips) {
        if (keys.contains(library::organise::key(c)) && roots.onNas(c.path) && c.local
            && QFileInfo(*c.local).isFile()) {
            out.push_back(std::move(c));
        }
    }
    return out;
}

QString freeText(std::size_t clips, std::uint64_t bytes, const QString &note)
{
    const QString have = clips == 1 ? tr("One of this video's clips has a local copy")
                                    : tr("%1 of this video's clips have local copies").arg(clips);
    const QString text
        = tr("%1 here (%2) that no other unfinished video needs. The originals stay on the NAS; "
             "Copy here in the Library brings them back.")
              .arg(have, library::hydrate::sizeText(bytes));
    return note.isEmpty() ? text : note + QStringLiteral("\n\n") + text;
}

Result<std::pair<std::int64_t, QString>> linkTimeline(const resolve::Bridge &bridge)
{
    GR_LET(read, readTimeline(bridge, std::nullopt, std::nullopt));
    GR_LET(library, Library::openDefault());
    return linkFound(library, read.project, read.timeline, read.found);
}

Result<Found> findFootage(const resolve::Bridge &bridge, const library::Roots &roots, bool whole)
{
    GR_LET(reply,
        bridge.request(QJsonObject {
            {QStringLiteral("command"), QStringLiteral("list_media")},
            {QStringLiteral("whole_project"), whole},
        }));
    const QJsonValue listed = reply.value(QStringLiteral("files"));
    if (!listed.isArray()) {
        return fail(tr("Resolve's reply had no files"));
    }
    std::vector<library::relink::PoolFile> files;
    for (const auto &v : listed.toArray()) {
        const QJsonObject f = v.toObject();
        const QJsonValue path = f.value(QStringLiteral("path"));
        if (!path.isString()) {
            continue;
        }
        const QJsonValue frames = f.value(QStringLiteral("frames"));
        const QJsonValue timecode = f.value(QStringLiteral("timecode"));
        files.push_back(
            {path.toString(), frames.isDouble() ? std::optional(frames.toInteger()) : std::nullopt,
                timecode.isString() ? std::optional(timecode.toString()) : std::nullopt,
                f.value(QStringLiteral("online")).toBool()});
    }
    GR_LET(library, Library::openDefault());
    GR_LET(clips, library.clips());
    const QJsonValue timeline = reply.value(QStringLiteral("timeline"));
    return Found {reply.value(QStringLiteral("project")).toString(),
        timeline.isString() ? std::optional(timeline.toString()) : std::nullopt, whole,
        library::relink::plan(clips, roots.withOthers(library), files),
        roots.local ? library::relink::freeBytes(*roots.local) : std::nullopt, false};
}

QString planText(const Found &found)
{
    using library::hydrate::sizeText;
    const auto &plan = found.plan;
    const QString of = found.timeline && !found.whole
        ? tr("Timeline %1 in %2").arg(*found.timeline, found.project)
        : tr("Project %1").arg(found.project);
    const std::size_t copies = plan.toCopy().size();
    const std::size_t here = plan.steps.size() - copies;
    const std::size_t all = plan.steps.size() + plan.missing.size();
    QStringList lines {tr("%1 uses %2 %3 Resolve can't open now.")
            .arg(of)
            .arg(all)
            .arg(plural(all, tr("file"), tr("files")))};
    if (copies > 0) {
        lines << tr("%1 %2 on the NAS: copied here with proxies, about %3%4.")
                     .arg(copies)
                     .arg(copies == 1 ? tr("is") : tr("are"), sizeText(plan.bytes()),
                         found.free ? tr(" (%1 free)").arg(sizeText(*found.free)) : QString());
    }
    if (here > 0) {
        lines << tr("%1 %2 on this machine already.").arg(here).arg(here == 1 ? tr("is") : tr("are"));
    }
    if (!plan.steps.empty()) {
        lines << tr("Resolve is then pointed at them and the project saved.");
    }
    if (!plan.missing.empty()) {
        QStringList shown;
        for (std::size_t i = 0; i < plan.missing.size() && i < 6; ++i) {
            shown << QStringLiteral("%1: %2").arg(plan.missing.at(i).first, plan.missing.at(i).second);
        }
        if (plan.missing.size() > 6) {
            shown << tr("and %1 more").arg(plan.missing.size() - 6);
        }
        lines << tr("Not found (%1), so left as they are:\n%2")
                     .arg(plan.missing.size())
                     .arg(shown.join(QLatin1Char('\n')));
    }
    return lines.join(QStringLiteral("\n\n"));
}

QString planHeading(const Found &found)
{
    const std::size_t n = found.plan.steps.size();
    if (n == 0) {
        return tr("Nothing to bring back");
    }
    if (found.open) {
        return tr("Copy %1 %2 here and open %3?")
            .arg(n)
            .arg(plural(n, tr("clip"), tr("clips")), found.timeline.value_or(found.project));
    }
    return tr("Bring back %1 %2?").arg(n).arg(plural(n, tr("clip"), tr("clips")));
}

Result<void> openInResolve(const resolve::Bridge &bridge, const QString &project,
    const std::optional<QString> &timeline, const Progress &progress)
{
    progress(tr("Opening %1 in Resolve…").arg(project));
    GR_LET(reply,
        bridge.requestStarting(
            QJsonObject {{QStringLiteral("command"), QStringLiteral("open")},
                {QStringLiteral("project"), project}, {QStringLiteral("timeline"), nullable(timeline)}},
            progress));
    const QJsonArray notes = reply.value(QStringLiteral("notes")).toArray();
    if (!notes.isEmpty()) {
        progress(notes.first().toString());
    }
    return {};
}

Result<std::pair<std::optional<std::int64_t>, QString>> bringBack(const resolve::Bridge &bridge,
    const library::Roots &roots, const Found &found, bool proxies, const ingest::Cancel &cancel,
    const Progress &progress)
{
    GR_LET(library, Library::openDefault());
    std::vector<Clip> toCopy;
    if (proxies) {
        for (const library::relink::Step *step : found.plan.proxySteps(roots)) {
            const auto proxy = step->proxy(roots);
            if (!proxy || !QFileInfo(*proxy).isFile()) {
                toCopy.push_back(step->clip);
            }
        }
    } else {
        toCopy = found.plan.toCopy();
    }
    QStringList text;
    if (!toCopy.empty()) {
        const auto status = [&](const QString &line, double f) {
            progress(QStringLiteral("%1 · %2%").arg(line).arg(std::lround(f * 100.0)));
        };
        const auto copied = proxies ? library::hydrate::proxiesHere(library, toCopy, roots, cancel, status)
                                    : library::hydrate::copyHere(library, toCopy, roots, cancel, status);
        text << copied.text();
        if (cancel.requested()) {
            text << tr("Stopped: Resolve wasn't changed.");
            return std::pair {std::optional<std::int64_t> {}, text.join(QLatin1Char(' '))};
        }
    }
    QJsonArray files;
    for (const auto &step : found.plan.steps) {
        const QString target = step.target(roots);
        auto proxy = step.proxy(roots);
        if (proxy && !QFileInfo(*proxy).isFile()) {
            proxy.reset();
        }
        if (QFileInfo(target).isFile()) {
            files.append(QJsonObject {{QStringLiteral("path"), step.old}, {QStringLiteral("new"), target},
                {QStringLiteral("proxy"), nullable(proxy)}});
        } else if (proxies && step.atFixedPath(roots) && proxy) {
            // The original stays offline here: only its proxy is linked.
            files.append(QJsonObject {{QStringLiteral("path"), step.old},
                {QStringLiteral("new"), QJsonValue(QJsonValue::Null)}, {QStringLiteral("proxy"), *proxy}});
        }
    }
    if (found.open) {
        GR_TRY(openInResolve(bridge, found.project, found.timeline, progress));
        if (files.isEmpty()) {
            text << tr("Opened in Resolve: %1.").arg(found.project);
            return std::pair {std::optional<std::int64_t> {}, text.join(QLatin1Char(' '))};
        }
    }
    progress(tr("Pointing Resolve at the files…"));
    GR_LET(reply,
        bridge.request(QJsonObject {{QStringLiteral("command"), QStringLiteral("relink")},
            {QStringLiteral("project"), found.project}, {QStringLiteral("files"), files}}));
    const auto relinked = reply.value(QStringLiteral("relinked")).toInteger();
    const auto linked = reply.value(QStringLiteral("proxies")).toInteger();
    QString line;
    if (relinked == 0 && linked > 0) {
        line = tr("Resolve plays the proxies of %1 of them in %2: render where the originals are.")
                   .arg(linked)
                   .arg(found.project);
    } else if (linked == 0) {
        line = tr("Resolve now uses %1 of them in %2.").arg(relinked).arg(found.project);
    } else {
        line = tr("Resolve now uses %1 of them in %2, and plays the proxies of %3 more.")
                   .arg(relinked)
                   .arg(found.project)
                   .arg(linked);
    }
    QStringList notes;
    for (const auto &n : reply.value(QStringLiteral("notes")).toArray()) {
        if (n.isString()) {
            notes << n.toString();
        }
    }
    if (!notes.isEmpty()) {
        line += tr(" %1 not: %2.").arg(notes.size()).arg(notes.first());
    }
    text << line;
    if (!found.plan.missing.empty()) {
        text << tr("%1 not found in the Library.").arg(found.plan.missing.size());
    }
    if (!found.timeline || found.open) {
        return std::pair {std::optional<std::int64_t> {}, text.join(QLatin1Char(' '))};
    }
    const auto linkedVideo = linkTimeline(bridge);
    if (!linkedVideo) {
        text << tr("The timeline wasn't linked as a video: %1").arg(linkedVideo.error().message);
        return std::pair {std::optional<std::int64_t> {}, text.join(QLatin1Char(' '))};
    }
    text << linkedVideo->second;
    return std::pair {std::optional(linkedVideo->first), text.join(QLatin1Char(' '))};
}

} // namespace ghostrun::app::videospage
