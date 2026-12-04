#pragma once

// Talking to DaVinci Resolve (was crates/app/src/resolve.rs): Ghost Run runs a
// small Python bridge (`resolve_bridge.py`, built in as a resource, written
// to the data dir) with the Python where Resolve is installed, usually inside
// the `davincibox` Distrobox (`distrobox-host-exec` first when the app is
// itself in a box; directly when `/opt/resolve` is here), and exchanges one
// JSON request and reply with it: the reply is the last JSON line it prints.
//
// Resolve's external scripting needs Resolve Studio, running, with
// Preferences > System > General > External scripting using set to Local.
// Requests block (up to 90 s): run them off the UI thread.

#include "base/error.h"

#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <functional>
#include <optional>
#include <utility>
#include <vector>

namespace ghostrun::app::resolve {

inline constexpr const char *DefaultContainer = "davincibox";
/// Where Resolve is installed, here or in its box.
inline constexpr const char *ResolveBinary = "/opt/resolve/bin/resolve";

/// Error kinds (`Error::kind`) from the bridge.
enum ResolveErrorKind {
    /// The bridge answered no; the message is its own.
    Refused = 300,
    /// Resolve isn't running (or its scripting is off).
    NotRunning,
};

/// A program and its arguments.
using Command = std::pair<QString, QStringList>;

struct Bridge {
    /// The Distrobox Resolve is in; none when it's installed here.
    std::optional<QString> container;
    QString python = QStringLiteral("python3");
    /// Extra environment for the bridge (tests point it at a stand-in Resolve).
    std::vector<std::pair<QString, QString>> env;

    /// The bridge for this machine: in `container` (default `davincibox`)
    /// unless Resolve is installed here.
    static Bridge make(const std::optional<QString> &container);
    /// The command that runs the bridge script `script`.
    [[nodiscard]] Command command(const QString &script) const;
    /// The command that starts Resolve.
    [[nodiscard]] Command launchCommand() const;
    /// Sends `request`; the reply when it says ok, else why not.
    [[nodiscard]] Result<QJsonObject> request(const QJsonObject &request) const;
    /// `request`, starting Resolve first if it isn't running and waiting
    /// (up to 3 min) for its scripting to answer; `progress` says so.
    [[nodiscard]] Result<QJsonObject> requestStarting(
        const QJsonObject &request, const std::function<void(const QString &)> &progress) const;

private:
    [[nodiscard]] Command inPlace(const QString &program) const;
};

/// The reply in the bridge's output: its last line that is a JSON object.
std::optional<QJsonObject> parseReply(const QByteArray &out);
/// What `status` says: product, version, project and timeline.
QString describeStatus(const QJsonObject &reply);
/// What `new_project` made: "Made project P with 3 runs on timeline T." and its notes.
QString describeProject(const QJsonObject &reply, const QString &one, const QString &many);
/// What `add_overlays` did: placed, already there, clips appended, proxies and notes.
QString describeAdded(const QJsonObject &reply);

} // namespace ghostrun::app::resolve
