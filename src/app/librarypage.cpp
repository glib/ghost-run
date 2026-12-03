#include "app/librarypage.h"

#include "app/appearance.h"
#include "app/flowlayout.h"
#include "app/settingsdialog.h"
#include "app/shared.h"
#include "library/hydrate.h"
#include "library/organise.h"
#include "library/shared.h"
#include "library/strava.h"

#include <KColorScheme>
#include <KMessageWidget>
#include <QAction>
#include <QCheckBox>
#include <QComboBox>
#include <QFileDialog>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QMenu>
#include <QMessageBox>
#include <QMouseEvent>
#include <QProgressBar>
#include <QPushButton>
#include <QStyle>
#include <QToolButton>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <algorithm>

namespace ghostrun::app {

using library::Clip;
using library::Library;
using library::ProxyState;
using namespace librarypage;

namespace {

/// The Library's key in the jobs drawer's task list.
const QString TaskKey = QStringLiteral("library");

QPushButton *button(const QString &title, const QString &tip, QWidget *parent)
{
    auto *b = new QPushButton(title, parent);
    if (!tip.isEmpty()) {
        b->setToolTip(tip);
    }
    return b;
}

} // namespace

namespace librarypage {

ClipModel::ClipModel(const State &state, QObject *parent)
    : QAbstractTableModel(parent)
    , m_state(state)
{
}

int ClipModel::rowCount(const QModelIndex &parent) const
{
    return parent.isValid() ? 0 : static_cast<int>(m_rows.size());
}

int ClipModel::columnCount(const QModelIndex &parent) const
{
    return parent.isValid() ? 0 : static_cast<int>(Columns.size());
}

QVariant ClipModel::data(const QModelIndex &index, int role) const
{
    if (!index.isValid() || index.row() >= rowCount()) {
        return {};
    }
    const Clip &clip = clipAt(index.row());
    const int which = Columns.at(static_cast<std::size_t>(index.column())).cell;
    switch (role) {
    case Qt::DisplayRole:
        return cell(m_state, clip, which).text;
    case Qt::ToolTipRole: {
        const Text t = cell(m_state, clip, which);
        return t.tip ? QVariant(*t.tip) : QVariant();
    }
    case Qt::CheckStateRole:
        if (which == CellClip) {
            return m_state.selected.contains(clip.path) ? Qt::Checked : Qt::Unchecked;
        }
        return {};
    case Qt::AccessibleTextRole:
        if (which == CellClip) {
            return tr("Select %1").arg(clip.name());
        }
        return {};
    case Qt::ForegroundRole: {
        Tone tone = Tone::None;
        if (which == CellStored) {
            tone = storedTone(m_state, clip);
        } else if (which == CellProxy && !m_state.making.contains(clip.path)
            && !m_state.queued.contains(clip.path)) {
            tone = proxyTone(clip);
        }
        const KColorScheme scheme(QPalette::Active, KColorScheme::View);
        switch (tone) {
        case Tone::Good:
            return scheme.foreground(KColorScheme::PositiveText);
        case Tone::Warning:
            return scheme.foreground(KColorScheme::NeutralText);
        case Tone::Bad:
            return scheme.foreground(KColorScheme::NegativeText);
        case Tone::None:
            break;
        }
        return {};
    }
    default:
        return {};
    }
}

QVariant ClipModel::headerData(int section, Qt::Orientation orientation, int role) const
{
    if (orientation != Qt::Horizontal || role != Qt::DisplayRole || section < 0
        || section >= static_cast<int>(Columns.size())) {
        return {};
    }
    return tr(Columns.at(static_cast<std::size_t>(section)).title);
}

void ClipModel::sort(int column, Qt::SortOrder order)
{
    beginResetModel();
    m_column = column;
    m_order = order;
    sortRows();
    endResetModel();
}

void ClipModel::setRows(std::vector<Clip> rows)
{
    beginResetModel();
    m_rows = std::move(rows);
    sortRows();
    endResetModel();
}

void ClipModel::refresh()
{
    if (!m_rows.empty()) {
        emit dataChanged(index(0, 0), index(rowCount() - 1, columnCount() - 1));
    }
}

void ClipModel::sortRows()
{
    if (m_column < 0 || m_column >= static_cast<int>(Columns.size())) {
        return;
    }
    const int which = Columns.at(static_cast<std::size_t>(m_column)).cell;
    const bool up = m_order == Qt::AscendingOrder;
    std::ranges::stable_sort(m_rows, [&](const Clip &a, const Clip &b) {
        return up ? lessThan(m_state, a, b, which) : lessThan(m_state, b, a, which);
    });
}

bool ClipTable::onCheck(const QModelIndex &index, const QPoint &at) const
{
    if (!index.isValid() || index.column() != 0) {
        return false;
    }
    QStyleOptionViewItem option;
    initViewItemOption(&option);
    option.rect = visualRect(index);
    option.features |= QStyleOptionViewItem::HasCheckIndicator;
    const QRect box = style()->subElementRect(QStyle::SE_ItemViewItemCheckIndicator, &option, this);
    return box.adjusted(-4, -4, 4, 4).contains(at);
}

void ClipTable::mousePressEvent(QMouseEvent *event)
{
    const QModelIndex index = indexAt(event->position().toPoint());
    m_checkPress = event->button() == Qt::LeftButton && onCheck(index, event->position().toPoint());
    if (!m_checkPress) {
        QTreeView::mousePressEvent(event);
        return;
    }
    // The box adds the row to the ticked ones (or takes it out), whatever
    // the modifiers.
    selectionModel()->select(index, QItemSelectionModel::Toggle | QItemSelectionModel::Rows);
    selectionModel()->setCurrentIndex(index, QItemSelectionModel::NoUpdate);
    event->accept();
}

void ClipTable::mouseReleaseEvent(QMouseEvent *event)
{
    if (m_checkPress) {
        m_checkPress = false;
        event->accept();
        return;
    }
    QTreeView::mouseReleaseEvent(event);
}

} // namespace librarypage

LibraryPage::LibraryPage(Shared *shared, QWidget *parent)
    : QWidget(parent)
    , m_shared(shared)
{
    m_worker = std::make_unique<Worker>([this](Reply reply) {
        QMetaObject::invokeMethod(
            this, [this, reply = std::move(reply)]() mutable { handle(std::move(reply)); },
            Qt::QueuedConnection);
    });
    build();
    connect(m_shared, &Shared::changed, this, [this](Change change) { changed(static_cast<int>(change)); });

    if (const auto &error = m_shared->loadError()) {
        say(*error);
    }
    // The library from last time shows at once; a scan then brings it up to date.
    auto clips = Library::openDefault().and_then([](Library l) { return l.clips(); });
    if (clips) {
        m_state.clips = std::move(*clips);
    } else {
        say(tr("Library could not be opened: %1").arg(clips.error().message));
    }
    loadRuns();
    fillViews();
    refill();
    if (!scanFolders(m_shared->settings().footageFolders, roots()).isEmpty()) {
        startScan();
    }
}

LibraryPage::~LibraryPage()
{
    // Stops the worker's command and waits for it, before the page goes.
    m_worker.reset();
}

QString LibraryPage::status() const
{
    return m_status->text();
}

void LibraryPage::build()
{
    auto *layout = new QVBoxLayout(this);
    layout->setSpacing(8);

    m_banner = new KMessageWidget(this);
    m_banner->setMessageType(KMessageWidget::Information);
    m_banner->setWordWrap(true);
    m_banner->setCloseButtonVisible(false);
    m_addFirst = new QAction(QIcon::fromTheme(QStringLiteral("folder-add")), tr("Add folder…"), this);
    m_showLocal = new QAction(tr("Show them"), this);
    m_tryAgain = new QAction(QIcon::fromTheme(QStringLiteral("view-refresh")), tr("Try again"), this);
    m_banner->hide();
    layout->addWidget(m_banner);

    auto *toolbar = new QHBoxLayout;
    m_tickAll = new QCheckBox(this);
    m_tickAll->setToolTip(tr("Tick every clip shown (Ctrl+A in the table)"));
    m_tickAll->setAccessibleName(tr("Tick every clip shown"));
    m_counts = new QLabel(this);
    m_counts->setWordWrap(true);
    QFont heading = m_counts->font();
    heading.setBold(true);
    m_counts->setFont(heading);
    m_filter = new QComboBox(this);
    m_filter->addItems({tr("All clips"), tr("Without a proxy")});
    m_filter->setAccessibleName(tr("Which clips to show"));
    m_proxies = button(tr("Make proxies"), {}, this);
    m_proxies->setDefault(true);
    auto *openFile = new QToolButton(this);
    openFile->setIcon(QIcon::fromTheme(QStringLiteral("document-open")));
    openFile->setToolTip(tr("Time a clip that isn't in your footage folders…"));
    openFile->setAccessibleName(tr("Open a clip to time"));
    m_rescan = new QToolButton(this);
    auto *rescan = new QAction(QIcon::fromTheme(QStringLiteral("view-refresh")), tr("Rescan"), this);
    rescan->setShortcut(QKeySequence(Qt::Key_F5));
    rescan->setShortcutContext(Qt::WidgetWithChildrenShortcut);
    rescan->setToolTip(tr("Rescan: look for new, changed and removed clips (F5)"));
    addAction(rescan);
    m_rescan->setDefaultAction(rescan);
    toolbar->addWidget(m_tickAll);
    toolbar->addWidget(m_counts, 1);
    toolbar->addWidget(m_filter);
    toolbar->addWidget(m_proxies);
    toolbar->addWidget(m_rescan);
    toolbar->addWidget(openFile);
    layout->addLayout(toolbar);

    // What can be done with the ticked clips, shown while any are ticked;
    // the buttons wrap onto a second line when the window is narrow.
    auto *bar = new QFrame(this);
    bar->setFrameShape(QFrame::StyledPanel);
    m_tickedBar = bar;
    auto *flow = new FlowLayout(bar);
    flow->setContentsMargins(8, 6, 8, 6);
    m_tickedLabel = new QLabel(bar);
    m_organise = new QToolButton(bar);
    m_organise->setText(tr("Organise"));
    m_organise->setToolTip(tr("Flag, tag or collect the ticked clips"));
    m_organise->setPopupMode(QToolButton::InstantPopup);
    m_organise->setToolButtonStyle(Qt::ToolButtonTextOnly);
    auto *organise = new QMenu(m_organise);
    organise->setToolTipsVisible(true);
    organise->addAction(tr("Pick"), this, [this] { this->organise(library::organise::Flag::Pick); })
        ->setToolTip(tr("Flag the ticked clips as picks"));
    organise->addAction(tr("Reject"), this, [this] { this->organise(library::organise::Flag::Reject); })
        ->setToolTip(tr("Flag the ticked clips as rejects"));
    organise->addAction(tr("Clear flag"), this, [this] { this->organise(std::nullopt); });
    m_organise->setMenu(organise);
    m_autoPlace = button(tr("Auto-place"),
        tr("Find each ticked clip's course and place its markers from that course's reference run, as drafts "
           "to "
           "check and commit"),
        bar);
    m_time = button(tr("Time it"), tr("Place the markers on the ticked clip (or double-click a clip)"), bar);
    m_render = button(tr("Render overlays"), {}, bar);
    m_toResolve = new QToolButton(bar);
    m_toResolve->setText(tr("Resolve"));
    m_toResolve->setAccessibleName(tr("Send to Resolve"));
    m_toResolve->setPopupMode(QToolButton::InstantPopup);
    m_toResolve->setToolButtonStyle(Qt::ToolButtonTextOnly);
    auto *resolve = new QMenu(m_toResolve);
    resolve->setToolTipsVisible(true);
    resolve
        ->addAction(tr("Add to open timeline"), this,
            [this] { m_shared->sendToResolve(ResolveTarget::Timeline, tickedRuns(m_state)); })
        ->setToolTip(
            tr("Put each overlay on the track above its clip in Resolve's current timeline, adding clips "
               "that aren't there yet at its end"));
    resolve
        ->addAction(tr("New video in Resolve…"), this,
            [this] { m_shared->sendToResolve(ResolveTarget::NewProject, tickedRuns(m_state)); })
        ->setToolTip(
            tr("Start a Resolve project with these runs back to back (clips on V1, overlays on V2), kept on "
               "the Videos page"));
    m_toResolve->setMenu(resolve);
    auto *untick = new QToolButton(bar);
    untick->setIcon(QIcon::fromTheme(QStringLiteral("edit-clear")));
    untick->setToolTip(tr("Untick all"));
    untick->setAccessibleName(tr("Untick all"));
    untick->setAutoRaise(true);
    for (QWidget *w : std::initializer_list<QWidget *> {
             m_tickedLabel, m_organise, m_autoPlace, m_time, m_render, m_toResolve, untick}) {
        flow->addWidget(w);
    }
    bar->hide();
    layout->addWidget(bar);

    m_model = new ClipModel(m_state, this);
    m_table = new ClipTable(this);
    m_table->setModel(m_model);
    m_table->setRootIsDecorated(false);
    m_table->setUniformRowHeights(true);
    m_table->setAllColumnsShowFocus(true);
    m_table->setSelectionMode(QAbstractItemView::ExtendedSelection);
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_table->setSortingEnabled(true);
    m_table->setAccessibleName(tr("Clips"));
    for (std::size_t i = 0; i < Columns.size(); ++i) {
        m_table->setColumnWidth(static_cast<int>(i), Columns.at(i).width);
    }
    m_table->header()->setStretchLastSection(false);
    m_table->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    for (int i = 1; i < static_cast<int>(Columns.size()); ++i) {
        m_table->header()->setSectionResizeMode(i, QHeaderView::Interactive);
    }
    // Newest first, as the Library lists them.
    m_table->sortByColumn(4, Qt::DescendingOrder);
    layout->addWidget(m_table, 1);

    auto *footer = new QHBoxLayout;
    m_status = new QLabel(this);
    m_status->setWordWrap(true);
    m_status->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_stop = button(tr("Stop"), {}, this);
    m_stop->hide();
    footer->addWidget(m_status, 1);
    footer->addWidget(m_stop);
    layout->addLayout(footer);
    m_progress = new QProgressBar(this);
    m_progress->setTextVisible(false);
    m_progress->setMaximumHeight(8);
    m_progress->hide();
    layout->addWidget(m_progress);

    m_views = buildViews();

    connect(m_table->selectionModel(), &QItemSelectionModel::selectionChanged, this,
        [this] { selectionChanged(); });
    connect(m_model, &QAbstractItemModel::modelReset, this, [this] { syncSelection(); });
    connect(m_table, &QAbstractItemView::activated, this,
        [this](const QModelIndex &index) { m_shared->timeClip(m_model->clipAt(index.row()).path); });
    connect(m_tickAll, &QCheckBox::clicked, this, [this](bool on) {
        if (m_syncing) {
            return;
        }
        if (on) {
            m_table->selectAll();
        } else {
            m_table->clearSelection();
        }
    });
    connect(rescan, &QAction::triggered, this, [this] { startScan(); });
    connect(m_proxies, &QPushButton::clicked, this, [this] { confirmProxies(); });
    connect(
        m_autoPlace, &QPushButton::clicked, this, [this] { startAuto(m_state.selected.values(), false); });
    connect(m_time, &QPushButton::clicked, this, [this] {
        if (m_state.selected.size() == 1) {
            m_shared->timeClip(*m_state.selected.cbegin());
        }
    });
    connect(openFile, &QToolButton::clicked, this, [this] { chooseFile(); });
    connect(m_render, &QPushButton::clicked, this, [this] { m_shared->renderRuns(tickedRuns(m_state)); });
    connect(untick, &QToolButton::clicked, this, [this] { m_table->clearSelection(); });
    connect(m_stop, &QPushButton::clicked, this, [this] {
        m_cancel.request();
        say(tr("Stopping…"));
    });
    connect(m_filter, &QComboBox::currentIndexChanged, this, [this](int i) {
        m_state.onlyMissing = i == 1;
        refill();
    });
    connect(m_addFirst, &QAction::triggered, this, [this] { SettingsDialog::addFolder(m_shared, this); });
    connect(m_showLocal, &QAction::triggered, this, [this] { showView(QStringLiteral("local")); });
    connect(m_tryAgain, &QAction::triggered, this, [this] {
        library::shared::retryNow();
        startScan();
    });
}

QWidget *LibraryPage::buildViews()
{
    auto *panel = new QWidget;
    auto *layout = new QVBoxLayout(panel);
    layout->setContentsMargins(0, 0, 0, 0);
    auto *title = new QLabel(tr("Show"), panel);
    QFont bold = title->font();
    bold.setBold(true);
    title->setFont(bold);
    title->setContentsMargins(6, 0, 0, 0);
    layout->addWidget(title);
    m_viewList = new QTreeWidget(panel);
    m_viewList->setColumnCount(2);
    m_viewList->setHeaderHidden(true);
    m_viewList->setRootIsDecorated(false);
    m_viewList->setIndentation(0);
    m_viewList->setFrameShape(QFrame::NoFrame);
    m_viewList->setAccessibleName(tr("Show clips by view, collection, tag, course or ride"));
    m_viewList->header()->setStretchLastSection(false);
    m_viewList->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    m_viewList->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    layout->addWidget(m_viewList, 1);
    connect(m_viewList, &QTreeWidget::currentItemChanged, this, [this](QTreeWidgetItem *item) {
        if (m_filling || item == nullptr) {
            return;
        }
        const QString key = item->data(0, Qt::UserRole).toString();
        if (!key.isEmpty()) {
            showView(key);
        }
    });
    return panel;
}

void LibraryPage::showView(const QString &key)
{
    const View view = viewNamed(key);
    if (m_state.view == view) {
        return;
    }
    m_state.view = view;
    m_state.selected.clear();
    fillViews();
    refill();
}

void LibraryPage::tick(const QStringList &paths)
{
    m_state.selected = QSet<QString>(paths.cbegin(), paths.cend());
    refill();
}

void LibraryPage::say(const QString &text)
{
    m_status->setText(text);
}

void LibraryPage::showEvent(QShowEvent *event)
{
    QWidget::showEvent(event);
    // Back on the Library after an import: rescan, so the new clips show.
    const auto changed = journalChanged();
    if (changed && changed != m_journalSeen) {
        startScan();
    }
}

void LibraryPage::changed(int value)
{
    const auto change = static_cast<Change>(value);
    switch (change) {
    case Change::TimeClip:
    case Change::Render:
    case Change::Resolve:
    case Change::BuildVideo:
    case Change::ShowVideo:
    case Change::Tasks:
        return;
    case Change::ShowLibrary:
        // After an import, show what needs checking.
        if (!m_state.drafted.isEmpty()) {
            m_state.view = View::of(View::Kind::Drafts);
            fillViews();
            refill();
        }
        return;
    case Change::Catalog:
        // A different catalog: everything again from it.
        loadRuns();
        fillViews();
        refill();
        if (!m_state.busy) {
            startScan();
        }
        return;
    case Change::Imported:
        m_pendingAuto += m_shared->takeImported();
        m_rescanWanted = true;
        if (!m_state.busy) {
            startScan();
        }
        return;
    case Change::Videos:
        // The Videos page may have removed local copies.
        if (auto clips = Library::openDefault().and_then([](Library l) { return l.clips(); })) {
            m_state.clips = std::move(*clips);
        }
        break;
    default:
        break;
    }
    loadRuns();
    fillViews();
    refill();
    if (change == Change::Settings
        && scanFolders(m_shared->settings().footageFolders, roots()) != m_state.scanned) {
        startScan();
    }
}

void LibraryPage::loadRuns()
{
    State &s = m_state;
    s.runs.clear();
    s.courses.clear();
    s.runsError.reset();
    s.stravaHints.clear();
    auto opened = Library::openDefault();
    if (opened) {
        s.catalogOffline = opened->readOnly();
        s.drafted = opened->drafts().value_or(QHash<QString, library::Draft> {});
        s.catalog = library::organise::catalog(*opened).value_or(library::organise::Catalog {});
        const auto videos = library::videos::videos(*opened);
        const auto usage = library::videos::usage(*opened);
        s.uses = videos && usage ? library::videos::clipUses(*videos, *usage)
                                 : QHash<QString, library::videos::Used> {};
    } else {
        s.catalogOffline = opened.error().message;
        s.drafted.clear();
        s.catalog = {};
        s.uses.clear();
    }
    s.rides = s.catalog.rides(s.clips);
    if (const auto &path = m_shared->settings().runDatabase) {
        auto db = timer::TimerDatabase::load(*path);
        if (db) {
            s.runs = runsByClip(*db);
            for (const timer::Course &c : db->courses) {
                s.courses.emplace_back(c.id, c.name);
            }
            // Untimed clips that pass a course's start, by their Strava tracks.
            if (opened) {
                if (auto index = library::strava::index(*opened); index && !index->activities.empty()) {
                    const library::strava::Courses courses = library::strava::learn(*index, *db, s.clips);
                    for (const Clip &c : s.clips) {
                        if (s.runOf(c.path) != nullptr) {
                            continue;
                        }
                        const auto near = courses.near(*index, c);
                        if (!near) {
                            continue;
                        }
                        const auto course = db->courseById(near->first);
                        if (course) {
                            s.stravaHints.insert(c.path, {(*course)->name, near->second});
                        }
                    }
                }
            }
        } else {
            s.runsError = tr("The run database couldn't be read: %1").arg(db.error().message);
        }
    }
    keepView(s);
}

void LibraryPage::fillViews()
{
    m_filling = true;
    m_viewList->clear();
    const QString selected = viewKey(m_state.view);
    for (const PanelRow &row : panelRows(m_state)) {
        auto *item = new QTreeWidgetItem(m_viewList);
        item->setText(0, row.title);
        if (row.key.isEmpty()) {
            QFont bold = item->font(0);
            bold.setBold(true);
            item->setFont(0, bold);
            item->setFlags(Qt::ItemIsEnabled);
            continue;
        }
        item->setText(1, QString::number(row.count));
        item->setForeground(1, palette().brush(QPalette::PlaceholderText));
        item->setTextAlignment(1, Qt::AlignRight | Qt::AlignVCenter);
        item->setData(0, Qt::UserRole, row.key);
        item->setToolTip(0, row.title);
        item->setData(0, Qt::AccessibleTextRole, tr("%1, %2").arg(row.title).arg(row.count));
        if (row.key == selected) {
            m_viewList->setCurrentItem(item);
        }
    }
    m_filling = false;
}

void LibraryPage::refill()
{
    std::vector<Clip> rows;
    QSet<QString> shown;
    for (const Clip &c : m_state.clips) {
        if (m_state.onlyMissing && c.proxy.kind == ProxyState::Kind::Ready) {
            continue;
        }
        if (shows(m_state, m_state.view, c)) {
            rows.push_back(c);
            shown.insert(c.path);
        }
    }
    // Only what's shown stays ticked, so nothing hidden is acted on.
    m_state.selected.intersect(shown);
    m_model->setRows(std::move(rows));
    refreshControls();
}

void LibraryPage::syncSelection()
{
    QItemSelection ticked;
    for (int row = 0; row < m_model->rowCount(); ++row) {
        if (m_state.selected.contains(m_model->clipAt(row).path)) {
            ticked.select(m_model->index(row, 0), m_model->index(row, m_model->columnCount() - 1));
        }
    }
    m_syncing = true;
    m_table->selectionModel()->select(ticked, QItemSelectionModel::ClearAndSelect);
    m_syncing = false;
}

void LibraryPage::selectionChanged()
{
    if (m_syncing) {
        return;
    }
    // The selection is the ticks: read it back whole.
    m_state.selected.clear();
    for (const QModelIndex &index : m_table->selectionModel()->selectedRows()) {
        m_state.selected.insert(m_model->clipAt(index.row()).path);
    }
    m_model->refresh();
    refreshControls();
}

void LibraryPage::refreshControls()
{
    const State &s = m_state;
    const bool noFolders = s.scanned.isEmpty();
    const std::uint64_t limit = m_shared->settings().localCopiesLimit();
    const bool tooBig = s.localBytes > limit;
    for (QAction *a : m_banner->actions()) {
        m_banner->removeAction(a);
    }
    if (noFolders) {
        m_banner->setText(
            tr("Add the folders your footage is in. Ghost Run lists every clip in them and keeps the "
               "list up to date."));
        m_banner->addAction(m_addFirst);
    } else if (s.catalogOffline) {
        m_banner->setText(*s.catalogOffline);
        m_banner->addAction(m_tryAgain);
    } else if (s.runsError) {
        m_banner->setText(*s.runsError);
    } else if (tooBig) {
        m_banner->setText(
            tr("Local copies of NAS clips take %1, more than the %2 set in Settings. Remove the ones "
               "you're not editing: they can be copied down again any time.")
                .arg(gb(s.localBytes), gb(limit)));
        m_banner->addAction(m_showLocal);
    }
    m_banner->setVisible(noFolders || s.catalogOffline || s.runsError || tooBig);

    m_rescan->setEnabled(!s.busy && !noFolders);
    m_proxies->setEnabled(!s.busy && !s.clips.empty());
    m_proxies->setToolTip(s.selected.isEmpty() ? tr("Make a proxy for every clip without one")
                                               : tr("Make proxies for the ticked clips"));
    m_time->setEnabled(s.selected.size() == 1);
    m_autoPlace->setEnabled(!s.busy && !s.selected.isEmpty());
    const auto runs = static_cast<std::size_t>(tickedRuns(s).size());
    m_render->setEnabled(runs > 0);
    m_toResolve->setEnabled(runs > 0);
    const QString why = tr("None of the ticked clips is timed yet: time them first");
    m_render->setToolTip(runs == 0 ? why : tr("Render the ticked clips' timer overlays (in Jobs)"));
    m_toResolve->setToolTip(runs == 0
            ? why
            : tr("Put the ticked clips' runs in DaVinci Resolve, rendering any overlay "
                 "that's missing or out of date first"));
    m_tickedBar->setVisible(!s.selected.isEmpty());
    m_tickedLabel->setText(tickedText(static_cast<std::size_t>(s.selected.size()), runs));
    m_stop->setVisible(s.busy);

    const int shown = m_model->rowCount();
    const auto ticked = static_cast<int>(s.selected.size());
    m_syncing = true;
    m_tickAll->setCheckState(shown > 0 && ticked >= shown ? Qt::Checked
            : ticked > 0                                  ? Qt::PartiallyChecked
                                                          : Qt::Unchecked);
    m_syncing = false;
    m_tickAll->setEnabled(shown > 0);

    const auto withProxy = std::ranges::count_if(
        s.clips, [](const Clip &c) { return c.proxy.kind == ProxyState::Kind::Ready; });
    const auto onNasOnly = std::ranges::count_if(
        s.clips, [&](const Clip &c) { return c.proxy.kind != ProxyState::Kind::Ready && nasProxy(s, c); });
    QString counts = tr("%1 %2 · %3 with proxies here")
                         .arg(s.clips.size())
                         .arg(plural(s.clips.size(), tr("clip"), tr("clips")))
                         .arg(withProxy);
    if (onNasOnly > 0) {
        counts += tr(" · %1 more on the NAS").arg(onNasOnly);
    }
    m_counts->setText(counts);
}

void LibraryPage::handle(Reply reply)
{
    if (auto *c = std::get_if<ClipsReply>(&reply)) {
        m_state.nasProxies = std::move(c->nasProxies);
        QSet<QString> present;
        for (const Clip &clip : c->clips) {
            present.insert(clip.path);
        }
        m_state.selected.intersect(present);
        m_state.localBytes = library::hydrate::localBytes(c->clips, m_state.roots);
        m_state.rides = m_state.catalog.rides(c->clips);
        m_state.clips = std::move(c->clips);
        fillViews();
        refill();
    } else if (auto *b = std::get_if<BackupsReply>(&reply)) {
        m_state.backups = std::move(b->backups);
        fillViews();
        refill();
    } else if (const auto *st = std::get_if<StatusReply>(&reply)) {
        m_shared->taskProgress(TaskKey, st->text, st->fraction);
        say(st->text);
        m_progress->show();
        if (st->fraction) {
            m_progress->setRange(0, 1000);
            m_progress->setValue(static_cast<int>(*st->fraction * 1000));
        } else {
            // Busy, with no measure of how far.
            m_progress->setRange(0, 0);
        }
    } else if (const auto *making = std::get_if<MakingReply>(&reply)) {
        m_state.queued.remove(making->clip);
        m_state.making.insert(making->clip);
        m_model->refresh();
    } else if (const auto *made = std::get_if<MadeReply>(&reply)) {
        m_state.making.remove(made->clip);
        m_model->refresh();
    } else if (const auto *done = std::get_if<DoneReply>(&reply)) {
        m_state.busy = false;
        m_state.making.clear();
        m_state.queued.clear();
        const bool wasScan = std::exchange(m_scanning, false);
        // A scan that went as usual leaves nothing in the drawer: it happens
        // by itself, after imports.
        if (wasScan && done->ok) {
            m_shared->taskRemove(TaskKey);
        } else {
            m_shared->taskFinish(TaskKey, done->ok, done->text);
        }
        const bool rescan = m_rescanWanted;
        const QStringList imported = wasScan && !rescan ? std::exchange(m_pendingAuto, {}) : QStringList {};
        say(done->text);
        m_progress->hide();
        // Auto-placing makes drafts; show them.
        loadRuns();
        fillViews();
        refill();
        if (rescan) {
            startScan();
        } else if (!imported.isEmpty()) {
            startAuto(imported, true);
        }
    }
}

void LibraryPage::task(const QString &title)
{
    m_shared->taskStart(TaskKey, title, [cancel = m_cancel] { cancel.request(); });
}

void LibraryPage::send(Command command, const QString &title)
{
    m_cancel = ingest::Cancel {};
    m_state.busy = true;
    task(title);
    refreshControls();
    m_worker->send(std::move(command), m_cancel);
}

void LibraryPage::startScan()
{
    if (m_state.busy) {
        return;
    }
    const library::Roots r = roots();
    const QStringList folders = scanFolders(m_shared->settings().footageFolders, r);
    m_state.roots = r;
    m_state.scanned = folders;
    m_rescanWanted = false;
    m_journalSeen = journalChanged();
    if (folders.isEmpty() && (!r.nas || r.nasOnline)) {
        // Nothing to scan: forget clips from folders that were removed.
        if (auto library = Library::openDefault()) {
            (void)library->retain({});
        }
        m_state.clips.clear();
        refill();
        return;
    }
    m_scanning = true;
    std::optional<BackupTo> backupTo;
    if (const auto s = ingest::Settings::load(); s && s->archive) {
        backupTo = BackupTo {*s->archive, m_shared->settings().runDatabase};
    }
    const bool background = m_shared->settings().backgroundPreviews();
    send(ScanCommand {folders, r, backupTo, background},
        background ? tr("Scanning footage, then making previews") : tr("Scanning footage"));
}

void LibraryPage::confirmProxies()
{
    std::vector<Clip> queue = proxyQueue(m_state);
    if (queue.empty()) {
        say(tr("Every clip here with a local copy already has a proxy (tick clips that are only on the NAS "
               "to bring "
               "theirs here)."));
        return;
    }
    auto *box = new QMessageBox(
        QMessageBox::Question, tr("Make proxies?"), proxiesQuestion(queue), QMessageBox::Cancel, this);
    box->setAttribute(Qt::WA_DeleteOnClose);
    QPushButton *make = box->addButton(tr("Make proxies"), QMessageBox::AcceptRole);
    box->setDefaultButton(make);
    connect(box, &QMessageBox::finished, this, [this, box, make, queue = std::move(queue)] {
        if (box->clickedButton() != make || m_state.busy) {
            return;
        }
        for (const Clip &c : queue) {
            m_state.queued.insert(c.path);
        }
        m_model->refresh();
        send(ProxiesCommand {queue, m_state.roots},
            tr("Making %1 %2").arg(queue.size()).arg(plural(queue.size(), tr("proxy"), tr("proxies"))));
    });
    box->open();
}

void LibraryPage::startAuto(const QStringList &paths, bool quiet)
{
    // After an import, a missing database or reference just means no drafts.
    const auto tell = [&](const QString &text) {
        if (!quiet) {
            say(text);
        }
    };
    const auto &dbPath = m_shared->settings().runDatabase;
    if (!dbPath) {
        tell(tr("Choose your run database first (Settings)."));
        return;
    }
    auto db = timer::TimerDatabase::load(*dbPath);
    if (!db) {
        tell(tr("The run database couldn't be read: %1").arg(db.error().message));
        return;
    }
    auto library = Library::openDefault();
    auto references = library.and_then(
        [&](Library &l) { return library::automarkers::references(*db, l, m_state.clips); });
    if (!references) {
        tell(references.error().message);
        return;
    }
    if (references->empty()) {
        tell(tr("No course has a run with footage to match against yet: time one run on each course by hand "
                "first."));
        return;
    }
    const QSet<QString> wanted(paths.cbegin(), paths.cend());
    std::size_t skipped = 0;
    std::vector<Clip> jobs;
    for (const Clip &c : m_state.clips) {
        if (!wanted.contains(c.path) || !c.info) {
            continue;
        }
        if (m_state.runOf(c.path) != nullptr || m_state.drafted.contains(c.path)) {
            ++skipped;
            continue;
        }
        jobs.push_back(c);
    }
    if (jobs.empty()) {
        tell(
            tr("The ticked clips already have runs or drafts: double-click one to place its markers again."));
        return;
    }
    const QString clips = plural(jobs.size(), tr("clip"), tr("clips"));
    say(tr("%1Auto-placing %2 %3%4…")
            .arg(quiet ? tr("Imported clips: ") : QString())
            .arg(jobs.size())
            .arg(clips, skipped > 0 ? tr(" (skipping %1 with runs or drafts)").arg(skipped) : QString()));
    m_progress->show();
    const QString title = tr("Placing markers in %1 %2").arg(jobs.size()).arg(clips);
    send(AutoPlaceCommand {std::move(jobs), std::move(*references), m_state.roots}, title);
}

void LibraryPage::organise(std::optional<library::organise::Flag> flag)
{
    QStringList keys;
    for (const Clip &c : m_state.clips) {
        if (m_state.selected.contains(c.path)) {
            keys.append(library::organise::key(c));
        }
    }
    if (keys.isEmpty()) {
        return;
    }
    const auto n = static_cast<std::size_t>(keys.size());
    const QString what = tr("%1 %2").arg(n).arg(plural(n, tr("clip"), tr("clips")));
    auto library = Library::openDefault();
    auto saved = library.and_then([&](Library &l) { return library::organise::setFlag(l, keys, flag); });
    if (!saved) {
        say(tr("Not saved: %1").arg(saved.error().message));
    } else if (!flag) {
        say(tr("Cleared the flag on %1.").arg(what));
    } else {
        say(*flag == library::organise::Flag::Pick ? tr("Picked %1.").arg(what)
                                                   : tr("Rejected %1.").arg(what));
    }
    loadRuns();
    fillViews();
    refill();
}

void LibraryPage::chooseFile()
{
    const QString path = QFileDialog::getOpenFileName(
        this, tr("Open a clip to time"), QString(), tr("Video (*.mp4 *.MP4 *.mov *.MOV *.mkv *.avi)"));
    if (!path.isEmpty()) {
        m_shared->timeClip(path);
    }
}

} // namespace ghostrun::app
