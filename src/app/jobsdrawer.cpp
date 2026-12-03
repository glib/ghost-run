#include "app/jobsdrawer.h"

#include "app/appearance.h"

#include <QFrame>
#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QProgressBar>
#include <QPushButton>
#include <QScrollArea>
#include <QStyle>
#include <QToolButton>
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
    layout->addStretch(1);

    connect(m_shared, &Shared::changed, this, [this](Change change) {
        if (change == Change::Tasks) {
            showTasks();
        }
    });
    showTasks();
}

QString JobsDrawer::activity() const
{
    return combinedActivity(m_shared->tasks(), QString());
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
