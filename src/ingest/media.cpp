#include "ingest/media.h"

#include "ingest/paths.h"

#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <array>
#include <cerrno>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;

namespace ghostrun::ingest::media {

QString toolPath(const QString &tool)
{
    const QStringList names {tool, tool + QStringLiteral(".bin")};
    QStringList dirs;
    for (const char *var : {"GHOST_RUN_FFMPEG_DIR", "RESOLVE_INGEST_FFMPEG_DIR"}) {
        if (qEnvironmentVariableIsSet(var)) {
            dirs << qEnvironmentVariable(var);
        }
    }
    const QString exe = QFileInfo(QStringLiteral("/proc/self/exe")).symLinkTarget();
    if (const auto parent = paths::parent(exe); !exe.isEmpty() && parent) {
        dirs << paths::join(*parent, QStringLiteral("../libexec/ghost-run"))
             << paths::join(*parent, QStringLiteral("../libexec/resolve-ingest"))
             << paths::join(*parent, QStringLiteral("ffmpeg"));
    }
    dirs << QStringLiteral("/usr/libexec/ghost-run") << QStringLiteral("/usr/libexec/resolve-ingest");
    for (const QString &dir : dirs) {
        for (const QString &name : names) {
            const QString candidate = paths::join(dir, name);
            if (QFileInfo(candidate).isFile()) {
                return candidate;
            }
        }
    }
    return tool;
}

namespace {

/// What `Command` would run for `program`: a path as given, a bare name from PATH.
std::optional<QByteArray> resolve(const QByteArray &program)
{
    if (program.contains('/')) {
        return program;
    }
    const QByteArray path = qEnvironmentVariableIsSet("PATH") ? qgetenv("PATH") : QByteArray("/bin:/usr/bin");
    for (const QByteArray &dir : path.split(':')) {
        QByteArray candidate = (dir.isEmpty() ? QByteArray(".") : dir) + '/' + program;
        struct stat st {};
        if (::stat(candidate.constData(), &st) == 0 && S_ISREG(st.st_mode)
            && ::access(candidate.constData(), X_OK) == 0) {
            return candidate;
        }
    }
    return std::nullopt;
}

/// Rust's `ExitStatus` text: "exit status: 1", "signal: 9 (SIGKILL)".
QString statusText(int status)
{
    if (WIFEXITED(status)) {
        return QStringLiteral("exit status: %1").arg(WEXITSTATUS(status));
    }
    const int sig = WTERMSIG(status);
    QString out = QStringLiteral("signal: %1").arg(sig);
    if (const char *name = sigabbrev_np(sig); name != nullptr) {
        out += QStringLiteral(" (SIG%1)").arg(QLatin1String(name));
    }
    if (WCOREDUMP(status)) {
        out += QStringLiteral(" (core dumped)");
    }
    return out;
}

/// Rust's `str::parse::<u64>`.
std::optional<std::uint64_t> parseU64(QByteArrayView text)
{
    if (text.startsWith('+')) {
        text = text.sliced(1);
    }
    if (text.isEmpty()) {
        return std::nullopt;
    }
    std::uint64_t v = 0;
    for (const char c : text) {
        if (c < '0' || c > '9') {
            return std::nullopt;
        }
        const auto d = static_cast<std::uint64_t>(c - '0');
        if (v > (UINT64_MAX - d) / 10) {
            return std::nullopt;
        }
        v = v * 10 + d;
    }
    return v;
}

void writeErrno(int fd, int err)
{
    // Only async-signal-safe calls between fork and exec.
    ssize_t ignored = ::write(fd, &err, sizeof err);
    (void)ignored;
    ::_exit(127);
}

/// Puts `from` at `to` for the child, without close-on-exec.
bool place(int from, int to)
{
    if (from == to) {
        return ::fcntl(to, F_SETFD, 0) == 0;
    }
    return ::dup2(from, to) >= 0;
}

struct Pipe {
    Fd read;
    Fd write;
    static Result<Pipe> make()
    {
        std::array<int, 2> fds {};
        if (::pipe2(fds.data(), O_CLOEXEC) != 0) {
            return std::unexpected(lastOsError());
        }
        return Pipe {Fd(fds[0]), Fd(fds[1])};
    }
};

std::uint64_t saturatingMicros(double seconds)
{
    const double v = seconds * 1'000'000.;
    if (!(v > 0)) {
        return 0;
    }
    if (v >= 18446744073709551616.0) {
        return UINT64_MAX;
    }
    return static_cast<std::uint64_t>(v);
}

} // namespace

Result<ProcessOutput> process(const QString &tool, const QStringList &args,
    const std::vector<const Fd *> &files, std::optional<int> lock, const Cancel &cancel,
    const std::optional<ProgressTarget> &progressTarget, std::optional<std::chrono::milliseconds> timeout)
{
    if (auto c = cancel.check(); !c) {
        return std::unexpected(c.error());
    }
    const QString executable = toolPath(tool);
    const auto startError = [&](int err) {
        return std::unexpected(context(osError(err),
            QStringLiteral("Cannot start %1. Install FFmpeg and ffprobe, then retry.").arg(executable)));
    };
    const QByteArray name = QFile::encodeName(executable);
    const auto program = resolve(name);
    if (!program) {
        return startError(ENOENT);
    }
    // Everything the child needs, made before fork: it may not allocate.
    std::vector<QByteArray> argStore {name};
    argStore.reserve(static_cast<std::size_t>(args.size()) + 1);
    for (const QString &a : args) {
        argStore.push_back(a.toUtf8());
    }
    std::vector<char *> argv;
    argv.reserve(argStore.size() + 1);
    for (QByteArray &a : argStore) {
        argv.push_back(a.data());
    }
    argv.push_back(nullptr);
    std::vector<int> fds;
    fds.reserve(files.size() + 1);
    for (const Fd *f : files) {
        fds.push_back(f->get());
    }
    if (lock) {
        fds.push_back(*lock);
    }
    auto out = Pipe::make();
    auto err = Pipe::make();
    auto status = Pipe::make();
    if (!out || !err || !status) {
        return startError(errno);
    }
    auto devnull = Fd::open(QStringLiteral("/dev/null"), O_RDWR);
    if (!devnull) {
        return startError(devnull.error().os);
    }
    const pid_t parentPid = ::getpid();
    const pid_t pid = ::fork();
    if (pid < 0) {
        return startError(errno);
    }
    if (pid == 0) {
        const int report = status->write.get();
        if (!place(devnull->get(), 0) || !place(out->write.get(), 1) || !place(err->write.get(), 2)) {
            writeErrno(report, errno);
        }
        sigset_t none;
        sigemptyset(&none);
        pthread_sigmask(SIG_SETMASK, &none, nullptr);
        struct sigaction dfl {};
        dfl.sa_handler = SIG_DFL;
        sigaction(SIGPIPE, &dfl, nullptr);
        if (::prctl(PR_SET_PDEATHSIG, SIGKILL) != 0) {
            writeErrno(report, errno);
        }
        if (::getppid() != parentPid) {
            writeErrno(report, ECANCELED);
        }
        for (const int fd : fds) {
            if (::fcntl(fd, F_SETFD, 0) < 0) {
                writeErrno(report, errno);
            }
        }
        ::execve(program->constData(), argv.data(), environ);
        writeErrno(report, errno);
    }
    out->write.reset();
    err->write.reset();
    status->write.reset();
    devnull->reset();
    {
        int childErrno = 0;
        ssize_t n = 0;
        do {
            n = ::read(status->read.get(), &childErrno, sizeof childErrno);
        } while (n < 0 && errno == EINTR);
        if (n == sizeof childErrno) {
            int ignored = 0;
            ::waitpid(pid, &ignored, 0);
            return startError(childErrno);
        }
    }
    ::fcntl(out->read.get(), F_SETFL, O_NONBLOCK);
    ::fcntl(err->read.get(), F_SETFL, O_NONBLOCK);

    QByteArray captured;
    QByteArray line;
    QByteArray tail;
    const auto takeLine = [&](QByteArray text) {
        if (text.endsWith('\r')) {
            text.chop(1);
        }
        if (progressTarget && text.startsWith("out_time_us=")) {
            if (const auto t = parseU64(QByteArrayView(text).sliced(12))) {
                progress(progressTarget->events, progressTarget->index, progressTarget->stage, *t,
                    saturatingMicros(progressTarget->duration));
            }
        }
        if (captured.size() < qsizetype {8} * 1024 * 1024) {
            captured += text;
            captured += '\n';
        }
    };
    const auto drain = [&](Fd &fd, bool isOut) {
        std::array<char, 8192> buf {};
        while (fd.valid()) {
            const ssize_t n = ::read(fd.get(), buf.data(), buf.size());
            if (n < 0 && errno == EINTR) {
                continue;
            }
            if (n < 0) {
                if (errno != EAGAIN) {
                    fd.reset();
                }
                return;
            }
            if (n == 0) {
                fd.reset();
                if (isOut && !line.isEmpty()) {
                    takeLine(std::exchange(line, {}));
                }
                return;
            }
            if (isOut) {
                line.append(buf.data(), n);
                qsizetype at = 0;
                while ((at = line.indexOf('\n')) >= 0) {
                    takeLine(line.left(at));
                    line.remove(0, at + 1);
                }
            } else {
                tail.append(buf.data(), n);
                if (tail.size() > 65536) {
                    tail.remove(0, tail.size() - 65536);
                }
            }
        }
    };

    const auto began = std::chrono::steady_clock::now();
    int wstatus = 0;
    bool exited = false;
    while (true) {
        if (!exited) {
            pid_t r = 0;
            do {
                r = ::waitpid(pid, &wstatus, WNOHANG);
            } while (r < 0 && errno == EINTR);
            exited = r == pid;
        }
        if (exited && !out->read.valid() && !err->read.valid()) {
            break;
        }
        if (!exited) {
            const bool timedOut = timeout && std::chrono::steady_clock::now() - began >= *timeout;
            if (cancel.requested() || timedOut) {
                ::kill(pid, SIGTERM);
                const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
                while (::waitpid(pid, &wstatus, WNOHANG) != pid) {
                    if (std::chrono::steady_clock::now() >= deadline) {
                        ::kill(pid, SIGKILL);
                        pid_t r = 0;
                        do {
                            r = ::waitpid(pid, &wstatus, 0);
                        } while (r < 0 && errno == EINTR);
                        break;
                    }
                    drain(out->read, true);
                    drain(err->read, false);
                    ::usleep(10'000);
                }
                if (auto c = cancel.check(); !c) {
                    return std::unexpected(c.error());
                }
                const double secs = std::chrono::duration<double>(*timeout).count();
                return fail(
                    QStringLiteral("%1 timed out after %2 seconds. Check file access and retry its probe.")
                        .arg(tool, displayDouble(secs)));
            }
        }
        std::array<pollfd, 2> polls {};
        nfds_t count = 0;
        for (const Fd *fd : {&out->read, &err->read}) {
            if (fd->valid()) {
                polls.at(count++) = pollfd {fd->get(), POLLIN, 0};
            }
        }
        ::poll(polls.data(), count, 100);
        drain(out->read, true);
        drain(err->read, false);
    }
    ProcessOutput result;
    result.stdoutText = captured;
    result.stderrText = QString::fromUtf8(tail);
    if (!(WIFEXITED(wstatus) && WEXITSTATUS(wstatus) == 0)) {
        return fail(QStringLiteral("%1 failed (%2). Check media/tool support and retry.\n%3")
                .arg(tool, statusText(wstatus), result.stderrText));
    }
    return result;
}

QString fdPath(const Fd &file)
{
    return QStringLiteral("/proc/self/fd/%1").arg(file.get());
}

Result<Probe> probe(const Fd &file, std::optional<int> lock, const Cancel &cancel)
{
    const QStringList args {QStringLiteral("-v"), QStringLiteral("error"), QStringLiteral("-show_streams"),
        QStringLiteral("-show_format"), QStringLiteral("-of"), QStringLiteral("json"), fdPath(file)};
    auto out = process(
        QStringLiteral("ffprobe"), args, {&file}, lock, cancel, std::nullopt, std::chrono::seconds(30));
    if (!out) {
        return std::unexpected(out.error());
    }
    QString error;
    const auto json = Json::parse(out->stdoutText, &error);
    if (!json) {
        return fail(QStringLiteral("Invalid ffprobe response: %1").arg(error));
    }
    auto p = probeFromJson(*json);
    if (!p) {
        return std::unexpected(context(p.error(), QStringLiteral("Invalid ffprobe response")));
    }
    if (p->streams.empty()) {
        return fail(QStringLiteral("No media streams found"));
    }
    return p;
}

Result<QString> checkTools(const Cancel &cancel)
{
    const QString ffmpeg = QStringLiteral("ffmpeg");
    auto version = process(ffmpeg, {QStringLiteral("-version")}, {}, std::nullopt, cancel);
    if (!version) {
        return std::unexpected(version.error());
    }
    if (auto r = process(QStringLiteral("ffprobe"), {QStringLiteral("-version")}, {}, std::nullopt, cancel);
        !r) {
        return std::unexpected(r.error());
    }
    auto enc = process(
        ffmpeg, {QStringLiteral("-hide_banner"), QStringLiteral("-encoders")}, {}, std::nullopt, cancel);
    if (!enc) {
        return std::unexpected(enc.error());
    }
    if (!enc->stdoutText.contains("pcm_s24le")) {
        return fail(QStringLiteral("FFmpeg lacks the pcm_s24le encoder"));
    }
    auto mux = process(
        ffmpeg, {QStringLiteral("-hide_banner"), QStringLiteral("-muxers")}, {}, std::nullopt, cancel);
    if (!mux) {
        return std::unexpected(mux.error());
    }
    const QStringList lines = QString::fromUtf8(mux->stdoutText).split(QLatin1Char('\n'));
    if (std::ranges::none_of(lines, [](const QString &l) {
            const QStringList words = l.split(QRegularExpression(QStringLiteral("\\s+")), Qt::SkipEmptyParts);
            return words.size() > 1 && words[1] == QLatin1String("mov");
        })) {
        return fail(QStringLiteral("FFmpeg lacks the MOV muxer"));
    }
    return QString::fromUtf8(version->stdoutText).split(QLatin1Char('\n')).value(0);
}

Result<QString> convert(const Fd &input, const Fd &output, const Probe &expected, int lock,
    const Cancel &cancel, const Events &events, std::size_t index)
{
    const Stream *video = expected.video();
    if (video == nullptr) {
        return fail(QStringLiteral("No motion video to convert. Select Archive only."));
    }
    // -y is safe only here: output is an exclusively created, owned descriptor, never a user pathname.
    QStringList args {QStringLiteral("-nostdin"), QStringLiteral("-hide_banner"), QStringLiteral("-y"),
        QStringLiteral("-xerror"), QStringLiteral("-err_detect"), QStringLiteral("explode"),
        QStringLiteral("-noautorotate"), QStringLiteral("-i"), fdPath(input)};
    args << QStringLiteral("-map") << QStringLiteral("0:%1").arg(video->index);
    for (const Stream *s : expected.audio()) {
        args << QStringLiteral("-map") << QStringLiteral("0:%1").arg(s->index);
    }
    args << QStringLiteral("-map_metadata") << QStringLiteral("0") << QStringLiteral("-map_chapters")
         << QStringLiteral("0") << QStringLiteral("-c:v") << QStringLiteral("copy") << QStringLiteral("-c:a")
         << QStringLiteral("pcm_s24le") << QStringLiteral("-progress") << QStringLiteral("pipe:1")
         << QStringLiteral("-nostats") << QStringLiteral("-f") << QStringLiteral("mov") << fdPath(output);
    auto result = process(QStringLiteral("ffmpeg"), args, {&input, &output}, lock, cancel,
        ProgressTarget {events, index, QStringLiteral("Converting audio"), expected.duration()});
    if (!result) {
        return std::unexpected(result.error());
    }
    if (!result->stdoutText.contains("progress=end")) {
        return fail(QStringLiteral("FFmpeg did not finish its progress stream"));
    }
    return result->stderrText;
}

Result<QString> decode(const Fd &file, const Probe &probe, int lock, const Cancel &cancel,
    const Events &events, std::size_t index)
{
    QStringList args {QStringLiteral("-nostdin"), QStringLiteral("-v"), QStringLiteral("error"),
        QStringLiteral("-xerror"), QStringLiteral("-err_detect"), QStringLiteral("explode"),
        QStringLiteral("-noautorotate"), QStringLiteral("-i"), fdPath(file)};
    for (const Stream &s : probe.streams) {
        if (s.codecType == QLatin1String("audio") || s.codecType == QLatin1String("video")) {
            args << QStringLiteral("-map") << QStringLiteral("0:%1").arg(s.index);
        }
    }
    args << QStringLiteral("-progress") << QStringLiteral("pipe:1") << QStringLiteral("-nostats")
         << QStringLiteral("-f") << QStringLiteral("null") << QStringLiteral("-");
    auto output = process(QStringLiteral("ffmpeg"), args, {&file}, lock, cancel,
        ProgressTarget {
            events, index, QStringLiteral("Checking editing copy · full decode"), probe.duration()});
    if (!output) {
        return std::unexpected(output.error());
    }
    if (!output->stdoutText.contains("progress=end")) {
        return fail(QStringLiteral("Decode did not finish"));
    }
    if (!output->stderrText.trimmed().isEmpty()) {
        return fail(QStringLiteral("Decode reported errors: %1").arg(output->stderrText));
    }
    return output->stderrText;
}

} // namespace ghostrun::ingest::media
