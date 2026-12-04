#include "app/resolvebridge.h"

#include "library/settings.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QProcess>
#include <QSaveFile>
#include <QStandardPaths>
#include <QThread>
#include <chrono>

namespace ghostrun::app::resolve {

namespace {

constexpr int TimeoutMs = 90'000;
constexpr auto StartTimeout = std::chrono::seconds(180);

QString tr(const char *text)
{
    return QCoreApplication::translate("Resolve", text);
}

/// The bridge script in the data dir, written (again) when it differs from the built-in one.
Result<QString> writeScript()
{
    QFile builtIn(QStringLiteral(":/ghostrun/resolve_bridge.py"));
    if (!builtIn.open(QIODevice::ReadOnly)) {
        return fail(tr("the built-in Resolve bridge is missing"));
    }
    const QByteArray script = builtIn.readAll();
    const QString dir = library::dataDir();
    if (!QDir().mkpath(dir)) {
        return fail(tr("could not create %1").arg(dir));
    }
    QString path = dir + QStringLiteral("/resolve_bridge.py");
    QFile current(path);
    if (current.open(QIODevice::ReadOnly) && current.readAll() == script) {
        return path;
    }
    QSaveFile out(path);
    if (!out.open(QIODevice::WriteOnly) || out.write(script) != script.size() || !out.commit()) {
        return fail(tr("could not write %1").arg(path));
    }
    return path;
}

QString stringOr(const QJsonValue &v, const QString &fallback)
{
    return v.isString() ? v.toString() : fallback;
}

} // namespace

Bridge Bridge::make(const std::optional<QString> &container)
{
    Bridge b;
    if (!QFileInfo(QString::fromLatin1(ResolveBinary)).isFile()) {
        const QString named = container ? container->trimmed() : QString();
        b.container = named.isEmpty() ? QString::fromLatin1(DefaultContainer) : named;
    }
    return b;
}

Command Bridge::inPlace(const QString &program) const
{
    if (!container) {
        return {program, {}};
    }
    const bool inBox = QFileInfo::exists(QStringLiteral("/run/.containerenv"))
        && !QStandardPaths::findExecutable(QStringLiteral("distrobox-host-exec")).isEmpty();
    QStringList args {
        QStringLiteral("enter"), QStringLiteral("-n"), *container, QStringLiteral("--"), program};
    if (inBox) {
        args.prepend(QStringLiteral("distrobox"));
        return {QStringLiteral("distrobox-host-exec"), args};
    }
    return {QStringLiteral("distrobox"), args};
}

Command Bridge::command(const QString &script) const
{
    auto [program, args] = inPlace(python);
    if (program == python) {
        return {program, {script}};
    }
    args << script;
    return {program, args};
}

Command Bridge::launchCommand() const
{
    return inPlace(QString::fromLatin1(ResolveBinary));
}

Result<QJsonObject> Bridge::request(const QJsonObject &request) const
{
    GR_LET(script, writeScript());
    const auto [program, args] = command(script);
    QProcess process;
    if (!env.empty()) {
        auto environment = QProcessEnvironment::systemEnvironment();
        for (const auto &[k, v] : env) {
            environment.insert(k, v);
        }
        process.setProcessEnvironment(environment);
    }
    process.start(program, args);
    if (!process.waitForStarted()) {
        return fail(
            container ? tr("couldn't run distrobox (is it installed?)") : tr("couldn't run %1").arg(python));
    }
    process.write(QJsonDocument(request).toJson(QJsonDocument::Compact));
    process.closeWriteChannel();
    if (!process.waitForFinished(TimeoutMs)) {
        process.kill();
        process.waitForFinished();
        return fail(tr("Resolve didn't answer within %1 s").arg(TimeoutMs / 1000));
    }
    const auto reply = parseReply(process.readAllStandardOutput());
    if (!reply) {
        const QStringList lines
            = QString::fromUtf8(process.readAllStandardError()).trimmed().split(QLatin1Char('\n'));
        const QString detail = lines.isEmpty() ? QString() : lines.last();
        const QString status = process.exitStatus() == QProcess::CrashExit
            ? tr("crashed")
            : tr("exit status %1").arg(process.exitCode());
        if (container && (process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0)) {
            return fail(
                tr("the bridge couldn't run in the %1 container (%2): %3").arg(*container, status, detail));
        }
        return fail(tr("no answer from the bridge (%1): %2").arg(status, detail));
    }
    if (reply->value(QStringLiteral("ok")).toBool()) {
        return *reply;
    }
    const QString code = stringOr(reply->value(QStringLiteral("error")), QStringLiteral("failed"));
    return fail(code == QLatin1String("not_running") ? NotRunning : Refused,
        stringOr(reply->value(QStringLiteral("message")), tr("Resolve refused")));
}

Result<QJsonObject> Bridge::requestStarting(
    const QJsonObject &req, const std::function<void(const QString &)> &progress) const
{
    auto first = request(req);
    if (first || first.error().kind != NotRunning) {
        return first;
    }
    progress(tr("Starting Resolve…"));
    const auto [program, args] = launchCommand();
    if (!QProcess::startDetached(program, args)) {
        return fail(tr("couldn't start Resolve"));
    }
    const auto began = std::chrono::steady_clock::now();
    for (;;) {
        QThread::sleep(std::chrono::seconds(3));
        auto status = request(QJsonObject {{QStringLiteral("command"), QStringLiteral("status")}});
        if (status) {
            break;
        }
        const auto waited = std::chrono::steady_clock::now() - began;
        if (status.error().kind != NotRunning || waited >= StartTimeout) {
            return fail(
                tr("Resolve was started but its scripting didn't answer (is External scripting set to "
                   "Local?): %1")
                    .arg(status.error().message));
        }
        progress(tr("Starting Resolve… (%1 s)")
                .arg(std::chrono::duration_cast<std::chrono::seconds>(waited).count()));
    }
    return request(req);
}

std::optional<QJsonObject> parseReply(const QByteArray &out)
{
    const QList<QByteArray> lines = out.split('\n');
    for (auto it = lines.rbegin(); it != lines.rend(); ++it) {
        if (!it->trimmed().startsWith('{')) {
            continue;
        }
        QJsonParseError error {};
        const auto doc = QJsonDocument::fromJson(*it, &error);
        if (error.error == QJsonParseError::NoError && doc.isObject()) {
            return doc.object();
        }
    }
    return std::nullopt;
}

QString describeStatus(const QJsonObject &reply)
{
    const QString product = stringOr(reply.value(QStringLiteral("product")), QStringLiteral("Resolve"));
    const QString version = stringOr(reply.value(QStringLiteral("version")), QString());
    const auto project = reply.value(QStringLiteral("project"));
    const auto timeline = reply.value(QStringLiteral("timeline"));
    if (project.isString() && timeline.isString()) {
        return tr("%1 %2: project %3, timeline %4")
            .arg(product, version, project.toString(), timeline.toString());
    }
    if (project.isString()) {
        return tr("%1 %2: project %3, no timeline open").arg(product, version, project.toString());
    }
    return tr("%1 %2: no project open").arg(product, version);
}

QString describeProject(const QJsonObject &reply, const QString &one, const QString &many)
{
    const auto placed = reply.value(QStringLiteral("placed")).toInteger();
    QString text = tr("Made project %1 with %2 %3 on timeline %4.")
                       .arg(stringOr(reply.value(QStringLiteral("project")), QStringLiteral("?")))
                       .arg(placed)
                       .arg(placed == 1 ? one : many,
                           stringOr(reply.value(QStringLiteral("timeline")), QStringLiteral("?")));
    QStringList notes;
    for (const auto &n : reply.value(QStringLiteral("notes")).toArray()) {
        if (n.isString()) {
            notes << n.toString();
        }
    }
    if (!notes.isEmpty()) {
        text += QLatin1Char(' ') + notes.join(QStringLiteral("; ")) + QLatin1Char('.');
    }
    return text;
}

QString describeAdded(const QJsonObject &reply)
{
    const QJsonArray results = reply.value(QStringLiteral("results")).toArray();
    qint64 placed = 0;
    qint64 already = 0;
    qint64 clipsAdded = 0;
    QStringList proxies;
    QStringList notes;
    for (const auto &v : results) {
        const QJsonObject r = v.toObject();
        placed += r.value(QStringLiteral("placed")).toInteger();
        already += r.value(QStringLiteral("already")).toInteger();
        clipsAdded += r.value(QStringLiteral("clip_added")).toBool() ? 1 : 0;
        const QString name = QFileInfo(r.value(QStringLiteral("clip")).toString()).fileName();
        if (name.isEmpty()) {
            continue;
        }
        if (const auto note = r.value(QStringLiteral("proxy_note")); note.isString()) {
            proxies << QStringLiteral("%1: %2").arg(name, note.toString());
        }
        if (const auto note = r.value(QStringLiteral("note")); note.isString()) {
            notes << QStringLiteral("%1: %2").arg(name, note.toString());
        }
    }
    QString text = tr("Added %1 %2 to %3 in %4")
                       .arg(placed)
                       .arg(placed == 1 ? tr("overlay") : tr("overlays"),
                           stringOr(reply.value(QStringLiteral("timeline")), tr("the timeline")),
                           stringOr(reply.value(QStringLiteral("project")), QStringLiteral("Resolve")));
    if (already > 0) {
        text += tr(" (%1 already there)").arg(already);
    }
    text += QLatin1Char('.');
    if (clipsAdded > 0) {
        text += clipsAdded == 1
            ? tr(" 1 clip wasn't on the timeline, so it was added at its end.")
            : tr(" %1 clips weren't on the timeline, so they were added at its end.").arg(clipsAdded);
    }
    if (!proxies.isEmpty()) {
        text += QLatin1Char(' ') + proxies.join(QStringLiteral("; ")) + QLatin1Char('.');
    }
    if (!notes.isEmpty()) {
        text += tr(" Not added: %1.").arg(notes.join(QStringLiteral("; ")));
    }
    return text;
}

} // namespace ghostrun::app::resolve
