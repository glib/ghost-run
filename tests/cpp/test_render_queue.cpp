// The overlay render queue (renderqueue.h, in the jobs drawer; ported from
// crates/app's output_page tests): which overlays are up to date, what the
// queue and the sidebar say, and the drawer queueing runs sent to it.

#include "app/jobsdrawer.h"
#include "app/renderqueue.h"
#include "app/shared.h"
#include "library/settings.h"
#include "library/store.h"
#include "timer/database.h"

#include <QFile>
#include <QProcess>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>

using namespace ghostrun;
using namespace ghostrun::app;
using namespace ghostrun::app::renders;

namespace {

timer::RunRecord run(const QString &id, const QString &fingerprint)
{
    auto r = timer::RunRecord::make(id, QStringLiteral("c"), QStringLiteral("2026-11-24"),
        QStringLiteral("a.mp4"), 30.0, {{QStringLiteral("Start"), 0}, {QStringLiteral("Finish"), 300}});
    r.fingerprint = fingerprint;
    return r;
}

} // namespace

class TestRenderQueue : public QObject {
    Q_OBJECT

    QTemporaryDir m_home;

    library::Rendered done(const QString &id, const QString &fingerprint, bool exists)
    {
        library::Rendered r;
        r.runId = id;
        r.clip = m_home.filePath(QStringLiteral("a.mp4"));
        r.overlay = m_home.filePath(id + QStringLiteral(".overlay.mov"));
        r.fingerprint = fingerprint;
        r.timecode = QStringLiteral("00:00:00:00");
        if (exists) {
            QFile f(r.overlay);
            if (!f.open(QIODevice::WriteOnly) || f.write("x") != 1) {
                qFatal("couldn't write %s", qPrintable(r.overlay));
            }
        }
        return r;
    }

private slots:
    void initTestCase()
    {
        // Settings and the library go to a throwaway home, never the user's.
        qputenv("XDG_CONFIG_HOME", m_home.filePath(QStringLiteral("config")).toUtf8());
        qputenv("XDG_DATA_HOME", m_home.filePath(QStringLiteral("data")).toUtf8());
    }

    void usesOverlaysThatAreUpToDateAndRendersTheRest()
    {
        timer::TimerDatabase db;
        db.runs = {run(QStringLiteral("fresh"), QStringLiteral("f1")),
            run(QStringLiteral("moved"), QStringLiteral("m2")),
            run(QStringLiteral("gone"), QStringLiteral("g1")),
            run(QStringLiteral("new"), QStringLiteral("n1"))};
        QHash<QString, library::Rendered> renders;
        renders.insert(QStringLiteral("fresh"), done(QStringLiteral("fresh"), QStringLiteral("f1"), true));
        renders.insert(QStringLiteral("moved"), done(QStringLiteral("moved"), QStringLiteral("m1"), true));
        renders.insert(QStringLiteral("gone"), done(QStringLiteral("gone"), QStringLiteral("g1"), false));
        const QStringList ids {QStringLiteral("fresh"), QStringLiteral("moved"), QStringLiteral("gone"),
            QStringLiteral("new"), QStringLiteral("unknown")};
        const auto [ready, stale] = splitRendered(ids, db, renders, false);
        QCOMPARE(ready.size(), 1U);
        QCOMPARE(ready.front().runId, QStringLiteral("fresh"));
        QCOMPARE(stale,
            QStringList({QStringLiteral("moved"), QStringLiteral("gone"), QStringLiteral("new"),
                QStringLiteral("unknown")}));
        // The ghost is part of what was rendered.
        QCOMPARE(splitRendered({QStringLiteral("fresh")}, db, renders, true).second,
            QStringList({QStringLiteral("fresh")}));
        QCOMPARE(wantedFingerprint(db.runs.front(), true), QStringLiteral("f1+ghost"));

        // Add unrendered: counted runs only.
        db.runs[3].ignored = true;
        QCOMPARE(
            unrendered(db, renders, false), QStringList({QStringLiteral("moved"), QStringLiteral("gone")}));
    }

    void theQueueSaysHowItIsGoing()
    {
        timer::TimerDatabase db;
        db.courses.push_back({QStringLiteral("c"), QStringLiteral("Lower Woods"), 1});
        db.runs = {run(QStringLiteral("a"), QString()), run(QStringLiteral("b"), QString())};
        std::vector<Item> items;
        queue(items, {QStringLiteral("a"), QStringLiteral("b"), QStringLiteral("a")}, db);
        QCOMPARE(items.size(), 2U);
        QCOMPARE(items.front().course, QStringLiteral("Lower Woods"));
        QCOMPARE(summary(items), QStringLiteral("2 waiting."));
        QCOMPARE(activityText(items), QStringLiteral("2 to render"));

        items[0].status = Status::Done;
        items[0].clip = QStringLiteral("/f/A.MP4");
        items[0].detail = QStringLiteral("Starts at clip frame 3 (timecode 01:00:00:03)");
        items[1].status = Status::Failed;
        items[1].detail = QStringLiteral("its clip wasn't found");
        QCOMPARE(summary(items), QStringLiteral("1 rendered, 1 failed."));
        QCOMPARE(activityText(items), QStringLiteral("1 failed"));
        QCOMPARE(itemText(items[0]), QStringLiteral("A.MP4 · Starts at clip frame 3 (timecode 01:00:00:03)"));
        QCOMPARE(itemText(items[1]), QStringLiteral("Failed: its clip wasn't found"));
        // Queued again: waiting, its old result gone.
        queue(items, {QStringLiteral("b")}, std::nullopt);
        QCOMPARE(itemText(items[1]), QStringLiteral("Waiting"));
        items.pop_back();
        QCOMPARE(activityText(items), QStringLiteral("1 done"));
        QCOMPARE(activityText({}), QString());

        library::AppSettings settings;
        QCOMPARE(folderText(settings),
            QStringLiteral(
                "Overlays compare with the best lap so far, and go in an Overlays folder beside each clip."));
        settings.comparison = library::Comparison::Optimal;
        settings.ghost = true;
        settings.overlayFolder = QStringLiteral("/n/overlays");
        QCOMPARE(folderText(settings),
            QStringLiteral(
                "Overlays compare with the optimal lap so far, with the ghost, and go to /n/overlays."));
    }

    void aJobIsRenderedAndRecorded()
    {
        if (QStandardPaths::findExecutable(QStringLiteral("ffmpeg")).isEmpty()) {
            QSKIP("needs ffmpeg");
        }
        // A made-up 10 s clip, small so it's quick.
        const QString clip = m_home.filePath(QStringLiteral("A.MOV"));
        QProcess ffmpeg;
        ffmpeg.start(QStringLiteral("ffmpeg"),
            {QStringLiteral("-v"), QStringLiteral("error"), QStringLiteral("-y"), QStringLiteral("-f"),
                QStringLiteral("lavfi"), QStringLiteral("-i"),
                QStringLiteral("testsrc=size=320x180:rate=30:duration=10"), QStringLiteral("-c:v"),
                QStringLiteral("prores_ks"), clip});
        QVERIFY(ffmpeg.waitForFinished(60000));
        QCOMPARE(ffmpeg.exitCode(), 0);

        timer::TimerDatabase db;
        db.courses.push_back({QStringLiteral("c"), QStringLiteral("Lower Woods"), 1});
        db.runs = {run(QStringLiteral("a"), QStringLiteral("f"))};
        auto payload = timer::overlayPayload(
            db, timer::SelectedRun::fromRun(db.runs.front()), timer::ComparisonMode::BestLap);
        QVERIFY(payload);
        const Job job {QStringLiteral("a"), std::move(*payload), clip,
            m_home.filePath(QStringLiteral("Overlays/A.overlay.mov")), QStringLiteral("f"), false};
        const std::atomic<bool> cancel = false;
        std::atomic<int> calls = 0;
        const auto rendered = render(job, cancel, [&](double) { ++calls; });
        QVERIFY2(rendered, rendered ? "" : qPrintable(rendered.error().message));
        QVERIFY(QFile::exists(job.out));
        QVERIFY(calls > 0);
        QCOMPARE(rendered->firstFrame, 0);
        QCOMPARE(startsAt(*rendered), QStringLiteral("Starts at clip frame 0 (timecode 00:00:00:00)"));
        auto recorded = library::Library::openDefault().and_then(
            [](library::Library l) { return l.rendered(QStringLiteral("a")); });
        QVERIFY(recorded && *recorded);
        QCOMPARE(**recorded, *rendered);
    }

    void theDrawerRendersWhatItIsSent()
    {
        const QString path = m_home.filePath(QStringLiteral("timer_db.yaml"));
        timer::TimerDatabase db;
        db.courses.push_back({QStringLiteral("c"), QStringLiteral("Lower Woods"), 1});
        db.runs = {run(QStringLiteral("b"), QStringLiteral("f"))};
        QVERIFY(db.save(path).has_value());
        Shared shared;
        JobsDrawer drawer(&shared);
        QVERIFY(drawer.renderItems().empty());

        drawer.addUnrendered();
        QCOMPARE(drawer.renderStatus(), QStringLiteral("Choose your run database first (Settings)."));
        QVERIFY(shared.update([&](library::AppSettings &s) { s.runDatabase = path; }).has_value());
        drawer.addUnrendered();
        QCOMPARE(drawer.renderStatus(), QStringLiteral("Added 1 run. Press Render to start."));
        QCOMPARE(drawer.activity(), QStringLiteral("1 to render"));
        drawer.clearRenders();
        QCOMPARE(drawer.renderItems().size(), 1U);

        // Sent from a page, it starts at once: here its clip isn't in the Library.
        shared.renderRuns({QStringLiteral("b")});
        QCOMPARE(drawer.renderItems().size(), 1U);
        QCOMPARE(drawer.renderItems().front().status, Status::Failed);
        QVERIFY(drawer.renderItems().front().detail.startsWith(QStringLiteral("its clip wasn't found")));
        QCOMPARE(drawer.renderStatus(), QStringLiteral("1 failed."));
        QCOMPARE(drawer.activity(), QStringLiteral("1 failed"));
        drawer.clearRenders();
        QVERIFY(drawer.renderItems().empty());

        // Sent to Resolve, it renders first; with no overlay, nothing goes.
        QCOMPARE(drawer.resolveStatus(), QStringLiteral("Not checked yet."));
        shared.sendToResolve(ResolveTarget::Timeline, {QStringLiteral("b")});
        QCOMPARE(drawer.renderItems().front().status, Status::Failed);
        QCOMPARE(drawer.resolveStatus(),
            QStringLiteral(
                "None of the runs has an overlay, so nothing was sent to Resolve: see the list for why."));
    }
};

QTEST_MAIN(TestRenderQueue)
#include "test_render_queue.moc"
