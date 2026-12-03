#pragma once

// Plain HTTP requests, made and waited for on the calling thread (was the
// `ureq` crate): Strava's API and GitHub's releases. Each request runs its
// own `QNetworkAccessManager` in a local event loop, so it works from any
// thread, the UI's worker threads included, while a `QCoreApplication`
// exists.

#include "base/error.h"

#include <QByteArray>
#include <QString>
#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>
#include <utility>
#include <vector>

namespace ghostrun::library::http {

struct Request {
    QString url;
    QByteArray method = "GET";
    std::vector<std::pair<QByteArray, QByteArray>> headers;
    /// Sent as is; `form` makes a form's.
    QByteArray body;
    /// The longest the answer may go without a byte arriving.
    std::chrono::milliseconds stall {std::chrono::seconds(60)};
    /// When set, a successful (2xx) answer's body is handed over as it
    /// arrives instead of kept; returning an error stops the transfer and
    /// `send` returns that error.
    std::function<Result<void>(const QByteArray &)> sink;
};

struct Reply {
    int status = 0;
    /// The body (empty when `sink` took it).
    QByteArray body;
    std::vector<std::pair<QByteArray, QByteArray>> headers;

    /// A header's value, by name in any case.
    [[nodiscard]] std::optional<QByteArray> header(const QByteArray &name) const;
    [[nodiscard]] bool ok() const { return status >= 200 && status < 300; }
};

/// Sends `request` and waits for the answer, following redirects (never from
/// https to http). Any status is an answer; an error is only for not
/// reaching the server (or `sink` stopping it).
Result<Reply> send(const Request &request);

/// `application/x-www-form-urlencoded` text for `fields`.
QByteArray form(const std::vector<std::pair<QString, QString>> &fields);
/// Percent-encodes everything but letters, digits and `-._~`.
QString encode(const QString &text);

} // namespace ghostrun::library::http
