#pragma once

// Strava and the shared catalog in the app (were crates/app/src/strava_ui.rs
// and catalog_ui.rs).
//
// Strava (decision 0005, `library::strava`): connecting your own Strava API
// app from Settings, and syncing, by hand or after a Library scan (at most
// hourly). The keys and tokens live in `strava.json` in the data folder,
// never in the settings file.
//
// The shared catalog (#69, `library::shared`): connecting from Settings,
// filling the shared catalog from this machine or joining one another
// machine filled, changing its password, stopping, and keeping this
// machine's copy (what the Library opens read-only while the server can't
// be reached) up to date in the background.

#include "base/error.h"

#include <QString>
#include <QWidget>
#include <functional>
#include <optional>

class QLabel;

namespace ghostrun::app {

class Shared;

/// Strava, or a stand-in for screenshots and trying it out
/// (`GHOST_RUN_STRAVA=http://127.0.0.1:PORT`).
QString stravaBase();
/// Syncs Strava in the background unless a sync is running; `done` gets
/// what it did. Tells the pages (`Change::Strava`) when it worked.
void syncStrava(Shared *shared, const std::function<void(Result<QString>)> &done);
/// After a Library scan: syncs if connected and the last sync started over
/// an hour ago. Quiet: a failure only goes to the log.
void autoSyncStrava(Shared *shared);

/// Brings this machine's copy of a shared catalog up to date if it has
/// changed, and, once the server answered, keeps the connection on the NAS
/// for other machines. Quiet: a failure (the server out of reach) only goes
/// to the log. Blocks: call it off the UI thread.
void refreshCatalogCopyQuietly();
/// Keeps this machine's copy up to date while `owner` lives: now, then
/// every two minutes, never two at once.
void keepCatalogCopy(QObject *owner);

/// Settings → Strava: connected as whom (Sync now, Disconnect), or the API
/// app's keys and Connect.
class StravaSettings : public QWidget {
    Q_OBJECT

public:
    explicit StravaSettings(Shared *shared, QWidget *parent = nullptr);

    /// What the status line says now.
    [[nodiscard]] QString status() const;

private:
    /// Shows connected or not, with `note` as the status.
    void fill(const std::optional<QString> &note);
    void synced(const Result<QString> &result);

    Shared *m_shared;
    QWidget *m_body = nullptr;
    QLabel *m_status = nullptr;
};

/// Settings → Shared catalog: shared (with the server checked, Change
/// password…, Stop sharing), or the server's details and Connect….
class CatalogSettings : public QWidget {
    Q_OBJECT

public:
    explicit CatalogSettings(Shared *shared, QWidget *parent = nullptr);

    /// What the status line says now.
    [[nodiscard]] QString status() const;

private:
    void fill(const std::optional<QString> &note);
    /// One line saying what's happening, while it happens.
    void busy(const QString &text);
    void connectTo();
    void changePassword();
    void confirmStop();

    Shared *m_shared;
    QWidget *m_body = nullptr;
    QLabel *m_status = nullptr;
};

} // namespace ghostrun::app
