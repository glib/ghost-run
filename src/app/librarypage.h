#pragma once

// The Library page (was crates/app/src/library_page.rs): every clip in the
// footage folders, when it was recorded, whether it has a proxy, and which
// stored run (if any) it is: its course, lap and place. The panel in the
// window's sidebar (`views()`) filters the table: views (not timed yet, not
// on the NAS, drafts, picks…), collections, features, tags, courses and
// rides. Clicking, Ctrl/Shift-clicking, dragging or Ctrl+A in the table
// ticks clips; the bar over the table says what can be done with them.
//
// Clips whose original is on the NAS are listed once, with their local copy
// if there is one, and stay listed while the NAS is offline. Scans and
// encodes run on the page's worker (libraryworker.h).

#include "app/librarystate.h"
#include "app/libraryworker.h"

#include <QAbstractTableModel>
#include <QTreeView>
#include <QWidget>
#include <memory>

class KMessageWidget;
class QAction;
class QCheckBox;
class QComboBox;
class QLabel;
class QMenu;
class QProgressBar;
class QPushButton;
class QToolButton;
class QTreeWidget;

namespace ghostrun::app {

class Shared;

namespace librarypage {

/// The clips shown, in the order of the clicked column.
class ClipModel : public QAbstractTableModel {
    Q_OBJECT

public:
    explicit ClipModel(const State &state, QObject *parent = nullptr);

    [[nodiscard]] int rowCount(const QModelIndex &parent = {}) const override;
    [[nodiscard]] int columnCount(const QModelIndex &parent = {}) const override;
    [[nodiscard]] QVariant data(const QModelIndex &index, int role) const override;
    [[nodiscard]] QVariant headerData(int section, Qt::Orientation orientation, int role) const override;
    void sort(int column, Qt::SortOrder order) override;

    /// Shows these clips (sorted as last asked).
    void setRows(std::vector<library::Clip> rows);
    /// The cells changed (ticks, drafts, proxies being made): repaint them.
    void refresh();
    [[nodiscard]] const library::Clip &clipAt(int row) const
    {
        return m_rows.at(static_cast<std::size_t>(row));
    }
    [[nodiscard]] const std::vector<library::Clip> &rows() const { return m_rows; }

private:
    void sortRows();

    const State &m_state;
    std::vector<library::Clip> m_rows;
    int m_column = 4;
    Qt::SortOrder m_order = Qt::DescendingOrder;
};

/// The table: a click on a row's tick box adds it to the ticked rows (or
/// takes it out) without a modifier, as the Rust page's check boxes did.
class ClipTable : public QTreeView {
    Q_OBJECT

public:
    using QTreeView::QTreeView;

protected:
    void mousePressEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;

private:
    [[nodiscard]] bool onCheck(const QModelIndex &index, const QPoint &at) const;
    bool m_checkPress = false;
};

} // namespace librarypage

class LibraryPage : public QWidget {
    Q_OBJECT

public:
    explicit LibraryPage(Shared *shared, QWidget *parent = nullptr);
    ~LibraryPage() override;
    LibraryPage(const LibraryPage &) = delete;
    LibraryPage &operator=(const LibraryPage &) = delete;
    LibraryPage(LibraryPage &&) = delete;
    LibraryPage &operator=(LibraryPage &&) = delete;

    /// The panel of views for the window's sidebar.
    [[nodiscard]] QWidget *views() const { return m_views; }
    [[nodiscard]] const librarypage::State &state() const { return m_state; }
    [[nodiscard]] QTreeView *table() const { return m_table; }
    [[nodiscard]] QString status() const;
    /// Shows `view` (a panel row's key, `librarypage::viewKey`).
    void showView(const QString &key);
    /// Ticks exactly these clips (those shown).
    void tick(const QStringList &paths);
    /// Looks for new, changed and removed clips.
    void startScan();

protected:
    void showEvent(QShowEvent *event) override;

private:
    void build();
    QWidget *buildViews();
    void handle(librarypage::Reply reply);
    void changed(int change);
    void loadRuns();
    void fillViews();
    void refill();
    void refreshControls();
    void syncSelection();
    void selectionChanged();
    void confirmProxies();
    void startAuto(const QStringList &paths, bool quiet);
    void organise(std::optional<library::organise::Flag> flag);
    void chooseFile();
    void task(const QString &title);
    void say(const QString &text);
    void send(librarypage::Command command, const QString &title);

    Shared *m_shared;
    librarypage::State m_state;
    librarypage::ClipModel *m_model = nullptr;
    librarypage::ClipTable *m_table = nullptr;
    std::unique_ptr<librarypage::Worker> m_worker;
    ingest::Cancel m_cancel;
    /// The import journal's last change when the Library last scanned, so
    /// coming back after an import rescans.
    std::optional<QDateTime> m_journalSeen;
    /// Just imported: to auto-place once the next scan has found them.
    QStringList m_pendingAuto;
    /// A scan is wanted as soon as the worker is free.
    bool m_rescanWanted = false;
    /// The worker's current job is a scan.
    bool m_scanning = false;
    /// Set while the selection or the tick-all box is set from the state,
    /// so that isn't taken as a click.
    bool m_syncing = false;

    KMessageWidget *m_banner = nullptr;
    QAction *m_addFirst = nullptr;
    QAction *m_showLocal = nullptr;
    QAction *m_tryAgain = nullptr;
    QCheckBox *m_tickAll = nullptr;
    QLabel *m_counts = nullptr;
    QComboBox *m_filter = nullptr;
    QPushButton *m_proxies = nullptr;
    QToolButton *m_rescan = nullptr;
    QWidget *m_tickedBar = nullptr;
    QLabel *m_tickedLabel = nullptr;
    QToolButton *m_organise = nullptr;
    QPushButton *m_autoPlace = nullptr;
    QPushButton *m_time = nullptr;
    QPushButton *m_render = nullptr;
    QToolButton *m_toResolve = nullptr;
    QLabel *m_status = nullptr;
    QPushButton *m_stop = nullptr;
    QProgressBar *m_progress = nullptr;
    QWidget *m_views = nullptr;
    QTreeWidget *m_viewList = nullptr;
    /// Set while the view list is rebuilt, so its selection isn't taken as a click.
    bool m_filling = false;
};

} // namespace ghostrun::app
