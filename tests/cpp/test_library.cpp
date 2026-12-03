// The library tests for its database, store, scan and settings, ported from
// crates/library (decision 0010, step 6), plus what the Rust code writes
// (tests/fixtures/library): its settings files byte for byte, and its catalog
// read and written to the same rows.

#include "base/sqlite.h"
#include "ingest/paths.h"
#include "library/backup.h"
#include "library/catalog_backup.h"
#include "library/db.h"
#include "library/footage.h"
#include "library/machine.h"
#include "library/overlays.h"
#include "library/power.h"
#include "library/probe.h"
#include "library/scan.h"
#include "library/settings.h"
#include "library/store.h"

#include <QDir>
#include <QFile>
#include <QProcess>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QTest>
#include <algorithm>

using namespace ghostrun;
using namespace ghostrun::library;
namespace paths = ghostrun::ingest::paths;

namespace {

template<class T> T must(Result<T> r, const char *what = "")
{
    if (!r) {
        qFatal("%s: %s", what, qPrintable(r.error().message));
    }
    if constexpr (!std::is_void_v<T>) {
        return std::move(*r);
    }
}

QString fixtures()
{
    return QStringLiteral(GHOSTRUN_FIXTURES "/library");
}

QByteArray readFile(const QString &path)
{
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}

void writeFile(const QString &path, const QByteArray &bytes)
{
    QDir().mkpath(paths::parent(path).value_or(QString()));
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        qFatal("cannot write %s", qPrintable(path));
    }
    f.write(bytes);
}

Clip clip(const QString &path, std::optional<QString> recorded)
{
    Clip c;
    c.path = path;
    c.size = 10;
    c.modifiedNs = 1;
    c.recorded = std::move(recorded);
    c.recordedSource = QStringLiteral("filename");
    c.probeError = QStringLiteral("no video stream");
    return c;
}

QStringList names(const std::vector<Clip> &clips)
{
    QStringList out;
    for (const Clip &c : clips) {
        out << c.name();
    }
    return out;
}

QStringList pathsOf(const std::vector<Clip> &clips)
{
    QStringList out;
    for (const Clip &c : clips) {
        out << c.path;
    }
    return out;
}

/// Every row of every table, as crates/library/examples/references.rs dumps them.
QString dump(const QString &file)
{
    Db db = must(Db::sqlite(file));
    QString out;
    for (const Row &t :
        must(db.query(QStringLiteral("SELECT name FROM sqlite_master WHERE type = 'table' ORDER BY name")))) {
        const QString table = must(t.text(0));
        QStringList columns;
        for (const Row &c : must(db.query(
                 QStringLiteral("SELECT name FROM pragma_table_info('%1') ORDER BY cid").arg(table)))) {
            if (const QString name = must(c.text(0)); name != QLatin1String("updated_ms")) {
                columns << name;
            }
        }
        out += QStringLiteral("[%1] %2\n").arg(table, columns.join(QStringLiteral(", ")));
        for (const Row &r : must(db.query(QStringLiteral("SELECT %1 FROM %2 ORDER BY 1, 2")
                     .arg(columns.join(QStringLiteral(", ")), table)))) {
            QStringList values;
            for (std::size_t i = 0; i < r.size(); ++i) {
                const Value v = must(r.value(i));
                if (std::holds_alternative<std::nullptr_t>(v)) {
                    values << QStringLiteral("NULL");
                } else if (const auto *n = std::get_if<std::int64_t>(&v)) {
                    values << QString::number(*n);
                } else if (const auto *d = std::get_if<double>(&v)) {
                    values << QString::fromLatin1(shortestDouble(*d));
                } else {
                    values << paths::debug(std::get<QString>(v));
                }
            }
            out += values.join(QStringLiteral(" | ")) + QLatin1Char('\n');
        }
    }
    return out;
}

QString dumpFiles(const QString &library)
{
    return dump(library) + dump(machinePath(library));
}

/// A schema 11 library: one clip with a proxy, local copy and preview under
/// the NAS at /nas, one on this machine's disk, a draft and a render.
void schema11(const QString &path)
{
    sqlite::Database db = must(sqlite::Database::open(path));
    must(createTablesBefore12(db));
    must(db.exec(QStringLiteral(R"(INSERT INTO clips VALUES ('/nas/2026/a.mp4', 10, 1, '2026-08-01 10:00:00',
               'filename', NULL, 'x', 'ready', '/edit/2026/Proxy/a.mov', NULL,
               '/edit/2026/a.mp4.mov', '/cat/a.mp4.10.preview.mov');
             INSERT INTO clips VALUES ('/disk/b.mp4', 20, 2, NULL, 'modified', NULL, 'x',
               'failed', NULL, 'boom', NULL, NULL);
             INSERT INTO drafts VALUES ('/nas/2026/a.mp4', 'c', '{"Start":3}', '{}',
               'hand', 1);
             INSERT INTO renders VALUES ('r1', '/edit/2026/a.mp4.mov', '/o/a.overlay.mov',
               0, '01:00:00:00', 'f', 1);
             PRAGMA user_version = 11;)")));
}

void touch(const QString &root, const QStringList &files)
{
    for (const QString &f : files) {
        writeFile(paths::join(root, f), "x");
    }
}

QStringList relativeNames(const std::vector<Clip> &clips, const QString &root)
{
    QStringList out;
    for (const Clip &c : clips) {
        out << *paths::stripPrefix(c.path, root);
    }
    out.sort();
    return out;
}

const auto NoProgress = [](const scan::Progress &) { };

Roots roots(const QString &nas, const QString &local, const QString &catalog)
{
    Roots r;
    r.nas = nas;
    r.nasOnline = true;
    r.local = local;
    r.catalog = catalog;
    return r;
}

QDate day(int n)
{
    return QDate(2026, 1, 1).addDays(n);
}

QStringList listing(const QString &dir)
{
    QStringList out
        = QDir(dir).entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
    out.sort();
    return out;
}

catalog_backup::Report backupRun(Library &library, const std::optional<QString> &runs, const QString &archive,
    const QDate &today, const QString &staging, const QString &machine)
{
    return must(catalog_backup::runWith(
        library, runs, archive, today, staging, machine, catalog_backup::ShareTimeout));
}

/// A 1 s 96×64 clip, named for the time it was recorded.
void generate(const QString &path, bool audio)
{
    QStringList args {QStringLiteral("-v"), QStringLiteral("error"), QStringLiteral("-f"),
        QStringLiteral("lavfi"), QStringLiteral("-i"),
        QStringLiteral("testsrc2=size=96x64:rate=30:duration=1")};
    if (audio) {
        args << QStringLiteral("-f") << QStringLiteral("lavfi") << QStringLiteral("-i")
             << QStringLiteral("sine=sample_rate=48000:duration=1") << QStringLiteral("-c:a")
             << QStringLiteral("aac");
    }
    args << QStringLiteral("-c:v") << QStringLiteral("mpeg4") << QStringLiteral("-timecode")
         << QStringLiteral("01:00:00:00") << QStringLiteral("-metadata")
         << QStringLiteral("creation_time=2026-05-31T09:08:07.000000Z") << QStringLiteral("-f")
         << QStringLiteral("mp4") << path;
    QDir().mkpath(paths::parent(path).value_or(QString()));
    QProcess p;
    p.start(QStringLiteral("ffmpeg"), args);
    if (!p.waitForFinished(60'000) || p.exitCode() != 0) {
        qFatal("FFmpeg required for these tests: %s", p.readAllStandardError().constData());
    }
}

} // namespace

class TestLibrary : public QObject {
    Q_OBJECT

private slots:
    // ---- db.rs ----

    void numberedParametersBindByNumberAndValuesRoundTrip()
    {
        QTemporaryDir dir;
        Db db = must(Db::sqlite(dir.filePath(QStringLiteral("t.sqlite3"))));
        must(db.batch(QStringLiteral("CREATE TABLE t (id INTEGER PRIMARY KEY, a TEXT, b REAL, c INTEGER)")));
        const auto id = std::get<std::int64_t>(
            must(db.queryOne(QStringLiteral("INSERT INTO t (a, b, c) VALUES ($2, $3, $1) RETURNING id"),
                {7, "it's $1", 1.5})));
        must(db.execute(QStringLiteral("INSERT INTO t (id, a, b, c) VALUES ($1, $2, NULL, NULL)\n"
                                       "ON CONFLICT (id) DO UPDATE SET a = excluded.a || $2"),
            {id, "x"}));
        const Row row = *must(db.queryOpt(QStringLiteral("SELECT a, b, c, NULL FROM t WHERE id = $1"), {id}));
        QCOMPARE(must(row.text(0)), QStringLiteral("xx"));
        QCOMPARE(must(row.real(1)), 1.5);
        QCOMPARE(must(row.unsignedInt(2)), std::uint64_t {7});
        QCOMPARE(must(row.optText(3)), std::optional<QString>());
        QVERIFY(!row.text(2));
        QCOMPARE(
            sqliteSql(QStringLiteral("SELECT '$1', $1, $12, $")), QStringLiteral("SELECT '$1', ?1, ?12, $"));
    }

    void aFailedTransactionLeavesNothing()
    {
        QTemporaryDir dir;
        Db db = must(Db::sqlite(dir.filePath(QStringLiteral("t.sqlite3"))));
        must(db.batch(QStringLiteral("CREATE TABLE t (a TEXT)")));
        const auto failed = db.transaction([&]() -> Result<void> {
            GR_TRY(db.execute(QStringLiteral("INSERT INTO t VALUES ($1)"), {"a"}));
            return fail(QStringLiteral("no"));
        });
        QVERIFY(!failed);
        must(db.transaction([&]() -> Result<void> {
            GR_TRY(db.execute(QStringLiteral("INSERT INTO t VALUES ($1)"), {"b"}));
            return {};
        }));
        const auto rows = must(db.query(QStringLiteral("SELECT a FROM t")));
        QCOMPARE(rows.size(), std::size_t {1});
        QCOMPARE(must(rows[0].text(0)), QStringLiteral("b"));
    }

    void readOnlyRefusesWrites()
    {
        QTemporaryDir dir;
        const QString path = dir.filePath(QStringLiteral("t.sqlite3"));
        must(must(Db::sqlite(path)).batch(QStringLiteral("CREATE TABLE t (a TEXT)")));
        Db db = must(Db::sqliteReadOnly(path, QStringLiteral("the shared catalog can't be reached")));
        QCOMPARE(db.execute(QStringLiteral("INSERT INTO t VALUES ('a')")).error().message,
            QStringLiteral("the shared catalog can't be reached"));
        QVERIFY(!db.query(QStringLiteral("INSERT INTO t VALUES ('a') RETURNING a")));
        QVERIFY(must(db.query(QStringLiteral("SELECT a FROM t"))).empty());
    }

    // ---- store.rs ----

    void storesListsNewestFirstAndForgetsMissingClips()
    {
        QTemporaryDir dir;
        const QString file = dir.filePath(QStringLiteral("l.sqlite3"));
        Library lib = must(Library::open(file));
        must(lib.upsert(clip(QStringLiteral("/v/a.mp4"), QStringLiteral("2026-08-01 10:00:00"))));
        must(lib.upsert(clip(QStringLiteral("/v/b.mp4"), QStringLiteral("2026-08-02 10:00:00"))));
        must(lib.upsert(clip(QStringLiteral("/v/c.mp4"), std::nullopt)));
        QCOMPARE(names(must(lib.clips())),
            QStringList({QStringLiteral("b.mp4"), QStringLiteral("a.mp4"), QStringLiteral("c.mp4")}));
        must(lib.setProxy(QStringLiteral("/v/a.mp4"), ProxyState::ready(QStringLiteral("/v/Proxy/a.mov"))));
        must(lib.setProxy(QStringLiteral("/v/b.mp4"), ProxyState::failed(QStringLiteral("boom"))));
        Library again = must(Library::open(file));
        const Clip a = *must(again.get(QStringLiteral("/v/a.mp4")));
        QCOMPARE(a.proxy, ProxyState::ready(QStringLiteral("/v/Proxy/a.mov")));
        QCOMPARE(a.probeError, std::optional<QString>(QStringLiteral("no video stream")));
        QCOMPARE(
            must(again.get(QStringLiteral("/v/b.mp4")))->proxy, ProxyState::failed(QStringLiteral("boom")));
        QCOMPARE(must(again.clips())[1].proxy, ProxyState::ready(QStringLiteral("/v/Proxy/a.mov")));
        QCOMPARE(must(again.retain({QStringLiteral("/v/a.mp4")})), std::size_t {2});
        QCOMPARE(must(again.clips()).size(), std::size_t {1});
    }

    void keepsDraftsUntilCleared()
    {
        QTemporaryDir dir;
        Library lib = must(Library::open(dir.filePath(QStringLiteral("l.sqlite3"))));
        const QString c = QStringLiteral("/v/a.mp4");
        QCOMPARE(must(lib.draft(c)), std::optional<Draft>());
        const Draft draft {QStringLiteral("c"),
            {{QStringLiteral("Start"), 10}, {QStringLiteral("Finish"), 99}}, {{QStringLiteral("Start"), 0.8}},
            QStringLiteral("auto")};
        must(lib.setDraft(c, draft));
        QCOMPARE(must(lib.draft(c)), std::optional<Draft>(draft));
        QCOMPARE(must(lib.drafts()).value(c), draft);
        QCOMPARE(draft.toCheck(), std::size_t {0});
        Draft unsure = draft;
        unsure.confidence = {{QStringLiteral("Start"), 0.8}, {QStringLiteral("Finish"), 0.1}};
        QCOMPARE(unsure.toCheck(), std::size_t {1});
        must(lib.setDraft(c, unsure));
        QCOMPARE(must(lib.draft(c)), std::optional<Draft>(unsure));
        must(lib.clearDraft(c));
        QCOMPARE(must(lib.draft(c)), std::optional<Draft>());
    }

    void remembersCourseReferencesAndTargets()
    {
        QTemporaryDir dir;
        Library lib = must(Library::open(dir.filePath(QStringLiteral("l.sqlite3"))));
        QCOMPARE(must(lib.reference(QStringLiteral("c"))), std::optional<QString>());
        must(lib.setReference(QStringLiteral("c"), QStringLiteral("run_1")));
        must(lib.setReference(QStringLiteral("c"), QStringLiteral("run_2")));
        QCOMPARE(must(lib.reference(QStringLiteral("c"))), std::optional<QString>(QStringLiteral("run_2")));
        QCOMPARE(must(lib.target(QStringLiteral("c"))), std::optional<double>());
        must(lib.setTarget(QStringLiteral("c"), 151.5));
        must(lib.setTarget(QStringLiteral("c"), 150.0));
        QCOMPARE(must(lib.target(QStringLiteral("c"))), std::optional<double>(150.0));
        must(lib.setTarget(QStringLiteral("c"), std::nullopt));
        QCOMPARE(must(lib.target(QStringLiteral("c"))), std::optional<double>());
    }

    /// Each machine sharing a catalog records its local root; the others see
    /// it. Unchanged roots aren't rewritten; no root removes the row.
    void machinesSeeEachOthersLocalRoots()
    {
        QTemporaryDir dir;
        const QString shared = dir.filePath(QStringLiteral("l.sqlite3"));
        const auto open = [&](const char *name) {
            const QString n = QString::fromLatin1(name);
            return must(Library::openWith(
                shared, dir.filePath(n + QStringLiteral(".machine.sqlite3")), std::nullopt, n));
        };
        Library desk = open("desk");
        Library laptop = open("laptop");
        must(desk.noteLocalRoot(QStringLiteral("/var/home/me/Editing")));
        must(laptop.noteLocalRoot(QStringLiteral("/home/me/Editing")));
        must(desk.noteLocalRoot(QStringLiteral("/var/home/me/Editing")));
        using Roots_ = std::vector<std::pair<QString, QString>>;
        QCOMPARE(must(desk.otherLocalRoots()),
            Roots_({{QStringLiteral("laptop"), QStringLiteral("/home/me/Editing")}}));
        QCOMPARE(must(laptop.otherLocalRoots()),
            Roots_({{QStringLiteral("desk"), QStringLiteral("/var/home/me/Editing")}}));
        Roots r;
        r.local = QStringLiteral("/home/me/Editing");
        QCOMPARE(r.withOthers(laptop).otherLocals, QStringList {QStringLiteral("/var/home/me/Editing")});
        must(laptop.noteLocalRoot(std::nullopt));
        QVERIFY(must(desk.otherLocalRoots()).empty());
    }

    void remembersRenderedOverlays()
    {
        QTemporaryDir dir;
        Library lib = must(Library::open(dir.filePath(QStringLiteral("l.sqlite3"))));
        QCOMPARE(must(lib.rendered(QStringLiteral("r1"))), std::optional<Rendered>());
        Rendered r {QStringLiteral("r1"), QStringLiteral("/v/a.mp4"),
            QStringLiteral("/v/Overlays/a.overlay.mov"), 30, QStringLiteral("01:00:01:00"),
            QStringLiteral("a.mp4:abc"), 5};
        must(lib.setRendered(r));
        Rendered newer = r;
        newer.renderedMs = 6;
        must(lib.setRendered(newer));
        QCOMPARE(must(lib.rendered(QStringLiteral("r1"))), std::optional<Rendered>(newer));
        QCOMPARE(must(lib.renders()).value(QStringLiteral("r1")), newer);
    }

    void refusesANewerDatabase()
    {
        QTemporaryDir dir;
        const QString path = dir.filePath(QStringLiteral("l.sqlite3"));
        must(must(sqlite::Database::open(path)).exec(QStringLiteral("PRAGMA user_version = 99")));
        const auto lib = Library::open(path);
        QVERIFY(!lib);
        QCOMPARE(lib.error().message,
            path + QStringLiteral(" is from a newer Ghost Run: update Ghost Run to open it"));
    }

    void schema11MovesThisMachinesPartOutAndRekeysUnderTheRoot()
    {
        QTemporaryDir dir;
        const QString path = dir.filePath(QStringLiteral("library.sqlite3"));
        schema11(path);
        Library lib = must(Library::openIn(path, QStringLiteral("/nas")));
        QVERIFY(QFileInfo(dir.filePath(QStringLiteral("library.machine.sqlite3"))).isFile());
        const Clip a = *must(lib.get(QStringLiteral("/nas/2026/a.mp4")));
        QCOMPARE(a.proxy, ProxyState::ready(QStringLiteral("/edit/2026/Proxy/a.mov")));
        QCOMPARE(a.local, std::optional<QString>(QStringLiteral("/edit/2026/a.mp4.mov")));
        QCOMPARE(a.preview, std::optional<QString>(QStringLiteral("/cat/a.mp4.10.preview.mov")));
        QCOMPARE(must(lib.rendered(QStringLiteral("r1")))->overlay, QStringLiteral("/o/a.overlay.mov"));
        QCOMPARE(must(lib.rekey()), std::size_t {0}); // rekeyed when opened
        QStringList stored;
        for (const Row &r :
            must(lib.db().query(QStringLiteral("SELECT path, machine FROM clips ORDER BY path")))) {
            stored << must(r.text(0)) + QLatin1Char('|') + must(r.text(1));
        }
        QCOMPARE(stored,
            QStringList({QStringLiteral("/disk/b.mp4|") + machine::name(), QStringLiteral("2026/a.mp4|")}));
        const auto clips = must(lib.clips());
        QCOMPARE(clips[0].path, QStringLiteral("/nas/2026/a.mp4"));
        QCOMPARE(clips[0].local, std::optional<QString>(QStringLiteral("/edit/2026/a.mp4.mov")));
        QCOMPARE(clips[1].proxy, ProxyState::failed(QStringLiteral("boom")));
        QVERIFY(must(lib.draft(QStringLiteral("/nas/2026/a.mp4"))));
        QVERIFY(must(lib.drafts()).contains(QStringLiteral("/nas/2026/a.mp4")));
        // Opened again, it's the current schema and stays as it is.
        Library again = must(Library::openIn(path, QStringLiteral("/nas")));
        QCOMPARE(must(again.clips()).size(), std::size_t {2});
    }

    void machinesShareNasClipsAndKeepTheirOwn()
    {
        QTemporaryDir dir;
        const QString shared = dir.filePath(QStringLiteral("library.sqlite3"));
        Library desk = must(Library::openWith(shared, dir.filePath(QStringLiteral("desk.sqlite3")),
            QStringLiteral("/var/mnt/nas/footage"), QStringLiteral("desk")));
        Library laptop = must(Library::openWith(shared, dir.filePath(QStringLiteral("laptop.sqlite3")),
            QStringLiteral("/media/nas/footage/"), QStringLiteral("laptop")));
        Clip onNas
            = clip(QStringLiteral("/var/mnt/nas/footage/2026/a.mp4"), QStringLiteral("2026-08-01 10:00:00"));
        onNas.local = QStringLiteral("/home/me/edit/a.mp4.mov");
        must(desk.upsert(onNas));
        must(desk.upsert(clip(QStringLiteral("/home/me/b.mp4"), std::nullopt)));
        must(laptop.upsert(clip(QStringLiteral("/home/me/c.mp4"), std::nullopt)));
        Draft d;
        d.courseId = QStringLiteral("c");
        must(laptop.setDraft(QStringLiteral("/media/nas/footage/2026/a.mp4"), d));
        QCOMPARE(pathsOf(must(laptop.clips())),
            QStringList({QStringLiteral("/media/nas/footage/2026/a.mp4"), QStringLiteral("/home/me/c.mp4")}));
        QCOMPARE(pathsOf(must(desk.clips())),
            QStringList(
                {QStringLiteral("/var/mnt/nas/footage/2026/a.mp4"), QStringLiteral("/home/me/b.mp4")}));
        // The local copy is the desk's alone; the draft is everyone's.
        QCOMPARE(must(laptop.clips())[0].local, std::optional<QString>());
        QCOMPARE(must(desk.clips())[0].local, onNas.local);
        QCOMPARE(must(desk.draft(onNas.path))->courseId, QStringLiteral("c"));
        // The laptop's scan finding only the NAS clip leaves the desk's own.
        QCOMPARE(must(laptop.retain({QStringLiteral("/media/nas/footage/2026/a.mp4")})), std::size_t {1});
        QCOMPARE(must(desk.clips()).size(), std::size_t {2});
        QCOMPARE(must(laptop.clips()).size(), std::size_t {1});
    }

    // ---- The Rust app's catalog ----

    /// A catalog the Rust app wrote reads the same here, and the same calls
    /// here write the same rows.
    void rustCatalogReadsAndWritesTheSameRows()
    {
        QTemporaryDir dir;
        const QString theirs = dir.filePath(QStringLiteral("rust/library.sqlite3"));
        QDir().mkpath(dir.filePath(QStringLiteral("rust")));
        QVERIFY(QFile::copy(fixtures() + QStringLiteral("/library.sqlite3"), theirs));
        QVERIFY(QFile::copy(fixtures() + QStringLiteral("/library.machine.sqlite3"), machinePath(theirs)));
        const QString expected
            = QString::fromUtf8(readFile(fixtures() + QStringLiteral("/library-rows.txt")));
        QCOMPARE(dumpFiles(theirs), expected);
        const QString nas = QStringLiteral("/nas/footage");
        const QString dji = nas + QStringLiteral("/2026/2026-08-17/DJI_20260817075236_0001_D.MP4");
        {
            Library lib
                = must(Library::openWith(theirs, machinePath(theirs), nas, QStringLiteral("desk-local")));
            const auto clips = must(lib.clips());
            QCOMPARE(pathsOf(clips),
                QStringList({dji, QStringLiteral("/home/me/clips/GX010150.MP4"),
                    QStringLiteral("/home/me/clips/broken.mp4")}));
            QCOMPARE(clips[0].info->durationSeconds, std::optional<double>(227.093533));
            QCOMPARE(clips[0].info->rotation, -180);
            QCOMPARE(
                clips[0].local, std::optional<QString>(QStringLiteral("/home/me/Editing/2026/DJI.MP4.mov")));
            QCOMPARE(clips[1].proxy.kind, ProxyState::Kind::Failed);
            QCOMPARE(clips[2].probeError, std::optional<QString>(QStringLiteral("no video stream")));
            QCOMPARE(must(lib.draft(dji))->confidence.at(QStringLiteral("Finish")), 0.125);
            QCOMPARE(must(lib.target(QStringLiteral("course-2"))), std::optional<double>(0.1));
            // Writing them back unchanged changes nothing.
            for (const Clip &c : clips) {
                must(lib.upsert(c));
            }
            must(lib.setDraft(dji, *must(lib.draft(dji))));
        }
        QCOMPARE(dumpFiles(theirs), expected);

        // The same calls the Rust example makes, here.
        const QString mine = dir.filePath(QStringLiteral("cpp/library.sqlite3"));
        QDir().mkpath(dir.filePath(QStringLiteral("cpp")));
        qputenv("GHOST_RUN_MACHINE", "Desk.local");
        Library lib = must(Library::openIn(mine, nas));
        qunsetenv("GHOST_RUN_MACHINE");
        const struct {
            const char *path;
            const char *recorded;
        } made[] = {{"/nas/footage/2026/2026-08-17/DJI_20260817075236_0001_D.MP4", "2026-08-17 07:52:36"},
            {"/home/me/clips/GX010150.MP4", "2026-05-31 09:08:07"}, {"/home/me/clips/broken.mp4", nullptr}};
        for (std::uint32_t n = 0; n < 3; ++n) {
            Clip c;
            c.path = QString::fromLatin1(made[n].path);
            c.size = 1'000'000'000ULL * (n + 1) + 7;
            c.modifiedNs = 1'788'000'000'123'456'789LL + n;
            if (made[n].recorded != nullptr) {
                c.recorded = QString::fromLatin1(made[n].recorded);
            }
            c.recordedSource = QString::fromLatin1(std::array {"filename", "metadata", "modified"}[n]);
            if (n < 2) {
                MediaInfo info;
                info.codec = QStringLiteral("hevc");
                info.width = 3840;
                info.height = 2160;
                info.fpsNum = 30000;
                info.fpsDen = 1001;
                info.frames = 6806 + n;
                info.durationSeconds = 227.093533 + static_cast<double>(n) / 3.0;
                info.timecode = QStringLiteral("07:52:36;12");
                info.rotation = -180;
                info.creationTime = QStringLiteral("2026-08-17T07:52:36.000000Z");
                info.hasAudio = n % 2 == 0;
                c.info = info;
            } else {
                c.probeError = QStringLiteral("no video stream");
            }
            c.proxy = n == 0 ? ProxyState::ready(QStringLiteral("/home/me/Editing/2026/Proxy/DJI.mov"))
                : n == 1     ? ProxyState::failed(QStringLiteral("proxy has 3 frames, the clip 4"))
                             : ProxyState::missing();
            if (n == 0) {
                c.local = QStringLiteral("/home/me/Editing/2026/DJI.MP4.mov");
                c.preview = QStringLiteral("/cat/DJI.MP4.1000000007.preview.mov");
            }
            must(lib.upsert(c));
        }
        must(lib.setDraft(dji,
            Draft {QStringLiteral("course-1"),
                {{QStringLiteral("Start"), 10}, {QStringLiteral("Finish"), 6800}},
                {{QStringLiteral("Start"), 0.8}, {QStringLiteral("Finish"), 0.125}},
                QStringLiteral("auto")}));
        must(lib.setReference(QStringLiteral("course-1"), QStringLiteral("run_1")));
        must(lib.setTarget(QStringLiteral("course-1"), 151.5));
        must(lib.setTarget(QStringLiteral("course-2"), 0.1));
        must(lib.noteLocalRoot(QStringLiteral("/home/me/Editing")));
        must(lib.setRendered(
            Rendered {QStringLiteral("run_1"), QStringLiteral("/home/me/Editing/2026/DJI.MP4.mov"),
                QStringLiteral("/home/me/Editing/2026/Overlays/DJI.MP4.overlay.mov"), 30,
                QStringLiteral("07:52:37;12"), QStringLiteral("DJI.MP4:abc"), 1'788'000'000'000}));
        QCOMPARE(dumpFiles(mine), expected);
    }

    // ---- settings.rs ----

    void settingsRoundTripAndDefaultWhenMissing()
    {
        QTemporaryDir dir;
        const QString path = dir.filePath(QStringLiteral("sub/settings.toml"));
        QCOMPARE(must(AppSettings::loadFrom(path)), AppSettings());
        AppSettings s;
        s.footageFolders = {QStringLiteral("/media/a"), QStringLiteral("/media/b c")};
        s.runDatabase = QStringLiteral("/home/x/timer_db.yaml");
        s.overlayFolder = QStringLiteral("/out");
        s.comparison = Comparison::Optimal;
        s.ghost = true;
        s.resolveContainer = QStringLiteral("resolve");
        s.resolveDatabase = QStringLiteral("Projects");
        s.localCopiesGb = 80;
        s.kindsFolder = QStringLiteral("/home/x/kinds");
        s.brandKit = QStringLiteral("/home/x/brand/brand.toml");
        s.updates = UpdatePolicy::Automatic;
        s.previewsInBackground = false;
        s.appearance = Appearance::System;
        s.window = WindowSize {1400, 900, true};
        s.textScale = 1.5;
        s.highContrast = true;
        must(s.saveTo(path));
        QCOMPARE(must(AppSettings::loadFrom(path)), s);
        QVERIFY(!QFileInfo::exists(dir.filePath(QStringLiteral("sub/settings.toml.tmp"))));
        // Unknown and missing keys are fine (older or newer files).
        writeFile(path, "footage_folders = [\"/x\"]\nfuture = 1\n");
        QCOMPARE(must(AppSettings::loadFrom(path)).footageFolders, QStringList {QStringLiteral("/x")});
        QCOMPARE(must(AppSettings::loadFrom(path)).appearance, Appearance::Dark);
        writeFile(path, "appearance = \"purple\"\n");
        QVERIFY(!AppSettings::loadFrom(path));
        QCOMPARE(AppSettings().localCopiesLimit(), std::uint64_t {50'000'000'000});
    }

    void settingsMatchTheRustAppsFiles_data()
    {
        QTest::addColumn<QString>("file");
        QTest::addColumn<AppSettings>("settings");
        AppSettings full;
        full.footageFolders = {QStringLiteral("/media/a"), QStringLiteral("/media/b c")};
        full.runDatabase = QStringLiteral("/home/x/timer_db.yaml");
        full.resolveTemplate = QStringLiteral("/home/x/template.drp");
        full.overlayFolder = QStringLiteral("/out");
        full.comparison = Comparison::Optimal;
        full.ghost = true;
        full.resolveContainer = QStringLiteral("resolve");
        full.resolveDatabase = QStringLiteral("Projects");
        full.localCopiesGb = 80;
        full.kindsFolder = QStringLiteral("/home/x/kinds");
        full.brandKit = QStringLiteral("/home/x/brand/brand.toml");
        full.previewsInBackground = false;
        full.updates = UpdatePolicy::Automatic;
        full.appearance = Appearance::System;
        full.window = WindowSize {1400, 900, true};
        full.textScale = 1.25;
        full.highContrast = true;
        AppSettings odd;
        odd.footageFolders = {QStringLiteral("/media/it's \"x\""), QStringLiteral("C:\\clips")};
        odd.updates = UpdatePolicy::Off;
        odd.appearance = Appearance::Light;
        odd.window = WindowSize {-1, 0, false};
        odd.textScale = 2.0;
        QTest::newRow("full") << QStringLiteral("settings.toml") << full;
        QTest::newRow("default") << QStringLiteral("settings-default.toml") << AppSettings();
        QTest::newRow("odd") << QStringLiteral("settings-odd.toml") << odd;
    }

    void settingsMatchTheRustAppsFiles()
    {
        QFETCH(QString, file);
        QFETCH(AppSettings, settings);
        const QByteArray text = readFile(fixtures() + QLatin1Char('/') + file);
        QVERIFY(!text.isEmpty());
        QCOMPARE(settings.toToml(), text);
        QCOMPARE(must(AppSettings::fromToml(text)), settings);
    }

    // ---- footage.rs ----

    void originalsAndTheirLocalCopiesMapBothWays()
    {
        Roots r
            = roots(QStringLiteral("/nas/Footage"), QStringLiteral("/home/me/Editing"), QStringLiteral("/c"));
        const QString original = QStringLiteral("/nas/Footage/2026/2026-11-24/DJI_1.MP4");
        const QString copy = QStringLiteral("/home/me/Editing/2026/2026-11-24/DJI_1.MP4.mov");
        QVERIFY(r.onNas(original));
        QVERIFY(!r.onNas(copy));
        QCOMPARE(r.localCopy(original), std::optional<QString>(copy));
        QCOMPARE(r.originalOf(copy), std::optional<QString>(original));
        // The old layout's twin folders.
        const QString old = QStringLiteral("/nas/Footage/2026-08-26/abc/originals/f-x.MP4");
        const QString oldCopy = QStringLiteral("/home/me/Editing/2026-08-26/abc/clips/f-x.MP4.mov");
        QCOMPARE(r.localCopy(old), std::optional<QString>(oldCopy));
        QCOMPARE(r.originalOf(oldCopy), std::optional<QString>(old));
        // Anything else isn't one.
        QCOMPARE(r.originalOf(QStringLiteral("/home/me/Editing/notes.mov")), std::optional<QString>());
        QCOMPARE(r.originalOf(QStringLiteral("/elsewhere/DJI_1.MP4.mov")), std::optional<QString>());
        QCOMPARE(r.localCopy(QStringLiteral("/elsewhere/DJI_1.MP4")), std::optional<QString>());
    }

    /// A copy another machine made, under its own local root, maps to the
    /// same original; new copies still go under this machine's.
    void anotherMachinesCopiesMapToTheirOriginals()
    {
        Roots r
            = roots(QStringLiteral("/nas/Footage"), QStringLiteral("/home/me/Editing"), QStringLiteral("/c"));
        Roots others = r;
        others.otherLocals = {QStringLiteral("/var/home/me/Editing")};
        const QString original = QStringLiteral("/nas/Footage/2026/2026-11-24/DJI_1.MP4");
        const QString theirs = QStringLiteral("/var/home/me/Editing/2026/2026-11-24/DJI_1.MP4.mov");
        QCOMPARE(others.originalOf(theirs), std::optional<QString>(original));
        QCOMPARE(r.originalOf(theirs), std::optional<QString>());
        QCOMPARE(others.localCopy(original),
            std::optional<QString>(QStringLiteral("/home/me/Editing/2026/2026-11-24/DJI_1.MP4.mov")));
    }

    // ---- scan.rs ----

    void findsFootageButNotProxiesCachesOrOriginalsWithCopies()
    {
        QTemporaryDir dir;
        const QString root = dir.path();
        touch(root,
            {QStringLiteral("a/DJI_1.MP4"), QStringLiteral("a/DJI_2.MP4"), QStringLiteral("a/DJI_2.MP4.mov"),
                QStringLiteral("a/Proxy/DJI_1.mov"), QStringLiteral("a/.DJI_3.partial.mov"),
                QStringLiteral("a/CacheClip/x.mov"), QStringLiteral("a/Overlays/DJI_1.overlay.mov"),
                QStringLiteral("a/elsewhere/DJI_9.overlay.mov"), QStringLiteral("a/.hidden/y.mp4"),
                QStringLiteral("a/notes.txt"), QStringLiteral("b/GX010150.mp4")});
        QStringList found;
        for (const QString &p :
            scan::find({root + QStringLiteral("/a"), root + QStringLiteral("/b")}, Cancel())) {
            found << *paths::stripPrefix(p, root);
        }
        QCOMPARE(found,
            QStringList({QStringLiteral("a/DJI_1.MP4"), QStringLiteral("a/DJI_2.MP4.mov"),
                QStringLiteral("b/GX010150.mp4")}));
    }

    void machinesSharingACatalogKeepEachOthersClips()
    {
        QTemporaryDir dir;
        const QString root = dir.path();
        touch(root,
            {QStringLiteral("nas/2026/DJI_1.MP4"), QStringLiteral("desk/DJI_2.MP4"),
                QStringLiteral("laptop/DJI_3.MP4")});
        // The laptop mounts the same share somewhere else.
        QVERIFY(QFile::link(root + QStringLiteral("/nas"), root + QStringLiteral("/mnt")));
        const auto at = [&](const char *name) { return paths::join(root, QString::fromLatin1(name)); };
        const QString shared = at("library.sqlite3");
        const auto open = [&](const char *machine, const char *nas) {
            return must(Library::openWith(
                shared, at(machine) + QStringLiteral(".sqlite3"), at(nas), QString::fromLatin1(machine)));
        };
        Library desk = open("desk", "nas");
        Library laptop = open("laptop", "mnt");
        const auto first = must(scan::scan({at("nas"), at("desk")},
            roots(at("nas"), at("desk"), at("catalog")), desk, Cancel(), NoProgress));
        QCOMPARE(first.probed, std::size_t {2});
        const auto second = must(scan::scan({at("mnt"), at("laptop")},
            roots(at("mnt"), at("laptop"), at("catalog")), laptop, Cancel(), NoProgress));
        // The NAS clip was known already; nothing of the desk's went.
        QCOMPARE(second.probed, std::size_t {1});
        QCOMPARE(second.removed, std::size_t {0});
        QCOMPARE(relativeNames(must(desk.clips()), root),
            QStringList({QStringLiteral("desk/DJI_2.MP4"), QStringLiteral("nas/2026/DJI_1.MP4")}));
        QCOMPARE(relativeNames(must(laptop.clips()), root),
            QStringList({QStringLiteral("laptop/DJI_3.MP4"), QStringLiteral("mnt/2026/DJI_1.MP4")}));
        // A machine without the footage root set can't see the NAS clip, and
        // doesn't forget it either.
        Library bare
            = must(Library::openWith(shared, at("bare.sqlite3"), std::nullopt, QStringLiteral("bare")));
        const auto report = must(scan::scan({}, Roots(), bare, Cancel(), NoProgress));
        QCOMPARE(report.removed, std::size_t {0});
        QCOMPARE(must(desk.clips()).size(), std::size_t {2});
    }

    void nasOriginalsAreListedOnceWithTheirLocalCopyAndKeptWhileOffline()
    {
        QTemporaryDir dir;
        const QString root = dir.path();
        const auto at = [&](const char *name) { return paths::join(root, QString::fromLatin1(name)); };
        const Roots online = roots(at("nas"), at("edit"), at("catalog"));
        touch(root,
            {QStringLiteral("nas/2026/2026-11-24/DJI_1.MP4"), QStringLiteral("nas/2026/2026-11-24/DJI_2.MP4"),
                QStringLiteral("edit/2026/2026-11-24/DJI_1.MP4.mov"), QStringLiteral("edit/other/GX0101.MP4"),
                QStringLiteral("catalog/DJI_2.MP4.1.preview.mov")});
        Library library = must(Library::open(at("library.sqlite3")));
        const QStringList all {at("nas"), at("edit")};
        must(scan::scan(all, online, library, Cancel(), NoProgress));
        const auto clips = must(library.clips());
        QStringList listed;
        for (const Clip &c : clips) {
            listed << QStringLiteral("%1 %2 %3")
                          .arg(*paths::stripPrefix(c.path, root))
                          .arg(c.local.has_value())
                          .arg(c.preview.has_value());
        }
        listed.sort();
        QCOMPARE(listed,
            QStringList({QStringLiteral("edit/other/GX0101.MP4 0 0"),
                QStringLiteral("nas/2026/2026-11-24/DJI_1.MP4 1 0"),
                QStringLiteral("nas/2026/2026-11-24/DJI_2.MP4 0 1")}));
        const auto one = std::ranges::find_if(
            clips, [](const Clip &c) { return c.name() == QLatin1String("DJI_1.MP4"); });
        QCOMPARE(one->editable(), at("edit/2026/2026-11-24/DJI_1.MP4.mov"));
        // The share goes offline: its clips stay, and the local copy is still
        // folded into its original.
        Roots offline = online;
        offline.nasOnline = false;
        must(scan::scan({at("edit")}, offline, library, Cancel(), NoProgress));
        QCOMPARE(must(library.clips()).size(), std::size_t {3});
        // The local copy is removed: the original stays, without one.
        QVERIFY(QFile::remove(at("edit/2026/2026-11-24/DJI_1.MP4.mov")));
        must(scan::scan(all, online, library, Cancel(), NoProgress));
        QCOMPARE(must(library.get(at("nas/2026/2026-11-24/DJI_1.MP4")))->local, std::optional<QString>());
    }

    void recordingTimePrefersTheFileName()
    {
        using R = std::pair<std::optional<QString>, QString>;
        QCOMPARE(scan::recorded(QStringLiteral("/v/DJI_20260817075236_0012_D.MP4"), std::nullopt, 0),
            R(QStringLiteral("2026-08-17 07:52:36"), QStringLiteral("filename")));
        QCOMPARE(scan::recorded(QStringLiteral("/v/VID_20260601_101500.mp4"), std::nullopt, 0),
            R(QStringLiteral("2026-06-01 10:15:00"), QStringLiteral("filename")));
        MediaInfo info;
        info.codec = QStringLiteral("h264");
        info.creationTime = QStringLiteral("2026-05-31T09:08:07.000000Z");
        QCOMPARE(scan::recorded(QStringLiteral("/v/GX010150.MP4"), info, 0),
            R(QStringLiteral("2026-05-31 09:08:07"), QStringLiteral("metadata")));
        // TZ=America/Vancouver: the epoch was 16:00 the day before.
        QCOMPARE(scan::recorded(QStringLiteral("/v/x.mp4"), std::nullopt, 0),
            R(QStringLiteral("1969-12-31 16:00:00"), QStringLiteral("modified")));
    }

    /// Generated footage scans to the rows the Rust scan writes: set
    /// GHOST_RUN_RUST_REFERENCES to the Rust example's binary
    /// (`target/debug/examples/references`) to compare; without it, the rows
    /// are checked for what they must say.
    void scanOfGeneratedFootage()
    {
        QTemporaryDir dir;
        const QString root = dir.path();
        const auto at = [&](const char *name) { return paths::join(root, QString::fromLatin1(name)); };
        generate(at("footage/nas/2026/2026-08-17/DJI_20260817075236_0001_D.MP4"), true);
        generate(at("footage/nas/2026/2026-08-17/GX010150.MP4"), false);
        generate(at("footage/edit/2026/2026-08-17/GX010150.MP4.mov"), false);
        generate(at("footage/edit/other/clip.mov"), true);
        writeFile(at("footage/edit/other/broken.mp4"), "not video");
        const QStringList folders {at("footage/nas"), at("footage/edit")};
        const QString mine = at("cpp/library.sqlite3");
        QDir().mkpath(at("cpp"));
        {
            Library lib = must(Library::openIn(mine, at("footage/nas")));
            Roots r = roots(at("footage/nas"), at("footage/edit"), at("cpp/catalog"));
            const auto report = must(scan::scan(folders, r, lib, Cancel(), NoProgress));
            QCOMPARE(report.found, std::size_t {4});
            QCOMPARE(report.probed, std::size_t {4});
            QCOMPARE(report.unreadable, std::size_t {1});
            const auto clips = must(lib.clips());
            const auto dji = std::ranges::find_if(
                clips, [](const Clip &c) { return c.name().startsWith(QLatin1String("DJI")); });
            QCOMPARE(dji->recorded, std::optional<QString>(QStringLiteral("2026-08-17 07:52:36")));
            QCOMPARE(dji->info->codec, QStringLiteral("mpeg4"));
            QCOMPARE(dji->info->fpsNum, std::uint32_t {30});
            QCOMPARE(dji->info->frames, std::optional<std::int64_t>(30));
            QVERIFY(dji->info->hasAudio);
            const auto gx = std::ranges::find_if(
                clips, [](const Clip &c) { return c.name() == QLatin1String("GX010150.MP4"); });
            QCOMPARE(gx->recordedSource, QStringLiteral("metadata"));
            QCOMPARE(gx->local, std::optional<QString>(at("footage/edit/2026/2026-08-17/GX010150.MP4.mov")));
        }
        const QByteArray rust = qgetenv("GHOST_RUN_RUST_REFERENCES");
        if (rust.isEmpty()) {
            return;
        }
        const QString theirs = at("rust/library.sqlite3");
        QDir().mkpath(at("rust"));
        QProcess p;
        p.start(QString::fromLocal8Bit(rust),
            QStringList {QStringLiteral("scan"), theirs, at("footage/nas"), at("footage/edit")} + folders);
        QVERIFY(p.waitForFinished(120'000));
        QCOMPARE(p.exitCode(), 0);
        // The catalog folders differ (each has its own), and nothing else may.
        // FFprobe's errors name an address that differs from run to run.
        static const QRegularExpression Address(QStringLiteral(" @ 0x[0-9a-f]+\\]"));
        const QString ours = dumpFiles(mine).replace(Address, QStringLiteral("]"));
        const QString rustRows
            = QString::fromUtf8(p.readAllStandardOutput()).replace(Address, QStringLiteral("]"));
        if (ours != rustRows) {
            // Left beside the binary to diff.
            writeFile(QStringLiteral("scan-cpp.txt"), ours.toUtf8());
            writeFile(QStringLiteral("scan-rust.txt"), rustRows.toUtf8());
        }
        QCOMPARE(ours, rustRows);
    }

    // ---- machine.rs, probe.rs, overlays.rs, power.rs ----

    void machineNamesAreSafeInFileNames()
    {
        QCOMPARE(machine::clean(QStringLiteral("Bazzite.local")), QStringLiteral("bazzite-local"));
        QCOMPARE(machine::clean(QStringLiteral(" liam's laptop ")), QStringLiteral("liam-s-laptop"));
        QCOMPARE(machine::clean(QString()), QStringLiteral("machine"));
        QCOMPARE(machine::clean(QStringLiteral("caf\u00e9\U0001F600")), QStringLiteral("caf--"));
        QVERIFY(!machine::hostName().isEmpty());
    }

    void readsADjiStyleProbe()
    {
        const auto json = Json::parse(R"({"streams":[
              {"codec_type":"video","codec_name":"hevc","width":3840,"height":2160,
               "r_frame_rate":"30000/1001","nb_frames":"6806","duration":"227.093533",
               "disposition":{"attached_pic":0},
               "tags":{"timecode":"07:52:36;12","creation_time":"2026-08-17T07:52:36.000000Z"},
               "side_data_list":[{"rotation":-180}]},
              {"codec_type":"audio","codec_name":"aac"},
              {"codec_type":"video","codec_name":"mjpeg","width":960,"height":540,
               "r_frame_rate":"90000/1","disposition":{"attached_pic":1}}],
             "format":{"duration":"227.1"}})");
        const MediaInfo info = must(probe::parse(*json));
        QCOMPARE(info.codec, QStringLiteral("hevc"));
        QCOMPARE(info.width, std::uint32_t {3840});
        QCOMPARE(info.height, std::uint32_t {2160});
        QCOMPARE(info.fpsNum, std::uint32_t {30000});
        QCOMPARE(info.fpsDen, std::uint32_t {1001});
        QCOMPARE(info.frames, std::optional<std::int64_t>(6806));
        QCOMPARE(info.durationSeconds, std::optional<double>(227.093533));
        QCOMPARE(info.timecode, std::optional<QString>(QStringLiteral("07:52:36;12")));
        QCOMPARE(info.rotation, -180);
        QVERIFY(info.hasAudio);
        QVERIFY(std::abs(info.fps() - 29.97) < 0.001);
        // Stored as serde writes it, and read back.
        const QByteArray stored = toJson(info).compact();
        QCOMPARE(stored,
            QByteArray(
                R"({"codec":"hevc","width":3840,"height":2160,"fps_num":30000,"fps_den":1001,"frames":6806,)"
                R"("duration_seconds":227.093533,"timecode":"07:52:36;12","rotation":-180,)"
                R"("creation_time":"2026-08-17T07:52:36.000000Z","has_audio":true})"));
        QCOMPARE(must(mediaInfoFromJson(*Json::parse(stored))), info);
        QVERIFY(!mediaInfoFromJson(*Json::parse(R"({"codec":"hevc"})")));
    }

    void needsARealVideoStream()
    {
        const auto onlyCover
            = Json::parse(R"({"streams":[{"codec_type":"video","width":1,"height":1,"r_frame_rate":"1/1",
                "disposition":{"attached_pic":1}}],"format":{}})");
        QCOMPARE(probe::parse(*onlyCover).error().message, QStringLiteral("no video stream"));
    }

    void overlaysGoBesideTheClipUnlessAFolderIsChosen()
    {
        const QString c = QStringLiteral("/v/day1/DJI_0001.MP4");
        QCOMPARE(
            overlays::overlayPath(c, std::nullopt), QStringLiteral("/v/day1/Overlays/DJI_0001.overlay.mov"));
        QCOMPARE(
            overlays::overlayPath(c, QStringLiteral("/out")), QStringLiteral("/out/DJI_0001.overlay.mov"));
        QCOMPARE(overlays::overlayPath(QStringLiteral("/v/a.MP4.mov"), std::nullopt),
            QStringLiteral("/v/Overlays/a.MP4.overlay.mov"));
        QVERIFY(overlays::isOverlay(QStringLiteral("/v/Overlays/a.MP4.overlay.mov")));
        QVERIFY(!overlays::isOverlay(QStringLiteral("/v/a.MP4.mov")));
    }

    void batteriesAndWhetherOneIsInUse()
    {
        QTemporaryDir tmp;
        const QString root = tmp.path();
        const auto supply
            = [&](const char *name, std::initializer_list<std::pair<const char *, const char *>> files) {
                  for (const auto &[file, text] : files) {
                      writeFile(root + QLatin1Char('/') + QLatin1StringView(name) + QLatin1Char('/')
                              + QLatin1StringView(file),
                          QByteArray(text) + '\n');
                  }
              };
        QVERIFY(!power::hasBatteryIn(root) && !power::onBatteryIn(root));
        supply("AC", {{"type", "Mains"}, {"online", "1"}});
        supply("hidpp_battery_0", {{"type", "Battery"}, {"scope", "Device"}, {"status", "Discharging"}});
        // A desktop with a wireless mouse.
        QVERIFY(!power::hasBatteryIn(root) && !power::onBatteryIn(root));
        supply("BAT0", {{"type", "Battery"}, {"status", "Charging"}});
        QVERIFY(power::hasBatteryIn(root) && !power::onBatteryIn(root));
        supply("BAT0", {{"type", "Battery"}, {"status", "Discharging"}});
        QVERIFY(power::onBatteryIn(root));
    }

    // ---- backup.rs ----

    void clipsAreSafeOnlyWhileTheirVerifiedOriginalIsThere()
    {
        using backup::Backup;
        const std::vector<backup::Archived> archived {{QStringLiteral("/nas/2026/2026-08-26/A.MP4"),
            QStringLiteral("/edit/2026/2026-08-26/A.MP4.mov"), QStringLiteral("2026-08-26T20:00:00Z")}};
        const QStringList clips {QStringLiteral("/edit/2026/2026-08-26/A.MP4.mov"),
            QStringLiteral("/nas/2026/2026-08-26/A.MP4"), QStringLiteral("/edit/other.mp4")};
        const auto s = backup::states(clips, archived, [](const QString &) { return true; });
        QCOMPARE(s[clips[0]],
            (Backup {Backup::Kind::OnNas, QStringLiteral("/nas/2026/2026-08-26/A.MP4"),
                QStringLiteral("2026-08-26T20:00:00Z")}));
        QVERIFY(s[clips[1]].isSafe());
        QCOMPARE(s[clips[2]], Backup());
        const auto gone = backup::states(clips, archived, [](const QString &) { return false; });
        QCOMPARE(gone[clips[0]].kind, Backup::Kind::Missing);
        QVERIFY(!gone[clips[0]].isSafe());
    }

    // ---- catalog_backup.rs ----

    void oneCopyADayAndTheNewestThirtyKept()
    {
        QTemporaryDir d;
        const QString archive = d.filePath(QStringLiteral("nas"));
        QDir().mkpath(archive);
        const QString staging = d.filePath(QStringLiteral("staging"));
        Library library = must(Library::open(d.filePath(QStringLiteral("library.sqlite3"))));
        const QString runs = d.filePath(QStringLiteral("timer_db.yaml"));
        writeFile(runs, "schema_version: 2\n");
        const auto first = backupRun(library, runs, archive, day(0), staging, QStringLiteral("desk"));
        QVERIFY2(first.written.size() == 2, qPrintable(first.failed.join(QLatin1Char('\n'))));
        {
            // A copy is a library (read without opening it as one).
            sqlite::Database copy
                = must(sqlite::Database::open(first.written[0], sqlite::Database::Mode::ReadOnly));
            const auto version = must(copy.queryValue(QStringLiteral("PRAGMA user_version")));
            QVERIFY(std::get<std::int64_t>(*version) >= 12);
        }
        QCOMPARE(readFile(first.written[1]), QByteArray("schema_version: 2\n"));
        // Only the two files reached the share, and nothing is left in staging.
        QCOMPARE(listing(catalog_backup::folder(archive)),
            QStringList({QStringLiteral("library-desk-2026-01-01.sqlite3"),
                QStringLiteral("timer_db-desk-2026-01-01.yaml")}));
        QVERIFY(listing(staging).isEmpty());
        // Again the same day: nothing new.
        QCOMPARE(backupRun(library, runs, archive, day(0), staging, QStringLiteral("desk")),
            catalog_backup::Report());
        writeFile(catalog_backup::folder(archive) + QStringLiteral("/notes.txt"), "mine");
        // A hung run's leftover goes once a backup succeeds.
        const QString leftover
            = catalog_backup::folder(archive) + QStringLiteral("/.library-2026-01-01.partial");
        writeFile(leftover, "");
        for (int n = 1; n <= 31; ++n) {
            backupRun(library, runs, archive, day(n), staging, QStringLiteral("desk"));
        }
        const QStringList names = listing(catalog_backup::folder(archive));
        QCOMPARE(names.size(), qsizetype {2 * catalog_backup::Keep + 1});
        QCOMPARE(names[0], QStringLiteral("library-desk-2026-01-03.sqlite3"));
        QVERIFY(names.contains(QStringLiteral("notes.txt")));
        QVERIFY(names.contains(QStringLiteral("timer_db-desk-2026-02-01.yaml")));
        QVERIFY(!QFileInfo::exists(leftover));
    }

    void eachMachineKeepsItsOwnDays()
    {
        QTemporaryDir d;
        const QString archive = d.filePath(QStringLiteral("nas"));
        const QString dir = catalog_backup::folder(archive);
        QDir().mkpath(dir);
        const QString staging = d.filePath(QStringLiteral("staging"));
        Library library = must(Library::open(d.filePath(QStringLiteral("library.sqlite3"))));
        // Copies from before machines were named are pruned on their own.
        for (int n = 0; n < static_cast<int>(catalog_backup::Keep) + 2; ++n) {
            writeFile(dir + QStringLiteral("/library-%1.sqlite3").arg(day(n).toString(Qt::ISODate)), "");
        }
        // The laptop backs up first every day; the desk still gets its copy.
        for (int n = 0; n < static_cast<int>(catalog_backup::Keep) + 5; ++n) {
            for (const char *machine : {"laptop", "desk"}) {
                const auto r = backupRun(
                    library, std::nullopt, archive, day(n), staging, QString::fromLatin1(machine));
                QVERIFY2(r.written.size() == 1, qPrintable(r.failed.join(QLatin1Char('\n'))));
            }
        }
        const QStringList names = listing(dir);
        const auto count = [&](const char *prefix) {
            return std::ranges::count_if(
                names, [&](const QString &n) { return n.startsWith(QLatin1StringView(prefix)); });
        };
        QCOMPARE(count("library-desk-"), qsizetype {catalog_backup::Keep});
        QCOMPARE(count("library-laptop-"), qsizetype {catalog_backup::Keep});
        QCOMPARE(names.size(), qsizetype {3 * catalog_backup::Keep});
        QVERIFY(names.contains(QStringLiteral("library-desk-2026-02-04.sqlite3")));
        QVERIFY(!names.contains(QStringLiteral("library-2026-01-01.sqlite3")));
    }

    void theRunDatabaseIsCopiedWhenTheLibraryFails()
    {
        QTemporaryDir d;
        const QString archive = d.filePath(QStringLiteral("nas"));
        QDir().mkpath(archive);
        // Staging can't be made: a file is in the way.
        const QString staging = d.filePath(QStringLiteral("staging"));
        writeFile(staging, "");
        Library library = must(Library::open(d.filePath(QStringLiteral("library.sqlite3"))));
        const QString runs = d.filePath(QStringLiteral("timer_db.yaml"));
        writeFile(runs, "schema_version: 2\n");
        const auto report = backupRun(library, runs, archive, day(0), staging, QStringLiteral("desk"));
        QCOMPARE(report.written,
            QStringList {catalog_backup::folder(archive) + QStringLiteral("/timer_db-desk-2026-01-01.yaml")});
        QCOMPARE(report.failed.size(), qsizetype {1});
        QVERIFY(report.failed[0].startsWith(QLatin1String("the library")));
    }

    void aMissingShareIsAnErrorNotANewFolder()
    {
        QTemporaryDir d;
        Library library = must(Library::open(d.filePath(QStringLiteral("library.sqlite3"))));
        const QString archive = d.filePath(QStringLiteral("not-mounted"));
        QVERIFY(!catalog_backup::run(library, std::nullopt, archive, day(0), d.path()));
        QVERIFY(!QFileInfo::exists(archive));
    }

    void copiesAreCheckedBeforeTheyCount()
    {
        QTemporaryDir d;
        const QString src = d.filePath(QStringLiteral("a"));
        writeFile(src, QByteArray(200'000, 7));
        const QString path = must(catalog_backup::copyChecked(src, d.path(), QStringLiteral("b")));
        QVERIFY(must(catalog_backup::sameBytes(src, path)));
        writeFile(path, QByteArray(199'999, 7));
        QVERIFY(!must(catalog_backup::sameBytes(src, path)));
        QVERIFY(!catalog_backup::copyChecked(
            d.filePath(QStringLiteral("missing")), d.path(), QStringLiteral("c")));
        QVERIFY(!QFileInfo::exists(d.filePath(QStringLiteral(".c.partial"))));
    }
};

QTEST_GUILESS_MAIN(TestLibrary)
#include "test_library.moc"
