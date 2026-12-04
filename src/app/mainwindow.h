#pragma once

// The window's frame (was crates/app/src/shell.rs, decision 0005's
// workspaces): a sidebar listing the pages (Inbox, Library, Videos,
// Tracks), the page shown, the Library's views under the pages while it's
// shown, and the jobs drawer over the right edge, toggled from the
// sidebar's Jobs row. Menus and shortcuts are KXmlGui's, so they can be
// changed in Settings → Configure Keyboard Shortcuts. The pages arrive in
// steps 10–15 of decision 0010; until then each is a placeholder.

#include <KXmlGuiWindow>
#include <QPointer>
#include <QString>
#include <QStringList>

class QDockWidget;
class QLabel;
class QListWidget;
class QStackedWidget;
class QToolButton;

namespace ghostrun::app {

class ImportPage;
class TracksPage;
class VideosPage;
class JobsDrawer;
class LibraryPage;
class TimePage;
class Shared;
class Updates;

class MainWindow : public KXmlGuiWindow {
    Q_OBJECT

public:
    /// The pages, in sidebar order (Ctrl+1…): the names `GHOST_RUN_PAGE` takes.
    static const QStringList Pages;

    explicit MainWindow(QWidget *parent = nullptr);
    ~MainWindow() override;
    MainWindow(const MainWindow &) = delete;
    MainWindow &operator=(const MainWindow &) = delete;
    MainWindow(MainWindow &&) = delete;
    MainWindow &operator=(MainWindow &&) = delete;

    [[nodiscard]] Shared *shared() const { return m_shared; }
    /// Shows the page called `name`; false if there is none.
    bool selectPage(const QString &name);
    /// The page shown now.
    [[nodiscard]] QString currentPage() const;
    /// Puts `widget` in place of page `name`'s placeholder.
    void setPage(const QString &name, QWidget *widget);
    /// The Library's views (all clips, collections, courses…), shown in the
    /// sidebar under the pages while the Library is.
    void setLibraryViews(QWidget *views);
    /// Shows or hides the jobs drawer.
    void showJobs(bool show);
    [[nodiscard]] bool jobsShown() const;
    /// The sidebar's summary of what's running.
    [[nodiscard]] QString activity() const;
    /// Opens the Settings dialog (one at a time).
    void openSettings();

protected:
    void closeEvent(QCloseEvent *event) override;

private:
    QWidget *sidebar();
    void setupActions();

    Shared *m_shared;
    QListWidget *m_pages = nullptr;
    QWidget *m_views = nullptr;
    QWidget *m_viewsSlot = nullptr;
    ImportPage *m_inbox = nullptr;
    TracksPage *m_tracks = nullptr;
    VideosPage *m_videos = nullptr;
    Updates *m_updates = nullptr;
    LibraryPage *m_library = nullptr;
    TimePage *m_time = nullptr;
    /// The Library, with the Time page over it while a clip is timed.
    QStackedWidget *m_libraryNav = nullptr;
    QStackedWidget *m_stack = nullptr;
    QToolButton *m_jobsButton = nullptr;
    QLabel *m_activity = nullptr;
    QDockWidget *m_dock = nullptr;
    JobsDrawer *m_drawer = nullptr;
    /// Clears itself when the dialog closes.
    QPointer<QWidget> m_settings;
};

} // namespace ghostrun::app
