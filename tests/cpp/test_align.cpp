// Placing markers from a reference run (decision 0010, step 3): timer-align's
// tests ported, the same placements as the Rust aligner to full precision
// (tests/fixtures/align/expected.txt, from its references example), the frame
// cache, and auto-markers end to end on encoded video.

#include "align/align.h"
#include "align/video.h"

#include <QDir>
#include <QFile>
#include <QProcess>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <cmath>
#include <functional>

using namespace ghostrun;
using namespace ghostrun::align;

namespace {

constexpr std::size_t WorldW = 2400;
constexpr std::size_t WorldH = 60;

/// A long strip of smooth random texture: the "trail". Evaluated in Rust's
/// order, in f32, so the frames are the Rust tests' byte for byte.
std::vector<float> world(std::size_t width, std::size_t height, std::uint64_t seed)
{
    std::uint64_t state = seed;
    auto rand = [&] {
        state ^= state << 13;
        state ^= state >> 7;
        state ^= state << 17;
        return float(state % 10'000) / 10'000.0F;
    };
    std::vector<float> out(width * height, 0.0F);
    for (const auto &[scale, amp] : {std::pair<std::size_t, float> {24, 1.0F}, {8, 0.5F}, {3, 0.25F}}) {
        const std::size_t gw = width / scale + 2;
        const std::size_t gh = height / scale + 2;
        std::vector<float> grid(gw * gh);
        for (float &g : grid) {
            g = rand();
        }
        for (std::size_t y = 0; y < height; ++y) {
            for (std::size_t x = 0; x < width; ++x) {
                const float fx = float(x) / float(scale);
                const float fy = float(y) / float(scale);
                const auto x0 = std::size_t(fx);
                const auto y0 = std::size_t(fy);
                const float tx = fx - std::trunc(fx);
                const float ty = fy - std::trunc(fy);
                auto g = [&](std::size_t a, std::size_t b) { return grid[b * gw + a]; };
                const float top = g(x0, y0) * (1.0F - tx) + g(x0 + 1, y0) * tx;
                const float bottom = g(x0, y0 + 1) * (1.0F - tx) + g(x0 + 1, y0 + 1) * tx;
                out[y * width + x] += amp * (top * (1.0F - ty) + bottom * ty);
            }
        }
    }
    return out;
}

/// A clip panning along the world: `positions` gives the view's left edge
/// for each frame; gain/offset change the exposure; noise adds grain.
Frames film(const std::vector<float> &w, const std::vector<double> &positions, double y, float gain,
    float offset, float noise, double fps)
{
    Frames f {64, 36, fps, {}};
    f.data.reserve(positions.size() * 64 * 36);
    for (std::size_t n = 0; n < positions.size(); ++n) {
        const double p = positions[n];
        for (std::size_t row = 0; row < 36; ++row) {
            for (std::size_t col = 0; col < 64; ++col) {
                const double fx = p + double(col);
                const double fy = y + double(row);
                const auto x0 = std::size_t(std::floor(fx));
                const auto y0 = std::size_t(std::floor(fy));
                const auto tx = float(fx - std::trunc(fx));
                const auto ty = float(fy - std::trunc(fy));
                auto g = [&](std::size_t a, std::size_t b) {
                    return w[std::min(b, WorldH - 1) * WorldW + std::min(a, WorldW - 1)];
                };
                const float top = g(x0, y0) * (1.0F - tx) + g(x0 + 1, y0) * tx;
                const float bottom = g(x0, y0 + 1) * (1.0F - tx) + g(x0 + 1, y0 + 1) * tx;
                const std::size_t hash = (n * 7919 + row * 131 + col) * 2'654'435'761ULL % 1000;
                const float grain = (float(hash) / 500.0F - 1.0F) * noise;
                const float v = (top * (1.0F - ty) + bottom * ty) * 90.0F * gain + offset + grain;
                f.data.push_back(std::uint8_t(std::clamp(v, 0.0F, 255.0F)));
            }
        }
    }
    return f;
}

/// Positions for a ride: `waitBefore` s still at `from`, then moving at
/// `speed(t)` px/s until `to`, then `waitAfter` s still.
std::vector<double> ride(double fps, double from, double to, double waitBefore, double waitAfter,
    const std::function<double(double)> &speed)
{
    std::vector<double> out(std::size_t(waitBefore * fps), from);
    double p = from;
    double t = 0.0;
    while (p < to) {
        out.push_back(p);
        p += speed(t) / fps;
        t += 1.0 / fps;
    }
    for (std::size_t i = 0; i < std::size_t(waitAfter * fps); ++i) {
        out.push_back(to);
    }
    return out;
}

/// The first frame at or past position `x`.
std::int64_t crossing(const std::vector<double> &positions, double x)
{
    return std::int64_t(std::find_if(positions.begin(), positions.end(), [&](double p) { return p >= x; })
        - positions.begin());
}

using Markers = std::vector<std::pair<QString, std::int64_t>>;

Markers gates(const std::vector<double> &pos, std::initializer_list<std::pair<const char *, double>> list)
{
    Markers m;
    for (const auto &[name, x] : list) {
        m.emplace_back(QString::fromLatin1(name), crossing(pos, x));
    }
    return m;
}

struct Case {
    Frames reference;
    Markers markers;
    Frames clip;
    std::function<std::int64_t(double)> truth;
    std::vector<double> xs;
};

Case speedCase()
{
    const auto w = world(WorldW, WorldH, 7);
    const auto refPos
        = ride(60.0, 100.0, 2200.0, 2.0, 2.0, [](double t) { return 120.0 + 30.0 * std::sin(t * 0.7); });
    // Slower and uneven, at 30 fps, a little higher on the trail, darker.
    auto newPos
        = ride(30.0, 50.0, 2250.0, 6.0, 4.0, [](double t) { return 90.0 + 50.0 * std::cos(t * 0.45); });
    return {film(w, refPos, 12.0, 1.0F, 40.0F, 4.0F, 60.0),
        gates(refPos, {{"Start", 300.0}, {"S1", 900.0}, {"S2", 1400.0}, {"Finish", 2000.0}}),
        film(w, newPos, 14.0, 0.8F, 20.0F, 10.0F, 30.0), [newPos](double x) { return crossing(newPos, x); },
        {300.0, 900.0, 1400.0, 2000.0}};
}

/// The new rider stops mid-run for 11 s, looking down at the bike (a view
/// that matches nothing in the reference) (#27).
Case stopCase()
{
    const auto w = world(WorldW, WorldH, 7);
    const auto elsewhere = world(WorldW, WorldH, 99);
    const double fps = 30.0;
    const auto refPos = ride(fps, 100.0, 2200.0, 2.0, 2.0, [](double) { return 60.0; });
    const auto before = ride(fps, 50.0, 1200.0, 6.0, 0.0, [](double) { return 60.0; });
    const auto after = ride(fps, 1200.0, 2250.0, 0.0, 4.0, [](double) { return 60.0; });
    const auto stop = std::size_t(11.0 * fps);
    Frames clip = film(w, before, 14.0, 0.9F, 30.0F, 6.0F, fps);
    const Frames still = film(elsewhere, std::vector<double>(stop, 500.0), 20.0, 1.0F, 40.0F, 6.0F, fps);
    clip.data.insert(clip.data.end(), still.data.begin(), still.data.end());
    const Frames rest = film(w, after, 14.0, 0.9F, 30.0F, 6.0F, fps);
    clip.data.insert(clip.data.end(), rest.data.begin(), rest.data.end());
    return {film(w, refPos, 12.0, 1.0F, 40.0F, 4.0F, fps),
        gates(refPos, {{"Start", 300.0}, {"S1", 800.0}, {"S2", 1500.0}, {"Finish", 2000.0}}), std::move(clip),
        [before, after, stop](double x) {
            return x < 1200.0 ? crossing(before, x) : std::int64_t(before.size() + stop) + crossing(after, x);
        },
        {300.0, 800.0, 1500.0, 2000.0}};
}

Case elsewhereCase()
{
    const auto a = world(WorldW, WorldH, 7);
    const auto b = world(WorldW, WorldH, 99);
    const auto refPos = ride(30.0, 100.0, 2200.0, 1.0, 1.0, [](double) { return 150.0; });
    return {film(a, refPos, 12.0, 1.0F, 40.0F, 4.0F, 30.0),
        gates(refPos, {{"Start", 300.0}, {"Finish", 2000.0}}), film(b, refPos, 12.0, 1.0F, 40.0F, 4.0F, 30.0),
        {}, {}};
}

} // namespace

class TestAlign : public QObject {
    Q_OBJECT

private slots:
    void placesMarkersInARunAtAnotherSpeedFrameRateAndExposure()
    {
        const Case c = speedCase();
        const auto result = align::align(c.reference, c.markers, c.clip).value();
        QVERIFY2(result.matchCost < 0.2, qPrintable(QString::number(result.matchCost)));
        for (std::size_t i = 0; i < result.markers.size(); ++i) {
            const auto &placed = result.markers[i];
            const std::int64_t truth = c.truth(c.xs[i]);
            QCOMPARE(placed.name, c.markers[i].first);
            QVERIFY2(std::abs(placed.frame - truth) <= 1,
                qPrintable(QStringLiteral("%1: placed at %2, true %3")
                        .arg(placed.name)
                        .arg(placed.frame)
                        .arg(truth)));
            QVERIFY(placed.confidence > 0.3);
        }
    }

    void placesMarkersAroundALongStopMidRun()
    {
        const Case c = stopCase();
        const auto result = align::align(c.reference, c.markers, c.clip).value();
        for (std::size_t i = 0; i < result.markers.size(); ++i) {
            const std::int64_t truth = c.truth(c.xs[i]);
            QVERIFY2(std::abs(result.markers[i].frame - truth) <= 2,
                qPrintable(QStringLiteral("%1: placed at %2, true %3")
                        .arg(result.markers[i].name)
                        .arg(result.markers[i].frame)
                        .arg(truth)));
        }
    }

    void aClipOfSomewhereElseMatchesBadly()
    {
        const Case c = elsewhereCase();
        QVERIFY(align::align(c.reference, c.markers, c.clip)->matchCost > 0.5);
    }

    void rejectsMarkersOutsideTheReference()
    {
        const Frames frames {64, 36, 30.0, std::vector<std::uint8_t>(std::size_t(64 * 36 * 10), 0)};
        QCOMPARE(align::align(frames, {{QStringLiteral("Start"), 20}}, frames).error().message,
            QStringLiteral("the reference clip has 10 frames, but marker Start is at frame 20"));
        QCOMPARE(align::align(frames, {}, frames).error().kind, int(NoMarkers));
    }

    // The Rust aligner's own placements, to the last bit.
    void placesWhatTheRustAlignerPlaces()
    {
        QFile f(QStringLiteral(GHOSTRUN_FIXTURES "/align/expected.txt"));
        QVERIFY(f.open(QIODevice::ReadOnly));
        QStringList got;
        for (const auto &[name, c] : {std::pair {"speed", speedCase()}, std::pair {"stop", stopCase()},
                 std::pair {"elsewhere", elsewhereCase()}}) {
            const auto r = align::align(c.reference, c.markers, c.clip).value();
            // Rust's `{:?}` of an f64: the shortest text that reads back the same.
            got << QStringLiteral("%1 cost %2")
                       .arg(QLatin1String(name), QString::number(r.matchCost, 'g', 17));
            for (const auto &m : r.markers) {
                got << QStringLiteral("%1 %2 %3 %4")
                           .arg(QLatin1String(name), m.name)
                           .arg(m.frame)
                           .arg(QString::number(m.confidence, 'g', 17));
            }
        }
        QStringList expected;
        for (const QByteArray &line : f.readAll().split('\n')) {
            if (line.isEmpty()) {
                continue;
            }
            // Compare numbers as numbers: Rust prints the shortest round trip.
            QStringList fields = QString::fromUtf8(line).split(QLatin1Char(' '));
            fields.last() = QString::number(fields.last().toDouble(), 'g', 17);
            expected << fields.join(QLatin1Char(' '));
        }
        QCOMPARE(got, expected);
    }

    // --- the frame cache ---
    void cacheRoundTripsAndRejectsOtherRates()
    {
        QTemporaryDir dir;
        const QString file = dir.filePath(QStringLiteral("sub/x.frames"));
        Frames frames {Width, Height, 59.94, {}};
        for (std::size_t i = 0; i < Width * Height * 3; ++i) {
            frames.data.push_back(std::uint8_t(i));
        }
        QVERIFY(saveFrames(file, frames));
        const auto back = loadFrames(file, 59.94);
        QVERIFY(back);
        QCOMPARE(back->data, frames.data);
        QCOMPARE(back->size(), 3U);
        QVERIFY(!loadFrames(file, 29.97));
    }

    void cacheKeyFollowsTheFile()
    {
        QTemporaryDir dir;
        const QString clip = dir.filePath(QStringLiteral("clip.mp4"));
        auto write = [&](const QByteArray &bytes) {
            QFile f(clip);
            QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
            f.write(bytes);
        };
        write("one");
        const auto a = cachePath(dir.path(), clip);
        write("longer");
        const auto b = cachePath(dir.path(), clip);
        QVERIFY(a && b && *a != *b);
        QVERIFY(!cachePath(dir.path(), dir.filePath(QStringLiteral("missing.mp4"))));
    }

    // --- auto-markers end to end ---
    void placesMarkersFromAReferenceRun()
    {
        if (QStandardPaths::findExecutable(QStringLiteral("ffmpeg")).isEmpty()) {
            QSKIP("needs ffmpeg");
        }
        // A trail filmed twice at 320×180 (different speed, frame rate and
        // exposure), encoded losslessly: what's tested is the reading and the
        // placing, not a codec.
        constexpr std::size_t W = 900;
        constexpr std::size_t H = 40;
        const auto trail = world(W, H, 12345);
        auto rideOver = [](double fps, double wait, const std::function<double(double)> &speed) {
            std::vector<double> out(std::size_t(wait * fps), 20.0);
            double p = 20.0;
            double t = 0.0;
            while (p < 800.0) {
                out.push_back(p);
                p += speed(t) / fps;
                t += 1.0 / fps;
            }
            out.insert(out.end(), std::size_t(wait * fps), 800.0);
            return out;
        };
        QTemporaryDir dir;
        auto encode = [&](const QString &path, const std::vector<double> &positions, int fps, float gain,
                          float offset) {
            QProcess ffmpeg;
            ffmpeg.start(QStringLiteral("ffmpeg"),
                {QStringLiteral("-hide_banner"), QStringLiteral("-loglevel"), QStringLiteral("error"),
                    QStringLiteral("-y"), QStringLiteral("-f"), QStringLiteral("rawvideo"),
                    QStringLiteral("-pix_fmt"), QStringLiteral("gray"), QStringLiteral("-s"),
                    QStringLiteral("320x180"), QStringLiteral("-framerate"), QString::number(fps),
                    QStringLiteral("-i"), QStringLiteral("-"), QStringLiteral("-c:v"), QStringLiteral("ffv1"),
                    path});
            QVERIFY(ffmpeg.waitForStarted());
            QByteArray frame(qsizetype(320 * 180), '\0');
            for (const double p : positions) {
                for (int row = 0; row < 180; ++row) {
                    for (int col = 0; col < 320; ++col) {
                        const double wx = p + col / 5.0;
                        const double wy = 4.0 + row / 5.0;
                        const auto x0 = std::size_t(wx);
                        const auto y0 = std::size_t(wy);
                        const auto tx = float(wx - std::trunc(wx));
                        const auto ty = float(wy - std::trunc(wy));
                        auto g = [&](std::size_t a, std::size_t b) {
                            return trail[std::min(b, H - 1) * W + std::min(a, W - 1)];
                        };
                        const float top = g(x0, y0) * (1.0F - tx) + g(x0 + 1, y0) * tx;
                        const float bottom = g(x0, y0 + 1) * (1.0F - tx) + g(x0 + 1, y0 + 1) * tx;
                        const float v = (top * (1.0F - ty) + bottom * ty) * 90.0F * gain + offset;
                        frame[row * 320 + col] = char(std::uint8_t(std::clamp(v, 0.0F, 255.0F)));
                    }
                }
                ffmpeg.write(frame);
                ffmpeg.waitForBytesWritten(-1);
            }
            ffmpeg.closeWriteChannel();
            QVERIFY(ffmpeg.waitForFinished(-1));
            QCOMPARE(ffmpeg.exitCode(), 0);
        };
        const auto refPos = rideOver(60.0, 1.0, [](double t) { return 60.0 + 15.0 * std::sin(t * 0.8); });
        const QString refClip = dir.filePath(QStringLiteral("reference.mkv"));
        encode(refClip, refPos, 60, 1.0F, 40.0F);
        const auto newPos = rideOver(30.0, 3.0, [](double t) { return 45.0 + 20.0 * std::cos(t * 0.5); });
        const QString newClip = dir.filePath(QStringLiteral("new.mkv"));
        encode(newClip, newPos, 30, 0.75F, 25.0F);

        const QString db = dir.filePath(QStringLiteral("timer_db.yaml"));
        {
            QFile f(db);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(QStringLiteral(
                "schema_version: 2\ncourses:\n- id: trail\n  name: Trail\n  sector_count: 2\nruns:\n"
                "- id: ref\n  course_id: trail\n  date: '2026-06-01'\n  filename: reference.mkv\n  "
                "source_fps: 60.0\n  source_path: '%1'\n  marker_frames: {Start: %2, S1: %3, "
                "Finish: %4}\n")
                    .arg(refClip)
                    .arg(crossing(refPos, 100.0))
                    .arg(crossing(refPos, 400.0))
                    .arg(crossing(refPos, 700.0))
                    .toUtf8());
        }
        const QString out = dir.filePath(QStringLiteral("markers.csv"));
        const QString cache = dir.filePath(QStringLiteral("cache"));
        const QStringList args {QStringLiteral("--db"), db, QStringLiteral("auto-markers"),
            QStringLiteral("--reference-run"), QStringLiteral("ref"), QStringLiteral("--clip"), newClip,
            QStringLiteral("--out"), out, QStringLiteral("--cache-dir"), cache};
        QProcess rtimer;
        rtimer.start(QStringLiteral(RTIMER), args);
        QVERIFY(rtimer.waitForFinished(-1));
        const QString report = QString::fromUtf8(rtimer.readAllStandardError());
        QVERIFY2(rtimer.exitCode() == 0, qPrintable(report));
        QVERIFY2(report.contains(QStringLiteral("(good;")), qPrintable(report));

        QFile csv(out);
        QVERIFY(csv.open(QIODevice::ReadOnly));
        const QStringList lines
            = QString::fromUtf8(csv.readAll()).split(QLatin1Char('\n'), Qt::SkipEmptyParts);
        QCOMPARE(lines.value(0), QStringLiteral("name,frame,confidence"));
        const std::pair<const char *, double> expected[]
            = {{"Start", 100.0}, {"S1", 400.0}, {"Finish", 700.0}};
        for (std::size_t i = 0; i < 3; ++i) {
            const QStringList fields = lines.value(qsizetype(i) + 1).split(QLatin1Char(','));
            QCOMPARE(fields.value(0), QString::fromLatin1(expected[i].first));
            const std::int64_t truth = crossing(newPos, expected[i].second);
            QVERIFY2(std::abs(fields.value(1).toLongLong() - truth) <= 1,
                qPrintable(QStringLiteral("%1 vs %2\n%3").arg(fields.value(1)).arg(truth).arg(report)));
        }

        // Both clips were cached; a second run reads them from there.
        QCOMPARE(QDir(cache).entryList(QDir::Files).size(), 2);
        rtimer.start(QStringLiteral(RTIMER), args);
        QVERIFY(rtimer.waitForFinished(-1));
        QCOMPARE(rtimer.exitCode(), 0);

        // Without a source path or clip, it says what's missing.
        rtimer.start(QStringLiteral(RTIMER),
            {QStringLiteral("--db"), db, QStringLiteral("auto-markers"),
                QStringLiteral("--reference-markers"), out, QStringLiteral("--course"),
                QStringLiteral("trail"), QStringLiteral("--clip"), newClip});
        QVERIFY(rtimer.waitForFinished(-1));
        QVERIFY(rtimer.exitCode() != 0);
        QVERIFY(rtimer.readAllStandardError().contains("--reference-clip"));
    }
};

QTEST_GUILESS_MAIN(TestAlign)
#include "test_align.moc"
