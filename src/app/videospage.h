#pragma once

// The Videos page (decision 0005; was crates/app/src/videos_page.rs): the
// videos in the catalog (`library::videos`), newest first, and the one
// picked: its title, status (planned, in Resolve, published), YouTube link
// and date, the Resolve project it was built as, and its clips and cards in
// order, each clip with a caption and, when it's a timed run, a Timer switch
// (its overlay goes over the timed part). Build in Resolve hands it to the
// jobs drawer (`Shared::buildVideo`).
//
// Clips are added from the Library (Organise → Add to video…), a kind makes
// a whole video from a run, course, tag, collection, ride or feature (New
// video…), or the timeline open in Resolve is linked (Link open timeline).
// Read back records what the final timeline uses; setting a video to
// Published reads it back if it was built, then offers to remove the local
// copies of its clips that no unfinished video needs (Remove local copies…
// does the same any time).
//
// The sidebar switches between Videos and Projects: Resolve's projects,
// newest first, read from its database (`resolveprojects::rows`, on a
// runner of its own): a project with one timeline is one row, one with more
// opens to its timelines (a timeline that's a video shows the video), and
// picking a project shows all its timelines, each to open or make a video
// of. Open in Resolve copies what the timeline uses from the NAS first
// (asking when there's something to copy); Bring back footage… does that
// for the project open in Resolve and points Resolve at the copies.

#include "app/librarystate.h"
#include "app/page.h"
#include "app/resolvebridge.h"
#include "app/resolveprojects.h"
#include "app/runner.h"
#include "app/videosstate.h"
#include "library/store.h"
#include "library/videos.h"

#include <QHash>
#include <QSet>
#include <QWidget>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <vector>

class KActionMenu;
class QAction;
class QTabBar;
class QLabel;
class QLineEdit;
class QTreeWidget;
class QPushButton;
class QScrollArea;
class QStackedWidget;
class QToolButton;

namespace ghostrun::app {

class Shared;

class VideosPage : public QWidget, public Page {
    Q_OBJECT

public:
    [[nodiscard]] QList<QAction *> toolbarActions() const override;
    [[nodiscard]] bool canReload() const override;
    void reloadPage() override;
    bool findInPage() override;

    explicit VideosPage(Shared *shared, QWidget *parent = nullptr);
    ~VideosPage() override;
    VideosPage(const VideosPage &) = delete;
    VideosPage &operator=(const VideosPage &) = delete;
    VideosPage(VideosPage &&) = delete;
    VideosPage &operator=(VideosPage &&) = delete;

    /// Reads the videos, clips and runs again, and shows them.
    void reload();
    /// The list's rows: each video's title and the line under it.
    [[nodiscard]] QStringList listed() const;
    [[nodiscard]] std::optional<std::int64_t> selected() const { return m_selected; }
    /// Shows this video.
    void select(std::int64_t id);
    /// Narrows the list to what matches.
    void setSearch(const QString &text);
    /// Lists Resolve's projects (else the videos).
    void showProjects(bool on);
    [[nodiscard]] bool projectsView() const { return m_projectsView; }
    /// Resolve's projects are being read.
    [[nodiscard]] bool reading() const { return m_reading; }
    /// Takes in what reading Resolve's projects gave, and shows them.
    void resolveRead(Result<std::optional<resolveprojects::Loaded>> read);
    /// Shows a Resolve timeline (its video, if it's one), or with an empty
    /// timeline the whole project.
    void pick(const QString &project, const QString &timeline);
    /// The Resolve timeline or project shown, if one is.
    [[nodiscard]] const std::optional<std::pair<QString, QString>> &picked() const { return m_picked; }
    /// Make it a video: links a Resolve timeline as a video and shows it.
    void makeVideoOf(const QString &project, const QString &timeline);

    /// Edits to the video shown, saved at once.
    void setTitle(const QString &title);
    void setStatus(library::videos::Status status);
    void setLink(const QString &link);
    /// Sets the date it was published (YYYY-MM-DD; empty clears it).
    void setPublished(const QString &date);
    void moveItem(std::size_t index, int by);
    void removeItem(std::size_t index);
    void setCaption(std::size_t index, const QString &caption);
    void setTimer(std::size_t index, bool on);
    void setCard(std::size_t index, const library::videos::Card &card);
    /// Makes a video: of the clips picked later in the Library with no kind,
    /// else kind `kindId` made of `input`; named `title` (the kind's own
    /// title when empty). Its id, or why not (said in the footer too).
    Result<std::int64_t> make(
        const QString &title, const std::optional<QString> &kindId, const QString &input);
    /// Deletes the video shown (Delete video… asks first).
    void deleteShown();

    /// The words showing: the footer, the In Resolve line, each item's
    /// title and line.
    [[nodiscard]] QString status() const;
    [[nodiscard]] QString resolveLine() const;
    [[nodiscard]] QStringList items() const;

private:
    struct Reply;

    void build();
    void fillList();
    void fillVideos();
    void fillProjects();
    [[nodiscard]] std::vector<const resolveprojects::Row *> projectRows(const QString &project) const;
    [[nodiscard]] const resolveprojects::Row *rowOf(std::int64_t video) const;
    /// A timeline row's title and line: its video's if it's one.
    [[nodiscard]] std::pair<QString, QString> timelineText(const resolveprojects::Row &r) const;
    void showDetail();
    void showTimeline(const resolveprojects::Row &r);
    void showProject(const QString &project);
    QWidget *itemRow(const library::videos::Video &video, std::size_t index, QWidget *parent);
    void save(const std::function<void(library::videos::Video &)> &edit);
    void saveItems(const std::function<void(std::vector<library::videos::Item> &)> &edit);
    [[nodiscard]] const library::videos::Video *shown() const;
    [[nodiscard]] library::videos::Video *shownForEdit();
    void newVideoDialog();
    void editCard(std::size_t index, const library::videos::Card &card);
    void editCaption(std::size_t index, const QString &current);
    void askDelete();
    void withBridge(const QString &doing, std::function<Reply(const resolve::Bridge &)> work);
    /// Runs `work` on the bridge as the page's task `task` (`stop` stops it);
    /// its progress shows in the footer and the jobs drawer.
    void withBridge(const QString &doing, const QString &task, std::function<void()> stop,
        std::function<Reply(const resolve::Bridge &, const videospage::Progress &)> work);
    void handle(const Reply &reply);
    void readBack(std::int64_t id, bool thenFree);
    void published();
    void offerToFree(std::vector<library::Clip> clips, const QString &note);
    void linkOpenTimeline();
    void readResolve();
    void hydrateAndOpen(const QString &project, const std::optional<QString> &timeline);
    void bringBackDialog();
    void confirmBringBack(const std::shared_ptr<videospage::Found> &found);
    void startBringBack(const std::shared_ptr<videospage::Found> &found, bool proxies);
    void say(const QString &text, bool error = false);

    Shared *m_shared;
    std::vector<library::videos::Video> m_videos;
    library::videos::Usage m_usage;
    /// Videos whose usage was read from their timeline.
    std::set<std::int64_t> m_readBack;
    /// Kind id → its name.
    QHash<QString, QString> m_kinds;
    /// Clip key → the clip as catalogued.
    QHash<QString, library::Clip> m_clips;
    /// Lower-case clip name (`runKey`) → its counted run.
    QHash<QString, librarypage::RunInfo> m_runs;
    std::optional<std::int64_t> m_selected;
    /// What the search box says, in lower case.
    QString m_search;
    /// A bridge call or removal is running.
    bool m_busy = false;
    /// Set while the list follows the state, so that isn't taken as a click.
    bool m_filling = false;
    /// For the bridge and removing local copies; made when first needed.
    std::unique_ptr<Runner> m_runner;
    /// Resolve's projects, as last read (decision 0008).
    std::optional<resolveprojects::Loaded> m_resolve;
    /// Why Resolve's projects aren't listed, if they aren't.
    QString m_resolveNote;
    bool m_reading = false;
    /// They changed while being read: read them again after.
    bool m_readAgain = false;
    /// The Resolve timeline shown that isn't a video: (project, timeline);
    /// an empty timeline is the whole project.
    std::optional<std::pair<QString, QString>> m_picked;
    bool m_projectsView = false;
    /// Projects opened to their timelines in the sidebar.
    QSet<QString> m_expanded;
    /// Reads Resolve's projects; made when first needed.
    std::unique_ptr<Runner> m_reader;

    QTreeWidget *m_list = nullptr;
    QTabBar *m_tabs = nullptr;
    QLineEdit *m_searchBox = nullptr;
    QAction *m_newVideo = nullptr;
    QLabel *m_note = nullptr;
    QStackedWidget *m_stack = nullptr;
    QScrollArea *m_scroll = nullptr;
    QWidget *m_bar = nullptr;
    KActionMenu *m_resolveMenu = nullptr;
    QLabel *m_resolveLine = nullptr;
    /// The last thing said (also in the window's status bar).
    QString m_status;
    /// The video whose form shows.
    std::optional<std::int64_t> m_detailId;
};

} // namespace ghostrun::app
