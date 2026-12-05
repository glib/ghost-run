#pragma once

// The Tracks page (`runs` in the sidebar's names; was
// crates/app/src/runs_page.rs and tracks_view.rs): the courses ridden most
// lately first (`timer::tracks`), and for the one picked its personal best,
// latest run, target and trend (trackchart.h), where time is lost lately and
// its Strava segment, over its leaderboard from the run database with best
// and optimal laps and sector times. Ticked runs can be moved to another
// course, ignored or counted again, deleted, rendered or sent to Resolve.
// Courses are added and renamed in the Library's Courses panel. Edits go
// through `dialogs::edit`, which backs the file up first and won't write over
// changes made elsewhere.

#include "app/page.h"
#include "base/error.h"
#include "timer/board.h"
#include "timer/database.h"
#include "timer/tracks.h"

#include <QHash>
#include <QSet>
#include <QWidget>
#include <functional>
#include <optional>

class KActionMenu;
class KMessageWidget;
class QLabel;
class QListWidget;
class QPushButton;
class QTableWidget;
class QToolButton;

namespace ghostrun::app {

class Shared;

namespace trackchart {
class Widget;
}

class TracksPage : public QWidget, public Page {
    Q_OBJECT

public:
    [[nodiscard]] QList<QAction *> toolbarActions() const override;
    [[nodiscard]] bool canReload() const override;
    void reloadPage() override;
    bool findInPage() override;

    explicit TracksPage(Shared *shared, QWidget *parent = nullptr);

    /// Reads the run database (and targets and Strava segments) again.
    void reload();
    /// The courses in the list, ridden most lately first.
    [[nodiscard]] QStringList courses() const;
    /// The course shown.
    [[nodiscard]] const std::optional<QString> &course() const { return m_course; }
    /// Shows this course.
    void pick(const QString &courseId);
    /// Ticks or unticks a run on the board.
    void tick(const QString &runId, bool on);
    /// The ticked runs, sorted.
    [[nodiscard]] QStringList ticked() const;
    /// Leaves the ticked runs out of best and optimal laps.
    void ignoreTicked();
    /// Counts the ticked runs again.
    void countTicked();
    /// Deletes the ticked runs (Delete… asks first).
    void deleteTicked();
    /// Sets the course's target from what was typed (empty clears it).
    void setTarget(const QString &text);

    /// The words showing: the footer, the board's summary, the stats.
    [[nodiscard]] QString status() const;
    [[nodiscard]] QString summary() const;
    [[nodiscard]] QString pb() const;
    [[nodiscard]] QString latest() const;
    [[nodiscard]] QString target() const;
    [[nodiscard]] QString gaps() const;
    [[nodiscard]] QString segment() const;
    /// The board's rows and their text.
    [[nodiscard]] int rows() const;
    [[nodiscard]] QString cell(int row, int column) const;

private:
    void build();
    void refresh();
    void fillBoard(const timer::CourseBoard &board);
    void refreshActions();
    void editTicked(const QString &done, const std::function<Result<void>(timer::TimerDatabase &)> &change);
    void askDelete();
    void askTarget();
    void moveTicked();
    void say(const QString &text, bool error = false);

    Shared *m_shared;
    std::optional<timer::TimerDatabase> m_db;
    std::optional<QString> m_course;
    QSet<QString> m_ticked;
    /// Course id → its Strava segment's line, when its runs match one.
    QHash<QString, QString> m_segments;
    /// Set while the list and board follow the state, so that isn't taken as a click.
    bool m_filling = false;

    KMessageWidget *m_banner = nullptr;
    QWidget *m_body = nullptr;
    QListWidget *m_list = nullptr;
    QLabel *m_summary = nullptr;
    QLabel *m_segment = nullptr;
    QLabel *m_pb = nullptr;
    QLabel *m_latest = nullptr;
    QLabel *m_target = nullptr;
    QAction *m_targetAction = nullptr;
    QAction *m_separator = nullptr;
    QAction *m_moveTo = nullptr;
    QAction *m_ignore = nullptr;
    QAction *m_include = nullptr;
    QAction *m_render = nullptr;
    KActionMenu *m_toResolve = nullptr;
    QAction *m_remove = nullptr;
    trackchart::Widget *m_chart = nullptr;
    QLabel *m_legend = nullptr;
    QLabel *m_gaps = nullptr;
    QLabel *m_selected = nullptr;
    QTableWidget *m_board = nullptr;
    QString m_status;
};

} // namespace ghostrun::app
