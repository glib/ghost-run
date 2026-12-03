// The timer core's tests, ported from crates/timer-core (decision 0010, step 1).

#include "timer/board.h"
#include "timer/capturetime.h"
#include "timer/commit.h"
#include "timer/database.h"
#include "timer/edit.h"
#include "timer/file.h"
#include "timer/markers.h"
#include "timer/matching.h"
#include "timer/overlay.h"
#include "timer/preview.h"
#include "timer/py.h"
#include "timer/stats.h"
#include "timer/timing.h"
#include "timer/tracks.h"
#include "timer/validation.h"

#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>
#include <cmath>

using namespace ghostrun::timer;

namespace {

MarkerFrames frames(std::initializer_list<std::pair<const char *, std::int64_t>> items)
{
    MarkerFrames f;
    for (const auto &[n, v] : items) {
        f[QString::fromLatin1(n)] = v;
    }
    return f;
}

std::vector<RawMarker> markers(std::initializer_list<std::pair<const char *, std::int64_t>> items)
{
    std::vector<RawMarker> m;
    for (const auto &[n, v] : items) {
        m.push_back({ QString::fromLatin1(n), v });
    }
    return m;
}

Course course(const QString &id, const QString &name, std::int64_t sectors)
{
    return { id, name, sectors };
}

Value yaml(const char *text)
{
    return parseYaml(QString::fromUtf8(text)).value();
}

bool near(double a, double b)
{
    return std::fabs(a - b) < 1e-9;
}

void writeFile(const QString &path, const QByteArray &bytes)
{
    QFile f(path);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write(bytes);
}

QByteArray readFile(const QString &path)
{
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}

} // namespace

class TestTimer : public QObject {
    Q_OBJECT

private slots:
    // --- py ---
    void coercesLikePython()
    {
        QCOMPARE(py::toStr(yaml("42")), std::optional<QString>(QStringLiteral("42")));
        QCOMPARE(py::toStr(yaml("59.94")), std::optional<QString>(QStringLiteral("59.94")));
        QCOMPARE(py::toStr(yaml("60.0")), std::optional<QString>(QStringLiteral("60.0")));
        QCOMPARE(py::toInt(yaml("100.9")), std::optional<std::int64_t>(100));
        QCOMPARE(py::toInt(yaml("-3.7")), std::optional<std::int64_t>(-3));
        QCOMPARE(py::toInt(yaml("' 7 '")), std::optional<std::int64_t>(7));
        QCOMPARE(py::toFloat(yaml("'29.97'")), std::optional<double>(29.97));
        QVERIFY(!py::truthy(yaml("''")));
        QVERIFY(py::truthy(yaml("'false'")));
        QCOMPARE(py::repr(nullptr), QStringLiteral("None"));
        const Value three = yaml("'3'");
        QCOMPARE(py::repr(&three), QStringLiteral("'3'"));
    }

    void jsonEscapesLikePython()
    {
        QCOMPARE(py::jsonString(QStringLiteral("Start")), QStringLiteral("\"Start\""));
        QCOMPARE(py::jsonString(QStringLiteral("é\"\n")), QStringLiteral("\"\\u00e9\\\"\\n\""));
        QCOMPARE(py::jsonString(QStringLiteral("🚵")), QStringLiteral("\"\\ud83d\\udeb5\""));
    }

    void roundsHalfToEven()
    {
        QCOMPARE(py::roundHalfEven(2.5), 2);
        QCOMPARE(py::roundHalfEven(3.5), 4);
        QCOMPARE(py::roundHalfEven(-2.5), -2);
    }

    void floatReprMatchesRust()
    {
        QCOMPARE(py::floatRepr(1e16), QStringLiteral("1e16"));
        QCOMPARE(py::floatRepr(9999999999999998.0), QStringLiteral("9999999999999998.0"));
        QCOMPARE(py::floatRepr(0.0001), QStringLiteral("0.0001"));
        QCOMPARE(py::floatRepr(0.00009999), QStringLiteral("9.999e-5"));
        QCOMPARE(py::floatRepr(1.5e-7), QStringLiteral("1.5e-7"));
        QCOMPARE(py::floatRepr(0.1 + 0.2), QStringLiteral("0.30000000000000004"));
        QCOMPARE(py::floatRepr(-0.0), QStringLiteral("-0.0"));
        QCOMPARE(py::floatRepr(100.0), QStringLiteral("100.0"));
        QCOMPARE(py::floatRepr(5e-324), QStringLiteral("5e-324"));
    }

    // --- YAML ---
    void resolvesPlainScalarsLikeSerdeNorway()
    {
        QVERIFY(resolvePlainScalar(QStringLiteral("~")).isNull());
        QCOMPARE(resolvePlainScalar(QStringLiteral("True")), Value(true));
        QCOMPARE(resolvePlainScalar(QStringLiteral("0x1F")), Value(31));
        QCOMPARE(resolvePlainScalar(QStringLiteral("-12")), Value(-12));
        QCOMPARE(resolvePlainScalar(QStringLiteral("1e5")), Value(100000.0));
        QCOMPARE(resolvePlainScalar(QStringLiteral("012")), Value(QStringLiteral("012")));
        QCOMPARE(resolvePlainScalar(QStringLiteral("yes")), Value(QStringLiteral("yes")));
        QCOMPARE(resolvePlainScalar(QStringLiteral("2026-05-31")), Value(QStringLiteral("2026-05-31")));
        QCOMPARE(resolvePlainScalar(QStringLiteral(".inf")), Value(INFINITY));
        QCOMPARE(resolvePlainScalar(QStringLiteral("nan")), Value(QStringLiteral("nan")));
        QCOMPARE(resolvePlainScalar(QStringLiteral("1_000")), Value(QStringLiteral("1_000")));
        QCOMPARE(yaml("'5'"), Value(QStringLiteral("5")));
        QVERIFY(!parseYaml(QStringLiteral("a: 1\na: 2\n")).has_value());
    }

    void quotesStringsYamlReadersWouldRetype()
    {
        for (const char *s : { "2026-05-31", "2026-05-31T23:59:59Z", "yes", "On", "off", "null", "~", "123",
                 "1_000", "0x1F", "012", "1:30", "3.5", "1e5", ".inf", "<<", "=" }) {
            QVERIFY2(yamlString(QString::fromLatin1(s)).startsWith(QLatin1Char('\'')), s);
        }
        for (const char *s : { "GX010123.MP4", "Lower Whistler A-Line", "run_2026_05_31_001", "date_fallback",
                 "S1", "GX010123.MP4:129979c14aa405e2" }) {
            QCOMPARE(yamlString(QString::fromLatin1(s)), QString::fromLatin1(s));
        }
        QCOMPARE(yamlString(QString()), QStringLiteral("''"));
        QCOMPARE(yamlString(QStringLiteral("it's")), QStringLiteral("it's"));
        QCOMPARE(yamlString(QStringLiteral("- a")), QStringLiteral("'- a'"));
        QCOMPARE(yamlString(QStringLiteral("a: b")), QStringLiteral("'a: b'"));
        QCOMPARE(yamlString(QStringLiteral("#tag")), QStringLiteral("'#tag'"));
        QCOMPARE(yamlString(QStringLiteral("two\nlines")), QStringLiteral("\"two\\nlines\""));
        QCOMPARE(yamlString(QStringLiteral("Café 🚵\t")), QStringLiteral("\"Caf\\xE9 \\U0001F6B5\\t\""));
        QCOMPARE(yamlString(QStringLiteral("Ūla — 1")), QStringLiteral("\"\\u016Ala \\u2014 1\""));
    }

    void numbersLikePyYaml()
    {
        QCOMPARE(yamlNumber(Value(59.94)), QStringLiteral("59.94"));
        QCOMPARE(yamlNumber(Value(100.0)), QStringLiteral("100.0"));
        QCOMPARE(yamlNumber(Value(1e16)), QStringLiteral("1.0e+16"));
        QCOMPARE(yamlNumber(Value(INFINITY)), QStringLiteral(".inf"));
    }

    void layoutMatchesPyYaml()
    {
        const char *text
            = "a: 1\nlist:\n- id: x\n  inner:\n    k: v\n  tags:\n  - t1\n- plain\nempty: []\nnone: null\n";
        QCOMPARE(emitYaml(yaml(text)), QString::fromLatin1(text));
    }

    // --- capture times ---
    void normalizesToUtcZ()
    {
        auto n = [](const char *s) {
            return capture_time::normalize(QString::fromLatin1(s)).value().value_or(QString());
        };
        QCOMPARE(n("2026-05-31T23:59:59Z"), QStringLiteral("2026-05-31T23:59:59Z"));
        QCOMPARE(n("2026-05-31T16:00:00-07:00"), QStringLiteral("2026-05-31T23:00:00Z"));
        QCOMPARE(n("2026-05-31 10:00:00"), QStringLiteral("2026-05-31T10:00:00Z"));
        QCOMPARE(n("2026-05-31T10:00:00.999"), QStringLiteral("2026-05-31T10:00:00Z"));
        QCOMPARE(n("2026-05-31"), QStringLiteral("2026-05-31T00:00:00Z"));
        QCOMPARE(n("2026-05-31T10"), QStringLiteral("2026-05-31T10:00:00Z"));
        QCOMPARE(n("  "), QString());
        QVERIFY(!capture_time::normalize(QStringLiteral("not a time")).has_value());
        QVERIFY(!capture_time::normalize(QStringLiteral("2026-13-01")).has_value());
    }

    void dateFallbackIsEndOfDayUtc()
    {
        QCOMPARE(capture_time::fromDate(QStringLiteral("2026-05-31")).value(),
            std::optional<QString>(QStringLiteral("2026-05-31T23:59:59Z")));
        auto err
            = [](const char *s) { return capture_time::fromDate(QString::fromLatin1(s)).error().message; };
        QCOMPARE(err("31/05/2026"), QStringLiteral("Invalid isoformat string: '31/05/2026'"));
        QCOMPARE(err("2026-13-01"), QStringLiteral("month must be in 1..12"));
        QCOMPARE(err("2026-02-30"), QStringLiteral("day is out of range for month"));
        QCOMPARE(err("0000-01-01"), QStringLiteral("year 0 is out of range"));
    }

    void readsDjiFilenameInCameraZone()
    {
        const QTimeZone pacific = QTimeZone::fromSecondsAheadOfUtc(-7 * 3600);
        QCOMPARE(capture_time::fromDjiFilename(QStringLiteral("DJI_20260531101500_0001_D.MP4"), pacific),
            std::optional<QString>(QStringLiteral("2026-05-31T17:15:00Z")));
        QVERIFY(!capture_time::fromDjiFilename(QStringLiteral("GX010123.MP4"), pacific));
        QVERIFY(!capture_time::fromDjiFilename(QStringLiteral("DJI_20261301101500_0001_D.MP4"), pacific));
    }

    // --- markers and timing ---
    void markerErrors()
    {
        const Course c = course(QStringLiteral("course"), QStringLiteral("Course"), 4);
        auto errors = [&](const std::vector<RawMarker> &m) { return parseMarkerSnapshot(m, c).errors; };
        QVERIFY(errors(markers({ { "S1", 200 }, { "S2", 350 }, { "S3", 500 }, { "Finish", 700 } }))
                .contains(QStringLiteral("missing marker Start")));
        QVERIFY(errors(markers({ { "Start", 100 }, { "S1", 200 }, { "S1", 210 }, { "S2", 350 }, { "S3", 500 },
                           { "Finish", 700 } }))
                .contains(QStringLiteral("duplicate marker S1")));
        QVERIFY(errors(markers({ { "Start", 100 }, { "S1", 200 }, { "S2", 350 }, { "S3", 500 }, { "S4", 650 },
                           { "Finish", 700 } }))
                .contains(QStringLiteral("unexpected marker S4")));
        QVERIFY(errors(
            markers({ { "Start", 100 }, { "S1", 200 }, { "S2", 190 }, { "S3", 500 }, { "Finish", 700 } }))
                .contains(QStringLiteral("marker S2 frame 190 must be after S1 frame 200")));
        QCOMPARE(errors(markers({ { "Start", 0 }, { "S1", 1 }, { "S2", 2 }, { "S3", 3 }, { "S10", 4 },
                     { "S4", 5 }, { "Lunch", 6 }, { "Finish", 7 } })),
            QStringList({ QStringLiteral("unexpected marker S4"), QStringLiteral("unexpected marker S10") }));
    }

    void timesSectorsAndLaps()
    {
        const Course c = course(QStringLiteral("course"), QStringLiteral("Course"), 4);
        const auto s = parseMarkerSnapshot(
            markers({ { "Start", 100 }, { "S1", 200 }, { "S2", 350 }, { "S3", 500 }, { "Finish", 700 } }), c);
        QVERIFY(s.ok());
        const auto t = computeTiming(*s.snapshot, c, 100.0).value();
        QCOMPARE(t.sectors[1].durationFrames, 150);
        QCOMPARE(t.lapFrames, 600);
        QCOMPARE(formatDuration(t.lapSeconds).value(), QStringLiteral("0:06.000"));

        const auto s2 = parseMarkerSnapshot(
            markers({ { "Start", 0 }, { "S1", 30 }, { "S2", 60 }, { "S3", 90 }, { "Finish", 120 } }), c);
        QCOMPARE(formatDuration(computeTiming(*s2.snapshot, c, 29.97)->lapSeconds).value(),
            QStringLiteral("0:04.004"));
        QCOMPARE(formatDelta(1.204), QStringLiteral("+1.204"));
        QCOMPARE(formatDelta(-0.532), QStringLiteral("-0.532"));
        QCOMPARE(formatDelta(0.0), QStringLiteral("+0.000"));
        QVERIFY(!computeTiming(*s2.snapshot, c, 0.0));
        QVERIFY(!computeTiming(*s2.snapshot, c, NAN));
        QVERIFY(!formatDuration(-0.1));
        QCOMPARE(formatDuration(125.4567).value(), QStringLiteral("2:05.457"));
        QCOMPARE(formatDuration(0.0625).value(), QStringLiteral("0:00.062"));
        QCOMPARE(formatDelta(-0.0625), QStringLiteral("-0.062"));
    }

    // --- matching ---
    void hashMatchesThePythonTool()
    {
        QCOMPARE(
            clipFingerprint(QStringLiteral("GX010123.MP4"),
                frames({ { "Start", 100 }, { "S1", 220 }, { "S2", 360 }, { "S3", 515 }, { "Finish", 700 } })),
            QStringLiteral("GX010123.MP4:129979c14aa405e2"));
    }

    void prefersClipIdThenFingerprint()
    {
        const auto a = frames({ { "Start", 0 }, { "S1", 100 }, { "Finish", 300 } });
        const auto b = frames({ { "Start", 0 }, { "S1", 80 }, { "Finish", 280 } });
        auto run = [](const QString &id, const MarkerFrames &f, const QString &clip) {
            auto r = RunRecord::make(id, QStringLiteral("course"), QStringLiteral("2026-05-31"),
                QStringLiteral("GX010123.MP4"), 100.0, f);
            r.clipId = clip;
            r.fingerprint = clipFingerprint(r.filename, f);
            r.committedAt = QStringLiteral("2026-05-31T10:00:00Z");
            return r;
        };
        const std::vector<RunRecord> runs { run(QStringLiteral("run_a"), a, QStringLiteral("clip-a")),
            run(QStringLiteral("run_b"), b, QStringLiteral("clip-b")) };
        QCOMPARE(findMatchingRun(runs, QStringLiteral("course"), QStringLiteral("GX010123.MP4"), b,
                     QStringLiteral("clip-a"))
                     ->id,
            QStringLiteral("run_a"));
        QCOMPARE(
            findMatchingRun(runs, QStringLiteral("course"), QStringLiteral("GX010123.MP4"), b, std::nullopt)
                ->id,
            QStringLiteral("run_b"));
        QCOMPARE(markerSnapshotHash(a).size(), 16);
    }

    // --- database ---
    void databaseRoundTrip()
    {
        QTemporaryDir dir;
        const QString path = dir.filePath(QStringLiteral("timer_db.yaml"));
        const auto f = frames({ { "Start", 0 }, { "S1", 100 }, { "Finish", 300 } });
        TimerDatabase db;
        db.courses.push_back(course(QStringLiteral("course"), QStringLiteral("Course"), 2));
        auto r = RunRecord::make(QStringLiteral("run_a"), QStringLiteral("course"),
            QStringLiteral("2026-05-31"), QStringLiteral("GX010123.MP4"), 100.0, f);
        r.fingerprint = clipFingerprint(r.filename, f);
        r.committedAt = QStringLiteral("2026-05-31T10:00:00Z");
        db.runs.push_back(r);
        QVERIFY(db.save(path).has_value());
        const auto loaded = TimerDatabase::load(path).value();
        QCOMPARE(loaded.courses, db.courses);
        QCOMPARE(loaded.runs[0].markerFrames, f);
        QCOMPARE(loaded.runs[0].fingerprint, r.fingerprint);
        QVERIFY(!QFile::exists(path + QStringLiteral(".tmp")));
        QCOMPARE(TimerDatabase::load(dir.filePath(QStringLiteral("nope.yaml"))).value(), TimerDatabase());
    }

    void loadsV1AndSavesV2()
    {
        const char *v1
            = "schema_version: 1\ncourses:\n- id: course\n  name: Course\n  sector_count: 2\nruns:\n- id: "
              "run_a\n  course_id: course\n  date: '2026-05-31'\n  filename: GX010123.MP4\n  source_fps: "
              "100.0\n  marker_frames:\n    Finish: 300\n    S1: 100\n    Start: 0\n";
        const auto db = TimerDatabase::fromYaml(QString::fromLatin1(v1), QStringLiteral("db")).value();
        QCOMPARE(db.runs[0].captureTime, std::optional<QString>(QStringLiteral("2026-05-31T23:59:59Z")));
        QCOMPARE(db.runs[0].captureTimeSource, std::optional<QString>(QStringLiteral("date_fallback")));
        const QString saved = db.toYaml();
        QVERIFY(saved.contains(QStringLiteral("schema_version: 2")));
        QVERIFY(saved.contains(QStringLiteral("capture_time: '2026-05-31T23:59:59Z'")));
    }

    void rejectsBadFiles()
    {
        auto err = [](const char *t) {
            return TimerDatabase::fromYaml(QString::fromLatin1(t), QStringLiteral("db")).error().message;
        };
        QVERIFY(err("- not\n- a\n- mapping\n").contains(QStringLiteral("must contain a YAML mapping")));
        QVERIFY(err("schema_version: [unterminated\n").contains(QStringLiteral("could not parse database")));
        QCOMPARE(
            err("courses: []\n"), QStringLiteral("unsupported schema_version None; expected one of 1, 2"));
        QCOMPARE(err("schema_version: '2'\n"),
            QStringLiteral("unsupported schema_version '2'; expected one of 1, 2"));
        QCOMPARE(err(""), QStringLiteral("unsupported schema_version None; expected one of 1, 2"));
        QVERIFY(
            err("schema_version: 2\nruns:\n- id: r\n").startsWith(QStringLiteral("invalid database db:")));
    }

    void saveFailureLeavesNoTempFile()
    {
        QTemporaryDir dir;
        const QString path = dir.filePath(QStringLiteral("timer_db.yaml"));
        QVERIFY(QDir().mkpath(path));
        writeFile(path + QStringLiteral("/keep"), "x");
        const auto r = TimerDatabase().save(path);
        QVERIFY(!r.has_value());
        QCOMPARE(r.error().kind, int(DbWrite));
        QVERIFY(!QFile::exists(path + QStringLiteral(".tmp")));
    }

    // --- careful saving ---
    void savesWithBackupsAndRefusesLostUpdates()
    {
        const QByteArray db
            = "schema_version: 2\ncourses:\n- id: a\n  name: A\n  sector_count: 1\nruns: []\n";
        QTemporaryDir dir;
        const QString path = dir.filePath(QStringLiteral("timer_db.yaml"));
        writeFile(path, db);
        auto [file, data] = DatabaseFile::load(path).value();
        QVERIFY(edit::addCourse(data, QStringLiteral("B"), 2).has_value());
        QVERIFY(file.save(data).has_value());
        QCOMPARE(TimerDatabase::load(path)->courses.size(), 2U);
        const QStringList backups = QDir(file.backupDir()).entryList(QDir::Files);
        QCOMPARE(backups.size(), 1);
        QCOMPARE(readFile(QDir(file.backupDir()).filePath(backups[0])), db);

        writeFile(path, db);
        QVERIFY(edit::addCourse(data, QStringLiteral("C"), 1).has_value());
        QCOMPARE(file.save(data).error().kind, int(SaveChangedOnDisk));
        QCOMPARE(readFile(path), db);

        auto [file2, data2] = DatabaseFile::load(path).value();
        data2.courses[0].sectorCount = 0;
        QCOMPARE(file2.save(data2).error().kind, int(SaveInvalid));
        QCOMPARE(readFile(path), db);
    }

    void keepsALimitedNumberOfBackups()
    {
        QTemporaryDir dir;
        const QString path = dir.filePath(QStringLiteral("db.yaml"));
        writeFile(path, "schema_version: 2\ncourses: []\nruns: []\n");
        auto [file, data] = DatabaseFile::load(path).value();
        for (int i = 0; i < KeepBackups + 3; ++i) {
            QVERIFY(file.save(data).has_value());
            QThread::msleep(2);
        }
        QCOMPARE(QDir(file.backupDir()).entryList(QDir::Files).size(), KeepBackups);
    }

    void aMissingFileIsCreatedWithoutABackup()
    {
        QTemporaryDir dir;
        const QString path = dir.filePath(QStringLiteral("new.yaml"));
        auto [file, data] = DatabaseFile::load(path).value();
        QVERIFY(edit::addCourse(data, QStringLiteral("A"), 1).has_value());
        QVERIFY(file.save(data).has_value());
        QVERIFY(QFile::exists(path));
        QVERIFY(!QFile::exists(file.backupDir()));
    }

    // --- validation ---
    void reportsConsistencyErrors()
    {
        const auto a = frames({ { "Start", 0 }, { "S1", 100 }, { "Finish", 300 } });
        auto run = [](const char *id, const char *c, double fps, MarkerFrames f) {
            return RunRecord::make(QString::fromLatin1(id), QString::fromLatin1(c),
                QStringLiteral("2026-05-31"), QStringLiteral("GX010123.MP4"), fps, std::move(f));
        };
        TimerDatabase valid;
        valid.courses = { course(QStringLiteral("course"), QStringLiteral("Course"), 2) };
        valid.runs = { run("run_a", "course", 100.0, a) };
        QVERIFY(validateDatabase(valid).isEmpty());

        TimerDatabase invalid;
        invalid.courses = { course(QStringLiteral("course"), QStringLiteral("Course"), 2),
            course(QStringLiteral("course"), QStringLiteral("Duplicate"), 2),
            course(QString(), QStringLiteral("Blank ID"), 2),
            course(QStringLiteral("blank_name"), QStringLiteral(" "), 2) };
        invalid.runs = { run("run_a", "course", 100.0, a),
            run("run_a", "course", 100.0, frames({ { "Start", 0 }, { "Finish", 100 } })),
            run("missing_course", "missing", 100.0, a), run("bad_fps", "course", 0.0, a) };
        QCOMPARE(validateDatabase(invalid),
            QStringList({ QStringLiteral("duplicate course id: course"),
                QStringLiteral("course id is required"), QStringLiteral("course blank_name name is required"),
                QStringLiteral("duplicate run id: run_a"), QStringLiteral("run run_a: missing marker S1"),
                QStringLiteral("run missing_course references missing course missing"),
                QStringLiteral("run bad_fps source_fps must be greater than 0") }));

        TimerDatabase source;
        source.courses = valid.courses;
        auto r = run("r", "course", 100.0, frames({ { "Start", 0 }, { "S1", 1 }, { "Finish", 2 } }));
        r.captureTimeSource = QStringLiteral("guess");
        source.runs = { r };
        QCOMPARE(validateDatabase(source),
            QStringList({ QStringLiteral("run r capture_time_source must be one of date_fallback, "
                                         "filename_timestamp, filesystem_created, manual") }));
    }

    // --- stats ---
    void statsCountOnlyCommittedValidRuns()
    {
        const Course c = course(QStringLiteral("course"), QStringLiteral("Course"), 2);
        auto run = [](const char *id, MarkerFrames f) {
            auto r = RunRecord::make(QString::fromLatin1(id), QStringLiteral("course"),
                QStringLiteral("2026-05-31"), QStringLiteral("GX010123.MP4"), 100.0, std::move(f));
            r.committedAt = QStringLiteral("2026-05-31T10:00:00Z");
            return r;
        };
        const auto a = frames({ { "Start", 0 }, { "S1", 100 }, { "Finish", 300 } });
        const auto b = frames({ { "Start", 0 }, { "S1", 80 }, { "Finish", 280 } });
        auto uncommitted = run("run_b", b);
        uncommitted.committed = false;
        auto ignored = run("run_c", b);
        ignored.ignored = true;
        const std::vector<RunRecord> runs { run("run_a", a), uncommitted, ignored,
            run("run_d", frames({ { "Start", 0 }, { "Finish", 100 } })) };
        const auto stats = computeCourseStats(c, runs);
        QCOMPARE(stats.eligibleRuns.size(), 1U);
        QCOMPARE(stats.bestLap->run->id, QStringLiteral("run_a"));
        QCOMPARE(stats.optimalSeconds, std::optional<double>(3.0));

        const std::vector<RunRecord> tie { run("late", a), run("early", a) };
        QCOMPARE(computeCourseStats(c, tie).bestLap->run->id, QStringLiteral("early"));

        const std::vector<RunRecord> mixed {
            run("run_a", frames({ { "Start", 0 }, { "S1", 100 }, { "Finish", 300 } })),
            run("run_b", frames({ { "Start", 0 }, { "S1", 80 }, { "Finish", 320 } }))
        };
        const auto m = computeCourseStats(c, mixed);
        QCOMPARE(m.fastestSectors[0].run->id, QStringLiteral("run_b"));
        QCOMPARE(m.fastestSectors[1].run->id, QStringLiteral("run_a"));
        QCOMPARE(m.optimalSeconds, std::optional<double>(2.8));

        StatsOptions excluding;
        excluding.excludeRunId = QStringLiteral("run_b");
        QCOMPARE(computeCourseStats(c, mixed, excluding).eligibleRuns.size(), 1U);

        auto early = run("early", a);
        early.captureTime = QStringLiteral("2026-05-30T10:00:00Z");
        auto late = run("late", b);
        late.captureTime = QStringLiteral("2026-06-01T10:00:00Z");
        StatsOptions asOf;
        asOf.asOfCaptureTime = QStringLiteral("2026-06-01T10:00:00Z");
        const std::vector<RunRecord> timed { early, late };
        const auto s = computeCourseStats(c, timed, asOf);
        QCOMPARE(s.eligibleRuns.size(), 1U);
        QCOMPARE(s.eligibleRuns[0].run->id, QStringLiteral("early"));
    }

    // --- board ---
    void ranksCountedRunsAndExplainsTheRest()
    {
        const Course c = course(QStringLiteral("c"), QStringLiteral("C"), 2);
        auto run = [](const char *id, const char *date, std::int64_t s1, std::int64_t finish) {
            return RunRecord::make(QString::fromLatin1(id), QStringLiteral("c"), QString::fromLatin1(date),
                QString::fromLatin1(id) + QStringLiteral(".MP4"), 10.0,
                frames({ { "Start", 0 }, { "S1", s1 }, { "Finish", finish } }));
        };
        auto ignored = run("d", "2026-06-04", 10, 20);
        ignored.ignored = true;
        auto other = run("e", "2026-06-05", 10, 20);
        other.courseId = QStringLiteral("elsewhere");
        const std::vector<RunRecord> runs { run("a", "2026-06-01", 100, 300), run("b", "2026-06-02", 90, 310),
            run("c", "2026-06-03", 300, 100), ignored, other };
        const auto board = courseBoard(c, runs);
        QStringList ids;
        for (const auto &r : board.rows) {
            ids << r.runId;
        }
        QCOMPARE(ids,
            QStringList(
                { QStringLiteral("a"), QStringLiteral("b"), QStringLiteral("d"), QStringLiteral("c") }));
        QCOMPARE(board.bestLap->first, QStringLiteral("a"));
        QCOMPARE(board.bestLap->second, 30.0);
        QCOMPARE(board.optimalSeconds, std::optional<double>(29.0));
        QCOMPARE(board.rows[0].rank, std::optional<std::size_t>(1));
        QCOMPARE(board.rows[0].deltaBest, std::optional<double>(0.0));
        QCOMPARE(board.rows[0].fastest, std::vector<bool>({ false, true }));
        QCOMPARE(board.rows[1].deltaBest, std::optional<double>(1.0));
        QCOMPARE(board.rows[1].fastest, std::vector<bool>({ true, false }));
        QCOMPARE(board.rows[2].status, RunStatus::Ignored);
        QVERIFY(!board.rows[2].rank);
        QCOMPARE(board.rows[3].status, RunStatus::Invalid);
        QVERIFY(!board.rows[3].lapSeconds);
    }

    // --- overlay ---
    void theGhostRidesEachSectorAtAnEvenPace()
    {
        OverlayPayload p;
        p.courseId = QStringLiteral("c");
        p.startFrame = 100;
        p.finishFrame = 400;
        p.sourceFps = 10.0;
        p.markerFrames = frames({ { "Start", 100 }, { "S1", 200 }, { "Finish", 400 } });
        p.sectorReferenceSeconds = { 12.0, 16.0 };
        QVERIFY(!p.ghostGap(50));
        QCOMPARE(p.ghostGap(100), std::optional<double>(0.0));
        QVERIFY(near(*p.ghostGap(150), -1.0));
        QVERIFY(near(*p.ghostGap(200), -2.0));
        QVERIFY(near(*p.ghostGap(300), 0.0));
        QVERIFY(near(*p.ghostGap(400), 2.0));
        QVERIFY(near(*p.ghostGap(999), 2.0));
        p.sectorReferenceSeconds = { 12.0, std::nullopt };
        QVERIFY(!p.ghostGap(150));
    }

    void overlayComparesWithEarlierRunsOnly()
    {
        auto stored = [](const char *id, const char *capture, MarkerFrames f) {
            auto r = RunRecord::make(QString::fromLatin1(id), QStringLiteral("course"),
                QString::fromLatin1(capture).left(10), QStringLiteral("GX010001.MP4"), 100.0, std::move(f));
            r.fingerprint = clipFingerprint(r.filename, r.markerFrames);
            r.captureTime = QString::fromLatin1(capture);
            return r;
        };
        TimerDatabase db;
        db.courses = { course(QStringLiteral("course"), QStringLiteral("Course"), 2) };
        db.runs = { stored("a", "2026-05-01T10:00:00Z",
                        frames({ { "Start", 0 }, { "S1", 100 }, { "Finish", 300 } })),
            stored("b", "2026-05-02T10:00:00Z", frames({ { "Start", 0 }, { "S1", 150 }, { "Finish", 320 } })),
            stored("later", "2026-07-01T10:00:00Z",
                frames({ { "Start", 0 }, { "S1", 10 }, { "Finish", 20 } })) };
        auto selected = [](std::vector<RawMarker> m, const char *capture) {
            SelectedRun s;
            s.courseId = QStringLiteral("course");
            s.filename = QStringLiteral("GX010123.MP4");
            s.sourceFps = 100.0;
            s.markers = std::move(m);
            s.captureTime = QString::fromLatin1(capture);
            return s;
        };
        const auto clip = selected(
            markers({ { "Start", 50 }, { "S1", 140 }, { "Finish", 360 } }), "2026-06-01T10:00:00Z");
        const auto best = overlayPayload(db, clip, ComparisonMode::BestLap).value();
        QVERIFY(!best.runId);
        QCOMPARE(best.sectorReferenceSeconds, (std::vector<std::optional<double>> { 1.0, 2.0 }));
        QCOMPARE(best.bestLapSeconds, std::optional<double>(3.0));
        QCOMPARE(best.optimalLapSeconds, std::optional<double>(2.7));
        QCOMPARE(best.finalText(),
            QStringLiteral("LIVE        0:03.100\n"
                           "S1          0:00.900    -0.100\n"
                           "S2          0:02.200    +0.200\n"
                           "LAP         0:03.100    +0.100\n"
                           "BEST        0:03.000\n"
                           "OPTIMAL     0:02.700"));
        const auto optimal = overlayPayload(db, clip, ComparisonMode::Optimal).value();
        QCOMPARE(optimal.sectorReferenceSeconds, (std::vector<std::optional<double>> { 1.0, 1.7 }));
        const auto lap = optimal.rows().back();
        QVERIFY(near(*lap.deltaSeconds, 0.4));
        QCOMPARE(lap.revealFrame, 360);

        auto own
            = selected(markers({ { "Start", 0 }, { "S1", 150 }, { "Finish", 320 } }), "2026-05-02T10:00:00Z");
        own.filename = QStringLiteral("GX010001.MP4");
        const auto p = overlayPayload(db, own, ComparisonMode::BestLap).value();
        QCOMPARE(p.runId, std::optional<QString>(QStringLiteral("b")));
        QCOMPARE(p.generatedName(), QStringLiteral("Resolve Timer - course - b"));
        QCOMPARE(p.bestLapSeconds, std::optional<double>(3.0));

        const auto first = overlayPayload(db,
            selected(markers({ { "Start", 0 }, { "S1", 100 }, { "Finish", 300 } }), "2026-01-01T00:00:00Z"),
            ComparisonMode::BestLap)
                               .value();
        QCOMPARE(first.sectorReferenceSeconds,
            (std::vector<std::optional<double>> { std::nullopt, std::nullopt }));
        QVERIFY(first.finalText().contains(QStringLiteral("S1          0:01.000    --.---")));
        QVERIFY(!first.finalText().contains(QStringLiteral("BEST")));

        const auto live = overlayPayload(db,
            selected(markers({ { "Start", 100 }, { "S1", 200 }, { "Finish", 400 } }), "2026-01-01T00:00:00Z"),
            ComparisonMode::BestLap)
                              .value();
        QCOMPARE(live.elapsedSeconds(0), 0.0);
        QCOMPARE(live.elapsedSeconds(250), 1.5);
        QCOMPARE(live.elapsedSeconds(10000), 3.0);
    }

    // --- preview ---
    void previewsMarkersAsTheyArePlaced()
    {
        const Course c = course(QStringLiteral("c"), QStringLiteral("C"), 2);
        auto run = [](const char *id, std::int64_t s1, std::int64_t finish) {
            return RunRecord::make(QString::fromLatin1(id), QStringLiteral("c"), QStringLiteral("2026-08-17"),
                QString::fromLatin1(id) + QStringLiteral(".MP4"), 10.0,
                frames({ { "Start", 0 }, { "S1", s1 }, { "Finish", finish } }));
        };
        const std::vector<RunRecord> runs { run("a", 100, 300), run("b", 120, 280) };
        auto p = preview(c, runs, frames({ { "Start", 0 }, { "S1", 90 } }), 10.0, std::nullopt);
        QCOMPARE(p.names,
            QStringList({ QStringLiteral("Start"), QStringLiteral("S1"), QStringLiteral("Finish") }));
        QCOMPARE(p.next, std::optional<QString>(QStringLiteral("Finish")));
        QCOMPARE(p.sectors[0].seconds, std::optional<double>(9.0));
        QCOMPARE(p.sectors[0].deltaBest, std::optional<double>(-3.0));
        QVERIFY(p.sectors[0].fastest);
        QVERIFY(!p.sectors[1].seconds);
        QVERIFY(!p.complete && !p.rank);

        const auto m = frames({ { "Start", 10 }, { "S1", 120 }, { "Finish", 300 } });
        p = preview(c, runs, m, 10.0, std::nullopt);
        QVERIFY(p.complete);
        QCOMPARE(p.lapSeconds, std::optional<double>(29.0));
        QCOMPARE(p.bestLapSeconds, std::optional<double>(28.0));
        QCOMPARE(p.deltaBest, std::optional<double>(1.0));
        QCOMPARE(p.rank,
            (std::optional<std::pair<std::size_t, std::size_t>>(
                std::pair<std::size_t, std::size_t> { 2, 3 })));
        QVERIFY(!p.sectors[1].fastest);
        p = preview(c, runs, m, 10.0, QStringLiteral("b"));
        QCOMPARE(p.bestLapSeconds, std::optional<double>(30.0));
        QCOMPARE(p.rank,
            (std::optional<std::pair<std::size_t, std::size_t>>(
                std::pair<std::size_t, std::size_t> { 1, 2 })));

        p = preview(c, {}, frames({ { "Start", 50 }, { "S1", 40 }, { "Finish", 30 } }), 10.0, std::nullopt);
        QVERIFY(p.sectors[0].outOfOrder && p.lapOutOfOrder && !p.complete);
        QCOMPARE(keepForCourse(frames({ { "Start", 1 }, { "S1", 2 }, { "S2", 3 }, { "Finish", 4 } }), c),
            frames({ { "Start", 1 }, { "S1", 2 }, { "Finish", 4 } }));
    }

    // --- commit ---
    void commitsAndUpdatesRuns()
    {
        TimerDatabase d;
        d.courses = { course(QStringLiteral("c"), QStringLiteral("C"), 2) };
        auto clip = [](const char *name) {
            ClipInfo c;
            c.filename = QString::fromLatin1(name);
            c.sourcePath = QStringLiteral("/v/") + c.filename;
            c.sourceFps = 29.97;
            c.captureTime = QStringLiteral("2026-08-17T14:52:36Z");
            c.captureTimeSource = QStringLiteral("filename_timestamp");
            return c;
        };
        auto f = [](std::int64_t s1, std::int64_t finish) {
            return frames({ { "Start", 10 }, { "S1", s1 }, { "Finish", finish } });
        };
        QCOMPARE(
            commit(d, QStringLiteral("c"), clip("a.MP4"), f(100, 200), QStringLiteral("2026-11-24T10:00:00Z"))
                .value(),
            QStringLiteral("run_2026_08_17_001"));
        const auto &run = d.runs[0];
        QCOMPARE(run.date, QStringLiteral("2026-08-17"));
        QCOMPARE(run.captureTime, std::optional<QString>(QStringLiteral("2026-08-17T14:52:36Z")));
        QCOMPARE(
            run.fingerprint, std::optional<QString>(clipFingerprint(QStringLiteral("a.MP4"), f(100, 200))));
        QVERIFY(run.committed && !run.ignored);
        QVERIFY(validateDatabase(d).isEmpty());
        QCOMPARE(commit(d, QStringLiteral("c"), clip("b.MP4"), f(100, 200), QStringLiteral("t")).value(),
            QStringLiteral("run_2026_08_17_002"));

        d.runs[0].ignored = true;
        QCOMPARE(commit(d, QStringLiteral("c"), clip("a.MP4"), f(120, 250), QStringLiteral("t2")).value(),
            QStringLiteral("run_2026_08_17_001"));
        QCOMPARE(d.runs.size(), 2U);
        QCOMPARE(d.runs[0].markerFrames, f(120, 250));
        QVERIFY(d.runs[0].ignored);
        QCOMPARE(d.runs[0].committedAt, std::optional<QString>(QStringLiteral("t2")));

        QCOMPARE(originalName(QStringLiteral("DJI_1.MP4.mov")), QStringLiteral("DJI_1.MP4"));
        QCOMPARE(originalName(QStringLiteral("run.mov")), QStringLiteral("run.mov"));

        TimerDatabase e;
        e.courses = d.courses;
        QVERIFY(!commit(e, QStringLiteral("c"), clip("a.MP4"), frames({ { "Start", 10 }, { "Finish", 20 } }),
            QStringLiteral("t")));
        QVERIFY(!commit(e, QStringLiteral("c"), clip("a.MP4"), f(300, 200), QStringLiteral("t")));
        QVERIFY(!commit(e, QStringLiteral("zz"), clip("a.MP4"), f(100, 200), QStringLiteral("t")));
        QVERIFY(e.runs.empty());

        auto undated = clip("a.MP4");
        undated.captureTime.reset();
        undated.captureTimeSource.reset();
        QVERIFY(commit(e, QStringLiteral("c"), undated, f(100, 200), QStringLiteral("t")).has_value());
        QCOMPARE(e.runs[0].captureTimeSource, std::optional<QString>(QStringLiteral("date_fallback")));
        QVERIFY(validateDatabase(e).isEmpty());
    }

    // --- edits ---
    void editsApplyWholeOrNotAtAll()
    {
        TimerDatabase d;
        d.courses = { course(QStringLiteral("a"), QStringLiteral("A"), 2),
            course(QStringLiteral("b"), QStringLiteral("B"), 2),
            course(QStringLiteral("c"), QStringLiteral("C"), 3) };
        const auto f = frames({ { "Start", 0 }, { "S1", 100 }, { "Finish", 200 } });
        d.runs = { RunRecord::make(QStringLiteral("r1"), QStringLiteral("a"), QStringLiteral("2026-06-01"),
                       QStringLiteral("1.MP4"), 30.0, f),
            RunRecord::make(QStringLiteral("r2"), QStringLiteral("a"), QStringLiteral("2026-06-02"),
                QStringLiteral("2.MP4"), 30.0, f) };
        QVERIFY(edit::moveRuns(d, { QStringLiteral("r1"), QStringLiteral("r2") }, QStringLiteral("b"))
                .has_value());
        QVERIFY(d.runs[0].courseId == QStringLiteral("b") && d.runs[1].courseId == QStringLiteral("b"));
        const TimerDatabase before = d;
        QCOMPARE(edit::moveRuns(d, { QStringLiteral("r1") }, QStringLiteral("c")).error().kind,
            int(edit::SectorMismatch));
        QCOMPARE(edit::moveRuns(d, { QStringLiteral("r1") }, QStringLiteral("zz")).error().message,
            QStringLiteral("no course zz"));
        QCOMPARE(edit::moveRuns(d, { QStringLiteral("r1"), QStringLiteral("nope") }, QStringLiteral("a"))
                     .error()
                     .message,
            QStringLiteral("no run nope"));
        QCOMPARE(d, before);

        QVERIFY(edit::setIgnored(d, { QStringLiteral("r2") }, true).has_value());
        QVERIFY(d.runs[1].ignored && !d.runs[0].ignored);
        QVERIFY(edit::deleteRuns(d, { QStringLiteral("r1") }).has_value());
        QCOMPARE(d.runs.size(), 1U);

        QCOMPARE(edit::addCourse(d, QStringLiteral(" Lower Whistler A-Line "), 4).value(),
            QStringLiteral("lower_whistler_a_line"));
        QCOMPARE(edit::addCourse(d, QStringLiteral("a"), 1).error().message,
            QStringLiteral("there is already a course called a"));
        QCOMPARE(edit::addCourse(d, QStringLiteral("A!"), 1).value(), QStringLiteral("a_2"));
        QCOMPARE(edit::addCourse(d, QString(), 1).error().kind, int(edit::NoName));
        QCOMPARE(edit::addCourse(d, QStringLiteral("x"), 0).error().kind, int(edit::NoSectors));
        QVERIFY(edit::renameCourse(d, QStringLiteral("a"), QStringLiteral("Upper A")).has_value());
        QCOMPARE(d.courses[0].name, QStringLiteral("Upper A"));
        QCOMPARE(edit::renameCourse(d, QStringLiteral("b"), QStringLiteral("upper a")).error().kind,
            int(edit::DuplicateName));
        QVERIFY(validateDatabase(d).isEmpty());
    }

    // --- tracks ---
    void tracksOrderHistoryAndGaps()
    {
        TimerDatabase d;
        d.courses = { course(QStringLiteral("a"), QStringLiteral("Alpha"), 2),
            course(QStringLiteral("b"), QStringLiteral("Bravo"), 2),
            course(QStringLiteral("c"), QStringLiteral("Charlie"), 2) };
        auto run = [](const QString &id, const char *c, const QString &when, std::int64_t s1,
                       std::int64_t s2) {
            auto r = RunRecord::make(id, QString::fromLatin1(c), when.left(10), id + QStringLiteral(".MP4"),
                10.0, frames({ { "Start", 0 }, { "S1", s1 * 10 }, { "Finish", (s1 + s2) * 10 } }));
            r.captureTime = when;
            return r;
        };
        auto at = [](const char *s) {
            return QDateTime::fromString(QString::fromLatin1(s), Qt::ISODate).toUTC();
        };
        d.runs = { run(QStringLiteral("a1"), "a", QStringLiteral("2026-01-01T10:00:00Z"), 30, 30),
            run(QStringLiteral("a2"), "a", QStringLiteral("2026-01-02T10:00:00Z"), 30, 30),
            run(QStringLiteral("a3"), "a", QStringLiteral("2026-01-03T10:00:00Z"), 30, 30),
            run(QStringLiteral("b1"), "b", QStringLiteral("2026-08-01T10:00:00Z"), 40, 40),
            run(QStringLiteral("b2"), "b", QStringLiteral("2026-08-20T10:00:00Z"), 39, 42),
            run(QStringLiteral("c1"), "c", QStringLiteral("2026-08-10T10:00:00Z"), 20, 20) };
        const auto order = tracks::riddenMost(d, at("2026-08-26T12:00:00Z"));
        QCOMPARE(order[0].course.name, QStringLiteral("Bravo"));
        QCOMPARE(order[1].course.name, QStringLiteral("Charlie"));
        QCOMPARE(order[2].course.name, QStringLiteral("Alpha"));
        QCOMPARE(order[0].runs, 2U);
        QCOMPARE(order[0].recentRuns, 2U);
        QCOMPARE(order[0].best->runId, QStringLiteral("b1"));
        QCOMPARE(*order[0].best->when, at("2026-08-01T10:00:00Z"));
        QCOMPARE(order[0].latestGap, std::optional<double>(1.0));
        QCOMPARE(*order[0].lastRidden, at("2026-08-20T10:00:00Z"));

        TimerDatabase h;
        h.courses = d.courses;
        h.runs = { run(QStringLiteral("3"), "a", QStringLiteral("2026-08-03T10:00:00Z"), 29, 30),
            run(QStringLiteral("1"), "a", QStringLiteral("2026-08-01T10:00:00Z"), 31, 31),
            run(QStringLiteral("2"), "a", QStringLiteral("2026-08-02T10:00:00Z"), 32, 32),
            run(QStringLiteral("4"), "a", QStringLiteral("2026-08-04T10:00:00Z"), 28, 30) };
        const auto points = tracks::history(courseBoard(h.courses[0], h.runs), h.runs);
        QStringList marks;
        for (const auto &p : points) {
            marks << p.runId + (p.newBest ? QStringLiteral("*") : QString());
        }
        QCOMPARE(marks,
            QStringList(
                { QStringLiteral("1*"), QStringLiteral("2"), QStringLiteral("3*"), QStringLiteral("4*") }));

        TimerDatabase g;
        g.courses = d.courses;
        g.runs = { run(QStringLiteral("old"), "a", QStringLiteral("2026-01-01T10:00:00Z"), 20, 30) };
        for (int i = 0; i < 6; ++i) {
            g.runs.push_back(run(QStringLiteral("r%1").arg(i), "a",
                QStringLiteral("2026-08-%1T10:00:00Z").arg(10 + i), 21, 33));
        }
        const auto gaps = tracks::sectorGaps(courseBoard(g.courses[0], g.runs), g.runs);
        QCOMPARE(gaps.size(), 2U);
        QCOMPARE(gaps[0].sector, 2U);
        QCOMPARE(gaps[0].fastest, 30.0);
        QCOMPARE(gaps[0].recentMean, 33.0);
        QCOMPARE(gaps[0].gap, 3.0);
        QCOMPARE(gaps[1].sector, 1U);
        QCOMPARE(gaps[1].gap, 1.0);
    }
};

QTEST_GUILESS_MAIN(TestTimer)
#include "test_timer.moc"
