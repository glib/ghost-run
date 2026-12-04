// The Time page's logic and threads (timestate.h, timeworker.h): stepping,
// courses, what each marker and the timing say, auto-markers' outcomes,
// commits' messages, and the decoder working on the newest frame asked for.

#include "app/runner.h"
#include "app/timestate.h"
#include "app/timeworker.h"
#include "timer/database.h"

#include <QTest>
#include <atomic>
#include <mutex>
#include <semaphore>

using namespace ghostrun;
using namespace ghostrun::app::timepage;
namespace automarkers = library::automarkers;

namespace {

timer::TimerDatabase database()
{
    timer::TimerDatabase db;
    db.courses.push_back({QStringLiteral("lw"), QStringLiteral("Lower Woods"), 2});
    db.courses.push_back({QStringLiteral("rd"), QStringLiteral("Ridge"), 1});
    db.runs.push_back(timer::RunRecord::make(QStringLiteral("run_2026_09_01_001"), QStringLiteral("lw"),
        QStringLiteral("2026-09-01"), QStringLiteral("A.MP4"), 30.0,
        {{QStringLiteral("Start"), 0}, {QStringLiteral("S1"), 150}, {QStringLiteral("Finish"), 300}}));
    return db;
}

Open clip(const QString &path, std::int64_t frames)
{
    Open open;
    open.clip.path = path;
    open.info.fpsNum = 30;
    open.info.fpsDen = 1;
    open.view = path;
    open.viewInfo = open.info;
    open.frames = frames;
    return open;
}

automarkers::Placement placement(const QString &course, double cost)
{
    automarkers::Placement p;
    p.courseId = course;
    p.referenceRun = QStringLiteral("run_2026_09_01_001");
    p.markers = {{QStringLiteral("Start"), 12}, {QStringLiteral("Finish"), 40}};
    p.confidence = {{QStringLiteral("Start"), 0.9}, {QStringLiteral("Finish"), 0.1}};
    p.matchCost = cost;
    return p;
}

} // namespace

class TestTimePage : public QObject {
    Q_OBJECT

private slots:
    void stepsMoveByFramesAndSeconds()
    {
        QCOMPARE(target(Step::first(), 50, 100, 30.0), 0);
        QCOMPARE(target(Step::last(), 50, 100, 30.0), 99);
        QCOMPARE(target(Step::frames(-10), 50, 100, 30.0), 40);
        QCOMPARE(target(Step::secondsBy(1), 50, 100, 29.97), 80);
        // Clamping is the page's: the target can run off either end.
        QCOMPARE(target(Step::secondsBy(-1), 10, 100, 30.0), -20);
    }

    void numbersReadNaturally()
    {
        QStringList got;
        for (std::size_t n : {1, 2, 3, 4, 11, 12, 13, 21, 22, 101, 111}) {
            got << ordinal(n);
        }
        QCOMPARE(got,
            QStringList({QStringLiteral("1st"), QStringLiteral("2nd"), QStringLiteral("3rd"),
                QStringLiteral("4th"), QStringLiteral("11th"), QStringLiteral("12th"), QStringLiteral("13th"),
                QStringLiteral("21st"), QStringLiteral("22nd"), QStringLiteral("101st"),
                QStringLiteral("111th")}));
        QCOMPARE(clock(125.4567), QStringLiteral("2:05.457"));
        QCOMPARE(clock(-1), QStringLiteral("0:00.000"));
    }

    void theCourseShownIsKeptOrTheLatest()
    {
        auto db = database();
        QCOMPARE(keepCourse(&db, QStringLiteral("rd")), QStringLiteral("rd"));
        // Gone: the one timed most recently.
        QCOMPARE(keepCourse(&db, QStringLiteral("gone")), QStringLiteral("lw"));
        db.runs.clear();
        QCOMPARE(keepCourse(&db, std::nullopt), QStringLiteral("lw"));
        db.courses.clear();
        QCOMPARE(keepCourse(&db, QStringLiteral("lw")), std::nullopt);
        QCOMPARE(keepCourse(nullptr, QStringLiteral("lw")), QStringLiteral("lw"));
        QCOMPARE(courseLabel({QStringLiteral("rd"), QStringLiteral("Ridge"), 1}),
            QStringLiteral("Ridge (1 sector)"));
    }

    void openingCarriesOnFromTheDraftOrTheRun()
    {
        State s;
        s.db = database();
        s.course = QStringLiteral("rd");
        // A new clip keeps the course chosen last and starts at the beginning.
        s.markers = {{QStringLiteral("Start"), 5}};
        QCOMPARE(opened(s, clip(QStringLiteral("/f/B.MP4"), 400), std::nullopt, nullptr), 0);
        QCOMPARE(s.course, QStringLiteral("rd"));
        QVERIFY(s.markers.empty());
        QVERIFY(!s.unsaved);
        QCOMPARE(s.position, -1);
        QCOMPARE(openedStatus(s, false).left(12), QStringLiteral("No proxy yet"));

        // A stored run: its markers, not unsaved.
        const timer::RunRecord &run = s.db->runs.front();
        QCOMPARE(opened(s, clip(QStringLiteral("/f/A.MP4"), 400), std::nullopt, &run), 0);
        QCOMPARE(s.runId, run.id);
        QCOMPARE(s.course, QStringLiteral("lw"));
        QCOMPARE(s.markers.size(), 3U);
        QVERIFY(!s.unsaved);
        QCOMPARE(openedStatus(s, false),
            QStringLiteral("This clip is run_2026_09_01_001: its markers are loaded."));

        // A draft wins, and Start is where it opens (kept inside the clip).
        const library::Draft draft {QStringLiteral("rd"), {{QStringLiteral("Start"), 900}},
            {{QStringLiteral("Start"), 0.2}}, QStringLiteral("auto")};
        QCOMPARE(opened(s, clip(QStringLiteral("/f/A.MP4"), 400), draft, &run), 399);
        QCOMPARE(s.course, QStringLiteral("rd"));
        QVERIFY(s.unsaved);
        QCOMPARE(s.source, QStringLiteral("auto"));
        QCOMPARE(openedStatus(s, true).left(15), QStringLiteral("Carrying on wit"));
        // An auto marker less sure than CheckBelow is worth checking.
        const MarkerText text = markerText(s, QStringLiteral("Start"));
        QCOMPARE(text.subtitle, QStringLiteral("frame 900 · 0:30.000 · auto, 20% sure: check it"));
        QVERIFY(text.check);
        QCOMPARE(markerText(s, QStringLiteral("Finish")).subtitle, QStringLiteral("not set"));
    }

    void timingComparesWithTheBest()
    {
        State s;
        s.db = database();
        opened(s, clip(QStringLiteral("/f/B.MP4"), 400), std::nullopt, nullptr);
        s.course = QStringLiteral("lw");
        auto preview = currentPreview(s);
        QVERIFY(preview.has_value());
        QCOMPARE(preview->names,
            QStringList({QStringLiteral("Start"), QStringLiteral("S1"), QStringLiteral("Finish")}));
        QCOMPARE(nextLabel(preview), QStringLiteral("Set Start here"));
        QCOMPARE(verdict(*preview), QStringLiteral("Best lap here: 0:10.000."));
        QVERIFY(!canCommit(s, preview));

        setMarker(s, QStringLiteral("Start"), 0);
        setMarker(s, QStringLiteral("S1"), 120);
        setMarker(s, QStringLiteral("Finish"), 330);
        preview = currentPreview(s);
        QCOMPARE(nextLabel(preview), QStringLiteral("All markers set"));
        const auto rows = timingRows(*preview);
        QCOMPARE(rows.size(), 3U);
        QCOMPARE(rows[0].name, QStringLiteral("Sector 1"));
        QCOMPARE(rows[0].time, QStringLiteral("0:04.000"));
        QCOMPARE(rows[0].delta, QStringLiteral("-1.000"));
        QVERIFY(rows[0].fastest);
        QCOMPARE(rows[1].delta, QStringLiteral("+2.000"));
        QCOMPARE(rows[2].name, QStringLiteral("Lap"));
        QCOMPARE(rows[2].time, QStringLiteral("0:11.000"));
        QCOMPARE(verdict(*preview), QStringLiteral("Would be 2nd of 2 on this course."));
        QVERIFY(canCommit(s, preview));
        QCOMPARE(commitLabel(s), QStringLiteral("Commit run"));
        QCOMPARE(discardLabel(s), QStringLiteral("Clear markers"));
        QCOMPARE(commitStatus(QStringLiteral("run_x"), preview),
            QStringLiteral(
                "Saved as run_x: lap 0:11.000, +1.000 on the best. The previous database is in the "
                "backups folder beside it."));

        // Out of order: no time, and a word about it.
        setMarker(s, QStringLiteral("Finish"), 60);
        preview = currentPreview(s);
        // Sector 2 ends before it starts.
        QCOMPARE(timingRows(*preview).at(1).time, QStringLiteral("out of order"));
        QVERIFY(verdict(*preview).endsWith(QStringLiteral("Markers must go Start, S1…, Finish, in order.")));

        // One sector is the lap, shown once.
        QVERIFY(changeCourse(s, QStringLiteral("rd")));
        QVERIFY(!changeCourse(s, QStringLiteral("rd")));
        QVERIFY(!s.markers.contains(QStringLiteral("S1")));
        QCOMPARE(timingRows(*currentPreview(s)).size(), 1U);
    }

    void handPlacedMarkersMakeAHandRun()
    {
        State s;
        s.db = database();
        opened(s, clip(QStringLiteral("/f/B.MP4"), 400), std::nullopt, nullptr);
        QVERIFY(!draftToKeep(s));
        usePlacement(s, placement(QStringLiteral("rd"), 0.1));
        QCOMPARE(s.source, QStringLiteral("auto"));
        setMarker(s, QStringLiteral("Finish"), 50);
        QCOMPARE(s.source, QStringLiteral("auto"));
        setMarker(s, QStringLiteral("Start"), std::nullopt);
        QCOMPARE(s.source, QStringLiteral("hand"));
        const auto draft = draftToKeep(s);
        QVERIFY(draft.has_value());
        QCOMPARE(draft->courseId, QStringLiteral("rd"));
        QCOMPARE(draft->frames, (timer::MarkerFrames {{QStringLiteral("Finish"), 50}}));
    }

    void referencesAndCommittedRuns()
    {
        State s;
        s.db = database();
        QVERIFY(referenceText(s).startsWith(QStringLiteral("No run on this course to place")));
        const timer::RunRecord &run = s.db->runs.front();
        opened(s, clip(QStringLiteral("/f/A.MP4"), 400), std::nullopt, &run);
        QCOMPARE(commitLabel(s), QStringLiteral("Committed"));
        QCOMPARE(commitTip(s), QStringLiteral("Save these markers to run_2026_09_01_001"));
        QCOMPARE(discardLabel(s), QStringLiteral("Discard changes"));
        QVERIFY(canUseAsReference(s));
        automarkers::Reference r;
        r.runId = run.id;
        r.lapSeconds = 10;
        s.reference = r;
        QVERIFY(!canUseAsReference(s));
        QCOMPARE(referenceText(s),
            QStringLiteral("Reference: run_2026_09_01_001 (0:10.000, best lap with footage)"));
        s.reference.reset();
        setMarker(s, QStringLiteral("Start"), 3);
        QCOMPARE(commitLabel(s), QStringLiteral("Update run"));
        QVERIFY(!canUseAsReference(s));
    }

    void autoMarkersOutcomes()
    {
        const std::map<QString, QString> names {{QStringLiteral("lw"), QStringLiteral("Lower Woods")},
            {QStringLiteral("rd"), QStringLiteral("Ridge")}};
        const auto failed = matched(fail(QStringLiteral("no footage")), names);
        QVERIFY(!failed.use);
        QCOMPARE(failed.note, QStringLiteral("Markers not placed: no footage"));

        const auto poor = matched(std::vector {placement(QStringLiteral("rd"), 0.6)}, names);
        QVERIFY(!poor.use);
        QCOMPARE(poor.note,
            QStringLiteral(
                "No course matched well (closest: Ridge, 0.60). Is the run in this clip? Pick the course "
                "and place the markers by hand."));

        const auto good = matched(
            std::vector {placement(QStringLiteral("lw"), 0.12), placement(QStringLiteral("gone"), 0.4)},
            names);
        QVERIFY(good.use.has_value());
        QCOMPARE(good.note, QStringLiteral("Looks like Lower Woods (next closest: gone, 0.40). "));
        QVERIFY(placedStatus(good.note, *good.use)
                .startsWith(QStringLiteral("Looks like Lower Woods (next closest: gone, 0.40). Placed from "
                                           "run_2026_09_01_001: match ")));
        QVERIFY(placedStatus({}, *good.use).endsWith(QStringLiteral("Check Finish by eye, then commit.")));

        State s;
        opened(s, clip(QStringLiteral("/f/B.MP4"), 400), std::nullopt, nullptr);
        QCOMPARE(usePlacement(s, *good.use), 12);
        QCOMPARE(s.course, QStringLiteral("lw"));
        QVERIFY(s.unsaved);
    }

    void theDecoderWorksOnTheNewestFrame()
    {
        std::binary_semaphore first(0);
        std::atomic<int> reads = 0;
        std::mutex mutex;
        std::vector<std::int64_t> done;
        Decoder decoder(
            [&](const QString &, std::int64_t index, const Result<library::frames::Frame> &frame) {
                const std::scoped_lock lock(mutex);
                done.push_back(frame ? index : -1);
            },
            [&](const Decoder::Request &r) -> Result<library::frames::Frame> {
                if (reads++ == 0) {
                    first.acquire();
                }
                return library::frames::Frame {r.index, 2, 2, QByteArray(16, '\0')};
            },
            2);
        decoder.ask({QStringLiteral("a"), {}, 1});
        // While 1 is being read, 2 and 3 are asked for: only 3 is read.
        QTRY_COMPARE(reads.load(), 1);
        decoder.ask({QStringLiteral("a"), {}, 2});
        decoder.ask({QStringLiteral("a"), {}, 3});
        first.release();
        QTRY_COMPARE(([&] {
            const std::scoped_lock lock(mutex);
            return done;
        }()),
            (std::vector<std::int64_t> {1, 3}));
        // 3 is cached; 1 is too, until two newer ones push it out.
        decoder.ask({QStringLiteral("a"), {}, 1});
        QTRY_COMPARE(([&] {
            const std::scoped_lock lock(mutex);
            return done.size();
        }()),
            3U);
        QCOMPARE(reads.load(), 2);
        decoder.ask({QStringLiteral("a"), {}, 4});
        QTRY_COMPARE(reads.load(), 3);
        decoder.ask({QStringLiteral("a"), {}, 1});
        QTRY_COMPARE(reads.load(), 4);
    }

    void theRunnerRunsJobsInOrder()
    {
        std::mutex mutex;
        QStringList ran;
        {
            app::Runner runner;
            for (const QString &name : {QStringLiteral("a"), QStringLiteral("b"), QStringLiteral("c")}) {
                runner.run([&, name](const std::stop_token &) {
                    const std::scoped_lock lock(mutex);
                    ran << name;
                });
            }
            QTRY_COMPARE(([&] {
                const std::scoped_lock lock(mutex);
                return ran.size();
            }()),
                3);
        }
        QCOMPARE(ran, QStringList({QStringLiteral("a"), QStringLiteral("b"), QStringLiteral("c")}));
    }
};

QTEST_GUILESS_MAIN(TestTimePage)
#include "test_time_page.moc"
