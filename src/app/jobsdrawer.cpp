#include "app/jobsdrawer.h"

#include "app/appearance.h"
#include "app/dialogs.h"
#include "app/runner.h"
#include "render/encode.h"

#include <KColorScheme>
#include <QDesktopServices>
#include <QFileInfo>
#include <QFrame>
#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QProgressBar>
#include <QPushButton>
#include <QScrollArea>
#include <QStyle>
#include <QToolButton>
#include <QUrl>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>

namespace ghostrun::app {

QString combinedActivity(const std::vector<Task> &tasks, const QString &renders)
{
    std::vector<const Task *> running;
    for (const Task &t : tasks) {
        if (t.state == TaskState::Running) {
            running.push_back(&t);
        }
    }
    QString text;
    if (running.size() == 1) {
        text = running.front()->title;
    } else if (running.size() > 1) {
        text = QStringLiteral("%1 running").arg(running.size());
    }
    QStringList parts;
    for (const QString &part : {text, renders}) {
        if (!part.isEmpty()) {
            parts << part;
        }
    }
    return parts.join(QStringLiteral(" · "));
}

namespace {

/// A progress bar showing `fraction`, or busy when there's none.
void setBar(QProgressBar *bar, std::optional<double> fraction)
{
    if (fraction) {
        bar->setRange(0, 1000);
        bar->setValue(static_cast<int>(std::lround(std::clamp(*fraction, 0.0, 1.0) * 1000)));
    } else {
        bar->setRange(0, 0);
    }
}

} // namespace

JobsDrawer::JobsDrawer(Shared *shared, QWidget *parent)
    : QWidget(parent)
    , m_shared(shared)
{
    auto *outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    auto *scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    outer->addWidget(scroll);
    auto *content = new QWidget(scroll);
    scroll->setWidget(content);
    auto *layout = new QVBoxLayout(content);

    m_tasksSection = new QWidget(content);
    auto *section = new QVBoxLayout(m_tasksSection);
    section->setContentsMargins(0, 0, 0, 0);
    auto *head = new QHBoxLayout;
    auto *title = new QLabel(tr("Library and Videos"), m_tasksSection);
    QFont bold = title->font();
    bold.setBold(true);
    title->setFont(bold);
    head->addWidget(title, 1);
    auto *clear = new QPushButton(tr("Clear done"), m_tasksSection);
    clear->setFlat(true);
    clear->setToolTip(tr("Take finished work off the list"));
    connect(clear, &QPushButton::clicked, m_shared, &Shared::tasksClearDone);
    head->addWidget(clear);
    section->addLayout(head);
    m_tasksList = new QVBoxLayout;
    m_tasksList->setSpacing(style()->pixelMetric(QStyle::PM_LayoutVerticalSpacing));
    section->addLayout(m_tasksList);
    layout->addWidget(m_tasksSection);

    m_idle = new QLabel(
        tr("Nothing running. Copies, proxies, previews and marker placing show here while they run."),
        content);
    m_idle->setWordWrap(true);
    m_idle->setAlignment(Qt::AlignCenter);
    dim(m_idle);
    layout->addWidget(m_idle);
    layout->addWidget(buildRenders(content));
    layout->addStretch(1);

    connect(m_shared, &Shared::changed, this, [this](Change change) {
        switch (change) {
        case Change::Tasks:
            showTasks();
            break;
        case Change::Render:
            queueRuns(m_shared->takeRunsToRender());
            m_running = true;
            next();
            break;
        case Change::Settings:
            showFolder();
            break;
        default:
            break;
        }
    });
    showTasks();
    showFolder();
    showRenders();
}

JobsDrawer::~JobsDrawer()
{
    // Stop a render running, and wait for it, before the drawer goes.
    if (m_cancel) {
        m_cancel->store(true);
    }
    m_runner.reset();
}

QString JobsDrawer::activity() const
{
    return combinedActivity(m_shared->tasks(), renders::activityText(m_items));
}

QWidget *JobsDrawer::buildRenders(QWidget *parent)
{
    auto *section = new QWidget(parent);
    auto *v = new QVBoxLayout(section);
    v->setContentsMargins(0, 0, 0, 0);
    auto *title = new QLabel(tr("Overlays"), section);
    QFont bold = title->font();
    bold.setBold(true);
    title->setFont(bold);
    v->addWidget(title);
    auto *where = new QHBoxLayout;
    m_folder = new QLabel(section);
    m_folder->setWordWrap(true);
    dim(m_folder);
    where->addWidget(m_folder, 1);
    auto *change = new QPushButton(tr("Change…"), section);
    change->setToolTip(tr("What overlays compare with, the ghost, and where they go (Settings → Overlays)"));
    where->addWidget(change, 0, Qt::AlignTop);
    v->addLayout(where);

    auto *bar = new QHBoxLayout;
    m_add = new QPushButton(tr("Add unrendered"), section);
    m_add->setToolTip(tr("Queue every counted run whose overlay hasn't been rendered, or is out of date"));
    m_clear = new QPushButton(tr("Clear done"), section);
    m_clear->setToolTip(tr("Take finished renders off the list"));
    m_stop = new QPushButton(tr("Stop"), section);
    m_start = new QPushButton(tr("Render"), section);
    m_start->setDefault(true);
    bar->addWidget(m_add);
    bar->addStretch(1);
    bar->addWidget(m_clear);
    bar->addWidget(m_stop);
    bar->addWidget(m_start);
    v->addLayout(bar);

    m_empty
        = new QLabel(tr("Nothing to render. Tick clips in the Library (or runs on Tracks) and press Render "
                        "overlays, or add every run that has no overlay yet."),
            section);
    m_empty->setWordWrap(true);
    dim(m_empty);
    v->addWidget(m_empty);
    m_renderList = new QVBoxLayout;
    m_renderList->setSpacing(style()->pixelMetric(QStyle::PM_LayoutVerticalSpacing));
    v->addLayout(m_renderList);
    m_renderStatus = new QLabel(section);
    m_renderStatus->setWordWrap(true);
    v->addWidget(m_renderStatus);

    connect(change, &QPushButton::clicked, this, &JobsDrawer::wantSettings);
    connect(m_add, &QPushButton::clicked, this, [this] { addUnrendered(); });
    connect(m_clear, &QPushButton::clicked, this, [this] { clearRenders(); });
    connect(m_stop, &QPushButton::clicked, this, [this] { stopRenders(); });
    connect(m_start, &QPushButton::clicked, this, [this] { startRenders(); });
    return section;
}

QString JobsDrawer::renderStatus() const
{
    return m_renderStatus->text();
}

void JobsDrawer::say(const QString &text)
{
    m_renderStatus->setText(text);
}

void JobsDrawer::showFolder()
{
    m_folder->setText(renders::folderText(m_shared->settings()));
}

void JobsDrawer::queueRuns(const QStringList &ids)
{
    renders::queue(m_items, ids, dialogs::load(m_shared));
}

void JobsDrawer::addUnrendered()
{
    const auto &settings = m_shared->settings();
    if (!settings.runDatabase) {
        say(tr("Choose your run database first (Settings)."));
        return;
    }
    auto db = timer::TimerDatabase::load(*settings.runDatabase);
    if (!db) {
        say(tr("The run database couldn't be read: %1").arg(db.error().message));
        return;
    }
    auto done = library::Library::openDefault().and_then([](library::Library l) { return l.renders(); });
    const QStringList ids
        = renders::unrendered(*db, done.value_or(QHash<QString, library::Rendered>()), settings.ghost);
    renders::queue(m_items, ids, std::move(*db));
    if (ids.isEmpty()) {
        say(tr("Every counted run's overlay is rendered and up to date."));
    } else {
        say(ids.size() == 1 ? tr("Added 1 run. Press Render to start.")
                            : tr("Added %1 runs. Press Render to start.").arg(ids.size()));
    }
    showRenders();
}

void JobsDrawer::startRenders()
{
    m_running = true;
    for (auto &item : m_items) {
        if (item.status == renders::Status::Stopped) {
            item.status = renders::Status::Queued;
        }
    }
    next();
}

void JobsDrawer::stopRenders()
{
    m_running = false;
    if (m_cancel) {
        m_cancel->store(true);
    }
    say(tr("Stopping…"));
}

void JobsDrawer::clearRenders()
{
    std::erase_if(m_items, [](const renders::Item &i) {
        return i.status != renders::Status::Queued && i.status != renders::Status::Rendering;
    });
    showRenders();
}

void JobsDrawer::next()
{
    const bool busy = std::ranges::any_of(
        m_items, [](const renders::Item &i) { return i.status == renders::Status::Rendering; });
    if (busy) {
        showRenders();
        return;
    }
    const auto waiting = std::ranges::find_if(
        m_items, [](const renders::Item &i) { return i.status == renders::Status::Queued; });
    if (!m_running || waiting == m_items.end()) {
        m_running = m_running && waiting != m_items.end();
        say(renders::summary(m_items));
        showRenders();
        return;
    }
    const QString runId = waiting->runId;
    auto job = renders::prepare(m_shared->settings(), runId);
    if (!job) {
        waiting->status = renders::Status::Failed;
        waiting->detail = job.error().message;
        next();
        return;
    }
    waiting->clip = job->clip;
    waiting->out = job->out;
    waiting->status = renders::Status::Rendering;
    waiting->fraction = 0;
    m_cancel = std::make_shared<std::atomic<bool>>(false);
    if (!m_runner) {
        m_runner = std::make_unique<Runner>();
    }
    say(tr("Rendering %1…").arg(runId));
    m_runner->run([this, job = std::move(*job), cancel = m_cancel](const std::stop_token &stop) {
        std::stop_callback onStop(stop, [&cancel] { cancel->store(true); });
        // Progress comes from the encoding threads: a post every half per cent is plenty.
        std::atomic<long> shown {-1};
        auto result = renders::render(job, *cancel, [&](double fraction) {
            const long step = std::lround(fraction * 200);
            long before = shown.load();
            if (step > before && shown.compare_exchange_strong(before, step)) {
                QMetaObject::invokeMethod(
                    this, [this, id = job.runId, fraction] { progressed(id, fraction); },
                    Qt::QueuedConnection);
            }
        });
        QMetaObject::invokeMethod(
            this,
            [this, id = job.runId, result = std::move(result)]() mutable { rendered(id, std::move(result)); },
            Qt::QueuedConnection);
    });
    showRenders();
}

void JobsDrawer::progressed(const QString &runId, double fraction)
{
    for (std::size_t i = 0; i < m_items.size(); ++i) {
        auto &item = m_items[i];
        if (item.runId == runId && item.status == renders::Status::Rendering) {
            item.fraction = fraction;
            if (i < m_renderRows.size()) {
                if (auto *bar = m_renderRows[i]->findChild<QProgressBar *>()) {
                    setBar(bar, fraction);
                }
            }
        }
    }
}

void JobsDrawer::rendered(const QString &runId, Result<library::Rendered> result)
{
    const auto it = std::ranges::find_if(m_items, [&](const renders::Item &i) { return i.runId == runId; });
    if (it != m_items.end()) {
        if (result) {
            it->status = renders::Status::Done;
            it->detail = renders::startsAt(*result);
        } else if (result.error().kind == render::CancelledError) {
            it->status = renders::Status::Stopped;
            it->detail.clear();
        } else {
            it->status = renders::Status::Failed;
            it->detail = result.error().message;
        }
    }
    next();
}

void JobsDrawer::showRenders()
{
    for (QWidget *w : m_renderRows) {
        w->hide();
        w->deleteLater();
    }
    m_renderRows.clear();
    for (const auto &item : m_items) {
        m_renderRows.push_back(renderRow(item));
        m_renderList->addWidget(m_renderRows.back());
    }
    const auto any = [&](auto pred) { return std::ranges::any_of(m_items, pred); };
    const bool rendering = any([](const renders::Item &i) { return i.status == renders::Status::Rendering; });
    const bool waiting = any([](const renders::Item &i) {
        return i.status == renders::Status::Queued || i.status == renders::Status::Stopped;
    });
    m_empty->setVisible(m_items.empty());
    m_start->setVisible(!rendering);
    m_start->setEnabled(waiting);
    m_stop->setVisible(rendering);
    m_clear->setEnabled(any([](const renders::Item &i) {
        return i.status != renders::Status::Queued && i.status != renders::Status::Rendering;
    }));
    emit activityChanged(activity());
}

QWidget *JobsDrawer::renderRow(const renders::Item &item)
{
    auto *frame = new QFrame(this);
    frame->setFrameShape(QFrame::StyledPanel);
    const QString title
        = item.course.isEmpty() ? item.runId : QStringLiteral("%1 · %2").arg(item.course, item.runId);
    frame->setAccessibleName(title);
    auto *layout = new QVBoxLayout(frame);
    auto *top = new QHBoxLayout;
    auto *name = new QLabel(title, frame);
    name->setWordWrap(true);
    top->addWidget(name, 1);
    auto *detail = new QLabel(renders::itemText(item), frame);
    detail->setWordWrap(true);
    const KColorScheme scheme(QPalette::Active, KColorScheme::View);
    std::optional<KColorScheme::ForegroundRole> role;
    switch (item.status) {
    case renders::Status::Done:
        role = KColorScheme::PositiveText;
        break;
    case renders::Status::Failed:
        role = KColorScheme::NegativeText;
        break;
    case renders::Status::Stopped:
        role = KColorScheme::NeutralText;
        break;
    default:
        dim(detail);
        break;
    }
    if (role) {
        QPalette p = detail->palette();
        p.setBrush(QPalette::WindowText, scheme.foreground(*role));
        detail->setPalette(p);
    }
    if (item.status == renders::Status::Done && item.out) {
        auto *open = new QToolButton(frame);
        open->setIcon(QIcon::fromTheme(QStringLiteral("folder-open")));
        open->setAutoRaise(true);
        open->setToolTip(tr("Show the overlay in its folder"));
        open->setAccessibleName(tr("Show the overlay in its folder"));
        const QString folder = QFileInfo(*item.out).path();
        connect(open, &QToolButton::clicked, this,
            [folder] { QDesktopServices::openUrl(QUrl::fromLocalFile(folder)); });
        top->addWidget(open, 0, Qt::AlignTop);
    }
    if (item.status != renders::Status::Rendering) {
        auto *remove = new QToolButton(frame);
        remove->setIcon(QIcon::fromTheme(QStringLiteral("window-close")));
        remove->setAutoRaise(true);
        remove->setToolTip(tr("Take it off the list"));
        remove->setAccessibleName(tr("Take it off the list"));
        const QString id = item.runId;
        connect(remove, &QToolButton::clicked, this, [this, id] {
            std::erase_if(m_items, [&](const renders::Item &i) { return i.runId == id; });
            showRenders();
        });
        top->addWidget(remove, 0, Qt::AlignTop);
    }
    layout->addLayout(top);
    layout->addWidget(detail);
    if (item.status == renders::Status::Rendering) {
        auto *bar = new QProgressBar(frame);
        bar->setTextVisible(false);
        setBar(bar, item.fraction);
        layout->addWidget(bar);
    }
    return frame;
}

void JobsDrawer::showTasks()
{
    const auto &tasks = m_shared->tasks();
    m_tasksSection->setVisible(!tasks.empty());
    m_idle->setVisible(tasks.empty());
    const bool same = m_rows.size() == tasks.size()
        && std::ranges::equal(
            m_rows, tasks, [](const Row &r, const Task &t) { return r.key == t.key && r.state == t.state; });
    if (same) {
        // Only progress moved: update in place, so the rows don't flicker.
        for (std::size_t i = 0; i < tasks.size(); ++i) {
            m_rows[i].detail->setText(tasks[i].detail);
            m_rows[i].detail->setVisible(!tasks[i].detail.isEmpty());
            if (m_rows[i].bar != nullptr) {
                setBar(m_rows[i].bar, tasks[i].fraction);
            }
        }
    } else {
        // Later: a row's own button may be what changed the list.
        for (const Row &r : m_rows) {
            r.widget->hide();
            r.widget->deleteLater();
        }
        m_rows.clear();
        for (const Task &t : tasks) {
            m_rows.push_back(taskRow(t));
            m_tasksList->addWidget(m_rows.back().widget);
        }
    }
    emit activityChanged(activity());
}

JobsDrawer::Row JobsDrawer::taskRow(const Task &t)
{
    // The title with Stop (or, once it's ended, how and a close button) on
    // its right; what it's doing under it, then its progress.
    auto *frame = new QFrame(m_tasksSection);
    frame->setFrameShape(QFrame::StyledPanel);
    frame->setAccessibleName(t.title);
    auto *layout = new QVBoxLayout(frame);
    auto *top = new QHBoxLayout;
    if (t.state != TaskState::Running) {
        auto *icon = new QLabel(frame);
        const int size = style()->pixelMetric(QStyle::PM_SmallIconSize);
        const bool ok = t.state == TaskState::Done;
        icon->setPixmap(
            QIcon::fromTheme(ok ? QStringLiteral("emblem-success") : QStringLiteral("emblem-error"))
                .pixmap(size));
        icon->setAccessibleName(ok ? tr("Done") : tr("Failed"));
        top->addWidget(icon, 0, Qt::AlignTop);
    }
    auto *title = new QLabel(t.title, frame);
    title->setWordWrap(true);
    top->addWidget(title, 1);
    auto *detail = new QLabel(t.detail, frame);
    detail->setWordWrap(true);
    detail->setVisible(!t.detail.isEmpty());
    dim(detail);
    QProgressBar *bar = nullptr;
    if (t.state == TaskState::Running) {
        if (t.canStop()) {
            auto *stop = new QPushButton(tr("Stop"), frame);
            const QString key = t.key;
            connect(stop, &QPushButton::clicked, this, [this, stop, key] {
                stop->setEnabled(false);
                m_shared->taskStop(key);
            });
            top->addWidget(stop, 0, Qt::AlignTop);
        }
        layout->addLayout(top);
        layout->addWidget(detail);
        bar = new QProgressBar(frame);
        bar->setTextVisible(false);
        setBar(bar, t.fraction);
        layout->addWidget(bar);
    } else {
        auto *remove = new QToolButton(frame);
        remove->setIcon(QIcon::fromTheme(QStringLiteral("window-close")));
        remove->setAutoRaise(true);
        remove->setToolTip(tr("Take it off the list"));
        remove->setAccessibleName(tr("Take it off the list"));
        const QString key = t.key;
        connect(remove, &QToolButton::clicked, this, [this, key] { m_shared->taskRemove(key); });
        top->addWidget(remove, 0, Qt::AlignTop);
        layout->addLayout(top);
        layout->addWidget(detail);
    }
    return Row {t.key, t.state, frame, detail, bar};
}

} // namespace ghostrun::app
