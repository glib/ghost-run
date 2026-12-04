// The Videos page (videosstate.h, videospage.h, resolveprojects.h; ported
// from crates/app's videos_page and resolve_projects tests): what its rows
// say, the New video dialog's choices, linking a timeline as a video, which
// local copies can go, what bringing footage back says, Resolve's projects
// as rows, and the page making, editing, publishing and deleting videos and
// listing projects in a made-up catalog.

#include "app/resolveprojects.h"
#include "app/shared.h"
#include "app/videospage.h"
#include "app/videosstate.h"
#include "library/settings.h"
#include "library/store.h"
#include "library/videos.h"
#include "timer/database.h"

#include <QDate>
#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QTest>
#include <algorithm>

using namespace ghostrun;
using namespace ghostrun::app;
using namespace ghostrun::app::videospage;
using library::Clip;
using library::videos::Item;
using library::videos::Status;
using library::videos::Video;

namespace {

library::MediaInfo info()
{
    library::MediaInfo i;
    i.codec = QStringLiteral("h264");
    i.width = 1920;
    i.height = 1080;
    i.fpsNum = 30;
    i.fpsDen = 1;
    i.frames = 2700;
    return i;
}

Clip clip(const QString &path, const QString &recorded)
{
    Clip c;
    c.path = path;
    c.size = 1000;
    c.recorded = recorded;
    c.info = info();
    return c;
}

timer::RunRecord run(const QString &id, const QString &course, const QString &date, double lap)
{
    auto r = timer::RunRecord::make(id, course, date, id + QStringLiteral(".MP4"), 30.0,
        {{QStringLiteral("Start"), 30},
            {QStringLiteral("Finish"), 30 + static_cast<std::int64_t>(lap * 30)}});
    r.captureTime = date + QStringLiteral("T10:00:00");
    return r;
}

timer::TimerDatabase database()
{
    timer::TimerDatabase db;
    db.courses.push_back({QStringLiteral("lw"), QStringLiteral("Lower Woods"), 1});
    db.courses.push_back({QStringLiteral("rd"), QStringLiteral("Ridge"), 1});
    db.runs.push_back(run(QStringLiteral("run_a"), QStringLiteral("lw"), QStringLiteral("2026-10-01"), 160));
    db.runs.push_back(
        run(QStringLiteral("run_b"), QStringLiteral("lw"), QStringLiteral("2026-11-01"), 155.4));
    auto ignored = run(QStringLiteral("run_c"), QStringLiteral("rd"), QStringLiteral("2026-11-02"), 90);
    ignored.ignored = true;
    db.runs.push_back(ignored);
    return db;
}

/// Resolve's projects: "Race day" with a timeline that's a video and a
/// working one, "Trip" with one timeline using a file not here.
std::vector<library::resolvedb::Project> projects()
{
    using library::resolvedb::Timeline;
    using library::resolvedb::TimelineItem;
    const TimelineItem a {QStringLiteral("/f/run_a.MP4"), true, 0, 300};
    const TimelineItem wide {QStringLiteral("/f/wide.MP4"), true, 30, 200};
    return {
        {QStringLiteral("Race day"), 1795550400,
            {Timeline {QStringLiteral("Edit"), 1795550400, {a, wide}},
                Timeline {QStringLiteral("Rough"), 1790971200, {a}},
                Timeline {QStringLiteral("Empty"), {}, {}}}},
        {QStringLiteral("Trip"), 1790971200,
            {Timeline {
                QStringLiteral("Trip"), {}, {TimelineItem {QStringLiteral("/gone/x.MP4"), true, 0, 10}}}}},
    };
}

} // namespace

class TestVideosPage : public QObject {
    Q_OBJECT

    QTemporaryDir m_home;

private slots:
    void initTestCase()
    {
        // Settings and the library go to a throwaway home, never the user's.
        qputenv("XDG_CONFIG_HOME", m_home.filePath(QStringLiteral("config")).toUtf8());
        qputenv("XDG_DATA_HOME", m_home.filePath(QStringLiteral("data")).toUtf8());
    }

    void rowsSayWhatAVideoIs()
    {
        Video v;
        v.title = QStringLiteral("Ridge laps");
        v.kind = QStringLiteral("trail");
        v.items
            = {Item {}, Item::ofCard({library::videos::CardKind::Title, QStringLiteral("Ridge"), {}, 3, {}})};
        QCOMPARE(listLine(v, {{QStringLiteral("trail"), QStringLiteral("Trail")}}),
            QStringLiteral("Trail · Planned · 1 clip"));
        v.kind = QStringLiteral("clips");
        v.status = Status::Published;
        QCOMPARE(listLine(v, {}), QStringLiteral("Published · 1 clip"));

        const Clip c = clip(QStringLiteral("/f/a.MP4"), QStringLiteral("2026-11-24 09:30:12"));
        Item item;
        item.frames = 1830;
        const librarypage::RunInfo r {
            QStringLiteral("run_a"), QStringLiteral("lw"), QStringLiteral("Lower Woods"), {}, {}, false};
        QCOMPARE(itemText(item, &c, &r), QStringLiteral("2026-11-24 09:30 · 1:01 · Lower Woods"));
        QCOMPARE(itemText(item, nullptr, nullptr), QStringLiteral("not in the Library now · 1:01"));
        QCOMPARE(cardText({library::videos::CardKind::End, QStringLiteral("Best"), QStringLiteral("so far"),
                     2.5, {}}),
            QStringLiteral("Best · so far · 2.5 s"));

        QCOMPARE(resolveText(v, 2, false), QStringLiteral("Not built yet"));
        v.project = QStringLiteral("P");
        v.timeline = QStringLiteral("T");
        QCOMPARE(resolveText(v, 1, true),
            QStringLiteral("Project P, timeline T · 1 clip on the timeline when last read"));
        QCOMPARE(resolveText(v, 3, false), QStringLiteral("Project P, timeline T · 3 clips as built"));

        QCOMPARE(missingText({}), QString());
        QCOMPARE(missingText({QStringLiteral("x.mp4")}), QStringLiteral(", and x.mp4, which isn't in it"));
        QCOMPARE(missingText({QStringLiteral("x.mp4"), QStringLiteral("y.mp4")}),
            QStringLiteral(", and 2 files that aren't in it (x.mp4…)"));
        QVERIFY(matches(QString(), {}));
        QVERIFY(matches(QStringLiteral("ridge"), {QStringLiteral("Ridge laps")}));
        QVERIFY(!matches(QStringLiteral("woods"), {QStringLiteral("Ridge laps")}));
    }

    void publishingDatesItOnce()
    {
        QVERIFY(isDate(QStringLiteral("2026-11-27")));
        QVERIFY(!isDate(QStringLiteral("2026-13-01")));
        QVERIFY(!isDate(QStringLiteral("27/11/2026")));
        const QDate today(2026, 12, 4);
        const Video published = withStatus(Video {}, Status::Published, today);
        QCOMPARE(published.published, std::optional(QStringLiteral("2026-12-04")));
        Video dated;
        dated.published = QStringLiteral("2026-01-02");
        QCOMPARE(withStatus(dated, Status::Published, today).published,
            std::optional(QStringLiteral("2026-01-02")));
        QCOMPARE(withStatus(Video {}, Status::InResolve, today).published, std::nullopt);
    }

    void theNewVideoDialogOffersWhatThereIs()
    {
        const auto db = database();
        QCOMPARE(runChoices(db),
            std::vector<Choice>(
                {{QStringLiteral("run_b"), QStringLiteral("Lower Woods · 2026-11-01 · 2:35.4")},
                    {QStringLiteral("run_a"), QStringLiteral("Lower Woods · 2026-10-01 · 2:40.0")}}));
        // Ridge's only run is ignored.
        QCOMPARE(courseChoices(db),
            std::vector<Choice>({{QStringLiteral("lw"), QStringLiteral("Lower Woods (2 runs)")}}));
        library::organise::Catalog catalog;
        catalog.tags.insert(QStringLiteral("k1"), {QStringLiteral("jump")});
        catalog.collections.push_back({7, QStringLiteral("Best bits"), {QStringLiteral("k1")}});
        QCOMPARE(tagChoices(catalog),
            std::vector<Choice>({{QStringLiteral("jump"), QStringLiteral("jump (1 clip)")}}));
        QCOMPARE(collectionChoices(catalog),
            std::vector<Choice>({{QStringLiteral("7"), QStringLiteral("Best bits (1 clip)")}}));
        QCOMPARE(countedRuns(db).size(), 2);
    }

    void aTimelineIsLinkedAsAVideo()
    {
        auto library = library::Library::open(m_home.filePath(QStringLiteral("link.db")));
        QVERIFY(library);
        QVERIFY(library->upsert(clip(QStringLiteral("/f/a.MP4"), QStringLiteral("2026-11-24 09:30:00"))));
        QVERIFY(library->upsert(clip(QStringLiteral("/f/b.MP4"), QStringLiteral("2026-11-24 09:40:00"))));
        const std::vector<library::videos::OnTimeline> found {{QStringLiteral("/f/a.MP4"), 0, 300},
            {QStringLiteral("/f/b.MP4"), 10, 200}, {QStringLiteral("/f/a.MP4"), 400, 100},
            {QStringLiteral("/elsewhere/music.wav"), 0, 900}};
        const auto linked = linkFound(*library, QStringLiteral("Race day"), QStringLiteral("Edit"), found);
        QVERIFY2(linked, linked ? "" : qPrintable(linked.error().message));
        QCOMPARE(linked->second,
            QStringLiteral(
                "Linked Edit in Race day: 3 clips from the Library, and music.wav, which isn't in it."));
        const auto video = library::videos::video(*library, linked->first);
        QVERIFY(video && *video);
        QCOMPARE((*video)->status, Status::InResolve);
        QCOMPARE((*video)->title, QStringLiteral("Edit"));
        // Each clip once, where it first comes.
        QCOMPARE((*video)->items.size(), 2U);
        QCOMPARE((*video)->items.at(1).firstFrame, 10);
        // Linking again finds the same video.
        const auto again = linkFound(*library, QStringLiteral("Race day"), QStringLiteral("Edit"), found);
        QVERIFY(again);
        QCOMPARE(again->first, linked->first);
        QCOMPARE(library::videos::usage(*library)->at(linked->first).size(), 3U);
    }

    void onlyNasClipsWithLocalCopiesCanBeFreed()
    {
        QTemporaryDir root;
        QVERIFY(QDir().mkpath(root.filePath(QStringLiteral("nas"))));
        QVERIFY(QDir().mkpath(root.filePath(QStringLiteral("local"))));
        library::Roots roots;
        roots.nas = root.filePath(QStringLiteral("nas"));
        roots.nasOnline = true;
        roots.local = root.filePath(QStringLiteral("local"));
        const QString copy = root.filePath(QStringLiteral("local/a.MP4"));
        QFile f(copy);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.close();
        auto library = library::Library::open(m_home.filePath(QStringLiteral("free.db")));
        QVERIFY(library);
        Clip onNas = clip(root.filePath(QStringLiteral("nas/a.MP4")), QStringLiteral("2026-11-24 09:30:00"));
        onNas.local = copy;
        QVERIFY(library->upsert(onNas));
        QVERIFY(library->upsert(clip(QStringLiteral("/f/b.MP4"), QStringLiteral("2026-11-24 09:40:00"))));
        const auto id = library::videos::newVideo(*library, QStringLiteral("V"), QStringLiteral("clips"));
        QVERIFY(id);
        auto clips = library->clips();
        QVERIFY(clips);
        std::vector<Item> items;
        for (const Clip &c : *clips) {
            items.push_back(Item::whole(c));
        }
        QVERIFY(library::videos::setItems(*library, *id, items));
        const auto free = freeableClips(*library, *id, roots);
        QVERIFY(free);
        QCOMPARE(free->size(), 1U);
        QCOMPARE(free->front().local, std::optional(copy));
        QCOMPARE(freeText(1, 2'000'000'000, QStringLiteral("Read Edit.")),
            QStringLiteral(
                "Read Edit.\n\nOne of this video's clips has a local copy here (2.0 GB) that no other "
                "unfinished video needs. The originals stay on the NAS; Copy here in the Library brings "
                "them back."));
    }

    void bringingFootageBackSaysWhatItWillDo()
    {
        Found found;
        found.project = QStringLiteral("Race day");
        found.timeline = QStringLiteral("Edit");
        found.plan.missing = {{QStringLiteral("x.MP4"), QStringLiteral("not in the Library")}};
        QCOMPARE(planHeading(found), QStringLiteral("Nothing to bring back"));
        QCOMPARE(planText(found),
            QStringLiteral(
                "Timeline Edit in Race day uses 1 file Resolve can't open now.\n\nNot found (1), so left "
                "as they are:\nx.MP4: not in the Library"));
        library::relink::Step here;
        here.old = QStringLiteral("/old/a.MP4");
        found.plan.steps = {here};
        found.plan.missing.clear();
        found.whole = true;
        QCOMPARE(planHeading(found), QStringLiteral("Bring back 1 clip?"));
        QCOMPARE(planText(found),
            QStringLiteral("Project Race day uses 1 file Resolve can't open now.\n\n1 is on this machine "
                           "already.\n\nResolve is then pointed at them and the project saved."));
        found.open = true;
        QCOMPARE(planHeading(found), QStringLiteral("Copy 1 clip here and open Edit?"));
    }

    void resolveTimelinesAreRowsWithTheirFootage()
    {
        auto library = library::Library::open(m_home.filePath(QStringLiteral("rows.db")));
        QVERIFY(library);
        QVERIFY(library->upsert(clip(QStringLiteral("/f/run_a.MP4"), QStringLiteral("2026-10-01 10:00:00"))));
        QVERIFY(library->upsert(clip(QStringLiteral("/f/wide.MP4"), QStringLiteral("2026-10-01 11:00:00"))));
        auto id
            = library::videos::newVideo(*library, QStringLiteral("Race day edit"), QStringLiteral("clips"));
        QVERIFY(id);
        auto video = library::videos::video(*library, *id);
        (*video)->project = QStringLiteral("Race day");
        (*video)->timeline = QStringLiteral("Edit");
        QVERIFY(library::videos::saveVideo(*library, **video));
        const QSet<QString> here {QStringLiteral("/f/run_a.MP4"), QStringLiteral("/f/wide.MP4")};
        const auto exists = [&](const QString &path) { return here.contains(path); };
        auto loaded = resolveprojects::rowsOf(*library, projects(), library::Roots {}, exists);
        QVERIFY2(loaded, loaded ? "" : qPrintable(loaded.error().message));
        // Newest first; timelines without files left out.
        QCOMPARE(loaded->rows.size(), 3U);
        QCOMPARE(loaded->rows.at(0).timeline, QStringLiteral("Edit"));
        QCOMPARE(loaded->rows.at(0).video, std::optional(*id));
        QCOMPARE(loaded->rows.at(0).footage.text(), QStringLiteral("footage here"));
        QCOMPARE(loaded->rows.at(1).timeline, QStringLiteral("Rough"));
        QCOMPARE(loaded->rows.at(2).project, QStringLiteral("Trip"));
        QCOMPARE(loaded->rows.at(2).modified, std::optional<std::int64_t>(1790971200));
        QCOMPARE(loaded->rows.at(2).away,
            QStringList({QStringLiteral("x.MP4: not in the Library (/gone/x.MP4)")}));
        // The linked video's usage now follows its timeline, once.
        QCOMPARE(loaded->updated, 1U);
        QCOMPARE(library::videos::usage(*library)->at(*id).size(), 2U);
        QCOMPARE(resolveprojects::rowsOf(*library, projects(), library::Roots {}, exists)->updated, 0U);
        QCOMPARE(resolveprojects::when(1795550400), QStringLiteral("2026-11-24"));
        QCOMPARE(resolveprojects::when(std::nullopt), QString());
    }

    void thePageMakesEditsAndPublishesVideos()
    {
        const QString path = m_home.filePath(QStringLiteral("runs.json"));
        QVERIFY(database().save(path).has_value());
        Shared shared;
        QVERIFY(shared.update([&](library::AppSettings &s) { s.runDatabase = path; }).has_value());
        {
            auto library = library::Library::openDefault();
            QVERIFY(library);
            QVERIFY(
                library->upsert(clip(QStringLiteral("/f/run_a.MP4"), QStringLiteral("2026-10-01 10:00:00"))));
            QVERIFY(
                library->upsert(clip(QStringLiteral("/f/wide.MP4"), QStringLiteral("2026-10-01 11:00:00"))));
        }
        VideosPage page(&shared);
        QCOMPARE(page.listed(), QStringList());
        QCOMPARE(page.selected(), std::nullopt);

        // Of clips picked later in the Library.
        const auto id = page.make(QStringLiteral("Ridge laps "), std::nullopt, QString());
        QVERIFY(id);
        QCoreApplication::processEvents();
        QCOMPARE(page.listed(), QStringList({QStringLiteral("Ridge laps\nPlanned · 0 clips")}));
        QCOMPARE(page.selected(), std::optional(*id));
        {
            auto library = library::Library::openDefault();
            auto clips = library->clips();
            std::ranges::sort(*clips, {}, &Clip::path);
            std::vector<Item> items;
            for (const Clip &c : *clips) {
                items.push_back(Item::whole(c));
            }
            items.push_back(Item::ofCard({library::videos::CardKind::End, QStringLiteral("Bye"), {}, 3, {}}));
            QVERIFY(library::videos::setItems(*library, *id, items));
        }
        shared.videosChanged();
        QCoreApplication::processEvents();
        QCOMPARE(page.items(),
            QStringList({QStringLiteral("run_a.MP4: 2026-10-01 10:00 · 1:30 · Lower Woods"),
                QStringLiteral("wide.MP4: 2026-10-01 11:00 · 1:30"), QStringLiteral("End card: Bye · 3 s")}));
        QCOMPARE(page.resolveLine(), QStringLiteral("Not built yet"));

        page.setTimer(0, true);
        page.setTimer(1, true); // not a run: no timer
        page.setCaption(1, QStringLiteral(" Attempt 3 "));
        page.moveItem(2, -1);
        page.setCard(
            1, {library::videos::CardKind::End, QStringLiteral("See you"), QStringLiteral("Soon"), 4, {}});
        QCoreApplication::processEvents();
        QCOMPARE(page.items(),
            QStringList({QStringLiteral("run_a.MP4: 2026-10-01 10:00 · 1:30 · Lower Woods · timer"),
                QStringLiteral("End card: See you · Soon · 4 s"),
                QStringLiteral("wide.MP4: 2026-10-01 11:00 · 1:30 · “Attempt 3”")}));
        page.removeItem(1);
        QCoreApplication::processEvents();
        QCOMPARE(page.items().size(), 2);

        page.setPublished(QStringLiteral("soon"));
        QCOMPARE(page.status(), QStringLiteral("Write the date as YYYY-MM-DD, e.g. 2026-11-27."));
        page.setTitle(QStringLiteral("Ridge, November"));
        page.setLink(QStringLiteral(" https://youtu.be/x "));
        page.setStatus(Status::Published);
        QCoreApplication::processEvents();
        auto opened = library::Library::openDefault();
        QVERIFY(opened);
        auto video = library::videos::video(*opened, *id);
        QVERIFY(video && *video);
        QCOMPARE((*video)->title, QStringLiteral("Ridge, November"));
        QCOMPARE((*video)->link, std::optional(QStringLiteral("https://youtu.be/x")));
        QCOMPARE((*video)->status, Status::Published);
        QCOMPARE((*video)->published, std::optional(QDate::currentDate().toString(Qt::ISODate)));

        // A kind made of a run.
        const auto trail = page.make(QString(), QStringLiteral("trail"), QStringLiteral("run_a"));
        QVERIFY2(trail, trail ? "" : qPrintable(trail.error().message));
        QCoreApplication::processEvents();
        QCOMPARE(page.selected(), std::optional(*trail));
        QCOMPARE(page.listed().size(), 2);
        QCOMPARE(page.listed().front(), QStringLiteral("Lower Woods\nTrail, no talking · Planned · 1 clip"));
        QVERIFY(!page.make(QString(), QStringLiteral("trail"), QStringLiteral("nope")));
        QVERIFY(page.status().startsWith(QStringLiteral("Not made: ")));

        // GHOST_RUN_SCREENSHOTS=<folder> saves how it looks.
        if (const QString shots = qEnvironmentVariable("GHOST_RUN_SCREENSHOTS"); !shots.isEmpty()) {
            page.resize(1100, 700);
            page.show();
            QCoreApplication::processEvents();
            QVERIFY(page.grab().save(shots + QStringLiteral("/videos.png")));
        }

        page.setSearch(QStringLiteral("november"));
        QCOMPARE(page.listed().size(), 1);
        page.setSearch(QString());
        page.select(*id);
        page.deleteShown();
        QCoreApplication::processEvents();
        QCOMPARE(page.listed().size(), 1);
        QCOMPARE(page.selected(), std::optional(*trail));

        // Resolve's projects, as if read from its database: the newest
        // project is shown, its timelines under it.
        QTRY_VERIFY(!page.reading());
        auto catalog = library::Library::openDefault();
        QVERIFY(catalog);
        const auto exists = [](const QString &) { return true; };
        page.showProjects(true);
        page.resolveRead(
            std::optional(*resolveprojects::rowsOf(*catalog, projects(), library::Roots {}, exists)));
        QCOMPARE(page.picked(), std::optional(std::pair {QStringLiteral("Race day"), QString()}));
        QCOMPARE(page.listed(),
            QStringList({QStringLiteral("Race day\n2026-11-24 · 2 timelines"),
                QStringLiteral("Trip\n2026-10-02 · footage here")}));
        if (const QString shots = qEnvironmentVariable("GHOST_RUN_SCREENSHOTS"); !shots.isEmpty()) {
            QCoreApplication::processEvents();
            QVERIFY(page.grab().save(shots + QStringLiteral("/videos-project.png")));
        }
        page.pick(QStringLiteral("Race day"), QStringLiteral("Rough"));
        QCOMPARE(
            page.picked(), std::optional(std::pair {QStringLiteral("Race day"), QStringLiteral("Rough")}));
        // Its project opens to its timelines.
        QCOMPARE(page.listed(),
            QStringList({QStringLiteral("Race day\n2026-11-24 · 2 timelines"),
                QStringLiteral("  Edit\n2026-11-24 · footage here"),
                QStringLiteral("  Rough\n2026-10-02 · footage here"),
                QStringLiteral("Trip\n2026-10-02 · footage here")}));
        page.makeVideoOf(QStringLiteral("Race day"), QStringLiteral("Rough"));
        QCOMPARE(page.picked(), std::nullopt);
        QVERIFY2(
            page.status().startsWith(QStringLiteral("Linked Rough in Race day: 1 clip from the Library")),
            qPrintable(page.status()));
        QCoreApplication::processEvents();
        QTRY_VERIFY(!page.reading());
        QCOMPARE(
            page.items(), QStringList({QStringLiteral("run_a.MP4: 2026-10-01 10:00 · 0:10 · Lower Woods")}));
        page.showProjects(false);
        QCOMPARE(page.listed().front(), QStringLiteral("Rough\nIn Resolve · 1 clip"));
    }
};

QTEST_MAIN(TestVideosPage)
#include "test_videos_page.moc"
