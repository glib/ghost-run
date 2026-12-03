#include "app/timeworker.h"

#include "app/timestate.h"

#include <algorithm>

namespace ghostrun::app::timepage {

Decoder::Decoder(Done done, Read read, std::size_t cache)
    : m_done(std::move(done))
    , m_read(read ? std::move(read) : Read([](const Request &r) {
        return library::frames::readFrame(r.path, r.info, r.index, ViewHeight);
    }))
    , m_size(cache)
    , m_thread([this](const std::stop_token &stop) { run(stop); })
{
}

Decoder::~Decoder()
{
    m_thread.request_stop();
    m_wake.notify_all();
}

void Decoder::ask(Request request)
{
    {
        const std::scoped_lock lock(m_mutex);
        m_wanted = std::move(request);
    }
    m_wake.notify_all();
}

void Decoder::run(const std::stop_token &stop)
{
    for (;;) {
        Request request;
        {
            std::unique_lock lock(m_mutex);
            if (!m_wake.wait(lock, stop, [this] { return m_wanted.has_value(); })) {
                return;
            }
            request = *std::exchange(m_wanted, std::nullopt);
        }
        std::pair key {request.path, request.index};
        const auto cached = std::ranges::find(m_cache, key, [](const auto &entry) { return entry.first; });
        Result<library::frames::Frame> frame = [&]() -> Result<library::frames::Frame> {
            if (cached != m_cache.end()) {
                return cached->second;
            }
            auto read = m_read(request);
            if (read) {
                m_cache.emplace_back(std::move(key), *read);
                if (m_cache.size() > m_size) {
                    m_cache.pop_front();
                }
            }
            return read;
        }();
        if (stop.stop_requested()) {
            return;
        }
        m_done(request.path, request.index, std::move(frame));
    }
}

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

} // namespace ghostrun::app::timepage
