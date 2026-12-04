#include "app/runner.h"

namespace ghostrun::app {

Runner::Runner()
    : m_thread([this](const std::stop_token &stop) {
        for (;;) {
            Job job;
            {
                std::unique_lock lock(m_mutex);
                if (!m_wake.wait(lock, stop, [this] { return !m_jobs.empty(); })) {
                    return;
                }
                job = std::move(m_jobs.front());
                m_jobs.pop_front();
            }
            job(stop);
        }
    })
{
}

Runner::~Runner()
{
    {
        const std::scoped_lock lock(m_mutex);
        m_jobs.clear();
    }
    m_thread.request_stop();
    m_wake.notify_all();
}

void Runner::run(Job job)
{
    {
        const std::scoped_lock lock(m_mutex);
        m_jobs.push_back(std::move(job));
    }
    m_wake.notify_all();
}

} // namespace ghostrun::app
