#include "library/videos.h"

#include "ingest/paths.h"
#include "library/organise.h"
#include "library/relink.h"

#include <QDateTime>
#include <QFileInfo>
#include <algorithm>
#include <cmath>

namespace ghostrun::library::videos {

namespace paths = ingest::paths;

QString text(Status status)
{
    switch (status) {
    case Status::InResolve:
        return QStringLiteral("in_resolve");
    case Status::Published:
        return QStringLiteral("published");
    case Status::Planned:
        break;
    }
    return QStringLiteral("planned");
}

QString label(Status status)
{
    switch (status) {
    case Status::InResolve:
        return QStringLiteral("In Resolve");
    case Status::Published:
        return QStringLiteral("Published");
    case Status::Planned:
        break;
    }
    return QStringLiteral("Planned");
}

namespace {

Status parseStatus(const QString &text)
{
    if (text == QLatin1String("in_resolve")) {
        return Status::InResolve;
    }
    return text == QLatin1String("published") ? Status::Published : Status::Planned;
}

QString kindText(CardKind kind)
{
    switch (kind) {
    case CardKind::End:
        return QStringLiteral("end");
    case CardKind::Chart:
        return QStringLiteral("chart");
    case CardKind::Title:
        break;
    }
    return QStringLiteral("title");
}

/// A path resolved through links, or nothing if it isn't there.
std::optional<QString> canonical(const QString &path)
{
    QString c = QFileInfo(path).canonicalFilePath();
    return c.isEmpty() ? std::nullopt : std::optional<QString>(std::move(c));
}

/// The clips a video counts as using: its items and its usage, except that
/// a published video with usage counts only that (its final cut).
QSet<QString> keysOf(const Video &v, const Usage &usage)
{
    QSet<QString> used;
    if (const auto it = usage.find(v.id); it != usage.end()) {
        for (const Use &u : it->second) {
            used.insert(u.clip);
        }
    }
    if (v.status == Status::Published && !used.isEmpty()) {
        return used;
    }
    for (const Item &i : v.items) {
        used.insert(i.clip);
    }
    used.remove(QString());
    return used;
}

} // namespace

QString label(CardKind kind)
{
    switch (kind) {
    case CardKind::End:
        return QStringLiteral("End card");
    case CardKind::Chart:
        return QStringLiteral("Personal bests chart");
    case CardKind::Title:
        break;
    }
    return QStringLiteral("Title card");
}

QByteArray Card::toJson() const
{
    return Json(Json::Object {
                    {QStringLiteral("kind"), kindText(kind)},
                    {QStringLiteral("text"), text},
                    {QStringLiteral("subtitle"), subtitle},
                    {QStringLiteral("seconds"), seconds},
                    {QStringLiteral("course"), orNull(course)},
                })
        .compact();
}

std::optional<Card> Card::fromJson(const QByteArray &bytes)
{
    const auto json = Json::parse(bytes);
    if (!json || json->object() == nullptr) {
        return std::nullopt;
    }
    Card c;
    const auto kind = (*json)["kind"].string();
    if (kind == QLatin1String("title")) {
        c.kind = CardKind::Title;
    } else if (kind == QLatin1String("end")) {
        c.kind = CardKind::End;
    } else if (kind == QLatin1String("chart")) {
        c.kind = CardKind::Chart;
    } else {
        return std::nullopt;
    }
    const auto t = (*json)["text"].string();
    const auto seconds = (*json)["seconds"].number();
    if (!t || !seconds) {
        return std::nullopt;
    }
    c.text = *t;
    c.seconds = *seconds;
    if (const Json *s = json->get(u"subtitle")) {
        if (!s->string()) {
            return std::nullopt;
        }
        c.subtitle = *s->string();
    }
    if (const Json *course = json->get(u"course"); course != nullptr && !course->isNull()) {
        if (!course->string()) {
            return std::nullopt;
        }
        c.course = course->string();
    }
    return c;
}

Item Item::whole(const Clip &clip)
{
    Item i;
    i.clip = organise::key(clip);
    i.path = clip.path;
    i.frames = videos::frames(clip);
    return i;
}

Item Item::ofCard(Card card)
{
    Item i;
    i.card = std::move(card);
    return i;
}

std::int64_t frames(const Clip &clip)
{
    if (!clip.info) {
        return 0;
    }
    if (clip.info->frames) {
        return *clip.info->frames;
    }
    if (clip.info->durationSeconds) {
        return static_cast<std::int64_t>(std::round(*clip.info->durationSeconds * clip.info->fps()));
    }
    return 0;
}

std::pair<std::vector<Item>, QStringList> matchTimeline(
    const std::vector<Clip> &clips, const std::vector<OnTimeline> &found)
{
    std::vector<Item> items;
    QStringList missing;
    for (const OnTimeline &f : found) {
        const QString name = relink::cameraName(f.path);
        if (name.endsWith(QLatin1String(".overlay.mov"))) {
            continue;
        }
        const auto here = canonical(f.path);
        const Clip *match = nullptr;
        for (const Clip &c : clips) {
            const bool samePath = paths::same(c.path, f.path) || (c.local && paths::same(*c.local, f.path));
            const bool sameFile
                = here && (canonical(c.path) == here || (c.local && canonical(*c.local) == here));
            if (samePath || sameFile) {
                match = &c;
                break;
            }
        }
        if (match == nullptr) {
            const Clip *only = nullptr;
            int named = 0;
            for (const Clip &c : clips) {
                if (relink::cameraName(c.path) == name) {
                    only = &c;
                    if (++named > 1) {
                        break;
                    }
                }
            }
            match = named == 1 ? only : nullptr;
        }
        if (match != nullptr) {
            Item i = Item::whole(*match);
            i.firstFrame = f.firstFrame;
            i.frames = f.frames;
            items.push_back(std::move(i));
        } else {
            missing << paths::fileName(f.path).value_or(QString());
        }
    }
    return {std::move(items), missing};
}

QHash<QString, Used> clipUses(const std::vector<Video> &videos, const Usage &usage)
{
    QHash<QString, Used> out;
    for (const Video &v : videos) {
        for (const QString &key : keysOf(v, usage)) {
            Used &e = out[key];
            if (v.status == Status::Published) {
                e.published = true;
            } else {
                e.unpublished = true;
            }
        }
    }
    return out;
}

QSet<QString> freeable(std::int64_t video, const std::vector<Video> &videos, const Usage &usage)
{
    const auto v = std::ranges::find_if(videos, [&](const Video &x) { return x.id == video; });
    if (v == videos.end()) {
        return {};
    }
    QSet<QString> needed;
    for (const Video &o : videos) {
        if (o.id != video && o.status != Status::Published) {
            needed.unite(keysOf(o, usage));
        }
    }
    QSet<QString> out;
    if (const auto it = usage.find(video); it != usage.end()) {
        for (const Use &u : it->second) {
            out.insert(u.clip);
        }
    }
    for (const Item &i : v->items) {
        out.insert(i.clip);
    }
    out.remove(QString());
    out.subtract(needed);
    return out;
}

// ---- The catalog ----

Result<std::vector<Video>> videos(Library &library)
{
    GR_LET(
        rows, library.db().query(QStringLiteral("SELECT id FROM videos ORDER BY created_ms DESC, id DESC")));
    std::vector<Video> out;
    for (const Row &r : rows) {
        GR_LET(id, r.integer(0));
        GR_LET(v, video(library, id));
        if (!v) {
            return fail(QStringLiteral("a video went missing"));
        }
        out.push_back(std::move(*v));
    }
    return out;
}

Result<std::optional<Video>> video(Library &library, std::int64_t id)
{
    Db &db = library.db();
    GR_LET(row,
        db.queryOpt(QStringLiteral("SELECT title, kind, status, project, timeline, link, published\n"
                                   "             FROM videos WHERE id = $1"),
            {id}));
    if (!row) {
        return std::optional<Video>();
    }
    Video v;
    v.id = id;
    GR_LET(title, row->text(0));
    GR_LET(kind, row->text(1));
    GR_LET(status, row->text(2));
    GR_LET(project, row->optText(3));
    GR_LET(timeline, row->optText(4));
    GR_LET(link, row->optText(5));
    GR_LET(published, row->optText(6));
    v.title = title;
    v.kind = kind;
    v.status = parseStatus(status);
    v.project = project;
    v.timeline = timeline;
    v.link = link;
    v.published = published;
    GR_LET(items,
        db.query(
            QStringLiteral("SELECT clip, path, first_frame, frames, timer, card, caption FROM video_items\n"
                           "                 WHERE video = $1 ORDER BY position"),
            {id}));
    for (const Row &r : items) {
        Item i;
        GR_LET(clip, r.text(0));
        GR_LET(path, r.text(1));
        GR_LET(first, r.integer(2));
        GR_LET(frames, r.integer(3));
        GR_LET(timer, r.optText(4));
        GR_LET(card, r.optText(5));
        GR_LET(caption, r.optText(6));
        i.clip = clip;
        i.path = library.unstored(path);
        i.firstFrame = first;
        i.frames = frames;
        i.timer = timer;
        if (card) {
            i.card = Card::fromJson(card->toUtf8());
        }
        i.caption = caption;
        v.items.push_back(std::move(i));
    }
    return std::optional<Video>(std::move(v));
}

Result<std::int64_t> newVideo(Library &library, const QString &title, const QString &kind)
{
    const QString trimmed = title.trimmed();
    if (trimmed.isEmpty()) {
        return fail(QStringLiteral("a video needs a title"));
    }
    GR_LET(id,
        library.db().queryOne(
            QStringLiteral("INSERT INTO videos (title, kind, created_ms) VALUES ($1, $2, $3) RETURNING id"),
            {trimmed, kind, QDateTime::currentMSecsSinceEpoch()}));
    return std::get<std::int64_t>(id);
}

Result<void> saveVideo(Library &library, const Video &v)
{
    if (v.title.trimmed().isEmpty()) {
        return fail(QStringLiteral("a video needs a title"));
    }
    GR_TRY(library.db().execute(
        QStringLiteral("UPDATE videos SET title = $2, kind = $3, status = $4, project = $5,\n"
                       "               timeline = $6, link = $7, published = $8\n"
                       "             WHERE id = $1"),
        {v.id, v.title.trimmed(), v.kind, text(v.status), v.project, v.timeline, v.link, v.published}));
    return {};
}

Result<void> setItems(Library &library, std::int64_t video, const std::vector<Item> &items)
{
    Db &db = library.db();
    return db.transaction([&]() -> Result<void> {
        GR_TRY(db.execute(QStringLiteral("DELETE FROM video_items WHERE video = $1"), {video}));
        for (std::size_t position = 0; position < items.size(); ++position) {
            const Item &i = items[position];
            const std::optional<QString> card
                = i.card ? std::optional<QString>(QString::fromUtf8(i.card->toJson())) : std::nullopt;
            GR_TRY(
                db.execute(QStringLiteral("INSERT INTO video_items\n"
                                          "                       (video, position, clip, path, first_frame, "
                                          "frames, timer, card, caption)\n"
                                          "                     VALUES ($1, $2, $3, $4, $5, $6, $7, $8, $9)"),
                    {video, static_cast<std::int64_t>(position), i.clip, library.stored(i.path), i.firstFrame,
                        i.frames, i.timer, card, i.caption}));
        }
        return {};
    });
}

Result<std::size_t> addItems(Library &library, std::int64_t video, const std::vector<Item> &items)
{
    GR_LET(found, videos::video(library, video));
    if (!found) {
        return fail(QStringLiteral("that video isn't in the catalog any more"));
    }
    std::vector<Item> all = std::move(found->items);
    const std::size_t before = all.size();
    for (const Item &i : items) {
        if (i.card || std::ranges::none_of(all, [&](const Item &a) { return a.clip == i.clip; })) {
            all.push_back(i);
        }
    }
    GR_TRY(setItems(library, video, all));
    return all.size() - before;
}

Result<void> deleteVideo(Library &library, std::int64_t id)
{
    Db &db = library.db();
    return db.transaction([&]() -> Result<void> {
        GR_TRY(db.execute(QStringLiteral("DELETE FROM video_usage WHERE video = $1"), {id}));
        GR_TRY(db.execute(QStringLiteral("DELETE FROM video_items WHERE video = $1"), {id}));
        GR_TRY(db.execute(QStringLiteral("DELETE FROM videos WHERE id = $1"), {id}));
        return {};
    });
}

Result<void> setUsage(
    Library &library, std::int64_t video, const QString &source, const std::vector<Use> &uses)
{
    Db &db = library.db();
    return db.transaction([&]() -> Result<void> {
        GR_TRY(db.execute(
            QStringLiteral("DELETE FROM video_usage WHERE video = $1 AND source = $2"), {video, source}));
        for (const Use &u : uses) {
            GR_TRY(db.execute(
                QStringLiteral("INSERT INTO video_usage (video, source, clip, first_frame, frames)\n"
                               "                     VALUES ($1, $2, $3, $4, $5)"),
                {video, source, u.clip, u.firstFrame, u.frames}));
        }
        return {};
    });
}

Result<std::set<std::int64_t>> readBack(Library &library)
{
    GR_LET(rows,
        library.db().query(
            QStringLiteral("SELECT DISTINCT video FROM video_usage WHERE source = 'timeline'")));
    std::set<std::int64_t> out;
    for (const Row &r : rows) {
        GR_LET(id, r.integer(0));
        out.insert(id);
    }
    return out;
}

Result<Usage> usage(Library &library)
{
    GR_LET(rows,
        library.db().query(
            QStringLiteral("SELECT video, source, clip, first_frame, frames FROM video_usage")));
    std::vector<std::pair<QString, Use>> all;
    for (const Row &r : rows) {
        GR_LET(source, r.text(1));
        GR_LET(video, r.integer(0));
        GR_LET(clip, r.text(2));
        GR_LET(first, r.integer(3));
        GR_LET(frames, r.integer(4));
        all.emplace_back(source, Use {video, clip, first, frames});
    }
    std::set<std::int64_t> read;
    for (const auto &[source, u] : all) {
        if (source == QLatin1String("timeline")) {
            read.insert(u.video);
        }
    }
    Usage out;
    for (auto &[source, u] : all) {
        const char *wanted = read.contains(u.video) ? "timeline" : "built";
        if (source == QLatin1String(wanted)) {
            out[u.video].push_back(std::move(u));
        }
    }
    return out;
}

} // namespace ghostrun::library::videos
