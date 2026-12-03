#include "ingest/fd.h"

#include <QFile>
#include <cerrno>
#include <fcntl.h>
#include <unistd.h>

namespace ghostrun::ingest {

Error lastOsError()
{
    return osError(errno);
}

Result<Fd> Fd::check(int fd)
{
    if (fd < 0) {
        return std::unexpected(lastOsError());
    }
    return Fd(fd);
}

Result<Fd> Fd::open(const QString &path, int flags, unsigned mode)
{
    return check(::open(QFile::encodeName(path).constData(), flags | O_CLOEXEC, mode));
}

void Fd::reset()
{
    if (m_fd >= 0) {
        ::close(m_fd);
        m_fd = -1;
    }
}

Result<struct stat> Fd::stat() const
{
    struct stat st {};
    if (::fstat(m_fd, &st) != 0) {
        return std::unexpected(lastOsError());
    }
    return st;
}

Result<std::size_t> Fd::read(std::span<char> buffer) const
{
    while (true) {
        const ssize_t n = ::read(m_fd, buffer.data(), buffer.size());
        if (n >= 0) {
            return static_cast<std::size_t>(n);
        }
        if (errno != EINTR) {
            return std::unexpected(lastOsError());
        }
    }
}

Result<void> Fd::writeAll(QByteArrayView data) const
{
    while (!data.empty()) {
        const ssize_t n = ::write(m_fd, data.data(), static_cast<std::size_t>(data.size()));
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return std::unexpected(lastOsError());
        }
        if (n == 0) {
            return fail(QStringLiteral("failed to write whole buffer"));
        }
        data = data.sliced(n);
    }
    return {};
}

Result<void> Fd::sync() const
{
    if (::fsync(m_fd) != 0) {
        return std::unexpected(lastOsError());
    }
    return {};
}

Result<Fd> Fd::duplicate() const
{
    return check(::fcntl(m_fd, F_DUPFD_CLOEXEC, 0));
}

} // namespace ghostrun::ingest
