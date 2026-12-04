#pragma once

// Work off the UI thread, one job at a time in order (the Time page's
// previews and auto-markers, the Inbox's scans and imports). A job that
// posts back to a page captures it: the page resets its runner first in its
// destructor, which waits for the job running.

#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <stop_token>
#include <thread>

namespace ghostrun::app {

/// Runs jobs one at a time, in order, on a thread of its own. A job is told
/// when the runner is going away so it can stop early.
class Runner {
public:
    using Job = std::function<void(const std::stop_token &)>;

    Runner();
    ~Runner();
    Runner(const Runner &) = delete;
    Runner &operator=(const Runner &) = delete;
    Runner(Runner &&) = delete;
    Runner &operator=(Runner &&) = delete;

    void run(Job job);

private:
    std::mutex m_mutex;
    std::condition_variable_any m_wake;
    std::deque<Job> m_jobs;
    std::jthread m_thread;
};

} // namespace ghostrun::app
