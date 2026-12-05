#pragma once

// The jobs drawer (was the GTK app's `output_page` drawer): docked over the
// window's right edge, opened from the sidebar's Jobs row or Ctrl+J. It
// lists the pages' tasks (the Library's copies, proxies, previews and marker
// placing, the Videos page bringing footage back), each with its progress
// and Stop, then the overlay render queue (renderqueue.h): runs sent from
// the Library or Tracks, or every run whose overlay is missing or out of
// date, rendered one at a time, then DaVinci Resolve: Check, Add to open
// timeline and New project… for the rendered runs. Runs sent to Resolve
// from a page reuse overlays already rendered for their current markers,
// render the rest first, then go together (resolvesend.h); a video's Build
// in Resolve renders its timers the same way, then builds it.

#include "app/renderqueue.h"
#include "app/resolvesend.h"
#include "app/shared.h"

#include <QString>
#include <QWidget>
#include <atomic>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

class QLabel;
class QProgressBar;
class QPushButton;
class QVBoxLayout;

namespace ghostrun::app {

class Runner;

/// What waits for renders before going to Resolve.
struct PendingSend {
    enum class Kind : std::uint8_t { Timeline, NewProject, Video };
    Kind kind = Kind::Timeline;
    /// NewProject: its name.
    QString name;
    /// Video: its id.
    std::int64_t video = 0;
};

/// The sidebar's summary: the pages' running tasks (one by its title, more
/// as "N running"), then the renders' own summary, joined by " · ".
QString combinedActivity(const std::vector<Task> &tasks, const QString &renders);

class JobsDrawer : public QWidget {
    Q_OBJECT

public:
    explicit JobsDrawer(Shared *shared, QWidget *parent = nullptr);
    ~JobsDrawer() override;
    JobsDrawer(const JobsDrawer &) = delete;
    JobsDrawer &operator=(const JobsDrawer &) = delete;
    JobsDrawer(JobsDrawer &&) = delete;
    JobsDrawer &operator=(JobsDrawer &&) = delete;

    /// The short summary for the status bar ("" when idle).
    [[nodiscard]] QString activity() const;
    /// Whether overlays are rendering now.
    [[nodiscard]] bool busy() const { return m_running; }

    /// The overlays queued, rendering or rendered.
    [[nodiscard]] const std::vector<renders::Item> &renderItems() const { return m_items; }
    /// The render queue's footer.
    [[nodiscard]] QString renderStatus() const;
    /// Queues every counted run whose overlay is missing or out of date.
    void addUnrendered();
    /// Renders what's waiting.
    void startRenders();
    /// Stops the render running; the rest wait.
    void stopRenders();
    /// Takes finished renders off the list.
    void clearRenders();
    /// What the Resolve section says.
    [[nodiscard]] QString resolveStatus() const;
    /// Asks Resolve what's open.
    void checkResolve();

signals:
    void activityChanged(const QString &text);
    /// "Change…": the window opens Settings.
    void wantSettings();

private:
    struct Row {
        QString key;
        TaskState state;
        QWidget *widget;
        QLabel *detail;
        QProgressBar *bar;
    };

    void showTasks();
    Row taskRow(const Task &t);
    QWidget *buildRenders(QWidget *parent);
    void queueRuns(const QStringList &ids);
    /// Starts the next waiting render, if rendering and none is running.
    void next();
    void rendered(const QString &runId, Result<library::Rendered> result);
    void progressed(const QString &runId, double fraction);
    void showRenders();
    QWidget *renderRow(const renders::Item &item);
    void showFolder();
    void say(const QString &text);
    QWidget *buildResolve(QWidget *parent);
    /// Rendered runs on the list.
    [[nodiscard]] std::vector<resolve::Finished> finished(const QStringList &only = {}) const;
    /// Sends `ids` once their overlays are ready (rendering the rest first).
    void begin(const PendingSend &send, const QStringList &ids);
    /// Sends what's waiting for renders once none of its runs is left to render.
    void settle();
    void buildVideo(std::int64_t id);
    /// Makes a project of `items` in the order ridden.
    void makeProject(const QString &name, std::vector<resolve::Finished> items);
    /// Asks for a new project's name; `create` gets it.
    void askProjectName(std::size_t runs, const std::function<void(QString)> &create);
    /// Runs `work` with the bridge off the UI thread; its answer goes in the Resolve section.
    void withBridge(const QString &doing, std::function<Result<QString>(const resolve::Bridge &)> work,
        const QString &failedPrefix = {}, bool videos = false);
    void resolveSays(const QString &text, bool bad);

    Shared *m_shared;
    QWidget *m_tasksSection;
    QVBoxLayout *m_tasksList;
    QLabel *m_idle;
    std::vector<Row> m_rows;

    std::vector<renders::Item> m_items;
    /// Rendering through the queue (Stop pauses it).
    bool m_running = false;
    std::shared_ptr<std::atomic<bool>> m_cancel;
    std::unique_ptr<Runner> m_runner;
    QLabel *m_folder = nullptr;
    QPushButton *m_add = nullptr;
    QPushButton *m_clear = nullptr;
    QPushButton *m_stop = nullptr;
    QPushButton *m_start = nullptr;
    QLabel *m_empty = nullptr;
    QVBoxLayout *m_renderList = nullptr;
    std::vector<QWidget *> m_renderRows;
    QLabel *m_renderStatus = nullptr;

    std::optional<std::pair<PendingSend, QStringList>> m_pending;
    std::unique_ptr<Runner> m_bridgeRunner;
    QLabel *m_resolveStatus = nullptr;
    QWidget *m_resolveButtons = nullptr;
    QPushButton *m_addToResolve = nullptr;
    QPushButton *m_newProject = nullptr;
};

} // namespace ghostrun::app
