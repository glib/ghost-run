// Settings → Updates, Strava and Shared catalog (ported from what
// crates/app's updates, strava_ui and catalog_ui showed): what each says
// for each state, and the shared catalog's connection filled in from the NAS.

#include "app/integrationsettings.h"
#include "app/settingsdialog.h"
#include "app/shared.h"
#include "app/updates.h"
#include "ingest/settings.h"
#include "library/shared.h"
#include "library/strava.h"

#include <KMessageWidget>
#include <KPageDialog>
#include <KPageWidgetModel>
#include <QDir>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QTemporaryDir>
#include <QTest>

using namespace ghostrun;
using namespace ghostrun::app;

namespace {

QStringList buttons(const QWidget *page)
{
    QStringList texts;
    for (const auto *b : page->findChildren<QPushButton *>()) {
        if (b->isVisibleTo(page)) {
            texts << b->text();
        }
    }
    return texts;
}

bool hasLabel(const QWidget *page, const QString &text)
{
    for (const auto *label : page->findChildren<QLabel *>()) {
        if (label->text() == text && label->isVisibleTo(page)) {
            return true;
        }
    }
    return false;
}

} // namespace

class TestSettingsPages : public QObject {
    Q_OBJECT

    QTemporaryDir m_home;

private slots:
    void initTestCase()
    {
        qputenv("XDG_CONFIG_HOME", m_home.filePath(QStringLiteral("config")).toUtf8());
        qputenv("XDG_DATA_HOME", m_home.filePath(QStringLiteral("data")).toUtf8());
        // Nothing in these tests may reach Strava or GitHub.
        qputenv("GHOST_RUN_STRAVA", "http://127.0.0.1:1");
        qputenv("GHOST_RUN_UPDATES", "http://127.0.0.1:1");
    }

    void aBuildFolderCopyDoesntUpdateItself()
    {
        Shared shared;
        Updates updates(&shared);
        // The test binary isn't an installed ghost-run.
        QVERIFY(!Updates::installDir());
        QVERIFY(!updates.canCheck());
        QVERIFY(!updates.banner());
        QVERIFY(updates.status().contains(QLatin1String("only checks when asked")));
        updates.check(true);
        QVERIFY(std::holds_alternative<Updates::Idle>(updates.state()));

        QWidget window;
        auto *banner = updateBanner(&updates, &window);
        QVERIFY(!banner->isVisibleTo(&window));
        QWidget *page = updates.page(&window);
        QVERIFY(hasLabel(page,
            QStringLiteral("This is Ghost Run %1. New releases come from GitHub (glib/ghost-run).")
                .arg(Updates::version().toString())));
        QVERIFY(!page->findChild<QPushButton *>()->isEnabled());
    }

    void theSettingsDialogHasEveryPage()
    {
        Shared shared;
        Updates updates(&shared);
        SettingsDialog dialog(&shared, &updates);
        QStringList names;
        const auto *model = dialog.findChild<KPageWidgetModel *>();
        QVERIFY(model != nullptr);
        for (int row = 0; row < model->rowCount(); ++row) {
            names << model->data(model->index(row, 0)).toString();
        }
        QCOMPARE(names,
            QStringList({QStringLiteral("Appearance"), QStringLiteral("Footage"), QStringLiteral("Files"),
                QStringLiteral("Overlays"), QStringLiteral("Import"), QStringLiteral("DaVinci Resolve"),
                QStringLiteral("Shared catalog"), QStringLiteral("Strava"), QStringLiteral("Updates")}));
    }

    void stravaConnectedOrNot()
    {
        Shared shared;
        {
            StravaSettings page(&shared);
            QVERIFY(hasLabel(&page, QStringLiteral("Not connected")));
            QCOMPARE(
                page.status(), QStringLiteral("Connect opens Strava in your browser to ask for your rides."));
            QCOMPARE(buttons(&page), QStringList {QStringLiteral("Connect")});
        }
        library::strava::Tokens tokens;
        tokens.clientId = QStringLiteral("1");
        tokens.clientSecret = QStringLiteral("s");
        tokens.accessToken = QStringLiteral("a");
        tokens.refreshToken = QStringLiteral("r");
        tokens.expiresAt = 4102444800;
        tokens.athlete = QStringLiteral("Sam Rider");
        QDir().mkpath(QFileInfo(library::strava::tokensPath()).path());
        QVERIFY(tokens.save(library::strava::tokensPath()).has_value());
        {
            StravaSettings page(&shared);
            QVERIFY(hasLabel(&page, QStringLiteral("Connected as Sam Rider")));
            QCOMPARE(page.status(), QStringLiteral("Syncs after a Library scan, at most once an hour."));
            QCOMPARE(buttons(&page), QStringList({QStringLiteral("Sync now"), QStringLiteral("Disconnect")}));
        }
        QFile::remove(library::strava::tokensPath());
    }

    void theCatalogIsFilledInFromTheNas()
    {
        QTemporaryDir nas;
        auto settings = ingest::Settings::load();
        QVERIFY(settings.has_value());
        auto archive = ingest::Destination::select(nas.path(), false);
        QVERIFY(archive.has_value());
        settings->archive = *archive;
        QVERIFY(settings->save().has_value());

        Shared shared;
        {
            CatalogSettings page(&shared);
            QVERIFY(hasLabel(&page, QStringLiteral("Not shared")));
            QCOMPARE(page.status(), QStringLiteral("This machine keeps its own catalog in library.sqlite3."));
            QCOMPARE(page.findChild<QLineEdit *>(QStringLiteral("port"))->text(), QStringLiteral("5432"));
        }

        library::shared::Config cfg;
        cfg.host = QStringLiteral("127.0.0.1");
        cfg.port = 1;
        cfg.password = QStringLiteral("secret");
        const QString onNas = library::shared::nasConfigPath(nas.path());
        QDir().mkpath(QFileInfo(onNas).path());
        QVERIFY(cfg.saveTo(onNas).has_value());
        CatalogSettings page(&shared);
        QTRY_COMPARE(
            page.findChild<QLineEdit *>(QStringLiteral("host"))->text(), QStringLiteral("127.0.0.1"));
        QCOMPARE(page.findChild<QLineEdit *>(QStringLiteral("port"))->text(), QStringLiteral("1"));
        QCOMPARE(page.findChild<QLineEdit *>(QStringLiteral("password"))->text(), QStringLiteral("secret"));
        QCOMPARE(page.status(),
            QStringLiteral(
                "Filled in from the NAS: %1, as a machine that connected saved it. Connect… to use it.")
                .arg(cfg.describe()));

        // A bad port is caught before connecting.
        page.findChild<QLineEdit *>(QStringLiteral("port"))->setText(QStringLiteral("nope"));
        page.findChild<QPushButton *>()->click();
        QCOMPARE(page.status(), QStringLiteral("The port is a number (Postgres's is 5432)."));
        QFile::remove(onNas);
    }

    void aSharedCatalogOutOfReachSaysSo()
    {
        library::shared::Config cfg;
        cfg.host = QStringLiteral("127.0.0.1");
        cfg.port = 1;
        cfg.password = QStringLiteral("secret");
        QDir().mkpath(QFileInfo(library::shared::configPath()).path());
        QVERIFY(cfg.saveTo(library::shared::configPath()).has_value());
        Shared shared;
        CatalogSettings page(&shared);
        QVERIFY(hasLabel(&page, QStringLiteral("Shared: %1").arg(cfg.describe())));
        QCOMPARE(page.status(), QStringLiteral("Checking the server…"));
        QCOMPARE(buttons(&page),
            QStringList({QStringLiteral("Change password…"), QStringLiteral("Stop sharing")}));
        QTRY_VERIFY_WITH_TIMEOUT(page.status().startsWith(QLatin1String("Can't reach it now")), 10000);
        QFile::remove(library::shared::configPath());
    }
};

QTEST_MAIN(TestSettingsPages)
#include "test_settings_pages.moc"
