// rtimer: the run-database and overlay commands, ported from the retired
// Python CLI with the same arguments and output (tests/fixtures/golden.txt,
// scripts/golden.sh), and render (step 2 of decision 0010). auto-markers
// arrives with step 3.

#include "base/version.h"
#include "cli/markercsv.h"
#include "cli/pyjson.h"
#include "render/job.h"
#include "timer/capturetime.h"
#include "timer/database.h"
#include "timer/matching.h"
#include "timer/overlay.h"
#include "timer/py.h"
#include "timer/stats.h"
#include "timer/timing.h"
#include "timer/validation.h"

#include <QHash>
#include <QRegularExpression>
#include <QStringList>
#include <QTextStream>
#include <QTimeZone>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <optional>

using namespace ghostrun;
using namespace ghostrun::timer;

namespace {

QTextStream &out()
{
    static QTextStream s(stdout);
    return s;
}

QTextStream &err()
{
    static QTextStream s(stderr);
    return s;
}

const char *Usage = R"(Resolve Timer run database tools

Usage: rtimer [OPTIONS] <COMMAND>

Commands:
  courses          List configured courses
  validate-db      Validate database consistency
  normalize-db     Fill derived fields in the database
  runs             List committed run records
  stats            Show course timing statistics
  overlay-payload  Print overlay payload JSON from a marker CSV
  overlay-text     Print final overlay text preview
  render           Render the overlay to a transparent video file (needs ffmpeg)

Options:
      --db <DB>  Path to timer YAML database [default: timer_db.yaml]
  -h, --help     Print help
  -V, --version  Print version
)";

/// Parsed `--name value` options and `--flag`s of one command.
struct Args {
    QString command;
    QHash<QString, QString> options;
    QStringList flags;
};

int usageError(const QString &message)
{
    err() << "error: " << message << "\n\n"
          << QString::fromLatin1(Usage).section(QLatin1Char('\n'), 2, 2)
          << "\n\nFor more information, try '--help'.\n";
    err().flush();
    return 2;
}

/// Python `float()`, as argparse's `type=float`.
std::optional<double> parseFloat(const QString &s)
{
    return py::toFloat(Value(s));
}

Result<SelectedRun> readSelected(const Args &a)
{
    for (const char *required : {"course", "markers", "filename", "fps"}) {
        if (!a.options.contains(QString::fromLatin1(required))) {
            return fail(QStringLiteral("the following required arguments were not provided: --%1")
                    .arg(QString::fromLatin1(required)));
        }
    }
    SelectedRun s;
    s.courseId = a.options.value(QStringLiteral("course"));
    s.filename = a.options.value(QStringLiteral("filename"));
    const auto fps = parseFloat(a.options.value(QStringLiteral("fps")));
    if (!fps) {
        return fail(QStringLiteral("invalid float value: '%1'").arg(a.options.value(QStringLiteral("fps"))));
    }
    s.sourceFps = *fps;
    auto opt = [&](const char *key) -> std::optional<QString> {
        const QString k = QString::fromLatin1(key);
        return a.options.contains(k) ? std::optional<QString>(a.options.value(k)) : std::nullopt;
    };
    s.clipId = opt("clip-id");
    s.runDate = opt("date");
    s.sourcePath = opt("source-path");
    std::optional<QString> captureTime = opt("capture-time");
    if (captureTime && captureTime->isEmpty()) {
        captureTime.reset();
    }
    std::optional<QString> source;
    if (captureTime) {
        source = QString::fromLatin1(capture_time::ManualSource);
    } else {
        captureTime = capture_time::fromDjiFilename(s.filename, QTimeZone::systemTimeZone());
        if (captureTime) {
            source = QString::fromLatin1(capture_time::FilenameTimestampSource);
        }
    }
    if (!captureTime && s.sourcePath && !s.sourcePath->isEmpty()) {
        int e = 0;
        captureTime = capture_time::changedTime(*s.sourcePath, &e);
        if (!captureTime) {
            return fail(QStringLiteral("could not read source file creation time: %1")
                    .arg(cli::pythonOsError(e, *s.sourcePath)));
        }
        source = QString::fromLatin1(capture_time::FilesystemCreatedSource);
    }
    s.captureTime = captureTime;
    s.captureTimeSource = source;
    auto markers = cli::readMarkerCsv(a.options.value(QStringLiteral("markers")));
    if (!markers) {
        return std::unexpected(markers.error());
    }
    s.markers = std::move(*markers);
    return s;
}

QString lapDuration(double seconds)
{
    return formatDuration(seconds).value_or(QStringLiteral("--:--.---"));
}

Value optionalNumber(const std::optional<double> &v)
{
    return v ? Value(*v) : Value();
}

Value payloadJson(const OverlayPayload &p)
{
    Mapping m;
    m.insert(QStringLiteral("course_id"), p.courseId);
    m.insert(QStringLiteral("run_id"), p.runId ? Value(*p.runId) : Value());
    m.insert(QStringLiteral("start_frame"), p.startFrame);
    m.insert(QStringLiteral("finish_frame"), p.finishFrame);
    m.insert(QStringLiteral("source_fps"), p.sourceFps);
    Mapping frames;
    for (const auto &[n, f] : p.markerFrames) {
        frames.insert(n, f);
    }
    m.insert(QStringLiteral("marker_frames"), std::move(frames));
    Sequence refs;
    for (const auto &r : p.sectorReferenceSeconds) {
        refs.push_back(optionalNumber(r));
    }
    m.insert(QStringLiteral("sector_reference_seconds"), std::move(refs));
    m.insert(QStringLiteral("best_lap_seconds"), optionalNumber(p.bestLapSeconds));
    m.insert(QStringLiteral("optimal_lap_seconds"), optionalNumber(p.optimalLapSeconds));
    m.insert(QStringLiteral("comparison_mode"), comparisonModeName(p.comparisonMode));
    m.insert(QStringLiteral("generated_name"), p.generatedName());
    m.insert(QStringLiteral("final_text"), p.finalText());
    Sequence rows;
    for (const auto &r : p.rows()) {
        Mapping row;
        row.insert(QStringLiteral("label"), r.label);
        row.insert(QStringLiteral("seconds"), r.durationSeconds);
        row.insert(QStringLiteral("duration"), duration(r.durationSeconds));
        row.insert(QStringLiteral("delta_seconds"), optionalNumber(r.deltaSeconds));
        row.insert(QStringLiteral("delta"), r.deltaSeconds ? Value(deltaText(r.deltaSeconds)) : Value());
        rows.push_back(std::move(row));
    }
    m.insert(QStringLiteral("rows"), std::move(rows));
    return m;
}

Value statsJson(const QString &courseId, const CourseStats &stats)
{
    Mapping m;
    m.insert(QStringLiteral("course_id"), courseId);
    m.insert(QStringLiteral("eligible_run_count"), std::int64_t(stats.eligibleRuns.size()));
    if (stats.bestLap) {
        Mapping b;
        b.insert(QStringLiteral("run_id"), stats.bestLap->run->id);
        b.insert(QStringLiteral("seconds"), stats.bestLap->timing.lapSeconds);
        b.insert(QStringLiteral("frames"), stats.bestLap->timing.lapFrames);
        m.insert(QStringLiteral("best_lap"), std::move(b));
    } else {
        m.insert(QStringLiteral("best_lap"), Value());
    }
    if (stats.optimalSeconds) {
        Mapping o;
        o.insert(QStringLiteral("seconds"), *stats.optimalSeconds);
        o.insert(QStringLiteral("frames"), stats.optimalFrames ? Value(*stats.optimalFrames) : Value());
        m.insert(QStringLiteral("optimal"), std::move(o));
    } else {
        m.insert(QStringLiteral("optimal"), Value());
    }
    Sequence sectors;
    for (const auto &s : stats.fastestSectors) {
        Mapping f;
        f.insert(QStringLiteral("sector"), s.sector);
        f.insert(QStringLiteral("run_id"), s.run->id);
        f.insert(QStringLiteral("seconds"), s.durationSeconds);
        f.insert(QStringLiteral("frames"), s.durationFrames);
        sectors.push_back(std::move(f));
    }
    m.insert(QStringLiteral("fastest_sectors"), std::move(sectors));
    return m;
}

/// Runs one command; an error is printed as `Error: ...` with exit 1.
/// `rtimer render`: the overlay as one transparent video file to lay over the
/// clip, instead of a Fusion comp.
Result<int> renderCommand(const OverlayPayload &payload, const Args &a)
{
    if (!a.options.contains(QStringLiteral("out"))) {
        return fail(QStringLiteral("the following required arguments were not provided: --out <OUT>"));
    }
    render::Spec spec;
    spec.payload = &payload;
    spec.out = a.options.value(QStringLiteral("out"));
    if (a.options.contains(QStringLiteral("size"))) {
        const QString size = a.options.value(QStringLiteral("size"));
        const qsizetype x = size.indexOf(QRegularExpression(QStringLiteral("[xX]")));
        if (x < 0) {
            return fail(QStringLiteral("invalid value '%1' for '--size <SIZE>': size must be WIDTHxHEIGHT")
                    .arg(size));
        }
        bool okW = false;
        bool okH = false;
        const uint w = size.left(x).trimmed().toUInt(&okW);
        const uint h = size.mid(x + 1).trimmed().toUInt(&okH);
        if (!okW || !okH || w == 0 || h == 0 || w % 2 != 0 || h % 2 != 0) {
            return fail(
                QStringLiteral("invalid value '%1' for '--size <SIZE>': size must be WIDTHxHEIGHT, both even")
                    .arg(size));
        }
        spec.size = {w, h};
    }
    for (auto [name, target] : {std::pair {"pre-roll", &spec.preRoll}, std::pair {"hold", &spec.hold}}) {
        const QString key = QString::fromLatin1(name);
        if (a.options.contains(key)) {
            bool ok = false;
            *target = a.options.value(key).toDouble(&ok);
            if (!ok) {
                return fail(QStringLiteral("invalid value '%1' for '--%2 <%3>': invalid float literal")
                        .arg(a.options.value(key), key,
                            key.toUpper().replace(QLatin1Char('-'), QLatin1Char('_'))));
            }
        }
    }
    for (auto [name, target] : {std::pair {"jobs", &spec.jobs}, std::pair {"threads", &spec.threads}}) {
        const QString key = QString::fromLatin1(name);
        if (a.options.contains(key)) {
            bool ok = false;
            const uint n = a.options.value(key).toUInt(&ok);
            if (!ok || n < 1) {
                return fail(QStringLiteral("invalid value '%1' for '--%2 <%3>': %1 is not in 1..4294967296")
                        .arg(a.options.value(key), key, key.toUpper()));
            }
            *target = n;
        }
    }
    std::optional<render::SourceInfo> info;
    if (a.options.contains(QStringLiteral("source"))) {
        const QString source = a.options.value(QStringLiteral("source"));
        auto probed = render::probe(source);
        if (!probed) {
            return std::unexpected(probed.error());
        }
        info = *probed;
        // --fps turns marker frames into seconds; if it isn't the clip's rate,
        // the timer runs fast or slow against the video.
        const double actual = info->rate.fps();
        if (std::abs((payload.sourceFps - actual) / actual) > 1e-4) {
            return fail(
                QStringLiteral("--fps %1 doesn't match %2, which is %3 fps: the timer would run at the wrong "
                               "speed. Use --fps %3")
                    .arg(render::trim(payload.sourceFps), source, render::trim(actual)));
        }
        spec.source = &*info;
    }
    if (a.options.contains(QStringLiteral("still"))) {
        bool ok = false;
        const qlonglong n = a.options.value(QStringLiteral("still")).toLongLong(&ok);
        if (!ok) {
            return fail(
                QStringLiteral("invalid value '%1' for '--still <STILL>': invalid digit found in string")
                    .arg(a.options.value(QStringLiteral("still"))));
        }
        if (auto r = render::still(spec, n); !r) {
            return std::unexpected(r.error());
        }
        out() << "Wrote " << spec.out << " (clip frame " << n << ")\n";
        return 0;
    }
    const std::atomic<bool> cancel = false;
    const auto r = render::render(spec, {}, cancel);
    if (!r) {
        return std::unexpected(r.error());
    }
    out() << "Wrote " << spec.out << ": " << r->frames() << " frames (" << r->width << 'x' << r->height
          << ", " << QString::number(r->rate.fps(), 'f', 3) << " fps) in "
          << QString::number(r->seconds, 'f', 1) << " s ("
          << QString::number(double(r->frames()) / std::max(r->seconds, 1e-9), 'f', 0) << " frames/s; "
          << r->plan.jobs << " ffmpeg x " << r->plan.threads << " threads)\n";
    if (spec.out.contains(QLatin1Char('%'))) {
        out() << "Its frames are numbered by clip frame, from " << r->first << " to " << r->last << ".\n";
    } else {
        out() << "It starts at clip frame " << r->first << ", timecode " << r->timecode
              << ". Put it on the track above the clip at that frame, or select both and use Auto Align "
                 "Clips > "
                 "Based on Timecode.\n";
    }
    return 0;
}

Result<int> run(const QString &dbPath, const Args &a)
{
    auto loaded = TimerDatabase::load(dbPath);
    if (!loaded) {
        return std::unexpected(loaded.error());
    }
    TimerDatabase &db = *loaded;
    const QString &cmd = a.command;
    if (cmd == u"courses") {
        for (const auto &c : db.courses) {
            out() << c.id << '\t' << c.name << '\t' << c.sectorCount << " sectors\n";
        }
    } else if (cmd == u"validate-db") {
        const QStringList errors = validateDatabase(db);
        if (errors.isEmpty()) {
            out() << "Database OK\n";
        } else {
            for (const auto &e : errors) {
                out() << e << '\n';
            }
            return 1;
        }
    } else if (cmd == u"normalize-db") {
        int updated = 0;
        for (auto &r : db.runs) {
            const QString fp = clipFingerprint(r.filename, r.markerFrames);
            if (r.fingerprint != fp) {
                r.fingerprint = fp;
                ++updated;
            }
        }
        if (auto saved = db.save(dbPath); !saved) {
            return std::unexpected(saved.error());
        }
        out() << "Updated " << updated << " run fingerprints\n";
    } else if (cmd == u"runs") {
        std::vector<const RunRecord *> runs;
        const bool filtered = a.options.contains(QStringLiteral("course"));
        const QString course = a.options.value(QStringLiteral("course"));
        for (const auto &r : db.runs) {
            if (!filtered || r.courseId == course) {
                runs.push_back(&r);
            }
        }
        std::stable_sort(runs.begin(), runs.end(), [](const RunRecord *x, const RunRecord *y) {
            return std::tie(x->courseId, x->date, x->id) < std::tie(y->courseId, y->date, y->id);
        });
        for (const auto *r : runs) {
            QStringList flags {r->committed ? QStringLiteral("committed") : QStringLiteral("uncommitted")};
            if (r->ignored) {
                flags << QStringLiteral("ignored");
            }
            out() << r->id << '\t' << r->courseId << '\t' << r->date << '\t' << flags.join(QLatin1Char(','))
                  << '\t' << r->filename << '\n';
        }
    } else if (cmd == u"stats") {
        auto course = db.courseById(a.options.value(QStringLiteral("course")));
        if (!course) {
            return std::unexpected(course.error());
        }
        const CourseStats stats = computeCourseStats(**course, db.runs);
        if (a.flags.contains(QStringLiteral("json"))) {
            out() << cli::pythonJson(statsJson((*course)->id, stats)) << '\n';
        } else {
            out() << "Course: " << (*course)->name << '\n';
            out() << "Eligible runs: " << stats.eligibleRuns.size() << '\n';
            if (stats.bestLap) {
                out() << "Best: " << lapDuration(stats.bestLap->timing.lapSeconds) << " ("
                      << stats.bestLap->run->id << ")\n";
            } else {
                out() << "Best: --:--.---\n";
            }
            if (stats.optimalSeconds) {
                out() << "Optimal: " << lapDuration(*stats.optimalSeconds) << '\n';
            } else {
                out() << "Optimal: --:--.---\n";
            }
        }
    } else if (cmd == u"overlay-payload" || cmd == u"overlay-text") {
        auto selected = readSelected(a);
        if (!selected) {
            return std::unexpected(selected.error());
        }
        const ComparisonMode mode = a.options.value(QStringLiteral("mode")) == u"optimal"
            ? ComparisonMode::Optimal
            : ComparisonMode::BestLap;
        auto payload = overlayPayload(db, *selected, mode);
        if (!payload) {
            return std::unexpected(payload.error());
        }
        if (cmd == u"overlay-payload") {
            out() << cli::pythonJson(payloadJson(*payload)) << '\n';
        } else {
            out() << payload->finalText() << '\n';
        }
    } else if (cmd == u"render") {
        auto selected = readSelected(a);
        if (!selected) {
            return std::unexpected(selected.error());
        }
        const ComparisonMode mode = a.options.value(QStringLiteral("mode")) == u"optimal"
            ? ComparisonMode::Optimal
            : ComparisonMode::BestLap;
        auto payload = overlayPayload(db, *selected, mode);
        if (!payload) {
            return std::unexpected(payload.error());
        }
        return renderCommand(*payload, a);
    }
    return 0;
}

} // namespace

int main(int argc, char *argv[])
{
    // No QCoreApplication: it warns on stderr about a non-UTF-8 locale, and
    // rtimer's output (stderr included) is held to golden.txt.
    QStringList argv0;
    for (int i = 1; i < argc; ++i) {
        argv0 << QString::fromLocal8Bit(argv[i]);
    }

    static const QStringList commands {QStringLiteral("courses"), QStringLiteral("validate-db"),
        QStringLiteral("normalize-db"), QStringLiteral("runs"), QStringLiteral("stats"),
        QStringLiteral("overlay-payload"), QStringLiteral("overlay-text"), QStringLiteral("render")};
    static const QStringList flags {QStringLiteral("json")};
    static const QStringList modes {QStringLiteral("best_lap"), QStringLiteral("optimal")};

    QString dbPath = QStringLiteral("timer_db.yaml");
    Args a;
    for (qsizetype i = 0; i < argv0.size(); ++i) {
        const QString &arg = argv0[i];
        if (arg == u"-h" || arg == u"--help") {
            out() << Usage;
            return 0;
        }
        if (arg == u"-V" || arg == u"--version") {
            out() << "rtimer " << version() << '\n';
            return 0;
        }
        if (arg.startsWith(QLatin1String("--"))) {
            QString name = arg.mid(2);
            QString value;
            bool hasValue = false;
            if (const auto eq = name.indexOf(QLatin1Char('=')); eq >= 0) {
                value = name.mid(eq + 1);
                name = name.left(eq);
                hasValue = true;
            }
            if (flags.contains(name)) {
                a.flags << name;
                continue;
            }
            if (!hasValue) {
                if (i + 1 >= argv0.size()) {
                    return usageError(
                        QStringLiteral("a value is required for '--%1 <%2>' but none was supplied")
                            .arg(name, name.toUpper()));
                }
                value = argv0[++i];
            }
            if (name == u"db") {
                dbPath = value;
            } else {
                if (name == u"mode" && !modes.contains(value)) {
                    return usageError(QStringLiteral("invalid value '%1' for '--mode <MODE>'").arg(value));
                }
                a.options.insert(name, value);
            }
            continue;
        }
        if (a.command.isEmpty() && commands.contains(arg)) {
            a.command = arg;
            continue;
        }
        return usageError(QStringLiteral("unexpected argument '%1' found").arg(arg));
    }
    if (a.command.isEmpty()) {
        err() << Usage;
        return 2;
    }
    const auto result = run(dbPath, a);
    out().flush();
    if (!result) {
        err() << "Error: " << result.error().message << '\n';
        err().flush();
        return 1;
    }
    return *result;
}
