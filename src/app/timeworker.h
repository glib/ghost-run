#pragma once

// The Time page's threads: a decoder that always works on the newest frame
// asked for and skips the rest, so scrubbing never queues up, with the
// frames decoded last kept for stepping back and forth; and a runner for
// the slower jobs (a NAS clip's preview, auto-markers) one at a time.

#include "base/error.h"
#include "library/frames.h"
#include "library/probe.h"

#include <QString>
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <optional>
#include <stop_token>
#include <thread>

namespace ghostrun::app::timepage {

class Decoder {
public:
    struct Request {
        QString path;
        library::MediaInfo info;
        std::int64_t index = 0;
    };
    /// Gets the request's file and frame, and the frame or why it couldn't
    /// be read, on the decoder's thread.
    using Done = std::function<void(QString path, std::int64_t index, Result<library::frames::Frame>)>;
    using Read = std::function<Result<library::frames::Frame>(const Request &)>;

    /// Decodes with `read` (`library::frames::readFrame` at `ViewHeight`
    /// when not given), keeping the last `cache` frames.
    explicit Decoder(Done done, Read read = {}, std::size_t cache = 60);
    ~Decoder();
    Decoder(const Decoder &) = delete;
    Decoder &operator=(const Decoder &) = delete;
    Decoder(Decoder &&) = delete;
    Decoder &operator=(Decoder &&) = delete;

    /// Asks for a frame; one asked for earlier and not started is dropped.
    void ask(Request request);

private:
    void run(const std::stop_token &stop);

    Done m_done;
    Read m_read;
    std::size_t m_size;
    std::mutex m_mutex;
    std::condition_variable_any m_wake;
    std::optional<Request> m_wanted;
    /// (path, index) → frame, oldest first. Only the decoder's thread uses it.
    std::deque<std::pair<std::pair<QString, std::int64_t>, library::frames::Frame>> m_cache;
    std::jthread m_thread;
};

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

} // namespace ghostrun::app::timepage
