#include "app/mainwindow.h"

#include "app/appearance.h"
#include "app/importpage.h"
#include "app/integrationsettings.h"
#include "app/jobsdrawer.h"
#include "app/librarypage.h"
#include "app/settingsdialog.h"
#include "app/shared.h"
#include "app/timepage.h"
#include "app/trackspage.h"
#include "app/updates.h"
#include "app/videospage.h"

#include <KActionCollection>
#include <KMessageWidget>
#include <KStandardActions>
#include <QAction>
#include <QApplication>
#include <QCloseEvent>
#include <QDockWidget>
#include <QFrame>
#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QListWidget>
#include <QPointer>
#include <QSplitter>
#include <QStackedWidget>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>
#include <algorithm>
#include <array>

/// The menus' .rc lives in this static library's resources, which aren't
/// registered until asked for (Q_INIT_RESOURCE can't be used in a namespace).
static void initResources()
{
    Q_INIT_RESOURCE(app);
}

namespace ghostrun::app {

const QStringList MainWindow::Pages {
    QStringLiteral("import"), QStringLiteral("library"), QStringLiteral("videos"), QStringLiteral("runs")};

namespace {

struct PageInfo {
    const char *title;
    const char *icon;
    /// The placeholder until the page is ported (none once it is).
    const char *later;
};

/// Each page's title, icon and placeholder, in `MainWindow::Pages` order.
const PageInfo &info(qsizetype i)
{
    static const std::array<PageInfo, 4> Infos {{
        {QT_TRANSLATE_NOOP("MainWindow", "Inbox"), "folder-download", nullptr},
        {QT_TRANSLATE_NOOP("MainWindow", "Library"), "folder-videos", nullptr},
        {QT_TRANSLATE_NOOP("MainWindow", "Videos"), "media-playback-start", nullptr},
        {QT_TRANSLATE_NOOP("MainWindow", "Tracks"), "chronometer", nullptr},
    }};
    return Infos.at(static_cast<std::size_t>(i));
}

} // namespace

MainWindow::MainWindow(QWidget *parent)
    : KXmlGuiWindow(parent)
    , m_shared(new Shared(this))
{
    initResources();
    applyColours(m_shared->settings().appearance);
    applyText(*m_shared);

    m_stack = new QStackedWidget(this);
    for (qsizetype i = 0; i < Pages.size(); ++i) {
        // Pages not ported yet say when they arrive; the others replace theirs.
        auto *placeholder = new QLabel(info(i).later != nullptr ? tr(info(i).later) : QString(), m_stack);
        placeholder->setAlignment(Qt::AlignCenter);
        placeholder->setWordWrap(true);
        dim(placeholder);
        m_stack->addWidget(placeholder);
    }
    auto *content = new QWidget(this);
    auto *contentLayout = new QVBoxLayout(content);
    contentLayout->setContentsMargins(0, 0, 0, 0);
    contentLayout->setSpacing(0);
    if (const auto &error = m_shared->loadError()) {
        auto *message = new KMessageWidget(*error, content);
        message->setMessageType(KMessageWidget::Error);
        message->setWordWrap(true);
        contentLayout->addWidget(message);
    }
    m_updates = new Updates(m_shared, this);
    contentLayout->addWidget(updateBanner(m_updates, content));
    contentLayout->addWidget(m_stack, 1);

    auto *split = new QSplitter(Qt::Horizontal, this);
    split->addWidget(sidebar());
    split->addWidget(content);
    split->setStretchFactor(1, 1);
    split->setCollapsible(0, false);
    split->setCollapsible(1, false);
    setCentralWidget(split);

    m_inbox = new ImportPage(m_shared, this);
    connect(m_inbox, &ImportPage::wantSettings, this, [this] { openSettings(); });
    setPage(QStringLiteral("import"), m_inbox);

    // The Time page opens over the Library, with a back button to return.
    m_libraryNav = new QStackedWidget(this);
    m_library = new LibraryPage(m_shared, m_libraryNav);
    m_time = new TimePage(m_shared, m_libraryNav);
    m_libraryNav->addWidget(m_library);
    m_libraryNav->addWidget(m_time);
    connect(m_time, &TimePage::back, this, [this] { m_libraryNav->setCurrentWidget(m_library); });
    setPage(QStringLiteral("library"), m_libraryNav);
    setLibraryViews(m_library->views());

    m_videos = new VideosPage(m_shared, this);
    setPage(QStringLiteral("videos"), m_videos);

    m_tracks = new TracksPage(m_shared, this);
    setPage(QStringLiteral("runs"), m_tracks);

    m_drawer = new JobsDrawer(m_shared, this);
    m_drawer->setMinimumWidth(360);
    m_dock = new QDockWidget(tr("Jobs"), this);
    m_dock->setObjectName(QStringLiteral("jobs"));
    m_dock->setWidget(m_drawer);
    m_dock->setFeatures(QDockWidget::DockWidgetClosable | QDockWidget::DockWidgetMovable);
    m_dock->setAllowedAreas(Qt::RightDockWidgetArea | Qt::LeftDockWidgetArea);
    addDockWidget(Qt::RightDockWidgetArea, m_dock);
    m_dock->hide();
    connect(m_dock, &QDockWidget::visibilityChanged, this,
        [this](bool) { m_jobsButton->setChecked(jobsShown()); });
    connect(m_drawer, &JobsDrawer::wantSettings, this, [this] { openSettings(); });
    connect(m_drawer, &JobsDrawer::activityChanged, this, [this](const QString &text) {
        m_activity->setText(text);
        m_activity->setVisible(!text.isEmpty());
    });

    // A clip picked to be timed opens over the Library, a video shown the
    // Videos page; runs or videos sent to render or to Resolve open the drawer.
    connect(m_shared, &Shared::changed, this, [this](Change change) {
        switch (change) {
        case Change::TimeClip:
            selectPage(QStringLiteral("library"));
            m_libraryNav->setCurrentWidget(m_time);
            break;
        case Change::ShowLibrary:
            selectPage(QStringLiteral("library"));
            m_libraryNav->setCurrentWidget(m_library);
            break;
        case Change::ShowVideo:
            selectPage(QStringLiteral("videos"));
            break;
        case Change::Render:
        case Change::Resolve:
        case Change::BuildVideo:
            showJobs(true);
            break;
        default:
            break;
        }
    });

    setupActions();
    // Our own size from settings.toml, as the Rust app keeps it: not KXmlGui's.
    setupGUI(Keys | Create, QStringLiteral(":/kxmlgui5/" GHOST_RUN_APP_NAME "/" GHOST_RUN_APP_NAME "ui.rc"));
    setAutoSaveSettings(QStringLiteral("MainWindow"), false);
    if (const auto &size = m_shared->settings().window) {
        resize(std::max(size->width, 640), std::max(size->height, 480));
        if (size->maximized) {
            setWindowState(windowState() | Qt::WindowMaximized);
        }
    } else {
        resize(1200, 800);
    }

    // GHOST_RUN_PAGE=runs (etc.) opens on that page, `jobs` on the Library
    // with the drawer open, `settings` with the Settings dialog: for
    // screenshots and testing. Otherwise the Library.
    const QString start = qEnvironmentVariable("GHOST_RUN_PAGE");
    if (!selectPage(start)) {
        selectPage(QStringLiteral("library"));
    }
    m_updates->start();
    keepCatalogCopy(this);
    if (start == QLatin1String("jobs")) {
        showJobs(true);
    }
    if (start == QLatin1String("settings")) {
        QTimer::singleShot(0, this, &MainWindow::openSettings);
    }
    // GHOST_RUN_CLIP=<path> opens that clip to time: for screenshots.
    if (const QString clip = qEnvironmentVariable("GHOST_RUN_CLIP"); !clip.isEmpty()) {
        QTimer::singleShot(0, this, [this, clip] { m_shared->timeClip(clip); });
    }
}

MainWindow::~MainWindow()
{
    // The dock and drawer outlive this part of the window as it's taken
    // down, and hiding them then would call back into it.
    disconnect(m_dock, nullptr, this, nullptr);
    disconnect(m_drawer, nullptr, this, nullptr);
}

QWidget *MainWindow::sidebar()
{
    auto *side = new QWidget(this);
    side->setMinimumWidth(180);
    side->setMaximumWidth(300);
    auto *layout = new QVBoxLayout(side);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    m_pages = new QListWidget(side);
    m_pages->setObjectName(QStringLiteral("pages"));
    m_pages->setAccessibleName(tr("Pages"));
    m_pages->setFrameShape(QFrame::NoFrame);
    m_pages->setSizeAdjustPolicy(QAbstractScrollArea::AdjustToContents);
    m_pages->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    for (qsizetype i = 0; i < Pages.size(); ++i) {
        auto *item = new QListWidgetItem(
            QIcon::fromTheme(QString::fromLatin1(info(i).icon)), tr(info(i).title), m_pages);
        item->setData(Qt::UserRole, Pages[i]);
    }
    // As tall as its rows: the Library's views go under it.
    m_pages->setFixedHeight(
        (m_pages->sizeHintForRow(0) * static_cast<int>(Pages.size())) + (2 * m_pages->frameWidth()));
    layout->addWidget(m_pages);
    connect(m_pages, &QListWidget::currentRowChanged, this, [this](int row) {
        if (row < 0) {
            return;
        }
        m_stack->setCurrentIndex(row);
        m_views->setVisible(Pages.value(row) == QLatin1String("library") && m_viewsSlot != nullptr);
        setWindowTitle(m_pages->item(row)->text());
    });

    // The Library's views, under a line, while the Library is shown.
    m_views = new QWidget(side);
    auto *views = new QVBoxLayout(m_views);
    views->setContentsMargins(0, 0, 0, 0);
    auto *line = new QFrame(m_views);
    line->setFrameShape(QFrame::HLine);
    line->setFrameShadow(QFrame::Sunken);
    views->addWidget(line);
    m_views->hide();
    layout->addWidget(m_views, 1);
    layout->addStretch(0);

    // The Jobs row at the foot: the drawer, and a summary of what's running.
    auto *footLine = new QFrame(side);
    footLine->setFrameShape(QFrame::HLine);
    footLine->setFrameShadow(QFrame::Sunken);
    layout->addWidget(footLine);
    auto *foot = new QHBoxLayout;
    m_jobsButton = new QToolButton(side);
    m_jobsButton->setIcon(QIcon::fromTheme(QStringLiteral("document-export")));
    m_jobsButton->setText(tr("Jobs"));
    m_jobsButton->setToolTip(tr("Overlay renders and sends to Resolve, and the Library's and Videos' work"));
    m_jobsButton->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    m_jobsButton->setAutoRaise(true);
    m_jobsButton->setCheckable(true);
    connect(m_jobsButton, &QToolButton::clicked, this, [this](bool on) { showJobs(on); });
    foot->addWidget(m_jobsButton);
    m_activity = new QLabel(side);
    m_activity->setAccessibleName(tr("Running"));
    m_activity->setTextFormat(Qt::PlainText);
    m_activity->hide();
    dim(m_activity);
    foot->addWidget(m_activity, 1);
    layout->addLayout(foot);
    return side;
}

void MainWindow::setupActions()
{
    KActionCollection *actions = actionCollection();
    for (qsizetype i = 0; i < Pages.size(); ++i) {
        const QString &name = Pages[i];
        auto *go = actions->addAction(QStringLiteral("go_%1").arg(name));
        go->setText(tr(info(i).title));
        go->setIcon(QIcon::fromTheme(QString::fromLatin1(info(i).icon)));
        KActionCollection::setDefaultShortcut(
            go, QKeySequence(Qt::CTRL | static_cast<Qt::Key>(Qt::Key_1 + i)));
        connect(go, &QAction::triggered, this, [this, name] { selectPage(name); });
    }
    QAction *jobs = m_dock->toggleViewAction();
    jobs->setText(tr("Show Jobs"));
    jobs->setIcon(QIcon::fromTheme(QStringLiteral("document-export")));
    actions->addAction(QStringLiteral("show_jobs"), jobs);
    KActionCollection::setDefaultShortcut(jobs, QKeySequence(Qt::CTRL | Qt::Key_J));

    QAction *preferences = KStandardActions::preferences(this, &MainWindow::openSettings, actions);
    KActionCollection::setDefaultShortcuts(preferences,
        {QKeySequence(Qt::CTRL | Qt::Key_Comma), QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_Comma)});
    KStandardActions::close(this, &MainWindow::close, actions);
    KStandardActions::quit(qApp, &QApplication::closeAllWindows, actions);
}

bool MainWindow::selectPage(const QString &name)
{
    const qsizetype i = Pages.indexOf(name);
    if (i < 0) {
        return false;
    }
    m_pages->setCurrentRow(static_cast<int>(i));
    return true;
}

QString MainWindow::currentPage() const
{
    return Pages.value(m_pages->currentRow());
}

void MainWindow::setPage(const QString &name, QWidget *widget)
{
    const qsizetype i = Pages.indexOf(name);
    if (i < 0) {
        return;
    }
    QWidget *old = m_stack->widget(static_cast<int>(i));
    m_stack->insertWidget(static_cast<int>(i), widget);
    m_stack->removeWidget(old);
    old->deleteLater();
    m_stack->setCurrentIndex(m_pages->currentRow());
}

void MainWindow::setLibraryViews(QWidget *views)
{
    if (m_viewsSlot != nullptr) {
        m_viewsSlot->deleteLater();
    }
    m_viewsSlot = views;
    views->setParent(m_views);
    m_views->layout()->addWidget(views);
    m_views->setVisible(currentPage() == QLatin1String("library"));
}

void MainWindow::showJobs(bool show)
{
    m_dock->setVisible(show);
    m_jobsButton->setChecked(show);
}

bool MainWindow::jobsShown() const
{
    return m_dock->isVisibleTo(this);
}

QString MainWindow::activity() const
{
    return m_drawer->activity();
}

void MainWindow::openSettings()
{
    if (!m_settings.isNull()) {
        m_settings->raise();
        m_settings->activateWindow();
        return;
    }
    auto *dialog = new SettingsDialog(m_shared, m_updates, this);
    m_settings = dialog;
    dialog->show();
}

void MainWindow::closeEvent(QCloseEvent *event)
{
    const QRect normal = isMaximized() ? normalGeometry() : geometry();
    const library::WindowSize size {normal.width(), normal.height(), isMaximized()};
    if (m_shared->settings().window != size) {
        m_shared->remember([&](library::AppSettings &s) { s.window = size; });
    }
    KXmlGuiWindow::closeEvent(event);
}

} // namespace ghostrun::app
