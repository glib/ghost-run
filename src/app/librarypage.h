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
#include "app/page.h"

#include <QAbstractTableModel>
#include <QPixmap>
#include <QStyledItemDelegate>
#include <QTreeView>
#include <QWidget>
#include <array>
#include <functional>
#include <memory>

class KActionMenu;
class KMessageWidget;
class QAction;
class QCheckBox;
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
    /// The Clip cell's second line: the file's name.
    static constexpr int FileNameRole = Qt::UserRole + 1;
    /// A row's thumbnail.
    static constexpr QSize ThumbSize {64, 36};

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
    /// The row showing `clip`, if it's shown.
    [[nodiscard]] std::optional<int> rowOf(const QString &clip) const;

    /// Asked for a clip's thumbnail the first time its row is drawn.
    std::function<void(const library::Clip &)> wantThumb;
    /// A clip's thumbnail arrived: its row shows it.
    void setThumb(const QString &clip, const QString &png);

private:
    void sortRows();

    const State &m_state;
    /// Clip path → its thumbnail, once made.
    QHash<QString, QPixmap> m_thumbs;
    /// Asked for, not made yet (or none could be).
    mutable QSet<QString> m_asked;
    std::vector<library::Clip> m_rows;
    int m_column = 4;
    Qt::SortOrder m_order = Qt::DescendingOrder;
};

/// Draws the Clip cell's file name under its title.
class ClipDelegate : public QStyledItemDelegate {
    Q_OBJECT

public:
    using QStyledItemDelegate::QStyledItemDelegate;

    void paint(
        QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const override;
    [[nodiscard]] QSize sizeHint(const QStyleOptionViewItem &option, const QModelIndex &index) const override;

protected:
    void initStyleOption(QStyleOptionViewItem *option, const QModelIndex &index) const override;
};

/// The table: a click on a row's tick box adds it to the ticked rows (or
/// takes it out) without a modifier, as the Rust page's check boxes did.
class ClipTable : public QTreeView {
    Q_OBJECT

public:
    using QTreeView::QTreeView;

    /// The filmstrip tooltip for a row's thumbnail: rich text, or none.
    std::function<std::optional<QString>(int row)> filmstrip;
    /// What the empty view says.
    std::function<QString()> placeholder;
    /// Shows the filmstrip again if `row`'s thumbnail is still under the
    /// pointer (it was "Making a filmstrip…").
    void filmstripReady(int row);

protected:
    bool viewportEvent(QEvent *event) override;
    void paintEvent(QPaintEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;

private:
    [[nodiscard]] bool onCheck(const QModelIndex &index, const QPoint &at) const;
    [[nodiscard]] bool onThumb(const QModelIndex &index, const QPoint &at) const;
    [[nodiscard]] QStyleOptionViewItem optionFor(const QModelIndex &index) const;
    bool m_checkPress = false;
};

} // namespace librarypage

class LibraryPage : public QWidget, public Page {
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

    [[nodiscard]] QList<QAction *> toolbarActions() const override;
    [[nodiscard]] bool canReload() const override;
    void reloadPage() override;
    bool findInPage() override;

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
    void organiseTags();
    void organiseCollection();
    void organiseFeature();
    void uncollect();
    void addToVideo();
    void moveTicked();
    void renameSelected();
    void newCourse();
    void startCopies(librarypage::Copies what);
    void confirmDehydrate();
    /// The ticked clips' catalog keys.
    [[nodiscard]] QStringList tickedKeys() const;
    /// After an organising change: says how it went and shows it.
    void organised(const Result<QString> &result);
    [[nodiscard]] std::optional<QString> filmstripTip(int row);
    void chooseFile();
    void task(const QString &title);
    /// Says `text` in the status bar, or (`error`) over the pages.
    void say(const QString &text, bool error = false);
    /// What the empty table says.
    [[nodiscard]] QString emptyText() const;
    void clipMenu(const QPoint &at);
    void columnsMenu(const QPoint &at);
    /// The table's columns as last left (KDE's config file for the app).
    void restoreColumns();
    void saveColumns();
    /// Keeps the current row and scroll across a refill.
    void rememberPlace();
    void restorePlace();
    void send(librarypage::Command command, const QString &title);

    Shared *m_shared;
    librarypage::State m_state;
    librarypage::ClipModel *m_model = nullptr;
    librarypage::ClipTable *m_table = nullptr;
    std::unique_ptr<librarypage::Worker> m_worker;
    std::unique_ptr<librarypage::Maker> m_thumbs;
    std::unique_ptr<librarypage::Maker> m_strips;
    /// Clip path → its filmstrip, once made (none: none could be).
    QHash<QString, std::optional<QString>> m_stripsMade;
    /// Filmstrips asked for, not made yet.
    QSet<QString> m_stripsAsked;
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
    QLabel *m_counts = nullptr;
    QCheckBox *m_filter = nullptr;
    QLabel *m_tickedLabel = nullptr;
    QString m_status;
    QWidget *m_busyRow = nullptr;
    QPushButton *m_stop = nullptr;
    QProgressBar *m_progress = nullptr;
    QAction *m_timeIt = nullptr;
    QAction *m_autoPlace = nullptr;
    QAction *m_render = nullptr;
    KActionMenu *m_toResolve = nullptr;
    KActionMenu *m_organise = nullptr;
    QAction *m_pick = nullptr;
    QAction *m_reject = nullptr;
    QAction *m_clearFlag = nullptr;
    QAction *m_copyHere = nullptr;
    QAction *m_proxiesHere = nullptr;
    QAction *m_removeLocal = nullptr;
    QAction *m_proxies = nullptr;
    QAction *m_openFile = nullptr;
    QAction *m_openFolder = nullptr;
    QAction *m_selectAll = nullptr;
    QAction *m_deselect = nullptr;
    std::array<QAction *, 2> m_separators {};
    QAction *m_moveCourse = nullptr;
    QAction *m_uncollect = nullptr;
    QToolButton *m_rename = nullptr;
    /// The clip last opened to time, to come back to.
    QString m_lastTimed;
    struct Place {
        QString clip;
        int scroll = 0;
    };
    Place m_place;
    QWidget *m_views = nullptr;
    QTreeWidget *m_viewList = nullptr;
    /// Set while the view list is rebuilt, so its selection isn't taken as a click.
    bool m_filling = false;
};

} // namespace ghostrun::app
