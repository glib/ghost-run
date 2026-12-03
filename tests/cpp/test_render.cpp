// The overlay renderer, the encode plan and render jobs (decision 0010, step
// 2), with timer-render's tests ported, and the frames held to the Rust
// renderer's (tests/fixtures/render/, scripts/render-references.sh).

#include "render/encode.h"
#include "render/frame.h"
#include "render/job.h"
#include "render/process.h"

#include <QDir>
#include <QFile>
#include <QImage>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <cmath>

using namespace ghostrun;
using namespace ghostrun::render;

namespace {

constexpr float RowGap = 0.055F * 0.7F;
constexpr float PanelPaddingY = 0.025F * 0.7F;

timer::OverlayPayload payload()
{
    timer::OverlayPayload p;
    p.courseId = QStringLiteral("course");
    p.startFrame = 100;
    p.finishFrame = 400;
    p.sourceFps = 100.0;
    p.markerFrames
        = {{QStringLiteral("Start"), 100}, {QStringLiteral("S1"), 200}, {QStringLiteral("Finish"), 400}};
    p.sectorReferenceSeconds = {1.2, 1.9};
    p.bestLapSeconds = 3.1;
    p.optimalLapSeconds = 3.0;
    return p;
}

std::uint64_t alphaIn(const QByteArray &frame, std::uint32_t width, PixelRect r)
{
    const auto [x, y, w, h] = r;
    std::uint64_t sum = 0;
    for (std::uint32_t row = y; row < y + h; ++row) {
        for (std::uint32_t col = x; col < x + w; ++col) {
            sum += std::uint8_t(frame[(qsizetype(row) * width + col) * 4 + 3]);
        }
    }
    return sum;
}

bool allZero(const QByteArray &b)
{
    return std::all_of(b.cbegin(), b.cend(), [](char c) { return c == 0; });
}

} // namespace

class TestRender : public QObject {
    Q_OBJECT

private slots:
    // --- frames ---
    void panelSitsInTheTopRightCorner()
    {
        const Layout layout(payload(), 3840, 2160);
        const auto [x, y, w, h] = layout.panel;
        QVERIFY2(w >= 960 && w <= 961, qPrintable(QString::number(w)));
        // 16:9: the right margin equals the top margin in pixels (0.016 × 2160).
        QVERIFY(std::abs(int(3840 - (x + w)) - 35) <= 1);
        QVERIFY(std::abs(int(y) - 35) <= 1);
        // LIVE + S1, S2, LAP + BEST, OPTIMAL: 5 gaps plus padding.
        const float expected = (5.0F * RowGap + 2.0F * PanelPaddingY) * 2160.0F;
        QVERIFY(std::abs(float(h) - expected) <= 2.0F);
    }

    void nothingBeforeTheStartThenRowsAsTheyAreReached()
    {
        FrameRenderer r(payload(), 640, 360);
        QByteArray frame = r.blankFrame();
        r.render(50, frame);
        QVERIFY(allZero(frame));
        r.render(150, frame);
        const QByteArray beforeS1 = frame;
        QVERIFY(alphaIn(frame, 640, r.layout().panel) > 0);
        r.render(200, frame);
        QVERIFY2(beforeS1 != frame, "S1's row appears at its marker");
        r.render(400, frame);
        const QByteArray atFinish = frame;
        r.render(900, frame);
        QVERIFY2(atFinish == frame, "held after the finish");
        // Going back to before the start clears the panel again.
        r.render(0, frame);
        QVERIFY(allZero(frame));
    }

    void panelOnlyFramesMatchTheFullFrame()
    {
        FrameRenderer r(payload(), 640, 360);
        const auto [px, py, pw, ph] = r.layout().panel;
        QByteArray full = r.blankFrame();
        QByteArray panel = r.blankPanel();
        for (std::int64_t n : {0, 150, 250, 400}) {
            r.render(n, full);
            r.renderPanel(n, panel);
            for (std::uint32_t row = 0; row < ph; ++row) {
                QCOMPARE(full.mid(qsizetype(((py + row) * 640 + px) * 4), qsizetype(pw) * 4),
                    panel.mid(qsizetype(row * pw * 4), qsizetype(pw) * 4));
            }
        }
    }

    void theGhostRowAddsALineAndTurnsGreenWhenAhead()
    {
        const Style ghost {true};
        const auto plain = Layout(payload(), 3840, 2160).panel;
        const auto with = Layout(payload(), 3840, 2160, ghost).panel;
        QVERIFY(std::abs(float(std::get<3>(with)) - float(std::get<3>(plain)) - RowGap * 2160.0F) <= 2.0F);
        // Without a comparison for every sector, no ghost row.
        auto partial = payload();
        partial.sectorReferenceSeconds[1].reset();
        QCOMPARE(Layout(partial, 3840, 2160, ghost).panel, Layout(partial, 3840, 2160).panel);

        FrameRenderer r(payload(), 1920, 1080, ghost);
        QByteArray frame = r.blankFrame();
        // Half way through S1 (0.5 s ridden), the ghost is 0.6 s in: ahead.
        r.render(150, frame);
        const auto [x, y, w, h] = r.layout().panel;
        const auto top = y + std::uint32_t(RowGap * 1080.0F);
        const auto rows = std::uint32_t(RowGap * 1080.0F);
        int green = 0;
        for (std::uint32_t yy = top; yy < top + rows; ++yy) {
            for (std::uint32_t xx = x; xx < x + w; ++xx) {
                const auto *p = reinterpret_cast<const std::uint8_t *>(frame.constData())
                    + (std::size_t(yy) * 1920 + xx) * 4;
                if (p[3] > 200 && p[1] > 200 && p[0] < 120) {
                    ++green;
                }
            }
        }
        QVERIFY2(green > 10, qPrintable(QStringLiteral("%1 green pixels in the ghost row").arg(green)));
    }

    void outsideThePanelStaysTransparent()
    {
        FrameRenderer r(payload(), 640, 360);
        QByteArray frame = r.blankFrame();
        r.render(400, frame);
        QCOMPARE(alphaIn(frame, 640, {0, 0, std::get<0>(r.layout().panel), 360}), 0U);
    }

    void matchesTheRustRenderer_data()
    {
        QTest::addColumn<bool>("ghost");
        QTest::addColumn<uint>("width");
        QTest::addColumn<uint>("height");
        QTest::addColumn<qlonglong>("frame");
        QTest::addColumn<QList<uint>>("panel");
        QFile manifest(QStringLiteral(GHOSTRUN_FIXTURES "/render/panels.txt"));
        QVERIFY(manifest.open(QIODevice::ReadOnly));
        for (const QByteArray &line : manifest.readAll().split('\n')) {
            const QList<QByteArray> f = line.split(' ');
            if (f.size() != 9) {
                continue;
            }
            QTest::newRow(f[0].constData())
                << (f[1] == "true") << f[2].toUInt() << f[3].toUInt() << f[4].toLongLong()
                << QList<uint> {f[5].toUInt(), f[6].toUInt(), f[7].toUInt(), f[8].toUInt()};
        }
    }

    // Layout exact; pixels within anti-aliasing. FreeType rasterises curves
    // exactly where fontdue flattened them into lines, which shows more on big
    // glyphs: measured at most 15/255 and 0.01% of pixels past 8 at 1080p,
    // 41/255 and 0.23% at 4K. A shifted row or a wrong colour fails by far.
    void matchesTheRustRenderer()
    {
        QFETCH(bool, ghost);
        QFETCH(uint, width);
        QFETCH(uint, height);
        QFETCH(qlonglong, frame);
        QFETCH(QList<uint>, panel);
        FrameRenderer r(payload(), width, height, Style {ghost});
        const auto [x, y, w, h] = r.layout().panel;
        QCOMPARE((QList<uint> {x, y, w, h}), panel);

        QByteArray mine = r.blankPanel();
        r.renderPanel(frame, mine);
        const QImage reference = QImage(QStringLiteral(GHOSTRUN_FIXTURES "/render/%1.png")
                                            .arg(QString::fromLatin1(QTest::currentDataTag())))
                                     .convertToFormat(QImage::Format_RGBA8888);
        QCOMPARE(reference.size(), QSize(int(w), int(h)));
        int worst = 0;
        int past8 = 0;
        for (int row = 0; row < int(h); ++row) {
            const uchar *ref = reference.constScanLine(row);
            const auto *got = reinterpret_cast<const uchar *>(mine.constData()) + qsizetype(row) * w * 4;
            for (int col = 0; col < int(w); ++col) {
                int d = 0;
                for (int k = 0; k < 4; ++k) {
                    d = std::max(d, std::abs(int(ref[col * 4 + k]) - int(got[col * 4 + k])));
                }
                worst = std::max(worst, d);
                past8 += d > 8 ? 1 : 0;
            }
        }
        const int pixels = int(w * h);
        QVERIFY2(worst <= 64, qPrintable(QStringLiteral("a pixel differs by %1").arg(worst)));
        QVERIFY2(past8 * 200 <= pixels,
            qPrintable(QStringLiteral("%1 of %2 pixels differ by more than 8").arg(past8).arg(pixels)));
    }

    // --- encode ---
    void cameraRatesAreExact()
    {
        QCOMPARE(FrameRate::fromFps(59.94), (FrameRate {60000, 1001}));
        QCOMPARE(FrameRate::fromFps(29.97), (FrameRate {30000, 1001}));
        QCOMPARE(FrameRate::fromFps(23.976).num, 24000U);
        QCOMPARE(FrameRate::fromFps(50.0), (FrameRate {50, 1}));
        QCOMPARE(FrameRate::parse(QStringLiteral("60000/1001")), std::optional(FrameRate::fromFps(59.94)));
        QVERIFY(!FrameRate::parse(QStringLiteral("0/0")));
    }

    void plansFitInHalfTheMemory()
    {
        const std::uint64_t gb = 1024ULL * 1024 * 1024;
        // The 4-core, 8 GB devbox: one process, as before.
        QCOMPARE(planFor(3840, 2160, 4, 7 * gb), (Plan {1, 4}));
        // 32 cores with room: a process per ~8 threads.
        QCOMPARE(planFor(3840, 2160, 32, 64 * gb), (Plan {4, 8}));
        // 32 cores but 8 GB free: fewer, within 4 GB.
        const Plan tight = planFor(3840, 2160, 32, 8 * gb);
        const std::uint64_t used = tight.jobs * (663'552'000ULL + tight.threads * 232'243'200ULL);
        QVERIFY(used <= 4 * gb);
        QVERIFY(tight.jobs * tight.threads >= 8);
        // Almost no memory: still one thread.
        QCOMPARE(planFor(3840, 2160, 32, gb / 2), (Plan {1, 1}));
        // Smaller frames pad faster, so one process feeds more threads.
        QCOMPARE(planFor(1920, 1080, 16, 32 * gb), (Plan {1, 16}));
        // No memory figure (not Linux): by cores alone.
        QCOMPARE(planFor(3840, 2160, 16, std::nullopt), (Plan {2, 8}));
    }

    void nonDropTimecode()
    {
        const FrameRate rate = FrameRate::fromFps(50.0);
        const Timecode tc = Timecode::parse(QStringLiteral("01:00:00:00"), rate).value();
        QCOMPARE(tc.frames, 180'000);
        QCOMPARE(tc.plus(51).format(rate), QStringLiteral("01:00:01:01"));
        QVERIFY(!Timecode::parse(QStringLiteral("01:00:00"), rate));
        QVERIFY(!Timecode::parse(QStringLiteral("01:00:00:x"), rate));
    }

    void dropFrameTimecodeSkipsNumbersEachMinute()
    {
        FrameRate rate = FrameRate::fromFps(29.97);
        QCOMPARE(Timecode::parse(QStringLiteral("00:00:59;29"), rate)->plus(1).format(rate),
            QStringLiteral("00:01:00;02"));
        QCOMPARE(Timecode::parse(QStringLiteral("00:09:59;29"), rate)->plus(1).format(rate),
            QStringLiteral("00:10:00;00"));
        // An hour of 29.97 drop-frame is 107,892 frames.
        QCOMPARE(Timecode::parse(QStringLiteral("01:00:00;00"), rate)->frames, 107'892);

        rate = FrameRate::fromFps(59.94);
        QCOMPARE(Timecode::parse(QStringLiteral("00:00:59;59"), rate)->plus(1).format(rate),
            QStringLiteral("00:01:00;04"));
        for (const char *s : {"12:34:56;20", "00:10:00;00", "23:59:59;59"}) {
            QCOMPARE(Timecode::parse(QString::fromLatin1(s), rate)->format(rate), QString::fromLatin1(s));
        }
    }

    void encoderArgumentsMatchTheRustOnes()
    {
        Output out;
        out.path = QStringLiteral("/o/x.mov");
        out.width = 3840;
        out.height = 2160;
        out.region = {2845, 34, 961, 492};
        out.rate = FrameRate::fromFps(59.94);
        out.timecode = QStringLiteral("01:00:00;00");
        out.threads = 4;
        QCOMPARE(encoderArgs(out).join(QLatin1Char(' ')),
            QStringLiteral("-hide_banner -loglevel error -y -f rawvideo -pix_fmt rgba -s 961x492 -framerate "
                           "60000/1001 -i - -vf format=yuva444p10le,pad=3840:2160:2845:34:color=black@0 -c:v "
                           "prores_aw -profile:v 4 -pix_fmt yuva444p10le -vendor apl0 -threads 4 -timecode "
                           "01:00:00;00 /o/x.mov"));
        out.path = QStringLiteral("/o/f_%05d.png");
        out.first = 90;
        QCOMPARE(encoderArgs(out).join(QLatin1Char(' ')),
            QStringLiteral("-hide_banner -loglevel error -y -f rawvideo -pix_fmt rgba -s 961x492 -framerate "
                           "60000/1001 -i - -vf pad=3840:2160:2845:34:color=black@0 -start_number 90 "
                           "/o/f_%05d.png"));
    }

    void aMissingProgramSaysSo()
    {
        int e = 0;
        QVERIFY(!run(QStringLiteral("ghost-run-no-such-program"), {}, &e));
        QCOMPARE(e, ENOENT);
        const auto r = run(QStringLiteral("sh"),
            {QStringLiteral("-c"), QStringLiteral("echo out; echo err >&2; exit 3")}, &e);
        QVERIFY(r);
        QCOMPARE(r->exitCode, 3);
        QCOMPARE(r->out, QByteArray("out\n"));
        QCOMPARE(r->err, QByteArray("err\n"));
    }

    // --- jobs ---
    void fpsMustMatchTheClip()
    {
        const FrameRate ntsc = FrameRate::fromFps(29.97);
        QVERIFY(checkFps(29.97, ntsc));
        QVERIFY(checkFps(30000.0 / 1001.0, ntsc));
        QCOMPARE(checkFps(59.94, ntsc).error().message,
            QStringLiteral(
                "the run is timed at 59.94 fps but the clip is 29.97 fps: the timer would run at the "
                "wrong speed"));
        // 60 against 59.94 is 0.1% off: 0.09 s over a 90 s run.
        QVERIFY(!checkFps(60.0, FrameRate::fromFps(59.94)));
        QCOMPARE(trim(50.0), QStringLiteral("50"));
        QCOMPARE(trim(23.976), QStringLiteral("23.976"));
    }

    void stretchesCoverEveryFrameOnce()
    {
        using B = std::vector<std::pair<std::int64_t, std::int64_t>>;
        QCOMPARE(split(10, 100, 3), (B {{10, 42}, {43, 75}, {76, 109}}));
        QCOMPARE(split(0, 5, 1), (B {{0, 4}}));
    }

    void partialFilesAreHiddenBesideTheOutput()
    {
        QCOMPARE(partialPath(QStringLiteral("/o/clip.overlay.mov")),
            QStringLiteral("/o/.clip.overlay.partial.mov"));
    }

    void rendersInPartsAndJoinsThem()
    {
        if (QStandardPaths::findExecutable(QStringLiteral("ffmpeg")).isEmpty()) {
            QSKIP("needs ffmpeg");
        }
        QTemporaryDir dir;
        const auto p = payload();
        Spec spec;
        spec.payload = &p;
        spec.out = dir.filePath(QStringLiteral("o.mov"));
        spec.size = {320, 180};
        spec.jobs = 2;
        spec.threads = 1;
        std::atomic<std::uint64_t> last = 0;
        const std::atomic<bool> cancel = false;
        const auto r = render::render(
            spec, [&](std::uint64_t done, std::uint64_t) { last = std::max<std::uint64_t>(last, done); },
            cancel);
        QVERIFY2(r, r ? "" : qPrintable(r.error().message));
        // A second before Start to five after Finish, at 100 fps.
        QCOMPARE(r->first, 0);
        QCOMPARE(r->last, 900);
        QCOMPARE(r->plan, (Plan {2, 1}));
        QCOMPARE(r->timecode, QStringLiteral("00:00:00:00"));
        QCOMPARE(last.load(), 901U);
        QCOMPARE(QDir(dir.path()).entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot),
            QStringList {QStringLiteral("o.mov")});
        const auto info = probe(spec.out);
        QVERIFY2(info, info ? "" : qPrintable(info.error().message));
        QCOMPARE(info->width, 320U);
        QCOMPARE(info->rate, (FrameRate {100, 1}));
        QCOMPARE(info->frames, std::optional<std::int64_t>(901));
        QCOMPARE(info->timecode, std::optional<QString>(QStringLiteral("00:00:00:00")));

        // Stopping removes everything it wrote.
        const std::atomic<bool> stop = true;
        spec.out = dir.filePath(QStringLiteral("stopped.mov"));
        QCOMPARE(render::render(spec, {}, stop).error().kind, int(CancelledError));
        QCOMPARE(QDir(dir.path()).entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot),
            QStringList {QStringLiteral("o.mov")});
    }
};

QTEST_GUILESS_MAIN(TestRender)
#include "test_render.moc"
