#pragma once

// An owned file descriptor, and the few POSIX calls on one that import makes,
// with errors as Rust's io::Error prints them.

#include "base/error.h"

#include <QByteArrayView>
#include <QString>
#include <span>
#include <sys/stat.h>
#include <utility>

namespace ghostrun::ingest {

class Fd {
public:
    Fd() = default;
    explicit Fd(int fd)
        : m_fd(fd)
    {
    }
    ~Fd() { reset(); }
    Fd(Fd &&other) noexcept
        : m_fd(std::exchange(other.m_fd, -1))
    {
    }
    Fd &operator=(Fd &&other) noexcept
    {
        if (this != &other) {
            reset();
            m_fd = std::exchange(other.m_fd, -1);
        }
        return *this;
    }
    Fd(const Fd &) = delete;
    Fd &operator=(const Fd &) = delete;

    /// `fd`, or the errno of the call that returned -1.
    static Result<Fd> check(int fd);
    /// open(2) with O_CLOEXEC.
    static Result<Fd> open(const QString &path, int flags, unsigned mode = 0666);

    [[nodiscard]] int get() const { return m_fd; }
    [[nodiscard]] bool valid() const { return m_fd >= 0; }
    void reset();

    [[nodiscard]] Result<struct stat> stat() const;
    /// Reads up to `buffer.size()` bytes: 0 at the end.
    Result<std::size_t> read(std::span<char> buffer) const;
    Result<void> writeAll(QByteArrayView data) const;
    Result<void> sync() const;
    /// A second descriptor for the same open file.
    [[nodiscard]] Result<Fd> duplicate() const;

private:
    int m_fd = -1;
};

/// The current errno as an Error.
Error lastOsError();

} // namespace ghostrun::ingest
