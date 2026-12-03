// `rtimer-next render` end to end: small overlay files, checked with
// ffprobe (crates/timer-cli/tests/render.rs, ported). Its auto-markers
// counterpart is in test_align.cpp; its arguments are held to the Rust tool's
// by scripts/cli.sh.

#include <QDir>
#include <QFileInfo>
#include <QProcess>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>

namespace {

struct Run {
    int code = -1;
    QString out;
    QString err;
};

Run rtimer(const QStringList &args, const QString &filename = QStringLiteral("GX010999.MP4"),
    const QString &fps = QStringLiteral("59.94"))
{
    const QString root = QStringLiteral(GHOSTRUN_ROOT);
    QProcess p;
    p.start(QStringLiteral(RTIMER),
        QStringList {QStringLiteral("--db"), root + QStringLiteral("/examples/timer_db.yaml"),
            QStringLiteral("render"), QStringLiteral("--course"), QStringLiteral("lower_whistler_a_line"),
            QStringLiteral("--markers"), root + QStringLiteral("/examples/markers.csv"),
            QStringLiteral("--filename"), filename, QStringLiteral("--fps"), fps, QStringLiteral("--date"),
            QStringLiteral("2026-06-01")}
            + args);
    p.waitForFinished(120'000);
    return {.code = p.exitStatus() == QProcess::NormalExit ? p.exitCode() : -1,
        .out = QString::fromUtf8(p.readAllStandardOutput()),
        .err = QString::fromUtf8(p.readAllStandardError())};
}

QString probe(const QString &path)
{
    QProcess p;
    p.start(QStringLiteral("ffprobe"),
        {QStringLiteral("-v"), QStringLiteral("error"), QStringLiteral("-select_streams"),
            QStringLiteral("v:0"), QStringLiteral("-show_entries"),
            QStringLiteral(
                "stream=codec_tag_string,pix_fmt,width,height,r_frame_rate,nb_frames:stream_tags=timecode"),
            QStringLiteral("-of"), QStringLiteral("default=noprint_wrappers=1"), path});
    p.waitForFinished();
    return QString::fromUtf8(p.readAllStandardOutput());
}

} // namespace

class TestRtimerRender : public QObject {
    Q_OBJECT

private slots:
    void rendersATransparentProResFileWithTimecode()
    {
        if (QStandardPaths::findExecutable(QStringLiteral("ffmpeg")).isEmpty()
            || QStandardPaths::findExecutable(QStringLiteral("ffprobe")).isEmpty()) {
            if (qEnvironmentVariableIsSet("REQUIRE_FFMPEG")) {
                QFAIL("REQUIRE_FFMPEG is set but ffmpeg/ffprobe aren't on PATH");
            }
            QSKIP("needs ffmpeg");
        }
        QTemporaryDir dir;
        const QString mov = dir.filePath(QStringLiteral("overlay.mov"));
        // Markers: Start 100 .. Finish 700; one second of pre-roll, no hold.
        const QStringList small {QStringLiteral("--size"), QStringLiteral("320x180"),
            QStringLiteral("--hold"), QStringLiteral("0")};
        Run r = rtimer(QStringList {QStringLiteral("--out"), mov} + small);
        QVERIFY2(r.code == 0, qPrintable(r.err));
        QVERIFY2(r.out.contains(QStringLiteral("starts at clip frame 40")), qPrintable(r.out));
        const QString info = probe(mov);
        for (const char *line :
            {"codec_tag_string=ap4h", "width=320", "height=180", "r_frame_rate=60000/1001", "nb_frames=661",
                "TAG:timecode=00:00:00:40", "pix_fmt=yuva444p"}) {
            QVERIFY2(info.contains(QString::fromLatin1(line)),
                qPrintable(QStringLiteral("missing %1 in\n%2").arg(QString::fromLatin1(line), info)));
        }

        // Split across two ffmpeg processes and joined: the same file.
        const QString split = dir.filePath(QStringLiteral("split.mov"));
        r = rtimer(QStringList {QStringLiteral("--out"), split} + small
            + QStringList {QStringLiteral("--jobs"), QStringLiteral("2")});
        QVERIFY2(r.code == 0, qPrintable(r.err));
        QCOMPARE(probe(split), info);
        QVERIFY(!QFileInfo::exists(dir.filePath(QStringLiteral("split.parts"))));

        QVERIFY(QDir(dir.path()).mkdir(QStringLiteral("seq")));
        r = rtimer(QStringList {QStringLiteral("--out"), dir.filePath(QStringLiteral("seq/f_%05d.png"))}
            + small + QStringList {QStringLiteral("--jobs"), QStringLiteral("2")});
        QVERIFY2(r.code == 0, qPrintable(r.err));
        QStringList expected;
        for (int n = 40; n <= 700; ++n) {
            expected << QStringLiteral("f_%1.png").arg(n, 5, 10, QLatin1Char('0'));
        }
        QCOMPARE(QDir(dir.filePath(QStringLiteral("seq"))).entryList(QDir::Files, QDir::Name), expected);

        // Over that file as the clip: its size, rate and timecode carry
        // over, and the overlay stops at the clip's last frame.
        const QString again = dir.filePath(QStringLiteral("again.mov"));
        r = rtimer({QStringLiteral("--out"), again, QStringLiteral("--source"), mov,
            QStringLiteral("--pre-roll"), QStringLiteral("0")});
        QVERIFY2(r.code == 0, qPrintable(r.err));
        QVERIFY2(
            r.out.contains(QStringLiteral("timecode 00:00:02:20")), qPrintable(r.out)); // 00:00:00:40 + 100
        const QString againInfo = probe(again);
        QVERIFY2(againInfo.contains(QStringLiteral("width=320")), qPrintable(againInfo));
        QVERIFY2(againInfo.contains(QStringLiteral("nb_frames=561")), qPrintable(againInfo)); // 100..=660

        // A --fps that isn't the clip's rate would make the timer run fast
        // or slow.
        const QString wrong = dir.filePath(QStringLiteral("wrong.mov"));
        r = rtimer({QStringLiteral("--source"), mov, QStringLiteral("--out"), wrong}, QStringLiteral("x.MP4"),
            QStringLiteral("29.97"));
        QCOMPARE(r.code, 1);
        QVERIFY2(r.err.contains(QStringLiteral("Use --fps 59.94")), qPrintable(r.err));
        QVERIFY(!QFileInfo::exists(wrong));

        const QString png = dir.filePath(QStringLiteral("finish.png"));
        r = rtimer({QStringLiteral("--out"), png, QStringLiteral("--size"), QStringLiteral("320x180"),
            QStringLiteral("--still"), QStringLiteral("700")});
        QVERIFY2(r.code == 0, qPrintable(r.err));
        QVERIFY(probe(png).contains(QStringLiteral("width=320")));
    }
};

QTEST_GUILESS_MAIN(TestRtimerRender)
#include "test_rtimer_render.moc"
