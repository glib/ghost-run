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
#include "library/strava.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDate>
#include <QDoubleSpinBox>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QPushButton>
#include <QScrollArea>
#include <QShortcut>
#include <QSplitter>
#include <QStackedWidget>
#include <QToolButton>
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

namespace {

constexpr const char *TaskKey = "videos";

QLabel *label(const QString &text, QWidget *parent)
{
    auto *l = new QLabel(text, parent);
    l->setWordWrap(true);
    l->setTextFormat(Qt::PlainText);
    return l;
}

QLabel *heading(const QString &text, QWidget *parent)
{
    auto *l = label(text, parent);
    QFont f = l->font();
    f.setBold(true);
    l->setFont(f);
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
    };
    Kind kind = Kind::Done;
    QString text;
    std::int64_t id = 0;
    std::vector<Clip> clips;
};

VideosPage::VideosPage(Shared *shared, QWidget *parent)
    : QWidget(parent)
    , m_shared(shared)
{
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
    // Waits for a job running: it posts back to this page.
    m_runner.reset();
}

void VideosPage::build()
{
    auto *layout = new QVBoxLayout(this);

    auto *top = new QHBoxLayout;
    top->addWidget(heading(tr("Videos"), this));
    top->addStretch();
    auto *newVideo = new QPushButton(QIcon::fromTheme(QStringLiteral("list-add")), tr("New video…"), this);
    newVideo->setToolTip(tr("Start a video, then add its clips from the Library (Organise → Add to video…), "
                            "or make one of a kind"));
    top->addWidget(newVideo);
    // What works on the project open in Resolve, in a menu.
    m_resolveMenu = new QToolButton(this);
    m_resolveMenu->setText(tr("Resolve"));
    m_resolveMenu->setToolTip(tr("The project open in Resolve"));
    m_resolveMenu->setPopupMode(QToolButton::InstantPopup);
    m_resolveMenu->setToolButtonStyle(Qt::ToolButtonTextOnly);
    auto *menu = new QMenu(m_resolveMenu);
    menu->setToolTipsVisible(true);
    menu->addAction(tr("Link open timeline"), this, [this] { linkOpenTimeline(); })
        ->setToolTip(tr("Make a video of the timeline open in Resolve, with the clips it uses"));
    m_resolveMenu->setMenu(menu);
    top->addWidget(m_resolveMenu);
    layout->addLayout(top);
    connect(newVideo, &QPushButton::clicked, this, [this] { newVideoDialog(); });

    auto *split = new QSplitter(Qt::Horizontal, this);
    auto *side = new QWidget(split);
    auto *sideLayout = new QVBoxLayout(side);
    sideLayout->setContentsMargins(0, 0, 0, 0);
    auto *search = new QLineEdit(side);
    search->setPlaceholderText(tr("Find a video"));
    search->setAccessibleName(tr("Find a video"));
    search->setClearButtonEnabled(true);
    sideLayout->addWidget(search);
    auto *find = new QShortcut(QKeySequence::Find, this);
    find->setContext(Qt::WidgetWithChildrenShortcut);
    connect(find, &QShortcut::activated, search, [search] { search->setFocus(); });
    connect(search, &QLineEdit::textChanged, this, &VideosPage::setSearch);
    m_list = new QListWidget(side);
    m_list->setObjectName(QStringLiteral("videos"));
    m_list->setAccessibleName(tr("Videos"));
    m_list->setMinimumWidth(240);
    m_list->setTextElideMode(Qt::ElideRight);
    m_list->setSpacing(2);
    sideLayout->addWidget(m_list, 1);
    connect(m_list, &QListWidget::currentItemChanged, this, [this](QListWidgetItem *item) {
        if (m_filling || item == nullptr) {
            return;
        }
        m_selected = item->data(Qt::UserRole).toLongLong();
        showDetail();
    });

    m_stack = new QStackedWidget(split);
    auto *empty
        = label(tr("No videos yet. Tick clips in the Library and choose Organise → Add to video…, start one "
                   "here with New video…, or link the timeline open in Resolve."),
            m_stack);
    empty->setAlignment(Qt::AlignCenter);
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
    m_bar->layout()->setContentsMargins(0, 0, 0, 0);
    detailLayout->addWidget(m_bar);
    m_stack->addWidget(detailPage);
    split->setStretchFactor(1, 1);
    layout->addWidget(split, 1);

    m_status = label(QString(), this);
    m_status->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(m_status);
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
        say(tr("The catalog couldn't be read: %1").arg(read.error().message));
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
}

QStringList VideosPage::listed() const
{
    QStringList out;
    for (int i = 0; i < m_list->count(); ++i) {
        out << m_list->item(i)->text();
    }
    return out;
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
    for (const Video &v : m_videos) {
        if (!matches(m_search, {v.title, v.project.value_or(QString()), v.timeline.value_or(QString())})) {
            continue;
        }
        auto *item = new QListWidgetItem(v.title + QLatin1Char('\n') + listLine(v, m_kinds), m_list);
        item->setData(Qt::UserRole, QVariant::fromValue(v.id));
        item->setToolTip(v.title);
        if (m_selected == v.id) {
            m_list->setCurrentItem(item);
        }
    }
    m_filling = false;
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
    form->addRow(tr("Published on"), date);
    auto *resolveRow = new QHBoxLayout;
    const auto used = m_usage.contains(video.id) ? m_usage.at(video.id).size() : 0;
    m_resolveLine = label(resolveText(video, used, m_readBack.contains(video.id)), detail);
    resolveRow->addWidget(m_resolveLine, 1);
    if (video.project) {
        auto *read = new QPushButton(tr("Read back"), detail);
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

    auto *bar = m_bar->layout();
    auto *remove
        = new QPushButton(QIcon::fromTheme(QStringLiteral("edit-delete")), tr("Delete video…"), m_bar);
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
        auto *free = new QPushButton(tr("Remove local copies…"), m_bar);
        free->setEnabled(!m_busy);
        free->setToolTip(
            tr("Remove the copies of its clips on this machine that no other unfinished video needs "
               "(the originals stay on the NAS)"));
        connect(free, &QPushButton::clicked, this, [this, local] { offerToFree(local, QString()); });
        bar->addWidget(free);
    }
    auto *buildIt
        = new QPushButton(video.project ? tr("Build again in Resolve") : tr("Build in Resolve"), m_bar);
    buildIt->setDefault(true);
    buildIt->setEnabled(!video.items.empty());
    buildIt->setToolTip(tr("Make a Resolve project with these clips back to back (timers rendered, NAS clips "
                           "copied here first); see Jobs"));
    connect(buildIt, &QPushButton::clicked, this, [this, id = video.id] { m_shared->buildVideo(id); });
    bar->addWidget(buildIt);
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
        say(tr("Not saved: %1").arg(saved.error().message));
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
        say(tr("Not saved: %1").arg(saved.error().message));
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
        say(tr("Write the date as YYYY-MM-DD, e.g. 2026-11-27."));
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
        say(tr("Not made: %1").arg(made.error().message));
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
        say(tr("Not deleted: %1").arg(deleted.error().message));
        return;
    }
    m_shared->videosChanged();
}

void VideosPage::withBridge(const QString &doing, std::function<Reply(const resolve::Bridge &)> work)
{
    if (m_busy) {
        return;
    }
    m_busy = true;
    say(doing);
    m_shared->taskStart(QString::fromLatin1(TaskKey), doing);
    showDetail();
    if (!m_runner) {
        m_runner = std::make_unique<Runner>();
    }
    const auto bridge = resolve::Bridge::make(m_shared->settings().resolveContainer);
    m_runner->run([this, bridge, work = std::move(work)](const std::stop_token &) {
        Reply reply = work(bridge);
        QMetaObject::invokeMethod(
            this, [this, reply = std::move(reply)] { handle(reply); }, Qt::QueuedConnection);
    });
}

void VideosPage::handle(const Reply &reply)
{
    m_busy = false;
    const QString key = QString::fromLatin1(TaskKey);
    switch (reply.kind) {
    case Reply::Kind::Done:
        m_shared->taskFinish(key, true, reply.text);
        say(reply.text);
        break;
    case Reply::Kind::Linked:
        m_shared->taskFinish(key, true, reply.text);
        say(reply.text);
        m_selected = reply.id;
        break;
    case Reply::Kind::Error:
        m_shared->taskFinish(key, false, reply.text);
        say(reply.text);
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
            return read ? Reply {Reply::Kind::Done, *read, 0, {}}
                        : Reply {Reply::Kind::Error, tr("Not read: %1").arg(read.error().message), 0, {}};
        }
        const QString note = read
            ? *read
            : tr("Its timeline wasn't read (%1), so this goes by what was built.").arg(read.error().message);
        auto library = Library::openDefault();
        auto clips = library ? freeableClips(*library, id, librarypage::roots())
                             : Result<std::vector<Clip>>(std::unexpected(library.error()));
        if (!clips) {
            return Reply {Reply::Kind::Error, note + QLatin1Char(' ') + clips.error().message, 0, {}};
        }
        return Reply {Reply::Kind::Freeable, note, 0, std::move(*clips)};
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
        say(clips.error().message);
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
                          library::hydrate::removeLocalCopies(*library, free, roots).text() + kept, 0, {}}
                    : Reply {Reply::Kind::Error, tr("Not removed: %1").arg(library.error().message), 0, {}};
                QMetaObject::invokeMethod(
                    this, [this, reply = std::move(reply)] { handle(reply); }, Qt::QueuedConnection);
            });
        });
}

void VideosPage::linkOpenTimeline()
{
    withBridge(tr("Reading the open timeline in Resolve…"), [](const resolve::Bridge &bridge) {
        auto linked = [&]() -> Result<std::pair<std::int64_t, QString>> {
            GR_LET(read, readTimeline(bridge, std::nullopt, std::nullopt));
            GR_LET(library, Library::openDefault());
            return linkFound(library, read.project, read.timeline, read.found);
        }();
        return linked ? Reply {Reply::Kind::Linked, linked->second, linked->first, {}}
                      : Reply {Reply::Kind::Error, tr("Not linked: %1").arg(linked.error().message), 0, {}};
    });
}

void VideosPage::say(const QString &text)
{
    m_status->setText(text);
}

QString VideosPage::status() const
{
    return m_status->text();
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

} // namespace ghostrun::app
