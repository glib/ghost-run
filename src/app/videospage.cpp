#include "app/videospage.h"

#include "app/appearance.h"
#include "app/dialogs.h"
#include "app/libraryworker.h"
#include "app/resolveprojects.h"
#include "app/shared.h"
#include "app/videosstate.h"
#include "cards/cards.h"
#include "library/hydrate.h"
#include "library/kinds.h"
#include "library/organise.h"
#include "library/power.h"
#include "library/relink.h"
#include "library/shared.h"
#include "library/strava.h"

#include <KActionMenu>
#include <KSeparator>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDate>
#include <QDoubleSpinBox>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QPointer>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSplitter>
#include <QStackedWidget>
#include <QStyle>
#include <QTabBar>
#include <QTimer>
#include <QToolButton>
#include <QTreeWidget>
#include <QTreeWidgetItemIterator>
#include <QVBoxLayout>
#include <algorithm>
#include <utility>

namespace ghostrun::app {

using library::Clip;
using library::Library;
using library::videos::Card;
using library::videos::CardKind;
using library::videos::Item;
using library::videos::Status;
using library::videos::Video;
using namespace videospage;
using librarypage::plural;

namespace {

constexpr const char *TaskKey = "videos";

QLabel *label(const QString &text, QWidget *parent)
{
    auto *l = new QLabel(text, parent);
    l->setWordWrap(true);
    l->setTextFormat(Qt::PlainText);
    return l;
}

QToolButton *iconButton(const char *icon, const QString &tip, QWidget *parent)
{
    auto *b = new QToolButton(parent);
    b->setIcon(QIcon::fromTheme(QString::fromLatin1(icon)));
    b->setToolTip(tip);
    b->setAccessibleName(tip);
    b->setAutoRaise(true);
    return b;
}

} // namespace

/// What a job off the UI thread sends back.
struct VideosPage::Reply {
    enum class Kind : std::uint8_t {
        /// Text for the footer; then reload.
        Done,
        /// A video linked: show it.
        Linked,
        Error,
        /// After publishing: the clips whose local copies can go, and what
        /// the read-back said first.
        Freeable,
        /// A step of a longer job; more replies follow.
        Progress,
        /// What bringing back a project's footage would do, to confirm.
        Plan,
    };
    Kind kind = Kind::Done;
    QString text;
    std::int64_t id = 0;
    std::vector<Clip> clips;
    std::shared_ptr<Found> found;
};

VideosPage::VideosPage(Shared *shared, QWidget *parent)
    : QWidget(parent)
    , m_shared(shared)
{
    // Resolve's projects first when they can be read: every timeline is
    // there, videos among them.
    const auto config = library::shared::Config::load();
    m_projectsView = config && config->has_value();
    build();
    // After the widget that saved is done with (it's rebuilt).
    connect(
        m_shared, &Shared::changed, this,
        [this](Shared::Change change) {
            using enum Shared::Change;
            switch (change) {
            case Videos:
            case Runs:
            case Settings:
            case Catalog:
                reload();
                break;
            case ShowVideo:
                if (const auto id = m_shared->takeVideoToShow()) {
                    m_selected = id;
                    m_picked.reset();
                    // A video may have no timeline yet: show it among the videos.
                    showProjects(false);
                    reload();
                }
                break;
            default:
                break;
            }
        },
        Qt::QueuedConnection);
    reload();
}

VideosPage::~VideosPage()
{
    // Waits for the jobs running: they post back to this page.
    m_runner.reset();
    m_reader.reset();
}

void VideosPage::build()
{
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    const int gap = style()->pixelMetric(QStyle::PM_LayoutHorizontalSpacing);

    // The toolbar's actions.
    m_newVideo = new QAction(QIcon::fromTheme(QStringLiteral("list-add")), tr("New Video…"), this);
    m_newVideo->setToolTip(
        tr("Start a video, then add its clips from the Library (Organise → Add to Video…), "
           "or make one of a kind"));
    m_newVideo->setShortcut(QKeySequence::New);
    m_newVideo->setShortcutContext(Qt::WidgetWithChildrenShortcut);
    addAction(m_newVideo);
    connect(m_newVideo, &QAction::triggered, this, [this] { newVideoDialog(); });
    // What works on the project open in Resolve, in a menu.
    m_resolveMenu = new KActionMenu(QIcon::fromTheme(QStringLiteral("document-send")), tr("Resolve"), this);
    m_resolveMenu->setToolTip(tr("The project open in Resolve"));
    m_resolveMenu->setPopupMode(QToolButton::InstantPopup);
    auto *menu = m_resolveMenu->menu();
    menu->setToolTipsVisible(true);
    menu->addAction(tr("Link Open Timeline"), this, [this] { linkOpenTimeline(); })
        ->setToolTip(tr("Make a video of the timeline open in Resolve, with the clips it uses"));
    menu->addAction(tr("Bring Back Footage…"), this, [this] { bringBackDialog(); })
        ->setToolTip(
            tr("For a project whose files have moved to the NAS: copy the clips it uses here and point "
               "Resolve at them"));

    auto *split = new QSplitter(Qt::Horizontal, this);
    split->setHandleWidth(1);
    auto *side = new QWidget(split);
    auto *sideLayout = new QVBoxLayout(side);
    sideLayout->setContentsMargins(0, 0, 0, 0);
    sideLayout->setSpacing(0);
    m_tabs = new QTabBar(side);
    m_tabs->setDocumentMode(true);
    m_tabs->setExpanding(true);
    m_tabs->setDrawBase(false);
    m_tabs->addTab(tr("Videos"));
    m_tabs->setTabToolTip(0, tr("Your videos"));
    m_tabs->addTab(tr("Projects"));
    m_tabs->setTabToolTip(1, tr("Resolve's projects and their timelines, read from Resolve's database"));
    m_tabs->setCurrentIndex(m_projectsView ? 1 : 0);
    connect(m_tabs, &QTabBar::currentChanged, this, [this](int index) { showProjects(index == 1); });
    sideLayout->addWidget(m_tabs);
    m_searchBox = new QLineEdit(side);
    m_searchBox->setPlaceholderText(tr("Find a video, project or timeline"));
    m_searchBox->setAccessibleName(tr("Find a video, project or timeline"));
    m_searchBox->setClearButtonEnabled(true);
    auto *searchRow = new QHBoxLayout;
    searchRow->setContentsMargins(gap / 2, gap / 2, gap / 2, gap / 2);
    searchRow->addWidget(m_searchBox);
    sideLayout->addLayout(searchRow);
    connect(m_searchBox, &QLineEdit::textChanged, this, &VideosPage::setSearch);
    m_list = new QTreeWidget(side);
    m_list->setObjectName(QStringLiteral("videos"));
    m_list->setAccessibleName(tr("Videos"));
    m_list->setMinimumWidth(fontMetrics().averageCharWidth() * 30);
    m_list->setFrameShape(QFrame::NoFrame);
    m_list->setHeaderHidden(true);
    m_list->setColumnCount(1);
    m_list->setTextElideMode(Qt::ElideRight);
    m_list->setUniformRowHeights(false);
    sideLayout->addWidget(m_list, 1);
    connect(m_list, &QTreeWidget::currentItemChanged, this, [this](QTreeWidgetItem *item) {
        if (m_filling || item == nullptr) {
            return;
        }
        const QStringList key = item->data(0, Qt::UserRole).toString().split(QLatin1Char('\t'));
        if (key.first() == QLatin1String("v")) {
            m_selected = key.value(1).toLongLong();
            m_picked.reset();
        } else {
            m_picked = std::pair {key.value(1), key.value(2)};
        }
        showDetail();
    });
    connect(m_list, &QTreeWidget::itemExpanded, this, [this](QTreeWidgetItem *item) {
        if (!m_filling) {
            m_expanded.insert(item->data(0, Qt::UserRole).toString().section(QLatin1Char('\t'), 1));
        }
    });
    connect(m_list, &QTreeWidget::itemCollapsed, this, [this](QTreeWidgetItem *item) {
        if (!m_filling) {
            m_expanded.remove(item->data(0, Qt::UserRole).toString().section(QLatin1Char('\t'), 1));
        }
    });
    m_note = label(QString(), side);
    m_note->setContentsMargins(gap, gap / 2, gap, gap / 2);
    dim(m_note);
    m_note->hide();
    sideLayout->addWidget(m_note);

    m_stack = new QStackedWidget(split);
    auto *empty = label(
        tr("No videos yet. Tick clips in the Library and choose Organise → Add to video…, or start one "
           "here with New video…. Resolve's projects are under Projects once the shared catalog is "
           "connected: pick a timeline and choose Make it a video. For a project whose footage has moved "
           "to the NAS, open it in Resolve and choose Resolve → Bring back footage…."),
        m_stack);
    empty->setAlignment(Qt::AlignCenter);
    empty->setContentsMargins(gap * 4, gap * 4, gap * 4, gap * 4);
    dim(empty);
    m_stack->addWidget(empty);
    auto *detailPage = new QWidget(m_stack);
    auto *detailLayout = new QVBoxLayout(detailPage);
    detailLayout->setContentsMargins(0, 0, 0, 0);
    m_scroll = new QScrollArea(detailPage);
    m_scroll->setWidgetResizable(true);
    m_scroll->setFrameShape(QFrame::NoFrame);
    detailLayout->addWidget(m_scroll, 1);
    // The video's buttons, kept in view under its details however far they scroll.
    m_bar = new QWidget(detailPage);
    new QHBoxLayout(m_bar);
    m_bar->layout()->setContentsMargins(gap, gap / 2, gap, gap / 2);
    detailLayout->addWidget(new KSeparator(detailPage));
    detailLayout->addWidget(m_bar);
    m_stack->addWidget(detailPage);
    split->setStretchFactor(1, 1);
    layout->addWidget(split, 1);
}

void VideosPage::reload()
{
    struct Read {
        std::vector<Video> videos;
        std::vector<Clip> clips;
        library::videos::Usage usage;
        std::set<std::int64_t> readBack;
    };
    auto read = []() -> Result<Read> {
        GR_LET(library, Library::openDefault());
        GR_LET(videos, library::videos::videos(library));
        GR_LET(clips, library.clips());
        GR_LET(usage, library::videos::usage(library));
        GR_LET(readBack, library::videos::readBack(library));
        return Read {std::move(videos), std::move(clips), std::move(usage), std::move(readBack)};
    }();
    if (!read) {
        say(tr("The catalog couldn't be read: %1").arg(read.error().message), true);
        return;
    }
    auto &[videos, clips, usage, readBack] = *read;
    m_clips.clear();
    for (Clip &c : clips) {
        m_clips.insert(library::organise::key(c), std::move(c));
    }
    const auto db = dialogs::load(m_shared);
    m_runs = db ? countedRuns(*db) : QHash<QString, librarypage::RunInfo> {};
    m_kinds.clear();
    for (const auto &k : library::kinds::all(m_shared->settings().kindsFolder).first) {
        m_kinds.insert(k.id, k.name);
    }
    m_usage = std::move(usage);
    m_readBack = std::move(readBack);
    m_videos = std::move(videos);
    if (!m_selected || std::ranges::none_of(m_videos, [&](const Video &v) { return v.id == *m_selected; })) {
        m_selected = m_videos.empty() ? std::nullopt : std::optional(m_videos.front().id);
    }
    fillList();
    showDetail();
    readResolve();
}

QStringList VideosPage::listed() const
{
    QStringList out;
    for (QTreeWidgetItemIterator it(m_list); *it != nullptr; ++it) {
        const QTreeWidgetItem *item = *it;
        if (item->parent() == nullptr || item->parent()->isExpanded()) {
            out << (item->parent() != nullptr ? QStringLiteral("  ") : QString()) + item->text(0);
        }
    }
    return out;
}

void VideosPage::showProjects(bool on)
{
    if (m_projectsView == on) {
        return;
    }
    m_projectsView = on;
    m_tabs->setCurrentIndex(on ? 1 : 0);
    fillList();
}

void VideosPage::select(std::int64_t id)
{
    m_selected = id;
    fillList();
    showDetail();
}

void VideosPage::setSearch(const QString &text)
{
    m_search = text.trimmed().toLower();
    fillList();
}

void VideosPage::fillList()
{
    m_filling = true;
    m_list->clear();
    if (m_projectsView) {
        fillProjects();
    } else {
        fillVideos();
    }
    m_note->setText(m_resolveNote);
    m_note->setVisible(m_projectsView && !m_resolveNote.isEmpty());
    m_filling = false;
}

namespace {

/// A sidebar row: a title, a dim line under it, and what picking it shows.
QTreeWidgetItem *row(const QString &title, const QString &line, const QString &key, const QString &tooltip)
{
    auto *item = new QTreeWidgetItem({line.isEmpty() ? title : title + QLatin1Char('\n') + line});
    item->setData(0, Qt::UserRole, key);
    item->setToolTip(0, tooltip);
    return item;
}

QString videoKey(std::int64_t id)
{
    return QStringLiteral("v\t%1").arg(id);
}

} // namespace

void VideosPage::fillVideos()
{
    m_list->setRootIsDecorated(false);
    for (const Video &v : m_videos) {
        if (!matches(m_search, {v.title, v.project.value_or(QString()), v.timeline.value_or(QString())})) {
            continue;
        }
        QString line = listLine(v, m_kinds);
        if (const auto *r = rowOf(v.id); r != nullptr && v.status != Status::Published) {
            line += QStringLiteral(" · ") + r->footage.text();
        }
        auto *item = row(v.title, line, videoKey(v.id), v.title);
        m_list->addTopLevelItem(item);
        if (m_selected == v.id && !m_picked) {
            m_list->setCurrentItem(item);
        }
    }
}

std::vector<const resolveprojects::Row *> VideosPage::projectRows(const QString &project) const
{
    std::vector<const resolveprojects::Row *> out;
    if (m_resolve) {
        for (const auto &r : m_resolve->rows) {
            if (r.project == project) {
                out.push_back(&r);
            }
        }
    }
    return out;
}

const resolveprojects::Row *VideosPage::rowOf(std::int64_t video) const
{
    if (!m_resolve) {
        return nullptr;
    }
    const auto it = std::ranges::find_if(m_resolve->rows, [&](const auto &r) { return r.video == video; });
    return it == m_resolve->rows.end() ? nullptr : &*it;
}

std::pair<QString, QString> VideosPage::timelineText(const resolveprojects::Row &r) const
{
    const auto v = std::ranges::find_if(m_videos, [&](const Video &video) { return r.video == video.id; });
    if (v != m_videos.end()) {
        return {v->title, tr("Video · %1").arg(library::videos::label(v->status))};
    }
    QStringList parts {resolveprojects::when(r.modified), r.footage.text()};
    parts.removeAll(QString());
    return {r.timeline, parts.join(QStringLiteral(" · "))};
}

void VideosPage::fillProjects()
{
    m_list->setRootIsDecorated(true);
    if (!m_resolve) {
        return;
    }
    QStringList order;
    for (const auto &r : m_resolve->rows) {
        if (!order.contains(r.project)) {
            order << r.project;
        }
    }
    const auto keyOf = [](const resolveprojects::Row &r) {
        return r.video ? videoKey(*r.video) : QStringLiteral("r\t%1\t%2").arg(r.project, r.timeline);
    };
    const auto isShown = [this](const resolveprojects::Row &r) {
        if (m_picked) {
            return m_picked->first == r.project && m_picked->second == r.timeline;
        }
        return r.video.has_value() && m_selected == r.video;
    };
    for (const QString &project : order) {
        const auto rows = projectRows(project);
        std::vector<std::pair<QString, QString>> texts;
        texts.reserve(rows.size());
        for (const auto *r : rows) {
            texts.push_back(timelineText(*r));
        }
        const bool projectHit = matches(m_search, {project});
        std::vector<std::size_t> hits;
        for (std::size_t i = 0; i < rows.size(); ++i) {
            if (matches(m_search, {rows.at(i)->timeline, texts.at(i).first})) {
                hits.push_back(i);
            }
        }
        if (!projectHit && hits.empty()) {
            continue;
        }
        if (rows.size() == 1) {
            const auto *r = rows.front();
            const auto &[title, what] = texts.front();
            const QString line = r->video ? QStringLiteral("%1: %2").arg(what, title)
                : r->timeline == project  ? what
                                          : QStringLiteral("%1 · %2").arg(r->timeline, what);
            auto *item = row(project, line, keyOf(*r), tr("%1 in %2").arg(r->timeline, project));
            m_list->addTopLevelItem(item);
            if (isShown(*r)) {
                m_list->setCurrentItem(item);
            }
            continue;
        }
        const auto videos = static_cast<std::size_t>(
            std::ranges::count_if(rows, [](const auto *r) { return r->video.has_value(); }));
        std::optional<std::int64_t> modified;
        for (const auto *r : rows) {
            modified = std::max(modified, r->modified);
        }
        QStringList line {resolveprojects::when(modified), tr("%1 timelines").arg(rows.size())};
        if (videos > 0) {
            line << QStringLiteral("%1 %2").arg(videos).arg(plural(videos, tr("video"), tr("videos")));
        }
        line.removeAll(QString());
        auto *parent
            = row(project, line.join(QStringLiteral(" · ")), QStringLiteral("p\t%1\t").arg(project), project);
        m_list->addTopLevelItem(parent);
        if (m_picked && m_picked->first == project && m_picked->second.isEmpty()) {
            m_list->setCurrentItem(parent);
        }
        const bool searching = !m_search.isEmpty() && !projectHit;
        for (std::size_t i = 0; i < rows.size(); ++i) {
            if (searching && std::ranges::find(hits, i) == hits.end()) {
                continue;
            }
            const auto *r = rows.at(i);
            auto *child = row(
                texts.at(i).first, texts.at(i).second, keyOf(*r), tr("%1 in %2").arg(r->timeline, project));
            parent->addChild(child);
            if (isShown(*r)) {
                m_expanded.insert(project);
                m_list->setCurrentItem(child);
            }
        }
        parent->setExpanded(searching || m_expanded.contains(project));
    }
}

Video *VideosPage::shownForEdit()
{
    const auto it = std::ranges::find_if(m_videos, [&](const Video &v) { return m_selected == v.id; });
    return it == m_videos.end() ? nullptr : &*it;
}

const Video *VideosPage::shown() const
{
    const auto it = std::ranges::find_if(m_videos, [&](const Video &v) { return m_selected == v.id; });
    return it == m_videos.end() ? nullptr : &*it;
}

void VideosPage::showDetail()
{
    // The same video again (after its own save, or a reload): not rebuilt
    // while someone is in its form, and kept scrolled where it was.
    const Video *again = m_picked ? nullptr : shown();
    const bool same = again != nullptr && m_detailId == again->id;
    if (QWidget *old = m_scroll->widget();
        same && old != nullptr && old->isAncestorOf(QApplication::focusWidget())) {
        return;
    }
    const int scrolled = same ? m_scroll->verticalScrollBar()->value() : 0;
    m_detailId.reset();
    // The old ones go once whatever signal led here is done with them.
    if (QWidget *old = m_scroll->takeWidget()) {
        old->hide();
        old->deleteLater();
    }
    while (QLayoutItem *item = m_bar->layout()->takeAt(0)) {
        if (QWidget *w = item->widget()) {
            w->hide();
            w->deleteLater();
        }
        delete item;
    }
    m_resolveLine = nullptr;
    m_resolveMenu->setEnabled(!m_busy);
    if (m_picked) {
        const auto [project, timeline] = *m_picked;
        if (timeline.isEmpty() && !projectRows(project).empty()) {
            m_stack->setCurrentIndex(1);
            showProject(project);
            return;
        }
        const resolveprojects::Row *r = nullptr;
        if (m_resolve) {
            const auto it = std::ranges::find_if(m_resolve->rows,
                [&](const auto &row) { return row.project == project && row.timeline == timeline; });
            r = it == m_resolve->rows.end() ? nullptr : &*it;
        }
        if (r != nullptr) {
            m_stack->setCurrentIndex(1);
            showTimeline(*r);
            return;
        }
        m_picked.reset();
    }
    const Video *found = shown();
    if (found == nullptr) {
        m_stack->setCurrentIndex(0);
        return;
    }
    const Video video = *found;
    m_stack->setCurrentIndex(1);

    auto *detail = new QWidget;
    auto *v = new QVBoxLayout(detail);
    v->setSpacing(12);
    v->addWidget(heading(tr("Video"), detail));
    auto *form = new QFormLayout;
    auto *title = new QLineEdit(video.title, detail);
    title->setAccessibleName(tr("Title"));
    connect(title, &QLineEdit::editingFinished, this, [this, title] {
        if (const Video *now = shown(); now != nullptr && now->title != title->text().trimmed()) {
            setTitle(title->text());
        }
    });
    title->setMaximumWidth(fontMetrics().averageCharWidth() * 60);
    form->addRow(tr("Title"), title);
    auto *status = new QComboBox(detail);
    status->setAccessibleName(tr("Status"));
    for (const Status s : library::videos::AllStatuses) {
        status->addItem(library::videos::label(s));
    }
    status->setCurrentIndex(static_cast<int>(video.status));
    connect(status, &QComboBox::activated, this,
        [this](int index) { setStatus(library::videos::AllStatuses.at(static_cast<std::size_t>(index))); });
    form->addRow(tr("Status"), status);
    auto *link = new QLineEdit(video.link.value_or(QString()), detail);
    link->setAccessibleName(tr("YouTube link"));
    connect(link, &QLineEdit::editingFinished, this, [this, link] {
        if (const Video *now = shown();
            now != nullptr && now->link.value_or(QString()) != link->text().trimmed()) {
            setLink(link->text());
        }
    });
    link->setMaximumWidth(fontMetrics().averageCharWidth() * 60);
    form->addRow(tr("YouTube link"), link);
    auto *date = new QLineEdit(video.published.value_or(QString()), detail);
    date->setAccessibleName(tr("Published on"));
    date->setPlaceholderText(tr("YYYY-MM-DD"));
    connect(date, &QLineEdit::editingFinished, this, [this, date] {
        if (const Video *now = shown();
            now != nullptr && now->published.value_or(QString()) != date->text().trimmed()) {
            setPublished(date->text());
        }
    });
    date->setMaximumWidth(fontMetrics().averageCharWidth() * 16);
    form->addRow(tr("Published on"), date);
    auto *resolveRow = new QHBoxLayout;
    const auto used = m_usage.contains(video.id) ? m_usage.at(video.id).size() : 0;
    QString inResolve = resolveText(video, used, m_readBack.contains(video.id));
    if (const auto *r = rowOf(video.id)) {
        inResolve = tr("Project %1, timeline %2 · %3 %4 on it · %5")
                        .arg(r->project, r->timeline)
                        .arg(used)
                        .arg(plural(used, tr("clip"), tr("clips")), r->footage.text());
    }
    m_resolveLine = label(inResolve, detail);
    resolveRow->addWidget(m_resolveLine, 1);
    if (video.project) {
        auto *read = new QPushButton(tr("Read Back"), detail);
        read->setEnabled(!m_busy);
        read->setToolTip(tr("Record which clips the timeline uses now (open its project in Resolve first)"));
        connect(read, &QPushButton::clicked, this, [this, id = video.id] { readBack(id, false); });
        resolveRow->addWidget(read);
    }
    form->addRow(tr("In Resolve"), resolveRow);
    v->addLayout(form);

    const bool cards = std::ranges::any_of(video.items, [](const Item &i) { return i.card.has_value(); });
    v->addWidget(heading(cards ? tr("Clips and cards") : tr("Clips"), detail));
    auto *about = label(video.items.empty()
            ? tr("None yet: tick clips in the Library and choose Organise → Add to video….")
            : tr("In this order. Timer puts the run's overlay over its timed part. Trim in Resolve."),
        detail);
    dim(about);
    v->addWidget(about);
    for (std::size_t i = 0; i < video.items.size(); ++i) {
        v->addWidget(itemRow(video, i, detail));
    }
    v->addStretch();
    m_scroll->setWidget(detail);
    m_detailId = video.id;
    if (scrolled > 0) {
        QTimer::singleShot(0, m_scroll, [bar = QPointer(m_scroll->verticalScrollBar()), scrolled] {
            if (bar) {
                bar->setValue(scrolled);
            }
        });
    }

    auto *bar = m_bar->layout();
    auto *remove
        = new QPushButton(QIcon::fromTheme(QStringLiteral("edit-delete")), tr("Delete Video…"), m_bar);
    connect(remove, &QPushButton::clicked, this, [this] { askDelete(); });
    bar->addWidget(remove);
    static_cast<QHBoxLayout *>(bar)->addStretch();
    const QSet<QString> keys = library::videos::freeable(video.id, m_videos, m_usage);
    std::vector<Clip> local;
    for (const QString &k : keys) {
        if (const auto c = m_clips.constFind(k); c != m_clips.cend() && c->local) {
            local.push_back(*c);
        }
    }
    if (!local.empty()) {
        auto *free = new QPushButton(tr("Remove Local Copies…"), m_bar);
        free->setEnabled(!m_busy);
        free->setToolTip(
            tr("Remove the copies of its clips on this machine that no other unfinished video needs "
               "(the originals stay on the NAS)"));
        connect(free, &QPushButton::clicked, this, [this, local] { offerToFree(local, QString()); });
        bar->addWidget(free);
    }
    auto *buildIt
        = new QPushButton(video.project ? tr("Build Again in Resolve") : tr("Build in Resolve"), m_bar);
    buildIt->setEnabled(!video.items.empty());
    buildIt->setToolTip(tr("Make a Resolve project with these clips back to back (timers rendered, NAS clips "
                           "copied here first); see Jobs"));
    connect(buildIt, &QPushButton::clicked, this, [this, id = video.id] { m_shared->buildVideo(id); });
    bar->addWidget(buildIt);
    if (video.project) {
        const auto *r = rowOf(video.id);
        auto *open = new QPushButton(r != nullptr && r->footage.onNas + r->footage.elsewhere > 0
                ? tr("Copy Footage and Open in Resolve")
                : tr("Open in Resolve"),
            m_bar);
        open->setEnabled(!m_busy);
        open->setToolTip(
            tr("Copy what its timeline uses from the NAS, then open it in Resolve, starting Resolve if "
               "need be"));
        connect(
            open, &QPushButton::clicked, this, [this, project = *video.project, timeline = video.timeline] {
                hydrateAndOpen(project, timeline);
            });
        bar->addWidget(open);
    }
}

void VideosPage::showTimeline(const resolveprojects::Row &r)
{
    auto *detail = new QWidget;
    auto *v = new QVBoxLayout(detail);
    v->setSpacing(12);
    v->addWidget(heading(r.timeline, detail));
    auto *about
        = label(tr("A timeline in the Resolve project %1, last saved %2. Make it a video to give it a status "
                   "and a YouTube link, and so its clips count as used.")
                    .arg(r.project, resolveprojects::when(r.modified)),
            detail);
    dim(about);
    v->addWidget(about);
    const auto &f = r.footage;
    auto *form = new QFormLayout;
    form->addRow(tr("Footage"),
        label(
            QStringLiteral("%1 %2 · %3").arg(f.files).arg(plural(f.files, tr("file"), tr("files")), f.text()),
            detail));
    v->addLayout(form);
    for (const QString &away : r.away) {
        auto *line = label(away, detail);
        dim(line);
        v->addWidget(line);
    }
    v->addStretch();
    m_scroll->setWidget(detail);

    auto *bar = static_cast<QHBoxLayout *>(m_bar->layout());
    bar->addStretch();
    auto *open = new QPushButton(
        f.onNas + f.elsewhere > 0 ? tr("Copy footage and open in Resolve") : tr("Open in Resolve"), m_bar);
    open->setEnabled(!m_busy);
    open->setToolTip(
        tr("Copy what it uses from the NAS (you'll see how much first), then open it in Resolve, "
           "starting Resolve if need be"));
    connect(open, &QPushButton::clicked, this,
        [this, project = r.project, timeline = r.timeline] { hydrateAndOpen(project, timeline); });
    bar->addWidget(open);
    auto *make = new QPushButton(tr("Make it a video"), m_bar);
    make->setEnabled(!m_busy);
    make->setToolTip(tr("Add it to Videos, with the clips it uses from the Library"));
    connect(make, &QPushButton::clicked, this,
        [this, project = r.project, timeline = r.timeline] { makeVideoOf(project, timeline); });
    bar->addWidget(make);
}

void VideosPage::showProject(const QString &project)
{
    const auto rows = projectRows(project);
    std::optional<std::int64_t> modified;
    for (const auto *r : rows) {
        modified = std::max(modified, r->modified);
    }
    const auto videos = static_cast<std::size_t>(
        std::ranges::count_if(rows, [](const auto *r) { return r->video.has_value(); }));
    auto *detail = new QWidget;
    auto *v = new QVBoxLayout(detail);
    v->setSpacing(12);
    v->addWidget(heading(project, detail));
    const QString which = videos == 0 ? tr("none a video yet")
        : videos == 1                 ? tr("1 a video")
                                      : tr("%1 videos").arg(videos);
    auto *about
        = label(tr("A Resolve project, last saved %1: %2 timelines with footage, %3. Make a video of each "
                   "timeline you export; the others stay here as working timelines.")
                    .arg(resolveprojects::when(modified))
                    .arg(rows.size())
                    .arg(which),
            detail);
    dim(about);
    v->addWidget(about);
    for (const auto *r : rows) {
        auto *line = new QFrame(detail);
        line->setFrameShape(QFrame::StyledPanel);
        auto *h = new QHBoxLayout(line);
        auto *words = new QVBoxLayout;
        words->addWidget(new QLabel(r->timeline, line));
        const auto &f = r->footage;
        QStringList parts {resolveprojects::when(r->modified),
            QStringLiteral("%1 %2").arg(f.files).arg(plural(f.files, tr("file"), tr("files"))), f.text()};
        parts.removeAll(QString());
        QString sub = parts.join(QStringLiteral(" · "));
        const auto video = std::ranges::find_if(m_videos, [&](const Video &x) { return r->video == x.id; });
        if (video != m_videos.end()) {
            sub = tr("Video: %1 (%2) · %3").arg(video->title, library::videos::label(video->status), sub);
        }
        auto *subLabel = label(sub, line);
        dim(subLabel);
        words->addWidget(subLabel);
        h->addLayout(words, 1);
        if (!r->video) {
            auto *make = new QPushButton(tr("Make it a video"), line);
            make->setEnabled(!m_busy);
            connect(make, &QPushButton::clicked, this,
                [this, p = r->project, t = r->timeline] { makeVideoOf(p, t); });
            h->addWidget(make);
        }
        auto *go = iconButton("go-next", tr("Show %1").arg(r->timeline), line);
        connect(go, &QToolButton::clicked, this, [this, p = r->project, t = r->timeline] {
            // Once the click is done with the button.
            QMetaObject::invokeMethod(this, [this, p, t] { pick(p, t); }, Qt::QueuedConnection);
        });
        h->addWidget(go);
        v->addWidget(line);
    }
    v->addStretch();
    m_scroll->setWidget(detail);

    if (rows.empty()) {
        return;
    }
    const auto *newest = rows.front();
    auto *bar = static_cast<QHBoxLayout *>(m_bar->layout());
    bar->addStretch();
    auto *open = new QPushButton(newest->footage.onNas + newest->footage.elsewhere > 0
            ? tr("Copy footage and open in Resolve")
            : tr("Open in Resolve"),
        m_bar);
    open->setEnabled(!m_busy);
    open->setToolTip(
        tr("Open it at its newest timeline, %1, copying what that uses from the NAS first (you'll see "
           "how much), starting Resolve if need be")
            .arg(newest->timeline));
    connect(
        open, &QPushButton::clicked, this, [this, project = newest->project, timeline = newest->timeline] {
            hydrateAndOpen(project, timeline);
        });
    bar->addWidget(open);
}

void VideosPage::pick(const QString &project, const QString &timeline)
{
    m_picked = std::pair {project, timeline};
    if (m_resolve) {
        const auto it = std::ranges::find_if(
            m_resolve->rows, [&](const auto &r) { return r.project == project && r.timeline == timeline; });
        if (it != m_resolve->rows.end()) {
            m_expanded.insert(project);
            if (it->video) {
                m_selected = it->video;
                m_picked.reset();
            }
        }
    }
    fillList();
    showDetail();
}

void VideosPage::makeVideoOf(const QString &project, const QString &timeline)
{
    std::vector<library::videos::OnTimeline> found;
    if (m_resolve) {
        for (const auto &p : m_resolve->projects) {
            if (p.name != project) {
                continue;
            }
            for (const auto &t : p.timelines) {
                if (t.name == timeline) {
                    found = t.onTimeline();
                }
            }
        }
    }
    auto linked = [&]() -> Result<std::pair<std::int64_t, QString>> {
        GR_LET(library, Library::openDefault());
        return linkFound(library, project, timeline, found);
    }();
    if (!linked) {
        say(tr("Not made: %1").arg(linked.error().message), true);
        return;
    }
    say(linked->second);
    m_selected = linked->first;
    m_picked.reset();
    m_shared->videosChanged();
}

QWidget *VideosPage::itemRow(const Video &video, std::size_t index, QWidget *parent)
{
    const Item &item = video.items.at(index);
    auto *row = new QFrame(parent);
    row->setFrameShape(QFrame::StyledPanel);
    auto *h = new QHBoxLayout(row);
    auto *words = new QVBoxLayout;
    auto *title = new QLabel(row);
    auto *line = label(QString(), row);
    dim(line);
    words->addWidget(title);
    words->addWidget(line);
    h->addLayout(words, 1);
    const auto clip = m_clips.constFind(item.clip);
    const Clip *c = clip == m_clips.cend() ? nullptr : &*clip;
    const QString name = item.path.isEmpty() ? QString() : QFileInfo(item.path).fileName();
    const auto run = c == nullptr ? m_runs.cend() : m_runs.constFind(librarypage::runKey(c->path));
    if (item.card) {
        title->setText(library::videos::label(item.card->kind));
        line->setText(cardText(*item.card));
        auto *edit = iconButton("document-edit", tr("Change its words and length"), row);
        connect(
            edit, &QToolButton::clicked, this, [this, index, card = *item.card] { editCard(index, card); });
        h->addWidget(edit);
    } else {
        title->setText(name);
        QString text = itemText(item, c, run == m_runs.cend() ? nullptr : &*run);
        if (item.caption) {
            text += QStringLiteral(" · “%1”").arg(*item.caption);
        }
        line->setText(text);
        auto *caption = iconButton(
            "insert-text", tr("A caption over the start of this clip, like \"Attempt 3 · Landed\""), row);
        caption->setAccessibleName(tr("Caption on %1").arg(name));
        connect(caption, &QToolButton::clicked, this,
            [this, index, current = item.caption.value_or(QString())] { editCaption(index, current); });
        h->addWidget(caption);
    }
    if (run != m_runs.cend()) {
        auto *timer = new QCheckBox(tr("Timer"), row);
        timer->setChecked(item.timer.has_value());
        timer->setToolTip(tr("Put this run's timer overlay over it"));
        timer->setAccessibleName(tr("Timer on %1").arg(name));
        connect(timer, &QCheckBox::toggled, this, [this, index](bool on) { setTimer(index, on); });
        h->addWidget(timer);
    }
    auto *up = iconButton("go-up", tr("Move up"), row);
    up->setEnabled(index > 0);
    connect(up, &QToolButton::clicked, this, [this, index] { moveItem(index, -1); });
    auto *down = iconButton("go-down", tr("Move down"), row);
    down->setEnabled(index + 1 < video.items.size());
    connect(down, &QToolButton::clicked, this, [this, index] { moveItem(index, 1); });
    auto *remove
        = iconButton("list-remove", tr("Take it out of the video (the clip stays in the Library)"), row);
    connect(remove, &QToolButton::clicked, this, [this, index] { removeItem(index); });
    for (QToolButton *b : {up, down, remove}) {
        h->addWidget(b);
    }
    return row;
}

void VideosPage::save(const std::function<void(Video &)> &edit)
{
    Video *found = shownForEdit();
    if (found == nullptr) {
        return;
    }
    Video video = *found;
    edit(video);
    auto library = Library::openDefault();
    auto saved = library ? library::videos::saveVideo(*library, video)
                         : Result<void>(std::unexpected(library.error()));
    if (!saved) {
        say(tr("Not saved: %1").arg(saved.error().message), true);
        return;
    }
    // As saved until the reload, so edits made before it build on this one.
    *found = std::move(video);
    m_shared->videosChanged();
}

void VideosPage::saveItems(const std::function<void(std::vector<Item> &)> &edit)
{
    Video *found = shownForEdit();
    if (found == nullptr) {
        return;
    }
    std::vector<Item> items = found->items;
    edit(items);
    auto library = Library::openDefault();
    auto saved = library ? library::videos::setItems(*library, found->id, items)
                         : Result<void>(std::unexpected(library.error()));
    if (!saved) {
        say(tr("Not saved: %1").arg(saved.error().message), true);
        return;
    }
    // As saved until the reload, so edits made before it build on this one.
    found->items = std::move(items);
    m_shared->videosChanged();
}

void VideosPage::setTitle(const QString &title)
{
    const QString text = title.trimmed();
    save([&](Video &v) { v.title = text; });
}

void VideosPage::setStatus(Status status)
{
    const Video *found = shown();
    if (found == nullptr || found->status == status) {
        return;
    }
    const bool publishing = status == Status::Published;
    save([&](Video &v) { v = withStatus(std::move(v), status, QDate::currentDate()); });
    if (publishing) {
        published();
    }
}

void VideosPage::setLink(const QString &link)
{
    const QString text = link.trimmed();
    save([&](Video &v) { v.link = text.isEmpty() ? std::nullopt : std::optional(text); });
}

void VideosPage::setPublished(const QString &date)
{
    const QString text = date.trimmed();
    if (!text.isEmpty() && !isDate(text)) {
        say(tr("Write the date as YYYY-MM-DD, e.g. 2026-11-27."), true);
        return;
    }
    save([&](Video &v) { v.published = text.isEmpty() ? std::nullopt : std::optional(text); });
}

void VideosPage::moveItem(std::size_t index, int by)
{
    saveItems([&](std::vector<Item> &items) {
        const auto to = static_cast<std::ptrdiff_t>(index) + by;
        if (index < items.size() && to >= 0 && std::cmp_less(to, items.size())) {
            std::swap(items.at(index), items.at(static_cast<std::size_t>(to)));
        }
    });
}

void VideosPage::removeItem(std::size_t index)
{
    saveItems([&](std::vector<Item> &items) {
        if (index < items.size()) {
            items.erase(items.begin() + static_cast<std::ptrdiff_t>(index));
        }
    });
}

void VideosPage::setCaption(std::size_t index, const QString &caption)
{
    const QString text = caption.trimmed();
    saveItems([&](std::vector<Item> &items) {
        if (index < items.size()) {
            items.at(index).caption = text.isEmpty() ? std::nullopt : std::optional(text);
        }
    });
}

void VideosPage::setTimer(std::size_t index, bool on)
{
    const Video *found = shown();
    if (found == nullptr || index >= found->items.size()) {
        return;
    }
    const auto clip = m_clips.constFind(found->items.at(index).clip);
    const auto run
        = clip == m_clips.cend() ? m_runs.cend() : m_runs.constFind(librarypage::runKey(clip->path));
    if (on && run == m_runs.cend()) {
        return;
    }
    const std::optional<QString> timer = on ? std::optional(run->id) : std::nullopt;
    saveItems([&](std::vector<Item> &items) { items.at(index).timer = timer; });
}

void VideosPage::setCard(std::size_t index, const Card &card)
{
    saveItems([&](std::vector<Item> &items) {
        if (index < items.size()) {
            items.at(index).card = card;
        }
    });
}

void VideosPage::editCard(std::size_t index, const Card &card)
{
    auto *form = new QWidget;
    auto *layout = new QFormLayout(form);
    auto *text = new QLineEdit(card.text, form);
    text->setAccessibleName(tr("Text"));
    layout->addRow(tr("Text"), text);
    auto *subtitle = new QLineEdit(card.subtitle, form);
    subtitle->setAccessibleName(tr("Smaller line"));
    subtitle->setPlaceholderText(tr("Smaller line under it (optional)"));
    if (card.kind != CardKind::Chart) {
        layout->addRow(tr("Smaller line"), subtitle);
    } else {
        subtitle->hide();
    }
    auto *seconds = new QDoubleSpinBox(form);
    seconds->setRange(1.0, 30.0);
    seconds->setSingleStep(0.5);
    seconds->setDecimals(1);
    seconds->setValue(card.seconds);
    seconds->setAccessibleName(tr("Seconds on screen"));
    layout->addRow(tr("Seconds on screen"), seconds);
    dialogs::ask(this, library::videos::label(card.kind), tr("What it says, and for how long."), tr("Save"),
        form, text, [this, index, card, text, subtitle, seconds] {
            Card changed = card;
            changed.text = text->text().trimmed();
            changed.subtitle = subtitle->text().trimmed();
            changed.seconds = seconds->value();
            setCard(index, changed);
        });
}

void VideosPage::editCaption(std::size_t index, const QString &current)
{
    auto *entry = new QLineEdit(current);
    entry->setAccessibleName(tr("Caption"));
    entry->setPlaceholderText(tr("e.g. Attempt 3 · Landed (empty for none)"));
    dialogs::ask(this, tr("Caption"),
        tr("Shown low over the first %1 seconds of the clip.").arg(cards::CaptionSeconds), tr("Save"), entry,
        entry, [this, index, entry] { setCaption(index, entry->text()); });
}

Result<std::int64_t> VideosPage::make(
    const QString &title, const std::optional<QString> &kindId, const QString &input)
{
    auto made = [&]() -> Result<std::int64_t> {
        GR_LET(library, Library::openDefault());
        const QString typed = title.trimmed();
        if (!kindId) {
            return library::videos::newVideo(library, typed, QStringLiteral("clips"));
        }
        const auto kinds = library::kinds::all(m_shared->settings().kindsFolder).first;
        const auto kind
            = std::ranges::find_if(kinds, [&](const library::kinds::Kind &k) { return k.id == *kindId; });
        if (kind == kinds.end()) {
            return fail(tr("there's no kind called %1").arg(*kindId));
        }
        if (input.isEmpty()) {
            return fail(tr("there's nothing to make it from yet"));
        }
        const timer::TimerDatabase db = dialogs::load(m_shared).value_or(timer::TimerDatabase {});
        GR_LET(clips, library.clips());
        GR_LET(catalog, library::organise::catalog(library));
        GR_LET(strava, library::strava::index(library));
        library::strava::learn(strava, db, clips);
        GR_LET(plan, library::kinds::plan(*kind, input, {db, clips, catalog, &strava}));
        GR_LET(id, library::videos::newVideo(library, typed.isEmpty() ? plan.title : typed, kind->id));
        GR_TRY(library::videos::setItems(library, id, plan.items));
        return id;
    }();
    if (!made) {
        say(tr("Not made: %1").arg(made.error().message), true);
        return made;
    }
    m_selected = *made;
    say(QString());
    m_shared->videosChanged();
    return made;
}

void VideosPage::newVideoDialog()
{
    using library::kinds::Input;
    const auto [kinds, errors] = library::kinds::all(m_shared->settings().kindsFolder);
    const timer::TimerDatabase db = dialogs::load(m_shared).value_or(timer::TimerDatabase {});
    std::vector<Clip> clips;
    library::organise::Catalog catalog;
    if (auto library = Library::openDefault()) {
        clips = library->clips().value_or(std::vector<Clip> {});
        catalog = library::organise::catalog(*library).value_or(library::organise::Catalog {});
    }
    struct Picker {
        Input input;
        std::vector<Choice> choices;
        QString none;
        QComboBox *box = nullptr;
    };
    auto pickers = std::make_shared<std::vector<Picker>>(std::vector<Picker> {
        {Input::Run, runChoices(db), tr("No stored runs yet: time one first.")},
        {Input::Course, courseChoices(db), tr("No course has stored runs yet.")},
        {Input::Tag, tagChoices(catalog), tr("No clips are tagged yet (Library → Organise → Tags…).")},
        {Input::Collection, collectionChoices(catalog),
            tr("No collections yet (Library → Organise → Add to collection…).")},
        {Input::Ride, rideChoices(catalog, clips), tr("No rides in the Library yet.")},
        {Input::Feature, featureChoices(catalog),
            tr("No features yet (Library → Organise → Feature attempt…).")},
    });
    const QStringList names {tr("Run"), tr("Course"), tr("Tag"), tr("Collection"), tr("Ride"), tr("Feature")};

    auto *form = new QWidget;
    auto *layout = new QVBoxLayout(form);
    auto *kind = new QComboBox(form);
    kind->setAccessibleName(tr("Kind"));
    kind->addItem(tr("Clips you pick in the Library"));
    for (const auto &k : kinds) {
        kind->addItem(k.name, k.id);
    }
    layout->addWidget(kind);
    auto *about = label(QString(), form);
    dim(about);
    layout->addWidget(about);
    for (std::size_t i = 0; i < pickers->size(); ++i) {
        Picker &p = pickers->at(i);
        p.box = new QComboBox(form);
        p.box->setAccessibleName(names.at(static_cast<qsizetype>(i)));
        for (const Choice &c : p.choices) {
            p.box->addItem(c.text, c.id);
        }
        layout->addWidget(p.box);
    }
    auto *title = new QLineEdit(form);
    title->setAccessibleName(tr("Title"));
    layout->addWidget(title);
    if (!errors.isEmpty()) {
        auto *e = label(tr("Not read: %1").arg(errors.join(QStringLiteral("; "))), form);
        layout->addWidget(e);
    }
    auto showKind = [kinds, about, pickers, title](int picked) {
        const library::kinds::Kind *k
            = picked >= 1 && std::cmp_less_equal(picked, kinds.size()) ? &kinds.at(picked - 1) : nullptr;
        if (k == nullptr) {
            about->setText(
                tr("Name it, then tick its clips in the Library and choose Organise → Add to video…."));
        } else {
            const auto p
                = std::ranges::find_if(*pickers, [&](const Picker &q) { return q.input == k->input; });
            about->setText(p != pickers->end() && p->choices.empty()
                    ? QStringLiteral("%1 %2").arg(k->description, p->none)
                    : k->description);
        }
        for (const Picker &p : *pickers) {
            p.box->setVisible(k != nullptr && p.input == k->input);
        }
        title->setPlaceholderText(
            k != nullptr ? tr("Title (leave empty for the kind's)") : tr("Title, e.g. Ridge laps, November"));
    };
    showKind(0);
    connect(kind, &QComboBox::currentIndexChanged, form, showKind);
    dialogs::ask(
        this, tr("New video"), QString(), tr("Make"), form, title, [this, kinds, kind, pickers, title] {
            const int picked = kind->currentIndex();
            if (picked < 1 || std::cmp_greater(picked, kinds.size())) {
                (void)make(title->text(), std::nullopt, QString());
                return;
            }
            const auto &k = kinds.at(picked - 1);
            const auto p
                = std::ranges::find_if(*pickers, [&](const Picker &q) { return q.input == k.input; });
            const QString input = p == pickers->end() ? QString() : p->box->currentData().toString();
            (void)make(title->text(), k.id, input);
        });
}

void VideosPage::askDelete()
{
    const Video *v = shown();
    if (v == nullptr) {
        return;
    }
    dialogs::ask(this, tr("Delete this video?"),
        tr("%1 leaves the catalog, with what it used. Its clips stay in the Library, and the Resolve project "
           "isn't touched.")
            .arg(v->title),
        tr("Delete"), nullptr, nullptr, [this] { deleteShown(); });
}

void VideosPage::deleteShown()
{
    const Video *v = shown();
    if (v == nullptr) {
        return;
    }
    auto library = Library::openDefault();
    auto deleted = library ? library::videos::deleteVideo(*library, v->id)
                           : Result<void>(std::unexpected(library.error()));
    if (!deleted) {
        say(tr("Not deleted: %1").arg(deleted.error().message), true);
        return;
    }
    m_shared->videosChanged();
}

void VideosPage::withBridge(const QString &doing, std::function<Reply(const resolve::Bridge &)> work)
{
    withBridge(doing, doing, {},
        [work = std::move(work)](const resolve::Bridge &bridge, const Progress &) { return work(bridge); });
}

void VideosPage::withBridge(const QString &doing, const QString &task, std::function<void()> stop,
    std::function<Reply(const resolve::Bridge &, const Progress &)> work)
{
    if (m_busy) {
        return;
    }
    m_busy = true;
    say(doing);
    m_shared->taskStart(QString::fromLatin1(TaskKey), task, std::move(stop));
    showDetail();
    if (!m_runner) {
        m_runner = std::make_unique<Runner>();
    }
    const auto bridge = resolve::Bridge::make(m_shared->settings().resolveContainer);
    m_runner->run([this, bridge, work = std::move(work)](const std::stop_token &) {
        const Progress progress = [this](const QString &text) {
            QMetaObject::invokeMethod(
                this, [this, text] { handle(Reply {Reply::Kind::Progress, text, 0, {}, {}}); },
                Qt::QueuedConnection);
        };
        Reply reply = work(bridge, progress);
        QMetaObject::invokeMethod(
            this, [this, reply = std::move(reply)] { handle(reply); }, Qt::QueuedConnection);
    });
}

void VideosPage::handle(const Reply &reply)
{
    const QString key = QString::fromLatin1(TaskKey);
    if (reply.kind == Reply::Kind::Progress) {
        m_shared->taskProgress(key, reply.text, std::nullopt);
        say(reply.text);
        return;
    }
    m_busy = false;
    switch (reply.kind) {
    case Reply::Kind::Progress:
        break;
    case Reply::Kind::Plan:
        m_shared->taskRemove(key);
        say(QString());
        showDetail();
        confirmBringBack(reply.found);
        return;
    case Reply::Kind::Done:
        m_shared->taskFinish(key, true, reply.text);
        say(reply.text);
        break;
    case Reply::Kind::Linked:
        m_shared->taskFinish(key, true, reply.text);
        say(reply.text);
        m_selected = reply.id;
        m_picked.reset();
        break;
    case Reply::Kind::Error:
        m_shared->taskFinish(key, false, reply.text);
        say(reply.text, true);
        break;
    case Reply::Kind::Freeable:
        m_shared->taskFinish(key, true, reply.text);
        say(reply.text);
        if (!reply.clips.empty()) {
            offerToFree(reply.clips, reply.text);
        }
        break;
    }
    m_shared->videosChanged();
}

void VideosPage::readBack(std::int64_t id, bool thenFree)
{
    withBridge(tr("Reading the timeline in Resolve…"), [id, thenFree](const resolve::Bridge &bridge) {
        const auto read = recordTimeline(bridge, id);
        if (!thenFree) {
            return read ? Reply {Reply::Kind::Done, *read, 0, {}, {}}
                        : Reply {Reply::Kind::Error, tr("Not read: %1").arg(read.error().message), 0, {}, {}};
        }
        const QString note = read
            ? *read
            : tr("Its timeline wasn't read (%1), so this goes by what was built.").arg(read.error().message);
        auto library = Library::openDefault();
        auto clips = library ? freeableClips(*library, id, librarypage::roots())
                             : Result<std::vector<Clip>>(std::unexpected(library.error()));
        if (!clips) {
            return Reply {Reply::Kind::Error, note + QLatin1Char(' ') + clips.error().message, 0, {}, {}};
        }
        return Reply {Reply::Kind::Freeable, note, 0, std::move(*clips), {}};
    });
}

void VideosPage::published()
{
    const Video *v = shown();
    if (v == nullptr) {
        return;
    }
    if (v->project) {
        readBack(v->id, true);
        return;
    }
    auto library = Library::openDefault();
    auto clips = library ? freeableClips(*library, v->id, librarypage::roots())
                         : Result<std::vector<Clip>>(std::unexpected(library.error()));
    if (!clips) {
        say(clips.error().message, true);
    } else if (!clips->empty()) {
        offerToFree(std::move(*clips), QString());
    }
}

void VideosPage::offerToFree(std::vector<Clip> clips, const QString &note)
{
    const library::Roots roots = librarypage::roots();
    const QString text = freeText(clips.size(), library::hydrate::localBytes(clips, roots), note);
    dialogs::ask(this, tr("Remove the local copies?"), text, tr("Remove"), nullptr, nullptr,
        [this, clips = std::move(clips), roots] {
            if (m_busy) {
                return;
            }
            m_busy = true;
            say(tr("Removing local copies…"));
            if (!m_runner) {
                m_runner = std::make_unique<Runner>();
            }
            m_runner->run([this, clips, roots](const std::stop_token &) {
                // Not footage a Resolve project being edited uses.
                auto [free, kept] = resolveprojects::guard(clips, roots);
                auto library = Library::openDefault();
                Reply reply = library
                    ? Reply {Reply::Kind::Done,
                          library::hydrate::removeLocalCopies(*library, free, roots).text() + kept, 0, {}, {}}
                    : Reply {
                          Reply::Kind::Error, tr("Not removed: %1").arg(library.error().message), 0, {}, {}};
                QMetaObject::invokeMethod(
                    this, [this, reply = std::move(reply)] { handle(reply); }, Qt::QueuedConnection);
            });
        });
}

void VideosPage::linkOpenTimeline()
{
    withBridge(tr("Reading the open timeline in Resolve…"), [](const resolve::Bridge &bridge) {
        const auto linked = linkTimeline(bridge);
        return linked
            ? Reply {Reply::Kind::Linked, linked->second, linked->first, {}, {}}
            : Reply {Reply::Kind::Error, tr("Not linked: %1").arg(linked.error().message), 0, {}, {}};
    });
}

void VideosPage::readResolve()
{
    if (m_reading) {
        m_readAgain = true;
        return;
    }
    m_reading = true;
    if (!m_reader) {
        m_reader = std::make_unique<Runner>();
    }
    m_reader->run([this, database = m_shared->settings().resolveDatabase](const std::stop_token &) {
        auto read = resolveprojects::rows(database, librarypage::roots());
        QMetaObject::invokeMethod(
            this, [this, read = std::move(read)]() mutable { resolveRead(std::move(read)); },
            Qt::QueuedConnection);
    });
}

void VideosPage::resolveRead(Result<std::optional<resolveprojects::Loaded>> read)
{
    m_reading = false;
    const bool again = std::exchange(m_readAgain, false);
    std::size_t updated = 0;
    bool projects = false;
    if (!read) {
        m_resolveNote = tr("Resolve's projects couldn't be read: %1").arg(read.error().message);
    } else if (!*read) {
        m_resolveNote = resolveprojects::notSetUp();
    } else {
        updated = (*read)->updated;
        m_resolveNote.clear();
        // The first time, on the Projects side: show the newest project.
        if (!m_resolve && (m_projectsView || !m_selected) && !m_picked && !(*read)->rows.empty()) {
            m_picked = std::pair {(*read)->rows.front().project, QString()};
            projects = true;
        }
        m_resolve = std::move(**read);
    }
    if (projects) {
        showProjects(true);
    } else if (m_projectsView && !m_resolve) {
        showProjects(false);
    }
    if (updated > 0) {
        m_shared->videosChanged();
    } else if (again) {
        readResolve();
    } else {
        fillList();
        showDetail();
    }
}

void VideosPage::hydrateAndOpen(const QString &project, const std::optional<QString> &timeline)
{
    // The files its timeline uses, as Resolve's database says.
    std::optional<std::vector<library::relink::PoolFile>> files;
    if (m_resolve) {
        for (const auto &p : m_resolve->projects) {
            if (p.name != project) {
                continue;
            }
            for (const auto &t : p.timelines) {
                if (t.name == timeline) {
                    std::vector<library::relink::PoolFile> pool;
                    for (const QString &path : t.files()) {
                        pool.push_back({path, std::nullopt, std::nullopt, QFileInfo(path).isFile()});
                    }
                    files = std::move(pool);
                }
            }
        }
    }
    const library::Roots roots = librarypage::roots();
    withBridge(tr("Looking for its footage…"), tr("Opening %1 in Resolve").arg(project), {},
        [project, timeline, files, roots](const resolve::Bridge &bridge, const Progress &progress) {
            auto found = std::make_shared<Found>();
            found->project = project;
            found->timeline = timeline;
            found->open = true;
            found->free = roots.local ? library::relink::freeBytes(*roots.local) : std::nullopt;
            if (files) {
                auto library = Library::openDefault();
                auto clips = library ? library->clips()
                                     : Result<std::vector<Clip>>(std::unexpected(library.error()));
                if (!clips) {
                    return Reply {
                        Reply::Kind::Error, tr("Not opened: %1").arg(clips.error().message), 0, {}, {}};
                }
                found->plan = library::relink::plan(*clips, roots.withOthers(*library), *files);
            }
            if (found->plan.proxiesReady(roots) && found->plan.missing.empty()) {
                const ingest::Cancel cancel;
                const auto brought = bringBack(bridge, roots, *found, true, cancel, progress);
                return brought ? Reply {Reply::Kind::Done, brought->second, 0, {}, {}}
                               : Reply {Reply::Kind::Error, tr("Not opened: %1").arg(brought.error().message),
                                     0, {}, {}};
            }
            if (found->plan.steps.empty()) {
                const auto opened = openInResolve(bridge, found->project, found->timeline, progress);
                if (!opened) {
                    return Reply {
                        Reply::Kind::Error, tr("Not opened: %1").arg(opened.error().message), 0, {}, {}};
                }
                QString text = tr("Opened %1 in Resolve.").arg(found->project);
                if (const auto n = found->plan.missing.size(); n > 0) {
                    text += tr(" %1 of its files aren't in the Library or here (%2).")
                                .arg(n)
                                .arg(found->plan.missing.front().first);
                }
                return Reply {Reply::Kind::Done, text, 0, {}, {}};
            }
            return Reply {Reply::Kind::Plan, QString(), 0, {}, std::move(found)};
        });
}

void VideosPage::bringBackDialog()
{
    auto *box = new QMessageBox(QMessageBox::Question, tr("Bring back footage?"),
        tr("Ghost Run reads the project open in Resolve and finds the files it can't open in the Library. It "
           "copies the ones on the NAS here, with proxies, and points Resolve at them. You'll see what it "
           "found "
           "before anything is copied or changed. Files Resolve can open are left alone."),
        QMessageBox::Cancel, this);
    box->setAttribute(Qt::WA_DeleteOnClose);
    auto *whole = box->addButton(tr("Whole project"), QMessageBox::AcceptRole);
    auto *open = box->addButton(tr("Open timeline"), QMessageBox::AcceptRole);
    box->setDefaultButton(open);
    connect(box, &QMessageBox::buttonClicked, this, [this, whole, open](QAbstractButton *b) {
        if (b != whole && b != open) {
            return;
        }
        const bool all = b == whole;
        const library::Roots roots = librarypage::roots();
        withBridge(tr("Reading the project in Resolve…"), [all, roots](const resolve::Bridge &bridge) {
            auto found = findFootage(bridge, roots, all);
            if (!found) {
                return Reply {Reply::Kind::Error, tr("Not read: %1").arg(found.error().message), 0, {}, {}};
            }
            return Reply {Reply::Kind::Plan, QString(), 0, {}, std::make_shared<Found>(std::move(*found))};
        });
    });
    box->open();
}

void VideosPage::confirmBringBack(const std::shared_ptr<Found> &found)
{
    const auto &plan = found->plan;
    if (plan.steps.empty() && plan.missing.empty()) {
        say(tr("Resolve can open all %1 files in %2 already.").arg(plan.online).arg(found->project));
        return;
    }
    const library::Roots roots = librarypage::roots();
    const bool room = !found->free || *found->free >= plan.bytes();
    // Decision 0009: files the project names at their fixed local paths can
    // be edited on their proxies alone.
    const std::size_t proxySteps = plan.proxySteps(roots).size();
    const std::uint64_t proxyBytes = plan.proxyBytes(roots);
    const bool proxyRoom = !found->free || *found->free >= proxyBytes;
    QString body = planText(*found);
    if (proxySteps > 0) {
        body += tr(
            "\n\nOr bring only their proxies, about %1, to edit on here: Resolve plays the proxies, and the "
            "originals are needed only to render (on a machine that has them).")
                    .arg(library::hydrate::sizeText(proxyBytes));
        const std::size_t copies = plan.toCopy().size();
        if (proxySteps < copies) {
            body
                += tr(" %1 of the files have moved since the project used them, so they're left out of that.")
                       .arg(copies - proxySteps);
        }
    }
    if (!room) {
        body
            += tr("\n\nThere isn't room for the copies here: remove some local copies first (Library → Local "
                  "copies).");
    }
    auto *box
        = new QMessageBox(QMessageBox::Question, planHeading(*found), body, QMessageBox::NoButton, this);
    box->setAttribute(Qt::WA_DeleteOnClose);
    if (plan.steps.empty()) {
        box->addButton(QMessageBox::Close);
        box->open();
        return;
    }
    box->addButton(QMessageBox::Cancel);
    auto *go
        = box->addButton(found->open ? tr("Copy and open") : tr("Copy and relink"), QMessageBox::AcceptRole);
    go->setEnabled(room);
    QPushButton *proxies = nullptr;
    if (proxySteps > 0) {
        proxies = box->addButton(tr("Proxies only"), QMessageBox::AcceptRole);
        proxies->setEnabled(proxyRoom);
    }
    // A laptop edits on proxies; a machine without a battery copies.
    box->setDefaultButton(proxies != nullptr && library::power::hasBattery() ? proxies : go);
    connect(box, &QMessageBox::buttonClicked, this, [this, found, go, proxies](QAbstractButton *b) {
        if (b != go && (proxies == nullptr || b != proxies)) {
            return;
        }
        startBringBack(found, b == proxies);
    });
    box->open();
}

void VideosPage::startBringBack(const std::shared_ptr<Found> &found, bool proxies)
{
    const library::Roots roots = librarypage::roots();
    const std::size_t copying = proxies ? found->plan.proxySteps(roots).size() : found->plan.toCopy().size();
    const QString doing = copying == 0 ? tr("Opening it in Resolve…")
        : proxies                      ? tr("Bringing proxies from the NAS…")
                                       : tr("Copying from the NAS…");
    const QString task = copying == 0 ? tr("Pointing %1 at its footage").arg(found->project)
        : proxies                     ? tr("Bringing %1 %2 of %3 here")
                                            .arg(copying)
                                            .arg(plural(copying, tr("proxy"), tr("proxies")), found->project)
                                      : tr("Copying %1 %2 of %3 here")
                                            .arg(copying)
                                            .arg(plural(copying, tr("clip"), tr("clips")), found->project);
    // In the jobs drawer too, where Stop stops the copying.
    const ingest::Cancel cancel;
    withBridge(
        doing, task, [cancel] { cancel.request(); },
        [found, proxies, roots, cancel](const resolve::Bridge &bridge, const Progress &progress) {
            const auto brought = bringBack(bridge, roots, *found, proxies, cancel, progress);
            if (!brought) {
                return Reply {
                    Reply::Kind::Error, tr("Not brought back: %1").arg(brought.error().message), 0, {}, {}};
            }
            if (brought->first) {
                return Reply {Reply::Kind::Linked, brought->second, *brought->first, {}, {}};
            }
            return Reply {Reply::Kind::Done, brought->second, 0, {}, {}};
        });
}

void VideosPage::say(const QString &text, bool error)
{
    m_status = text;
    if (!text.isEmpty()) {
        m_shared->say(text, error ? Shared::Tone::Error : Shared::Tone::Info);
    }
}

QString VideosPage::status() const
{
    return m_status;
}

QString VideosPage::resolveLine() const
{
    return m_resolveLine != nullptr ? m_resolveLine->text() : QString();
}

QStringList VideosPage::items() const
{
    QStringList out;
    const Video *v = shown();
    if (v == nullptr) {
        return out;
    }
    for (const Item &item : v->items) {
        const auto clip = m_clips.constFind(item.clip);
        const Clip *c = clip == m_clips.cend() ? nullptr : &*clip;
        if (item.card) {
            out << library::videos::label(item.card->kind) + QStringLiteral(": ") + cardText(*item.card);
            continue;
        }
        const auto run = c == nullptr ? m_runs.cend() : m_runs.constFind(librarypage::runKey(c->path));
        QString text = itemText(item, c, run == m_runs.cend() ? nullptr : &*run);
        if (item.caption) {
            text += QStringLiteral(" · “%1”").arg(*item.caption);
        }
        if (item.timer) {
            text += QStringLiteral(" · timer");
        }
        out << QFileInfo(item.path).fileName() + QStringLiteral(": ") + text;
    }
    return out;
}

QList<QAction *> VideosPage::toolbarActions() const
{
    return {m_newVideo, m_resolveMenu};
}

bool VideosPage::canReload() const
{
    return !m_busy;
}

void VideosPage::reloadPage()
{
    reload();
}

bool VideosPage::findInPage()
{
    m_searchBox->setFocus(Qt::ShortcutFocusReason);
    m_searchBox->selectAll();
    return true;
}

} // namespace ghostrun::app
