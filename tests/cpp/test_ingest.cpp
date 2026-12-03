// The ingest tests that need no FFmpeg, ported from crates/ingest (decision
// 0010, step 5): tests/core.rs and the modules' own tests, plus byte-for-byte
// round trips of what the Rust code writes (tests/fixtures/ingest).

#include "base/sqlite.h"
#include "ingest/cards.h"
#include "ingest/catalog.h"
#include "ingest/jobs.h"
#include "ingest/layout.h"
#include "ingest/pipeline.h"
#include "ingest/storage.h"
#include "ingest/verification.h"
#include "ingest_fixture.h"

#include <QSet>
#include <QTest>
#include <fcntl.h>
#include <unistd.h>

using namespace ingest_test;

namespace {

QString fixtures()
{
    return QStringLiteral(GHOSTRUN_FIXTURES "/ingest");
}

Candidate bare(const QString &name, std::optional<QString> sidecarFor = std::nullopt)
{
    Candidate c;
    c.relative = name;
    c.selected = true;
    c.editing = true;
    c.sidecarFor = std::move(sidecarFor);
    return c;
}

QStringList placed(const std::vector<Candidate> &all, const QStringList &taken)
{
    std::vector<const Candidate *> selected;
    selected.reserve(all.size());
    for (const Candidate &c : all) {
        selected.push_back(&c);
    }
    QSet<QString> folded;
    for (const QString &t : taken) {
        folded.insert(t.toLower());
    }
    return must(layout::archivePaths(
        all, selected, [&](const QString &p) -> Result<bool> { return folded.contains(p.toLower()); }));
}

QString archived(const Fixture &f, const Item &item)
{
    return paths::join(f.settings.archive->path, item.archivePath);
}

} // namespace

class TestIngest : public QObject {
    Q_OBJECT

private slots:
    // ---- What the Rust code writes, read and written back byte for byte ----

    void journalRoundTrips()
    {
        const QList<QByteArray> lines = readFile(fixtures() + QStringLiteral("/journal.jsonl")).split('\n');
        QCOMPARE(lines.size(), qsizetype {4}); // header, two items, and the end
        const Batch header = must(parseBatch(lines[0]));
        QVERIFY(header.items.empty());
        QCOMPARE(toJson(header).compact(), lines[0]);
        Batch batch = header;
        for (int i = 1; i <= 2; ++i) {
            const Item item = must(parseItem(lines[i]));
            QCOMPARE(toJson(item).compact(), lines[i]);
            batch.items.push_back(item);
        }
        QCOMPARE(lines[3], QByteArray());
        // The pretty report (`diagnostics::export`).
        QCOMPARE(toJson(batch).pretty(), readFile(fixtures() + QStringLiteral("/report.json")));
        // What the batch holds.
        QCOMPARE(batch.items[0].archive, Stage::Verified);
        QCOMPARE(batch.items[0].editing, Stage::AwaitingArchive);
        QCOMPARE(batch.items[0].source.probe->streams[0].sideDataList.array()->at(0)["rotation"].i64(),
            std::optional<std::int64_t>(-90));
        QCOMPARE(batch.items[1].source.sidecarFor, std::optional<QString>(batch.items[0].source.relative));
        QCOMPARE(batch.settings.textScale, 1.25);
        QCOMPARE(batch.skipped, std::uint64_t {3});
    }

    void settingsRoundTrip()
    {
        for (const char *name :
            {"settings.toml", "settings-odd.toml", "settings-default.toml", "settings-quotes.toml"}) {
            const QByteArray text = readFile(fixtures() + QLatin1Char('/') + QLatin1String(name));
            const Settings s = must(Settings::fromToml(text));
            QCOMPARE(s.toToml(), text);
        }
        const Settings odd
            = must(Settings::fromToml(readFile(fixtures() + QStringLiteral("/settings-odd.toml"))));
        QCOMPARE(odd.source, QStringLiteral("/media/it's \"quoted\" \\ back"));
        QCOMPARE(odd.workflow, Workflow::Convert);
        QVERIFY(!odd.archive);
        QCOMPARE(Settings().toToml(), readFile(fixtures() + QStringLiteral("/settings-default.toml")));
        // The settings inside a batch are the same as the file's.
        const QList<QByteArray> lines = readFile(fixtures() + QStringLiteral("/journal.jsonl")).split('\n');
        const Settings fromBatch = must(parseBatch(lines[0])).settings;
        QCOMPARE(fromBatch.toToml(), readFile(fixtures() + QStringLiteral("/settings.toml")));
    }

    void tomlStringsTakeTomlWritersForm()
    {
        Settings s;
        const auto source = [&](const QString &text) {
            s.source = text;
            return s.toToml().split('\n').at(1);
        };
        QCOMPARE(source(QStringLiteral("/plain/path:1")), QByteArray("source = \"/plain/path:1\""));
        QCOMPARE(source(QStringLiteral("é")), QByteArray("source = \"é\""));
        QCOMPARE(source(QStringLiteral("a\\b")), QByteArray("source = 'a\\b'"));
        QCOMPARE(source(QStringLiteral("say \"hi\"")), QByteArray("source = 'say \"hi\"'"));
        QCOMPARE(source(QStringLiteral("tab\there")), QByteArray("source = \"tab\\there\""));
        QCOMPARE(source(QStringLiteral("bell\x07")), QByteArray("source = \"bell\\u0007\""));
    }

    void doublesPrintAsRustDoes()
    {
        QCOMPARE(shortestDouble(1.0), QByteArray("1.0"));
        QCOMPARE(shortestDouble(1.25), QByteArray("1.25"));
        QCOMPARE(shortestDouble(1e21), QByteArray("1e21"));
        QCOMPARE(shortestDouble(1.5e-7), QByteArray("1.5e-7"));
        QCOMPARE(displayDouble(30.0), QStringLiteral("30"));
        QCOMPARE(displayDouble(0.2), QStringLiteral("0.2"));
        QCOMPARE(displayDouble(1e21), QStringLiteral("1000000000000000000000"));
        QCOMPARE(displayDouble(1.5e-7), QStringLiteral("0.00000015"));
    }

    // ---- tests/core.rs ----

    void safeNamesAreCasefoldDistinctAndKeepExtensions()
    {
        const QStringList names {QStringLiteral("DCIM/Clip.MP4"), QStringLiteral("DCIM/clip.mp4"),
            QStringLiteral("DCIM/clip.mov"), QStringLiteral("DCIM/clip"), QStringLiteral("DCIM/clip./x"),
            QStringLiteral("DCIM/é:?.mp4"), QStringLiteral("DCIM/~41")};
        QSet<QString> mapped;
        for (const QString &n : names) {
            mapped.insert(must(safeRelative(n)).toLower());
        }
        QCOMPARE(mapped.size(), names.size());
        QVERIFY(!safeRelative(QStringLiteral("../escape")));
        QVERIFY(!safeRelative(QString(100, QLatin1Char('A'))));
    }

    void mountParserDecodesPathsWithoutRetainingCredentials()
    {
        const auto mounts = parseMounts(QStringLiteral(
            "23 1 0:50 / /mnt/My\\040NAS rw - cifs //nas/video rw,username=secret,password=hidden\n"));
        QCOMPARE(mounts[0].point, QStringLiteral("/mnt/My NAS"));
        QCOMPARE(mounts[0].stable(), QStringLiteral("cifs|//nas/video|/"));
    }

    void noClobberAndSymlinkEscapeAreRejected()
    {
        QTemporaryDir dir;
        QTemporaryDir outside;
        const Root root = must(Root::source(dir.path()));
        QVERIFY(must(root.capabilities()).contains(QLatin1String("no-clobber")));
        {
            const Fd file = must(root.create(QStringLiteral(".ri-test.partial")));
            must(file.writeAll(QByteArrayView("new")));
        }
        writeFile(dir.filePath(QStringLiteral("final")), "existing");
        QVERIFY(!root.publish(QStringLiteral(".ri-test.partial"), QStringLiteral("final")));
        QCOMPARE(readFile(dir.filePath(QStringLiteral("final"))), QByteArray("existing"));
        QVERIFY(QFile::link(outside.path(), dir.filePath(QStringLiteral("escape"))));
        QVERIFY(!root.create(QStringLiteral("escape/file")));
        QVERIFY(!root.create(QStringLiteral("../file")));
        QVERIFY(!root.removeOwned(QStringLiteral("final")));
    }

    void replacedRootAndWrongExpectedShareFailClosed()
    {
        QTemporaryDir temp;
        const QString path = temp.filePath(QStringLiteral("root"));
        QVERIFY(QDir().mkdir(path));
        const Root root = must(Root::source(path));
        QVERIFY(QDir().rename(path, temp.filePath(QStringLiteral("old"))));
        QVERIFY(QDir().mkdir(path));
        QVERIFY(!root.create(QStringLiteral("fallback")));
        QVERIFY(!QFile::exists(paths::join(path, QStringLiteral("fallback"))));
        Destination d;
        d.path = path;
        d.shared = true;
        d.expectedMount = QStringLiteral("cifs|//missing/share|/");
        QVERIFY(!Root::destination(d));
    }

    void overlapIncludingSymlinkAliasesIsRejected()
    {
        QTemporaryDir dir;
        QVERIFY(QDir(dir.path()).mkdir(QStringLiteral("nested")));
        QVERIFY(!rejectOverlap({dir.path(), dir.filePath(QStringLiteral("nested"))}));
        QVERIFY(QFile::link(dir.filePath(QStringLiteral("nested")), dir.filePath(QStringLiteral("alias"))));
        QVERIFY(
            !rejectOverlap({dir.filePath(QStringLiteral("alias")), dir.filePath(QStringLiteral("nested"))}));
    }

    void hashesDetectMutationAndCancel()
    {
        QTemporaryDir dir;
        const QString path = dir.filePath(QStringLiteral("file"));
        writeFile(path, "original");
        const Drain drain;
        const auto open = [&] { return must(Fd::open(path, O_RDONLY)); };
        const Evidence expected
            = must(verification::hash(open(), Cancel(), drain.events, 0, QStringLiteral("hash")));
        writeFile(path, "modified");
        const Evidence actual
            = must(verification::hash(open(), Cancel(), drain.events, 0, QStringLiteral("hash")));
        QVERIFY(!verification::compareHash(actual, expected));
        const Cancel cancel;
        cancel.request();
        QVERIFY(!verification::hash(open(), cancel, drain.events, 0, QStringLiteral("hash")));
    }

    void journalLockExcludesASecondWriter()
    {
        QTemporaryDir dir;
        {
            const Jobs first = must(Jobs::open(dir.path()));
            QVERIFY(!Jobs::open(dir.path()));
        }
        QVERIFY(Jobs::open(dir.path()).has_value());
    }

    void archiveOnlyIsNotAnEditingSuccess()
    {
        Item item;
        item.source = bare(QStringLiteral("sidecar.srt"));
        item.source.editing = false;
        item.archivePath = QStringLiteral("sidecar.srt");
        item.archive = Stage::Verified;
        item.editing = Stage::NotRequested;
        QVERIFY(item.complete());
        Item failed = item;
        failed.archive = Stage::Failed;
        QVERIFY(!failed.complete());
        Item clip = item;
        clip.editing = Stage::Pending;
        QVERIFY(!clip.complete());
    }

    void reviewIdentifiesTheUnwritableDestinationWithoutCopyingMedia()
    {
        // Root bypasses ordinary Unix mode checks; run this case as an unprivileged user.
        if (::geteuid() == 0) {
            QSKIP("runs as root");
        }
        for (const auto &[folder, label] :
            {std::pair {"archive", "Original archive"}, std::pair {"editing", "Editing destination"}}) {
            const Fixture f;
            writeFile(paths::join(f.settings.source, QStringLiteral("clip.bad")), "camera bytes");
            Candidate candidate = f.candidate(QStringLiteral("clip.bad"));
            candidate.editing = QLatin1String(folder) == QLatin1String("editing");
            const QString destination = f.path(folder);
            QFile::setPermissions(destination,
                QFile::ReadOwner | QFile::ExeOwner | QFile::ReadGroup | QFile::ExeGroup | QFile::ReadOther
                    | QFile::ExeOther);
            const auto result = pipeline::plan(f.settings, {candidate}, Cancel());
            QFile::setPermissions(destination, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
            QVERIFY(!result);
            const QString &message = result.error().message;
            QVERIFY2(message.contains(QLatin1String(label)), qPrintable(message));
            QVERIFY2(message.contains(destination), qPrintable(message));
            QVERIFY2(message.contains(QLatin1String("writable folder")), qPrintable(message));
            QCOMPARE(result.error().os, EACCES);
            QCOMPARE(readFile(paths::join(f.settings.source, QStringLiteral("clip.bad"))),
                QByteArray("camera bytes"));
            for (const char *name : {"archive", "editing"}) {
                QVERIFY(QDir(f.path(name))
                        .isEmpty(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot));
            }
        }
    }

    void archiveOnlyRecoveryDoesNotNeedCardAndDetectsCorruption()
    {
        const Fixture f;
        writeFile(paths::join(f.settings.source, QStringLiteral("clip.bad")), "camera bytes");
        Batch b = must(pipeline::plan(f.settings, {f.candidate(QStringLiteral("clip.bad"))}, Cancel()));
        Jobs jobs = must(Jobs::open(f.path("jobs")));
        const Drain drain;
        must(pipeline::run(jobs, b, std::nullopt, Cancel(), drain.events));
        QVERIFY(b.items[0].complete());
        const QString copy = archived(f, b.items[0]);
        QCOMPARE(readFile(copy), QByteArray("camera bytes"));
        QVERIFY(QDir(f.settings.source).removeRecursively());
        // Simulate a crash after publication, before the journal's final state transition.
        b.items[0].archive = Stage::Checking;
        must(jobs.save(b));
        Batch recovered = must(jobs.load(b.id));
        must(pipeline::run(jobs, recovered, std::nullopt, Cancel(), drain.events));
        QVERIFY(recovered.items[0].complete());
        writeFile(copy, "changed bytes");
        must(pipeline::run(jobs, recovered, std::nullopt, Cancel(), drain.events));
        QCOMPARE(recovered.items[0].archive, Stage::Failed);
        QVERIFY(!recovered.items[0].complete());
    }

    void changedSourceAndExistingOutputNeverGetOverwritten()
    {
        const Fixture f;
        const QString clip = paths::join(f.settings.source, QStringLiteral("clip.bad"));
        writeFile(clip, "original");
        Batch b = must(pipeline::plan(f.settings, {f.candidate(QStringLiteral("clip.bad"))}, Cancel()));
        writeFile(clip, "changed longer");
        Jobs jobs = must(Jobs::open(f.path("jobs")));
        const Drain drain;
        must(pipeline::run(jobs, b, std::nullopt, Cancel(), drain.events));
        QCOMPARE(b.items[0].archive, Stage::Failed);
        const QString target = archived(f, b.items[0]);
        QVERIFY(QDir().mkpath(*paths::parent(target)));
        writeFile(target, "unrelated");
        must(pipeline::run(jobs, b, std::nullopt, Cancel(), drain.events));
        QCOMPARE(readFile(target), QByteArray("unrelated"));
    }

    void cancellationAndCleanupPreserveVerifiedResults()
    {
        const Fixture f;
        writeFile(paths::join(f.settings.source, QStringLiteral("clip.bad")), "original");
        Batch b = must(pipeline::plan(f.settings, {f.candidate(QStringLiteral("clip.bad"))}, Cancel()));
        Jobs jobs = must(Jobs::open(f.path("jobs")));
        const Drain drain;
        const Cancel cancel;
        cancel.request();
        must(pipeline::run(jobs, b, std::nullopt, cancel, drain.events));
        QCOMPARE(b.items[0].archive, Stage::Canceled);
        must(pipeline::run(jobs, b, std::nullopt, Cancel(), drain.events));
        QVERIFY(b.items[0].complete());
        const Root root = must(Root::destination(*f.settings.archive));
        const QString tmp = QStringLiteral(".ri-abandoned.partial");
        must(must(root.create(tmp)).writeAll(QByteArrayView("partial")));
        Attempt abandoned;
        abandoned.id = QStringLiteral("abandoned");
        abandoned.startedAt = now();
        abandoned.archivePartial = tmp;
        b.items[0].attempts.push_back(abandoned);
        QCOMPARE(must(pipeline::cleanup(jobs, b)), std::uint64_t {7});
        QVERIFY(must(root.exists(b.items[0].archivePath)));
    }

    void journalMigratesV1AndUpdatesOneItemWithoutLosingNeighbors()
    {
        const Fixture f;
        writeFile(paths::join(f.settings.source, QStringLiteral("clip.bad")), "original");
        Batch batch = must(pipeline::plan(f.settings, {f.candidate(QStringLiteral("clip.bad"))}, Cancel()));
        const Item first = batch.items[0];
        batch.items.clear();
        for (int n = 0; n < 1000; ++n) {
            Item item = first;
            item.archivePath = QStringLiteral("originals/%1").arg(n);
            batch.items.push_back(item);
        }
        const QString jobDir = f.path("jobs");
        {
            sqlite::Database db
                = must(sqlite::Database::open(paths::join(jobDir, QStringLiteral("jobs.sqlite3"))));
            must(db.exec(
                QStringLiteral("CREATE TABLE batches(id TEXT PRIMARY KEY, created_at TEXT NOT NULL, status "
                               "TEXT NOT NULL, manifest TEXT NOT NULL); PRAGMA user_version=1;")));
            must(db.execute(QStringLiteral("INSERT INTO batches VALUES(?1,?2,?3,?4)"),
                {batch.id, batch.createdAt, batch.status, QString::fromUtf8(toJson(batch).compact())}));
        }
        {
            Jobs jobs = must(Jobs::open(jobDir));
            QCOMPARE(must(jobs.load(batch.id)).items.size(), std::size_t {1000});
            batch.items[500].archive = Stage::Copying;
            must(jobs.saveItem(batch, 500));
            const Batch recovered = must(jobs.load(batch.id));
            QCOMPARE(recovered.items[500].archive, Stage::Copying);
            QCOMPARE(recovered.items[499].archive, Stage::Pending);
        }
        sqlite::Database db
            = must(sqlite::Database::open(paths::join(jobDir, QStringLiteral("jobs.sqlite3"))));
        const auto bytes
            = must(db.queryValue(QStringLiteral("SELECT SUM(length(manifest)) FROM transitions")));
        QVERIFY2(bytes && std::get<std::int64_t>(*bytes) < 10'000,
            "Per-item transition unexpectedly included the full 1,000-item batch");
    }

    void cameraDataStreamsCanOmitCodecName()
    {
        const Probe probe = must(
            probeFromJson(*Json::parse(R"({"streams":[{"index":2,"codec_type":"data"}],"format":{}})")));
        QCOMPARE(probe.streams[0].codecName, QStringLiteral("unknown"));
        QCOMPARE(probe.notices().size(), qsizetype {2});
    }

    void conversionPlanAcceptsVideoWithoutContainerDuration()
    {
        const Probe probe = must(probeFromJson(*Json::parse(
            R"({"streams": [{"index": 0, "codec_type": "video", "codec_name": "hevc", "width": 3840, "height": 2160, "pix_fmt": "yuv420p10le"}], "format": {}})")));
        QVERIFY(probe.video() != nullptr && probe.video()->pixFmt);
        QCOMPARE(probe.duration(), 0.0);
    }

    void importsLandInTheRecordingDayAndASecondImportNeverOverwrites()
    {
        const Fixture f;
        const QString name = QStringLiteral("DJI_20260826184226_0027_D.MP4");
        writeFile(paths::join(f.settings.source, name), "camera bytes");
        Jobs jobs = must(Jobs::open(f.path("jobs")));
        QStringList placedPaths;
        for (int i = 0; i < 2; ++i) {
            Batch b = must(pipeline::plan(f.settings, {f.candidate(name)}, Cancel()));
            const Drain drain;
            must(pipeline::run(jobs, b, std::nullopt, Cancel(), drain.events));
            QVERIFY(b.items[0].complete());
            placedPaths << b.items[0].archivePath;
        }
        QCOMPARE(placedPaths,
            QStringList(
                {QStringLiteral("2026/2026-08-26/") + name, QStringLiteral("2026/2026-08-26/2/") + name}));
        for (const QString &p : placedPaths) {
            QCOMPARE(readFile(paths::join(f.settings.archive->path, p)), QByteArray("camera bytes"));
        }
    }

    void verifiedOriginalsCanBeListedWhileTheJournalIsOpen()
    {
        const Fixture f;
        const QString name = QStringLiteral("DJI_20260826184226_0027_D.MP4");
        writeFile(paths::join(f.settings.source, name), "camera bytes");
        const QString dir = f.path("jobs");
        QVERIFY(must(ingest::archived(dir)).empty());
        Jobs jobs = must(Jobs::open(dir));
        Batch b = must(pipeline::plan(f.settings, {f.candidate(name)}, Cancel()));
        // Planned, not run: nothing is verified yet.
        must(jobs.save(b));
        QVERIFY(must(ingest::archived(dir)).empty());
        const Drain drain;
        must(pipeline::run(jobs, b, std::nullopt, Cancel(), drain.events));
        // The Import page keeps `jobs` (and its lock) open; listing still works.
        const auto list = must(ingest::archived(dir));
        QCOMPARE(list.size(), std::size_t {1});
        QCOMPARE(list[0].original,
            paths::join(f.settings.archive->path, QStringLiteral("2026/2026-08-26/") + name));
        QVERIFY(!list[0].editing);
        QCOMPARE(list[0].sourceRelative, name);
        QCOMPARE(list[0].sourceSize, std::uint64_t {12});
        QVERIFY(b.safeToWipe());
    }

    void journalRecoversNewStagesAndAcceptsOlderAttempts()
    {
        const Fixture f;
        writeFile(paths::join(f.settings.source, QStringLiteral("clip.bad")), "original");
        Batch batch = must(pipeline::plan(f.settings, {f.candidate(QStringLiteral("clip.bad"))}, Cancel()));
        batch.status = QStringLiteral("Running");
        batch.items[0].archive = Stage::Checking;
        batch.items[0].editing = Stage::AwaitingArchive;
        const Item withOld = must(parseItem(toJson(batch.items[0])
                .compact()
                .replace(R"("attempts":[])",
                    R"("attempts":[{"id":"old","started_at":"2026-01-01T00:00:00+00:00","archive_partial":null,"editing_partial":null,"error":null}])")));
        QVERIFY(!withOld.attempts.at(0).stagingPartial);
        batch.items[0] = withOld;
        {
            Jobs jobs = must(Jobs::open(f.path("jobs")));
            must(jobs.save(batch));
        }
        {
            Jobs jobs = must(Jobs::open(f.path("jobs")));
            const Batch loaded = must(jobs.load(batch.id));
            QCOMPARE(loaded.items[0].archive, Stage::Interrupted);
            QCOMPARE(loaded.items[0].editing, Stage::Interrupted);
            batch.items[0].editing = Stage::Staging;
            must(jobs.save(batch));
        }
        Jobs jobs = must(Jobs::open(f.path("jobs")));
        QCOMPARE(must(jobs.load(batch.id)).items[0].editing, Stage::Interrupted);
    }

    // ---- settings.rs ----

    void movesTheOldFolderOnce()
    {
        QTemporaryDir home;
        const QString old = home.filePath(QStringLiteral("resolve-ingest"));
        const QString moved = home.filePath(QStringLiteral("ghost-run/import"));
        QVERIFY(QDir().mkpath(paths::join(old, QStringLiteral("sub"))));
        writeFile(paths::join(old, QStringLiteral("settings.toml")), "version = 1");
        writeFile(paths::join(old, QStringLiteral("sub/jobs.sqlite3")), "db");
        must(moveDir(old, moved));
        QVERIFY(!QFile::exists(old));
        QCOMPARE(readFile(paths::join(moved, QStringLiteral("settings.toml"))), QByteArray("version = 1"));
        QCOMPARE(readFile(paths::join(moved, QStringLiteral("sub/jobs.sqlite3"))), QByteArray("db"));
        // An old folder reappearing never replaces the new one.
        QVERIFY(QDir().mkpath(old));
        writeFile(paths::join(old, QStringLiteral("settings.toml")), "version = 9");
        must(moveDir(old, moved));
        QVERIFY(QFile::exists(old));
        QCOMPARE(readFile(paths::join(moved, QStringLiteral("settings.toml"))), QByteArray("version = 1"));
        // Nothing to move: nothing happens.
        must(moveDir(home.filePath(QStringLiteral("absent")), home.filePath(QStringLiteral("x"))));
        QVERIFY(!QFile::exists(home.filePath(QStringLiteral("x"))));
    }

    void copiesWhenItCannotRename()
    {
        QTemporaryDir home;
        const QString old = home.filePath(QStringLiteral("old"));
        QVERIFY(QDir().mkpath(paths::join(old, QStringLiteral("a"))));
        writeFile(paths::join(old, QStringLiteral("a/f")), "x");
        const QString to = home.filePath(QStringLiteral("copy"));
        must(copyDir(old, to));
        QCOMPARE(readFile(paths::join(to, QStringLiteral("a/f"))), QByteArray("x"));
    }

    void settingsSaveAndLoad()
    {
        QTemporaryDir home;
        qputenv("XDG_CONFIG_HOME", home.path().toUtf8());
        QCOMPARE(must(Settings::load()).toToml(), Settings().toToml());
        Settings s;
        s.source = QStringLiteral("/run/media/x/CARD");
        s.textScale = 1.5;
        must(s.save());
        QCOMPARE(readFile(home.filePath(QStringLiteral("ghost-run/import/settings.toml"))), s.toToml());
        QCOMPARE(must(Settings::load()).source, s.source);
        writeFile(home.filePath(QStringLiteral("ghost-run/import/settings.toml")),
            "version = 1\ntext_scale = 3.0\n");
        QCOMPARE(Settings::load().error().message, QStringLiteral("Text scale must be between 1 and 2"));
        qunsetenv("XDG_CONFIG_HOME");
    }

    // ---- catalog.rs ----

    void recordingDatesPreferValidFilenameThenMediaThenModified()
    {
        const auto candidate = [](const QString &name) {
            Candidate c = bare(name);
            c.probe = must(probeFromJson(*Json::parse(
                R"({"streams":[],"format":{"tags":{"creation_time":"2025-01-02T03:04:05Z"}}})")));
            return c;
        };
        for (const char *name : {"DJI_20260826184226_0027_D.MP4", "20260826_184226.mov"}) {
            const Candidate c = candidate(QString::fromLatin1(name));
            QCOMPARE(naiveText(recorded(c).date), QStringLiteral("2026-08-26 18:42:26"));
            QVERIFY(recorded(c).origin.contains(QLatin1String("filename")));
        }
        Candidate c = candidate(QStringLiteral("DJI_20269999184226.MP4"));
        QCOMPARE(naiveText(recorded(c).date), QStringLiteral("2025-01-02 03:04:05"));
        QVERIFY(recorded(c).origin.contains(QLatin1String("embedded")));
        c.probe.reset();
        QCOMPARE(naiveText(recorded(c).date), QStringLiteral("1970-01-01 00:00:00"));
        QVERIFY(recorded(c).origin.contains(QLatin1String("modification")));
        QCOMPARE(fileType(candidate(QStringLiteral("clip.mP4"))), QStringLiteral("MP4"));
        QCOMPARE(fileType(candidate(QStringLiteral("extensionless"))), QStringLiteral("No extension"));
    }

    // ---- layout.rs ----

    void filesGoInTheirRecordingDayWithTheirOwnNames()
    {
        const std::vector<Candidate> all {bare(QStringLiteral("DCIM/100MEDIA/DJI_20260826184226_0027_D.MP4")),
            bare(QStringLiteral("DCIM/100MEDIA/DJI_20260827070000_0001_D.MP4"))};
        QCOMPARE(placed(all, {}),
            QStringList({QStringLiteral("2026/2026-08-26/DJI_20260826184226_0027_D.MP4"),
                QStringLiteral("2026/2026-08-27/DJI_20260827070000_0001_D.MP4")}));
    }

    void aTakenNameGoesInANumberedFolderIgnoringCase()
    {
        const std::vector<Candidate> all {bare(QStringLiteral("A/DJI_20260826184226_0027_D.MP4")),
            bare(QStringLiteral("B/dji_20260826184226_0027_d.mp4"))};
        QCOMPARE(placed(all, {QStringLiteral("2026/2026-08-26/2/DJI_20260826184226_0027_D.MP4")}),
            QStringList({QStringLiteral("2026/2026-08-26/DJI_20260826184226_0027_D.MP4"),
                QStringLiteral("2026/2026-08-26/3/dji_20260826184226_0027_d.mp4")}));
    }

    void sidecarsFollowTheirVideo()
    {
        const QString video = QStringLiteral("DCIM/DJI_20260826184226_0027_D.MP4");
        // No date in its own name: it still goes with the video.
        const std::vector<Candidate> all {bare(video), bare(QStringLiteral("DCIM/DJI_0027.SRT"), video)};
        QCOMPARE(placed(all, {QStringLiteral("2026/2026-08-26/DJI_0027.SRT")}),
            QStringList({QStringLiteral("2026/2026-08-26/2/DJI_20260826184226_0027_D.MP4"),
                QStringLiteral("2026/2026-08-26/2/DJI_0027.SRT")}));
    }

    void onlyWhatSmbCannotStoreIsEscaped()
    {
        QCOMPARE(must(layout::smbName(QStringLiteral("GX010123.MP4"))), QStringLiteral("GX010123.MP4"));
        QCOMPARE(must(layout::smbName(QStringLiteral("Ride é 1.mp4"))), QStringLiteral("Ride é 1.mp4"));
        QCOMPARE(must(layout::smbName(QStringLiteral("a:b?~."))), QStringLiteral("a~3ab~3f~7e~2e"));
        QVERIFY(!layout::smbName(QString(221, QLatin1Char('a'))));
    }

    void editingCopiesSitAtTheSamePathPlusMov()
    {
        QCOMPARE(must(layout::editingPath(QStringLiteral("2026/2026-08-26/2/GX010123.MP4"))),
            QStringLiteral("2026/2026-08-26/2/GX010123.MP4.mov"));
        // Batches from before this layout.
        QCOMPARE(
            must(layout::editingPath(QStringLiteral("2026-08-26/abc/originals/f-dcim/f-~47x.~4d~50~34"))),
            QStringLiteral("2026-08-26/abc/clips/f-dcim/f-~47x.~4d~50~34.mov"));
    }

    // ---- cards.rs ----

    void findsRemovableCameraCardsUnderMedia()
    {
        const QString table = QStringLiteral(
            "36 1 8:2 / / rw - btrfs /dev/sda2 rw\n"
            "90 36 179:1 / /run/media/liam/OSMO\\040ACTION rw,nosuid - exfat /dev/mmcblk0p1 rw\n"
            "91 36 8:17 / /run/media/liam/BACKUP rw - exfat /dev/sdb1 rw\n"
            "92 36 0:50 / /mnt/nas rw - cifs //nas/footage rw\n"
            "93 36 8:33 / /media/liam/GOPRO rw - vfat /dev/sdc1 rw\n");
        const auto found
            = cards::parse(table, [](const QString &p) { return !p.endsWith(QLatin1String("BACKUP")); });
        const std::vector<cards::Card> expected {
            {QStringLiteral("/media/liam/GOPRO"), QStringLiteral("GOPRO")},
            {QStringLiteral("/run/media/liam/OSMO ACTION"), QStringLiteral("OSMO ACTION")}};
        QVERIFY(found == expected);
    }

    // ---- model.rs ----

    void summariesCountWhatWasDone()
    {
        Batch b;
        b.skipped = 1;
        Item done;
        done.archive = Stage::Verified;
        done.editing = Stage::NotRequested;
        done.archiveEvidence = Evidence();
        b.items = {done};
        QCOMPARE(b.summary(),
            QStringLiteral("0 editing clips ready · 1 archive-only files verified · 0 failed · 0 canceled · "
                           "1 skipped · 1 selected"));
        QCOMPARE(b.verifiedFraction(), 1.0);
        QVERIFY(b.safeToWipe());
        b.settings.workflow = Workflow::Convert;
        QVERIFY(!b.safeToWipe());
        QCOMPARE(stageName(Stage::AwaitingArchive), QStringLiteral("Waiting for archive verification"));
        QCOMPARE(laneForStage(QStringLiteral("Copying locally")), Lane::LocalCopy);
        QCOMPARE(laneForStage(QStringLiteral("Checking original")), Lane::Archive);
        QCOMPARE(laneForStage(QStringLiteral("Converting audio")), Lane::Editing);
    }
};

QTEST_GUILESS_MAIN(TestIngest)
#include "test_ingest.moc"
