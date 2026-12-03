#pragma once

// Running ffmpeg and ffprobe: spawned directly (no shell), with the pipes the
// caller asks for. Writing to a process that has exited fails with EPIPE
// instead of killing this one (SIGPIPE is ignored from the first spawn on).

#include <QByteArray>
#include <QStringList>
#include <optional>

namespace ghostrun::render {

/// A started process. Closing or destroying it waits for the process.
class Process {
public:
    Process() = default;
    Process(const Process &) = delete;
    Process &operator=(const Process &) = delete;
    Process(Process &&other) noexcept;
    Process &operator=(Process &&other) noexcept;
    ~Process();

    /// Starts `program` with `args`; `withStdin` gives it a pipe to write to,
    /// else /dev/null. Its stdout and stderr go to pipes. Returns the errno
    /// on failure (ENOENT when it isn't installed).
    static std::optional<Process> start(
        const QString &program, const QStringList &args, bool withStdin, int *errnoOut);

    /// Writes all of `data` to its stdin; false if it has closed it (exited).
    bool write(const char *data, std::size_t size);

    struct Finished {
        int exitCode = -1; // -1 when killed by a signal
        QByteArray out;
        QByteArray err;
    };
    /// Closes its stdin, reads its stdout and stderr to the end and waits.
    Finished finish();

private:
    int m_pid = -1;
    int m_stdin = -1;
    int m_stdout = -1;
    int m_stderr = -1;
};

/// Runs a process to the end, without input.
std::optional<Process::Finished> run(const QString &program, const QStringList &args, int *errnoOut);

} // namespace ghostrun::render
