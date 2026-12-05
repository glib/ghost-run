#include "app/librarypage.h"

#include "app/appearance.h"
#include "app/dialogs.h"
#include "app/flowlayout.h"
#include "app/integrationsettings.h"
#include "app/settingsdialog.h"
#include "app/shared.h"
#include "library/hydrate.h"
#include "library/organise.h"
#include "library/shared.h"
#include "library/strava.h"
#include "library/thumbs.h"
#include "library/videos.h"

#include <KActionMenu>
#include <KColorScheme>
#include <KConfigGroup>
#include <KMessageWidget>
#include <KSeparator>
#include <KSharedConfig>
#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QCursor>
#include <QDesktopServices>
#include <QFileDialog>
#include <QFileInfo>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QHelpEvent>
#include <QLabel>
#include <QLocale>
#include <QMenu>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QProgressBar>
#include <QPushButton>
#include <QScrollBar>
#include <QStyle>
#include <QStyledItemDelegate>
#include <QToolButton>
#include <QToolTip>
#include <QTreeWidget>
#include <QUrl>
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
    case Qt::DecorationRole:
        if (which == CellClip) {
            const auto thumb = m_thumbs.constFind(clip.path);
            if (thumb != m_thumbs.cend()) {
                return *thumb;
            }
            if (wantThumb && !m_asked.contains(clip.path)) {
                m_asked.insert(clip.path);
                wantThumb(clip);
            }
            // The same room with or without one, so rows don't jump.
            static const QPixmap blank = [] {
                QPixmap p(ThumbSize);
                p.fill(Qt::transparent);
                QPainter painter(&p);
                const int side = ThumbSize.height() * 2 / 3;
                QIcon::fromTheme(QStringLiteral("video-x-generic"))
                    .paint(&painter,
                        QRect((ThumbSize.width() - side) / 2, (ThumbSize.height() - side) / 2, side, side),
                        Qt::AlignCenter, QIcon::Disabled);
                return p;
            }();
            return blank;
        }
        if (which == CellTags) {
            const auto flag = m_state.catalog.flags.constFind(library::organise::key(clip));
            if (flag != m_state.catalog.flags.cend()) {
                return QIcon::fromTheme(*flag == library::organise::Flag::Pick ? QStringLiteral("flag-green")
                                                                               : QStringLiteral("flag-red"));
            }
        }
        return {};
    case Qt::TextAlignmentRole:
        if (which == CellLength || which == CellLap) {
            return QVariant::fromValue(Qt::AlignRight | Qt::AlignVCenter);
        }
        return {};
    case FileNameRole:
        return clip.name();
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

std::optional<int> ClipModel::rowOf(const QString &clip) const
{
    const auto it = std::ranges::find(m_rows, clip, &Clip::path);
    if (it == m_rows.end()) {
        return std::nullopt;
    }
    return static_cast<int>(it - m_rows.begin());
}

void ClipModel::setThumb(const QString &clip, const QString &png)
{
    QPixmap pixmap(png);
    if (pixmap.isNull()) {
        return;
    }
    // Cropped to fill, as the Rust page's thumbnails were, sharp on HiDPI screens.
    const qreal ratio = qApp->devicePixelRatio();
    const QSize size = ThumbSize * ratio;
    pixmap = pixmap.scaled(size, Qt::KeepAspectRatioByExpanding, Qt::SmoothTransformation);
    pixmap = pixmap.copy((pixmap.width() - size.width()) / 2, (pixmap.height() - size.height()) / 2,
        size.width(), size.height());
    pixmap.setDevicePixelRatio(ratio);
    m_thumbs.insert(clip, pixmap);
    if (const auto row = rowOf(clip)) {
        emit dataChanged(index(*row, 0), index(*row, 0), {Qt::DecorationRole});
    }
}

void ClipDelegate::initStyleOption(QStyleOptionViewItem *option, const QModelIndex &index) const
{
    QStyledItemDelegate::initStyleOption(option, index);
    if (index.column() == 0) {
        option->decorationSize = ClipModel::ThumbSize;
    } else {
        // A flag's icon, at the size of the text beside it.
        const int side = QApplication::style()->pixelMetric(QStyle::PM_SmallIconSize);
        option->decorationSize = QSize(side, side);
    }
}

void ClipDelegate::paint(
    QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const
{
    if (index.column() != 0) {
        QStyledItemDelegate::paint(painter, option, index);
        return;
    }
    // When it was (or its ride's name) over the file name: the style draws
    // the row, the box and the thumbnail, and the two lines go in its text's
    // place.
    QStyleOptionViewItem o = option;
    initStyleOption(&o, index);
    const QString title = o.text;
    o.text.clear();
    const QWidget *widget = o.widget;
    QStyle *style = widget != nullptr ? widget->style() : QApplication::style();
    style->drawControl(QStyle::CE_ItemViewItem, &o, painter, widget);
    const QRect text = style->subElementRect(QStyle::SE_ItemViewItemText, &o, widget).adjusted(4, 0, -4, 0);
    const bool selected = (o.state & QStyle::State_Selected) != 0;
    const QPalette::ColorGroup group
        = (o.state & QStyle::State_Enabled) != 0 ? QPalette::Normal : QPalette::Disabled;
    const QColor ink = o.palette.color(group, selected ? QPalette::HighlightedText : QPalette::Text);
    QFont small = o.font;
    small.setPointSizeF(small.pointSizeF() * 0.85);
    const QFontMetrics big(o.font);
    const QFontMetrics little(small);
    const int top = text.top() + (text.height() - big.height() - little.height()) / 2;
    painter->save();
    painter->setPen(ink);
    painter->setFont(o.font);
    painter->drawText(QRect(text.left(), top, text.width(), big.height()), Qt::AlignLeft | Qt::AlignVCenter,
        big.elidedText(title, Qt::ElideRight, text.width()));
    painter->setPen(selected
            ? ink
            : KColorScheme(
                  group == QPalette::Disabled ? QPalette::Disabled : QPalette::Active, KColorScheme::View)
                  .foreground(KColorScheme::InactiveText)
                  .color());
    painter->setFont(small);
    painter->drawText(QRect(text.left(), top + big.height(), text.width(), little.height()),
        Qt::AlignLeft | Qt::AlignVCenter,
        little.elidedText(index.data(ClipModel::FileNameRole).toString(), Qt::ElideMiddle, text.width()));
    painter->restore();
}

QSize ClipDelegate::sizeHint(const QStyleOptionViewItem &option, const QModelIndex &index) const
{
    QSize size = QStyledItemDelegate::sizeHint(option, index);
    if (index.column() == 0) {
        const QFontMetrics big(option.font);
        size.setHeight(std::max({size.height(), ClipModel::ThumbSize.height() + 6, big.height() * 2 + 6}));
    }
    return size;
}

QStyleOptionViewItem ClipTable::optionFor(const QModelIndex &index) const
{
    QStyleOptionViewItem option;
    initViewItemOption(&option);
    option.rect = visualRect(index);
    option.features |= QStyleOptionViewItem::HasCheckIndicator | QStyleOptionViewItem::HasDecoration;
    option.decorationSize = ClipModel::ThumbSize;
    return option;
}

bool ClipTable::onCheck(const QModelIndex &index, const QPoint &at) const
{
    if (!index.isValid() || index.column() != 0) {
        return false;
    }
    const QStyleOptionViewItem option = optionFor(index);
    const QRect box = style()->subElementRect(QStyle::SE_ItemViewItemCheckIndicator, &option, this);
    return box.adjusted(-4, -4, 4, 4).contains(at);
}

bool ClipTable::onThumb(const QModelIndex &index, const QPoint &at) const
{
    if (!index.isValid() || index.column() != 0) {
        return false;
    }
    const QStyleOptionViewItem option = optionFor(index);
    return style()->subElementRect(QStyle::SE_ItemViewItemDecoration, &option, this).contains(at);
}

bool ClipTable::viewportEvent(QEvent *event)
{
    if (event->type() == QEvent::ToolTip && filmstrip) {
        const auto *help = static_cast<QHelpEvent *>(event);
        const QModelIndex index = indexAt(help->pos());
        if (onThumb(index, help->pos())) {
            if (const auto tip = filmstrip(index.row())) {
                QToolTip::showText(help->globalPos(), *tip, viewport(), visualRect(index));
            } else {
                QToolTip::hideText();
            }
            return true;
        }
    }
    return QTreeView::viewportEvent(event);
}

void ClipTable::paintEvent(QPaintEvent *event)
{
    QTreeView::paintEvent(event);
    if (model() == nullptr || model()->rowCount() > 0 || !placeholder) {
        return;
    }
    // Nothing to list: say why in the middle of the view, as Dolphin does.
    QPainter painter(viewport());
    QFont font = painter.font();
    font.setPointSizeF(font.pointSizeF() * 1.4);
    painter.setFont(font);
    painter.setPen(
        KColorScheme(QPalette::Active, KColorScheme::View).foreground(KColorScheme::InactiveText).color());
    painter.drawText(
        viewport()->rect().adjusted(24, 24, -24, -24), Qt::AlignCenter | Qt::TextWordWrap, placeholder());
}

void ClipTable::filmstripReady(int row)
{
    if (!QToolTip::isVisible() || !filmstrip) {
        return;
    }
    const QPoint at = viewport()->mapFromGlobal(QCursor::pos());
    const QModelIndex index = indexAt(at);
    if (index.row() == row && onThumb(index, at)) {
        if (const auto tip = filmstrip(row)) {
            QToolTip::showText(QCursor::pos(), *tip, viewport(), visualRect(index));
        }
    }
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
    const auto onUi = [this](QString clip, std::optional<QString> png, bool strip) {
        QMetaObject::invokeMethod(
            this,
            [this, clip = std::move(clip), png = std::move(png), strip] {
                if (strip) {
                    m_stripsAsked.remove(clip);
                    m_stripsMade.insert(clip, png);
                    if (const auto row = m_model->rowOf(clip)) {
                        m_table->filmstripReady(*row);
                    }
                } else if (png) {
                    m_model->setThumb(clip, *png);
                }
            },
            Qt::QueuedConnection);
    };
    const QString cache = library::thumbs::cacheDir();
    m_thumbs = std::make_unique<Maker>(
        [cache](const Maker::Job &job) -> std::optional<QString> {
            auto png = library::thumbs::thumbnail(job.source, cache);
            return png ? std::optional(*png) : std::nullopt;
        },
        [onUi](QString clip, std::optional<QString> png) { onUi(std::move(clip), std::move(png), false); });
    m_strips = std::make_unique<Maker>(
        [cache](const Maker::Job &job) -> std::optional<QString> {
            auto png = library::thumbs::filmstrip(job.source, job.seconds, cache);
            if (!png) {
                qWarning().noquote() << "Filmstrip:" << png.error().message;
                return std::nullopt;
            }
            return *png;
        },
        [onUi](QString clip, std::optional<QString> png) { onUi(std::move(clip), std::move(png), true); });
    build();
    m_model->wantThumb = [this](const Clip &clip) { m_thumbs->ask({clip.path, clip.framesFrom(), 0}); };
    m_table->filmstrip = [this](int row) { return filmstripTip(row); };
    connect(m_shared, &Shared::changed, this, [this](Change change) { changed(static_cast<int>(change)); });

    if (const auto &error = m_shared->loadError()) {
        say(*error, true);
    }
    // The library from last time shows at once; a scan then brings it up to date.
    auto clips = Library::openDefault().and_then([](Library l) { return l.clips(); });
    if (clips) {
        m_state.clips = std::move(*clips);
    } else {
        say(tr("Library could not be opened: %1").arg(clips.error().message), true);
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
    // The table and its model outlive this part of the page as it's taken
    // down: nothing they say then may call back into it.
    disconnect(m_table->selectionModel(), nullptr, this, nullptr);
    disconnect(m_model, nullptr, this, nullptr);
    disconnect(m_table, nullptr, this, nullptr);
    m_model->wantThumb = nullptr;
    m_table->filmstrip = nullptr;
    // Stops the worker's command and waits for it, before the page goes.
    m_worker.reset();
    m_thumbs.reset();
    m_strips.reset();
}

QString LibraryPage::status() const
{
    return m_status;
}

void LibraryPage::build()
{
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    m_banner = new KMessageWidget(this);
    m_banner->setMessageType(KMessageWidget::Information);
    m_banner->setWordWrap(true);
    m_banner->setCloseButtonVisible(false);
    m_addFirst = new QAction(QIcon::fromTheme(QStringLiteral("folder-add")), tr("Add Folder…"), this);
    m_showLocal = new QAction(tr("Show Them"), this);
    m_tryAgain = new QAction(QIcon::fromTheme(QStringLiteral("view-refresh")), tr("Try Again"), this);
    m_banner->hide();
    layout->addWidget(m_banner);

    // The toolbar's actions (`toolbarActions`), the table's menu and keys.
    const auto action = [this](const char *icon, const QString &text, const QString &tip) {
        auto *a = new QAction(QIcon::fromTheme(QString::fromLatin1(icon)), text, this);
        a->setToolTip(tip);
        return a;
    };
    m_timeIt = action("chronometer", tr("Time It"), tr("Place the markers on the ticked clip (Enter)"));
    m_autoPlace = action("tools-wizard", tr("Auto-place"),
        tr("Find each ticked clip's course and place its markers from that course's reference run, as drafts "
           "to check and commit"));
    m_render = action("media-record", tr("Render Overlays"), {});
    m_toResolve = new KActionMenu(QIcon::fromTheme(QStringLiteral("document-send")), tr("Resolve"), this);
    m_toResolve->setPopupMode(QToolButton::InstantPopup);
    auto *resolveTimeline = m_toResolve->menu()->addAction(tr("Add to Open Timeline"), this,
        [this] { m_shared->sendToResolve(ResolveTarget::Timeline, tickedRuns(m_state)); });
    resolveTimeline->setToolTip(
        tr("Put each overlay on the track above its clip in Resolve's current timeline, adding clips "
           "that aren't there yet at its end"));
    auto *resolveProject = m_toResolve->menu()->addAction(tr("New Resolve Project…"), this,
        [this] { m_shared->sendToResolve(ResolveTarget::NewProject, tickedRuns(m_state)); });
    resolveProject->setToolTip(
        tr("Start a Resolve project with these runs back to back (clips on V1, overlays on V2), kept on "
           "the Videos page"));
    m_toResolve->menu()->setToolTipsVisible(true);

    m_organise = new KActionMenu(QIcon::fromTheme(QStringLiteral("tag")), tr("Organise"), this);
    m_organise->setToolTip(tr("Flag, tag or collect the ticked clips"));
    m_organise->setPopupMode(QToolButton::InstantPopup);
    QMenu *organise = m_organise->menu();
    organise->setToolTipsVisible(true);
    m_pick = organise->addAction(QIcon::fromTheme(QStringLiteral("flag-green")), tr("Pick"), this,
        [this] { this->organise(library::organise::Flag::Pick); });
    m_pick->setToolTip(tr("Flag the ticked clips as picks (P)"));
    m_reject = organise->addAction(QIcon::fromTheme(QStringLiteral("flag-red")), tr("Reject"), this,
        [this] { this->organise(library::organise::Flag::Reject); });
    m_reject->setToolTip(tr("Flag the ticked clips as rejects (X)"));
    m_clearFlag = organise->addAction(tr("Clear Flag"), this, [this] { this->organise(std::nullopt); });
    organise->addSeparator();
    organise
        ->addAction(QIcon::fromTheme(QStringLiteral("tag")), tr("Tags…"), this, [this] { organiseTags(); })
        ->setToolTip(tr("Add or remove the ticked clips' tags"));
    organise
        ->addAction(QIcon::fromTheme(QStringLiteral("folder-new")), tr("Add to Collection…"), this,
            [this] { organiseCollection(); })
        ->setToolTip(tr("Put the ticked clips in a collection"));
    organise
        ->addAction(QIcon::fromTheme(QStringLiteral("video-x-generic")), tr("Add to Video…"), this,
            [this] { addToVideo(); })
        ->setToolTip(tr("Put the ticked clips in a video, to build in Resolve"));
    organise->addAction(tr("Feature Attempt…"), this, [this] { organiseFeature(); })
        ->setToolTip(tr("Mark the ticked clips as attempts at a feature, landed or crashed"));
    m_uncollect = organise->addAction(tr("Remove from This Collection"), this, [this] { uncollect(); });
    organise->addSeparator();
    m_moveCourse = organise->addAction(tr("Move Runs to Course…"), this, [this] { moveTicked(); });
    m_moveCourse->setToolTip(tr("Move the ticked clips' runs to another course"));

    m_copyHere = action("download", tr("Copy Here"),
        tr("Copy the ticked clips from the NAS to this computer to edit, with proxies"));
    m_proxiesHere = action("download-later", tr("Proxies Here"),
        tr("Bring only the ticked clips' proxies from the NAS, to edit on them without the originals "
           "(Resolve "
           "plays the proxies; render on a machine with the originals)"));
    m_removeLocal = action("edit-delete-remove", tr("Remove Local Copy"),
        tr("Remove the ticked clips' local copies and proxies here; the originals and the NAS's proxies stay "
           "on the NAS"));
    m_proxies = action("run-build", tr("Make Proxies"), {});
    m_openFile = action(
        "document-open", tr("Open Clip to Time…"), tr("Time a clip that isn't in your footage folders"));
    m_openFile->setShortcut(QKeySequence::Open);
    m_openFile->setShortcutContext(Qt::WidgetWithChildrenShortcut);
    addAction(m_openFile);
    m_openFolder = action("document-open-folder", tr("Open Containing Folder"), {});
    m_selectAll = action("edit-select-all", tr("Select All"), {});
    m_deselect = action("edit-select-none", tr("Deselect"), {});
    m_separators = {new QAction(this), new QAction(this)};
    for (QAction *s : m_separators) {
        s->setSeparator(true);
    }

    // What's shown and what's ticked, over the table.
    auto *line = new QHBoxLayout;
    line->setContentsMargins(style()->pixelMetric(QStyle::PM_LayoutLeftMargin),
        style()->pixelMetric(QStyle::PM_LayoutTopMargin) / 2,
        style()->pixelMetric(QStyle::PM_LayoutRightMargin),
        style()->pixelMetric(QStyle::PM_LayoutBottomMargin) / 2);
    m_counts = new QLabel(this);
    m_counts->setTextFormat(Qt::PlainText);
    dim(m_counts);
    m_tickedLabel = new QLabel(this);
    m_tickedLabel->setTextFormat(Qt::PlainText);
    m_filter = new QCheckBox(tr("Only without a proxy"), this);
    m_filter->setAccessibleName(tr("Show only clips without a proxy"));
    line->addWidget(m_counts);
    line->addWidget(m_tickedLabel);
    line->addStretch(1);
    line->addWidget(m_filter);
    layout->addLayout(line);
    layout->addWidget(new KSeparator(this));

    m_model = new ClipModel(m_state, this);
    m_table = new ClipTable(this);
    m_table->setModel(m_model);
    m_table->setFrameShape(QFrame::NoFrame);
    m_table->setRootIsDecorated(false);
    m_table->setUniformRowHeights(true);
    m_table->setAllColumnsShowFocus(true);
    m_table->setAlternatingRowColors(true);
    m_table->setSelectionMode(QAbstractItemView::ExtendedSelection);
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_table->setSortingEnabled(true);
    m_table->setAccessibleName(tr("Clips"));
    m_table->setItemDelegate(new ClipDelegate(m_table));
    m_table->setIconSize(ClipModel::ThumbSize);
    m_table->setContextMenuPolicy(Qt::CustomContextMenu);
    m_table->placeholder = [this] { return emptyText(); };
    for (std::size_t i = 0; i < Columns.size(); ++i) {
        m_table->setColumnWidth(static_cast<int>(i), Columns.at(i).width);
    }
    QHeaderView *header = m_table->header();
    header->setStretchLastSection(false);
    header->setSectionResizeMode(QHeaderView::Interactive);
    header->setSectionResizeMode(0, QHeaderView::Stretch);
    header->setContextMenuPolicy(Qt::CustomContextMenu);
    // Newest first, as the Library lists them.
    m_table->sortByColumn(CellClip, Qt::DescendingOrder);
    restoreColumns();
    layout->addWidget(m_table, 1);

    // A long job's progress and Stop, while one runs.
    m_busyRow = new QWidget(this);
    auto *busy = new QHBoxLayout(m_busyRow);
    m_progress = new QProgressBar(m_busyRow);
    m_progress->setTextVisible(false);
    m_stop = new QPushButton(QIcon::fromTheme(QStringLiteral("process-stop")), tr("Stop"), m_busyRow);
    busy->addWidget(m_progress, 1);
    busy->addWidget(m_stop);
    m_busyRow->hide();
    layout->addWidget(m_busyRow);

    m_views = buildViews();

    // Keys in the table: P and X flag, Ctrl+Shift+A unticks.
    const auto key = [this](QAction *a, const QKeySequence &keys) {
        a->setShortcut(keys);
        a->setShortcutContext(Qt::WidgetWithChildrenShortcut);
        m_table->addAction(a);
    };
    key(m_pick, QKeySequence(Qt::Key_P));
    key(m_reject, QKeySequence(Qt::Key_X));
    key(m_selectAll, QKeySequence::SelectAll);
    key(m_deselect, QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_A));

    connect(m_table->selectionModel(), &QItemSelectionModel::selectionChanged, this,
        [this] { selectionChanged(); });
    connect(m_model, &QAbstractItemModel::modelAboutToBeReset, this, [this] { rememberPlace(); });
    connect(m_model, &QAbstractItemModel::modelReset, this, [this] {
        syncSelection();
        restorePlace();
    });
    connect(m_table, &QAbstractItemView::activated, this, [this](const QModelIndex &index) {
        m_lastTimed = m_model->clipAt(index.row()).path;
        m_shared->timeClip(m_lastTimed);
    });
    connect(m_table, &QWidget::customContextMenuRequested, this, &LibraryPage::clipMenu);
    connect(header, &QWidget::customContextMenuRequested, this, &LibraryPage::columnsMenu);
    connect(header, &QHeaderView::sectionResized, this, [this] { saveColumns(); });
    connect(m_selectAll, &QAction::triggered, m_table, &QTreeView::selectAll);
    connect(m_deselect, &QAction::triggered, m_table, &QTreeView::clearSelection);
    connect(m_proxies, &QAction::triggered, this, [this] { confirmProxies(); });
    connect(m_autoPlace, &QAction::triggered, this, [this] { startAuto(m_state.selected.values(), false); });
    connect(m_timeIt, &QAction::triggered, this, [this] {
        if (m_state.selected.size() == 1) {
            m_lastTimed = *m_state.selected.cbegin();
            m_shared->timeClip(m_lastTimed);
        }
    });
    connect(m_openFile, &QAction::triggered, this, [this] { chooseFile(); });
    connect(m_openFolder, &QAction::triggered, this, [this] {
        if (m_state.selected.size() == 1) {
            QDesktopServices::openUrl(
                QUrl::fromLocalFile(QFileInfo(*m_state.selected.cbegin()).absolutePath()));
        }
    });
    connect(m_render, &QAction::triggered, this, [this] { m_shared->renderRuns(tickedRuns(m_state)); });
    connect(m_copyHere, &QAction::triggered, this, [this] { startCopies(Copies::Hydrate); });
    connect(m_proxiesHere, &QAction::triggered, this, [this] { startCopies(Copies::ProxiesHere); });
    connect(m_removeLocal, &QAction::triggered, this, [this] { confirmDehydrate(); });
    connect(m_stop, &QPushButton::clicked, this, [this] {
        m_cancel.request();
        say(tr("Stopping…"));
    });
    connect(m_filter, &QCheckBox::toggled, this, [this](bool on) {
        m_state.onlyMissing = on;
        refill();
    });
    connect(m_addFirst, &QAction::triggered, this, [this] { SettingsDialog::addFolder(m_shared, this); });
    connect(m_showLocal, &QAction::triggered, this, [this] { showView(QStringLiteral("local")); });
    connect(m_tryAgain, &QAction::triggered, this, [this] {
        library::shared::retryNow();
        startScan();
    });
}

QList<QAction *> LibraryPage::toolbarActions() const
{
    // The NAS's actions hide (`refreshControls`) when no clip is on the NAS.
    return {m_timeIt, m_autoPlace, m_render, m_toResolve, m_organise, m_separators[0], m_copyHere,
        m_proxiesHere, m_removeLocal, m_separators[1], m_proxies, m_openFile};
}

bool LibraryPage::canReload() const
{
    return !m_state.busy && !m_state.scanned.isEmpty();
}

void LibraryPage::reloadPage()
{
    startScan();
}

bool LibraryPage::findInPage()
{
    return false;
}

QString LibraryPage::emptyText() const
{
    if (m_state.scanned.isEmpty()) {
        return tr("No footage folders yet");
    }
    if (m_state.busy && m_state.clips.empty()) {
        return tr("Looking for clips…");
    }
    return m_state.clips.empty() ? tr("No clips in your footage folders") : tr("No clips here");
}

void LibraryPage::clipMenu(const QPoint &at)
{
    const QModelIndex index = m_table->indexAt(at);
    if (index.isValid() && !m_table->selectionModel()->isRowSelected(index.row(), {})) {
        m_table->selectionModel()->select(index,
            QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows | QItemSelectionModel::Current);
    }
    QMenu menu(this);
    menu.setToolTipsVisible(true);
    if (!m_state.selected.isEmpty()) {
        menu.addAction(m_timeIt);
        menu.addAction(m_autoPlace);
        menu.addAction(m_render);
        menu.addMenu(m_toResolve->menu())->setText(m_toResolve->text());
        menu.addSeparator();
        menu.addActions(m_organise->menu()->actions());
        menu.addSeparator();
        if (m_copyHere->isVisible()) {
            menu.addAction(m_copyHere);
            menu.addAction(m_proxiesHere);
            menu.addAction(m_removeLocal);
        }
        menu.addAction(m_proxies);
        menu.addAction(m_openFolder);
        menu.addSeparator();
    }
    menu.addAction(m_selectAll);
    menu.addAction(m_deselect);
    menu.exec(m_table->viewport()->mapToGlobal(at));
}

void LibraryPage::columnsMenu(const QPoint &at)
{
    QMenu menu(this);
    for (std::size_t i = 1; i < Columns.size(); ++i) {
        const int column = static_cast<int>(i);
        QAction *a = menu.addAction(tr(Columns.at(i).title));
        a->setCheckable(true);
        a->setChecked(!m_table->isColumnHidden(column));
        connect(a, &QAction::toggled, this, [this, column](bool on) {
            m_table->setColumnHidden(column, !on);
            saveColumns();
        });
    }
    menu.exec(m_table->header()->mapToGlobal(at));
}

void LibraryPage::restoreColumns()
{
    const KConfigGroup group = KSharedConfig::openConfig()->group(QStringLiteral("Library"));
    const QByteArray saved = group.readEntry("Columns", QByteArray());
    if (saved.isEmpty() || !m_table->header()->restoreState(saved)) {
        // Folder, Video and Recorded (the Clip column says when) start hidden.
        for (std::size_t i = 0; i < Columns.size(); ++i) {
            m_table->setColumnHidden(static_cast<int>(i), Columns.at(i).hidden);
        }
    }
    m_table->header()->setSectionResizeMode(0, QHeaderView::Stretch);
}

void LibraryPage::saveColumns()
{
    KConfigGroup group = KSharedConfig::openConfig()->group(QStringLiteral("Library"));
    group.writeEntry("Columns", m_table->header()->saveState());
}

void LibraryPage::rememberPlace()
{
    const QModelIndex current = m_table->currentIndex();
    m_place.clip = current.isValid() ? m_model->clipAt(current.row()).path : QString();
    m_place.scroll = m_table->verticalScrollBar()->value();
}

void LibraryPage::restorePlace()
{
    const QString clip = !m_lastTimed.isEmpty() ? m_lastTimed : m_place.clip;
    if (const auto row = clip.isEmpty() ? std::nullopt : m_model->rowOf(clip)) {
        m_table->selectionModel()->setCurrentIndex(m_model->index(*row, 0), QItemSelectionModel::NoUpdate);
    }
    m_table->verticalScrollBar()->setValue(m_place.scroll);
}

QWidget *LibraryPage::buildViews()
{
    auto *panel = new QWidget;
    auto *layout = new QVBoxLayout(panel);
    layout->setContentsMargins(0, 0, 0, 0);
    auto *head = new QHBoxLayout;
    head->setContentsMargins(style()->pixelMetric(QStyle::PM_LayoutLeftMargin), 0, 0, 0);
    auto *title = heading(tr("Show"), panel);
    auto *add = new QToolButton(panel);
    add->setIcon(QIcon::fromTheme(QStringLiteral("list-add")));
    add->setToolTip(tr("New course…"));
    add->setAccessibleName(tr("New course"));
    add->setAutoRaise(true);
    m_rename = new QToolButton(panel);
    m_rename->setIcon(QIcon::fromTheme(QStringLiteral("edit-rename")));
    m_rename->setToolTip(tr("Rename the selected course, ride, collection or feature (F2)"));
    m_rename->setAccessibleName(tr("Rename"));
    m_rename->setAutoRaise(true);
    head->addWidget(title, 1);
    head->addWidget(add);
    head->addWidget(m_rename);
    layout->addLayout(head);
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
    auto *renameKey = new QAction(m_viewList);
    renameKey->setShortcut(QKeySequence(Qt::Key_F2));
    renameKey->setShortcutContext(Qt::WidgetShortcut);
    m_viewList->addAction(renameKey);
    m_viewList->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(m_viewList, &QWidget::customContextMenuRequested, this, [this](const QPoint &at) {
        QMenu menu(this);
        menu.addAction(
            QIcon::fromTheme(QStringLiteral("list-add")), tr("New Course…"), this, [this] { newCourse(); });
        QAction *rename = menu.addAction(QIcon::fromTheme(QStringLiteral("edit-rename")), tr("Rename…"), this,
            [this] { renameSelected(); });
        rename->setEnabled(m_rename->isEnabled());
        menu.exec(m_viewList->viewport()->mapToGlobal(at));
    });
    connect(add, &QToolButton::clicked, this, [this] { newCourse(); });
    connect(m_rename, &QToolButton::clicked, this, [this] { renameSelected(); });
    connect(renameKey, &QAction::triggered, this, [this] {
        if (m_rename->isEnabled()) {
            renameSelected();
        }
    });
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

void LibraryPage::say(const QString &text, bool error)
{
    m_status = text;
    m_shared->say(text, error ? Shared::Tone::Error : Shared::Tone::Info);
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
        item->setForeground(
            1, KColorScheme(QPalette::Active, KColorScheme::View).foreground(KColorScheme::InactiveText));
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
    m_banner->setMessageType(KMessageWidget::Warning);
    if (noFolders) {
        m_banner->setText(
            tr("Add the folders your footage is in. Ghost Run lists every clip in them and keeps the "
               "list up to date."));
        m_banner->setMessageType(KMessageWidget::Information);
        m_banner->addAction(m_addFirst);
    } else if (s.catalogOffline) {
        m_banner->setText(*s.catalogOffline);
        m_banner->addAction(m_tryAgain);
    } else if (s.runsError) {
        m_banner->setText(*s.runsError);
        m_banner->setMessageType(KMessageWidget::Error);
    } else if (tooBig) {
        m_banner->setText(
            tr("Local copies of NAS clips take %1, more than the %2 set in Settings. Remove the ones "
               "you're not editing: they can be copied down again any time.")
                .arg(gb(s.localBytes), gb(limit)));
        m_banner->addAction(m_showLocal);
    }
    m_banner->setVisible(noFolders || s.catalogOffline || s.runsError || tooBig);

    m_proxies->setEnabled(!s.busy && !s.clips.empty());
    m_proxies->setToolTip(s.selected.isEmpty() ? tr("Make a proxy for every clip without one")
                                               : tr("Make proxies for the ticked clips"));
    m_timeIt->setEnabled(s.selected.size() == 1);
    m_openFolder->setEnabled(s.selected.size() == 1);
    m_autoPlace->setEnabled(!s.busy && !s.selected.isEmpty());
    m_organise->setEnabled(!s.selected.isEmpty());
    for (QAction *a : {m_pick, m_reject, m_clearFlag}) {
        a->setEnabled(!s.selected.isEmpty());
    }
    const auto runs = static_cast<std::size_t>(tickedRuns(s).size());
    m_render->setEnabled(runs > 0);
    m_toResolve->setEnabled(runs > 0);
    m_moveCourse->setEnabled(runs > 0);
    m_uncollect->setVisible(s.view.kind == View::Kind::Collection);
    m_rename->setEnabled(s.view.renamable());
    std::vector<const Clip *> onNas;
    for (const Clip &c : s.clips) {
        if (s.selected.contains(c.path) && s.roots.onNas(c.path)) {
            onNas.push_back(&c);
        }
    }
    const bool nas = std::ranges::any_of(s.clips, [&](const Clip &c) { return s.roots.onNas(c.path); });
    for (QAction *a : {m_copyHere, m_proxiesHere, m_removeLocal, m_separators[1]}) {
        a->setVisible(nas);
    }
    m_copyHere->setEnabled(
        !s.busy && s.roots.nasOnline && std::ranges::any_of(onNas, [](const Clip *c) { return !c->local; }));
    m_proxiesHere->setEnabled(!s.busy && s.roots.nasOnline && s.roots.local
        && std::ranges::any_of(
            onNas, [](const Clip *c) { return !c->local && c->proxy.kind != ProxyState::Kind::Ready; }));
    m_removeLocal->setEnabled(!s.busy && std::ranges::any_of(onNas, [](const Clip *c) { return here(*c); }));
    const QString why = tr("None of the ticked clips is timed yet: time them first");
    m_render->setToolTip(runs == 0 ? why : tr("Render the ticked clips' timer overlays (in Jobs)"));
    m_toResolve->setToolTip(runs == 0
            ? why
            : tr("Put the ticked clips' runs in DaVinci Resolve, rendering any overlay "
                 "that's missing or out of date first"));
    m_tickedLabel->setVisible(!s.selected.isEmpty());
    m_tickedLabel->setText(tickedText(static_cast<std::size_t>(s.selected.size()), runs));
    m_stop->setVisible(s.busy);
    m_busyRow->setVisible(s.busy);
    m_table->viewport()->update();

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
    if (!s.selected.isEmpty()) {
        counts += QStringLiteral(" — ");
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
        autoSyncStrava(m_shared);
    } else if (auto *b = std::get_if<BackupsReply>(&reply)) {
        m_state.backups = std::move(b->backups);
        fillViews();
        refill();
    } else if (const auto *st = std::get_if<StatusReply>(&reply)) {
        m_shared->taskProgress(TaskKey, st->text, st->fraction);
        say(st->text);
        m_busyRow->show();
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
        m_busyRow->hide();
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
    QPushButton *make = box->addButton(tr("Make Proxies"), QMessageBox::AcceptRole);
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
    m_busyRow->show();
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
        say(tr("Not saved: %1").arg(saved.error().message), true);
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

QStringList LibraryPage::tickedKeys() const
{
    QStringList keys;
    for (const Clip &c : m_state.clips) {
        if (m_state.selected.contains(c.path)) {
            keys.append(library::organise::key(c));
        }
    }
    return keys;
}

void LibraryPage::organised(const Result<QString> &result)
{
    say(result ? *result : tr("Not saved: %1").arg(result.error().message));
    loadRuns();
    fillViews();
    refill();
}

namespace {

QString clipsWhat(std::size_t n)
{
    return QStringLiteral("%1 %2").arg(n).arg(plural(n, QStringLiteral("clip"), QStringLiteral("clips")));
}

/// Opens the catalog and runs `change` on it.
Result<QString> withLibrary(const std::function<Result<QString>(Library &)> &change)
{
    auto library = Library::openDefault();
    if (!library) {
        return std::unexpected(library.error());
    }
    return change(*library);
}

} // namespace

void LibraryPage::organiseTags()
{
    const QStringList keys = tickedKeys();
    if (keys.isEmpty()) {
        return;
    }
    const auto n = static_cast<std::size_t>(keys.size());
    dialogs::tags(this, n, tagStates(m_state, keys),
        [this, keys, n](const QStringList &add, const QStringList &remove) {
            organised(withLibrary([&](Library &l) -> Result<QString> {
                for (const QString &t : add) {
                    GR_TRY(library::organise::addTag(l, keys, t));
                }
                for (const QString &t : remove) {
                    GR_TRY(library::organise::removeTag(l, keys, t));
                }
                return tr("Tags saved for %1.").arg(clipsWhat(n));
            }));
        });
}

void LibraryPage::organiseCollection()
{
    const QStringList keys = tickedKeys();
    if (keys.isEmpty()) {
        return;
    }
    QStringList names;
    for (const auto &c : m_state.catalog.collections) {
        names.append(c.name);
    }
    const auto n = static_cast<std::size_t>(keys.size());
    dialogs::collection(this, names, [this, keys, n](const QString &name) {
        organised(withLibrary([&](Library &l) -> Result<QString> {
            GR_LET(id, library::organise::collection(l, name));
            GR_TRY(library::organise::addToCollection(l, id, keys));
            return tr("Added %1 to %2.").arg(clipsWhat(n), name);
        }));
    });
}

void LibraryPage::organiseFeature()
{
    const QStringList keys = tickedKeys();
    if (keys.isEmpty()) {
        return;
    }
    QStringList names;
    for (const auto &f : m_state.catalog.features) {
        names.append(f.name);
    }
    const QString what = clipsWhat(static_cast<std::size_t>(keys.size()));
    dialogs::feature(this, static_cast<std::size_t>(keys.size()), names,
        [this, keys, what](const std::optional<std::pair<QString, library::features::Outcome>> &pick) {
            organised(withLibrary([&](Library &l) -> Result<QString> {
                if (!pick) {
                    GR_TRY(library::features::removeAttempts(l, keys));
                    return tr("%1: not attempts at a feature.").arg(what);
                }
                const auto &[name, outcome] = *pick;
                GR_LET(id, library::features::feature(l, name));
                GR_TRY(library::features::setAttempts(l, id, keys, outcome));
                const QString label = library::features::label(outcome);
                const QString how = label.isEmpty() ? QString() : QStringLiteral(", ") + label.toLower();
                return tr("%1: attempts at %2%3.").arg(what, name, how);
            }));
        });
}

void LibraryPage::uncollect()
{
    const QStringList keys = tickedKeys();
    if (keys.isEmpty() || m_state.view.kind != View::Kind::Collection) {
        return;
    }
    const std::int64_t id = m_state.view.id;
    const QString what = clipsWhat(static_cast<std::size_t>(keys.size()));
    organised(withLibrary([&](Library &l) -> Result<QString> {
        GR_TRY(library::organise::removeFromCollection(l, id, keys));
        return tr("Took %1 out of the collection.").arg(what);
    }));
}

void LibraryPage::addToVideo()
{
    // The ticked clips as video items, in the order recorded: whole, with
    // the timer on for a committed run.
    QHash<QString, QString> timers;
    if (const auto db = dialogs::load(m_shared)) {
        for (const timer::RunRecord &r : db->runs) {
            if (r.committed && !r.ignored) {
                timers.insert(runKey(r.filename), r.id);
            }
        }
    }
    std::vector<const Clip *> ticked;
    for (const Clip &c : m_state.clips) {
        if (m_state.selected.contains(c.path)) {
            ticked.push_back(&c);
        }
    }
    if (ticked.empty()) {
        return;
    }
    std::ranges::sort(ticked, [](const Clip *a, const Clip *b) {
        return std::tie(a->recorded, a->path) < std::tie(b->recorded, b->path);
    });
    std::vector<library::videos::Item> items;
    items.reserve(ticked.size());
    for (const Clip *c : ticked) {
        library::videos::Item item = library::videos::Item::whole(*c);
        if (const auto it = timers.constFind(runKey(c->path)); it != timers.cend()) {
            item.timer = *it;
        }
        items.push_back(std::move(item));
    }
    auto library = Library::openDefault();
    auto videos = library.and_then([](Library &l) { return library::videos::videos(l); });
    if (!videos) {
        say(tr("The videos couldn't be read: %1").arg(videos.error().message), true);
        return;
    }
    std::vector<std::pair<std::int64_t, QString>> open;
    for (const auto &v : *videos) {
        if (v.status != library::videos::Status::Published) {
            open.emplace_back(v.id, v.title);
        }
    }
    dialogs::video(
        this, items.size(), open, [this, items](std::optional<std::int64_t> chosen, const QString &title) {
            auto l = Library::openDefault();
            if (!l) {
                say(tr("Not added: %1").arg(l.error().message), true);
                return;
            }
            Result<std::int64_t> id = chosen ? Result<std::int64_t>(*chosen)
                                             : library::videos::newVideo(*l, title, QStringLiteral("clips"));
            auto added = id.and_then([&](std::int64_t v) { return library::videos::addItems(*l, v, items); });
            if (!added) {
                say(tr("Not added: %1").arg(added.error().message), true);
                return;
            }
            const std::size_t skipped = items.size() - *added;
            say(tr("Added %1 %2 to %3%4.")
                    .arg(*added)
                    .arg(plural(*added, tr("clip"), tr("clips")), title,
                        skipped > 0 ? tr(" (%1 already in it)").arg(skipped) : QString()));
            m_shared->videosChanged();
            if (!chosen) {
                m_shared->showVideo(*id);
            }
        });
}

void LibraryPage::moveTicked()
{
    const QStringList ids = tickedRuns(m_state);
    if (ids.isEmpty()) {
        return;
    }
    QSet<QString> courses;
    for (const QString &path : m_state.selected) {
        if (const RunInfo *r = m_state.runOf(path)) {
            courses.insert(r->courseId);
        }
    }
    const std::optional<QString> from = courses.size() == 1 ? std::optional(*courses.cbegin()) : std::nullopt;
    dialogs::moveRuns(m_shared, this, ids, from, [this](const Result<QString> &result) {
        m_state.selected.clear();
        refill();
        say(result ? *result : result.error().message);
    });
}

void LibraryPage::newCourse()
{
    dialogs::newCourse(m_shared, this, [this](const Result<std::pair<QString, QString>> &result) {
        if (!result) {
            say(result.error().message);
            return;
        }
        // The Runs change has reloaded the courses; show the new one.
        m_state.view = View::course(result->first);
        loadRuns();
        fillViews();
        refill();
        say(result->second);
    });
}

void LibraryPage::renameSelected()
{
    const View view = m_state.view;
    const auto reload = [this] {
        loadRuns();
        fillViews();
        refill();
    };
    switch (view.kind) {
    case View::Kind::Course: {
        const auto it = std::ranges::find(m_state.courses, view.text, &std::pair<QString, QString>::first);
        if (it == m_state.courses.end()) {
            return;
        }
        dialogs::renameCourse(m_shared, this, it->first, it->second,
            [this](const Result<QString> &result) { say(result ? *result : result.error().message); });
        return;
    }
    case View::Kind::Ride: {
        const auto it = std::ranges::find(m_state.rides, view.text, &library::organise::Ride::id);
        if (it == m_state.rides.end()) {
            return;
        }
        dialogs::name(this, tr("Name this ride"),
            tr("%1 clips from %2. Leave it empty to go back to the date. Only the catalog changes: no files "
               "move.")
                .arg(it->clips.size())
                .arg(QLocale::c().toString(it->start, QStringLiteral("ddd d MMM yyyy, HH:mm"))),
            it->name.value_or(QString()), {}, [this, ride = *it, reload](const QString &name) {
                const auto saved = withLibrary([&](Library &l) -> Result<QString> {
                    GR_TRY(library::organise::nameRide(l, ride, name));
                    return QString();
                });
                if (!saved) {
                    say(tr("Not saved: %1").arg(saved.error().message), true);
                }
                reload();
            });
        return;
    }
    case View::Kind::Collection:
    case View::Kind::Feature: {
        const bool collection = view.kind == View::Kind::Collection;
        QString current;
        if (collection) {
            const auto it
                = std::ranges::find(m_state.catalog.collections, view.id, &library::organise::Collection::id);
            if (it == m_state.catalog.collections.end()) {
                return;
            }
            current = it->name;
        } else {
            const auto it
                = std::ranges::find(m_state.catalog.features, view.id, &library::features::Feature::id);
            if (it == m_state.catalog.features.end()) {
                return;
            }
            current = it->name;
        }
        const std::int64_t id = view.id;
        dialogs::name(
            this, collection ? tr("Rename collection") : tr("Rename feature"),
            collection ? tr("Delete takes the collection away; its clips stay in the Library.")
                       : tr("Delete takes the feature away; its clips stay in the Library."),
            current,
            [this, id, collection, reload] {
                const auto gone = withLibrary([&](Library &l) -> Result<QString> {
                    GR_TRY(collection ? library::organise::deleteCollection(l, id)
                                      : library::features::deleteFeature(l, id));
                    return QString();
                });
                if (!gone) {
                    say(tr("Not deleted: %1").arg(gone.error().message), true);
                }
                reload();
            },
            [this, id, collection, reload](const QString &name) {
                const auto renamed = withLibrary([&](Library &l) -> Result<QString> {
                    GR_TRY(collection ? library::organise::renameCollection(l, id, name)
                                      : library::features::renameFeature(l, id, name));
                    return QString();
                });
                if (!renamed) {
                    say(tr("Not renamed: %1").arg(renamed.error().message), true);
                }
                reload();
            });
        return;
    }
    default:
        return;
    }
}

void LibraryPage::startCopies(Copies what)
{
    const bool proxiesOnly = what == Copies::ProxiesHere;
    std::vector<Clip> clips;
    for (const Clip &c : m_state.clips) {
        if (m_state.selected.contains(c.path) && m_state.roots.onNas(c.path) && !c.local && c.info
            && (!proxiesOnly || c.proxy.kind != ProxyState::Kind::Ready)) {
            clips.push_back(c);
        }
    }
    if (clips.empty()) {
        return;
    }
    const std::size_t n = clips.size();
    say(proxiesOnly ? tr("Bringing proxies from the NAS…") : tr("Copying from the NAS…"));
    m_busyRow->show();
    send(CopiesCommand {what, std::move(clips), m_state.roots},
        proxiesOnly ? tr("Bringing %1 %2 here").arg(n).arg(plural(n, tr("proxy"), tr("proxies")))
                    : tr("Copying %1 %2 here").arg(n).arg(plural(n, tr("clip"), tr("clips"))));
}

void LibraryPage::confirmDehydrate()
{
    std::vector<Clip> clips;
    for (const Clip &c : m_state.clips) {
        if (m_state.selected.contains(c.path) && m_state.roots.onNas(c.path) && here(c)) {
            clips.push_back(c);
        }
    }
    if (clips.empty()) {
        return;
    }
    const std::uint64_t bytes = library::hydrate::localBytes(clips, m_state.roots);
    auto *box = new QMessageBox(QMessageBox::Warning, tr("Remove local copies?"),
        tr("%1 %2, %3. The originals stay on the NAS, and they can be copied down again any time. Rendered "
           "overlays "
           "are kept.")
            .arg(clips.size())
            .arg(plural(clips.size(), tr("clip"), tr("clips")), gb(bytes)),
        QMessageBox::Cancel, this);
    box->setAttribute(Qt::WA_DeleteOnClose);
    QPushButton *remove = box->addButton(tr("Remove"), QMessageBox::DestructiveRole);
    connect(box, &QMessageBox::finished, this, [this, box, remove, clips = std::move(clips)] {
        if (box->clickedButton() != remove || m_state.busy) {
            return;
        }
        const std::size_t n = clips.size();
        send(CopiesCommand {Copies::Dehydrate, clips, m_state.roots},
            tr("Removing %1 local %2").arg(n).arg(plural(n, tr("copy"), tr("copies"))));
    });
    box->open();
}

std::optional<QString> LibraryPage::filmstripTip(int row)
{
    if (row < 0 || row >= m_model->rowCount()) {
        return std::nullopt;
    }
    const Clip &clip = m_model->clipAt(row);
    const double seconds = clip.info ? clip.info->durationSeconds.value_or(0.0) : 0.0;
    if (seconds <= 0) {
        return std::nullopt;
    }
    const auto made = m_stripsMade.constFind(clip.path);
    if (made != m_stripsMade.cend()) {
        if (!*made) {
            return std::nullopt;
        }
        // Half size: eight 16:9 frames at 45 px high.
        return QStringLiteral("<img src=\"%1\" width=\"%2\" height=\"%3\">")
            .arg((*made)->toHtmlEscaped())
            .arg(library::thumbs::StripFrames * 80)
            .arg(library::thumbs::Height / 2);
    }
    if (!m_stripsAsked.contains(clip.path)) {
        m_stripsAsked.insert(clip.path);
        m_strips->ask({clip.path, clip.framesFrom(), seconds});
    }
    return tr("Making a filmstrip…");
}

} // namespace ghostrun::app
