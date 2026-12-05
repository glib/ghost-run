#include "app/shared.h"

#include <algorithm>

namespace ghostrun::app {

Shared::Shared(QObject *parent)
    : QObject(parent)
{
    if (auto s = library::AppSettings::load()) {
        m_settings = std::move(*s);
    } else {
        m_loadError = QStringLiteral("Settings could not be read: %1").arg(s.error().message);
    }
}

Result<void> Shared::update(const std::function<void(library::AppSettings &)> &change)
{
    change(m_settings);
    auto saved = m_settings.save();
    notify(Change::Settings);
    return saved;
}

void Shared::remember(const std::function<void(library::AppSettings &)> &change)
{
    change(m_settings);
    (void)m_settings.save();
}

void Shared::timeClip(const QString &clip)
{
    m_toTime = clip;
    notify(Change::TimeClip);
}

std::optional<QString> Shared::takeClipToTime()
{
    return std::exchange(m_toTime, std::nullopt);
}

void Shared::renderRuns(const QStringList &runIds)
{
    m_toRender << runIds;
    notify(Change::Render);
}

QStringList Shared::takeRunsToRender()
{
    return std::exchange(m_toRender, {});
}

void Shared::sendToResolve(ResolveTarget target, const QStringList &runIds)
{
    m_toResolve = std::pair {target, runIds};
    notify(Change::Resolve);
}

std::optional<std::pair<ResolveTarget, QStringList>> Shared::takeRunsForResolve()
{
    return std::exchange(m_toResolve, std::nullopt);
}

void Shared::videosChanged()
{
    notify(Change::Videos);
}

void Shared::buildVideo(std::int64_t id)
{
    m_toBuild = id;
    notify(Change::BuildVideo);
}

std::optional<std::int64_t> Shared::takeVideoToBuild()
{
    return std::exchange(m_toBuild, std::nullopt);
}

void Shared::showVideo(std::int64_t id)
{
    m_toShow = id;
    notify(Change::ShowVideo);
}

std::optional<std::int64_t> Shared::takeVideoToShow()
{
    return std::exchange(m_toShow, std::nullopt);
}

void Shared::imported(const QStringList &originals)
{
    m_imported << originals;
    notify(Change::Imported);
}

QStringList Shared::takeImported()
{
    return std::exchange(m_imported, {});
}

Task *Shared::running(const QString &key)
{
    const auto it = std::ranges::find_if(
        m_tasks, [&](const Task &t) { return t.key == key && t.state == TaskState::Running; });
    return it == m_tasks.end() ? nullptr : &*it;
}

void Shared::taskStart(const QString &key, const QString &title, std::function<void()> stop)
{
    std::erase_if(m_tasks, [&](const Task &t) { return t.key == key; });
    m_tasks.push_back(Task {key, title, QString(), std::nullopt, TaskState::Running, std::move(stop)});
    notify(Change::Tasks);
}

void Shared::taskProgress(const QString &key, const QString &detail, std::optional<double> fraction)
{
    Task *t = running(key);
    if (t == nullptr) {
        return;
    }
    t->detail = detail;
    t->fraction = fraction;
    notify(Change::Tasks);
}

void Shared::taskFinish(const QString &key, bool ok, const QString &detail)
{
    Task *t = running(key);
    if (t == nullptr) {
        return;
    }
    t->state = ok ? TaskState::Done : TaskState::Failed;
    t->detail = detail;
    t->fraction = std::nullopt;
    t->stop = nullptr;
    notify(Change::Tasks);
}

void Shared::taskRemove(const QString &key)
{
    if (std::erase_if(m_tasks, [&](const Task &t) { return t.key == key; }) > 0) {
        notify(Change::Tasks);
    }
}

void Shared::tasksClearDone()
{
    std::erase_if(m_tasks, [](const Task &t) { return t.state != TaskState::Running; });
    notify(Change::Tasks);
}

void Shared::taskStop(const QString &key)
{
    const Task *t = running(key);
    if (t != nullptr && t->canStop()) {
        // A copy: stopping may end the task, and with it this one.
        const auto stop = t->stop;
        stop();
    }
}

void Shared::notify(Change change)
{
    emit changed(change);
}

void Shared::say(const QString &text, Tone tone)
{
    emit said(text, tone);
}

} // namespace ghostrun::app
