// The window's frame: sidebar and pages, menus and shortcuts, the jobs
// drawer and its tasks, the Settings dialog saving as it changes, and the
// window's remembered size (ported from crates/app's shell, shared,
// output_page and settings_dialog tests, plus what the GTK app left to
// screenshots).

#include "app/appearance.h"
#include "app/background.h"
#include "app/dialogs.h"
#include "app/jobsdrawer.h"
#include "app/librarypage.h"
#include "app/mainwindow.h"
#include "app/settingsdialog.h"
#include "app/shared.h"
#include "app/timepage.h"
#include "library/settings.h"
#include "library/store.h"
#include "timer/database.h"

#include <KActionCollection>
#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMenuBar>
#include <QProcess>
#include <QPushButton>
#include <QSignalSpy>
#include <QSlider>
#include <QSpinBox>
#include <QStackedWidget>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>
#include <QToolButton>
#include <QTreeView>
#include <QTreeWidget>

using namespace ghostrun;
using namespace ghostrun::app;

class TestMainWindow : public QObject {
    Q_OBJECT

    QTemporaryDir m_home;

    /// The dialog open now (the last one opened).
    static QDialog *openDialog()
    {
        QDialog *found = nullptr;
        for (QWidget *w : QApplication::topLevelWidgets()) {
            if (auto *d = qobject_cast<QDialog *>(w); d != nullptr && d->isVisible()) {
                found = d;
            }
        }
        return found;
    }

    static library::AppSettings saved()
    {
        auto s = library::AppSettings::load();
        if (!s) {
            qFatal("settings: %s", qPrintable(s.error().message));
        }
        return *s;
    }

private slots:
    void initTestCase()
    {
        // Settings go to a throwaway home, never the user's.
        qputenv("XDG_CONFIG_HOME", m_home.filePath(QStringLiteral("config")).toUtf8());
        qputenv("XDG_DATA_HOME", m_home.filePath(QStringLiteral("data")).toUtf8());
        qunsetenv("GHOST_RUN_PAGE");
        qunsetenv("GHOST_RUN_CLIP");
    }

    void opensAndDraws()
    {
        MainWindow window;
        window.resize(800, 500);
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        QVERIFY(!window.grab().isNull());
        // KXmlGui built the menus: ours (Go, View) and the standard ones.
        QStringList menus;
        for (const QAction *menu : window.menuBar()->actions()) {
            menus << menu->text().remove(QLatin1Char('&'));
        }
        QVERIFY2(menus.contains(QLatin1String("Go")) && menus.contains(QLatin1String("View"))
                && menus.contains(QLatin1String("Settings")) && menus.contains(QLatin1String("Help")),
            qPrintable(menus.join(QLatin1Char(','))));
        // It opens on the Library.
        QCOMPARE(window.currentPage(), QStringLiteral("library"));
        QCOMPARE(window.windowTitle().section(QLatin1Char(' '), 0, 0), QStringLiteral("Library"));
        // GHOST_RUN_SCREENSHOTS=<folder> saves how it looks, with the drawer
        // and Settings open: for checking the layout by eye.
        if (const QString shots = qEnvironmentVariable("GHOST_RUN_SCREENSHOTS"); !shots.isEmpty()) {
            window.resize(1200, 760);
            window.shared()->taskStart(
                QStringLiteral("library"), QStringLiteral("Copying 3 clips here"), [] { });
            window.shared()->taskProgress(QStringLiteral("library"), QStringLiteral("A.MP4, 1 of 3"), 0.4);
            window.showJobs(true);
            QApplication::processEvents();
            QVERIFY(window.grab().save(shots + QStringLiteral("/window.png")));
            window.openSettings();
            auto *settings = window.findChild<SettingsDialog *>();
            QApplication::processEvents();
            QVERIFY(settings->grab().save(shots + QStringLiteral("/settings.png")));
            settings->close();
            window.shared()->taskRemove(QStringLiteral("library"));
            window.showJobs(false);
        }
        auto *pages = window.findChild<QListWidget *>(QStringLiteral("pages"));
        QVERIFY(pages != nullptr);
        QCOMPARE(pages->count(), 4);
        QCOMPARE(pages->item(0)->text(), QStringLiteral("Inbox"));
    }

    void pagesHaveShortcuts()
    {
        MainWindow window;
        QAction *tracks = window.actionCollection()->action(QStringLiteral("go_runs"));
        QVERIFY(tracks != nullptr);
        QCOMPARE(tracks->shortcut(), QKeySequence(Qt::CTRL | Qt::Key_4));
        tracks->trigger();
        QCOMPARE(window.currentPage(), QStringLiteral("runs"));
        window.actionCollection()->action(QStringLiteral("go_import"))->trigger();
        QCOMPARE(window.currentPage(), QStringLiteral("import"));
        QVERIFY(!window.selectPage(QStringLiteral("nowhere")));
        QCOMPARE(window.currentPage(), QStringLiteral("import"));
        QCOMPARE(window.actionCollection()->action(QStringLiteral("options_configure"))->shortcut(),
            QKeySequence(Qt::CTRL | Qt::Key_Comma));
        QCOMPARE(window.actionCollection()->action(QStringLiteral("show_jobs"))->shortcut(),
            QKeySequence(Qt::CTRL | Qt::Key_J));

        // GHOST_RUN_PAGE picks where it opens.
        qputenv("GHOST_RUN_PAGE", "videos");
        MainWindow videos;
        qunsetenv("GHOST_RUN_PAGE");
        QCOMPARE(videos.currentPage(), QStringLiteral("videos"));
    }

    void otherPagesOpenTheirs()
    {
        MainWindow window;
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        window.selectPage(QStringLiteral("runs"));
        window.shared()->timeClip(QStringLiteral("/footage/a.mp4"));
        QCOMPARE(window.currentPage(), QStringLiteral("library"));
        // The Time page takes it (and says it can't be read).
        QCOMPARE(window.shared()->takeClipToTime(), std::nullopt);
        QVERIFY(window.findChild<TimePage *>()->status().startsWith(
            QStringLiteral("/footage/a.mp4 can't be read")));
        window.shared()->showVideo(7);
        QCOMPARE(window.currentPage(), QStringLiteral("videos"));
        QVERIFY(!window.jobsShown());
        window.shared()->renderRuns({QStringLiteral("run-1")});
        QVERIFY(window.jobsShown());
        // The drawer takes them into its render queue.
        QVERIFY(window.shared()->takeRunsToRender().isEmpty());
        const auto &queued = window.findChild<JobsDrawer *>()->renderItems();
        QCOMPARE(queued.size(), 1U);
        QCOMPARE(queued.front().runId, QStringLiteral("run-1"));
        window.actionCollection()->action(QStringLiteral("show_jobs"))->trigger();
        QVERIFY(!window.jobsShown());
    }

    void theDrawerListsThePagesTasks()
    {
        MainWindow window;
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        Shared *shared = window.shared();
        int stops = 0;
        shared->taskStart(
            QStringLiteral("library"), QStringLiteral("Copying 3 clips here"), [&] { ++stops; });
        QCOMPARE(window.activity(), QStringLiteral("Copying 3 clips here"));
        shared->taskProgress(QStringLiteral("library"), QStringLiteral("1 of 3"), 0.33);
        QCOMPARE(shared->tasks().front().detail, QStringLiteral("1 of 3"));
        // Progress for a page with nothing running is ignored.
        shared->taskProgress(QStringLiteral("videos"), QStringLiteral("?"), 0.5);
        QCOMPARE(shared->tasks().size(), std::size_t {1});

        window.showJobs(true);
        QApplication::processEvents();
        auto *stop = [&]() -> QPushButton * {
            for (auto *b : window.findChildren<QPushButton *>()) {
                if (b->text() == QLatin1String("Stop") && b->isVisible()) {
                    return b;
                }
            }
            return nullptr;
        }();
        QVERIFY(stop != nullptr);
        stop->click();
        QCOMPARE(stops, 1);

        shared->taskStart(QStringLiteral("videos"), QStringLiteral("Pointing X at its footage"));
        QCOMPARE(window.activity(), QStringLiteral("2 running"));
        shared->taskFinish(QStringLiteral("library"), true, QStringLiteral("3 copied"));
        QCOMPARE(window.activity(), QStringLiteral("Pointing X at its footage"));
        QVERIFY(!shared->tasks().front().canStop());
        shared->tasksClearDone();
        QCOMPARE(shared->tasks().size(), std::size_t {1});
        shared->taskFinish(QStringLiteral("videos"), false, QStringLiteral("NAS unreachable"));
        QCOMPARE(window.activity(), QString());
        shared->taskRemove(QStringLiteral("videos"));
        QVERIFY(shared->tasks().empty());
        QApplication::processEvents();
    }

    void theSidebarNamesRunningTasksBeforeRenders()
    {
        auto task = [](const char *key, const char *title, TaskState state) {
            return Task {
                QString::fromUtf8(key), QString::fromUtf8(title), QString(), std::nullopt, state, {}};
        };
        const Task copying = task("library", "Copying 3 clips here", TaskState::Running);
        const Task opening = task("videos", "Pointing X at its footage", TaskState::Running);
        const Task done = task("library", "Making 2 proxies", TaskState::Done);
        QCOMPARE(combinedActivity({}, QString()), QString());
        QCOMPARE(combinedActivity({}, QStringLiteral("2 to render")), QStringLiteral("2 to render"));
        QCOMPARE(combinedActivity({copying}, QStringLiteral("2 to render")),
            QStringLiteral("Copying 3 clips here · 2 to render"));
        QCOMPARE(combinedActivity({copying, opening}, QString()), QStringLiteral("2 running"));
        QCOMPARE(combinedActivity({done}, QStringLiteral("1 done")), QStringLiteral("1 done"));
    }

    void settingsAreSavedAsTheyChange()
    {
        MainWindow window;
        window.openSettings();
        auto *dialog = window.findChild<SettingsDialog *>();
        QVERIFY(dialog != nullptr);
        // One at a time.
        window.openSettings();
        QCOMPARE(window.findChildren<SettingsDialog *>().size(), 1);

        QSignalSpy changes(window.shared(), &Shared::changed);
        QCheckBox *ghost = nullptr;
        for (auto *box : dialog->findChildren<QCheckBox *>()) {
            if (box->text() == QLatin1String("Ghost")) {
                ghost = box;
            }
        }
        if (ghost == nullptr) {
            QFAIL("no Ghost checkbox");
        }
        const bool was = window.shared()->settings().ghost;
        ghost->click();
        QCOMPARE(saved().ghost, !was);
        QVERIFY(changes.contains(QVariantList {QVariant::fromValue(Change::Settings)}));

        // A setting changed elsewhere shows here.
        (void)window.shared()->update([&](library::AppSettings &s) { s.ghost = was; });
        QCOMPARE(ghost->isChecked(), was);

        QLineEdit *container = nullptr;
        for (auto *edit : dialog->findChildren<QLineEdit *>()) {
            if (edit->placeholderText() == QLatin1String("davincibox")) {
                container = edit;
            }
        }
        QVERIFY(container != nullptr);
        container->setText(QStringLiteral("  resolvebox "));
        emit container->editingFinished();
        QCOMPARE(saved().resolveContainer, std::optional(QStringLiteral("resolvebox")));
        container->clear();
        emit container->editingFinished();
        QCOMPARE(saved().resolveContainer, std::nullopt);
        dialog->close();
    }

    void theWindowRemembersItsSize()
    {
        {
            auto *window = new MainWindow;
            window->setAttribute(Qt::WA_DeleteOnClose);
            window->show();
            QVERIFY(QTest::qWaitForWindowExposed(window));
            window->resize(900, 640);
            QApplication::processEvents();
            window->close();
        }
        const auto size = saved().window;
        QVERIFY(size);
        QCOMPARE(size->width, 900);
        QCOMPARE(size->height, 640);
        QVERIFY(!size->maximized);
        MainWindow again;
        QCOMPARE(again.size(), QSize(900, 640));
    }

    void warnsOnlyWhenAMachineKeepsCopiesElsewhere()
    {
        const QString here = QStringLiteral("/var/home/me/Editing");
        const std::vector<std::pair<QString, QString>> same {{QStringLiteral("laptop"), here}};
        QCOMPARE(rootsWarningText(here, same), std::nullopt);
        QCOMPARE(rootsWarningText(here, {}), std::nullopt);
        const std::vector<std::pair<QString, QString>> other {
            {QStringLiteral("laptop"), QStringLiteral("/home/me/Editing")}};
        const auto text = rootsWarningText(here, other);
        QVERIFY(text);
        QVERIFY2(text->contains(QLatin1String("laptop: /home/me/Editing")), qPrintable(*text));
        QCOMPARE(rootsWarningText(std::nullopt, other), std::nullopt);
    }

    void appearance()
    {
        QCOMPARE(schemeFor(library::Appearance::Dark), QStringLiteral("BreezeDark"));
        QCOMPARE(schemeFor(library::Appearance::Light), QStringLiteral("BreezeLight"));
        QCOMPARE(schemeFor(library::Appearance::System), QString());
        library::AppSettings s;
        s.textScale = 3.0;
        s.highContrast = true;
        QCOMPARE(textSettings(s), (std::pair {2.0, true}));
        // Not set: the Import settings' (here, their defaults).
        QCOMPARE(textSettings(library::AppSettings {}), (std::pair {1.0, false}));

        QLabel label;
        dim(&label);
        QCOMPARE(label.foregroundRole(), QPalette::PlaceholderText);
    }

    void theLibraryTicksFlagsAndFilters()
    {
        // Three clips in the catalog, as a scan would have left them.
        {
            auto library = library::Library::openDefault();
            QVERIFY2(library.has_value(), qPrintable(library ? QString() : library.error().message));
            const std::array<std::pair<const char *, const char *>, 3> clips {{
                {"/footage/2026/GX010150.MP4", "2026-11-24 09:30:00"},
                {"/footage/2026/GX010151.MP4", "2026-11-24 10:05:00"},
                {"/footage/2026/GX010152.MP4", "2026-11-23 16:40:00"},
            }};
            for (const auto &[path, when] : clips) {
                library::Clip c;
                c.path = QLatin1String(path);
                c.size = 1000;
                c.recorded = QLatin1String(when);
                c.recordedSource = QStringLiteral("filename");
                library::MediaInfo info;
                info.codec = QStringLiteral("hevc");
                info.width = 3840;
                info.height = 2160;
                info.fpsNum = 60000;
                info.fpsDen = 1001;
                info.durationSeconds = 95.0;
                c.info = info;
                QVERIFY(library->upsert(c).has_value());
            }
        }
        Shared shared;
        LibraryPage page(&shared);
        page.resize(1100, 600);
        page.show();
        QVERIFY(QTest::qWaitForWindowExposed(&page));
        QTreeView *table = page.table();
        QCOMPARE(table->model()->rowCount(), 3);
        // Newest first.
        QCOMPARE(table->model()->index(0, 0).data().toString(), QStringLiteral("Tue 24 Nov 2026, 10:05"));
        QCOMPARE(table->model()->index(2, 0).data().toString(), QStringLiteral("Mon 23 Nov 2026, 16:40"));
        QCOMPARE(table->model()->index(0, 6).data().toString(), QStringLiteral("None"));

        auto *bar = page.findChild<QLabel *>();
        QVERIFY(bar != nullptr);
        page.tick(
            {QStringLiteral("/footage/2026/GX010150.MP4"), QStringLiteral("/footage/2026/GX010151.MP4")});
        QCOMPARE(table->selectionModel()->selectedRows().size(), 2);
        QCOMPARE(table->model()->index(0, 0).data(Qt::CheckStateRole).toInt(), int(Qt::Checked));
        QCOMPARE(table->model()->index(2, 0).data(Qt::CheckStateRole).toInt(), int(Qt::Unchecked));
        QVERIFY(page.findChildren<QLabel *>().size() > 1);
        const auto ticked = [&] {
            for (const QLabel *l : page.findChildren<QLabel *>()) {
                if (l->text().contains(QLatin1String("ticked"))) {
                    return l->isVisible() ? l->text() : QStringLiteral("hidden");
                }
            }
            return QString();
        };
        QCOMPARE(ticked(), QStringLiteral("2 clips ticked · not timed yet"));

        // A click on a row's box adds it to the ticks, another takes it out.
        const QModelIndex third = table->model()->index(2, 0);
        table->scrollTo(third);
        QStyleOptionViewItem option;
        option.initFrom(table);
        option.rect = table->visualRect(third);
        option.features |= QStyleOptionViewItem::HasCheckIndicator;
        const QPoint box
            = table->style()->subElementRect(QStyle::SE_ItemViewItemCheckIndicator, &option, table).center();
        QTest::mouseClick(table->viewport(), Qt::LeftButton, {}, box);
        QCOMPARE(page.state().selected.size(), 3);
        QCOMPARE(ticked(), QStringLiteral("3 clips ticked · not timed yet"));
        QTest::mouseClick(table->viewport(), Qt::LeftButton, {}, box);
        QCOMPARE(page.state().selected.size(), 2);
        // A plain click on the row elsewhere ticks it alone.
        QTest::mouseClick(
            table->viewport(), Qt::LeftButton, {}, table->visualRect(table->model()->index(2, 3)).center());
        QCOMPARE(page.state().selected.size(), 1);
        QVERIFY(page.state().selected.contains(QStringLiteral("/footage/2026/GX010152.MP4")));

        // Organise → Pick, then the Picks view shows just that clip.
        QToolButton *organise = nullptr;
        for (QToolButton *b : page.findChildren<QToolButton *>()) {
            if (b->text() == QLatin1String("Organise")) {
                organise = b;
            }
        }
        if (organise == nullptr) {
            QFAIL("no Organise button");
        }
        organise->menu()->actions().at(0)->trigger();
        QCOMPARE(page.status(), QStringLiteral("Picked 1 clip."));
        QCOMPARE(page.state().catalog.flags.size(), 1);
        QCOMPARE(table->model()->index(2, 1).data().toString(), QStringLiteral("★ Pick"));
        auto *views = page.views()->findChild<QTreeWidget *>();
        if (views == nullptr) {
            QFAIL("no views panel");
        }
        const auto row = [&](const QString &title) -> QTreeWidgetItem * {
            const auto found = views->findItems(title, Qt::MatchExactly);
            return found.isEmpty() ? nullptr : found.first();
        };
        QVERIFY(row(QStringLiteral("Picks")) != nullptr);
        QCOMPARE(row(QStringLiteral("Picks"))->text(1), QStringLiteral("1"));
        QCOMPARE(row(QStringLiteral("Not timed yet"))->text(1), QStringLiteral("3"));
        QCOMPARE(row(QStringLiteral("All clips"))->text(1), QStringLiteral("3"));
        views->setCurrentItem(row(QStringLiteral("Picks")));
        QCOMPARE(table->model()->rowCount(), 1);
        // Changing view unticks: nothing hidden is acted on.
        QVERIFY(page.state().selected.isEmpty());
        QCOMPARE(ticked(), QStringLiteral("hidden"));
        page.showView(QStringLiteral("all"));
        QCOMPARE(table->model()->rowCount(), 3);

        // Ctrl+A in the table ticks every clip shown.
        table->setFocus();
        QTest::keyClick(table, Qt::Key_A, Qt::ControlModifier);
        QCOMPARE(page.state().selected.size(), 3);
        QCOMPARE(ticked(), QStringLiteral("3 clips ticked · not timed yet"));

        if (const QString shots = qEnvironmentVariable("GHOST_RUN_SCREENSHOTS"); !shots.isEmpty()) {
            MainWindow window;
            window.resize(1400, 760);
            window.show();
            QVERIFY(QTest::qWaitForWindowExposed(&window));
            auto *library = window.findChild<LibraryPage *>();
            library->tick({QStringLiteral("/footage/2026/GX010151.MP4")});
            QApplication::processEvents();
            QVERIFY(window.grab().save(shots + QStringLiteral("/library.png")));
        }
    }

    void dialogsAskAndAnswer()
    {
        using librarypage::TagState;
        QStringList added;
        QStringList removed;
        QDialog *d = dialogs::tags(nullptr, 2,
            {TagState {QStringLiteral("wet"), true, true}, TagState {QStringLiteral("dry"), false, true}},
            [&](const QStringList &a, const QStringList &r) {
                added = a;
                removed = r;
            });
        d->findChild<QLineEdit *>()->setText(QStringLiteral("new, Wet, new"));
        for (QCheckBox *c : d->findChildren<QCheckBox *>()) {
            if (c->text() == QLatin1String("wet")) {
                c->click();
            }
            if (c->text() == QLatin1String("dry")) {
                // Some have it: left part-ticked, it's left alone.
                QCOMPARE(c->checkState(), Qt::PartiallyChecked);
            }
        }
        d->accept();
        QCOMPARE(added, QStringList({QStringLiteral("new"), QStringLiteral("Wet")}));
        QCOMPARE(removed, QStringList({QStringLiteral("wet")}));

        QString picked;
        d = dialogs::collection(nullptr, {QStringLiteral("Race build-up"), QStringLiteral("Wet days")},
            [&](const QString &n) { picked = n; });
        QVERIFY(!d->findChild<QLineEdit *>()->isVisibleTo(d));
        d->accept();
        QCOMPARE(picked, QStringLiteral("Race build-up"));
        d = dialogs::collection(nullptr, {}, [&](const QString &n) { picked = n; });
        d->findChild<QLineEdit *>()->setText(QStringLiteral("  Ridge  "));
        d->accept();
        QCOMPARE(picked, QStringLiteral("Ridge"));

        std::optional<std::pair<QString, library::features::Outcome>> attempt;
        bool called = false;
        d = dialogs::feature(nullptr, 1, {QStringLiteral("Road gap")}, [&](auto pick) {
            called = true;
            attempt = std::move(pick);
        });
        d->findChildren<QComboBox *>().last()->setCurrentIndex(1);
        d->accept();
        QVERIFY(called && attempt.has_value());
        QCOMPARE(attempt->first, QStringLiteral("Road gap"));
        QVERIFY(attempt->second == library::features::Outcome::Landed);

        bool deleted = false;
        QString renamed = QStringLiteral("unchanged");
        d = dialogs::name(
            nullptr, QStringLiteral("Rename collection"), QString(), QStringLiteral("Old"),
            [&] { deleted = true; }, [&](const QString &n) { renamed = n; });
        for (QPushButton *b : d->findChildren<QPushButton *>()) {
            if (b->text() == QLatin1String("Delete")) {
                b->click();
            }
        }
        QVERIFY(deleted);
        QCOMPARE(renamed, QStringLiteral("unchanged"));
    }

    void coursesAreAddedRenamedAndRunsMoved()
    {
        Shared shared;
        Result<QString> moved = QString();
        dialogs::moveRuns(
            &shared, nullptr, {QStringLiteral("r1")}, std::nullopt, [&](Result<QString> r) { moved = r; });
        QVERIFY(!moved.has_value());

        const QString path = m_home.filePath(QStringLiteral("runs.yaml"));
        timer::TimerDatabase db;
        db.courses.push_back({QStringLiteral("lw"), QStringLiteral("Lower Woods"), 1});
        db.runs.push_back(timer::RunRecord::make(QStringLiteral("r1"), QStringLiteral("lw"),
            QStringLiteral("2026-09-01"), QStringLiteral("A.MP4"), 30.0,
            {{QStringLiteral("Start"), 0}, {QStringLiteral("Finish"), 300}}));
        QVERIFY(db.save(path).has_value());
        QVERIFY(shared.update([&](library::AppSettings &s) { s.runDatabase = path; }).has_value());

        QSignalSpy runs(&shared, &Shared::changed);
        Result<std::pair<QString, QString>> added = std::pair<QString, QString>();
        dialogs::newCourse(&shared, nullptr, [&](auto r) { added = r; });
        QDialog *d = openDialog();
        if (d == nullptr) {
            QFAIL("no New course dialog");
        }
        d->findChild<QLineEdit *>()->setText(QStringLiteral("Ridge"));
        d->findChild<QSpinBox *>()->setValue(1);
        d->accept();
        QVERIFY2(added.has_value(), qPrintable(added ? QString() : added.error().message));
        QVERIFY(added->second.startsWith(QStringLiteral("Added Ridge.")));
        QVERIFY(std::ranges::any_of(
            runs, [](const QList<QVariant> &a) { return a.at(0).value<Change>() == Change::Runs; }));

        Result<QString> result = QString();
        dialogs::renameCourse(
            &shared, nullptr, added->first, QStringLiteral("Ridge"), [&](auto r) { result = r; });
        d = openDialog();
        d->findChild<QLineEdit *>()->setText(QStringLiteral("Ridge Road"));
        d->accept();
        QVERIFY(result.has_value());
        QVERIFY(result->startsWith(QStringLiteral("Renamed to Ridge Road.")));

        dialogs::moveRuns(
            &shared, nullptr, {QStringLiteral("r1")}, QStringLiteral("lw"), [&](auto r) { result = r; });
        d = openDialog();
        QCOMPARE(d->findChild<QComboBox *>()->currentText(), QStringLiteral("Ridge Road (1 sector)"));
        d->accept();
        QVERIFY2(result.has_value(), qPrintable(result ? QString() : result.error().message));
        QVERIFY(result->startsWith(QStringLiteral("Moved 1 run to Ridge Road (1 sector).")));
        const auto after = timer::TimerDatabase::load(path);
        QVERIFY(after.has_value());
        QCOMPARE(after->runs.at(0).courseId, added->first);
        QVERIFY(shared.update([&](library::AppSettings &s) { s.runDatabase.reset(); }).has_value());
    }

    void aClipIsTimedOverTheLibrary()
    {
        // A two-second test pattern, ten frames a second.
        const QString clip = m_home.filePath(QStringLiteral("footage/GX010200.MP4"));
        QVERIFY(QDir().mkpath(m_home.filePath(QStringLiteral("footage"))));
        QProcess ffmpeg;
        ffmpeg.start(QStringLiteral("ffmpeg"),
            {QStringLiteral("-v"), QStringLiteral("error"), QStringLiteral("-y"), QStringLiteral("-f"),
                QStringLiteral("lavfi"), QStringLiteral("-i"),
                QStringLiteral("testsrc2=size=320x180:rate=10"), QStringLiteral("-t"), QStringLiteral("2"),
                QStringLiteral("-c:v"), QStringLiteral("mpeg4"), clip});
        QVERIFY(ffmpeg.waitForFinished(60000));
        QCOMPARE(ffmpeg.exitCode(), 0);

        const QString runs = m_home.filePath(QStringLiteral("timed.yaml"));
        timer::TimerDatabase db;
        db.courses.push_back({QStringLiteral("rd"), QStringLiteral("Ridge"), 1});
        QVERIFY(db.save(runs).has_value());

        MainWindow window;
        QVERIFY(window.shared()->update([&](library::AppSettings &s) { s.runDatabase = runs; }).has_value());
        window.resize(1200, 760);
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        auto *time = window.findChild<TimePage *>();
        auto *nav = qobject_cast<QStackedWidget *>(time->parentWidget());
        QVERIFY(nav != nullptr);
        QVERIFY(nav->currentWidget() != time);

        // Double-clicking a clip (or Time it) opens it over the Library.
        window.shared()->timeClip(clip);
        QCOMPARE(window.currentPage(), QStringLiteral("library"));
        QCOMPARE(nav->currentWidget(), time);
        QVERIFY2(time->state().open.has_value(), qPrintable(time->status()));
        QCOMPARE(time->state().open->frames, 20);
        QCOMPARE(time->state().course, QStringLiteral("rd"));
        QTRY_COMPARE(time->shownFrame(), 0);

        // Step, place Start and Finish, and commit.
        time->setNextMarker();
        time->go(timepage::Step::secondsBy(1));
        time->go(timepage::Step::frames(3));
        QCOMPARE(time->state().position, 13);
        QTRY_COMPARE(time->shownFrame(), 13);
        QCOMPARE(time->findChild<QSlider *>()->value(), 13);
        time->setNextMarker();
        QCOMPARE(time->state().markers,
            (timer::MarkerFrames {{QStringLiteral("Start"), 0}, {QStringLiteral("Finish"), 13}}));
        QVERIFY(time->state().unsaved);
        // Kept as a draft meanwhile.
        auto draft
            = library::Library::openDefault().and_then([&](library::Library l) { return l.draft(clip); });
        QVERIFY(draft.has_value() && draft->has_value());
        QCOMPARE(draft->value().courseId, QStringLiteral("rd"));

        if (const QString shots = qEnvironmentVariable("GHOST_RUN_SCREENSHOTS"); !shots.isEmpty()) {
            QApplication::processEvents();
            QVERIFY(window.grab().save(shots + QStringLiteral("/time.png")));
        }

        QSignalSpy changes(window.shared(), &Shared::changed);
        time->commitRun();
        QVERIFY2(time->status().startsWith(QStringLiteral("Saved as run_")), qPrintable(time->status()));
        QVERIFY(time->status().contains(QStringLiteral(": lap 0:01.300")));
        QVERIFY(std::ranges::any_of(
            changes, [](const QList<QVariant> &a) { return a.at(0).value<Change>() == Change::Runs; }));
        QVERIFY(!time->state().unsaved);
        const auto saved = timer::TimerDatabase::load(runs);
        QVERIFY(saved.has_value());
        QCOMPARE(saved->runs.size(), 1U);
        QCOMPARE(saved->runs.front().courseId, QStringLiteral("rd"));
        QCOMPARE(saved->runs.front().markerFrames.at(QStringLiteral("Finish")), 13);
        draft = library::Library::openDefault().and_then([&](library::Library l) { return l.draft(clip); });
        QVERIFY(draft.has_value() && !draft->has_value());

        // Opening it again loads its run.
        window.shared()->timeClip(clip);
        QCOMPARE(time->state().runId, saved->runs.front().id);
        QVERIFY(time->status().startsWith(QStringLiteral("This clip is run_")));

        // Back returns to the Library.
        auto *backButton = time->findChild<QToolButton *>();
        QCOMPARE(backButton->toolTip(), QStringLiteral("Back to the Library"));
        backButton->click();
        QVERIFY(nav->currentWidget() != time);
        QVERIFY(window.shared()->update([&](library::AppSettings &s) { s.runDatabase.reset(); }).has_value());
    }

    void backgroundWorkReportsOnTheUiThread()
    {
        QObject context;
        QThread *ran = nullptr;
        QThread *reported = nullptr;
        int got = 0;
        inBackground<int>(
            &context,
            [&] {
                ran = QThread::currentThread();
                return 42;
            },
            [&](int v) {
                reported = QThread::currentThread();
                got = v;
            });
        QTRY_COMPARE(got, 42);
        QVERIFY(ran != QThread::currentThread());
        QCOMPARE(reported, QThread::currentThread());
    }
};

QTEST_MAIN(TestMainWindow)
#include "test_mainwindow.moc"
