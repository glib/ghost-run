#pragma once

#include <QString>
#include <expected>
#include <system_error>

namespace ghostrun {

/// A failure with its message, as the user (or the CLI) sees it. `kind` lets
/// callers tell failures apart where that matters; each module names its own.
struct Error {
    int kind = 0;
    QString message;

    Error() = default;
    Error(QString msg)
        : message(std::move(msg))
    {
    }
    Error(int k, QString msg)
        : kind(k)
        , message(std::move(msg))
    {
    }
};

template<class T> using Result = std::expected<T, Error>;

inline std::unexpected<Error> fail(QString message)
{
    return std::unexpected(Error(std::move(message)));
}
inline std::unexpected<Error> fail(int kind, QString message)
{
    return std::unexpected(Error(kind, std::move(message)));
}

/// The C library's text for an errno value (strerror's, without its shared buffer).
inline QString osErrorText(int err)
{
    return QString::fromStdString(std::generic_category().message(err));
}

} // namespace ghostrun
