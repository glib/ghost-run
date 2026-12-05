#pragma once

// What the pages share (was crates/app/src/shared.rs): the app's settings,
// news of changes to them or to the run database so each page can bring
// itself up to date, what one page hands another (a clip to time, runs to
// render…), and the pages' tasks the jobs drawer lists.

#include "base/error.h"
#include "library/settings.h"

#include <QObject>
#include <QString>
#include <QStringList>
#include <cstdint>
#include <functional>
#include <optional>
#include <utility>
#include <vector>

namespace ghostrun::app {

/// Where a page's task is.
enum class TaskState : std::uint8_t { Running, Done, Failed };

/// Work a page runs on its own worker (copying clips down, making proxies
/// or previews…), as the jobs drawer lists it. One per page at a time,
/// keyed by the page.
struct Task {
    QString key;
    QString title;
    /// What it's doing now, or how it ended.
    QString detail;
    std::optional<double> fraction;
    TaskState state = TaskState::Running;
    /// What the drawer's Stop does, if it can stop.
    std::function<void()> stop;

    [[nodiscard]] bool canStop() const { return state == TaskState::Running && stop != nullptr; }
};

/// Where runs sent to Resolve go.
enum class ResolveTarget : std::uint8_t {
    /// Each overlay above its clip on the open timeline.
    Timeline,
    /// A new project with the runs back to back.
    NewProject,
};

class Shared : public QObject {
    Q_OBJECT

public:
    enum class Change : std::uint8_t {
        /// The settings changed (and were saved).
        Settings,
        /// A page wrote the run database.
        Runs,
        /// A clip was picked to be timed (`timeClip`).
        TimeClip,
        /// Runs were picked to render (`renderRuns`).
        Render,
        /// Runs were picked to go into Resolve (`sendToResolve`).
        Resolve,
        /// Show the Library page (after an import).
        ShowLibrary,
        /// An import finished (`imported`): the Library rescans and places
        /// markers in the new clips.
        Imported,
        /// A video was added, changed or built (`videosChanged`).
        Videos,
        /// A video was picked to build in Resolve (`buildVideo`).
        BuildVideo,
        /// Show the Videos page on a video (`showVideo`).
        ShowVideo,
        /// Strava was synced or disconnected.
        Strava,
        /// The catalog was shared or stopped being shared: every page
        /// reloads from the catalog now in use.
        Catalog,
        /// An update was found, installed or failed.
        Update,
        /// A page's task started, moved on or ended (`taskStart`): the jobs
        /// drawer shows them.
        Tasks,
    };
    Q_ENUM(Change)

    /// Loads the settings (the defaults, and `loadError`, if they can't be read).
    explicit Shared(QObject *parent = nullptr);

    [[nodiscard]] const library::AppSettings &settings() const { return m_settings; }
    /// Why the settings couldn't be read at start, if they couldn't.
    [[nodiscard]] const std::optional<QString> &loadError() const { return m_loadError; }

    /// Changes the settings, saves them and tells every page.
    Result<void> update(const std::function<void(library::AppSettings &)> &change);
    /// Changes and saves the settings without telling the pages: for what
    /// only the window cares about (its size). A failed save is ignored.
    void remember(const std::function<void(library::AppSettings &)> &change);

    /// Opens `clip` on the Time page.
    void timeClip(const QString &clip);
    /// The clip picked to be timed, once.
    std::optional<QString> takeClipToTime();
    /// Queues these runs' overlays in the jobs drawer.
    void renderRuns(const QStringList &runIds);
    /// The runs picked to render, once.
    QStringList takeRunsToRender();
    /// Sends these runs to Resolve (through the jobs drawer, which renders
    /// any overlay that's missing or out of date first).
    void sendToResolve(ResolveTarget target, const QStringList &runIds);
    /// The runs picked to go into Resolve, once.
    std::optional<std::pair<ResolveTarget, QStringList>> takeRunsForResolve();
    /// Tells the pages a video changed in the catalog.
    void videosChanged();
    /// Builds this video in Resolve (in the jobs drawer).
    void buildVideo(std::int64_t id);
    std::optional<std::int64_t> takeVideoToBuild();
    /// Opens the Videos page on this video.
    void showVideo(std::int64_t id);
    std::optional<std::int64_t> takeVideoToShow();
    /// Tells the Library these originals were just imported to the NAS.
    void imported(const QStringList &originals);
    QStringList takeImported();

    /// Starts (or restarts) page `key`'s task; `stop`, if given, is what the
    /// drawer's Stop does.
    void taskStart(const QString &key, const QString &title, std::function<void()> stop = {});
    /// What page `key`'s running task is doing now.
    void taskProgress(const QString &key, const QString &detail, std::optional<double> fraction);
    /// Ends page `key`'s running task, saying how.
    void taskFinish(const QString &key, bool ok, const QString &detail);
    /// Takes page `key`'s task off the list.
    void taskRemove(const QString &key);
    /// Takes every finished task off the list.
    void tasksClearDone();
    /// Stops page `key`'s task, if it can be.
    void taskStop(const QString &key);
    /// The pages' tasks now, oldest first.
    [[nodiscard]] const std::vector<Task> &tasks() const { return m_tasks; }

    void notify(Change change);

    /// How a page's message reads.
    enum class Tone : std::uint8_t {
        /// What happened: the status bar, for a while.
        Info,
        /// Something went wrong: a message over the pages until closed.
        Error,
    };
    Q_ENUM(Tone)
    /// Says `text` from a page, in the window's status bar or (an error)
    /// over the pages.
    void say(const QString &text, Tone tone = Tone::Info);

signals:
    void changed(ghostrun::app::Shared::Change change);
    void said(const QString &text, ghostrun::app::Shared::Tone tone);

private:
    Task *running(const QString &key);

    library::AppSettings m_settings;
    std::optional<QString> m_loadError;
    std::optional<QString> m_toTime;
    QStringList m_toRender;
    std::optional<std::pair<ResolveTarget, QStringList>> m_toResolve;
    QStringList m_imported;
    std::optional<std::int64_t> m_toBuild;
    std::optional<std::int64_t> m_toShow;
    std::vector<Task> m_tasks;
};

using Change = Shared::Change;

} // namespace ghostrun::app
