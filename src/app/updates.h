#pragma once

// New releases in the app (was crates/app/src/updates.rs; `library::update`,
// `docs/releasing.md`): a check a few seconds after start and every 6 hours,
// a banner over the pages when one is out (Update… shows what's new and
// installs it), Restart once it's in, and Settings → Updates (version, what
// to do about releases, Check now). Ask first (the default), install
// automatically (a build of your own branch is still only offered them), or
// don't check. Only an installed `ghost-run` updates itself: releases carry
// that binary, so `ghost-run-next` (`make install-next`) only says what's out.

#include "library/settings.h"
#include "library/update.h"

#include <QObject>
#include <QString>
#include <QTimer>
#include <optional>
#include <variant>

class KMessageWidget;
class QWidget;

namespace ghostrun::app {

class Shared;

class Updates : public QObject {
    Q_OBJECT

public:
    struct Idle { };
    struct Checking { };
    struct UpToDate { };
    struct Available {
        library::update::Release release;
    };
    struct Installing {
        library::update::Version version;
    };
    /// Installed at `exe`; a restart runs it.
    struct Installed {
        library::update::Version version;
        QString exe;
    };
    /// What failed, and the release's page when there was one.
    struct Failed {
        QString error;
        std::optional<QString> page;
    };
    using State = std::variant<Idle, Checking, UpToDate, Available, Installing, Installed, Failed>;

    explicit Updates(Shared *shared, QObject *parent = nullptr);

    /// Checks soon after start, then every 6 hours, unless updates are off.
    void start();
    /// Asks GitHub for a newer release. `byHand` (Check now) also checks with
    /// updates off, and says why a check failed; otherwise failures (offline)
    /// are only logged.
    void check(bool byHand);
    /// Downloads, checks and installs the release that's out.
    void install();
    /// Shows what's new in the release that's out, and Update / Not now.
    void askInstall(QWidget *parent);
    /// Asks to restart into the installed release, then closes `parent`'s
    /// window and starts it once this process has gone.
    void askRestart(QWidget *parent);
    /// Forgets a failure (after its release page was opened).
    void dismiss();

    [[nodiscard]] const State &state() const { return m_state; }
    /// This build's version.
    static library::update::Version version();
    /// Where this copy is installed, if it can update itself there.
    static std::optional<QString> installDir();
    /// What the banner says, and its button (none: hidden).
    [[nodiscard]] std::optional<std::pair<QString, QString>> banner() const;
    /// What Settings → Updates says under Check now.
    [[nodiscard]] QString status() const;
    /// Whether Check now can be pressed.
    [[nodiscard]] bool canCheck() const;
    /// Settings → Updates.
    QWidget *page(QWidget *parent);

signals:
    void changed();

private:
    void set(State state);

    Shared *m_shared;
    State m_state;
    QTimer m_every;
};

/// The banner over the pages, following `updates`: Update…, Restart… or the
/// release page when an update failed.
KMessageWidget *updateBanner(Updates *updates, QWidget *parent);

} // namespace ghostrun::app
