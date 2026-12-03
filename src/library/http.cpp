#include "library/http.h"

#include <QEventLoop>
#include <QNetworkAccessManager>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QUrl>

namespace ghostrun::library::http {

std::optional<QByteArray> Reply::header(const QByteArray &name) const
{
    for (const auto &[key, value] : headers) {
        if (key.compare(name, Qt::CaseInsensitive) == 0) {
            return value;
        }
    }
    return std::nullopt;
}

Result<Reply> send(const Request &request)
{
    QNetworkAccessManager manager;
    // Not the system's proxy settings or cache: a request goes straight out.
    manager.setProxy(QNetworkProxy::NoProxy);
    QNetworkRequest req {QUrl(request.url)};
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    req.setAttribute(QNetworkRequest::CacheLoadControlAttribute, QNetworkRequest::AlwaysNetwork);
    req.setAttribute(QNetworkRequest::Http2AllowedAttribute, false);
    req.setTransferTimeout(request.stall);
    for (const auto &[name, value] : request.headers) {
        req.setRawHeader(name, value);
    }
    if (!request.body.isEmpty() && !req.hasRawHeader("Content-Type")) {
        req.setHeader(
            QNetworkRequest::ContentTypeHeader, QByteArrayLiteral("application/x-www-form-urlencoded"));
    }

    QNetworkReply *reply = manager.sendCustomRequest(req, request.method, request.body);
    std::optional<Error> stopped;
    auto status = [&] { return reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt(); };
    if (request.sink) {
        QObject::connect(reply, &QNetworkReply::readyRead, reply, [&] {
            const int code = status();
            if (stopped || code < 200 || code >= 300) {
                return; // kept as the body, to say what went wrong
            }
            if (auto r = request.sink(reply->readAll()); !r) {
                stopped = r.error();
                reply->abort();
            }
        });
    }
    QEventLoop loop;
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    if (!reply->isFinished()) {
        loop.exec();
    }

    Reply out;
    out.status = status();
    const QByteArray rest = reply->readAll();
    if (stopped) {
        reply->deleteLater();
        return std::unexpected(*stopped);
    }
    if (out.status == 0) {
        const QString why = reply->errorString();
        reply->deleteLater();
        return fail(why);
    }
    if (request.sink && out.ok()) {
        if (auto r = request.sink(rest); !r) {
            reply->deleteLater();
            return std::unexpected(r.error());
        }
    } else {
        out.body = rest;
    }
    // A transfer that stopped part way (a stall, the connection dropped)
    // isn't an answer either.
    if (reply->error() != QNetworkReply::NoError && reply->error() < QNetworkReply::ContentAccessDenied) {
        const QString why = reply->errorString();
        reply->deleteLater();
        return fail(why);
    }
    for (const auto &[name, value] : reply->rawHeaderPairs()) {
        out.headers.emplace_back(name, value);
    }
    reply->deleteLater();
    return out;
}

QByteArray form(const std::vector<std::pair<QString, QString>> &fields)
{
    QByteArray out;
    for (const auto &[name, value] : fields) {
        if (!out.isEmpty()) {
            out += '&';
        }
        out += encode(name).toLatin1() + '=' + encode(value).toLatin1();
    }
    return out;
}

QString encode(const QString &text)
{
    QString out;
    for (const char b : text.toUtf8()) {
        const auto c = static_cast<unsigned char>(b);
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '.'
            || c == '_' || c == '~') {
            out += QLatin1Char(b);
        } else {
            out += QStringLiteral("%%1").arg(c, 2, 16, QLatin1Char('0')).toUpper();
        }
    }
    return out;
}

} // namespace ghostrun::library::http
