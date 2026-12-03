#include "library/ffmpeg.h"

#include <QDir>
#include <QFile>
#include <QProcess>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <sys/prctl.h>

namespace ghostrun::library::ffmpeg {

namespace {

/// If the app dies mid-encode, ffmpeg goes with it rather than running on.
void dieWithParent(QProcess &p)
{
    p.setChildProcessModifier([] { ::prctl(PR_SET_PDEATHSIG, SIGKILL); });
}

} // namespace

Result<void> run(const QStringList &args, std::optional<std::int64_t> total, const Cancel &cancel,
    const std::function<void(double)> &progress)
{
    QProcess p;
    dieWithParent(p);
    p.setProcessChannelMode(QProcess::SeparateChannels);
    p.start(QStringLiteral("ffmpeg"), args);
    if (!p.waitForStarted(-1)) {
        return fail(QStringLiteral("could not run ffmpeg (is FFmpeg installed?)"));
    }
    p.closeWriteChannel();
    QByteArray errors;
    bool stopped = false;
    const auto readLines = [&] {
        while (p.canReadLine()) {
            const QByteArray line = p.readLine().trimmed();
            if (total && *total > 0 && line.startsWith("frame=")) {
                bool ok = false;
                const double frame = line.mid(6).trimmed().toDouble(&ok);
                if (ok) {
                    progress(std::min(frame / static_cast<double>(*total), 1.0));
                }
            }
        }
    };
    while (p.state() != QProcess::NotRunning) {
        if (cancel.requested()) {
            p.kill();
            p.waitForFinished(-1);
            stopped = true;
            break;
        }
        p.waitForReadyRead(100);
        errors += p.readAllStandardError();
        readLines();
    }
    errors += p.readAllStandardError();
    readLines();
    if (stopped || cancel.requested()) {
        return fail(QStringLiteral("cancelled"));
    }
    if (p.exitStatus() != QProcess::NormalExit || p.exitCode() != 0) {
        return fail(QStringLiteral("ffmpeg failed: %1").arg(QString::fromUtf8(errors).trimmed()));
    }
    return {};
}

Result<Output> output(const QString &program, const QStringList &args)
{
    QProcess p;
    dieWithParent(p);
    p.start(program, args);
    if (!p.waitForStarted(-1)) {
        return fail(QStringLiteral("could not run %1 (is FFmpeg installed?)").arg(program));
    }
    p.closeWriteChannel();
    p.waitForFinished(-1);
    return Output {p.exitStatus() == QProcess::NormalExit && p.exitCode() == 0, p.readAllStandardOutput(),
        p.readAllStandardError()};
}

void removeFile(const QString &path)
{
    QFile::remove(path);
}

Result<void> rename(const QString &from, const QString &to)
{
    if (std::rename(QFile::encodeName(from).constData(), QFile::encodeName(to).constData()) != 0) {
        return std::unexpected(context(osError(errno), QStringLiteral("writing %1").arg(to)));
    }
    return {};
}

Result<void> createDirAll(const QString &dir)
{
    if (!QDir().mkpath(dir)) {
        return std::unexpected(context(osError(errno), QStringLiteral("creating %1").arg(dir)));
    }
    return {};
}

} // namespace ghostrun::library::ffmpeg
