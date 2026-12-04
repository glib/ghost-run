// The Tracks page (tracksstate.h, trackchart.h, trackspage.h; ported from
// crates/app's tracks_view and runs_page tests): targets typed like lap times,
// how long a best has stood, where time is lost, the chart's grid and points,
// and the page listing courses, ticking, ignoring, deleting and setting a
// target on a made-up run database.

#include "app/shared.h"
#include "app/trackchart.h"
#include "app/trackspage.h"
#include "app/tracksstate.h"
#include "library/settings.h"
#include "timer/database.h"

#include <QImage>
#include <QPainter>
#include <QTemporaryDir>
#include <QTest>

using namespace ghostrun;
using namespace ghostrun::app;
using namespace ghostrun::app::trackspage;
using timer::tracks::SectorGap;

namespace {

/// A run on `course` `daysAgo` days ago, its first sector `s1` and lap `lap` seconds.
timer::RunRecord run(const QString &id, const QString &course, int daysAgo, double s1, double lap)
{
    const QDateTime when = QDateTime::currentDateTimeUtc().addDays(-daysAgo);
    auto r = timer::RunRecord::make(id, course, when.date().toString(Qt::ISODate),
        id + QStringLiteral(".MP4"), 30.0,
        {{QStringLiteral("Start"), 0}, {QStringLiteral("S1"), static_cast<std::int64_t>(s1 * 30)},
            {QStringLiteral("Finish"), static_cast<std::int64_t>(lap * 30)}});
    r.captureTime = when.toString(Qt::ISODate);
    return r;
}

timer::TimerDatabase database()
{
    timer::TimerDatabase db;
    db.courses.push_back({QStringLiteral("lw"), QStringLiteral("Lower Woods"), 2});
    db.courses.push_back({QStringLiteral("rd"), QStringLiteral("Ridge"), 2});
    db.runs.push_back(run(QStringLiteral("run_a"), QStringLiteral("lw"), 30, 80, 160));
    db.runs.push_back(run(QStringLiteral("run_b"), QStringLiteral("lw"), 20, 76, 155));
    db.runs.push_back(run(QStringLiteral("run_c"), QStringLiteral("lw"), 10, 79, 158));
    db.runs.push_back(run(QStringLiteral("run_d"), QStringLiteral("rd"), 200, 40, 90));
    return db;
}

SectorGap gap(std::size_t sector, double by)
{
    return {sector, 30, 30 + by, by};
}

} // namespace

class TestTracksPage : public QObject {
    Q_OBJECT

    QTemporaryDir m_home;

private slots:
    void initTestCase()
    {
        // Settings and the library go to a throwaway home, never the user's.
        qputenv("XDG_CONFIG_HOME", m_home.filePath(QStringLiteral("config")).toUtf8());
        qputenv("XDG_DATA_HOME", m_home.filePath(QStringLiteral("data")).toUtf8());
    }

    void targetsReadLikeLapTimes()
    {
        QCOMPARE(parseTarget(QStringLiteral("2:31.4")).value(), std::optional(151.4));
        QCOMPARE(parseTarget(QStringLiteral(" 151.4 ")).value(), std::optional(151.4));
        QCOMPARE(parseTarget(QStringLiteral("1:02:03")).value(), std::optional(3723.0));
        QCOMPARE(parseTarget(QString()).value(), std::nullopt);
        QVERIFY(!parseTarget(QStringLiteral("fast")));
        QVERIFY(!parseTarget(QStringLiteral("0")));
        QCOMPARE(parseTarget(QStringLiteral("fast")).error().message,
            QStringLiteral("“fast” isn't a time: type it like 2:31.4"));
    }

    void aBestSaysHowLongItHasStood()
    {
        QCOMPARE(stood(0), QStringLiteral("set today"));
        QCOMPARE(stood(1), QStringLiteral("stood 1 day"));
        QCOMPARE(stood(12), QStringLiteral("stood 12 days"));
        QCOMPARE(stood(95), QStringLiteral("stood 3 months"));
    }

    void sectorGapsNameTheWorstFirst()
    {
        QCOMPARE(gapsText({gap(2, 3.0), gap(1, 1.0)}),
            QStringLiteral(
                "Where you lose time lately: <b>S2 +3.00 s</b>, S1 +1.00 s on your fastest (mean of "
                "your last 5 runs)"));
        QCOMPARE(gapsText({gap(1, 0.0)}),
            QStringLiteral("Lately you're matching your fastest time in every sector."));
        QCOMPARE(gapsText({}), QString());
    }

    void gridLinesFallOnRoundSeconds()
    {
        QCOMPARE(trackchart::ticks(143.9, 158.2), std::vector<double>({145, 150, 155}));
        QCOMPARE(trackchart::ticks(60.2, 62.9), std::vector<double>({61, 62}));
    }

    void statsSayWhereTheBestStands()
    {
        const auto db = database();
        const QDateTime now = QDateTime::currentDateTimeUtc();
        const auto order = timer::tracks::riddenMost(db, now);
        QCOMPARE(order.size(), 2U);
        QCOMPARE(order.front().course.id, QStringLiteral("lw"));
        const auto &lw = order.front();
        QCOMPARE(pbText(&lw, now), QStringLiteral("PB <b>%1</b> · stood 20 days").arg(time(155)));
        QCOMPARE(latestText(&lw), QStringLiteral("Latest <b>+3.000 s</b> off your PB"));
        QCOMPARE(targetText(std::nullopt, &lw), QStringLiteral("No target"));
        QCOMPARE(targetText(150, &lw), QStringLiteral("Target %1 · <b>5.000 s</b> to go").arg(time(150)));
        QCOMPARE(targetText(156, &lw), QStringLiteral("Target %1 · <b>beaten</b>").arg(time(156)));
        QCOMPARE(pbText(nullptr, now), QStringLiteral("No counted runs yet"));
        QCOMPARE(courseDetail(lw), QStringLiteral("PB %1 · 3 runs lately").arg(time(155)));
        QCOMPARE(courseDetail(order.back()), QStringLiteral("PB %1 · not ridden lately").arg(time(90)));
        QCOMPARE(count(1), QStringLiteral("1 run"));
        QCOMPARE(pickCourse(db, QStringLiteral("rd"), now), QStringLiteral("rd"));
        QCOMPARE(pickCourse(db, QStringLiteral("gone"), now), QStringLiteral("lw"));

        const auto board = timer::courseBoard(db.courses.front(), db.runs);
        QVERIFY(summaryText(board).startsWith(QStringLiteral("3 runs · 2 sectors  ·  Best lap ")));
    }

    void aSegmentLineNamesBestAndLatest()
    {
        library::strava::Effort a;
        a.startLocal = QDateTime(QDate(2026, 9, 1), QTime(10, 0));
        a.elapsedSeconds = 150;
        library::strava::Effort b = a;
        b.startLocal = QDateTime(QDate(2026, 10, 5), QTime(10, 0));
        b.elapsedSeconds = 158;
        QCOMPARE(segmentLine(QStringLiteral("Lower Woods DH"), {&a, &b}),
            QStringLiteral(
                "Strava segment “Lower Woods DH”  ·  best %1 (1 Sep 2026)  ·  latest %2 (5 Oct 2026)  ·  "
                "2 efforts")
                .arg(time(150), time(158)));
    }

    void theChartDrawsEveryRun()
    {
        const auto db = database();
        const auto board = timer::courseBoard(db.courses.front(), db.runs);
        const auto points = timer::tracks::history(board, db.runs);
        QCOMPARE(points.size(), 3U);
        QImage image(600, 200, QImage::Format_ARGB32);
        image.fill(trackchart::video().surface);
        QPainter painter(&image);
        const auto drawn = trackchart::draw(painter, 600, 200, points, 150.0, trackchart::video());
        painter.end();
        QCOMPARE(drawn.size(), 3U);
        // Oldest on the left, newest on the right; slower laps higher up.
        QCOMPARE(drawn.front().x(), trackchart::Left);
        QCOMPARE(drawn.back().x(), 600 - trackchart::Right);
        QVERIFY(drawn[1].y() > drawn[0].y());
        // The new best is drawn in the accent.
        QCOMPARE(image.pixelColor(drawn[1].toPoint()), trackchart::video().accent);
        QVERIFY(pointText(points[1]).endsWith(QStringLiteral(" · new PB")));
        QVERIFY(!pointText(points[2]).endsWith(QStringLiteral("new PB")));
    }

    void thePageEditsTheBoard()
    {
        const QString path = m_home.filePath(QStringLiteral("timer_db.yaml"));
        QVERIFY(database().save(path).has_value());
        Shared shared;
        QVERIFY(shared.update([&](library::AppSettings &s) { s.runDatabase = path; }).has_value());
        TracksPage page(&shared);
        page.resize(1100, 700);
        page.show();
        QVERIFY(QTest::qWaitForWindowExposed(&page));

        QCOMPARE(page.courses(), QStringList({QStringLiteral("lw"), QStringLiteral("rd")}));
        QCOMPARE(page.course(), QStringLiteral("lw"));
        QCOMPARE(page.rows(), 3);
        QCOMPARE(page.cell(0, 0), QStringLiteral("1"));
        QCOMPARE(page.cell(0, 2), QStringLiteral("best"));
        QCOMPARE(page.cell(0, 6), QStringLiteral("run_b"));
        QVERIFY(page.pb().startsWith(QStringLiteral("PB <b>")));
        QCOMPARE(page.target(), QStringLiteral("No target"));

        // GHOST_RUN_SCREENSHOTS=<folder> saves how it looks.
        if (const QString shots = qEnvironmentVariable("GHOST_RUN_SCREENSHOTS"); !shots.isEmpty()) {
            page.setTarget(QStringLiteral("2:30"));
            QTest::qWait(50);
            QVERIFY(page.grab().save(shots + QStringLiteral("/tracks.png")));
        }

        page.setTarget(QStringLiteral("2:31.4"));
        QCOMPARE(page.status(), QStringLiteral("Target set: %1.").arg(time(151.4)));
        QCOMPARE(page.target(), QStringLiteral("Target %1 · <b>3.600 s</b> to go").arg(time(151.4)));
        page.setTarget(QStringLiteral("fast"));
        QVERIFY(page.status().startsWith(QStringLiteral("“fast” isn't a time")));
        page.setTarget(QString());
        QCOMPARE(page.target(), QStringLiteral("No target"));

        // Ignoring the best leaves it on the board but out of the ranking.
        page.tick(QStringLiteral("run_b"), true);
        QCOMPARE(page.ticked(), QStringList({QStringLiteral("run_b")}));
        page.ignoreTicked();
        QVERIFY(page.status().startsWith(QStringLiteral("Ignored 1 run. Saved;")));
        QVERIFY(page.ticked().isEmpty());
        QCOMPARE(page.rows(), 3);
        QCOMPARE(page.cell(2, 6), QStringLiteral("run_b"));
        QCOMPARE(page.cell(2, 8), QStringLiteral("Ignored"));
        QVERIFY(page.summary().endsWith(QStringLiteral("1 not counted")));

        page.tick(QStringLiteral("run_b"), true);
        page.countTicked();
        QCOMPARE(page.cell(0, 6), QStringLiteral("run_b"));

        page.tick(QStringLiteral("run_a"), true);
        page.deleteTicked();
        QCOMPARE(page.rows(), 2);
        QVERIFY(page.status().startsWith(QStringLiteral("Deleted 1 run.")));
        QCOMPARE(timer::TimerDatabase::load(path).value().runs.size(), 3U);

        page.pick(QStringLiteral("rd"));
        QCOMPARE(page.rows(), 1);
        QVERIFY(page.gaps().isEmpty() || page.gaps().startsWith(QStringLiteral("Lately")));

        // Without a database the page asks for one.
        QVERIFY(shared.update([](library::AppSettings &s) { s.runDatabase.reset(); }).has_value());
        QVERIFY(page.courses().isEmpty());
        QCOMPARE(page.rows(), 0);
    }
};

QTEST_MAIN(TestTracksPage)
#include "test_tracks_page.moc"
