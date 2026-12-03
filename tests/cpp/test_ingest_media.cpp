// The ingest tests that run FFmpeg, ported from crates/ingest (decision 0010,
// step 5): src/pipeline/tests.rs, tests/media.rs, tests/supervision.rs and
// media.rs's own test. Media is made up on the spot (testsrc2 and a sine).

#include "base/sqlite.h"
#include "ingest/discovery.h"
#include "ingest/jobs.h"
#include "ingest/media.h"
#include "ingest/pipeline.h"
#include "ingest/storage.h"
#include "ingest_fixture.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QProcess>
#include <QTest>
#include <QThread>
#include <algorithm>
#include <cstdio>
#include <fcntl.h>
#include <map>
#include <mutex>
#include <set>

using namespace ingest_test;

namespace {

/// A 1 s clip: 96×64 MPEG-4 video, with AAC audio tracks when asked.
void generate(const QString &path, bool audio, bool multitrack)
{
    QStringList args {QStringLiteral("-v"), QStringLiteral("error"), QStringLiteral("-f"),
        QStringLiteral("lavfi"), QStringLiteral("-i"),
        QStringLiteral("testsrc2=size=96x64:rate=30:duration=1")};
    if (audio) {
        args << QStringLiteral("-f") << QStringLiteral("lavfi") << QStringLiteral("-i")
             << QStringLiteral("sine=frequency=440:sample_rate=48000:duration=1");
    }
    if (multitrack) {
        args << QStringLiteral("-f") << QStringLiteral("lavfi") << QStringLiteral("-i")
             << QStringLiteral("sine=frequency=880:sample_rate=44100:duration=1");
    }
    args << QStringLiteral("-map") << QStringLiteral("0:v:0");
    if (audio) {
        args << QStringLiteral("-map") << QStringLiteral("1:a:0");
    }
    if (multitrack) {
        args << QStringLiteral("-map") << QStringLiteral("2:a:0");
    }
    args << QStringLiteral("-c:v") << QStringLiteral("mpeg4") << QStringLiteral("-c:a")
         << QStringLiteral("aac") << QStringLiteral("-f") << QStringLiteral("mp4") << path;
    QProcess p;
    p.start(QStringLiteral("ffmpeg"), args);
    if (!p.waitForFinished(60'000) || p.exitCode() != 0) {
        qFatal("FFmpeg required for these tests: %s", p.readAllStandardError().constData());
    }
}

QByteArray run(const QString &program, const QStringList &args)
{
    QProcess p;
    p.start(program, args);
    if (!p.waitForFinished(60'000) || p.exitStatus() != QProcess::NormalExit || p.exitCode() != 0) {
        qFatal("%s failed: %s", qPrintable(program), p.readAllStandardError().constData());
    }
    return p.readAllStandardOutput();
}

/// Like pipeline/tests.rs's fixture: `count` copies of one clip, scanned and planned.
struct Planned {
    QTemporaryDir dir;
    Batch batch;
    std::optional<Jobs> jobs;

    explicit Planned(int count)
    {
        for (const char *name : {"source", "archive", "editing", "jobs"}) {
            QDir(dir.path()).mkdir(QString::fromLatin1(name));
        }
        const QString first = path("source/0.mp4");
        run(QStringLiteral("ffmpeg"),
            {QStringLiteral("-v"), QStringLiteral("error"), QStringLiteral("-f"), QStringLiteral("lavfi"),
                QStringLiteral("-i"), QStringLiteral("testsrc2=size=96x64:rate=30:duration=1"),
                QStringLiteral("-f"), QStringLiteral("lavfi"), QStringLiteral("-i"),
                QStringLiteral("sine=sample_rate=48000:duration=1"), QStringLiteral("-c:v"),
                QStringLiteral("mpeg4"), QStringLiteral("-c:a"), QStringLiteral("aac"), first});
        for (int i = 1; i < count; ++i) {
            QFile::copy(first, paths::join(dir.path(), QStringLiteral("source/%1.mp4").arg(i)));
        }
        Settings settings;
        settings.source = path("source");
        settings.archive = must(Destination::select(path("archive"), false));
        settings.editing = must(Destination::select(path("editing"), false));
        const auto candidates = must(discovery::scan(settings.source, Cancel()));
        batch = must(pipeline::plan(settings, candidates, Cancel()));
        jobs.emplace(must(Jobs::open(path("jobs"))));
    }
    [[nodiscard]] QString path(const char *name) const
    {
        return paths::join(dir.path(), QString::fromLatin1(name));
    }
};

/// Failures seen on an observer thread, checked on the test's own.
class Failures {
public:
    void add(const QString &message)
    {
        const std::scoped_lock lock(m_mutex);
        m_messages << message;
    }
    [[nodiscard]] QString text() const
    {
        const std::scoped_lock lock(m_mutex);
        return m_messages.join(QLatin1Char('\n'));
    }

private:
    mutable std::mutex m_mutex;
    QStringList m_messages;
};

/// An observer: handles events until 20 s pass with none, or the channel closes.
template<class F> std::thread observe(const Events &events, F handle)
{
    return std::thread([events, handle = std::move(handle)]() mutable {
        while (auto event = events->receive(20'000)) {
            handle(*event);
        }
    });
}

QStringList frameHashes(const QByteArray &framemd5)
{
    QStringList out;
    for (const QByteArray &line : framemd5.split('\n')) {
        if (line.isEmpty() || line.startsWith('#')) {
            continue;
        }
        out << QString::fromLatin1(line.split(',').last().trimmed());
    }
    return out;
}

std::size_t position(const Batch &batch, const std::function<bool(const Item &)> &match)
{
    return static_cast<std::size_t>(std::ranges::find_if(batch.items, match) - batch.items.begin());
}

/// The helper `parentDeathStopsChildAndReleasesLock` starts: it holds the
/// journal's lock through a supervised child until it's killed.
int supervisedChildHelper(const QString &dir)
{
    const Jobs jobs = must(Jobs::open(dir));
    must(media::process(QStringLiteral("sleep"), {QStringLiteral("30")}, {}, jobs.lockFd(), Cancel()));
    return 0;
}

} // namespace

class TestIngestMedia : public QObject {
    Q_OBJECT

private slots:
    // ---- pipeline/tests.rs ----

    void conversionRunsAheadOfArchiveWithTwoAssetsAndOneWorkerPerLane()
    {
        Planned f(3);
        const pipeline::Lanes lanes;
        std::optional<pipeline::Semaphore::Permit> gate = pipeline::Semaphore::acquire(lanes.archive);
        const Events events = std::make_shared<EventChannel>(64);
        Failures failures;
        std::set<std::size_t> prepared;
        std::set<std::size_t> started;
        std::map<Lane, std::size_t> active;
        const QString editing = f.path("editing");
        const QString journal = f.path("jobs/jobs.sqlite3");
        std::thread observer = observe(events, [&](const Event &event) {
            if (const auto *a = std::get_if<ActivityEvent>(&event)) {
                if (a->active) {
                    if (!active.emplace(a->lane, a->item).second) {
                        failures.add(QStringLiteral("Two workers in %1").arg(laneLabel(a->lane)));
                    }
                } else {
                    const auto it = active.find(a->lane);
                    if (it == active.end() || it->second != a->item) {
                        failures.add(QStringLiteral("Activity ended for the wrong item"));
                    } else {
                        active.erase(it);
                    }
                }
                return;
            }
            const auto *e = std::get_if<ItemEvent>(&event);
            if (e == nullptr || !gate) {
                return;
            }
            started.insert(e->index);
            if (started.size() > MaxInFlight) {
                failures.add(QStringLiteral("Unbounded asset queue"));
            }
            const Item &item = e->item;
            if (item.editing != Stage::AwaitingArchive || !item.outputEvidence) {
                return;
            }
            if (item.archive == Stage::Verified) {
                failures.add(QStringLiteral("Archive verified before the gate opened"));
            }
            const Attempt &attempt = item.attempts.back();
            if (!QFileInfo(paths::join(editing, *attempt.stagingPartial)).isFile()
                || !QFileInfo(paths::join(editing, *attempt.editingPartial)).isFile()
                || QFileInfo::exists(paths::join(editing, *item.editingPath))) {
                failures.add(QStringLiteral("Prepared files aren't where they should be"));
            }
            // The temporary path and evidence are durable before workers can publish.
            sqlite::Database db = must(sqlite::Database::open(journal));
            const auto saved
                = must(db.queryValue(QStringLiteral("SELECT manifest FROM batch_items WHERE position=?1"),
                    {static_cast<std::int64_t>(e->index)}));
            const Item savedItem = must(parseItem(std::get<QString>(*saved).toUtf8()));
            if (!savedItem.outputEvidence
                || savedItem.outputEvidence->sha256 != item.outputEvidence->sha256) {
                failures.add(QStringLiteral("Output evidence wasn't journaled first"));
            }
            prepared.insert(e->index);
            if (prepared.size() == MaxInFlight) {
                gate.reset();
            }
        });
        must(pipeline::runWithLanes(*f.jobs, f.batch, std::nullopt, Cancel(), events, lanes));
        events->close();
        observer.join();
        QVERIFY2(failures.text().isEmpty(), qPrintable(failures.text()));
        QVERIFY2(prepared.size() == MaxInFlight, "Local conversions waited for the archive lane");
        QVERIFY2(active.empty(), "Workers still active on return");
        QCOMPARE(f.batch.status, QStringLiteral("Completed"));
        QCOMPARE(f.batch.verifiedFraction(), 1.);
        for (const Item &item : f.batch.items) {
            QVERIFY(std::ranges::any_of(item.outputEvidence->checks,
                [](const QString &s) { return s.contains(QLatin1String("local conversion input")); }));
            QVERIFY(!QFileInfo::exists(paths::join(editing, *item.attempts.back().stagingPartial)));
            QCOMPARE(readFile(paths::join(f.path("archive"), item.archivePath)),
                readFile(paths::join(f.path("source"), item.source.relative)));
        }
    }

    void archiveFailurePreservesOriginalAndKeepsConvertedOutputUnpublished()
    {
        Planned f(1);
        const pipeline::Lanes lanes;
        std::optional<pipeline::Semaphore::Permit> gate = pipeline::Semaphore::acquire(lanes.archive);
        const Events events = std::make_shared<EventChannel>(64);
        const QString archive = f.path("archive");
        const QString disconnected = f.path("archive-disconnected");
        bool sawPrepared = false;
        std::thread observer = observe(events, [&](const Event &event) {
            const auto *e = std::get_if<ItemEvent>(&event);
            if (e != nullptr && gate && e->item.editing == Stage::AwaitingArchive && e->item.outputEvidence) {
                // A symlink destination fails closed, independently of test-user privileges.
                QDir().rename(archive, disconnected);
                QFile::link(disconnected, archive);
                sawPrepared = true;
                gate.reset();
            }
        });
        must(pipeline::runWithLanes(*f.jobs, f.batch, std::nullopt, Cancel(), events, lanes));
        events->close();
        observer.join();
        QVERIFY(sawPrepared);
        const Item &item = f.batch.items[0];
        QCOMPARE(item.archive, Stage::Failed);
        QCOMPARE(item.editing, Stage::Failed);
        QVERIFY(!QFileInfo::exists(paths::join(f.path("editing"), *item.editingPath)));
        QVERIFY(QFileInfo(f.path("source/0.mp4")).isFile());
        // Restore access, discard only recorded partials, then recover without overwriting anything.
        QVERIFY(QFile::remove(archive));
        QVERIFY(QDir().rename(disconnected, archive));
        QVERIFY(must(pipeline::cleanup(*f.jobs, f.batch)) > 0);
        const Drain drain;
        must(pipeline::run(*f.jobs, f.batch, std::nullopt, Cancel(), drain.events));
        QCOMPARE(f.batch.status, QStringLiteral("Completed"));
    }

    void cancellationDrainsAllLanesAndRetainsJournaledPartialsForCleanup()
    {
        Planned f(3);
        const pipeline::Lanes lanes;
        std::optional<pipeline::Semaphore::Permit> gate = pipeline::Semaphore::acquire(lanes.archive);
        const Cancel cancel;
        const Events events = std::make_shared<EventChannel>(64);
        std::map<Lane, std::size_t> active;
        std::thread observer = observe(events, [&](const Event &event) {
            if (const auto *a = std::get_if<ActivityEvent>(&event)) {
                if (a->active) {
                    active[a->lane] = a->item;
                } else {
                    active.erase(a->lane);
                }
            } else if (const auto *e = std::get_if<ItemEvent>(&event);
                e != nullptr && e->item.editing == Stage::Converting && gate) {
                cancel.request();
                gate.reset();
            }
        });
        must(pipeline::runWithLanes(*f.jobs, f.batch, std::nullopt, cancel, events, lanes));
        events->close();
        observer.join();
        QVERIFY2(!gate, "Conversion never started");
        QVERIFY2(active.empty(), "Cancellation returned before workers stopped");
        QCOMPARE(f.batch.status, QStringLiteral("Canceled"));
        QVERIFY2(f.batch.items[2].attempts.empty(), "Started another asset after cancellation");
        for (const Item &item : f.batch.items) {
            QVERIFY(!QFileInfo::exists(paths::join(f.path("editing"), *item.editingPath)));
        }
        must(pipeline::cleanup(*f.jobs, f.batch));
        QVERIFY(must(pipeline::stalePartials(f.batch)).empty());
    }

    void replacedLocalCopyIsRejectedBeforeConversion()
    {
        Planned f(1);
        const pipeline::Lanes lanes;
        std::optional<pipeline::Semaphore::Permit> gate = pipeline::Semaphore::acquire(lanes.editing);
        const Events events = std::make_shared<EventChannel>(64);
        const QString editing = f.path("editing");
        std::thread observer = observe(events, [&](const Event &event) {
            const auto *e = std::get_if<ItemEvent>(&event);
            if (e == nullptr || !gate || e->item.editing != Stage::Pending || e->item.attempts.empty()
                || !e->item.attempts.back().stagingPartial) {
                return;
            }
            const QString path = paths::join(editing, *e->item.attempts.back().stagingPartial);
            if (QFileInfo::exists(path)) {
                const QString replacement = paths::join(editing, QStringLiteral("replacement"));
                writeFile(replacement, readFile(path));
                std::rename(QFile::encodeName(replacement).constData(), QFile::encodeName(path).constData());
                gate.reset();
            }
        });
        must(pipeline::runWithLanes(*f.jobs, f.batch, std::nullopt, Cancel(), events, lanes));
        events->close();
        observer.join();
        QVERIFY(!gate);
        const Item &item = f.batch.items[0];
        QCOMPARE(item.archive, Stage::Verified);
        QCOMPARE(item.editing, Stage::Failed);
        QVERIFY2(item.error->contains(QLatin1String("local copy changed before conversion")),
            qPrintable(*item.error));
        QVERIFY(!QFileInfo::exists(paths::join(editing, *item.editingPath)));
    }

    void conversionOnlyWritesBesideSourcesWithoutArchivingOrOverwriting()
    {
        Planned f(2);
        Settings settings = f.batch.settings;
        settings.workflow = Workflow::Convert;
        settings.archive.reset();
        settings.editing = must(Destination::select(settings.source, false));
        std::vector<Candidate> candidates;
        candidates.reserve(f.batch.items.size());
        for (const Item &i : f.batch.items) {
            candidates.push_back(i.source);
        }
        const QByteArray original = readFile(f.path("source/0.mp4"));
        Batch batch = must(pipeline::plan(settings, candidates, Cancel()));
        QCOMPARE(batch.stagingBytes(), std::uint64_t {0});
        QCOMPARE(batch.archiveBytes, std::uint64_t {0});
        QCOMPARE(batch.items[0].editingPath, std::optional<QString>(QStringLiteral("0.mp4.mov")));
        const Drain drain;
        must(pipeline::run(*f.jobs, batch, std::nullopt, Cancel(), drain.events));
        QCOMPARE(batch.status, QStringLiteral("Completed"));
        QCOMPARE(batch.verifiedFraction(), 1.);
        QCOMPARE(readFile(f.path("source/0.mp4")), original);
        QVERIFY(QDir(f.path("archive"))
                .isEmpty(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot));
        for (const Item &item : batch.items) {
            QCOMPARE(item.archive, Stage::NotRequested);
            QVERIFY(!item.archiveEvidence);
            QVERIFY(item.inputEvidence);
            for (const Attempt &a : item.attempts) {
                QVERIFY(!a.archivePartial && !a.stagingPartial);
            }
            QVERIFY(QFileInfo(paths::join(f.path("source"), *item.editingPath)).isFile());
        }
        const QByteArray converted = readFile(f.path("source/0.mp4.mov"));
        const auto conflict = pipeline::plan(settings, candidates, Cancel());
        QVERIFY(!conflict);
        QVERIFY(conflict.error().message.contains(QLatin1String("already exists")));
        must(pipeline::run(*f.jobs, batch, std::nullopt, Cancel(), drain.events));
        QCOMPARE(batch.status, QStringLiteral("Completed"));
        QCOMPARE(readFile(f.path("source/0.mp4.mov")), converted);
        writeFile(f.path("source/0.mp4"), "changed source");
        must(pipeline::run(*f.jobs, batch, 0, Cancel(), drain.events));
        QCOMPARE(batch.items[0].archive, Stage::NotRequested);
        QCOMPARE(batch.items[0].editing, Stage::Failed);
        QCOMPARE(readFile(f.path("source/0.mp4.mov")), converted);
        must(pipeline::cleanup(*f.jobs, batch));
    }

    // ---- tests/media.rs ----

    void conversionScanSkipsResolveGeneratedTreesButKeepsUnknownMedia()
    {
        QTemporaryDir dir;
        const QString source = dir.path();
        generate(dir.filePath(QStringLiteral("extensionless")), false, false);
        writeFile(dir.filePath(QStringLiteral("broken.mp4")), "not valid video");
        for (const char *folder :
            {"CacheClip", "ProxyMedia", "Proxy", ".gallery", "Resolve Project Backups", "nested/cacheclip"}) {
            QVERIFY(QDir().mkpath(dir.filePath(QString::fromLatin1(folder))));
            writeFile(dir.filePath(QString::fromLatin1(folder) + QStringLiteral("/generated.dvcc")), "cache");
        }
        const Cancel cancel;
        std::vector<std::pair<std::size_t, QString>> checked;
        const auto clips = must(discovery::scanWithProgress(source, cancel, true,
            [&](std::size_t count, const QString &path) { checked.emplace_back(count, path); }));
        QCOMPARE(clips.size(), std::size_t {2});
        QCOMPARE(checked.size(), std::size_t {2});
        for (std::size_t i = 0; i < clips.size(); ++i) {
            QCOMPARE(checked[i].first, i);
            QCOMPARE(checked[i].second, clips[i].relative);
        }
        QVERIFY(std::ranges::any_of(clips,
            [](const Candidate &c) { return c.relative == QLatin1String("extensionless") && c.editing; }));
        QVERIFY(std::ranges::any_of(clips,
            [](const Candidate &c) { return c.relative == QLatin1String("broken.mp4") && c.probeError; }));
        // Archival must still discover everything; explicitly selecting a generated folder is allowed.
        QCOMPARE(must(discovery::scan(source, cancel)).size(), std::size_t {8});
        QCOMPARE(must(discovery::scanWithProgress(dir.filePath(QStringLiteral("CacheClip")), cancel, true,
                          [](std::size_t, const QString &) { }))
                     .size(),
            std::size_t {1});
        cancel.request();
        QVERIFY(!discovery::scanWithProgress(source, cancel, true, [](std::size_t, const QString &) { }));
    }

    void conversionPlanAcceptsVideoWithoutContainerDuration()
    {
        const auto json
            = Json::parse(R"({"streams": [{"index": 0, "codec_type": "video", "codec_name": "hevc",
            "width": 3840, "height": 2160, "pix_fmt": "yuv420p10le"}], "format": {}})");
        QVERIFY(json);
        const Probe probe = must(probeFromJson(*json));
        QVERIFY(probe.video() != nullptr && probe.video()->pixFmt);
        QCOMPARE(probe.duration(), 0.);
    }

    void generatedMediaIngestRetriesAndContentProof()
    {
        QTemporaryDir d;
        for (const char *folder : {"source", "archive", "editing", "jobs"}) {
            QDir(d.path()).mkdir(QString::fromLatin1(folder));
        }
        const QString source = d.filePath(QStringLiteral("source"));
        const QString editing = d.filePath(QStringLiteral("editing"));
        generate(paths::join(source, QStringLiteral("clip.mp4")), true, true);
        generate(paths::join(source, QStringLiteral("clip.mov")), false, false);
        generate(paths::join(source, QStringLiteral("extensionless")), true, false);
        writeFile(paths::join(source, QStringLiteral("clip.srt")), "sidecar");
        writeFile(paths::join(source, QStringLiteral("broken.MP4")), "broken camera original");
        writeFile(paths::join(source, QStringLiteral("notes.txt")), "ordinary file");
        QVERIFY(QFile::link(paths::join(source, QStringLiteral("clip.mp4")),
            paths::join(source, QStringLiteral("symlink.mp4"))));
        const Cancel cancel;
        std::vector<Candidate> candidates = must(discovery::scan(source, cancel));
        QCOMPARE(candidates.size(), std::size_t {6});
        QCOMPARE(std::ranges::count_if(candidates, [](const Candidate &c) { return c.editing; }), 3);
        const auto find = [&](const char *name) -> Candidate & {
            return *std::ranges::find_if(
                candidates, [&](const Candidate &c) { return c.relative == QLatin1String(name); });
        };
        QVERIFY(find("clip.srt").selected);
        QVERIFY(!find("notes.txt").selected);
        Settings settings;
        settings.source = source;
        settings.archive = must(Destination::select(d.filePath(QStringLiteral("archive")), false));
        settings.editing = must(Destination::select(editing, false));
        find("extensionless").editing = false;
        Batch batch = must(pipeline::plan(settings, candidates, cancel));
        Jobs jobs = must(Jobs::open(d.filePath(QStringLiteral("jobs"))));
        const Drain drain;
        must(pipeline::run(jobs, batch, std::nullopt, cancel, drain.events));
        QVERIFY2(batch.status == QLatin1String("Completed"), toJson(batch).pretty().constData());
        QCOMPARE(batch.items.size(), std::size_t {5});
        const auto hash = [](const QString &path, const QString &map, bool audio) {
            QStringList args {QStringLiteral("-v"), QStringLiteral("error"), QStringLiteral("-i"), path,
                QStringLiteral("-map"), map};
            if (audio) {
                args << QStringLiteral("-c:a") << QStringLiteral("pcm_s24le") << QStringLiteral("-f")
                     << QStringLiteral("s24le") << QStringLiteral("-");
            } else {
                args << QStringLiteral("-f") << QStringLiteral("framemd5") << QStringLiteral("-");
            }
            return run(QStringLiteral("ffmpeg"), args);
        };
        for (const Item &item : batch.items) {
            const QString original = paths::join(d.filePath(QStringLiteral("archive")), item.archivePath);
            QCOMPARE(readFile(original), readFile(paths::join(source, item.source.relative)));
            if (!item.editingPath) {
                continue;
            }
            const QString output = paths::join(editing, *item.editingPath);
            const Fd file = must(Fd::open(output, O_RDONLY));
            const Probe probe = must(media::probe(file, jobs.lockFd(), cancel));
            for (const Stream *s : probe.audio()) {
                QCOMPARE(s->codecName, QStringLiteral("pcm_s24le"));
            }
            // Decoded video frame checksums, separate from runtime timing checks.
            QCOMPARE(frameHashes(hash(original, QStringLiteral("0:v:0"), false)),
                frameHashes(hash(output, QStringLiteral("0:v:0"), false)));
            for (std::size_t n = 0; n < probe.audio().size(); ++n) {
                const QString map = QStringLiteral("0:a:%1").arg(n);
                QCOMPARE(hash(original, map, true), hash(output, map, true));
            }
        }
        QVERIFY(QDir(source).removeRecursively());
        const std::size_t archived = position(
            batch, [](const Item &i) { return i.source.relative == QLatin1String("extensionless"); });
        must(pipeline::prepareArchivedEditing(jobs, batch, archived, cancel, drain.events));
        QCOMPARE(batch.items[archived].editing, Stage::Pending);
        must(pipeline::run(jobs, batch, std::nullopt, cancel, drain.events));
        QCOMPARE(batch.status, QStringLiteral("Completed"));
        const std::size_t index = position(batch, [](const Item &i) { return i.editingPath.has_value(); });
        writeFile(paths::join(editing, *batch.items[index].editingPath), "corrupted output");
        must(pipeline::run(jobs, batch, index, cancel, drain.events));
        QCOMPARE(batch.items[index].archive, Stage::Verified);
        QCOMPARE(batch.items[index].editing, Stage::Failed);
    }

    // ---- media.rs ----

    void probeDeadlineReapsChildWithoutCancelingLaterWork()
    {
        QTemporaryDir dir;
        const QString pidFile = dir.filePath(QStringLiteral("pid"));
        const Cancel cancel;
        QElapsedTimer timer;
        timer.start();
        const auto result = media::process(QStringLiteral("sh"),
            {QStringLiteral("-c"), QStringLiteral("echo $$ > \"$1\"; exec sleep 30"),
                QStringLiteral("probe-test"), pidFile},
            {}, std::nullopt, cancel, std::nullopt, std::chrono::milliseconds(200));
        QVERIFY(!result);
        QCOMPARE(result.error().message,
            QStringLiteral("sh timed out after 0.2 seconds. Check file access and retry its probe."));
        QVERIFY(timer.elapsed() < 5000);
        const QByteArray pid = readFile(pidFile).trimmed();
        QVERIFY(!pid.isEmpty());
        QVERIFY2(!QFileInfo::exists(QStringLiteral("/proc/") + QString::fromLatin1(pid)),
            "Timed-out child was not reaped");
        QVERIFY(!cancel.requested());
        must(media::process(QStringLiteral("true"), {}, {}, std::nullopt, cancel));
    }

    void failuresSayHowTheToolEnded()
    {
        const auto exited = media::process(QStringLiteral("sh"),
            {QStringLiteral("-c"), QStringLiteral("echo oops >&2; exit 3")}, {}, std::nullopt, Cancel());
        QCOMPARE(exited.error().message,
            QStringLiteral("sh failed (exit status: 3). Check media/tool support and retry.\noops\n"));
        const auto killed = media::process(QStringLiteral("sh"),
            {QStringLiteral("-c"), QStringLiteral("kill -9 $$")}, {}, std::nullopt, Cancel());
        QCOMPARE(killed.error().message,
            QStringLiteral("sh failed (signal: 9 (SIGKILL)). Check media/tool support and retry.\n"));
        const auto missing
            = media::process(QStringLiteral("ghost-run-no-such-tool"), {}, {}, std::nullopt, Cancel());
        QVERIFY(!missing);
        QVERIFY2(missing.error().message.startsWith(QLatin1String(
                     "Cannot start ghost-run-no-such-tool. Install FFmpeg and ffprobe, then retry.")),
            qPrintable(missing.error().message));
    }

    // ---- tests/supervision.rs ----

    void cancellationWaitsForProcessExit()
    {
        const Cancel cancel;
        std::thread signal([cancel] {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            cancel.request();
        });
        QElapsedTimer timer;
        timer.start();
        const auto result
            = media::process(QStringLiteral("sleep"), {QStringLiteral("30")}, {}, std::nullopt, cancel);
        signal.join();
        QVERIFY(!result);
        QVERIFY(timer.elapsed() < 5000);
    }

    void parentDeathStopsChildAndReleasesLock()
    {
        QTemporaryDir dir;
        QProcess parent;
        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        env.insert(QStringLiteral("RI_SUPERVISION_FIXTURE"), dir.path());
        parent.setProcessEnvironment(env);
        parent.setStandardOutputFile(QProcess::nullDevice());
        parent.setStandardErrorFile(QProcess::nullDevice());
        parent.start(QCoreApplication::applicationFilePath(), {});
        QVERIFY(parent.waitForStarted());
        QElapsedTimer timer;
        timer.start();
        qint64 child = 0;
        const QString tasks = QStringLiteral("/proc/%1/task").arg(parent.processId());
        while (child == 0) {
            for (const QString &task : QDir(tasks).entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
                const QList<QByteArray> pids
                    = readFile(tasks + QLatin1Char('/') + task + QStringLiteral("/children"))
                          .simplified()
                          .split(' ');
                if (const qint64 pid = pids.value(0).toLongLong(); pid > 0) {
                    child = pid;
                }
            }
            if (child == 0 && timer.elapsed() > 5000) {
                parent.kill();
                parent.waitForFinished();
                QFAIL("Supervised worker never started");
            }
            QThread::msleep(20);
        }
        QVERIFY(!Jobs::open(dir.path()));
        parent.kill();
        parent.waitForFinished();
        timer.restart();
        while (!Jobs::open(dir.path())) {
            QVERIFY2(timer.elapsed() < 5000,
                qPrintable(QStringLiteral("Child retained lock after parent death: %1").arg(child)));
            QThread::msleep(20);
        }
        const QByteArray stat = readFile(QStringLiteral("/proc/%1/stat").arg(child));
        QVERIFY2(stat.isEmpty() || stat.split(' ').value(2) == "Z", "Child still running after parent died");
    }
};

int main(int argc, char **argv)
{
    if (qEnvironmentVariableIsSet("RI_SUPERVISION_FIXTURE")) {
        return supervisedChildHelper(qEnvironmentVariable("RI_SUPERVISION_FIXTURE"));
    }
    const QCoreApplication app(argc, argv);
    TestIngestMedia test;
    return QTest::qExec(&test, argc, argv);
}

#include "test_ingest_media.moc"
