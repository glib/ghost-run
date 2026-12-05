#include "app/importpage.h"

#include "app/appearance.h"
#include "app/importworker.h"
#include "app/shared.h"
#include "ingest/cards.h"
#include "ingest/diagnostics.h"
#include "ingest/settings.h"
#include "library/thumbs.h"

#include <KColorScheme>
#include <KMessageWidget>
#include <KSeparator>
#include <QAction>
#include <QButtonGroup>
#include <QCheckBox>
#include <QDebug>
#include <QDesktopServices>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFont>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QMouseEvent>
#include <QPixmap>
#include <QProgressBar>
#include <QPushButton>
#include <QScrollArea>
#include <QStackedWidget>
#include <QStyle>
#include <QTimer>
#include <QToolButton>
#include <QUrl>
#include <QVBoxLayout>

namespace ghostrun::app {

using ingest::Candidate;
using namespace importpage;

namespace {

/// A thumbnail's size in the list.
constexpr QSize ThumbSize {160, 90};

void tone(QLabel *label, Tone tone)
{
    QPalette p = label->palette();
    const KColorScheme scheme(QPalette::Active, KColorScheme::View);
    switch (tone) {
    case Tone::Plain:
        p = QPalette();
        break;
    case Tone::Good:
        p.setBrush(QPalette::WindowText, scheme.foreground(KColorScheme::PositiveText));
        break;
    case Tone::Warning:
        p.setBrush(QPalette::WindowText, scheme.foreground(KColorScheme::NeutralText));
        break;
    case Tone::Bad:
        p.setBrush(QPalette::WindowText, scheme.foreground(KColorScheme::NegativeText));
        break;
    }
    label->setPalette(p);
}

KMessageWidget::MessageType messageType(Tone tone)
{
    switch (tone) {
    case Tone::Good:
        return KMessageWidget::Positive;
    case Tone::Warning:
        return KMessageWidget::Warning;
    case Tone::Bad:
        return KMessageWidget::Error;
    case Tone::Plain:
        break;
    }
    return KMessageWidget::Information;
}

/// A clip's row: a click anywhere but its boxes ticks it.
class ClickRow : public QWidget {
public:
    using QWidget::QWidget;
    std::function<void()> clicked;

protected:
    void mouseReleaseEvent(QMouseEvent *event) override
    {
        if (event->button() == Qt::LeftButton && rect().contains(event->position().toPoint()) && clicked) {
            clicked();
        }
        QWidget::mouseReleaseEvent(event);
    }
};

QString joined(const QString &folder, const QString &relative)
{
    return QDir(folder).filePath(relative);
}

} // namespace

ImportPage::ImportPage(Shared *shared, QWidget *parent)
    : QWidget(parent)
    , m_shared(shared)
    , m_runner(std::make_unique<Runner>())
    , m_events(std::make_shared<ingest::EventChannel>(64))
{
    build();
    connect(m_shared, &Shared::changed, this, [this](Shared::Change change) {
        if (change == Shared::Change::Settings) {
            refresh();
        }
    });
    m_eventTimer = new QTimer(this);
    m_eventTimer->setInterval(150);
    connect(m_eventTimer, &QTimer::timeout, this, [this] { pollEvents(); });
    m_eventTimer->start();
    m_cardTimer = new QTimer(this);
    m_cardTimer->setInterval(2000);
    connect(m_cardTimer, &QTimer::timeout, this, [this] { pollCards(); });
    m_cardTimer->start();
    pollCards();
    // GHOST_RUN_IMPORT_FROM=<folder> lists that folder at start: for screenshots.
    if (const QString folder = qEnvironmentVariable("GHOST_RUN_IMPORT_FROM"); !folder.isEmpty()) {
        scan(folder);
    }
    refresh();
}

ImportPage::~ImportPage()
{
    // Stop the import (after the files being worked on) and wait for it.
    m_cancel.request();
    m_events->close();
    m_runner.reset();
    m_thumbs.reset();
}

QString ImportPage::summary() const
{
    return m_summary->text();
}

QString ImportPage::result() const
{
    return m_state.result ? m_state.result->first : QString();
}

QString ImportPage::clipStatus(const QString &relative) const
{
    const auto it = m_rows.find(relative);
    return it == m_rows.end() ? QString() : it->status->text();
}

void ImportPage::build()
{
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    // The toolbar's actions.
    m_importAction = new QAction(QIcon::fromTheme(QStringLiteral("document-import")), tr("Import"), this);
    m_importAction->setToolTip(
        tr("Copy the ticked clips to the NAS, verify them and make the editing copies"));
    m_stopAction = new QAction(QIcon::fromTheme(QStringLiteral("process-stop")), tr("Stop"), this);
    m_stopAction->setToolTip(tr("Stop after the files being worked on now"));
    m_fromFolder
        = new QAction(QIcon::fromTheme(QStringLiteral("folder-open")), tr("Import from Folder…"), this);
    m_fromFolder->setToolTip(tr("List the clips in a folder instead of a card"));
    m_destinations = new QAction(QIcon::fromTheme(QStringLiteral("configure")), tr("Destinations…"), this);
    m_destinations->setToolTip(tr("Choose where originals and editing copies go, in Settings"));
    m_separator = new QAction(this);
    m_separator->setSeparator(true);

    // Where things go, and the cards found.
    auto *top = new QVBoxLayout;
    const int gap = style()->pixelMetric(QStyle::PM_LayoutHorizontalSpacing);
    top->setContentsMargins(gap, gap, gap, gap);
    m_where = new QLabel(this);
    m_where->setWordWrap(true);
    m_where->setTextFormat(Qt::RichText);
    m_where->setForegroundRole(QPalette::PlaceholderText);
    top->addWidget(m_where);

    m_setup = new KMessageWidget(
        tr("Choose where originals go (a folder on your NAS) and where editing copies go, in Settings."),
        this);
    m_setup->setMessageType(KMessageWidget::Information);
    m_setup->setWordWrap(true);
    m_setup->setCloseButtonVisible(false);
    auto *setupAction = new QAction(tr("Settings…"), m_setup);
    m_setup->addAction(setupAction);
    m_setup->hide();
    top->addWidget(m_setup);

    // Cards found, or the folder listed.
    m_sources = new QHBoxLayout;
    top->addLayout(m_sources);
    layout->addLayout(top);
    layout->addWidget(new KSeparator(this));

    m_views = new QStackedWidget(this);
    m_empty = new QWidget(m_views);
    {
        auto *v = new QVBoxLayout(m_empty);
        v->addStretch();
        auto *icon = new QLabel(m_empty);
        icon->setPixmap(QIcon::fromTheme(QStringLiteral("media-flash")).pixmap(64));
        icon->setAlignment(Qt::AlignCenter);
        v->addWidget(icon);
        auto *what = heading(tr("Insert a camera card"), m_empty);
        what->setAlignment(Qt::AlignCenter);
        v->addWidget(what);
        auto *how
            = new QLabel(tr("Ghost Run finds it as soon as it's mounted. Or import from a folder."), m_empty);
        how->setAlignment(Qt::AlignCenter);
        how->setWordWrap(true);
        how->setForegroundRole(QPalette::PlaceholderText);
        v->addWidget(how);
        auto *pick = new QToolButton(m_empty);
        pick->setDefaultAction(m_fromFolder);
        pick->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
        v->addWidget(pick, 0, Qt::AlignHCenter);
        v->addStretch();
    }
    m_views->addWidget(m_empty);

    m_listArea = new QWidget(m_views);
    auto *area = new QVBoxLayout(m_listArea);
    area->setContentsMargins(0, 0, 0, 0);
    m_result = new KMessageWidget(m_listArea);
    m_result->setWordWrap(true);
    m_result->setCloseButtonVisible(false);
    m_retry = new QAction(QIcon::fromTheme(QStringLiteral("view-refresh")), tr("Try Again"), m_result);
    m_openNas = new QAction(QIcon::fromTheme(QStringLiteral("folder-open")), tr("Open NAS Folder"), m_result);
    m_showLibrary = new QAction(tr("Show in Library"), m_result);
    m_result->hide();
    area->addWidget(m_result);
    auto *scroll = new QScrollArea(m_listArea);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setBackgroundRole(QPalette::Base);
    scroll->setWidgetResizable(true);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    auto *listWidget = new QWidget(scroll);
    listWidget->setBackgroundRole(QPalette::Base);
    m_list = new QVBoxLayout(listWidget);
    m_list->setSpacing(0);
    m_list->addStretch();
    scroll->setWidget(listWidget);
    area->addWidget(scroll, 1);
    m_views->addWidget(m_listArea);
    layout->addWidget(m_views, 1);

    layout->addWidget(new KSeparator(this));
    auto *footer = new QHBoxLayout;
    footer->setContentsMargins(gap, gap / 2, gap, gap / 2);
    m_summary = new QLabel(this);
    m_summary->setWordWrap(true);
    footer->addWidget(m_summary, 1);
    m_keepAll = new QCheckBox(tr("Keep all here to edit now"), this);
    m_keepAll->setToolTip(
        tr("Local copies are removed once the originals are verified on the NAS, unless kept. "
           "Kept clips get a proxy too."));
    footer->addWidget(m_keepAll);
    layout->addLayout(footer);
    m_progress = new QProgressBar(this);
    m_progress->setRange(0, 1000);
    m_progress->setTextVisible(false);
    m_progress->hide();
    layout->addWidget(m_progress);

    connect(m_destinations, &QAction::triggered, this, &ImportPage::wantSettings);
    connect(setupAction, &QAction::triggered, this, &ImportPage::wantSettings);
    connect(m_fromFolder, &QAction::triggered, this, [this] { chooseFolder(); });
    connect(m_importAction, &QAction::triggered, this, [this] { startImport(); });
    connect(m_stopAction, &QAction::triggered, this, [this] {
        m_cancel.request();
        m_stopAction->setEnabled(false);
        m_summary->setText(tr("Stopping after the files being worked on now…"));
    });
    connect(m_keepAll, &QCheckBox::toggled, this, [this](bool on) {
        if (m_syncing) {
            return;
        }
        m_state.keepAll = on;
        refresh();
    });
    connect(m_retry, &QAction::triggered, this, [this] { retry(); });
    connect(
        m_showLibrary, &QAction::triggered, this, [this] { m_shared->notify(Shared::Change::ShowLibrary); });
    connect(m_openNas, &QAction::triggered, this, [this] { openNasFolder(); });
}

void ImportPage::work(std::function<void(const ingest::Cancel &)> job)
{
    m_cancel = ingest::Cancel();
    m_runner->run([cancel = m_cancel, job = std::move(job)](const std::stop_token &) { job(cancel); });
}

void ImportPage::pollCards()
{
    std::vector<ingest::cards::Card> found = ingest::cards::find();
    if (found == m_state.cards) {
        return;
    }
    std::optional<QString> fresh;
    for (const auto &c : found) {
        if (std::ranges::find(m_state.cards, c) == m_state.cards.end()) {
            fresh = c.path;
            break;
        }
    }
    // The listed card was taken out (a folder stays listed).
    const auto isCard = [](const std::vector<ingest::cards::Card> &cards, const QString &path) {
        return std::ranges::find(cards, path, &ingest::cards::Card::path) != cards.end();
    };
    const bool listedCardGone
        = m_state.source && isCard(m_state.cards, *m_state.source) && !isCard(found, *m_state.source);
    m_state.cards = std::move(found);
    if (m_state.idle() && listedCardGone) {
        m_state.source.reset();
        m_state.candidates.clear();
        m_state.result.reset();
        m_state.batch.reset();
        fill();
    }
    // A card just put in is listed straight away, unless something's running.
    if (m_state.idle() && fresh) {
        scan(*fresh);
    } else {
        refresh();
    }
}

void ImportPage::scan(const QString &source)
{
    if (!m_state.idle()) {
        return;
    }
    m_state.source = source;
    m_state.candidates.clear();
    m_state.batch.reset();
    m_state.result.reset();
    m_state.progress.clear();
    fill();
    begin(Busy::Scanning);
    m_summary->setText(tr("Reading the card…"));
    work([this, source](const ingest::Cancel &cancel) {
        auto read = importpage::scan(source, cancel, [this](std::size_t n) {
            QMetaObject::invokeMethod(
                this, [this, n] { m_summary->setText(tr("Reading the card… %1 files so far").arg(n)); },
                Qt::QueuedConnection);
        });
        QMetaObject::invokeMethod(
            this,
            [this, read = std::move(read)]() mutable {
                if (read) {
                    scanned(std::move(*read));
                } else {
                    failed(read.error().message);
                }
            },
            Qt::QueuedConnection);
    });
}

void ImportPage::begin(Busy busy)
{
    m_state.busy = busy;
    m_stopAction->setEnabled(true);
    refresh();
}

void ImportPage::chooseFolder()
{
    auto *dialog = new QFileDialog(this, tr("Import from a folder"));
    dialog->setFileMode(QFileDialog::Directory);
    dialog->setOption(QFileDialog::ShowDirsOnly);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    connect(dialog, &QFileDialog::fileSelected, this, [this](const QString &folder) { scan(folder); });
    dialog->open();
}

void ImportPage::scanned(Scanned scanned)
{
    if (m_state.source != scanned.source) {
        return;
    }
    m_state.ticked.clear();
    for (const Candidate *c : clips(scanned.candidates)) {
        if (!scanned.imported.contains(c->relative)) {
            m_state.ticked.insert(c->relative);
        }
    }
    m_state.candidates = std::move(scanned.candidates);
    m_state.imported = std::move(scanned.imported);
    m_state.thumbs.clear();
    m_state.busy = Busy::No;
    // Thumbnails for this listing, the first rows first (the maker takes the
    // newest asked first).
    m_thumbs = std::make_unique<librarypage::Maker>(
        [cache = library::thumbs::cacheDir()](const librarypage::Maker::Job &job) -> std::optional<QString> {
            auto png = library::thumbs::thumbnail(job.source, cache);
            return png ? std::optional(*png) : std::nullopt;
        },
        [this](QString clip, std::optional<QString> png) {
            if (png) {
                QMetaObject::invokeMethod(
                    this, [this, clip = std::move(clip), png = *png] { thumbReady(clip, png); },
                    Qt::QueuedConnection);
            }
        });
    const auto listed = clips(m_state.candidates);
    for (auto it = listed.rbegin(); it != listed.rend(); ++it) {
        m_thumbs->ask({(*it)->relative, joined(scanned.source, (*it)->relative), 0});
    }
    fill();
    refresh();
}

void ImportPage::thumbReady(const QString &relative, const QString &png)
{
    m_state.thumbs.insert(relative, png);
    if (const auto it = m_rows.find(relative); it != m_rows.end()) {
        const QPixmap pixmap(png);
        it->thumb->setPixmap(
            pixmap.scaled(ThumbSize, Qt::KeepAspectRatioByExpanding, Qt::SmoothTransformation)
                .copy(QRect(QPoint(0, 0), ThumbSize)));
    }
}

void ImportPage::failed(const QString &why)
{
    const bool importing = m_state.busy == Busy::Importing;
    m_state.busy = Busy::No;
    m_state.result = std::pair {importing ? tr("The import didn't run: %1").arg(firstLine(why))
                                          : tr("The card couldn't be read: %1").arg(firstLine(why)),
        Tone::Bad};
    refresh();
}

void ImportPage::startImport()
{
    auto settings = ingest::Settings::load();
    if (!settings) {
        m_summary->setText(tr("Import settings couldn't be read: %1").arg(settings.error().message));
        return;
    }
    if (!m_state.source || !m_state.idle()) {
        return;
    }
    auto candidates = selection(m_state.candidates, m_state.ticked);
    if (std::ranges::none_of(candidates, &Candidate::selected)) {
        return;
    }
    settings->source = *m_state.source;
    settings->workflow = ingest::Workflow::Ingest;
    m_state.result.reset();
    m_state.progress.clear();
    begin(Busy::Importing);
    m_summary->setText(tr("Checking the NAS and free space…"));
    const auto started = startedReporter();
    const auto settling = settlingReporter();
    work([this, settings = std::move(*settings), candidates = std::move(candidates), keep = m_state.kept(),
             events = m_events, started, settling](const ingest::Cancel &cancel) {
        auto result = importBatch(settings, candidates, keep, cancel, events, started, settling);
        QMetaObject::invokeMethod(
            this, [this, result = std::move(result)]() mutable { imported(std::move(result)); },
            Qt::QueuedConnection);
    });
}

std::function<void(const ingest::Batch &)> ImportPage::startedReporter()
{
    return [this](const ingest::Batch &batch) {
        QMetaObject::invokeMethod(
            this,
            [this, batch] {
                m_state.batch = batch;
                updateProgress();
            },
            Qt::QueuedConnection);
    };
}

Settling ImportPage::settlingReporter()
{
    return [this](std::size_t done, std::size_t total, const QString &step, double fraction) {
        QMetaObject::invokeMethod(
            this,
            [this, done, total, step, fraction] {
                m_summary->setText(tr("Making %1 · clip %2 of %3")
                        .arg(step == QLatin1String("proxy") ? tr("a proxy") : tr("previews"))
                        .arg(done + 1)
                        .arg(total));
                m_progress->show();
                m_progress->setValue(static_cast<int>((static_cast<double>(done) + fraction)
                    / static_cast<double>(std::max<std::size_t>(total, 1)) * 1000.0));
            },
            Qt::QueuedConnection);
    };
}

void ImportPage::retry()
{
    if (!m_state.batch || !m_state.idle()) {
        return;
    }
    const QString id = m_state.batch->id;
    m_state.result.reset();
    begin(Busy::Importing);
    work([this, id, keep = m_state.kept(), events = m_events, started = startedReporter(),
             settling = settlingReporter()](const ingest::Cancel &cancel) {
        auto result = importpage::retry(id, keep, cancel, events, started, settling);
        QMetaObject::invokeMethod(
            this, [this, result = std::move(result)]() mutable { imported(std::move(result)); },
            Qt::QueuedConnection);
    });
}

void ImportPage::imported(Result<Imported> result)
{
    // Events still queued belong to the batch just finished.
    pollEvents();
    if (!result) {
        failed(result.error().message);
        return;
    }
    if (!result->settled.originals.isEmpty()) {
        m_shared->imported(result->settled.originals);
    }
    finished(m_state, std::move(result->batch), result->settled);
    updateProgress();
    refresh();
}

void ImportPage::openNasFolder()
{
    if (!m_state.batch) {
        return;
    }
    if (const auto folder = nasFolder(*m_state.batch)) {
        if (!QDesktopServices::openUrl(QUrl::fromLocalFile(*folder))) {
            m_summary->setText(tr("%1 couldn't be opened.").arg(*folder));
        }
    }
}

void ImportPage::pollEvents()
{
    bool changed = false;
    while (auto event = m_events->receive(0)) {
        changed |= apply(m_state, *event);
    }
    if (changed) {
        updateProgress();
    }
}

void ImportPage::fill()
{
    // The rows and day headings, all but the stretch at the end.
    while (m_list->count() > 1) {
        QLayoutItem *item = m_list->takeAt(0);
        delete item->widget();
        delete item;
    }
    m_rows.clear();
    if (!m_state.source) {
        return;
    }
    QWidget *parent = m_list->parentWidget();
    int at = 0;
    m_days.clear();
    for (const auto &[day, list] : byDay(m_state.candidates)) {
        // The day's heading ticks or unticks all its new clips.
        auto *title = new QCheckBox(dayHeading(day, list, m_state.imported), parent);
        QFont bold = title->font();
        bold.setBold(true);
        title->setFont(bold);
        title->setContentsMargins(0, 0, 0, 0);
        auto *box = new QWidget(parent);
        auto *h = new QHBoxLayout(box);
        const int gap = style()->pixelMetric(QStyle::PM_LayoutHorizontalSpacing);
        h->setContentsMargins(gap, gap * 2, gap, gap / 2);
        h->addWidget(title);
        m_list->insertWidget(at++, box);
        Day d {title, {}};
        for (const Candidate *c : list) {
            if (!m_state.imported.contains(c->relative)) {
                d.clips.append(c->relative);
            }
            m_list->insertWidget(at++, clipRow(*c));
        }
        title->setEnabled(!d.clips.isEmpty());
        connect(title, &QCheckBox::clicked, this, [this, clips = d.clips](bool) {
            // A part-ticked or unticked day ticks all; a ticked one unticks.
            const bool all
                = std::ranges::all_of(clips, [this](const QString &c) { return m_state.ticked.contains(c); });
            for (const QString &c : clips) {
                if (all) {
                    m_state.ticked.remove(c);
                } else {
                    m_state.ticked.insert(c);
                }
            }
            refresh();
        });
        m_days.push_back(std::move(d));
    }
    updateProgress();
}

QWidget *ImportPage::clipRow(const Candidate &clip)
{
    auto *row = new ClickRow(m_list->parentWidget());
    row->setToolTip(joined(m_state.source.value_or(QString()), clip.relative));
    auto *line = new QHBoxLayout(row);
    const int gap = style()->pixelMetric(QStyle::PM_LayoutHorizontalSpacing);
    line->setContentsMargins(gap, gap / 2, gap, gap / 2);
    const QString name = QFileInfo(clip.relative).fileName();
    const auto onNas = m_state.imported.find(clip.relative);

    Row r;
    r.check = new QCheckBox(row);
    r.check->setChecked(m_state.ticked.contains(clip.relative));
    r.check->setEnabled(onNas == m_state.imported.end());
    r.check->setAccessibleName(tr("Import %1").arg(name));
    line->addWidget(r.check);
    r.thumb = new QLabel(row);
    r.thumb->setFixedSize(ThumbSize);
    r.thumb->setAutoFillBackground(true);
    r.thumb->setBackgroundRole(QPalette::Dark);
    line->addWidget(r.thumb);
    auto *texts = new QVBoxLayout;
    texts->setSpacing(2);
    auto *title = new QLabel(name, row);
    texts->addWidget(title);
    auto *detail = new QLabel(clipDetail(clip), row);
    detail->setForegroundRole(QPalette::PlaceholderText);
    texts->addWidget(detail);
    line->addLayout(texts, 1);
    r.status = new QLabel(row);
    if (onNas != m_state.imported.end()) {
        r.status->setText(tr("On the NAS"));
        r.status->setToolTip(*onNas);
        tone(r.status, Tone::Good);
    } else {
        r.status->setText(tr("New"));
    }
    line->addWidget(r.status);
    r.keep = new QCheckBox(tr("Keep here"), row);
    r.keep->setToolTip(tr("Keep this clip's local copy after the import, with a proxy, to edit now"));
    r.keep->setAccessibleName(tr("Keep %1 here to edit").arg(name));
    line->addWidget(r.keep);
    m_rows.insert(clip.relative, r);
    if (const auto png = m_state.thumbs.find(clip.relative); png != m_state.thumbs.end()) {
        thumbReady(clip.relative, *png);
    }

    const QString relative = clip.relative;
    connect(r.check, &QCheckBox::toggled, this, [this, relative](bool on) {
        if (!m_syncing) {
            tick(relative, on);
        }
    });
    // A click on the row (not on its boxes) ticks it.
    row->clicked = [check = r.check] {
        if (check->isEnabled()) {
            check->toggle();
        }
    };
    connect(r.keep, &QCheckBox::toggled, this, [this, relative](bool on) {
        if (!m_syncing) {
            keepHere(relative, on);
        }
    });
    return row;
}

void ImportPage::tick(const QString &relative, bool on)
{
    if (on) {
        m_state.ticked.insert(relative);
    } else {
        m_state.ticked.remove(relative);
    }
    refresh();
}

void ImportPage::keepHere(const QString &relative, bool on)
{
    if (m_state.keepAll) {
        return;
    }
    if (on) {
        m_state.keep.insert(relative);
    } else {
        m_state.keep.remove(relative);
    }
    refresh();
}

void ImportPage::updateProgress()
{
    if (!m_state.batch) {
        return;
    }
    const ingest::Batch &batch = *m_state.batch;
    for (std::size_t index = 0; index < batch.items.size(); ++index) {
        const ingest::Item &item = batch.items[index];
        if (const auto it = m_rows.find(item.source.relative); it != m_rows.end()) {
            const auto p = m_state.progress.find(index);
            const auto [text, how] = itemStatus(item, p == m_state.progress.end() ? nullptr : &*p);
            it->status->setText(text);
            it->status->setToolTip({});
            tone(it->status, how);
        }
    }
    if (m_state.busy == Busy::Importing) {
        m_summary->setText(importingText(batch, m_state.progress));
        m_progress->show();
        m_progress->setValue(static_cast<int>(batch.verifiedFraction() * 1000.0));
    }
}

void ImportPage::fillSources()
{
    while (QLayoutItem *item = m_sources->takeAt(0)) {
        delete item->widget();
        delete item;
    }
    const bool idle = m_state.idle();
    delete m_cardGroup;
    m_cardGroup = new QButtonGroup(this);
    for (const auto &card : m_state.cards) {
        auto *b = new QToolButton(this);
        b->setText(tr("Card: %1").arg(card.name));
        b->setToolTip(card.path);
        b->setCheckable(true);
        b->setChecked(m_state.source == card.path);
        b->setEnabled(idle);
        m_cardGroup->addButton(b);
        connect(b, &QToolButton::clicked, this, [this, path = card.path] {
            if (m_state.source != path) {
                scan(path);
            }
        });
        m_sources->addWidget(b);
    }
    if (m_state.source
        && std::ranges::find(m_state.cards, *m_state.source, &ingest::cards::Card::path)
            == m_state.cards.end()) {
        auto *l = new QLabel(tr("Folder: %1").arg(*m_state.source), this);
        l->setToolTip(*m_state.source);
        m_sources->addWidget(l);
    }
    m_sources->addStretch();
}

void ImportPage::refresh()
{
    const auto settings = ingest::Settings::load().value_or(ingest::Settings {});
    const bool configured = settings.archive && settings.editing;
    const auto where = [](const std::optional<ingest::Destination> &d) {
        return d ? d->path.toHtmlEscaped() : tr("(not set)");
    };
    m_where->setText(
        tr("Originals go to <b>%1</b> · local copies to <b>%2</b>, removed once the originals are "
           "verified unless kept here")
            .arg(where(settings.archive), where(settings.editing)));
    m_setup->setVisible(!configured);
    fillSources();

    const bool idle = m_state.idle();
    const bool listing = m_state.source.has_value();
    m_views->setCurrentWidget(listing ? m_listArea : m_empty);
    for (QAction *a : m_result->actions()) {
        m_result->removeAction(a);
    }
    if (m_state.result) {
        m_result->setText(m_state.result->first);
        m_result->setMessageType(messageType(m_state.result->second));
        const bool finished = m_state.batch && idle;
        if (finished
            && std::ranges::any_of(m_state.batch->items, [](const auto &i) { return !i.complete(); })) {
            m_result->addAction(m_retry);
        }
        if (finished) {
            m_result->addAction(m_openNas);
            m_result->addAction(m_showLibrary);
        }
        m_result->show();
    } else {
        m_result->hide();
    }

    std::size_t ticked = 0;
    for (const Candidate *c : clips(m_state.candidates)) {
        ticked += m_state.ticked.contains(c->relative) ? 1 : 0;
    }
    m_stopAction->setVisible(!idle);
    m_fromFolder->setEnabled(idle);
    m_keepAll->setVisible(listing && ticked > 0);
    m_keepAll->setEnabled(idle);
    m_progress->setVisible(m_state.busy == Busy::Importing);
    m_importAction->setEnabled(idle && configured && ticked > 0);
    m_importAction->setText(importLabel(ticked));
    if (idle) {
        m_summary->setText(summaryText(m_state));
    }
    syncKeeps();
}

void ImportPage::syncKeeps()
{
    // Each row's tick and "Keep here" as the state has them: Keep here only
    // for clips being imported, and all on while "Keep all" is.
    m_syncing = true;
    const bool idle = m_state.idle();
    const QSet<QString> kept = m_state.kept();
    m_keepAll->setChecked(m_state.keepAll);
    for (auto it = m_rows.cbegin(); it != m_rows.cend(); ++it) {
        const bool onNas = m_state.imported.contains(it.key());
        const bool ticked = m_state.ticked.contains(it.key()) && !onNas;
        it->check->setChecked(m_state.ticked.contains(it.key()));
        it->check->setEnabled(idle && !onNas);
        it->keep->setVisible(ticked);
        it->keep->setChecked(kept.contains(it.key()));
        it->keep->setEnabled(idle && !m_state.keepAll);
    }
    for (const Day &d : m_days) {
        const auto n
            = std::ranges::count_if(d.clips, [this](const QString &c) { return m_state.ticked.contains(c); });
        d.box->setCheckState(n == 0   ? Qt::Unchecked
                : n == d.clips.size() ? Qt::Checked
                                      : Qt::PartiallyChecked);
        d.box->setEnabled(idle && !d.clips.isEmpty());
    }
    m_syncing = false;
}

QList<QAction *> ImportPage::toolbarActions() const
{
    return {m_importAction, m_stopAction, m_fromFolder, m_separator, m_destinations};
}

bool ImportPage::canReload() const
{
    return m_state.idle() && m_state.source.has_value();
}

void ImportPage::reloadPage()
{
    if (const auto source = m_state.source; source && m_state.idle()) {
        scan(*source);
    }
}

bool ImportPage::findInPage()
{
    return false;
}

} // namespace ghostrun::app
