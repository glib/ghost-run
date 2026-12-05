#include "app/trackspage.h"

#include "app/appearance.h"
#include "app/dialogs.h"
#include "app/settingsdialog.h"
#include "app/shared.h"
#include "app/trackchart.h"
#include "app/tracksstate.h"
#include "library/store.h"
#include "library/strava.h"
#include "timer/edit.h"
#include "timer/timing.h"

#include <KActionMenu>
#include <KColorScheme>
#include <KMessageWidget>
#include <QAction>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QPushButton>
#include <QSplitter>
#include <QStyle>
#include <QTableWidget>
#include <QToolButton>
#include <QVBoxLayout>
#include <algorithm>

namespace ghostrun::app {

using library::Library;
using timer::BoardRow;
using timer::RunStatus;
using namespace trackspage;

namespace {

/// What a board cell's colour says.
enum class Look : std::uint8_t { Plain, Good, Warning, Muted, Fastest };

QLabel *label(QWidget *parent, bool rich = false)
{
    auto *l = new QLabel(parent);
    l->setWordWrap(true);
    l->setTextFormat(rich ? Qt::RichText : Qt::PlainText);
    l->setTextInteractionFlags(Qt::TextSelectableByMouse);
    return l;
}

QColor colour(Look look, const QWidget *on)
{
    const KColorScheme scheme(QPalette::Active, KColorScheme::View);
    switch (look) {
    case Look::Good:
        return scheme.foreground(KColorScheme::PositiveText).color();
    case Look::Warning:
        return scheme.foreground(KColorScheme::NeutralText).color();
    case Look::Muted:
        return scheme.foreground(KColorScheme::InactiveText).color();
    case Look::Fastest:
        return fastest(on);
    case Look::Plain:
        break;
    }
    return {};
}

} // namespace

TracksPage::TracksPage(Shared *shared, QWidget *parent)
    : QWidget(parent)
    , m_shared(shared)
{
    build();
    connect(m_shared, &Shared::changed, this, [this](Shared::Change change) {
        using enum Shared::Change;
        if (change == Settings || change == Strava || change == Catalog || change == Runs) {
            reload();
        }
    });
    reload();
}

void TracksPage::build()
{
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    const int gap = style()->pixelMetric(QStyle::PM_LayoutHorizontalSpacing);

    m_banner = new KMessageWidget(this);
    m_banner->setMessageType(KMessageWidget::Information);
    m_banner->setWordWrap(true);
    m_banner->setCloseButtonVisible(false);
    auto *choose = new QAction(tr("Choose database…"), m_banner);
    auto *create = new QAction(tr("New database…"), m_banner);
    m_banner->addAction(choose);
    m_banner->addAction(create);
    m_banner->hide();
    layout->addWidget(m_banner);

    // The courses on the left, ridden most lately first; the picked one on the right.
    auto *split = new QSplitter(Qt::Horizontal, this);
    m_body = split;
    auto *side = new QWidget(split);
    auto *sideLayout = new QVBoxLayout(side);
    sideLayout->setContentsMargins(0, 0, 0, 0);
    sideLayout->setSpacing(0);
    auto *sideTitle = heading(tr("Ridden most lately"), side);
    sideTitle->setContentsMargins(gap, gap, gap, gap / 2);
    sideLayout->addWidget(sideTitle);
    m_list = new QListWidget(side);
    m_list->setAccessibleName(tr("Courses"));
    m_list->setFrameShape(QFrame::NoFrame);
    m_list->setMinimumWidth(fontMetrics().averageCharWidth() * 26);
    m_list->setWordWrap(true);
    m_list->setTextElideMode(Qt::ElideRight);
    sideLayout->addWidget(m_list, 1);

    auto *main = new QWidget(split);
    auto *v = new QVBoxLayout(main);
    v->setContentsMargins(gap, gap, gap, 0);
    m_summary = label(main);
    QFont bold = m_summary->font();
    bold.setBold(true);
    m_summary->setFont(bold);
    v->addWidget(m_summary);
    m_segment = label(main);
    dim(m_segment);
    v->addWidget(m_segment);

    auto *stats = new QHBoxLayout;
    stats->setSpacing(24);
    m_pb = label(main, true);
    m_latest = label(main, true);
    m_target = label(main, true);
    for (QLabel *l : {m_pb, m_latest, m_target}) {
        l->setWordWrap(false);
    }
    stats->addWidget(m_pb);
    stats->addWidget(m_latest);
    stats->addWidget(m_target);
    stats->addStretch();
    v->addLayout(stats);
    m_chart = new trackchart::Widget(main);
    v->addWidget(m_chart);
    m_legend = label(main, true);
    dim(m_legend);
    v->addWidget(m_legend);
    m_gaps = label(main, true);
    v->addWidget(m_gaps);

    // The toolbar's actions: the course's target, then what to do with the ticked runs.
    m_targetAction = new QAction(QIcon::fromTheme(QStringLiteral("flag")), tr("Target…"), this);
    m_targetAction->setToolTip(tr("Set a lap time to chase on this course"));
    m_separator = new QAction(this);
    m_separator->setSeparator(true);
    m_moveTo = new QAction(QIcon::fromTheme(QStringLiteral("go-jump")), tr("Move to Course…"), this);
    m_moveTo->setToolTip(tr("Move the ticked runs to another course"));
    m_ignore = new QAction(QIcon::fromTheme(QStringLiteral("view-hidden")), tr("Ignore"), this);
    m_ignore->setToolTip(
        tr("Leave the ticked runs out of best and optimal laps (they stay in the database)"));
    m_include = new QAction(QIcon::fromTheme(QStringLiteral("view-visible")), tr("Count Again"), this);
    m_include->setToolTip(tr("Count the ticked runs in best and optimal laps again"));
    m_render = new QAction(QIcon::fromTheme(QStringLiteral("media-record")), tr("Render Overlays"), this);
    m_render->setToolTip(tr("Render the ticked runs' timer overlays (in Jobs)"));
    m_toResolve = new KActionMenu(QIcon::fromTheme(QStringLiteral("document-send")), tr("Resolve"), this);
    m_toResolve->setPopupMode(QToolButton::InstantPopup);
    m_toResolve->setToolTip(tr("Send the ticked runs to Resolve"));
    m_toResolve->menu()->setToolTipsVisible(true);
    m_toResolve->menu()
        ->addAction(tr("Add to Open Timeline"), this,
            [this] { m_shared->sendToResolve(ResolveTarget::Timeline, ticked()); })
        ->setToolTip(tr("Put each overlay on the track above its clip in Resolve's current timeline, adding "
                        "clips that aren't there yet at its end"));
    m_toResolve->menu()
        ->addAction(tr("New Resolve Project…"), this,
            [this] { m_shared->sendToResolve(ResolveTarget::NewProject, ticked()); })
        ->setToolTip(
            tr("Start a Resolve project with these runs back to back (clips on V1, overlays on V2)"));
    m_remove = new QAction(QIcon::fromTheme(QStringLiteral("edit-delete")), tr("Delete…"), this);
    m_remove->setToolTip(tr("Delete the ticked runs from the run database"));
    m_remove->setShortcut(QKeySequence::Delete);
    m_remove->setShortcutContext(Qt::WidgetWithChildrenShortcut);
    addAction(m_remove);
    m_selected = label(main);
    dim(m_selected);
    v->addWidget(m_selected);

    m_board = new QTableWidget(main);
    m_board->setAccessibleName(tr("Runs on this course"));
    m_board->setSelectionMode(QAbstractItemView::NoSelection);
    m_board->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_board->setShowGrid(false);
    m_board->setAlternatingRowColors(true);
    m_board->setContextMenuPolicy(Qt::ActionsContextMenu);
    m_board->verticalHeader()->hide();
    m_board->horizontalHeader()->setStretchLastSection(true);
    m_board->setMinimumHeight(160);
    v->addWidget(m_board, 1);

    split->addWidget(side);
    split->addWidget(main);
    split->setStretchFactor(1, 1);
    split->setCollapsible(0, false);
    split->setCollapsible(1, false);
    split->setHandleWidth(1);
    layout->addWidget(split, 1);
    for (QAction *a :
        {m_moveTo, m_ignore, m_include, m_render, static_cast<QAction *>(m_toResolve), m_remove}) {
        m_board->addAction(a);
    }
    connect(
        choose, &QAction::triggered, this, [this] { SettingsDialog::chooseDatabase(m_shared, this, false); });
    connect(
        create, &QAction::triggered, this, [this] { SettingsDialog::chooseDatabase(m_shared, this, true); });
    connect(m_list, &QListWidget::currentItemChanged, this, [this](QListWidgetItem *item) {
        if (!m_filling && item != nullptr) {
            pick(item->data(Qt::UserRole).toString());
        }
    });
    connect(m_board, &QTableWidget::itemChanged, this, [this](QTableWidgetItem *item) {
        if (!m_filling && item->column() == 0) {
            tick(item->data(Qt::UserRole).toString(), item->checkState() == Qt::Checked);
        }
    });
    connect(m_targetAction, &QAction::triggered, this, [this] { askTarget(); });
    connect(m_moveTo, &QAction::triggered, this, [this] { moveTicked(); });
    connect(m_ignore, &QAction::triggered, this, [this] { ignoreTicked(); });
    connect(m_include, &QAction::triggered, this, [this] { countTicked(); });
    connect(m_render, &QAction::triggered, this, [this] { m_shared->renderRuns(ticked()); });
    connect(m_remove, &QAction::triggered, this, [this] { askDelete(); });
    refreshActions();
}

void TracksPage::reload()
{
    m_ticked.clear();
    m_db.reset();
    m_segments.clear();
    const auto &path = m_shared->settings().runDatabase;
    std::optional<QString> problem;
    if (!path) {
        problem
            = tr("Choose your run database (timer_db.yaml), or start a new one. It holds your courses and "
                 "runs; the Resolve script uses the same file.");
    } else if (auto db = timer::TimerDatabase::load(*path)) {
        m_db = std::move(*db);
    } else {
        problem = tr("The run database couldn't be read: %1").arg(db.error().message);
    }
    m_banner->setText(problem.value_or(QString()));
    m_banner->setVisible(problem.has_value());
    if (m_db) {
        m_course = pickCourse(*m_db, m_course, QDateTime::currentDateTimeUtc());
        // Each course's Strava segment line, when its runs match one.
        if (auto library = Library::openDefault()) {
            auto index = library::strava::index(*library);
            auto clips = library->clips();
            if (index && clips && !index->activities.empty()) {
                const auto learnt = library::strava::learn(*index, *m_db, *clips);
                for (const timer::Course &c : m_db->courses) {
                    if (const auto segment = learnt.segment(*index, c.id)) {
                        m_segments.insert(c.id, segmentLine(segment->first, segment->second));
                    }
                }
            }
        }
    }
    refresh();
}

QStringList TracksPage::courses() const
{
    QStringList out;
    for (int i = 0; i < m_list->count(); ++i) {
        out << m_list->item(i)->data(Qt::UserRole).toString();
    }
    return out;
}

void TracksPage::pick(const QString &courseId)
{
    if (m_course == courseId) {
        return;
    }
    m_course = courseId;
    m_ticked.clear();
    refresh();
}

void TracksPage::tick(const QString &runId, bool on)
{
    const bool changed = on ? !m_ticked.contains(runId) : m_ticked.contains(runId);
    if (!changed) {
        return;
    }
    if (on) {
        m_ticked.insert(runId);
    } else {
        m_ticked.remove(runId);
    }
    // Keep the board's box in step when ticked from outside it.
    m_filling = true;
    for (int r = 0; r < m_board->rowCount(); ++r) {
        if (auto *item = m_board->item(r, 0);
            item != nullptr && item->data(Qt::UserRole).toString() == runId) {
            item->setCheckState(on ? Qt::Checked : Qt::Unchecked);
        }
    }
    m_filling = false;
    refreshActions();
}

QStringList TracksPage::ticked() const
{
    QStringList ids(m_ticked.begin(), m_ticked.end());
    ids.sort();
    return ids;
}

void TracksPage::editTicked(
    const QString &done, const std::function<Result<void>(timer::TimerDatabase &)> &change)
{
    if (m_ticked.isEmpty()) {
        return;
    }
    // A successful edit tells every page, this one too, which reloads.
    if (auto result = dialogs::edit<void>(m_shared, change); !result) {
        say(result.error().message, true);
        return;
    }
    say(tr("%1 Saved; the previous version is in the backups folder beside it.").arg(done));
}

void TracksPage::ignoreTicked()
{
    const QStringList ids = ticked();
    editTicked(tr("Ignored %1.").arg(count(static_cast<std::size_t>(ids.size()))),
        [ids](timer::TimerDatabase &db) { return timer::edit::setIgnored(db, ids, true); });
}

void TracksPage::countTicked()
{
    const QStringList ids = ticked();
    editTicked(tr("%1 counted again.").arg(count(static_cast<std::size_t>(ids.size()))),
        [ids](timer::TimerDatabase &db) { return timer::edit::setIgnored(db, ids, false); });
}

void TracksPage::deleteTicked()
{
    const QStringList ids = ticked();
    editTicked(tr("Deleted %1.").arg(count(static_cast<std::size_t>(ids.size()))),
        [ids](timer::TimerDatabase &db) { return timer::edit::deleteRuns(db, ids); });
}

void TracksPage::askDelete()
{
    const QStringList ids = ticked();
    if (ids.isEmpty()) {
        return;
    }
    dialogs::ask(this, tr("Delete %1?").arg(count(static_cast<std::size_t>(ids.size()))),
        tr("%1\n\nThey're removed from the database (a backup of it is kept). The clips aren't touched. To "
           "keep a "
           "run but leave it out of best laps, use Ignore.")
            .arg(ids.join(QStringLiteral(", "))),
        tr("Delete"), nullptr, nullptr, [this] { deleteTicked(); });
}

void TracksPage::moveTicked()
{
    dialogs::moveRuns(m_shared, this, ticked(), m_course,
        [this](const Result<QString> &result) { say(result ? *result : result.error().message, !result); });
}

void TracksPage::setTarget(const QString &text)
{
    if (!m_course) {
        return;
    }
    const auto parsed = parseTarget(text);
    if (!parsed) {
        say(parsed.error().message, true);
        return;
    }
    auto library = Library::openDefault();
    if (!library) {
        say(tr("Library could not be opened: %1").arg(library.error().message), true);
        return;
    }
    if (auto saved = library->setTarget(*m_course, *parsed); !saved) {
        say(saved.error().message, true);
        return;
    }
    say(*parsed ? tr("Target set: %1.").arg(time(**parsed)) : tr("Target cleared."));
    refresh();
}

void TracksPage::askTarget()
{
    if (!m_course) {
        return;
    }
    auto *entry = new QLineEdit;
    entry->setPlaceholderText(QStringLiteral("2:31.4"));
    entry->setAccessibleName(tr("Target lap time"));
    if (auto library = Library::openDefault()) {
        if (auto current = library->target(*m_course); current && *current) {
            entry->setText(time(**current));
        }
    }
    dialogs::ask(this, tr("Target lap time"),
        tr("The time you're chasing on this course. Leave it empty for none."), tr("Save"), entry, entry,
        [this, entry] { setTarget(entry->text()); });
}

void TracksPage::refresh()
{
    const bool have = m_db.has_value();
    m_body->setVisible(have);
    if (!have) {
        m_filling = true;
        m_list->clear();
        m_board->setRowCount(0);
        m_filling = false;
        refreshActions();
        return;
    }
    const QDateTime now = QDateTime::currentDateTimeUtc();
    const auto order = timer::tracks::riddenMost(*m_db, now);

    m_filling = true;
    m_list->clear();
    for (const auto &c : order) {
        const QString detail = courseDetail(c);
        auto *item = new QListWidgetItem(QStringLiteral("%1\n%2").arg(c.course.name, detail), m_list);
        item->setData(Qt::UserRole, c.course.id);
        item->setData(Qt::AccessibleTextRole, QStringLiteral("%1, %2").arg(c.course.name, detail));
        item->setSizeHint(QSize(0, m_list->fontMetrics().height() * 2 + 14));
        if (m_course == c.course.id) {
            m_list->setCurrentItem(item);
        }
    }
    m_filling = false;

    const auto course = std::ranges::find_if(
        m_db->courses, [&](const timer::Course &c) { return m_course && c.id == *m_course; });
    const bool any = course != m_db->courses.end();
    m_targetAction->setEnabled(any);
    for (QWidget *w : {static_cast<QWidget *>(m_segment), static_cast<QWidget *>(m_pb),
             static_cast<QWidget *>(m_latest), static_cast<QWidget *>(m_target),
             static_cast<QWidget *>(m_chart), static_cast<QWidget *>(m_legend),
             static_cast<QWidget *>(m_gaps), static_cast<QWidget *>(m_board)}) {
        w->setVisible(any);
    }
    if (!any) {
        m_summary->setText(tr("No courses yet: add one with New… in the Library's Courses panel."));
        m_ticked.clear();
        refreshActions();
        return;
    }

    const timer::CourseBoard board = timer::courseBoard(*course, m_db->runs);
    m_summary->setText(summaryText(board));
    const QString segment = m_segments.value(course->id);
    m_segment->setText(segment);
    m_segment->setVisible(!segment.isEmpty());

    std::optional<double> target;
    if (auto library = Library::openDefault()) {
        target = library->target(course->id).value_or(std::nullopt);
    }
    const auto summary
        = std::ranges::find_if(order, [&](const auto &c) { return c.course.id == course->id; });
    const timer::tracks::CourseSummary *s = summary != order.end() ? &*summary : nullptr;
    m_pb->setText(pbText(s, now));
    m_latest->setText(latestText(s));
    m_latest->setVisible(!m_latest->text().isEmpty());
    m_target->setText(targetText(target, s));
    m_gaps->setText(gapsText(timer::tracks::sectorGaps(board, m_db->runs)));
    m_gaps->setVisible(!m_gaps->text().isEmpty());

    auto points = timer::tracks::history(board, m_db->runs);
    const bool hasPoints = !points.empty();
    const auto colours = trackchart::page(palette());
    m_legend->setText(tr("<font color=\"%1\">●</font> each counted run&nbsp;&nbsp;&nbsp; "
                         "<font color=\"%2\">——</font> personal best%3")
            .arg(colours.run.name(), colours.accent.name(),
                target ? tr("&nbsp;&nbsp;&nbsp; - - target") : QString()));
    m_chart->setRuns(std::move(points), target);
    m_chart->setVisible(hasPoints);
    m_legend->setVisible(hasPoints);

    // Ticks only of runs still on this board.
    QSet<QString> onBoard;
    for (const BoardRow &r : board.rows) {
        onBoard.insert(r.runId);
    }
    m_ticked.intersect(onBoard);
    fillBoard(board);
    refreshActions();
}

void TracksPage::fillBoard(const timer::CourseBoard &board)
{
    m_filling = true;
    const auto sectors = static_cast<int>(std::max<std::int64_t>(board.course.sectorCount, 0));
    QStringList headers {tr("#"), tr("Lap"), tr("Δ best")};
    for (int i = 1; i <= sectors; ++i) {
        headers << QStringLiteral("S%1").arg(i);
    }
    headers << tr("Ridden") << tr("Run") << tr("Clip") << QString();
    m_board->clear();
    m_board->setColumnCount(static_cast<int>(headers.size()));
    m_board->setHorizontalHeaderLabels(headers);
    m_board->setRowCount(static_cast<int>(board.rows.size()));
    const int when = 3 + sectors;
    for (int r = 0; r < static_cast<int>(board.rows.size()); ++r) {
        const BoardRow &row = board.rows[static_cast<std::size_t>(r)];
        const bool muted = row.status == RunStatus::Ignored || row.status == RunStatus::NotCommitted;
        const auto put
            = [&](int column, const QString &text, Look look = Look::Plain, const QString &tip = {}) {
                  auto *item = new QTableWidgetItem(text);
                  item->setFlags(Qt::ItemIsEnabled);
                  if (look != Look::Plain) {
                      item->setForeground(colour(look, m_board));
                  }
                  if (!tip.isEmpty()) {
                      item->setToolTip(tip);
                  }
                  m_board->setItem(r, column, item);
                  return item;
              };
        auto *rank = put(0, row.rank ? QString::number(*row.rank) : QString());
        rank->setFlags(Qt::ItemIsEnabled | Qt::ItemIsUserCheckable);
        rank->setCheckState(m_ticked.contains(row.runId) ? Qt::Checked : Qt::Unchecked);
        rank->setData(Qt::UserRole, row.runId);
        rank->setData(Qt::AccessibleTextRole, tr("Select run %1").arg(row.runId));
        put(1, row.lapSeconds ? time(*row.lapSeconds) : QString(), muted ? Look::Muted : Look::Plain);
        QString delta;
        Look deltaLook = Look::Plain;
        if (row.deltaBest) {
            if (row.rank == 1U) {
                deltaLook = Look::Good;
                delta = *row.deltaBest == 0 ? tr("best") : timer::formatDelta(*row.deltaBest);
            } else {
                delta = timer::formatDelta(*row.deltaBest);
            }
        }
        put(2, delta, deltaLook);
        for (int i = 0; i < sectors; ++i) {
            const auto at = static_cast<std::size_t>(i);
            const bool fastestHere = at < row.fastest.size() && row.fastest[at];
            const auto value = at < row.sectors.size() ? row.sectors[at] : std::nullopt;
            put(3 + i, value ? time(*value) : QString(),
                fastestHere ? Look::Fastest : (muted ? Look::Muted : Look::Plain),
                fastestHere ? tr("Fastest time for this sector") : QString());
        }
        put(when, row.when);
        put(when + 1, row.runId);
        put(when + 2, row.filename);
        switch (row.status) {
        case RunStatus::Counted:
            put(when + 3, QString());
            break;
        case RunStatus::Ignored:
            put(when + 3, tr("Ignored"), Look::Muted);
            break;
        case RunStatus::NotCommitted:
            put(when + 3, tr("Not committed"), Look::Muted);
            break;
        case RunStatus::Invalid:
            put(when + 3, tr("Markers need fixing: %1").arg(row.invalidReason), Look::Warning,
                row.invalidReason);
            break;
        }
    }
    m_board->resizeColumnsToContents();
    m_filling = false;
}

void TracksPage::refreshActions()
{
    const auto n = static_cast<std::size_t>(m_ticked.size());
    for (QAction *a :
        {m_moveTo, m_ignore, m_include, m_render, static_cast<QAction *>(m_toResolve), m_remove}) {
        a->setEnabled(n > 0);
    }
    m_selected->setText(
        n > 0 ? tr("%1 ticked").arg(count(n)) : tr("Tick runs to move, ignore, render or delete them."));
}

void TracksPage::say(const QString &text, bool error)
{
    m_status = text;
    m_shared->say(text, error ? Shared::Tone::Error : Shared::Tone::Info);
}

QString TracksPage::status() const
{
    return m_status;
}

QString TracksPage::summary() const
{
    return m_summary->text();
}

QString TracksPage::pb() const
{
    return m_pb->text();
}

QString TracksPage::latest() const
{
    return m_latest->text();
}

QString TracksPage::target() const
{
    return m_target->text();
}

QString TracksPage::gaps() const
{
    return m_gaps->text();
}

QString TracksPage::segment() const
{
    return m_segment->text();
}

int TracksPage::rows() const
{
    return m_board->rowCount();
}

QString TracksPage::cell(int row, int column) const
{
    const auto *item = m_board->item(row, column);
    return item != nullptr ? item->text() : QString();
}

QList<QAction *> TracksPage::toolbarActions() const
{
    return {m_targetAction, m_separator, m_moveTo, m_ignore, m_include, m_render, m_toResolve, m_remove};
}

bool TracksPage::canReload() const
{
    return m_shared->settings().runDatabase.has_value();
}

void TracksPage::reloadPage()
{
    reload();
    say(tr("Reloaded."));
}

bool TracksPage::findInPage()
{
    return false;
}

} // namespace ghostrun::app
