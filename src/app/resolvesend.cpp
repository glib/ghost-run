#include "app/resolvesend.h"

#include "app/libraryworker.h"
#include "app/trackchart.h"
#include "cards/cards.h"
#include "library/hydrate.h"
#include "library/organise.h"
#include "library/probe.h"
#include "library/proxy.h"
#include "library/scan.h"
#include "library/settings.h"
#include "library/videos.h"
#include "render/job.h"
#include "timer/board.h"
#include "timer/database.h"
#include "timer/tracks.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QPainter>
#include <algorithm>

namespace ghostrun::app::resolve {

using library::Clip;
using library::Library;

namespace {

QString tr(const char *text)
{
    return QCoreApplication::translate("Resolve", text);
}

const Clip *findClip(const std::vector<Clip> &clips, const QString &path)
{
    const auto it = std::ranges::find_if(clips, [&](const Clip &c) { return c.path == path; });
    return it != clips.end() ? &*it : nullptr;
}

std::optional<QString> readyProxy(const std::vector<Clip> &clips, const QString &clip)
{
    const Clip *c = findClip(clips, clip);
    if (c != nullptr && c->proxy.kind == library::ProxyState::Kind::Ready) {
        return c->proxy.text;
    }
    return std::nullopt;
}

/// A frame number for the bridge (QJsonValue takes qint64, not long).
QJsonValue num(std::int64_t n)
{
    return {static_cast<qint64>(n)};
}

QJsonValue orNull(const std::optional<QString> &s)
{
    return s ? QJsonValue(*s) : QJsonValue(QJsonValue::Null);
}

/// The frame size as shown: rotated a quarter turn, width and height swap.
std::pair<std::uint32_t, std::uint32_t> shownSize(const library::MediaInfo &info)
{
    const int turn = ((info.rotation % 180) + 180) % 180;
    return turn == 90 ? std::pair {info.height, info.width} : std::pair {info.width, info.height};
}

/// A rendered overlay's first clip frame and its length.
Result<std::pair<std::int64_t, std::int64_t>> overlaySpan(Library &library, const Finished &item)
{
    GR_LET(rendered, library.rendered(item.runId));
    if (!rendered) {
        return fail(tr("%1's overlay isn't recorded").arg(item.runId));
    }
    auto info = library::probe::probe(item.overlay);
    if (!info || !info->frames) {
        return fail(tr("%1 can't be read").arg(item.overlay));
    }
    return std::pair {rendered->firstFrame, *info->frames};
}

Result<void> recordVideo(Library &library, const QString &name, const QJsonObject &reply,
    const std::vector<library::videos::Item> &items)
{
    GR_LET(id, library::videos::newVideo(library, name, QStringLiteral("clips")));
    GR_LET(found, library::videos::video(library, id));
    if (!found) {
        return fail(tr("the new video went missing"));
    }
    library::videos::Video video = *found;
    if (const auto p = reply.value(QStringLiteral("project")); p.isString()) {
        video.project = p.toString();
    }
    if (const auto t = reply.value(QStringLiteral("timeline")); t.isString()) {
        video.timeline = t.toString();
    }
    video.status = library::videos::Status::InResolve;
    GR_TRY(library::videos::saveVideo(library, video));
    GR_TRY(library::videos::setItems(library, id, items));
    std::vector<library::videos::Use> uses;
    uses.reserve(items.size());
    for (const auto &i : items) {
        uses.push_back({id, i.clip, i.firstFrame, i.frames});
    }
    return library::videos::setUsage(library, id, QStringLiteral("built"), uses);
}

/// A chart card's painter: the course's trend in the video palette.
cards::Chart chartOf(const timer::TimerDatabase &db, Library &library, const QString &courseId)
{
    auto course = db.courseById(courseId);
    if (!course) {
        return {};
    }
    const auto board = timer::courseBoard(**course, db.runs);
    auto points = timer::tracks::history(board, db.runs);
    const auto target = library.target(courseId).value_or(std::nullopt);
    return [points = std::move(points), target](QPainter &painter, double width, double height) {
        trackchart::draw(painter, width, height, points, target, trackchart::video());
    };
}

/// A card's file name part, as the Rust app named them.
QString cardName(library::videos::CardKind kind)
{
    switch (kind) {
    case library::videos::CardKind::End:
        return QStringLiteral("end");
    case library::videos::CardKind::Chart:
        return QStringLiteral("chart");
    case library::videos::CardKind::Title:
        break;
    }
    return QStringLiteral("title");
}

} // namespace

Result<std::pair<QString, std::optional<QString>>> ensureLocal(
    Library &library, const std::vector<Clip> &clips, const QString &clip)
{
    const auto roots = librarypage::roots();
    const Clip *known = findClip(clips, clip);
    if (known == nullptr) {
        return std::pair {clip, std::optional<QString>()};
    }
    if (!roots.onNas(known->path)) {
        return std::pair {known->path, readyProxy(clips, clip)};
    }
    if (known->local && QFileInfo(*known->local).isFile()) {
        return std::pair {*known->local, readyProxy(clips, clip)};
    }
    const library::Cancel cancel;
    GR_LET(local, library::hydrate::hydrate(*known, roots, cancel, [](double) { }));
    std::optional<QString> proxy;
    if (known->info) {
        if (auto made = library::proxy::make(local, *known->info, cancel, [](double) { })) {
            proxy = *made;
        }
    }
    Clip updated = *known;
    library::scan::place(updated, roots);
    GR_TRY(library.upsert(updated));
    return std::pair {local, proxy};
}

Result<QString> addOverlays(const Bridge &bridge, const std::vector<Finished> &items)
{
    GR_LET(library, Library::openDefault());
    GR_LET(clips, library.clips());
    QJsonArray requests;
    for (const Finished &item : items) {
        GR_LET(span, overlaySpan(library, item));
        GR_LET(local, ensureLocal(library, clips, item.clip));
        requests.append(QJsonObject {{QStringLiteral("clip"), local.first},
            {QStringLiteral("proxy"), orNull(local.second)}, {QStringLiteral("overlay"), item.overlay},
            {QStringLiteral("first_frame"), num(span.first)}, {QStringLiteral("frames"), num(span.second)}});
    }
    GR_LET(reply,
        bridge.request(QJsonObject {{QStringLiteral("command"), QStringLiteral("add_overlays")},
            {QStringLiteral("items"), requests}}));
    return describeAdded(reply);
}

Result<QString> createProject(const Bridge &bridge, const QString &name, const std::vector<Finished> &items)
{
    GR_LET(library, Library::openDefault());
    GR_LET(clips, library.clips());
    QJsonArray runs;
    std::optional<library::MediaInfo> format;
    std::vector<library::videos::Item> made;
    for (const Finished &item : items) {
        GR_LET(span, overlaySpan(library, item));
        const Clip *known = findClip(clips, item.clip);
        if (!format) {
            if (known != nullptr && known->info) {
                format = known->info;
            } else {
                GR_LET(probed, library::probe::probe(item.clip));
                format = probed;
            }
        }
        if (known != nullptr) {
            auto i = library::videos::Item::whole(*known);
            i.firstFrame = span.first;
            i.frames = span.second;
            i.timer = item.runId;
            made.push_back(std::move(i));
        }
        GR_LET(local, ensureLocal(library, clips, item.clip));
        runs.append(QJsonObject {{QStringLiteral("clip"), local.first},
            {QStringLiteral("proxy"), orNull(local.second)}, {QStringLiteral("overlay"), item.overlay},
            {QStringLiteral("first_frame"), num(span.first)}, {QStringLiteral("frames"), num(span.second)}});
    }
    if (!format) {
        return fail(tr("no runs"));
    }
    const auto [width, height] = shownSize(*format);
    GR_LET(reply,
        bridge.request(QJsonObject {{QStringLiteral("command"), QStringLiteral("new_project")},
            {QStringLiteral("name"), name}, {QStringLiteral("fps"), render::trim(format->fps())},
            {QStringLiteral("width"), static_cast<qint64>(width)},
            {QStringLiteral("height"), static_cast<qint64>(height)}, {QStringLiteral("runs"), runs}}));
    QString text = describeProject(reply, tr("run"), tr("runs"));
    if (auto recorded = recordVideo(library, name, reply, made)) {
        text += tr(" It's on the Videos page.");
    } else {
        text += tr(" It wasn't added to Videos: %1").arg(recorded.error().message);
    }
    return text;
}

Result<QString> createVideo(const Bridge &bridge, std::int64_t id, const std::optional<QString> &runDatabase,
    const std::optional<QString> &brandKit)
{
    const cards::Look look = cards::Look::load(brandKit);
    GR_LET(library, Library::openDefault());
    GR_LET(found, library::videos::video(library, id));
    if (!found) {
        return fail(tr("the video isn't in the catalog any more"));
    }
    library::videos::Video video = *found;
    GR_LET(clips, library.clips());
    GR_LET(renders, library.renders());
    const auto find = [&](const library::videos::Item &item) -> const Clip * {
        const auto byKey = std::ranges::find_if(
            clips, [&](const Clip &c) { return library::organise::key(c) == item.clip; });
        return byKey != clips.end() ? &*byKey : findClip(clips, item.path);
    };
    std::optional<library::MediaInfo> info;
    for (const auto &item : video.items) {
        if (const Clip *c = item.card ? nullptr : find(item); c != nullptr && c->info) {
            info = c->info;
            break;
        }
    }
    if (!info) {
        return fail(tr("none of its clips is in the Library"));
    }
    const auto [w, h] = shownSize(*info);
    const int width = static_cast<int>(w);
    const int height = static_cast<int>(h);
    const QString fps = QStringLiteral("%1/%2").arg(info->fpsNum).arg(info->fpsDen);
    const QString cardsDir = library::dataDir() + QStringLiteral("/cards/%1").arg(id);
    std::optional<timer::TimerDatabase> db;
    if (runDatabase) {
        if (auto loaded = timer::TimerDatabase::load(*runDatabase)) {
            db = std::move(*loaded);
        }
    }
    QJsonArray runs;
    std::vector<library::videos::Use> uses;
    QStringList missing;
    for (std::size_t index = 0; index < video.items.size(); ++index) {
        const auto &item = video.items[index];
        const QString number = QStringLiteral("%1").arg(index, 2, 10, QLatin1Char('0'));
        if (item.card) {
            cards::Chart chart;
            if (item.card->course && db) {
                chart = chartOf(*db, library, *item.card->course);
            }
            const QString file
                = QStringLiteral("%1/%2-%3.mov").arg(cardsDir, number, cardName(item.card->kind));
            GR_LET(frames, cards::make(*item.card, width, height, fps, chart, look, file));
            runs.append(
                QJsonObject {{QStringLiteral("clip"), file}, {QStringLiteral("proxy"), QJsonValue::Null},
                    {QStringLiteral("first_frame"), 0}, {QStringLiteral("frames"), num(frames)}});
            continue;
        }
        const Clip *clip = find(item);
        if (clip == nullptr) {
            missing << QFileInfo(item.path).fileName();
            continue;
        }
        GR_LET(local, ensureLocal(library, clips, clip->path));
        QJsonObject run {{QStringLiteral("clip"), local.first},
            {QStringLiteral("proxy"), orNull(local.second)},
            {QStringLiteral("first_frame"), num(item.firstFrame)},
            {QStringLiteral("frames"), num(item.frames)}};
        if (item.timer) {
            if (const auto r = renders.constFind(*item.timer);
                r != renders.constEnd() && QFileInfo::exists(r->overlay)) {
                if (auto overlay = library::probe::probe(r->overlay); overlay && overlay->frames) {
                    run.insert(QStringLiteral("overlay"), r->overlay);
                    run.insert(QStringLiteral("overlay_first_frame"), num(r->firstFrame));
                    run.insert(QStringLiteral("overlay_frames"), num(*overlay->frames));
                }
            }
        }
        if (item.caption && !item.caption->trimmed().isEmpty()) {
            const QString file = QStringLiteral("%1/%2-caption.mov").arg(cardsDir, number);
            GR_LET(frames,
                cards::makeCaption(
                    *item.caption, width, height, fps, std::max<std::int64_t>(item.frames, 1), look, file));
            run.insert(QStringLiteral("caption"), file);
            run.insert(QStringLiteral("caption_frames"), num(frames));
        }
        runs.append(run);
        uses.push_back({id, item.clip, item.firstFrame, item.frames});
    }
    GR_LET(reply,
        bridge.request(QJsonObject {{QStringLiteral("command"), QStringLiteral("new_project")},
            {QStringLiteral("name"), video.title}, {QStringLiteral("fps"), render::trim(info->fps())},
            {QStringLiteral("width"), width}, {QStringLiteral("height"), height},
            {QStringLiteral("runs"), runs}}));
    const auto project = reply.value(QStringLiteral("project"));
    const auto timeline = reply.value(QStringLiteral("timeline"));
    video.project = project.isString() ? std::optional(project.toString()) : std::nullopt;
    video.timeline = timeline.isString() ? std::optional(timeline.toString()) : std::nullopt;
    if (video.status == library::videos::Status::Planned) {
        video.status = library::videos::Status::InResolve;
    }
    GR_TRY(library::videos::saveVideo(library, video));
    GR_TRY(library::videos::setUsage(library, id, QStringLiteral("built"), uses));
    QString text = describeProject(reply, tr("clip"), tr("clips"));
    if (!missing.isEmpty()) {
        text += tr(" Not in the Library, so left out: %1.").arg(missing.join(QStringLiteral(", ")));
    }
    return text;
}

} // namespace ghostrun::app::resolve
