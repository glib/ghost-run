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
    /// The errno behind it, if it came from the OS (kept through `context`).
    int os = 0;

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

/// An OS error as Rust's `io::Error` prints it: "No such file or directory (os error 2)".
inline Error osError(int err)
{
    Error e(osErrorText(err) + QStringLiteral(" (os error %1)").arg(err));
    e.os = err;
    return e;
}

/// anyhow's `.context()`: "context: cause", keeping the cause's kind and errno.
inline Error context(Error e, const QString &what)
{
    e.message = what + QStringLiteral(": ") + e.message;
    return e;
}

/// `result`, with `what` in front of its error.
template<class T> Result<T> withContext(Result<T> result, const QString &what)
{
    if (!result) {
        return std::unexpected(context(std::move(result.error()), what));
    }
    return result;
}

} // namespace ghostrun

// The arguments name variables, so they can't be parenthesised.
// NOLINTBEGIN(bugprone-macro-parentheses)
#define GR_CONCAT_(a, b) a##b
#define GR_CONCAT(a, b) GR_CONCAT_(a, b)
#define GR_TRY_(expr, tried)                                                                                 \
    do {                                                                                                     \
        if (auto tried = (expr); !tried) {                                                                   \
            return std::unexpected(std::move(tried.error()));                                                \
        }                                                                                                    \
    } while (false)
/// Returns the error of `expr` (a `Result`) from the calling function, as Rust's `?`.
#define GR_TRY(expr) GR_TRY_(expr, GR_CONCAT(tried_, __COUNTER__))

/// `auto name = expr?;`: the value of `expr` (a `Result`), else its error returned.
#define GR_LET(name, expr)                                                                                   \
    auto name##_result_ = (expr);                                                                            \
    if (!name##_result_) {                                                                                   \
        return std::unexpected(std::move(name##_result_.error()));                                           \
    }                                                                                                        \
    auto name = std::move(*name##_result_)
// NOLINTEND(bugprone-macro-parentheses)
