// The library's media work, organising and video kinds, ported from
// crates/library and crates/app/src/cards.rs (decision 0010, step 7). The
// media tests make short test-pattern clips with ffmpeg.

#include "cards/cards.h"
#include "ingest/paths.h"
#include "library/auto.h"
#include "library/brand.h"
#include "library/features.h"
#include "library/hydrate.h"
#include "library/kinds.h"
#include "library/organise.h"
#include "library/preview.h"
#include "library/probe.h"
#include "library/proxy.h"
#include "library/relink.h"
#include "library/scan.h"
#include "library/store.h"
#include "library/strava.h"
#include "library/thumbs.h"
#include "library/videos.h"
#include "timer/database.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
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

bool isFile(const QString &path)
{
    return QFileInfo(path).isFile();
}

bool exists(const QString &path)
{
    return QFileInfo::exists(path);
}

/// ffmpeg with `args`, which must succeed.
void ffmpeg(const QStringList &args)
{
    QProcess p;
    p.start(
        QStringLiteral("ffmpeg"), QStringList {QStringLiteral("-loglevel"), QStringLiteral("error")} + args);
    if (!p.waitForFinished(-1) || p.exitCode() != 0) {
        qFatal("ffmpeg failed: %s", p.readAllStandardError().constData());
    }
}

/// A test-pattern clip with sound: `size` like `640x360`, `seconds` long.
void testClip(const QString &out, const QString &size, int seconds)
{
    QDir().mkpath(paths::parent(out).value_or(QString()));
    ffmpeg({QStringLiteral("-f"), QStringLiteral("lavfi"), QStringLiteral("-i"),
        QStringLiteral("testsrc2=size=%1:rate=30:duration=%2").arg(size).arg(seconds), QStringLiteral("-f"),
        QStringLiteral("lavfi"), QStringLiteral("-i"), QStringLiteral("sine=duration=%1").arg(seconds),
        QStringLiteral("-c:v"), QStringLiteral("mpeg4"), QStringLiteral("-c:a"), QStringLiteral("aac"),
        QStringLiteral("-shortest"), out});
}

Clip probed(const QString &path)
{
    Clip c;
    c.path = path;
    c.size = static_cast<std::uint64_t>(QFileInfo(path).size());
    c.info = must(probe::probe(path), "probe");
    return c;
}

/// Whether ffmpeg has libx264, which previews are made with. Fedora's
/// ffmpeg-free hasn't; CI installs RPM Fusion's and sets REQUIRE_X264.
bool x264()
{
    QProcess p;
    p.start(QStringLiteral("ffmpeg"), {QStringLiteral("-hide_banner"), QStringLiteral("-encoders")});
    p.waitForFinished(-1);
    const bool has = p.readAllStandardOutput().contains("libx264");
    if (!has && qEnvironmentVariableIsSet("REQUIRE_X264")) {
        qFatal("ffmpeg has no libx264");
    }
    return has;
}

#define NEED_X264()                                                                                          \
    if (!x264()) {                                                                                           \
        QSKIP("ffmpeg has no libx264 (Fedora's ffmpeg-free)");                                               \
    }

const auto ignore = [](double) { };
const auto ignore2 = [](const QString &, double) { };

} // namespace

class TestLibraryMedia : public QObject {
    Q_OBJECT

private slots:
    // ---- proxy ----

    void listsTheNasProxiesByName()
    {
        QTemporaryDir nas;
        Roots roots;
        roots.nas = nas.path();
        roots.nasOnline = true;
        // No folder yet: none.
        QVERIFY(proxy::sharedNames(roots).isEmpty());
        const QString dir = *proxy::sharedDir(roots);
        QVERIFY(QDir().mkpath(dir));
        const QString clip = nas.filePath(QStringLiteral("2026/2026-11-29/cam/DJI_0001.MP4"));
        writeFile(proxy::sharedPath(dir, clip, 1234), "");
        // One still being made isn't counted.
        writeFile(paths::join(dir, QStringLiteral(".DJI_0002.MP4.99.partial.mov")), "");
        writeFile(paths::join(dir, QStringLiteral(".DJI_0003.MP4.99.mov.partial")), "");
        const auto names = proxy::sharedNames(roots);
        QCOMPARE(names.size(), 1);
        QVERIFY(names.contains(proxy::sharedName(clip, 1234)));
        // Another size is another file.
        QVERIFY(!names.contains(proxy::sharedName(clip, 99)));
        // Unmounted: none, as nothing there can be used.
        Roots offline = roots;
        offline.nasOnline = false;
        QVERIFY(proxy::sharedNames(offline).isEmpty());
    }

    void plansJobsByCoresClipsAndMemory()
    {
        constexpr std::uint64_t GB = 1ULL << 30;
        const auto plan = [](std::size_t cores, std::size_t clips, std::optional<std::uint64_t> gb) {
            const auto p
                = proxy::planFor(3840, 2160, clips, cores, gb ? std::optional(*gb * GB) : std::nullopt);
            return std::pair(p.jobs, p.threads);
        };
        using P = std::pair<std::size_t, std::size_t>;
        // A 4-core box: one job with every core.
        QCOMPARE(plan(4, 10, 6), P(1, 4));
        // 32 threads, plenty of memory: eight jobs of four.
        QCOMPARE(plan(32, 20, 32), P(8, 4));
        // Only three clips: three jobs, sharing the cores.
        QCOMPARE(plan(32, 3, 32), P(3, 10));
        // Little memory: fewer jobs (a 4 GB budget fits six of about 650 MB).
        QCOMPARE(plan(32, 20, 8), P(6, 5));
        QCOMPARE(plan(32, 20, 1), P(1, 32));
        // Unknown memory: by cores.
        QCOMPARE(plan(16, 20, std::nullopt), P(4, 4));
        // Smaller clips take less memory.
        const auto hd = proxy::planFor(1920, 1080, 20, 32, 8 * GB);
        QCOMPARE(P(hd.jobs, hd.threads), P(8, 4));
    }

    void proxiesGoInAProxyFolderBesideTheClip()
    {
        QCOMPARE(
            proxy::proxyPath(QStringLiteral("/v/DJI_0012_D.MP4")), QStringLiteral("/v/Proxy/DJI_0012_D.mov"));
        // An editing copy keeps the original's name in its own.
        QCOMPARE(proxy::proxyPath(QStringLiteral("/v/DJI_0012_D.MP4.mov")),
            QStringLiteral("/v/Proxy/DJI_0012_D.MP4.mov"));
        QVERIFY(proxy::isProxyOrPartial(QStringLiteral("/v/Proxy/x.mov")));
        QVERIFY(proxy::isProxyOrPartial(QStringLiteral("/v/.x.partial.mov")));
        QVERIFY(!proxy::isProxyOrPartial(QStringLiteral("/v/x.mov")));
    }

    // ---- preview ----

    void previewsAre540LinesAndNamedByTheOriginal()
    {
        const auto info = [](std::uint32_t w, std::uint32_t h) {
            MediaInfo i;
            i.codec = QStringLiteral("hevc");
            i.width = w;
            i.height = h;
            i.fpsNum = 60;
            i.fpsDen = 1;
            i.hasAudio = true;
            return i;
        };
        using S = std::pair<std::uint32_t, std::uint32_t>;
        QCOMPARE(preview::previewSize(info(3840, 2160)), S(960, 540));
        // Portrait stored frames: the short side is 540.
        QCOMPARE(preview::previewSize(info(2160, 3840)), S(540, 960));
        QCOMPARE(preview::previewSize(info(2704, 1520)), S(960, 540));
        // Small clips stay their size.
        QCOMPARE(preview::previewSize(info(640, 360)), S(640, 360));
        const QString clip = QStringLiteral("/nas/2026/2026-11-24/DJI_1.MP4");
        QCOMPARE(preview::previewPath(QStringLiteral("/c"), clip, 1234),
            QStringLiteral("/c/DJI_1.MP4.1234.preview.mov"));
        QCOMPARE(
            preview::audioPath(QStringLiteral("/c"), clip, 1234), QStringLiteral("/c/DJI_1.MP4.1234.wav"));
    }

    void makesAMatchingPreviewAndAudio()
    {
        NEED_X264();
        QTemporaryDir tmp;
        const QString src = tmp.filePath(QStringLiteral("DJI_20261124093012_0001_D.MP4"));
        testClip(src, QStringLiteral("1280x720"), 2);
        const Clip clip = probed(src);
        const QString dir = tmp.filePath(QStringLiteral("catalog"));
        const QString out = must(preview::make(dir, clip, 0, Cancel(), ignore));
        QCOMPARE(out, preview::previewPath(dir, src, clip.size));
        QVERIFY(exists(preview::audioPath(dir, src, clip.size)));
        const auto p = must(probe::probe(out));
        QCOMPARE(p.width, 960U);
        QCOMPARE(p.height, 540U);
    }

    void previewsAreMadeOnceAndSharedThroughTheNas()
    {
        NEED_X264();
        QTemporaryDir tmp;
        const QString nas = tmp.filePath(QStringLiteral("nas/footage"));
        const QString src = paths::join(nas, QStringLiteral("2026/2026-11-24/DJI_1.MP4"));
        testClip(src, QStringLiteral("640x360"), 1);
        const Clip clip = probed(src);
        const auto machine = [&](const QString &name) {
            Roots r;
            r.nas = nas;
            r.nasOnline = true;
            r.local = tmp.filePath(name + QStringLiteral("/edit"));
            r.catalog = tmp.filePath(name + QStringLiteral("/catalog"));
            return r;
        };
        const Roots desktop = machine(QStringLiteral("desktop"));
        const Roots laptop = machine(QStringLiteral("laptop"));
        const Cancel cancel;
        QCOMPARE(preview::find(laptop, src, clip.size), std::nullopt);

        const auto [made, got] = must(preview::ensure(desktop, clip, 0, cancel, ignore));
        QVERIFY(got == preview::Got::Made);
        const QString sharedDir = paths::join(nas, QStringLiteral(".ghost-run/previews"));
        const QString shared = preview::previewPath(sharedDir, src, clip.size);
        QVERIFY(isFile(shared) && isFile(made));
        QVERIFY(isFile(preview::audioPath(sharedDir, src, clip.size)));
        // The laptop reads the NAS's until it fetches its own.
        QCOMPARE(preview::find(laptop, src, clip.size), std::optional(shared));
        QVERIFY(!preview::here(laptop, src, clip.size));
        const auto [fetched, got2] = must(preview::ensure(laptop, clip, 0, cancel, ignore));
        QVERIFY(got2 == preview::Got::Fetched);
        QCOMPARE(fetched, preview::previewPath(laptop.catalog, src, clip.size));
        QVERIFY(isFile(preview::audioPath(laptop.catalog, src, clip.size)));
        QVERIFY(must(preview::ensure(laptop, clip, 0, cancel, ignore)).second == preview::Got::Here);
        // Away from the NAS, its own copy is still found.
        Roots away = laptop;
        away.nasOnline = false;
        QCOMPARE(preview::find(away, src, clip.size), std::optional(fetched));

        // A preview made before sharing existed goes up when shared.
        QVERIFY(QFile::remove(shared));
        QVERIFY(must(preview::share(desktop, clip)));
        QVERIFY(isFile(shared));
        QVERIFY(!must(preview::share(desktop, clip)));
    }

    // ---- thumbs ----

    void thumbnailsAreMadeOnceAndCached()
    {
        QTemporaryDir d;
        const QString clip = d.filePath(QStringLiteral("clip.mp4"));
        ffmpeg({QStringLiteral("-f"), QStringLiteral("lavfi"), QStringLiteral("-i"),
            QStringLiteral("testsrc2=size=320x180:rate=10"), QStringLiteral("-t"), QStringLiteral("0.5"),
            clip});
        const QString cache = d.filePath(QStringLiteral("cache"));
        const QString strip = must(thumbs::filmstrip(clip, 0.5, cache));
        // A longer clip's last frame comes from near its end.
        const QString longer = d.filePath(QStringLiteral("long.mp4"));
        ffmpeg({QStringLiteral("-f"), QStringLiteral("lavfi"), QStringLiteral("-i"),
            QStringLiteral("testsrc2=size=320x180:rate=10"), QStringLiteral("-t"), QStringLiteral("3"),
            longer});
        must(thumbs::filmstrip(longer, 3.0, cache));
        // Eight 160×90 frames side by side.
        const QByteArray png = readFile(strip);
        const auto be = [&](int at) {
            return (static_cast<std::uint32_t>(static_cast<unsigned char>(png[at])) << 24)
                | (static_cast<std::uint32_t>(static_cast<unsigned char>(png[at + 1])) << 16)
                | (static_cast<std::uint32_t>(static_cast<unsigned char>(png[at + 2])) << 8)
                | static_cast<std::uint32_t>(static_cast<unsigned char>(png[at + 3]));
        };
        QCOMPARE(be(16), static_cast<std::uint32_t>(160 * thumbs::StripFrames));
        QCOMPARE(be(20), thumbs::Height);
        QCOMPARE(must(thumbs::filmstrip(clip, 0.5, cache)), strip);
        QVERIFY(!thumbs::filmstrip(clip, 0.0, cache));
        const QString first = must(thumbs::thumbnail(clip, cache));
        QCOMPARE(readFile(first).mid(1, 3), QByteArray("PNG"));
        // Cached: the same file, not made again.
        const QDateTime modified = QFileInfo(first).lastModified();
        const QString again = must(thumbs::thumbnail(clip, cache));
        QCOMPARE(again, first);
        QCOMPARE(QFileInfo(again).lastModified(), modified);
    }

    // ---- hydrate ----

    void copiesDownAndRemovesOnlyWhileTheOriginalIsOnTheNas()
    {
        NEED_X264();
        QTemporaryDir tmp;
        Roots roots;
        roots.nas = tmp.filePath(QStringLiteral("nas"));
        roots.nasOnline = true;
        roots.local = tmp.filePath(QStringLiteral("edit"));
        roots.catalog = tmp.filePath(QStringLiteral("catalog"));
        const QString original
            = tmp.filePath(QStringLiteral("nas/2026/2026-11-24/DJI_20261124093012_0001_D.MP4"));
        testClip(original, QStringLiteral("320x180"), 1);
        Clip clip = probed(original);
        QString local = must(hydrate::hydrate(clip, roots, Cancel(), ignore));
        QCOMPARE(
            local, tmp.filePath(QStringLiteral("edit/2026/2026-11-24/DJI_20261124093012_0001_D.MP4.mov")));
        QVERIFY(must(probe::probe(local)).hasAudio);
        clip.local = local;
        QVERIFY(hydrate::localBytes({clip}, roots) > 0);

        // Offline, or a changed original: nothing is removed.
        Roots offline = roots;
        offline.nasOnline = false;
        QVERIFY(!hydrate::dehydrate(clip, offline));
        Clip wrong = clip;
        wrong.size = clip.size + 1;
        QVERIFY(!hydrate::dehydrate(wrong, roots));
        QVERIFY(exists(local));

        QVERIFY(must(hydrate::dehydrate(clip, roots)) > 0);
        QVERIFY(!exists(local));
        QVERIFY(exists(original));

        // After an import: the preview is made from the copy, then the copy
        // is kept with its proxy, or removed.
        local = must(hydrate::hydrate(clip, roots, Cancel(), ignore));
        const auto kept = must(hydrate::settle(clip, roots, true, Cancel(), ignore2));
        QVERIFY(kept.kept);
        QVERIFY(isFile(proxy::proxyPath(local)));
        const QString preview = preview::previewPath(roots.catalog, clip.path, clip.size);
        QVERIFY(isFile(preview));
        const auto removed = must(hydrate::settle(clip, roots, false, Cancel(), ignore2));
        QVERIFY(!removed.kept && removed.freed > 0);
        QVERIFY(!exists(local) && !exists(proxy::proxyPath(local)));
        QVERIFY(isFile(preview) && exists(original));
    }

    void aLaptopEditsOnProxiesAloneFromTheNas()
    {
        NEED_X264();
        QTemporaryDir tmp;
        const auto machine = [&](const QString &local) {
            Roots r;
            r.nas = tmp.filePath(QStringLiteral("nas"));
            r.nasOnline = true;
            r.local = tmp.filePath(local);
            r.catalog = tmp.filePath(local + QStringLiteral("-catalog"));
            return r;
        };
        const Roots desktop = machine(QStringLiteral("desktop"));
        const Roots laptop = machine(QStringLiteral("laptop"));
        const QString original
            = tmp.filePath(QStringLiteral("nas/2026/2026-11-24/DJI_20261124093012_0001_D.MP4"));
        testClip(original, QStringLiteral("1280x720"), 1);
        Clip clip = probed(original);
        const QString shared = proxy::sharedPath(*proxy::sharedDir(desktop), clip.path, clip.size);

        // The desktop imports it: its proxy is made, put on the NAS, and
        // removed here with the copy.
        clip.local = must(hydrate::hydrate(clip, desktop, Cancel(), ignore));
        must(hydrate::settle(clip, desktop, false, Cancel(), ignore2));
        QVERIFY(isFile(shared));
        const auto small = must(probe::probe(shared));
        QCOMPARE(small.width, 960U);
        QCOMPARE(small.height, 540U);
        QVERIFY(small.hasAudio);
        QVERIFY(!exists(*proxy::localPath(desktop, clip)));
        clip.local.reset();

        // The laptop brings only the proxy, where a local copy's goes.
        Library library = must(Library::open(tmp.filePath(QStringLiteral("laptop.sqlite3"))));
        must(library.upsert(clip));
        const auto brought = hydrate::proxiesHere(library, {clip}, laptop, Cancel(), ignore2);
        QCOMPARE(brought.copied, std::size_t {1});
        QVERIFY2(brought.failed.isEmpty(), qPrintable(brought.failed.join(u'\n')));
        const QString here
            = tmp.filePath(QStringLiteral("laptop/2026/2026-11-24/Proxy/DJI_20261124093012_0001_D.MP4.mov"));
        QVERIFY(isFile(here));
        QVERIFY(!exists(*laptop.localCopy(clip.path)));
        Clip seen = clip;
        scan::place(seen, laptop);
        QVERIFY(seen.proxy == ProxyState::ready(here));
        QCOMPARE(seen.local, std::nullopt);
        QVERIFY(hydrate::localBytes({seen}, laptop) > 0);

        // Removing it frees the proxy here; the NAS keeps its own.
        QVERIFY(must(hydrate::dehydrate(seen, laptop)) > 0);
        QVERIFY(!exists(here) && isFile(shared));

        // A clip with no proxy anywhere gets one made from the original,
        // straight onto the NAS (the background pass).
        QVERIFY(QFile::remove(shared));
        QCOMPARE(must(proxy::makeShared(desktop, clip, 0, Cancel(), ignore)), shared);
        QVERIFY(!exists(*proxy::localPath(desktop, clip)));
        const auto [path, got] = must(proxy::ensure(laptop, clip, 0, Cancel(), ignore));
        QCOMPARE(path, here);
        QVERIFY(got == preview::Got::Fetched);
    }

    // ---- relink ----

    void cameraNamesUndoTheEscapes()
    {
        const auto name = [](const char *p) { return relink::cameraName(QString::fromUtf8(p)); };
        QCOMPARE(name("/a/GX010123.MP4"), QStringLiteral("gx010123.mp4"));
        QCOMPARE(name("/a/GX010123.MP4.mov"), QStringLiteral("gx010123.mp4"));
        // Old batches: f- and every capital escaped.
        QCOMPARE(
            name("/e/2026-08-26/abc/clips/f-~47~58010123.~4d~50~34.mov"), QStringLiteral("gx010123.mp4"));
        QCOMPARE(name("/a/what~3f.MP4"), QStringLiteral("what?.mp4"));
        QCOMPARE(name("/a/x~zz.mp4"), QStringLiteral("x~zz.mp4"));
        QCOMPARE(name("/a/run.overlay.mov"), QStringLiteral("run.overlay.mov"));
        QCOMPARE(name("/a/plain.mov"), QStringLiteral("plain.mov"));
    }

    void filesAreFoundByPathThenNameLengthAndTimecode()
    {
        QTemporaryDir tmp;
        const Roots roots = relinkRoots(tmp);
        const std::vector<Clip> clips {
            relinkClip("/nas/footage/2026/2026-06-16/DJI_0001.MP4", 900, "10:00:00:00"),
            // A camera that numbers its files again each year.
            relinkClip("/nas/footage/2025/2025-06-01/GX010123.MP4", 600, "09:00:00:00"),
            relinkClip("/nas/footage/2026/2026-06-16/GX010123.MP4", 1200, "11:00:00:00"),
            relinkClip("/nas/footage/2026/2026-06-17/GX010200.MP4", 300, "12:00:00:00"),
            relinkClip("/nas/footage/2026/2026-06-18/GX010200.MP4", 300, "12:00:00:00"),
        };
        const auto found = [&](const relink::PoolFile &f) -> std::expected<QString, QString> {
            const auto c = relink::find(clips, roots, f);
            if (!c) {
                return std::unexpected(c.error());
            }
            return (*c)->path;
        };
        const auto nas = [](const char *rel) {
            return std::expected<QString, QString>(QStringLiteral("/nas/footage/") + QString::fromUtf8(rel));
        };
        // Its local copy's fixed path, though the copy is gone.
        QCOMPARE(found(pool(tmp.filePath(QStringLiteral("edit/2026/2026-06-16/DJI_0001.MP4.mov")))),
            nas("2026/2026-06-16/DJI_0001.MP4"));
        // An old escaped editing copy, told apart by its length.
        QCOMPARE(found(pool(QStringLiteral("/old/2026-06-16/u/clips/f-~47~58010123.~4d~50~34.mov"), 1200)),
            nas("2026/2026-06-16/GX010123.MP4"));
        // A raw file, told apart by its timecode (drop-frame spelling).
        QCOMPARE(
            found(pool(QStringLiteral("/old/GX010123.MP4"), std::nullopt, QStringLiteral("09;00;00;00"))),
            nas("2025/2025-06-01/GX010123.MP4"));
        // Off by a frame still counts.
        QCOMPARE(found(pool(QStringLiteral("/old/DJI_0001.MP4"), 901)), nas("2026/2026-06-16/DJI_0001.MP4"));
        QCOMPARE(found(pool(QStringLiteral("/old/GX010123.MP4"))).error(),
            QStringLiteral("2 clips of that name and length are in the Library"));
        QCOMPARE(found(pool(QStringLiteral("/old/GX010200.MP4"), 300)).error(),
            QStringLiteral("2 clips of that name and length are in the Library"));
        QCOMPARE(found(pool(QStringLiteral("/old/DJI_0001.MP4"), 450)).error(),
            QStringLiteral("a clip of that name is in the Library, but not the same length"));
        QCOMPARE(found(pool(QStringLiteral("/old/song.wav"))).error(), QStringLiteral("not in the Library"));
    }

    void aPlanCopiesWhatIsntHereAndSkipsWhatResolveCanOpen()
    {
        QTemporaryDir tmp;
        const Roots roots = relinkRoots(tmp);
        const QString here = tmp.filePath(QStringLiteral("edit/2026/2026-06-16/B.MP4.mov"));
        writeFile(here, "copy");
        const QString onlyLocal = tmp.filePath(QStringLiteral("footage/C.MP4"));
        writeFile(onlyLocal, "clip");
        const std::vector<Clip> clips {
            relinkClip("/nas/footage/2026/2026-06-16/A.MP4", 300, "00:00:00:00"),
            relinkClip("/nas/footage/2026/2026-06-16/B.MP4", 300, "00:00:00:00"),
            relinkClip(onlyLocal.toUtf8().constData(), 300, "00:00:00:00"),
        };
        relink::PoolFile online = pool(QStringLiteral("/x/D.MP4"));
        online.online = true;
        const auto plan = relink::plan(clips, roots,
            {pool(QStringLiteral("/old/A.MP4")), pool(QStringLiteral("/old/A.MP4")),
                pool(QStringLiteral("/old/B.MP4")), pool(QStringLiteral("/old/C.MP4")),
                pool(QStringLiteral("/old/Overlays/A.overlay.mov")), pool(QStringLiteral("/old/E.MP4")),
                online});
        QStringList steps;
        for (const auto &s : plan.steps) {
            steps << QStringLiteral("%1 %2").arg(
                *paths::fileName(s.clip.path), s.copy ? QStringLiteral("copy") : QStringLiteral("skip"));
        }
        QCOMPARE(steps,
            QStringList(
                {QStringLiteral("A.MP4 copy"), QStringLiteral("B.MP4 skip"), QStringLiteral("C.MP4 skip")}));
        QCOMPARE(plan.steps[1].target(roots), here);
        QCOMPARE(plan.steps[2].target(roots), onlyLocal);
        QCOMPARE(plan.online, std::size_t {1});
        QCOMPARE(plan.missing.size(), std::size_t {1});
        QCOMPARE(plan.missing[0], std::pair(QStringLiteral("E.MP4"), QStringLiteral("not in the Library")));
        // A's 1 kB plus a 540-line ProRes Proxy for 10 s at 30 fps.
        const auto proxyBytes = static_cast<std::uint64_t>(960.0 * 540.0 * 30.0 * 0.7 / 8.0 * 10.0);
        QCOMPARE(plan.bytes(), 1000 + proxyBytes);
        // A moved since the project used it: a proxy alone can't serve it.
        QCOMPARE(plan.proxySteps(roots).size(), std::size_t {0});

        // Decision 0009: a project naming A's fixed local path can be edited
        // on A's proxy alone, once it's here.
        const auto fixed = relink::plan(
            clips, roots, {pool(tmp.filePath(QStringLiteral("edit/2026/2026-06-16/A.MP4.mov")))});
        QCOMPARE(fixed.proxySteps(roots).size(), std::size_t {1});
        QCOMPARE(fixed.proxyBytes(roots), proxyBytes);
        QVERIFY(!fixed.proxiesReady(roots));
        const QString proxyFile = tmp.filePath(QStringLiteral("edit/2026/2026-06-16/Proxy/A.MP4.mov"));
        QCOMPARE(fixed.steps[0].proxy(roots), std::optional(proxyFile));
        writeFile(proxyFile, "proxy");
        QVERIFY(fixed.proxiesReady(roots));
        QCOMPARE(fixed.proxyBytes(roots), std::uint64_t {0});

        Roots offline = roots;
        offline.nasOnline = false;
        const auto away = relink::plan(clips, offline, {pool(QStringLiteral("/old/A.MP4"))});
        QVERIFY(away.steps.empty());
        QCOMPARE(away.missing[0].second, QStringLiteral("on the NAS, which isn't mounted"));
        QVERIFY(relink::freeBytes(tmp.path()).value_or(0) > 0);
    }

    // ---- cards ----

    void frameRatesRead()
    {
        QCOMPARE(cards::rate(QStringLiteral("30000/1001")).transform([](double r) {
            return std::round(r * 1000);
        }),
            std::optional(29970.0));
        QCOMPARE(cards::rate(QStringLiteral("25")), std::optional(25.0));
        QCOMPARE(cards::rate(QStringLiteral("0")), std::nullopt);
        QCOMPARE(cards::rate(QStringLiteral("x")), std::nullopt);
    }

    void cardsBecomeClipsOfTheirLength()
    {
        QTemporaryDir dir;
        const QString out = dir.filePath(QStringLiteral("title.mov"));
        const videos::Card card {
            videos::CardKind::Title, QStringLiteral("Ridge"), QStringLiteral("2026-11-22"), 0.5, {}};
        QCOMPARE(must(cards::make(card, 320, 180, QStringLiteral("30"), {}, cards::Look(), out)),
            std::int64_t {15});
        const auto info = must(probe::probe(out));
        QCOMPARE(info.width, 320U);
        QCOMPARE(info.height, 180U);
        QCOMPARE(must(probe::frames(out, info)), std::int64_t {15});
    }

    void aBrandKitGivesCardsItsColoursFontsAndLogo()
    {
        QTemporaryDir dir;
        const QString logo = dir.filePath(QStringLiteral("logo.svg"));
        writeFile(logo,
            "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"400\" height=\"100\">"
            "<rect width=\"400\" height=\"100\" fill=\"#ff0000\"/></svg>");
        const QString font = QStringLiteral(GHOSTRUN_ROOT "/src/render/fonts/JetBrainsMonoNL-Medium.ttf");
        brand::Brand kit;
        kit.name = QStringLiteral("Test");
        kit.text = {1, 1, 1};
        kit.background = {0, 0, 0.2};
        kit.accent = {0, 1, 0};
        kit.neutral = {0.5, 0.5, 0.5};
        kit.headline = font;
        kit.label = font;
        kit.logo = logo;
        kit.logoSmall = logo;
        const cards::Look look = cards::Look::of(kit);
        QVERIFY(look.headline.isValid());
        const videos::Card card {
            videos::CardKind::Title, QStringLiteral("Ridge"), QStringLiteral("2026-11-22"), 1.0, {}};
        constexpr int w = 640;
        constexpr int h = 360;
        const QImage image = cards::draw(card, w, h, {}, look);
        // The background, the logo (red) above, the accent bar (green) under
        // the title, and white text.
        QCOMPARE(image.pixel(5, 5), qRgb(0, 0, 51));
        QCOMPARE(image.pixel(w / 2, static_cast<int>(h * 0.12)), qRgb(255, 0, 0));
        const int barY = static_cast<int>(h * 0.48 + h / 9.0 * 0.34) + 1;
        QCOMPARE(image.pixel(w / 2, barY), qRgb(0, 255, 0));
        int bright = 0;
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                const QRgb p = image.pixel(x, y);
                bright += qRed(p) > 200 && qGreen(p) > 200 && qBlue(p) > 200 ? 1 : 0;
            }
        }
        QVERIFY2(bright > 200, qPrintable(QStringLiteral("%1 bright pixels").arg(bright)));
        // A kit that can't be read is Ghost Run's own look.
        QVERIFY(!cards::Look::load(dir.filePath(QStringLiteral("missing.toml"))).headline.isValid());
    }

    void captionsAreShortAndKeepTheirAlpha()
    {
        QTemporaryDir dir;
        const QString out = dir.filePath(QStringLiteral("caption.mov"));
        // Four seconds at most, and no longer than its clip.
        QCOMPARE(must(cards::makeCaption(QStringLiteral("Attempt 3 · Landed"), 320, 180, QStringLiteral("10"),
                     1000, cards::Look(), out)),
            std::int64_t {40});
        QCOMPARE(must(cards::makeCaption(
                     QStringLiteral("Attempt 4"), 320, 180, QStringLiteral("10"), 12, cards::Look(), out)),
            std::int64_t {12});
        QProcess probe;
        probe.start(QStringLiteral("ffprobe"),
            {QStringLiteral("-v"), QStringLiteral("error"), QStringLiteral("-select_streams"),
                QStringLiteral("v:0"), QStringLiteral("-show_entries"), QStringLiteral("stream=pix_fmt"),
                QStringLiteral("-of"), QStringLiteral("csv=p=0"), out});
        QVERIFY(probe.waitForFinished(-1));
        QCOMPARE(probe.readAllStandardOutput().trimmed(), QByteArray("yuva444p12le"));
        // Transparent away from the panel, the panel drawn low in the middle.
        const QImage image = cards::drawCaption(QStringLiteral("Attempt 3"), 320, 180, cards::Look());
        QCOMPARE(qAlpha(image.pixel(10, 10)), 0);
        QVERIFY(qAlpha(image.pixel(160, 145)) > 150);
    }

    // ---- organise ----

    void ridesSplitAtAThreeHourGapNewestFirst()
    {
        Clip e = organiseClip("E.MP4", "", 1.0);
        e.recorded.reset();
        const std::vector<Clip> clips {
            organiseClip("A.MP4", "2026-11-24 09:00:00", 600.0),
            organiseClip("B.MP4", "2026-11-24 12:00:00", 60.0), // 2h50 after A ends
            organiseClip("C.MP4", "2026-11-24 15:01:01", 60.0), // 3h00m01 after B ends
            organiseClip("D.MP4", "2026-11-25 08:00:00", 60.0),
            e,
        };
        const QHash<QString, QString> names {{QStringLiteral("c.mp4.100"), QStringLiteral("Afternoon laps")}};
        const auto rides = organise::rides(clips, names);
        QList<QStringList> groups;
        for (const auto &r : rides) {
            groups << r.clips;
        }
        QCOMPARE(groups,
            QList<QStringList>({{QStringLiteral("d.mp4.100")}, {QStringLiteral("c.mp4.100")},
                {QStringLiteral("a.mp4.100"), QStringLiteral("b.mp4.100")}}));
        QCOMPARE(rides[1].title(), QStringLiteral("Afternoon laps"));
        QCOMPARE(rides[2].title(), QStringLiteral("Tue 24 Nov 2026, 09:00"));
        QCOMPARE(rides[2].id, QStringLiteral("a.mp4.100"));
    }

    void keepsTagsFlagsCollectionsAndRideNames()
    {
        QTemporaryDir dir;
        Library lib = must(Library::open(dir.filePath(QStringLiteral("l.sqlite3"))));
        const QStringList ab {QStringLiteral("a.mp4.1"), QStringLiteral("b.mp4.2")};
        const QStringList a = ab.mid(0, 1);
        const QStringList b = ab.mid(1);
        must(organise::addTag(lib, ab, QStringLiteral("gear: Fox helmet")));
        must(organise::addTag(lib, a, QStringLiteral("wet")));
        must(organise::addTag(lib, a, QStringLiteral("  ")));
        must(organise::removeTag(lib, b, QStringLiteral("gear: Fox helmet")));
        must(organise::setFlag(lib, ab, organise::Flag::Pick));
        must(organise::setFlag(lib, b, organise::Flag::Reject));
        const auto race = must(organise::collection(lib, QStringLiteral("Race build-up")));
        QCOMPARE(must(organise::collection(lib, QStringLiteral("race BUILD-up"))), race);
        must(organise::addToCollection(lib, race, ab));
        must(organise::removeFromCollection(lib, race, a));
        organise::Ride ride;
        ride.id = ab[0];
        ride.clips = ab;
        must(organise::nameRide(lib, ride, QStringLiteral("Squamish")));
        must(organise::nameRide(lib, ride, QStringLiteral("Squamish day")));

        auto c = must(organise::catalog(lib));
        QVERIFY(c.tagsOf(QStringLiteral("a.mp4.1")) != nullptr);
        QCOMPARE(*c.tagsOf(QStringLiteral("a.mp4.1")),
            std::set<QString>({QStringLiteral("gear: Fox helmet"), QStringLiteral("wet")}));
        QVERIFY(c.tagsOf(QStringLiteral("b.mp4.2")) == nullptr);
        using Count = std::vector<std::pair<QString, std::size_t>>;
        QCOMPARE(c.allTags(), Count({{QStringLiteral("gear: Fox helmet"), 1}, {QStringLiteral("wet"), 1}}));
        QVERIFY(c.flags[QStringLiteral("a.mp4.1")] == organise::Flag::Pick);
        QVERIFY(c.flags[QStringLiteral("b.mp4.2")] == organise::Flag::Reject);
        QCOMPARE(c.collections.size(), std::size_t {1});
        QCOMPARE(c.collections[0].clips, QSet<QString>({QStringLiteral("b.mp4.2")}));
        QCOMPARE(c.rideNames.size(), 1);
        QCOMPARE(c.rideNames[QStringLiteral("a.mp4.1")], QStringLiteral("Squamish day"));

        must(organise::setFlag(lib, ab, std::nullopt));
        must(organise::renameCollection(lib, race, QStringLiteral("Race")));
        must(organise::deleteCollection(lib, race));
        c = must(organise::catalog(lib));
        QVERIFY(c.flags.isEmpty() && c.collections.empty());
    }

    // ---- features ----

    void attemptsBelongToOneFeatureEach()
    {
        QTemporaryDir dir;
        Library lib = must(Library::open(dir.filePath(QStringLiteral("l.sqlite3"))));
        const auto drop = must(features::feature(lib, QStringLiteral("Big drop")));
        QCOMPARE(must(features::feature(lib, QStringLiteral(" big DROP "))), drop);
        const auto gap = must(features::feature(lib, QStringLiteral("Road gap")));
        const QStringList ab {QStringLiteral("a.mp4.1"), QStringLiteral("b.mp4.2")};
        using features::Outcome;
        must(features::setAttempts(lib, drop, ab, Outcome::Crashed));
        must(features::setAttempts(lib, drop, ab.mid(1), Outcome::Landed));
        must(features::setAttempts(lib, gap, {QStringLiteral("c.mp4.3")}, Outcome::Unknown));
        auto f = must(features::features(lib));
        QCOMPARE(f.size(), std::size_t {2});
        QCOMPARE(f[0].name, QStringLiteral("Big drop"));
        QCOMPARE(f[1].name, QStringLiteral("Road gap"));
        QVERIFY(f[0].attempt(QStringLiteral("a.mp4.1"))->outcome == Outcome::Crashed);
        QVERIFY(f[0].attempt(QStringLiteral("b.mp4.2"))->outcome == Outcome::Landed);

        // Moving one to the other feature.
        must(features::setAttempts(lib, gap, ab.mid(0, 1), Outcome::Landed));
        must(features::removeAttempts(lib, ab.mid(1)));
        f = must(features::features(lib));
        QVERIFY(f[0].attempts.empty());
        QCOMPARE(f[1].attempts.size(), std::size_t {2});

        must(features::renameFeature(lib, gap, QStringLiteral("Road gap, big line")));
        must(features::deleteFeature(lib, gap));
        QCOMPARE(must(features::features(lib)).size(), std::size_t {1});
        QVERIFY(!features::feature(lib, QString()));
    }

    // ---- brand ----

    void readsColoursFontsAndLogosRelativeToTheFile()
    {
        QTemporaryDir dir;
        writeFile(dir.filePath(QStringLiteral("fonts/Head.ttf")), "x");
        writeFile(dir.filePath(QStringLiteral("logo.svg")), "<svg/>");
        const QByteArray toml = "\n"
                                "version = 1\n"
                                "name = \"Trail Co\"\n"
                                "[colors]\n"
                                "text = \"#e6e1d6\"\n"
                                "background = \"#1d1b18\"\n"
                                "accent = \"#8A9A5B\"\n"
                                "[fonts]\n"
                                "headline = \"fonts/Head.ttf\"\n"
                                "label = \"fonts/Missing.ttf\"\n"
                                "[logo]\n"
                                "full = \"logo.svg\"\n"
                                "[thumbnail]\n"
                                "width = 1920\n";
        writeFile(dir.filePath(QStringLiteral("brand.toml")), toml);
        const auto b = must(brand::Brand::load(dir.filePath(QStringLiteral("brand.toml"))));
        QCOMPARE(b.name, QStringLiteral("Trail Co"));
        QVERIFY(b.background == brand::Rgb({29.0 / 255.0, 27.0 / 255.0, 24.0 / 255.0}));
        QCOMPARE(b.accent.r, 138.0 / 255.0);
        QVERIFY(b.neutral == b.text);
        QCOMPARE(b.headline, std::optional(dir.filePath(QStringLiteral("fonts/Head.ttf"))));
        QCOMPARE(b.label, std::nullopt);
        QCOMPARE(b.logo, std::optional(dir.filePath(QStringLiteral("logo.svg"))));
        QVERIFY(!brand::Brand::parse(QByteArray(toml).replace("version = 1", "version = 2"), dir.path()));
        QVERIFY(!brand::colour(QStringLiteral("#12345")) && !brand::colour(QStringLiteral("zzzzzz")));
    }

    // ---- auto ----

    void aRunTimedThroughALinkedFolderFindsTheLibraryClip()
    {
        QTemporaryDir dir;
        const QString real = dir.filePath(QStringLiteral("var-home"));
        writeFile(paths::join(real, QStringLiteral("a.mov")), "x");
        const QString link = dir.filePath(QStringLiteral("home"));
        QVERIFY(QFile::link(real, link));
        auto run = timer::RunRecord::make(QStringLiteral("r"), QStringLiteral("c"),
            QStringLiteral("2026-01-01"), QStringLiteral("other.mov"), 30.0, {});
        run.sourcePath = paths::join(link, QStringLiteral("a.mov"));
        const auto at = [](const QString &path) {
            Clip c;
            c.path = path;
            c.size = 1;
            c.modifiedNs = 1;
            c.proxy = ProxyState::ready(path.chopped(4) + QStringLiteral(".proxy.mov"));
            return c;
        };
        const std::vector<Clip> clips {
            at(paths::join(real, QStringLiteral("b.mov"))), at(paths::join(real, QStringLiteral("a.mov")))};
        const auto found = automarkers::runClip(run, clips);
        QVERIFY(found.has_value());
        QVERIFY(*found == clips[1]);
        QCOMPARE(automarkers::footage(*found), paths::join(real, QStringLiteral("a.proxy.mov")));
    }

    void markersToCheckAreListedInCourseOrder()
    {
        automarkers::Placement p;
        p.courseId = QStringLiteral("c");
        p.referenceRun = QStringLiteral("r");
        p.markers
            = {{QStringLiteral("Start"), 10}, {QStringLiteral("S1"), 50}, {QStringLiteral("Finish"), 90}};
        p.confidence
            = {{QStringLiteral("Start"), 0.1}, {QStringLiteral("S1"), 0.9}, {QStringLiteral("Finish"), 0.2}};
        p.matchCost = 0.2;
        QCOMPARE(p.toCheck(), QStringList({QStringLiteral("Start"), QStringLiteral("Finish")}));
        QCOMPARE(p.quality(), QStringLiteral("good"));
    }

    // ---- videos ----

    void timelineItemsAreMatchedToCataloguedClips()
    {
        const std::vector<Clip> clips {
            videoClip("/nas/a/DJI_0001.MP4", "/edit/a/DJI_0001.MP4.mov"),
            videoClip("/nas/a/DJI_0002.MP4"),
            videoClip("/nas/b/GX0003.MP4"),
            videoClip("/nas/c/GX0003.MP4"),
        };
        const auto on = [](const char *path, std::int64_t first, std::int64_t frames) {
            return videos::OnTimeline {QString::fromUtf8(path), first, frames};
        };
        const auto [items, missing] = videos::matchTimeline(clips,
            {on("/edit/a/DJI_0001.MP4.mov", 30, 200), on("/var/home/me/nas/a/DJI_0002.MP4", 0, 90),
                on("/edit/a/Overlays/DJI_0001.overlay.mov", 0, 200), on("/somewhere/GX0003.MP4", 0, 10),
                on("/edit/DJI_0001.MP4.mov", 300, 60), on("/music/song.wav", 0, 10)});
        QStringList got;
        for (const auto &i : items) {
            got << QStringLiteral("%1 %2 %3").arg(i.clip).arg(i.firstFrame).arg(i.frames);
        }
        QCOMPARE(got,
            QStringList({QStringLiteral("dji_0001.mp4.7 30 200"), QStringLiteral("dji_0002.mp4.7 0 90"),
                QStringLiteral("dji_0001.mp4.7 300 60")}));
        QCOMPARE(items[0].path, QStringLiteral("/nas/a/DJI_0001.MP4"));
        // Two clips share GX0003.MP4: not guessed.
        QCOMPARE(missing, QStringList({QStringLiteral("GX0003.MP4"), QStringLiteral("song.wav")}));
    }

    void usesAndWhatPublishingFrees()
    {
        const auto video = [](std::int64_t id, videos::Status status, const QStringList &clips) {
            videos::Video v;
            v.id = id;
            v.status = status;
            for (const QString &c : clips) {
                v.items.push_back(videoItem(c));
            }
            return v;
        };
        using videos::Status;
        const std::vector<videos::Video> all {
            video(1, Status::Published, {QStringLiteral("a"), QStringLiteral("b"), QStringLiteral("c")}),
            video(2, Status::InResolve, {QStringLiteral("c"), QStringLiteral("d")}),
            video(3, Status::Published, {QStringLiteral("e")}),
        };
        // Video 1's final cut kept only a and b.
        const videos::Usage usage {{1, {{1, QStringLiteral("a"), 0, 10}, {1, QStringLiteral("b"), 0, 10}}}};
        const auto uses = videos::clipUses(all, usage);
        QVERIFY(uses[QStringLiteral("a")] == videos::Used({false, true}));
        QVERIFY(!uses[QStringLiteral("c")].published && uses[QStringLiteral("c")].unpublished);
        QVERIFY(uses[QStringLiteral("e")].published);
        QVERIFY(!uses.contains(QStringLiteral("z")));
        QCOMPARE(videos::freeable(1, all, usage), QSet<QString>({QStringLiteral("a"), QStringLiteral("b")}));
        QVERIFY(videos::freeable(9, all, usage).isEmpty());
    }

    void keepsVideosTheirClipsAndUsage()
    {
        QTemporaryDir dir;
        Library lib = must(Library::open(dir.filePath(QStringLiteral("l.sqlite3"))));
        QVERIFY(!videos::newVideo(lib, QStringLiteral("  "), QStringLiteral("clips")));
        const auto a
            = must(videos::newVideo(lib, QStringLiteral("Whistler top to bottom"), QStringLiteral("clips")));
        const auto b
            = must(videos::newVideo(lib, QStringLiteral("A-Line progression"), QStringLiteral("speed")));
        videos::Item captioned = videoItem(QStringLiteral("y.mp4.2"));
        captioned.caption = QStringLiteral("Attempt 2");
        must(videos::setItems(
            lib, a, {videoItem(QStringLiteral("x.mp4.1"), QStringLiteral("r1")), captioned}));
        QCOMPARE(must(videos::addItems(
                     lib, a, {videoItem(QStringLiteral("y.mp4.2")), videoItem(QStringLiteral("z.mp4.3"))})),
            std::size_t {1});
        auto v = *must(videos::video(lib, a));
        QStringList clips;
        for (const auto &i : v.items) {
            clips << i.clip;
        }
        QCOMPARE(clips,
            QStringList({QStringLiteral("x.mp4.1"), QStringLiteral("y.mp4.2"), QStringLiteral("z.mp4.3")}));
        QCOMPARE(v.items[0].timer, std::optional(QStringLiteral("r1")));
        QCOMPARE(v.items[1].caption, std::optional(QStringLiteral("Attempt 2")));
        v.status = videos::Status::Published;
        v.link = QStringLiteral("https://youtu.be/abc");
        v.published = QStringLiteral("2026-11-27");
        must(videos::saveVideo(lib, v));
        QStringList titles;
        for (const auto &x : must(videos::videos(lib))) {
            titles << x.title;
        }
        QCOMPARE(titles,
            QStringList({QStringLiteral("A-Line progression"), QStringLiteral("Whistler top to bottom")}));
        QVERIFY(must(videos::video(lib, a))->status == videos::Status::Published);

        const auto used = [&](const char *clip, std::int64_t first, std::int64_t frames) {
            return videos::Use {a, QString::fromUtf8(clip), first, frames};
        };
        must(videos::setUsage(
            lib, a, QStringLiteral("built"), {used("x.mp4.1", 0, 300), used("y.mp4.2", 0, 300)}));
        QCOMPARE(must(videos::usage(lib))[a].size(), std::size_t {2});
        // What the final timeline kept counts instead.
        must(videos::setUsage(lib, a, QStringLiteral("timeline"), {used("x.mp4.1", 40, 100)}));
        QVERIFY(must(videos::usage(lib))[a] == std::vector<videos::Use>({used("x.mp4.1", 40, 100)}));

        must(videos::deleteVideo(lib, a));
        QVERIFY(!must(videos::video(lib, a)));
        QVERIFY(must(videos::usage(lib)).empty());
        QCOMPARE(must(videos::videos(lib)).size(), std::size_t {1});
        QCOMPARE(must(videos::video(lib, b))->kind, QStringLiteral("speed"));
    }

    // ---- kinds ----

    void builtInKindsParse()
    {
        QStringList ids;
        for (const auto &k : kinds::builtIn()) {
            ids << k.id;
        }
        QCOMPARE(ids,
            QStringList({QStringLiteral("trail"), QStringLiteral("speed-progression"),
                QStringLiteral("ridelog"), QStringLiteral("gear-review"), QStringLiteral("story"),
                QStringLiteral("feature-progression")}));
        QVERIFY(!kinds::parse("id = \"x\"\nname = \"X\"\ninput = \"run\"\ntitle = \"\""));
    }

    void aFolderReplacesAndAddsKinds()
    {
        QTemporaryDir dir;
        writeFile(dir.filePath(QStringLiteral("trail.toml")),
            "id = \"trail\"\nname = \"My trail\"\ninput = \"run\"\ntitle = \"{course}\"\n[[section]]\ntype = "
            "\"runs\"\n");
        writeFile(dir.filePath(QStringLiteral("broken.toml")), "id = ");
        const auto [all, errors] = kinds::all(dir.path());
        QCOMPARE(all[0].name, QStringLiteral("My trail"));
        QCOMPARE(all.size(), kinds::builtIn().size());
        QCOMPARE(errors.size(), 1);
        QVERIFY2(errors[0].startsWith(QStringLiteral("broken.toml")), qPrintable(errors[0]));
    }

    void aTrailIsTitleTheWholeRunAndAnEnd()
    {
        const std::vector<Clip> clips {kindsClip("C.MP4", 4000), kindsClip("D.MP4.mov", 4000)};
        const auto trail = kinds::builtIn()[0];
        const auto db = kindsDb();
        const organise::Catalog catalog;
        const kinds::Sources sources {db, clips, catalog, nullptr};
        const auto plan = must(kinds::plan(trail, QStringLiteral("c"), sources));
        QCOMPARE(plan.title, QStringLiteral("Ridge"));
        QCOMPARE(plan.items.size(), std::size_t {3});
        const auto &title = *plan.items[0].card;
        QCOMPARE(title.text, QStringLiteral("Ridge"));
        QCOMPARE(title.subtitle, QStringLiteral("2026-06-15"));
        const auto &ride = plan.items[1];
        QCOMPARE(ride.firstFrame, std::int64_t {0});
        QCOMPARE(ride.frames, std::int64_t {4000});
        QCOMPARE(ride.timer, std::nullopt);
        QCOMPARE(plan.items[2].card->text, QStringLiteral("1:36.7"));
        QVERIFY(!kinds::plan(trail, QStringLiteral("zzz"), sources));
        // Its clip must be in the Library.
        QVERIFY(!kinds::plan(trail, QStringLiteral("a"), sources));
    }

    void aSpeedProgressionIsFirstEachBestLatestThenAChart()
    {
        std::vector<Clip> clips;
        for (const char *n : {"A.MP4", "B.MP4", "C.MP4", "D.MP4", "E.MP4"}) {
            clips.push_back(kindsClip(n, 4000));
        }
        const auto kind = kinds::builtIn()[1];
        const auto db = kindsDb();
        const organise::Catalog catalog;
        const auto plan = must(kinds::plan(kind, QStringLiteral("ridge"), {db, clips, catalog, nullptr}));
        QCOMPARE(plan.title, QStringLiteral("Ridge: getting faster"));
        QStringList runs;
        std::vector<videos::Card> cards;
        for (const auto &i : plan.items) {
            if (i.card) {
                cards.push_back(*i.card);
            } else {
                runs << QStringLiteral("%1 %2 %3 %4")
                            .arg(i.clip)
                            .arg(i.firstFrame)
                            .arg(i.frames)
                            .arg(i.timer.value_or(QStringLiteral("-")));
            }
        }
        // a (first), b and d (new bests), e (latest); c is slower than b.
        // Timed part: Start 300 less 2 s, Finish plus 2 s, clipped to the clip.
        QCOMPARE(runs,
            QStringList({QStringLiteral("a.mp4.1 240 3120 a"), QStringLiteral("b.mp4.1 240 2820 b"),
                QStringLiteral("d.mp4.1 240 2520 d"), QStringLiteral("e.mp4.1 240 2720 e")}));
        QCOMPARE(cards[0].subtitle, QStringLiteral("2026-06-01 to 2026-07-08: 20.0 s faster"));
        QVERIFY(cards[1].kind == videos::CardKind::Chart);
        QCOMPARE(cards[1].course, std::optional(QStringLiteral("ridge")));
        QCOMPARE(cards[2].text, QStringLiteral("1:20.0"));
    }

    void aFeatureProgressionCountsAttemptsAndDays()
    {
        const std::vector<Clip> clips {
            recordedClip("C.MP4", "2026-06-15 10:00:00"),
            recordedClip("A.MP4", "2026-06-14 10:00:00"),
            recordedClip("B.MP4", "2026-06-14 10:05:00"),
            recordedClip("R.MP4", "2026-06-14 10:06:00"),
            recordedClip("X.MP4", "2026-06-14 10:07:00"),
        };
        using features::Outcome;
        organise::Catalog catalog;
        catalog.features.push_back({4, QStringLiteral("Big drop"),
            {{QStringLiteral("a.mp4.1"), Outcome::Crashed}, {QStringLiteral("b.mp4.1"), Outcome::Unknown},
                {QStringLiteral("c.mp4.1"), Outcome::Landed}, {QStringLiteral("r.mp4.1"), Outcome::Landed}}});
        // Rejects are left out.
        catalog.flags.insert(QStringLiteral("r.mp4.1"), organise::Flag::Reject);
        const auto db = kindsDb();
        const kinds::Sources sources {db, clips, catalog, nullptr};
        const auto kind = builtInKind("feature-progression");
        const auto plan = must(kinds::plan(kind, QStringLiteral("4"), sources));
        QCOMPARE(plan.title, QStringLiteral("Big drop: 3 attempts"));
        QCOMPARE(plan.items[0].card->subtitle, QStringLiteral("3 attempts over 2 days"));
        QStringList captions;
        std::vector<videos::Card> cards;
        for (const auto &i : plan.items) {
            if (i.card) {
                cards.push_back(*i.card);
            } else {
                captions << i.clip + QStringLiteral(": ") + i.caption.value_or(QStringLiteral("-"));
            }
        }
        QCOMPARE(captions,
            QStringList({QStringLiteral("a.mp4.1: Attempt 1 · Day 1 · Crashed"),
                QStringLiteral("b.mp4.1: Attempt 2 · Day 1"),
                QStringLiteral("c.mp4.1: Attempt 3 · Day 2 · Landed")}));
        QCOMPARE(cards[0].subtitle, QStringLiteral("3 attempts over 2 days"));
        QCOMPARE(cards[1].text, QStringLiteral("Landed on attempt 3"));
        QVERIFY(!kinds::plan(kind, QStringLiteral("99"), sources));
    }

    void aStoryHasACardPerRideAndTimersOnRuns()
    {
        const std::vector<Clip> clips {
            recordedClip("A.MP4", "2026-06-01 10:00:00"),
            recordedClip("B.MP4", "2026-06-01 10:30:00"),
            recordedClip("Q.MP4", "2026-06-20 09:00:00"),
        };
        organise::Catalog catalog;
        catalog.collections.push_back({2, QStringLiteral("Race build-up"),
            {QStringLiteral("a.mp4.1"), QStringLiteral("b.mp4.1"), QStringLiteral("q.mp4.1")}});
        catalog.rideNames.insert(QStringLiteral("q.mp4.1"), QStringLiteral("Race day"));
        auto db = kindsDb();
        for (auto &r : db.runs) {
            r.committed = true;
        }
        const auto plan
            = must(kinds::plan(builtInKind("story"), QStringLiteral("2"), {db, clips, catalog, nullptr}));
        QStringList shape;
        for (const auto &i : plan.items) {
            shape << (i.card ? QStringLiteral("card ") + i.card->text
                             : i.clip + u' ' + i.timer.value_or(QStringLiteral("-")));
        }
        QCOMPARE(shape,
            QStringList({QStringLiteral("card Race build-up"), QStringLiteral("card Mon 1 Jun 2026, 10:00"),
                QStringLiteral("a.mp4.1 a"), QStringLiteral("b.mp4.1 b"), QStringLiteral("card Race day"),
                QStringLiteral("q.mp4.1 -"), QStringLiteral("card Race build-up")}));
    }

    void aGearReviewAndARidelogTakeTheirClipsInOrder()
    {
        const std::vector<Clip> clips {
            recordedClip("B.MP4", "2026-06-01 10:30:00"),
            recordedClip("A.MP4", "2026-06-01 10:00:00"),
            recordedClip("Z.MP4", "2026-06-09 10:00:00"),
        };
        organise::Catalog catalog;
        for (const char *k : {"a.mp4.1", "b.mp4.1", "z.mp4.1"}) {
            catalog.tags.insert(QString::fromUtf8(k), {QStringLiteral("gear: Fox helmet")});
        }
        const auto db = kindsDb();
        const kinds::Sources sources {db, clips, catalog, nullptr};
        const auto review
            = must(kinds::plan(builtInKind("gear-review"), QStringLiteral("gear: Fox helmet"), sources));
        QCOMPARE(review.title, QStringLiteral("Fox helmet: review"));
        QStringList order;
        for (std::size_t i = 1; i < 4; ++i) {
            order << review.items[i].clip;
        }
        QCOMPARE(order,
            QStringList({QStringLiteral("a.mp4.1"), QStringLiteral("b.mp4.1"), QStringLiteral("z.mp4.1")}));
        QVERIFY(!kinds::plan(builtInKind("gear-review"), QStringLiteral("nothing"), sources));

        // The ride of the 1st: A and B, not Z eight days later.
        auto ridelog = must(kinds::plan(builtInKind("ridelog"), QStringLiteral("a.mp4.1"), sources));
        QCOMPARE(ridelog.title, QStringLiteral("Mon 1 Jun 2026, 10:00"));
        QCOMPARE(ridelog.items.size(), std::size_t {4});
        QVERIFY(std::ranges::all_of(ridelog.items, [](const videos::Item &i) { return !i.caption; }));

        // With Strava: the ride from 9:50, at 5 m/s and 150 bpm.
        strava::Streams streams;
        for (int t = 0; t < 7200; ++t) {
            streams.time.push_back(t);
            streams.velocity.push_back(5.0);
            streams.heartrate.push_back(150.0);
            streams.altitude.push_back(t / 10.0);
            streams.distance.push_back(t * 5.0);
        }
        strava::Index index;
        index.activities.push_back({7, QStringLiteral("Morning ride"), QStringLiteral("MountainBikeRide"),
            at("2026-06-01 09:50:00"), 7200, 36000.0, 720.0});
        index.streams.emplace(7, streams);
        ridelog = must(
            kinds::plan(builtInKind("ridelog"), QStringLiteral("a.mp4.1"), {db, clips, catalog, &index}));
        QCOMPARE(
            ridelog.items[1].caption, std::optional(QStringLiteral("3.0 km in · 18 km/h top · 150 bpm")));
    }

    void lapsToATenth()
    {
        QCOMPARE(kinds::lapText(83.45), QStringLiteral("1:23.5"));
        QCOMPARE(kinds::lapText(59.96), QStringLiteral("1:00.0"));
    }

    // ---- strava (its data; signing in and syncing are #109) ----

    void aClipsStatsComeFromItsPartOfTheActivity()
    {
        strava::Streams streams;
        for (int i = 0; i <= 10; ++i) {
            streams.time.push_back(i);
            streams.heartrate.push_back(120.0);
            streams.distance.push_back(i * 100.0);
            streams.latlng.emplace_back(49.0 + i * 0.001, -123.0);
        }
        streams.velocity = {0.0, 5.0, 10.0, 15.0, 20.0, 10.0, 5.0, 5.0, 5.0, 5.0, 5.0};
        streams.altitude = {100.0, 101.0, 103.0, 102.0, 106.0, 106.0, 106.0, 106.0, 106.0, 106.0, 106.0};
        const auto span = *streams.span(1.0, 4.0);
        QCOMPARE(span.distanceKm, std::optional(0.1));
        QVERIFY(std::abs(*span.topKmh - 72.0) < 1e-9);
        QVERIFY(std::abs(*span.averageKmh - 45.0) < 1e-9);
        QCOMPARE(span.averageBpm, std::optional(120.0));
        QCOMPARE(span.climbM, std::optional(6.0));
        QVERIFY(!streams.span(20.0, 30.0));
        QVERIFY(streams.position(2.4) == std::optional(std::pair(49.003, -123.0)));

        strava::Index index;
        index.activities.push_back({1, QStringLiteral("Laps"), QStringLiteral("MountainBikeRide"),
            at("2026-11-24 09:00:00"), 10, 1000.0, 6.0});
        index.streams.emplace(1, streams);
        // Recorded a second in; stats for its first three seconds.
        const Clip c = recordedClip("A.MP4", "2026-11-24 09:00:01");
        QCOMPARE(index.clipSpan(c, 0.0, 3.0)->climbM, std::optional(6.0));
        // Two minutes' slack either side, no more.
        QVERIFY(index.activityAt(at("2026-11-24 08:58:00")) != nullptr);
        QVERIFY(index.activityAt(at("2026-11-24 09:02:11")) == nullptr);
        // A camera 1 s ahead: its 09:00:02 is the activity's 1 s.
        index.offsets[1] = 1.0;
        QCOMPARE(index.locate(at("2026-11-24 09:00:02"))->second, 1.0);
    }

    void runsTeachCoursesTheirSegmentStartAndTheCameraClock()
    {
        const auto withInfo = [](Clip c) {
            MediaInfo i;
            i.codec = QStringLiteral("h264");
            i.width = 1920;
            i.height = 1080;
            i.fpsNum = 10;
            i.fpsDen = 1;
            i.frames = 1200;
            i.durationSeconds = 120.0;
            i.hasAudio = true;
            c.info = i;
            return c;
        };
        // The camera is 5 s ahead. The run's clip starts at 09:30:00 by it;
        // Start is 10 s in (09:30:10 by the camera, 09:30:05 really).
        const std::vector<Clip> clips {
            withInfo(recordedClip("A.MP4", "2026-11-24 09:30:00")),
            // An untimed clip from later, passing the course's start 30 s in.
            withInfo(recordedClip("B.MP4", "2026-11-24 10:00:00")),
        };
        auto run = timer::RunRecord::make(QStringLiteral("r1"), QStringLiteral("ridge"),
            QStringLiteral("2026-11-24"), QStringLiteral("A.MP4"), 10.0,
            {{QStringLiteral("Start"), 100}, {QStringLiteral("S1"), 500}, {QStringLiteral("Finish"), 1000}});
        run.committed = true;
        timer::TimerDatabase db;
        db.courses.push_back({QStringLiteral("ridge"), QStringLiteral("Ridge"), 2});
        db.runs.push_back(run);
        // The activity from 09:00 (real), one sample a second; the rider is
        // at the course's start at 09:30:05 and again at 10:00:25.
        const std::pair start(49.70, -123.15);
        const std::pair away(49.80, -123.0);
        strava::Streams streams;
        for (int t = 0; t <= 3700; ++t) {
            streams.latlng.push_back(t == 1805 || t == 3625 ? start : away);
            streams.time.push_back(t);
        }
        strava::Index index;
        index.activities.push_back({1, QStringLiteral("Laps"), QStringLiteral("MountainBikeRide"),
            at("2026-11-24 09:00:00"), 3700, 0.0, 0.0});
        index.streams.emplace(1, streams);
        index.efforts.push_back({1, 77, QStringLiteral("Ridge DH"), at("2026-11-24 09:30:05"), 92.0});
        const auto courses = strava::learn(index, db, clips);
        QCOMPARE(courses.segments.at(QStringLiteral("ridge")), std::int64_t {77});
        QCOMPARE(index.offsets.at(1), 5.0);
        QVERIFY(courses.starts.at(QStringLiteral("ridge")) == start);
        // B, by the camera 10:00:00, is really 09:59:55: the start is passed
        // at 10:00:25 real, 30 s into the clip.
        QVERIFY(courses.near(index, clips[1]) == std::optional(std::pair(QStringLiteral("ridge"), 30.0)));
        const auto segment = courses.segment(index, QStringLiteral("ridge"));
        QVERIFY(segment.has_value());
        QCOMPARE(segment->first, QStringLiteral("Ridge DH"));
        QCOMPARE(segment->second.size(), std::size_t {1});
    }

    void runsFindTheirSegmentAndTheCamerasClock()
    {
        const auto effort = [](std::int64_t activity, std::int64_t segment, const char *start, double secs) {
            return strava::Effort {activity, segment, QStringLiteral("seg %1").arg(segment), at(start), secs};
        };
        strava::Index index;
        index.activities.push_back({1, QStringLiteral("Laps"), QStringLiteral("MountainBikeRide"),
            at("2026-11-24 09:00:00"), 7200, 0.0, 0.0});
        // The course's segment, ridden twice; a long one around both.
        index.efforts = {effort(1, 77, "2026-11-24 09:30:00", 95.0),
            effort(1, 77, "2026-11-24 10:00:00", 92.0), effort(1, 5, "2026-11-24 09:20:00", 3600.0)};
        // Two runs by the camera, 8 and 12 s after the efforts started.
        const std::vector<std::pair<strava::Time, strava::Time>> windows {
            {at("2026-11-24 09:30:08"), at("2026-11-24 09:31:41")},
            {at("2026-11-24 10:00:12"), at("2026-11-24 10:01:42")},
        };
        // The long segment covers both runs but is far longer than them.
        QCOMPARE(index.segmentFor(windows), std::optional<std::int64_t>(77));
        QCOMPARE(index.segmentFor({}), std::nullopt);
        index.correctClocks({{windows[0].first, 77}, {windows[1].first, 77}});
        // The median of 8 and 12 (the higher of two): the camera 12 s ahead.
        QCOMPARE(index.offsets.at(1), 12.0);
        QCOMPARE(index.effortsOn(77).size(), std::size_t {2});
        QVERIFY(std::abs(strava::metres({49.0, -123.0}, {49.001, -123.0}) - 111.2) < 0.5);
    }

private:
    static strava::Time at(const char *text)
    {
        return *strava::localTime(QString::fromUtf8(text).replace(u' ', u'T'));
    }

    static timer::RunRecord kindsRun(const char *id, const char *date, const char *file, std::int64_t finish)
    {
        auto r = timer::RunRecord::make(QString::fromUtf8(id), QStringLiteral("ridge"),
            QString::fromUtf8(date), QString::fromUtf8(file), 30.0,
            {{QStringLiteral("Start"), 300}, {QStringLiteral("S1"), 300 + finish / 2},
                {QStringLiteral("Finish"), 300 + finish}});
        r.captureTime = QString::fromUtf8(date) + QStringLiteral("T10:00:00Z");
        return r;
    }

    static Clip kindsClip(const char *name, std::int64_t frames)
    {
        Clip c;
        c.path = QStringLiteral("/nas/") + QString::fromUtf8(name);
        c.size = 1;
        MediaInfo i;
        i.codec = QStringLiteral("h264");
        i.width = 1920;
        i.height = 1080;
        i.fpsNum = 30;
        i.fpsDen = 1;
        i.frames = frames;
        i.hasAudio = true;
        c.info = i;
        return c;
    }

    static Clip recordedClip(const char *name, const char *when)
    {
        Clip c = kindsClip(name, 600);
        c.recorded = QString::fromUtf8(when);
        return c;
    }

    static timer::TimerDatabase kindsDb()
    {
        timer::TimerDatabase db;
        db.courses.push_back({QStringLiteral("ridge"), QStringLiteral("Ridge"), 2});
        db.runs = {kindsRun("a", "2026-06-01", "A.MP4", 3000), kindsRun("b", "2026-06-08", "B.MP4", 2700),
            kindsRun("c", "2026-06-15", "C.MP4", 2900), kindsRun("d", "2026-07-01", "D.MP4", 2400),
            kindsRun("e", "2026-07-08", "E.MP4", 2600)};
        return db;
    }

    static kinds::Kind builtInKind(const char *id)
    {
        for (auto &k : kinds::builtIn()) {
            if (k.id == QLatin1StringView(id)) {
                return k;
            }
        }
        qFatal("no kind %s", id);
    }

    static Clip videoClip(const char *path, const char *local = nullptr)
    {
        Clip c;
        c.path = QString::fromUtf8(path);
        if (local != nullptr) {
            c.local = QString::fromUtf8(local);
        }
        c.size = 7;
        return c;
    }

    static videos::Item videoItem(const QString &clip, std::optional<QString> timer = std::nullopt)
    {
        videos::Item i;
        i.clip = clip;
        i.path = QStringLiteral("/nas/") + clip;
        i.frames = 300;
        i.timer = std::move(timer);
        return i;
    }

    static Clip organiseClip(const char *name, const char *recorded, double seconds)
    {
        Clip c;
        c.path = QStringLiteral("/nas/") + QString::fromUtf8(name);
        c.size = 100;
        c.recorded = QString::fromUtf8(recorded);
        MediaInfo i;
        i.codec = QStringLiteral("h264");
        i.width = 1920;
        i.height = 1080;
        i.fpsNum = 30;
        i.fpsDen = 1;
        i.durationSeconds = seconds;
        i.hasAudio = true;
        c.info = i;
        return c;
    }

    static Roots relinkRoots(const QTemporaryDir &tmp)
    {
        Roots r;
        r.nas = QStringLiteral("/nas/footage");
        r.nasOnline = true;
        r.local = tmp.filePath(QStringLiteral("edit"));
        r.catalog = tmp.filePath(QStringLiteral("catalog"));
        return r;
    }

    static Clip relinkClip(const char *path, std::int64_t frames, const char *timecode)
    {
        Clip c;
        c.path = QString::fromUtf8(path);
        c.size = 1000;
        MediaInfo i;
        i.width = 3840;
        i.height = 2160;
        i.fpsNum = 30;
        i.fpsDen = 1;
        i.frames = frames;
        i.durationSeconds = static_cast<double>(frames) / 30.0;
        i.timecode = QString::fromUtf8(timecode);
        c.info = i;
        return c;
    }

    static relink::PoolFile pool(const QString &path, std::optional<std::int64_t> frames = std::nullopt,
        std::optional<QString> timecode = std::nullopt)
    {
        return relink::PoolFile {path, frames, std::move(timecode), false};
    }
};

QTEST_MAIN(TestLibraryMedia)
#include "test_library_media.moc"
