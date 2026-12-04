// The Inbox page (ported from crates/app/src/import_page.rs's tests, plus
// the page itself): which clips are on the NAS already, what an import
// takes, the clips by day, a whole import with its local copies settled,
// and the page listing a folder, ticking and importing it.

#include "app/importpage.h"
#include "app/importstate.h"
#include "app/importworker.h"
#include "app/shared.h"
#include "ingest/discovery.h"
#include "ingest/settings.h"
#include "library/preview.h"
#include "library/proxy.h"

#include <QDir>
#include <QFileInfo>
#include <QProcess>
#include <QPushButton>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

using namespace ghostrun;
using namespace ghostrun::app;
using namespace ghostrun::app::importpage;
using ingest::Candidate;

namespace {

template<class T> T must(Result<T> r, const char *what = "")
{
    if (!r) {
        qFatal("%s: %s", what, qPrintable(r.error().message));
    }
    return std::move(*r);
}

Candidate candidate(const QString &relative, bool editing, std::optional<QString> sidecarFor = std::nullopt)
{
    Candidate c;
    c.relative = relative;
    c.identity.size = 10;
    c.identity.mtime = 100;
    c.selected = true;
    c.editing = editing;
    c.sidecarFor = std::move(sidecarFor);
    return c;
}

/// A one-second test pattern with sound.
void testClip(const QString &path)
{
    QDir().mkpath(QFileInfo(path).path());
    QProcess p;
    p.start(QStringLiteral("ffmpeg"),
        {QStringLiteral("-v"), QStringLiteral("error"), QStringLiteral("-y"), QStringLiteral("-f"),
            QStringLiteral("lavfi"), QStringLiteral("-i"),
            QStringLiteral("testsrc2=size=320x180:rate=30:duration=1"), QStringLiteral("-f"),
            QStringLiteral("lavfi"), QStringLiteral("-i"), QStringLiteral("sine=duration=1"),
            QStringLiteral("-c:v"), QStringLiteral("mpeg4"), QStringLiteral("-c:a"), QStringLiteral("aac"),
            QStringLiteral("-shortest"), path});
    if (!p.waitForFinished(60'000) || p.exitCode() != 0) {
        qFatal("FFmpeg required for these tests: %s", p.readAllStandardError().constData());
    }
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

const QStringList ClipNames {
    QStringLiteral("DJI_20261124093012_0001_D.MP4"), QStringLiteral("DJI_20261124094500_0002_D.MP4")};

} // namespace

class TestImportPage : public QObject {
    Q_OBJECT

    QTemporaryDir m_home;

    QString path(const QString &name) const { return m_home.filePath(name); }

    /// A card with two clips, and Import's settings: originals to "nas",
    /// local copies to "edit".
    QString card(const QString &name)
    {
        const QString root = path(name);
        for (const QString &clip : ClipNames) {
            testClip(root + QStringLiteral("/DCIM/100MEDIA/") + clip);
        }
        for (const char *folder : {"nas", "edit"}) {
            QDir().mkpath(path(QString::fromLatin1(folder)));
        }
        ingest::Settings settings;
        settings.archive = must(ingest::Destination::select(path(QStringLiteral("nas")), false));
        settings.editing = must(ingest::Destination::select(path(QStringLiteral("edit")), false));
        if (auto saved = settings.save(); !saved) {
            qFatal("settings: %s", qPrintable(saved.error().message));
        }
        return root;
    }

private slots:
    void initTestCase()
    {
        // Settings, the journal and the catalog go to a throwaway home.
        qputenv("XDG_CONFIG_HOME", path(QStringLiteral("config")).toUtf8());
        qputenv("XDG_DATA_HOME", path(QStringLiteral("data")).toUtf8());
        qputenv("XDG_CACHE_HOME", path(QStringLiteral("cache")).toUtf8());
        qunsetenv("GHOST_RUN_IMPORT_FROM");
    }

    void aClipIsImportedWhileItsJournaledOriginalIsThere()
    {
        const std::vector cands {
            candidate(QStringLiteral("DCIM/A.MP4"), true), candidate(QStringLiteral("DCIM/B.MP4"), true)};
        ingest::Archived a;
        a.original = QStringLiteral("/nas/2026/2026-08-26/A.MP4");
        a.sourceRelative = QStringLiteral("DCIM/A.MP4");
        a.sourceSize = 10;
        a.sourceMtime = 100;
        const std::vector archived {a};
        const auto found = imported(cands, archived, [](const QString &) { return true; });
        QCOMPARE(found.value(QStringLiteral("DCIM/A.MP4")), a.original);
        QVERIFY(!found.contains(QStringLiteral("DCIM/B.MP4")));
        // Deleted from the NAS since: not imported.
        QVERIFY(imported(cands, archived, [](const QString &) { return false; }).isEmpty());
        // A different file at the same path on another card: not imported.
        auto other = cands;
        other[0].identity.size = 11;
        QVERIFY(imported(other, archived, [](const QString &) { return true; }).isEmpty());
    }

    void tickedClipsTakeTheirSidecarsAndNothingElse()
    {
        const std::vector cands {candidate(QStringLiteral("DCIM/A.MP4"), true),
            candidate(QStringLiteral("DCIM/A.LRF"), false, QStringLiteral("DCIM/A.MP4")),
            candidate(QStringLiteral("DCIM/B.MP4"), true),
            candidate(QStringLiteral("DCIM/B.SRT"), false, QStringLiteral("DCIM/B.MP4")),
            candidate(QStringLiteral("MISC/x.db"), false)};
        QStringList picked;
        for (const Candidate &c : selection(cands, {QStringLiteral("DCIM/A.MP4")})) {
            if (c.selected) {
                picked << c.relative;
            }
        }
        QCOMPARE(picked, QStringList({QStringLiteral("DCIM/A.MP4"), QStringLiteral("DCIM/A.LRF")}));
        QStringList listed;
        for (const Candidate *c : clips(cands)) {
            listed << c->relative;
        }
        QCOMPARE(listed, QStringList({QStringLiteral("DCIM/A.MP4"), QStringLiteral("DCIM/B.MP4")}));
        QCOMPARE(importLabel(0), QStringLiteral("Import"));
        QCOMPARE(importLabel(1), QStringLiteral("Import 1 clip"));
        QCOMPARE(importLabel(4), QStringLiteral("Import 4 clips"));
    }

    void clipsAreGroupedByRecordingDay()
    {
        const std::vector cands {candidate(QStringLiteral("DCIM/DJI_20260827070000_0002_D.MP4"), true),
            candidate(QStringLiteral("DCIM/DJI_20260826184226_0001_D.MP4"), true),
            candidate(QStringLiteral("DCIM/DJI_20260826190000_0003_D.MP4"), true)};
        const auto days = byDay(cands);
        QCOMPARE(days.size(), 2U);
        QCOMPARE(days[0].first, QDate(2026, 8, 26));
        QCOMPARE(days[0].second.size(), 2U);
        QCOMPARE(days[0].second.front()->relative, QStringLiteral("DCIM/DJI_20260826184226_0001_D.MP4"));
        QCOMPARE(days[1].first, QDate(2026, 8, 27));
        QHash<QString, QString> onNas {
            {QStringLiteral("DCIM/DJI_20260826190000_0003_D.MP4"), QStringLiteral("/nas/x")}};
        QCOMPARE(dayHeading(days[0].first, days[0].second, onNas),
            QStringLiteral("Wed 26 Aug 2026 · 2 clips · 20 B · 1 already on the NAS"));
    }

    void statusesSayHowFarEachClipHasGot()
    {
        ingest::Item item;
        QCOMPARE(itemStatus(item, nullptr).first, QStringLiteral("Waiting"));
        Progress p {QStringLiteral("Copying original"), 50, 200, {}, 0};
        QCOMPARE(itemStatus(item, &p).first, QStringLiteral("Copying original 25%"));
        item.archive = ingest::Stage::Verified;
        QCOMPARE(itemStatus(item, nullptr).first, QStringLiteral("On the NAS · editing copy next"));
        item.editing = ingest::Stage::Canceled;
        QCOMPARE(itemStatus(item, nullptr), std::pair(QStringLiteral("Stopped"), Tone::Warning));
        item.error = QStringLiteral("disk full\nmore detail");
        QCOMPARE(itemStatus(item, nullptr), std::pair(QStringLiteral("Failed: disk full"), Tone::Bad));
    }

    /// A whole import as the page runs it: originals verified on the "NAS",
    /// previews made from the local copies, the kept clip's copy and proxy
    /// left, the other's removed.
    void anImportMakesPreviewsAndKeepsOnlyTheLocalCopiesAskedFor()
    {
        if (!x264()) {
            QSKIP("ffmpeg has no libx264 (Fedora's ffmpeg-free)");
        }
        const QString source = card(QStringLiteral("card"));
        auto settings = must(ingest::Settings::load(), "settings");
        settings.source = source;
        const ingest::Cancel cancel;
        const auto candidates = must(ingest::discovery::scan(source, cancel), "scan");
        const QString keptRel = QStringLiteral("DCIM/100MEDIA/") + ClipNames[0];
        std::size_t started = 0;
        const auto done = must(importBatch(
                                   settings, candidates, {keptRel}, cancel, ingest::Events {},
                                   [&](const ingest::Batch &) { ++started; },
                                   [](std::size_t, std::size_t, const QString &, double) { }),
            "import");
        QCOMPARE(started, 1U);
        QVERIFY2(done.batch.safeToWipe(), qPrintable(done.batch.summary()));
        const Settle &settled = done.settled;
        QVERIFY2(settled.kept == 1 && settled.removed == 1,
            qPrintable(settled.failed.empty() ? QString() : settled.failed.front().second));
        QVERIFY(settled.freed > 0);
        QCOMPARE(settled.originals.size(), 2);
        const auto roots = library::Roots::fromImport(done.batch.settings);
        QVERIFY(roots.nasOnline);
        for (const ingest::Item &item : done.batch.items) {
            const QString original = path(QStringLiteral("nas/")) + item.archivePath;
            QVERIFY(QFileInfo(original).isFile());
            QVERIFY(
                QFileInfo(library::preview::previewPath(roots.catalog, original, item.source.identity.size))
                    .isFile());
            const QString local = roots.localCopy(original).value();
            const bool kept = item.source.relative == keptRel;
            QCOMPARE(QFileInfo(local).isFile(), kept);
            QCOMPARE(QFileInfo(library::proxy::proxyPath(local)).isFile(), kept);
        }
        const auto [text, how] = resultText(done.batch, settled);
        QVERIFY2(
            text.contains(QStringLiteral("1 local copy kept here to edit, 1 removed")), qPrintable(text));
        QVERIFY(text.endsWith(QStringLiteral("you can wipe the card.")));
        QCOMPARE(how, Tone::Good);
    }

    void thePageListsTicksAndImportsAFolder()
    {
        const QString source = card(QStringLiteral("folder"));
        Shared shared;
        ImportPage page(&shared);
        page.resize(1000, 700);
        page.show();
        page.scan(source);
        QTRY_VERIFY_WITH_TIMEOUT(page.state().idle() && !page.state().candidates.empty(), 20000);
        const QString first = QStringLiteral("DCIM/100MEDIA/") + ClipNames[0];
        const QString second = QStringLiteral("DCIM/100MEDIA/") + ClipNames[1];
        QCOMPARE(page.state().ticked.size(), 2);
        QCOMPARE(page.clipStatus(first), QStringLiteral("New"));
        QVERIFY2(page.summary().startsWith(QStringLiteral("2 clips · 0 already on the NAS · 2 ticked")),
            qPrintable(page.summary()));
        QPushButton *button = nullptr;
        for (auto *b : page.findChildren<QPushButton *>()) {
            if (b->text().startsWith(QStringLiteral("Import"))) {
                button = b;
            }
        }
        QVERIFY(button != nullptr);
        QCOMPARE(button->text(), QStringLiteral("Import 2 clips"));
        page.tick(second, false);
        QCOMPARE(button->text(), QStringLiteral("Import 1 clip"));
        page.keepHere(first, true);
        QVERIFY(page.summary().endsWith(QStringLiteral(" · 1 kept here")));
        // GHOST_RUN_SCREENSHOTS=<folder> saves how it looks.
        if (const QString shots = qEnvironmentVariable("GHOST_RUN_SCREENSHOTS"); !shots.isEmpty()) {
            QTest::qWait(1500);
            QVERIFY(page.grab().save(shots + QStringLiteral("/inbox.png")));
        }
        QVERIFY(button->isEnabled());

        QSignalSpy changes(&shared, &Shared::changed);
        page.startImport();
        QVERIFY(!page.state().idle());
        QTRY_VERIFY_WITH_TIMEOUT(page.state().idle(), 60000);
        QVERIFY2(page.result().contains(QStringLiteral("Imported 1 of 1 clip")), qPrintable(page.result()));
        QCOMPARE(page.clipStatus(first), QStringLiteral("Done ✓"));
        // The Library hears of it, and the clip now counts as on the NAS.
        QVERIFY(std::ranges::any_of(changes, [](const QList<QVariant> &a) {
            return a.at(0).value<Shared::Change>() == Shared::Change::Imported;
        }));
        QVERIFY(page.state().imported.contains(first));
        QVERIFY(!page.state().ticked.contains(first));

        // Listing it again marks it as on the NAS and leaves it unticked.
        page.scan(source);
        QTRY_VERIFY_WITH_TIMEOUT(page.state().idle() && !page.state().candidates.empty(), 20000);
        QCOMPARE(page.clipStatus(first), QStringLiteral("On the NAS"));
        QCOMPARE(page.state().ticked, QSet<QString>({second}));
    }
};

QTEST_MAIN(TestImportPage)
#include "test_import_page.moc"
