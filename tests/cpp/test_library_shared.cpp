// The shared catalog's tests, ported from crates/library/src/shared.rs
// (decision 0010, step 8). Those that need a Postgres server read a libpq
// connection string for a user that may create databases from
// GHOST_RUN_TEST_POSTGRES (`host=localhost port=5432 user=postgres
// password=postgres`); without it they're skipped, unless REQUIRE_POSTGRES
// is set (CI).

#include "base/sqlite.h"
#include "ingest/paths.h"
#include "library/features.h"
#include "library/organise.h"
#include "library/pg.h"
#include "library/shared.h"
#include "library/store.h"
#include "library/strava.h"
#include "library/videos.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QTest>
#include <barrier>
#include <thread>
#include <unistd.h>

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

Clip clip(const char *path, const char *recorded)
{
    Clip c;
    c.path = QString::fromUtf8(path);
    c.size = 10;
    c.modifiedNs = 1;
    c.recorded = QString::fromUtf8(recorded);
    c.recordedSource = QStringLiteral("filename");
    return c;
}

/// A fresh, empty database for one test, and its config.
std::optional<shared::Config> database(const char *name)
{
    const QString conninfo = qEnvironmentVariable("GHOST_RUN_TEST_POSTGRES");
    if (conninfo.isEmpty()) {
        if (qEnvironmentVariableIsSet("REQUIRE_POSTGRES")) {
            qFatal("REQUIRE_POSTGRES is set but GHOST_RUN_TEST_POSTGRES isn't");
        }
        return std::nullopt;
    }
    const auto admin = must(pg::Connection::parse(conninfo));
    pg::Params params = admin;
    params.database = QStringLiteral("postgres");
    const auto conn = must(pg::Connection::connect(params), "connecting to the test server");
    const QString db = QStringLiteral("ghost_run_test_%1_%2").arg(QLatin1StringView(name)).arg(::getpid());
    // One statement per call: several in one run as a transaction, which
    // these can't be in.
    must(conn.batch(QStringLiteral("DROP DATABASE IF EXISTS %1").arg(db)));
    must(conn.batch(QStringLiteral("CREATE DATABASE %1").arg(db)));
    shared::Config cfg;
    cfg.host = admin.host;
    cfg.port = admin.port;
    cfg.database = db;
    cfg.user = admin.user;
    cfg.password = admin.password;
    return cfg;
}

#define NEED_POSTGRES(cfg, name)                                                                             \
    const auto cfg = database(name);                                                                         \
    if (!(cfg)) {                                                                                            \
        QSKIP("no GHOST_RUN_TEST_POSTGRES");                                                                 \
    }

QStringList pathsOf(Library &lib)
{
    QStringList out;
    for (const Clip &c : must(lib.clips())) {
        out << c.path;
    }
    return out;
}

} // namespace

class TestLibraryShared : public QObject {
    Q_OBJECT

private slots:
    /// The column lists match both schemas exactly.
    void theTableListMatchesBothSchemas()
    {
        QTemporaryDir dir;
        Library lib = must(Library::open(dir.filePath(QStringLiteral("l.sqlite3"))));
        Db &d = lib.db();
        QStringList found;
        for (const Row &r : must(d.query(
                 QStringLiteral("SELECT name FROM sqlite_master WHERE type = 'table' ORDER BY name")))) {
            found << must(r.text(0));
        }
        QStringList listed;
        for (const auto &t : shared::tables()) {
            listed << QString::fromLatin1(t.name);
        }
        listed.sort();
        QCOMPARE(found, listed);
        const auto columnsOf = [](const shared::Table &t) {
            QStringList out;
            for (const char *c : t.columns) {
                out << QString::fromLatin1(c);
            }
            return out;
        };
        for (const auto &t : shared::tables()) {
            QStringList columns;
            for (const Row &r : must(d.query(QStringLiteral("SELECT name FROM pragma_table_info('%1')")
                         .arg(QLatin1StringView(t.name))))) {
                columns << must(r.text(0));
            }
            QCOMPARE(columns, columnsOf(t));
        }
        NEED_POSTGRES(cfg, "tables");
        // Opening makes the schema.
        Library onPg = must(shared::openAs(
            *cfg, dir.filePath(QStringLiteral("library.sqlite3")), std::nullopt, QStringLiteral("desk")));
        for (const auto &t : shared::tables()) {
            QStringList columns;
            for (const Row &r : must(onPg.db().query(
                     QStringLiteral("SELECT column_name::text FROM information_schema.columns\n"
                                    "WHERE table_name = $1 ORDER BY ordinal_position"),
                     {QString::fromLatin1(t.name)}))) {
                columns << must(r.text(0));
            }
            QCOMPARE(columns, columnsOf(t));
        }
    }

    /// Several sessions opening an empty database at once all get its
    /// schema, none of them an error (#75).
    void firstOpensAtOnceDontRace()
    {
        NEED_POSTGRES(cfg, "race");
        std::barrier start(8);
        std::vector<std::thread> threads;
        threads.reserve(8);
        std::vector<QString> errors(8);
        for (std::size_t i = 0; i < 8; ++i) {
            threads.emplace_back([&, i] {
                auto conn = pg::Connection::connect(cfg->params());
                start.arrive_and_wait();
                if (!conn) {
                    errors[i] = conn.error().message;
                    return;
                }
                if (auto r = shared::ensureSchema(*conn); !r) {
                    errors[i] = r.error().message;
                }
            });
        }
        for (auto &t : threads) {
            t.join();
        }
        for (const QString &e : errors) {
            QCOMPARE(e, QString());
        }
        const auto conn = must(pg::Connection::connect(cfg->params()));
        QCOMPARE(must(shared::schemaOf(conn)), std::optional<std::uint32_t>(shared::Schema));
    }

    void theConnectionIsKeptOnAMountedNasOnly()
    {
        QTemporaryDir dir;
        const QString nas = dir.filePath(QStringLiteral("nas"));
        shared::Config cfg;
        cfg.host = QStringLiteral("resolve-db");
        cfg.password = QStringLiteral("pw");
        // Not mounted: missing, then an empty mount point.
        QVERIFY(!must(shared::saveOnNas(cfg, nas)));
        QVERIFY(QDir().mkdir(nas));
        QVERIFY(!must(shared::saveOnNas(cfg, nas)));
        QCOMPARE(shared::onNas(nas), std::nullopt);
        QVERIFY(QDir().mkdir(paths::join(nas, QStringLiteral("2026"))));
        QVERIFY(must(shared::saveOnNas(cfg, nas)));
        QVERIFY(shared::onNas(nas) == cfg);
        // Unchanged: not written again.
        QVERIFY(!must(shared::saveOnNas(cfg, nas)));
        shared::Config newPassword = cfg;
        newPassword.password = QStringLiteral("new");
        QVERIFY(newPassword.sameCatalog(cfg));
        QVERIFY(must(shared::saveOnNas(newPassword, nas)));
        QVERIFY(shared::onNas(nas) == newPassword);
        shared::Config elsewhere = cfg;
        elsewhere.host = QStringLiteral("other");
        QVERIFY(!elsewhere.sameCatalog(cfg));
        QFile f(shared::nasConfigPath(nas));
        QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write("not json");
        f.close();
        QCOMPARE(shared::onNas(nas), std::nullopt);
    }

    void configIsPrivateAndRoundTrips()
    {
        QTemporaryDir dir;
        const QString path = dir.filePath(QStringLiteral("sub/shared-catalog.json"));
        QCOMPARE(must(shared::Config::loadFrom(path)), std::nullopt);
        shared::Config cfg;
        cfg.host = QStringLiteral("resolve-db.home");
        cfg.password = QStringLiteral("s3cret");
        must(cfg.saveTo(path));
        QVERIFY(must(shared::Config::loadFrom(path)) == cfg);
        QCOMPARE(QFileInfo(path).permissions()
                & (QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner | QFile::ReadGroup
                    | QFile::WriteGroup | QFile::ExeGroup | QFile::ReadOther | QFile::WriteOther
                    | QFile::ExeOther),
            QFile::ReadOwner | QFile::WriteOwner);
        QCOMPARE(cfg.describe(), QStringLiteral("ghost_run on resolve-db.home"));
        QVERIFY(!cfg.key().contains(QStringLiteral("s3cret")));
        // As serde writes it, so the Rust app reads it.
        QFile written(path);
        QVERIFY(written.open(QIODevice::ReadOnly));
        QCOMPARE(written.readAll(),
            QByteArray(
                "{\n  \"host\": \"resolve-db.home\",\n  \"port\": 5432,\n  \"database\": \"ghost_run\",\n"
                "  \"user\": \"ghost_run\",\n  \"password\": \"s3cret\"\n}"));
    }

    void anUnreachableServerOpensTheCopyReadOnly()
    {
        QTemporaryDir dir;
        const QString path = dir.filePath(QStringLiteral("library.sqlite3"));
        // Nothing listens on port 1 (refused at once).
        shared::Config cfg;
        cfg.host = QStringLiteral("127.0.0.1");
        cfg.port = 1;
        const auto err = shared::open(cfg, path, std::nullopt);
        QVERIFY(!err);
        QVERIFY2(err.error().message.contains(QStringLiteral("no copy of it yet")),
            qPrintable(err.error().message));
        {
            Library own = must(Library::open(path));
            must(own.upsert(clip("/v/a.mp4", "2026-08-01 10:00:00")));
        }
        Library lib = must(shared::open(cfg, path, std::nullopt));
        QVERIFY(lib.readOnly()->contains(QStringLiteral("read-only")));
        QCOMPARE(must(lib.clips()).size(), std::size_t {1});
        const auto tagged = organise::addTag(lib, {QStringLiteral("a.mp4.10")}, QStringLiteral("x"));
        QVERIFY(!tagged);
        QVERIFY(tagged.error().message.contains(QStringLiteral("Can't reach the shared catalog")));
        // This machine's part is still saved.
        must(lib.setProxy(QStringLiteral("/v/a.mp4"), ProxyState::ready(QStringLiteral("/v/Proxy/a.mov"))));
        must(lib.upsert(clip("/v/b.mp4", "2026-08-02 10:00:00")));
        QCOMPARE(must(lib.clips()).size(), std::size_t {1}); // new clips wait for the server
        QVERIFY(must(lib.clips())[0].proxy == ProxyState::ready(QStringLiteral("/v/Proxy/a.mov")));
    }

    /// Every other catalog call, on Postgres.
    void theRestOfTheCatalogWorksOnPostgres()
    {
        NEED_POSTGRES(cfg, "rest");
        QTemporaryDir dir;
        const QString path = dir.filePath(QStringLiteral("library.sqlite3"));
        Library lib = must(shared::openAs(*cfg, path, QStringLiteral("/nas"), QStringLiteral("desk")));
        QVERIFY(lib.isShared());

        // Clips: whole-path rows under the root are rekeyed; retain.
        must(lib.db().execute(
            QStringLiteral("INSERT INTO clips (path, size, modified_ns, recorded_source, machine)\n"
                           "VALUES ('/nas/old.mp4', 1, 1, 'modified', 'desk')")));
        QCOMPARE(must(lib.rekey()), std::size_t {1});
        QCOMPARE(must(lib.clips())[0].path, QStringLiteral("/nas/old.mp4"));
        must(lib.upsert(clip("/home/me/new.mp4", "2026-08-01 10:00:00")));
        QCOMPARE(must(lib.retain({QStringLiteral("/home/me/new.mp4")})), std::size_t {1});

        // References, rides, collections and features, deleted again.
        must(lib.setReference(QStringLiteral("c"), QStringLiteral("r1")));
        must(lib.setReference(QStringLiteral("c"), QStringLiteral("r2")));
        QCOMPARE(must(lib.reference(QStringLiteral("c"))), std::optional(QStringLiteral("r2")));
        organise::Ride ride;
        ride.id = QStringLiteral("a.mp4.1");
        ride.clips = {QStringLiteral("a.mp4.1"), QStringLiteral("b.mp4.1")};
        must(organise::nameRide(lib, ride, QStringLiteral("Squamish")));
        must(organise::nameRide(lib, ride, QStringLiteral("Squamish day")));
        QCOMPARE(must(organise::catalog(lib)).rideNames[QStringLiteral("a.mp4.1")],
            QStringLiteral("Squamish day"));
        const QStringList a {QStringLiteral("a.mp4.1")};
        const auto race = must(organise::collection(lib, QStringLiteral("Race")));
        must(organise::addToCollection(lib, race, a));
        must(organise::addToCollection(lib, race, a));
        must(organise::removeFromCollection(lib, race, a));
        must(organise::renameCollection(lib, race, QStringLiteral("Races")));
        must(organise::deleteCollection(lib, race));
        const auto drop = must(features::feature(lib, QStringLiteral("Drop")));
        must(features::setAttempts(lib, drop, a, features::Outcome::Crashed));
        must(features::removeAttempts(lib, a));
        must(features::renameFeature(lib, drop, QStringLiteral("Big drop")));
        must(features::deleteFeature(lib, drop));
        must(organise::removeTag(lib, a, QStringLiteral("x")));
        must(organise::setFlag(lib, a, std::nullopt));
        const auto c = must(organise::catalog(lib));
        QVERIFY(c.collections.empty() && c.features.empty());

        // Videos: items with a card and a stored path, usage, delete.
        const auto v = must(videos::newVideo(lib, QStringLiteral("Trail"), QStringLiteral("trail")));
        auto video = *must(videos::video(lib, v));
        video.title = QStringLiteral("Trail day");
        video.published = QStringLiteral("2026-11-28");
        must(videos::saveVideo(lib, video));
        videos::Item item;
        item.clip = QStringLiteral("a.mp4.1");
        item.path = QStringLiteral("/nas/2026/a.mp4");
        item.firstFrame = 3;
        item.frames = 90;
        item.timer = QStringLiteral("r1");
        item.caption = QStringLiteral("hi");
        must(videos::setItems(lib, v, {item}));
        QCOMPARE(must(videos::addItems(lib, v, {item})), std::size_t {0});
        const auto got = *must(videos::video(lib, v));
        QCOMPARE(got.title, QStringLiteral("Trail day"));
        QVERIFY(got.items == std::vector<videos::Item>({item}));
        QCOMPARE(must(lib.db().queryOne(QStringLiteral("SELECT path FROM video_items"))),
            Value(QStringLiteral("2026/a.mp4")));
        const std::vector<videos::Use> uses {{v, QStringLiteral("a.mp4.1"), 3, 90}};
        must(videos::setUsage(lib, v, QStringLiteral("built"), uses));
        must(videos::setUsage(lib, v, QStringLiteral("timeline"), uses));
        QCOMPARE(must(videos::readBack(lib)), std::set<std::int64_t>({v}));
        QCOMPARE(must(videos::usage(lib))[v].size(), std::size_t {1});
        must(videos::deleteVideo(lib, v));
        QVERIFY(must(videos::videos(lib)).empty());

        // Strava.
        const auto start = *strava::localTime(QStringLiteral("2026-08-01T10:00:00"));
        const strava::Activity activity {9'000'000'001, QStringLiteral("Morning ride"),
            QStringLiteral("MountainBikeRide"), start, 3600, 12345.5, 456.0};
        must(strava::setActivity(lib, activity));
        must(strava::setActivity(lib, activity));
        strava::Streams streams;
        streams.time = {0.0, 1.0};
        const strava::Effort effort {activity.id, 77, QStringLiteral("Seg"), start, 61.5};
        must(strava::setDetail(lib, activity.id, streams, {effort}));
        QVERIFY(must(strava::activities(lib)) == std::vector<strava::Activity>({activity}));
        QCOMPARE(must(strava::detailed(lib)), std::vector<std::int64_t>({9'000'000'001}));
        QVERIFY(must(strava::streams(lib, 9'000'000'001)) == std::optional(streams));
        QVERIFY(must(strava::index(lib)).efforts == std::vector<strava::Effort>({effort}));
        must(strava::clear(lib));
        QVERIFY(must(strava::activities(lib)).empty());
    }

    /// The whole story against a real server: the desk fills the shared
    /// catalog, the laptop joins it, both see each other's edits, the
    /// laptop's copy keeps up, and stopping leaves a working library.
    void deskFillsItLaptopJoinsAndBothEdit()
    {
        NEED_POSTGRES(cfg, "story");
        QTemporaryDir dir;
        const QString deskDir = dir.filePath(QStringLiteral("desk"));
        const QString laptopDir = dir.filePath(QStringLiteral("laptop"));
        QVERIFY(QDir().mkpath(deskDir) && QDir().mkpath(laptopDir));
        const QString deskPath = paths::join(deskDir, QStringLiteral("library.sqlite3"));
        const QString laptopPath = paths::join(laptopDir, QStringLiteral("library.sqlite3"));
        const std::optional<QString> nas = QStringLiteral("/nas");
        {
            Library own = must(Library::openIn(deskPath, nas));
            must(own.upsert(clip("/nas/2026/a.mp4", "2026-08-01 10:00:00")));
            must(own.upsert(clip("/home/me/b.mp4", "2026-08-02 10:00:00")));
            must(organise::addTag(own, {QStringLiteral("a.mp4.10")}, QStringLiteral("wet")));
            must(organise::collection(own, QStringLiteral("Race")));
            QCOMPARE(must(videos::newVideo(own, QStringLiteral("First"), QStringLiteral("clips"))),
                std::int64_t {1});
            Draft d;
            d.courseId = QStringLiteral("c");
            must(own.setDraft(QStringLiteral("/nas/2026/a.mp4"), d));
        }
        {
            Library own = must(Library::open(laptopPath));
            must(organise::addTag(own, {QStringLiteral("x.mp4.1")}, QStringLiteral("laptop only")));
        }
        const QString deskCfgFile = paths::join(deskDir, QStringLiteral("shared-catalog.json"));
        const QString laptopCfgFile = paths::join(laptopDir, QStringLiteral("shared-catalog.json"));
        // The app has each machine's own catalog open while it starts
        // sharing: starting mustn't need it to itself.
        auto deskApp = std::make_optional(must(Library::openIn(deskPath, nas)));
        auto laptopApp = std::make_optional(must(Library::open(laptopPath)));
        QCOMPARE(must(deskApp->clips()).size(), std::size_t {2});
        QCOMPARE(must(laptopApp->clips()).size(), std::size_t {0});

        QCOMPARE(must(shared::remote(*cfg)), std::nullopt);
        // Joining an empty catalog is refused; so is filling it twice.
        QVERIFY(!shared::start(*cfg, laptopPath, std::nullopt, false, laptopCfgFile));
        auto started = must(shared::start(*cfg, deskPath, nas, true, deskCfgFile));
        QVERIFY2(started.copiedIn && started.rows >= 5, qPrintable(QString::number(started.rows)));
        QVERIFY(QFileInfo(deskCfgFile).isFile());
        const auto filled = *must(shared::remote(*cfg));
        QCOMPARE(filled.clips, std::int64_t {2});
        QCOMPARE(filled.drafts, std::int64_t {1});
        QCOMPARE(filled.tagged, std::int64_t {1});
        QCOMPARE(filled.videos, std::int64_t {1});
        QVERIFY(!shared::start(*cfg, laptopPath, std::nullopt, true, laptopCfgFile));

        started = must(shared::start(*cfg, laptopPath, std::nullopt, false, laptopCfgFile));
        QVERIFY(!started.copiedIn && started.aside);
        QVERIFY(paths::fileName(*started.aside)->startsWith(QStringLiteral("library-before-shared-")));
        {
            // The laptop's own catalog was kept aside; its copy is the shared one.
            Library kept = must(Library::open(*started.aside));
            QCOMPARE(
                must(organise::catalog(kept)).tagsOf(QStringLiteral("x.mp4.1"))->size(), std::size_t {1});
            Library copy = must(Library::open(laptopPath));
            QVERIFY(must(organise::catalog(copy)).tagsOf(QStringLiteral("x.mp4.1")) == nullptr);
            QCOMPARE(must(videos::videos(copy)).size(), std::size_t {1});
        }
        // Connections opened before (as the app's are) see the copy too.
        QVERIFY(must(organise::catalog(*laptopApp)).tagsOf(QStringLiteral("x.mp4.1")) == nullptr);
        deskApp.reset();
        laptopApp.reset();
        const std::optional<QString> laptopNas = QStringLiteral("/media/nas");

        {
            Library desk = must(shared::open(*cfg, deskPath, nas));
            Library laptop = must(shared::openAs(*cfg, laptopPath, laptopNas, QStringLiteral("laptop")));
            QVERIFY(desk.isShared() && !desk.readOnly());
            // The NAS clip under each machine's own mount; the desk's own
            // clip only on the desk.
            QCOMPARE(pathsOf(laptop), QStringList({QStringLiteral("/media/nas/2026/a.mp4")}));
            QCOMPARE(pathsOf(desk).size(), 2);
            QVERIFY(must(laptop.draft(QStringLiteral("/media/nas/2026/a.mp4"))).has_value());
            QCOMPARE(
                must(organise::catalog(laptop)).tagsOf(QStringLiteral("a.mp4.10"))->size(), std::size_t {1});
            // New ids carry on after the copied ones.
            QCOMPARE(must(videos::newVideo(laptop, QStringLiteral("Second"), QStringLiteral("clips"))),
                std::int64_t {2});
            QCOMPARE(must(organise::collection(laptop, QStringLiteral("race"))),
                must(organise::collection(desk, QStringLiteral("Race"))));
            const QStringList a {QStringLiteral("a.mp4.10")};
            must(organise::addTag(laptop, a, QStringLiteral("laptop tag")));
            must(laptop.setTarget(QStringLiteral("c"), 99.5));
            must(organise::setFlag(laptop, a, organise::Flag::Pick));
            const auto f = must(features::feature(laptop, QStringLiteral("Drop")));
            must(features::setAttempts(laptop, f, a, features::Outcome::Landed));
            QCOMPARE(must(desk.target(QStringLiteral("c"))), std::optional(99.5));
            QCOMPARE(must(videos::videos(desk)).size(), std::size_t {2});
            QCOMPARE(must(features::features(desk))[0].attempts.size(), std::size_t {1});
            // A scan's unchanged upsert isn't a change; a real one is.
            QVERIFY(must(shared::refreshCopy(*cfg, laptopPath, false)));
            QVERIFY(!must(shared::refreshCopy(*cfg, laptopPath, false)));
            must(desk.upsert(clip("/nas/2026/a.mp4", "2026-08-01 10:00:00")));
            QVERIFY(!must(shared::refreshCopy(*cfg, laptopPath, false)));
            must(desk.setTarget(QStringLiteral("c"), 98.0));
            QVERIFY(must(shared::refreshCopy(*cfg, laptopPath, false)));
        }

        // The laptop stops sharing: its copy is its own library again, with
        // everything in it.
        QVERIFY(must(shared::stop(*cfg, laptopPath, laptopCfgFile)));
        QVERIFY(!QFileInfo::exists(laptopCfgFile));
        Library own = must(Library::openIn(laptopPath, laptopNas));
        QCOMPARE(must(own.target(QStringLiteral("c"))), std::optional(98.0));
        QCOMPARE(must(videos::videos(own)).size(), std::size_t {2});
        must(organise::addTag(own, {QStringLiteral("a.mp4.10")}, QStringLiteral("after")));
    }
};

QTEST_GUILESS_MAIN(TestLibraryShared)
#include "test_library_shared.moc"
