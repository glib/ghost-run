#include "render/process.h"

#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <mutex>
#include <poll.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
#include <utility>
#include <vector>

extern char **environ; // NOLINT(readability-redundant-declaration): POSIX doesn't declare it

namespace ghostrun::render {

namespace {

void closeFd(int &fd)
{
    if (fd >= 0) {
        ::close(fd);
        fd = -1;
    }
}

void ignoreSigpipe()
{
    static std::once_flag once;
    std::call_once(once, [] {
        struct sigaction sa {};
        sa.sa_handler = SIG_IGN; // NOLINT(cppcoreguidelines-pro-type-union-access)
        sigemptyset(&sa.sa_mask);
        ::sigaction(SIGPIPE, &sa, nullptr);
    });
}

} // namespace

Process::Process(Process &&other) noexcept
    : m_pid(std::exchange(other.m_pid, -1))
    , m_stdin(std::exchange(other.m_stdin, -1))
    , m_stdout(std::exchange(other.m_stdout, -1))
    , m_stderr(std::exchange(other.m_stderr, -1))
{
}

Process &Process::operator=(Process &&other) noexcept
{
    if (this != &other) {
        if (m_pid > 0) {
            finish();
        }
        m_pid = std::exchange(other.m_pid, -1);
        m_stdin = std::exchange(other.m_stdin, -1);
        m_stdout = std::exchange(other.m_stdout, -1);
        m_stderr = std::exchange(other.m_stderr, -1);
    }
    return *this;
}

Process::~Process()
{
    if (m_pid > 0) {
        finish();
    }
}

std::optional<Process> Process::start(
    const QString &program, const QStringList &args, bool withStdin, int *errnoOut)
{
    ignoreSigpipe();
    int in[2] = {-1, -1};
    int out[2] = {-1, -1};
    int err[2] = {-1, -1};
    auto fail = [&](int e) -> std::optional<Process> {
        for (int *p : {in, out, err}) {
            closeFd(p[0]);
            closeFd(p[1]);
        }
        if (errnoOut != nullptr) {
            *errnoOut = e;
        }
        return std::nullopt;
    };
    if ((withStdin && ::pipe2(in, O_CLOEXEC) != 0) || ::pipe2(out, O_CLOEXEC) != 0
        || ::pipe2(err, O_CLOEXEC) != 0) {
        return fail(errno);
    }

    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    if (withStdin) {
        posix_spawn_file_actions_adddup2(&actions, in[0], 0);
    } else {
        posix_spawn_file_actions_addopen(&actions, 0, "/dev/null", O_RDONLY, 0);
    }
    posix_spawn_file_actions_adddup2(&actions, out[1], 1);
    posix_spawn_file_actions_adddup2(&actions, err[1], 2);
    // The child gets SIGPIPE's default back.
    posix_spawnattr_t attr;
    posix_spawnattr_init(&attr);
    sigset_t defaults;
    sigemptyset(&defaults);
    sigaddset(&defaults, SIGPIPE);
    posix_spawnattr_setsigdefault(&attr, &defaults);
    posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSIGDEF);

    const QByteArray name = program.toLocal8Bit();
    std::vector<QByteArray> storage;
    storage.reserve(std::size_t(args.size()));
    for (const QString &a : args) {
        storage.push_back(a.toLocal8Bit());
    }
    std::vector<char *> argv;
    argv.reserve(storage.size() + 2);
    argv.push_back(const_cast<char *>(name.constData())); // NOLINT(cppcoreguidelines-pro-type-const-cast)
    for (QByteArray &a : storage) {
        argv.push_back(a.data());
    }
    argv.push_back(nullptr);

    pid_t pid = -1;
    const int rc = ::posix_spawnp(&pid, name.constData(), &actions, &attr, argv.data(), environ);
    posix_spawn_file_actions_destroy(&actions);
    posix_spawnattr_destroy(&attr);
    if (rc != 0) {
        return fail(rc);
    }
    closeFd(in[0]);
    closeFd(out[1]);
    closeFd(err[1]);
    Process p;
    p.m_pid = pid;
    p.m_stdin = in[1];
    p.m_stdout = out[0];
    p.m_stderr = err[0];
    return p;
}

bool Process::write(const char *data, std::size_t size)
{
    while (size > 0 && m_stdin >= 0) {
        const ssize_t n = ::write(m_stdin, data, size);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        data += n;
        size -= std::size_t(n);
    }
    return m_stdin >= 0;
}

Process::Finished Process::finish()
{
    Finished f;
    closeFd(m_stdin);
    // Read both pipes together, so a full one never blocks the process.
    char buffer[65536];
    while (m_stdout >= 0 || m_stderr >= 0) {
        pollfd fds[2] = {{m_stdout, POLLIN, 0}, {m_stderr, POLLIN, 0}};
        if (::poll(fds, 2, -1) < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }
        for (int k = 0; k < 2; ++k) {
            int &fd = k == 0 ? m_stdout : m_stderr;
            if (fd < 0 || (fds[k].revents & (POLLIN | POLLHUP | POLLERR)) == 0) {
                continue;
            }
            const ssize_t n = ::read(fd, buffer, sizeof buffer);
            if (n > 0) {
                (k == 0 ? f.out : f.err).append(buffer, n);
            } else if (n == 0 || errno != EINTR) {
                closeFd(fd);
            }
        }
    }
    closeFd(m_stdout);
    closeFd(m_stderr);
    if (m_pid > 0) {
        int status = 0;
        while (::waitpid(m_pid, &status, 0) < 0 && errno == EINTR) { }
        f.exitCode = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
        m_pid = -1;
    }
    return f;
}

std::optional<Process::Finished> run(const QString &program, const QStringList &args, int *errnoOut)
{
    auto p = Process::start(program, args, false, errnoOut);
    if (!p) {
        return std::nullopt;
    }
    return p->finish();
}

} // namespace ghostrun::render
