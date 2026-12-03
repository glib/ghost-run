// The Library page's logic (src/app/librarystate.h), ported from
// crates/app/src/library_page.rs's tests and organise_ui.rs's, plus the cell
// texts, views and panel rows the Rust page showed.

#include "app/librarystate.h"
#include "app/libraryworker.h"
#include "app/resolveprojects.h"
#include "library/proxy.h"

#include <QDir>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>
#include <mutex>

using namespace ghostrun;
using namespace ghostrun::app::librarypage;
using library::Clip;

namespace {

Clip clip(const QString &path, std::uint64_t size = 100)
{
    Clip c;
    c.path = path;
    c.size = size;
    return c;
}

library::MediaInfo info(double seconds)
{
    library::MediaInfo i;
    i.codec = QStringLiteral("h264");
    i.width = 3840;
    i.height = 2160;
    i.fpsNum = 30000;
    i.fpsDen = 1001;
    i.durationSeconds = seconds;
    return i;
}

timer::RunRecord run(const QString &id, const QString &file, std::int64_t finish, bool ignored)
{
    timer::RunRecord r = timer::RunRecord::make(id, QStringLiteral("lw"), QStringLiteral("2026-09-01"), file,
        30.0, {{QStringLiteral("Start"), 0}, {QStringLiteral("Finish"), finish}});
    r.ignored = ignored;
    return r;
}

} // namespace

class TestLibraryPage : public QObject {
    Q_OBJECT

    QTemporaryDir m_home;

private slots:
    void initTestCase()
    {
        // The catalog goes to a throwaway home, never the user's.
        qputenv("XDG_CONFIG_HOME", m_home.filePath(QStringLiteral("config")).toUtf8());
        qputenv("XDG_DATA_HOME", m_home.filePath(QStringLiteral("data")).toUtf8());
    }

    void theWorkerScansOnItsOwnThread()
    {
        QTemporaryDir footage;
        std::mutex lock;
        std::vector<Reply> replies;
        std::vector<Qt::HANDLE> threads;
        {
            Worker worker([&](Reply r) {
                const std::scoped_lock l(lock);
                replies.push_back(std::move(r));
                threads.push_back(QThread::currentThreadId());
            });
            worker.send(ScanCommand {{footage.path()}, {}, std::nullopt, false}, {});
            QTRY_VERIFY([&] {
                const std::scoped_lock l(lock);
                return !replies.empty() && std::holds_alternative<DoneReply>(replies.back());
            }());
        }
        const auto &done = std::get<DoneReply>(replies.back());
        QVERIFY(done.ok);
        QCOMPARE(done.text, QStringLiteral("0 clips found."));
        QVERIFY(std::ranges::any_of(
            replies, [](const Reply &r) { return std::holds_alternative<ClipsReply>(r); }));
        QVERIFY(threads.front() != QThread::currentThreadId());

        // Gone with commands still queued: they're stopped, not waited for.
        Worker busy([](const Reply &) { });
        for (int i = 0; i < 3; ++i) {
            busy.send(ScanCommand {{footage.path()}, {}, std::nullopt, false}, {});
        }
    }

    void keepsClipsAProjectUsesAndNamesIt()
    {
        const Clip a = clip(QStringLiteral("/nas/a.mp4"), 1);
        const Clip b = clip(QStringLiteral("/nas/b.mp4"), 1);
        const std::map<QString, QStringList> used {
            {library::organise::key(a), {QStringLiteral("Lower A-line"), QStringLiteral("Pingu")}}};
        const auto [free, note] = app::resolveprojects::keepUsed({a, b}, used);
        QCOMPARE(free.size(), std::size_t {1});
        QCOMPARE(free[0].path, b.path);
        QCOMPARE(note,
            QStringLiteral(
                " Kept 1 copy that Resolve projects saved in the last 60 days use (Lower A-line, Pingu)."));
        QCOMPARE(app::resolveprojects::keepUsed({b}, used).second, QString());
        // Without a shared catalog there's nothing to check: all pass.
        QCOMPARE(app::resolveprojects::guard({a, b}, {}).first.size(), std::size_t {2});
    }

    void scansCoverImportsFoldersToo()
    {
        library::Roots roots;
        roots.local = QStringLiteral("/local/footage");
        roots.nas = QStringLiteral("/nas/footage");
        roots.nasOnline = false;
        QCOMPARE(scanFolders({QStringLiteral("/local")}, roots), QStringList({QStringLiteral("/local")}));
        QCOMPARE(scanFolders({QStringLiteral("/loc")}, roots),
            QStringList({QStringLiteral("/loc"), QStringLiteral("/local/footage")}));
        roots.nasOnline = true;
        QCOMPARE(scanFolders({}, roots),
            QStringList({QStringLiteral("/local/footage"), QStringLiteral("/nas/footage")}));
    }

    void editingCopiesMatchRunsByTheOriginalName()
    {
        QCOMPARE(runKey(QStringLiteral("/v/GX010150.MP4.mov")), QStringLiteral("gx010150.mp4"));
        QCOMPARE(runKey(QStringLiteral("/v/GX010150.MP4")), QStringLiteral("gx010150.mp4"));
        QCOMPARE(runKey(QStringLiteral("/v/run.mov")), QStringLiteral("run.mov"));
    }

    void showsEachClipsCourseLapAndPlace()
    {
        timer::TimerDatabase db;
        db.courses.push_back({QStringLiteral("lw"), QStringLiteral("Lower Woods"), 1});
        db.runs = {
            run(QStringLiteral("r1"), QStringLiteral("A.MP4"), 300, false),
            run(QStringLiteral("r2"), QStringLiteral("B.MP4"), 270, false),
            run(QStringLiteral("r3"), QStringLiteral("C.MP4"), 240, true),
        };
        const auto runs = runsByClip(db);
        const RunInfo a = runs.value(QStringLiteral("a.mp4"));
        QCOMPARE(a.course, QStringLiteral("Lower Woods"));
        QCOMPARE(a.rank, std::optional<std::size_t>(2));
        QCOMPARE(lapText(a), QStringLiteral("0:10.000 · #2"));
        QCOMPARE(lapText(runs.value(QStringLiteral("b.mp4"))), QStringLiteral("0:09.000 · best"));
        // Ignored: its lap, no place.
        QCOMPARE(lapText(runs.value(QStringLiteral("c.mp4"))), QStringLiteral("0:08.000"));

        QVERIFY(shownIn(View {}, nullptr, false, false));
        QVERIFY(shownIn(View::of(View::Kind::Untimed), nullptr, false, false));
        QVERIFY(!shownIn(View::of(View::Kind::Untimed), &a, false, false));
        QVERIFY(shownIn(View::course(QStringLiteral("lw")), &a, false, false));
        QVERIFY(!shownIn(View::course(QStringLiteral("other")), &a, false, false));
        QVERIFY(!shownIn(View::course(QStringLiteral("lw")), nullptr, false, false));
        QVERIFY(shownIn(View::of(View::Kind::NotOnNas), &a, false, false));
        QVERIFY(!shownIn(View::of(View::Kind::NotOnNas), nullptr, true, false));
        QVERIFY(shownIn(View::of(View::Kind::Local), nullptr, true, true));
        QVERIFY(!shownIn(View::of(View::Kind::Local), nullptr, true, false));
    }

    void theTickedBarSaysHowManyAreTimed()
    {
        QCOMPARE(tickedText(1, 1), QStringLiteral("1 clip ticked · timed"));
        QCOMPARE(tickedText(3, 3), QStringLiteral("3 clips ticked · all timed"));
        QCOMPARE(tickedText(3, 2), QStringLiteral("3 clips ticked · 2 timed"));
        QCOMPARE(tickedText(2, 0), QStringLiteral("2 clips ticked · not timed yet"));
    }

    void columnsSortEmptyCellsLast()
    {
        QVERIFY(std::is_lt(textOrder(QStringLiteral("a"), QStringLiteral("B"))));
        QVERIFY(std::is_gt(textOrder(QString(), QStringLiteral("a"))));
        QVERIFY(std::is_gt(textOrder(QStringLiteral("Ready"), QStringLiteral("None"))));
        QVERIFY(std::is_lt(numberOrder(9.0, 10.0)));
        QVERIFY(std::is_gt(numberOrder(std::nullopt, 1.0)));
        QVERIFY(std::is_eq(numberOrder(std::nullopt, std::nullopt)));

        State s;
        Clip a = clip(QStringLiteral("/v/a.mp4"));
        Clip b = clip(QStringLiteral("/v/b.mp4"));
        a.info = info(30);
        // No length sorts after one; equal ones by path.
        QVERIFY(lessThan(s, a, b, CellLength));
        QVERIFY(!lessThan(s, b, a, CellLength));
        b.info = info(30);
        QVERIFY(lessThan(s, a, b, CellLength));
        a.recorded = QStringLiteral("2026-09-02 10:00:00");
        b.recorded = QStringLiteral("2026-09-01 10:00:00");
        QVERIFY(lessThan(s, b, a, CellRecorded));
    }

    void durationsReadNaturally()
    {
        QCOMPARE(duration(65.4), QStringLiteral("1:05"));
        QCOMPARE(duration(3725.0), QStringLiteral("1:02:05"));
        QCOMPARE(gb(12'345'678'901), QStringLiteral("12.3 GB"));
        QCOMPARE(shortTime(QStringLiteral("2026-08-26T20:00:00.123Z")), QStringLiteral("2026-08-26 20:00"));
    }

    void typedTagsAreSplitTrimmedAndDeduplicated()
    {
        QCOMPARE(newTags(QStringLiteral(" gear: Fox helmet, wet,, Wet , people: Sam ")),
            QStringList(
                {QStringLiteral("gear: Fox helmet"), QStringLiteral("wet"), QStringLiteral("people: Sam")}));
        QVERIFY(newTags(QStringLiteral(" , ")).isEmpty());
    }

    void viewsRoundTripThroughTheirKeys()
    {
        const std::vector<View> views {
            View {},
            View::of(View::Kind::Untimed),
            View::of(View::Kind::Released),
            View::course(QStringLiteral("lw")),
            View::ride(QStringLiteral("2026-09-01T10:00")),
            View::collection(7),
            View::tag(QStringLiteral("people: Sam")),
            View::feature(3),
        };
        for (const View &v : views) {
            QCOMPARE(viewNamed(viewKey(v)), v);
        }
        QCOMPARE(viewKey(View::collection(7)), QStringLiteral("collection:7"));
        QCOMPARE(viewNamed(QStringLiteral("collection:x")), View {});
        QCOMPARE(viewNamed(QStringLiteral("nonsense")), View {});
        QVERIFY(View::ride(QStringLiteral("r")).renamable());
        QVERIFY(!View::of(View::Kind::Picks).renamable());
    }

    void cellsSayWhatTheRustPageSaid()
    {
        State s;
        s.courses = {{QStringLiteral("lw"), QStringLiteral("Lower Woods")}};
        Clip c = clip(QStringLiteral("/footage/2026/GX010150.MP4"));
        QCOMPARE(cell(s, c, CellVideo).text, QStringLiteral("Can't read"));
        c.info = info(65.4);
        c.info->frames = 1960;
        c.recorded = QStringLiteral("2026-11-24 09:30:00");
        c.recordedSource = QStringLiteral("modified");
        QCOMPARE(cell(s, c, CellClip).text, QStringLiteral("Tue 24 Nov 2026, 09:30"));
        QCOMPARE(cell(s, c, CellRecorded).text, QStringLiteral("2026-11-24 09:30:00 *"));
        QCOMPARE(cell(s, c, CellLength).text, QStringLiteral("1:05"));
        QCOMPARE(cell(s, c, CellVideo).text, QStringLiteral("3840×2160 · 29.97 fps"));
        QCOMPARE(cell(s, c, CellVideo).tip, QString(QStringLiteral("h264 · 1960 frames")));
        QCOMPARE(cell(s, c, CellProxy).text, QStringLiteral("None"));
        QCOMPARE(cell(s, c, CellFolder).text, QStringLiteral("/footage/2026"));
        QCOMPARE(cell(s, c, CellCourse).text, QString());
        QCOMPARE(cell(s, c, CellStored).text, QString());

        s.queued.insert(c.path);
        QCOMPARE(cell(s, c, CellProxy).text, QStringLiteral("Queued"));
        s.making.insert(c.path);
        QCOMPARE(cell(s, c, CellProxy).text, QStringLiteral("Making…"));

        library::Draft d;
        d.courseId = QStringLiteral("lw");
        d.source = QStringLiteral("auto");
        s.drafted.insert(c.path, d);
        QCOMPARE(cell(s, c, CellCourse).text, QStringLiteral("Lower Woods: looks right"));
        d.source = QStringLiteral("manual");
        s.drafted.insert(c.path, d);
        QCOMPARE(cell(s, c, CellCourse).text, QStringLiteral("Lower Woods: draft"));
        s.runs.insert(QStringLiteral("gx010150.mp4"),
            RunInfo {
                QStringLiteral("r1"), QStringLiteral("lw"), QStringLiteral("Lower Woods"), 9.0, 1, false});
        QCOMPARE(cell(s, c, CellCourse).text, QStringLiteral("Lower Woods (changed)"));
        QCOMPARE(cell(s, c, CellLap).text, QStringLiteral("0:09.000 · best"));

        // Flags and tags.
        const QString key = library::organise::key(c);
        s.catalog.flags.insert(key, library::organise::Flag::Pick);
        s.catalog.tags[key] = {QStringLiteral("wet")};
        QCOMPARE(cell(s, c, CellTags).text, QStringLiteral("★ Pick · wet"));
        QVERIFY(shows(s, View::of(View::Kind::Picks), c));
        QVERIFY(!shows(s, View::of(View::Kind::Rejected), c));
        QVERIFY(shows(s, View::tag(QStringLiteral("wet")), c));
        QVERIFY(shows(s, View::of(View::Kind::Drafts), c));
        QVERIFY(shows(s, View::of(View::Kind::Unused), c));
        QCOMPARE(tagStates(s, {key, QStringLiteral("other.1")}),
            std::vector<TagState>({{QStringLiteral("wet"), false, true}}));

        // A named ride leads the clip's title.
        library::organise::Ride ride;
        ride.id = QStringLiteral("ride1");
        ride.name = QStringLiteral("Fromme laps");
        ride.clips = {key};
        s.rides.push_back(ride);
        QCOMPARE(clipTitle(s, c), QStringLiteral("Fromme laps · 09:30"));
        QVERIFY(shows(s, View::ride(QStringLiteral("ride1")), c));
    }

    void nasClipsSayWhatIsHere()
    {
        State s;
        s.roots.nas = QStringLiteral("/nas");
        s.roots.nasOnline = true;
        Clip c = clip(QStringLiteral("/nas/2026/A.MP4"), 42);
        c.info = info(10);
        QVERIFY(safe(s, c.path));
        QCOMPARE(storedTone(s, c), Tone::Good);
        QCOMPARE(cell(s, c, CellStored).text, QStringLiteral("NAS"));
        // No proxy anywhere: an empty cell with a tooltip.
        QCOMPARE(cell(s, c, CellProxy).text, QString());
        QVERIFY(cell(s, c, CellProxy).tip.has_value());
        s.nasProxies.insert(library::proxy::sharedName(c.path, c.size));
        QCOMPARE(cell(s, c, CellProxy).text, QStringLiteral("On the NAS"));
        QVERIFY(nasText(s, c).tip->contains(QStringLiteral("Proxies here brings it down")));
        QVERIFY(!shows(s, View::of(View::Kind::Local), c));
        c.proxy = library::ProxyState::ready(QStringLiteral("/local/Proxy/A.mov"));
        QCOMPARE(cell(s, c, CellStored).text, QStringLiteral("NAS · proxy here"));
        QVERIFY(shows(s, View::of(View::Kind::Local), c));
        c.local = QStringLiteral("/local/2026/A.MP4");
        QCOMPARE(cell(s, c, CellStored).text, QStringLiteral("NAS · copy here"));
        s.roots.nasOnline = false;
        QVERIFY(nasText(s, c).tip->contains(QStringLiteral("isn't mounted")));
    }

    void localClipsSayWhetherTheyAreBackedUp()
    {
        using library::backup::Backup;
        QCOMPARE(backupText(nullptr), Text {});
        Backup b;
        b.kind = Backup::Kind::OnNas;
        b.original = QStringLiteral("/nas/A.MP4");
        b.verifiedAt = QStringLiteral("2026-08-26T20:00:00.123Z");
        QCOMPARE(backupText(&b).text, QStringLiteral("Backed up"));
        QCOMPARE(
            *backupText(&b).tip, QStringLiteral("Original verified on the NAS 2026-08-26 20:00: /nas/A.MP4"));
        b.kind = Backup::Kind::Missing;
        QCOMPARE(backupText(&b).text, QStringLiteral("Missing"));

        State s;
        Clip c = clip(QStringLiteral("/v/A.MP4"));
        QVERIFY(!safe(s, c.path));
        QVERIFY(shows(s, View::of(View::Kind::NotOnNas), c));
        s.backups.insert(c.path, b);
        QCOMPARE(storedTone(s, c), Tone::Bad);
        b.kind = Backup::Kind::LocalOnly;
        s.backups.insert(c.path, b);
        QCOMPARE(storedTone(s, c), Tone::Warning);
        b.kind = Backup::Kind::IsOriginal;
        s.backups.insert(c.path, b);
        QVERIFY(safe(s, c.path));
        QVERIFY(!shows(s, View::of(View::Kind::NotOnNas), c));
    }

    void proxiesAreMadeForTickedOrReachableClips()
    {
        State s;
        s.roots.nas = QStringLiteral("/nas");
        s.roots.nasOnline = true;
        s.roots.local = QStringLiteral("/local");
        Clip here = clip(QStringLiteral("/v/A.MP4"));
        here.info = info(60);
        Clip nasOnly = clip(QStringLiteral("/nas/B.MP4"));
        nasOnly.info = info(60);
        Clip done = clip(QStringLiteral("/v/C.MP4"));
        done.info = info(60);
        done.proxy = library::ProxyState::ready(QStringLiteral("/v/Proxy/C.mov"));
        Clip unreadable = clip(QStringLiteral("/v/D.MP4"));
        s.clips = {here, nasOnly, done, unreadable};
        auto queue = proxyQueue(s);
        QCOMPARE(queue.size(), std::size_t {1});
        QCOMPARE(queue[0].path, here.path);
        // Ticked, a NAS clip gets one too.
        s.selected = {nasOnly.path};
        queue = proxyQueue(s);
        QCOMPARE(queue.size(), std::size_t {1});
        QCOMPARE(queue[0].path, nasOnly.path);
        QVERIFY(
            proxiesQuestion(queue).startsWith(QStringLiteral("1 clip, 1:00 of footage. They take about ")));
    }

    void thePanelCountsEachView()
    {
        State s;
        Clip a = clip(QStringLiteral("/v/A.MP4"));
        Clip b = clip(QStringLiteral("/v/B.MP4"));
        s.clips = {a, b};
        s.courses = {{QStringLiteral("lw"), QStringLiteral("Lower Woods")}};
        s.runs.insert(QStringLiteral("a.mp4"),
            RunInfo {
                QStringLiteral("r1"), QStringLiteral("lw"), QStringLiteral("Lower Woods"), 9.0, 1, false});
        library::organise::Collection c;
        c.id = 4;
        c.name = QStringLiteral("Race build-up");
        c.clips = {library::organise::key(b)};
        s.catalog.collections.push_back(c);
        const auto rows = panelRows(s);
        const auto find = [&](const QString &key) { return std::ranges::find(rows, key, &PanelRow::key); };
        QCOMPARE(find(QStringLiteral("all"))->count, std::size_t {2});
        QCOMPARE(find(QStringLiteral("untimed"))->count, std::size_t {1});
        QCOMPARE(find(QStringLiteral("collection:4"))->count, std::size_t {1});
        QCOMPARE(find(QStringLiteral("course:lw"))->count, std::size_t {1});
        QCOMPARE(find(QStringLiteral("course:lw"))->title, QStringLiteral("Lower Woods"));
        // Headings for the sections that have something; none for the rest.
        QVERIFY(std::ranges::any_of(rows,
            [](const PanelRow &r) { return r.key.isEmpty() && r.title == QLatin1String("Collections"); }));
        QVERIFY(std::ranges::none_of(
            rows, [](const PanelRow &r) { return r.key.isEmpty() && r.title == QLatin1String("Tags"); }));

        s.selected = {a.path, b.path};
        QCOMPARE(tickedRuns(s), QStringList({QStringLiteral("r1")}));

        // A view whose collection or course is gone goes back to All clips.
        s.view = View::collection(4);
        keepView(s);
        QCOMPARE(s.view, View::collection(4));
        s.catalog.collections.clear();
        keepView(s);
        QCOMPARE(s.view, View {});
        s.view = View::course(QStringLiteral("gone"));
        s.runsError = QStringLiteral("unreadable");
        keepView(s);
        QCOMPARE(s.view, View::course(QStringLiteral("gone")));
        s.runsError.reset();
        keepView(s);
        QCOMPARE(s.view, View {});
    }

    void scansSummariseWhatTheyFound()
    {
        library::scan::ScanReport r;
        r.found = 1;
        QCOMPARE(scanSummary(r), QStringLiteral("1 clip found."));
        r.found = 12;
        r.probed = 3;
        r.removed = 1;
        r.unreadable = 2;
        QCOMPARE(scanSummary(r), QStringLiteral("12 clips found, 3 new or changed, 1 gone, 2 unreadable."));
    }
};

QTEST_GUILESS_MAIN(TestLibraryPage)
#include "test_library_page.moc"
