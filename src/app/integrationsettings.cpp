#include "app/integrationsettings.h"

#include "app/appearance.h"
#include "app/background.h"
#include "app/shared.h"
#include "ingest/paths.h"
#include "ingest/settings.h"
#include "library/machine.h"
#include "library/settings.h"
#include "library/shared.h"
#include "library/store.h"
#include "library/strava.h"

#include <QApplication>
#include <QDesktopServices>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPointer>
#include <QPushButton>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>
#include <QtLogging>
#include <atomic>
#include <chrono>
#include <mutex>

namespace ghostrun::app {

namespace strava = library::strava;
namespace shared = library::shared;
using library::Library;
using Change = Shared::Change;

namespace {

/// How long Strava's page waits for you to say yes.
constexpr auto ConnectTimeout = std::chrono::seconds(300);
/// The least time between automatic syncs.
constexpr auto AutoEvery = std::chrono::hours(1);
/// How often this machine's copy is checked against the shared catalog.
constexpr auto CopyEvery = std::chrono::seconds(120);

/// When the last Strava sync started, and whether one is running.
struct Last {
    std::mutex mutex;
    std::optional<std::chrono::steady_clock::time_point> started;
    bool running = false;
};

Last &last()
{
    static Last l;
    return l;
}

Result<std::optional<strava::Client>> client()
{
    return strava::Client::open(stravaBase(), strava::tokensPath());
}

/// The athlete's name, if connected.
std::optional<QString> connected()
{
    auto c = client();
    if (!c || !*c) {
        return std::nullopt;
    }
    return (*c)->athlete();
}

Result<QString> syncNow()
{
    GR_LET(opened, client());
    if (!opened) {
        return fail(QObject::tr("Strava isn't connected"));
    }
    GR_LET(library, Library::openDefault());
    GR_LET(clips, library.clips());
    GR_LET(report, strava::sync(library, *opened, clips, strava::DetailBudget));
    return report.text();
}

QString libraryPath()
{
    return ingest::paths::join(library::dataDir(), QStringLiteral("library.sqlite3"));
}

/// The NAS footage root, as the library uses it.
std::optional<QString> nas()
{
    const auto settings = ingest::Settings::load();
    if (settings && settings->archive) {
        return settings->archive->path;
    }
    return std::nullopt;
}

/// Saves a connection that worked on the NAS, if it's mounted and differs.
void saveOnNasQuietly(const shared::Config &cfg)
{
    if (const auto root = nas()) {
        if (const auto saved = shared::saveOnNas(cfg, *root); !saved) {
            qWarning().noquote() << "Shared catalog: the connection wasn't saved on the NAS:"
                                 << saved.error().message;
        }
    }
}

QLabel *help(const QString &text, QWidget *parent)
{
    auto *label = new QLabel(text, parent);
    label->setWordWrap(true);
    dim(label);
    return label;
}

/// Empties `body` for `fill` to fill again, and gives it a fresh layout.
QVBoxLayout *emptied(QWidget *body)
{
    for (QObject *child : body->children()) {
        if (auto *w = qobject_cast<QWidget *>(child)) {
            w->hide();
            w->deleteLater();
        }
    }
    delete body->layout();
    auto *layout = new QVBoxLayout(body);
    layout->setContentsMargins(0, 0, 0, 0);
    return layout;
}

/// A status line and buttons beside it; `buttonsRow`, if given, gets the row.
QLabel *statusRow(QVBoxLayout *layout, QWidget *body, const QString &title, const QString &text,
    const std::vector<QPushButton *> &buttons, QHBoxLayout **buttonsRow = nullptr)
{
    auto *heading = new QLabel(title, body);
    QFont bold = heading->font();
    bold.setBold(true);
    heading->setFont(bold);
    heading->setWordWrap(true);
    layout->addWidget(heading);
    auto *row = new QHBoxLayout;
    auto *status = new QLabel(text, body);
    status->setWordWrap(true);
    status->setTextInteractionFlags(Qt::TextSelectableByMouse);
    row->addWidget(status, 1);
    for (QPushButton *b : buttons) {
        row->addWidget(b, 0, Qt::AlignTop);
    }
    layout->addLayout(row);
    if (buttonsRow != nullptr) {
        *buttonsRow = row;
    }
    return status;
}

} // namespace

QString stravaBase()
{
    const QString env = qEnvironmentVariable("GHOST_RUN_STRAVA");
    return env.isEmpty() ? QString::fromLatin1(strava::StravaBase) : env;
}

void syncStrava(Shared *shared, const std::function<void(Result<QString>)> &done)
{
    {
        const std::scoped_lock lock(last().mutex);
        if (last().running) {
            done(QObject::tr("Strava: already syncing."));
            return;
        }
        last().started = std::chrono::steady_clock::now();
        last().running = true;
    }
    inBackground<Result<QString>>(shared, syncNow, [shared, done](Result<QString> result) {
        {
            const std::scoped_lock lock(last().mutex);
            last().running = false;
        }
        if (result) {
            shared->notify(Change::Strava);
        }
        done(std::move(result));
    });
}

void autoSyncStrava(Shared *shared)
{
    {
        const std::scoped_lock lock(last().mutex);
        if (last().started && std::chrono::steady_clock::now() - *last().started < AutoEvery) {
            return;
        }
    }
    if (!QFileInfo::exists(strava::tokensPath())) {
        return;
    }
    syncStrava(shared, [](const Result<QString> &result) {
        if (!result) {
            qWarning().noquote() << "Strava sync:" << result.error().message;
        }
    });
}

void refreshCatalogCopyQuietly()
{
    const auto cfg = shared::Config::load();
    if (!cfg || !*cfg) {
        return;
    }
    if (const auto r = shared::refreshCopy(**cfg, libraryPath(), false); !r) {
        qWarning().noquote() << "Shared catalog: this machine's copy wasn't refreshed:" << r.error().message;
        return;
    }
    saveOnNasQuietly(**cfg);
}

void keepCatalogCopy(QObject *owner)
{
    auto *timer = new QTimer(owner);
    timer->setInterval(CopyEvery);
    const auto refresh = [owner] {
        static std::atomic<bool> running {false};
        if (running.exchange(true)) {
            return;
        }
        inBackground<bool>(
            owner,
            [] {
                refreshCatalogCopyQuietly();
                running = false;
                return true;
            },
            [](bool) { });
    };
    QObject::connect(timer, &QTimer::timeout, owner, refresh);
    timer->start();
    refresh();
}

// ---- Settings → Strava ----

StravaSettings::StravaSettings(Shared *shared, QWidget *parent)
    : QWidget(parent)
    , m_shared(shared)
{
    auto *layout = new QVBoxLayout(this);
    layout->addWidget(
        help(tr("Rides from Strava name your clips, suggest their courses, and give captions their "
                "stats. Use your own Strava API app (strava.com/settings/api) with its Authorization "
                "Callback Domain set to localhost. Its keys and the access Strava gives stay in "
                "strava.json in Ghost Run's data folder; activities are kept in the catalog."),
            this));
    m_body = new QWidget(this);
    layout->addWidget(m_body);
    layout->addStretch(1);
    fill(std::nullopt);
}

QString StravaSettings::status() const
{
    return m_status != nullptr ? m_status->text() : QString();
}

void StravaSettings::synced(const Result<QString> &result)
{
    fill(result ? *result : tr("Strava couldn't be synced: %1").arg(result.error().message));
}

void StravaSettings::fill(const std::optional<QString> &note)
{
    QVBoxLayout *layout = emptied(m_body);
    if (const auto athlete = connected()) {
        auto *syncButton = new QPushButton(tr("Sync now"), m_body);
        auto *disconnect = new QPushButton(tr("Disconnect"), m_body);
        m_status = statusRow(layout, m_body, tr("Connected as %1").arg(*athlete),
            note.value_or(tr("Syncs after a Library scan, at most once an hour.")), {syncButton, disconnect});
        connect(syncButton, &QPushButton::clicked, this, [this, syncButton] {
            syncButton->setEnabled(false);
            m_status->setText(tr("Syncing…"));
            QPointer<StravaSettings> self(this);
            syncStrava(m_shared, [self](const Result<QString> &result) {
                if (self != nullptr) {
                    self->synced(result);
                }
            });
        });
        connect(disconnect, &QPushButton::clicked, this, [this] {
            const auto forgot = []() -> Result<void> {
                GR_LET(opened, client());
                if (opened) {
                    GR_TRY(opened->disconnect());
                }
                GR_LET(library, Library::openDefault());
                return strava::clear(library);
            }();
            m_shared->notify(Change::Strava);
            fill(forgot ? tr("Disconnected: Strava's activities are gone from the catalog.")
                        : tr("Couldn't disconnect: %1").arg(forgot.error().message));
        });
        return;
    }
    auto *form = new QFormLayout;
    auto *id = new QLineEdit(m_body);
    auto *secret = new QLineEdit(m_body);
    secret->setEchoMode(QLineEdit::Password);
    form->addRow(tr("Client ID:"), id);
    form->addRow(tr("Client secret:"), secret);
    layout->addLayout(form);
    auto *connectButton = new QPushButton(tr("Connect"), m_body);
    connectButton->setDefault(true);
    m_status = statusRow(layout, m_body, tr("Not connected"),
        note.value_or(tr("Connect opens Strava in your browser to ask for your rides.")), {connectButton});
    connect(connectButton, &QPushButton::clicked, this, [this, id, secret, connectButton] {
        connectButton->setEnabled(false);
        m_status->setText(tr("Waiting for Strava in your browser…"));
        const QString clientId = id->text().trimmed();
        const QString clientSecret = secret->text().trimmed();
        QPointer<StravaSettings> self(this);
        inBackground<Result<void>>(
            this,
            [clientId, clientSecret]() -> Result<void> {
                GR_LET(tokens,
                    strava::connect(
                        stravaBase(), clientId, clientSecret, ConnectTimeout, [](const QString &url) {
                            QMetaObject::invokeMethod(
                                qApp, [url] { QDesktopServices::openUrl(QUrl(url)); }, Qt::QueuedConnection);
                        }));
                return tokens.save(strava::tokensPath());
            },
            [this, self](const Result<void> &result) {
                if (!result) {
                    fill(tr("Not connected: %1").arg(result.error().message));
                    return;
                }
                fill(tr("Connected. Syncing…"));
                syncStrava(m_shared, [self](const Result<QString> &synced) {
                    if (self != nullptr) {
                        self->synced(synced);
                    }
                });
            });
    });
}

// ---- Settings → Shared catalog ----

CatalogSettings::CatalogSettings(Shared *shared, QWidget *parent)
    : QWidget(parent)
    , m_shared(shared)
{
    auto *layout = new QVBoxLayout(this);
    layout->addWidget(
        help(tr("Keep the catalog (clips, drafts, tags, collections, videos, targets, Strava) in a "
                "Postgres database every machine uses, such as a ghost_run database on the resolve-db "
                "container (scripts/catalog-db-setup.sh makes one). Each machine keeps a copy, opened "
                "read-only while the server can't be reached. Local copies, previews, proxies and "
                "overlays stay each machine's own. The password is kept in shared-catalog.json in "
                "Ghost Run's data folder, and, once a machine has connected, in "
                ".ghost-run/shared-catalog.json on the NAS, so other machines with the NAS mounted "
                "are filled in from it."),
            this));
    m_body = new QWidget(this);
    layout->addWidget(m_body);
    layout->addStretch(1);
    fill(std::nullopt);
}

QString CatalogSettings::status() const
{
    return m_status != nullptr ? m_status->text() : QString();
}

void CatalogSettings::busy(const QString &text)
{
    QVBoxLayout *layout = emptied(m_body);
    m_status = statusRow(layout, m_body, text, QString(), {});
}

void CatalogSettings::fill(const std::optional<QString> &note)
{
    QVBoxLayout *layout = emptied(m_body);
    const auto loaded = shared::Config::load();
    if (loaded && *loaded) {
        const shared::Config cfg = **loaded;
        auto *change = new QPushButton(tr("Change password…"), m_body);
        auto *stop = new QPushButton(tr("Stop sharing"), m_body);
        const QString checking = tr("Checking the server…");
        QHBoxLayout *row = nullptr;
        m_status = statusRow(layout, m_body, tr("Shared: %1").arg(cfg.describe()), note.value_or(checking),
            {change, stop}, &row);
        connect(change, &QPushButton::clicked, this, &CatalogSettings::changePassword);
        connect(stop, &QPushButton::clicked, this, &CatalogSettings::confirmStop);
        if (note) {
            return;
        }
        using Checked = std::pair<Result<void>, std::optional<shared::Config>>;
        QPointer<QLabel> status = m_status;
        inBackground<Checked>(
            this,
            [cfg]() -> Checked {
                shared::retryNow();
                Result<void> reached = shared::reachable(cfg);
                if (reached) {
                    saveOnNasQuietly(cfg);
                    return {std::move(reached), std::nullopt};
                }
                // A new password another machine connected with.
                std::optional<shared::Config> newer;
                if (const auto root = nas()) {
                    if (auto there = shared::onNas(*root);
                        there && there->sameCatalog(cfg) && there->password != cfg.password) {
                        newer = std::move(there);
                    }
                }
                return {std::move(reached), std::move(newer)};
            },
            [this, status, checking, row](const Checked &checked) {
                if (status == nullptr || status != m_status || status->text() != checking) {
                    return;
                }
                const auto &[reached, newer] = checked;
                if (reached) {
                    status->setText(tr("Connected. This machine keeps a copy for when it isn't."));
                    return;
                }
                if (!newer) {
                    status->setText(
                        tr("Can't reach it now: the Library shows this machine's copy, read-only. (%1)")
                            .arg(reached.error().message));
                    return;
                }
                status->setText(
                    tr("Can't reach it with this machine's password, and the NAS has another one, "
                       "saved by a machine that connected. (%1)")
                        .arg(reached.error().message));
                auto *useIt = new QPushButton(tr("Use the NAS's password"), m_body);
                useIt->setDefault(true);
                row->insertWidget(1, useIt, 0, Qt::AlignTop);
                const shared::Config found = *newer;
                connect(useIt, &QPushButton::clicked, this, [this, found] {
                    const auto saved = found.saveTo(shared::configPath());
                    if (saved) {
                        shared::retryNow();
                        fill(std::nullopt);
                    } else {
                        fill(tr("Couldn't save it: %1").arg(saved.error().message));
                    }
                    m_shared->notify(Change::Catalog);
                });
            });
        return;
    }

    const shared::Config defaults;
    auto *form = new QFormLayout;
    auto *host = new QLineEdit(m_body);
    auto *port = new QLineEdit(QString::number(defaults.port), m_body);
    auto *database = new QLineEdit(defaults.database, m_body);
    auto *user = new QLineEdit(defaults.user, m_body);
    auto *password = new QLineEdit(m_body);
    password->setEchoMode(QLineEdit::Password);
    host->setObjectName(QStringLiteral("host"));
    port->setObjectName(QStringLiteral("port"));
    database->setObjectName(QStringLiteral("database"));
    user->setObjectName(QStringLiteral("user"));
    password->setObjectName(QStringLiteral("password"));
    form->addRow(tr("Server:"), host);
    form->addRow(tr("Port:"), port);
    form->addRow(tr("Database:"), database);
    form->addRow(tr("User:"), user);
    form->addRow(tr("Password:"), password);
    layout->addLayout(form);
    auto *connectButton = new QPushButton(tr("Connect…"), m_body);
    connectButton->setDefault(true);
    m_status = statusRow(layout, m_body, tr("Not shared"),
        note.value_or(tr("This machine keeps its own catalog in library.sqlite3.")), {connectButton});
    connect(connectButton, &QPushButton::clicked, this, &CatalogSettings::connectTo);

    // Fill in a connection another machine saved on the NAS.
    QPointer<QLabel> status = m_status;
    const bool noted = note.has_value();
    inBackground<std::optional<shared::Config>>(
        this,
        []() -> std::optional<shared::Config> {
            const auto root = nas();
            return root ? shared::onNas(*root) : std::nullopt;
        },
        [status, host, port, database, user, password, noted](const std::optional<shared::Config> &found) {
            if (status == nullptr || !found || !host->text().isEmpty() || !password->text().isEmpty()) {
                return;
            }
            host->setText(found->host);
            port->setText(QString::number(found->port));
            database->setText(found->database);
            user->setText(found->user);
            password->setText(found->password);
            if (!noted) {
                status->setText(
                    tr("Filled in from the NAS: %1, as a machine that connected saved it. Connect… "
                       "to use it.")
                        .arg(found->describe()));
            }
        });
}

void CatalogSettings::connectTo()
{
    const auto text = [this](const char *name) {
        auto *edit = m_body->findChild<QLineEdit *>(QLatin1StringView(name));
        return edit != nullptr ? edit->text() : QString();
    };
    bool ok = false;
    const uint port = text("port").trimmed().toUInt(&ok);
    if (!ok || port == 0 || port > 65535) {
        m_status->setText(tr("The port is a number (Postgres's is 5432)."));
        return;
    }
    shared::Config cfg;
    cfg.host = text("host").trimmed();
    cfg.port = static_cast<std::uint16_t>(port);
    cfg.database = text("database").trimmed();
    cfg.user = text("user").trimmed();
    cfg.password = text("password");
    m_status->setText(tr("Connecting to %1…").arg(cfg.describe()));
    for (auto *b : m_body->findChildren<QPushButton *>()) {
        b->setEnabled(false);
    }
    using Summaries = std::pair<std::optional<shared::Summary>, shared::Summary>;
    inBackground<Result<Summaries>>(
        this,
        [cfg]() -> Result<Summaries> {
            GR_LET(remote, shared::remote(cfg));
            GR_LET(local, shared::local(libraryPath(), nas()));
            return Summaries {std::move(remote), std::move(local)};
        },
        [this, cfg](const Result<Summaries> &result) {
            for (auto *b : m_body->findChildren<QPushButton *>()) {
                b->setEnabled(true);
            }
            if (!result) {
                m_status->setText(tr("Couldn't connect: %1").arg(result.error().message));
                return;
            }
            const auto &[remote, local] = *result;
            QString heading;
            QString body;
            QString label;
            const bool copyIn = !remote.has_value();
            if (copyIn) {
                heading = tr("Fill the shared catalog from this machine?");
                body
                    = tr("%1 is empty. This machine's catalog (%2) is copied into it, and from then on every "
                         "machine sharing it sees the same clips, drafts, tags and videos.\n\nDo this on the "
                         "machine whose catalog you want to keep.")
                          .arg(cfg.describe(), local.text());
                label = tr("Copy it in");
            } else {
                const QString from = remote->filledBy
                    ? tr(" (filled from %1, %2)").arg(remote->filledBy->first, remote->filledBy->second)
                    : QString();
                const bool mine = remote->filledBy && remote->filledBy->first == library::machine::name();
                const QString after = mine
                    ? tr("That was this machine, so it holds this machine's catalog already. This machine's "
                         "own "
                         "catalog (%1) is kept as library-before-shared-<date>.sqlite3 anyway.")
                          .arg(local.text())
                    : tr("This machine's own catalog (%1) is kept as library-before-shared-<date>.sqlite3 "
                         "and no "
                         "longer used.")
                          .arg(local.text());
                heading = tr("Use the shared catalog?");
                body = tr("%1 has %2%3. %4").arg(cfg.describe(), remote->text(), from, after);
                label = tr("Use the shared catalog");
            }
            QMessageBox box(QMessageBox::Question, heading, body, QMessageBox::Cancel, this);
            auto *go = box.addButton(label, QMessageBox::AcceptRole);
            box.setDefaultButton(QMessageBox::Cancel);
            box.exec();
            if (box.clickedButton() != go) {
                return;
            }
            busy(tr("Setting up the shared catalog…"));
            inBackground<Result<shared::Started>>(
                this,
                [cfg, copyIn]() -> Result<shared::Started> {
                    auto started = shared::start(cfg, libraryPath(), nas(), copyIn, shared::configPath());
                    if (started) {
                        saveOnNasQuietly(cfg);
                    }
                    return started;
                },
                [this](const Result<shared::Started> &started) {
                    QString done;
                    if (!started) {
                        done = tr("Couldn't start sharing: %1").arg(started.error().message);
                    } else if (started->copiedIn) {
                        done = tr(
                            "This machine's catalog was copied in (%1 rows). Other machines can join it now.")
                                   .arg(started->rows);
                    } else if (started->aside) {
                        done = tr("Joined. This machine's own catalog was put aside as %1.")
                                   .arg(QFileInfo(*started->aside).fileName());
                    } else {
                        done = tr("Joined.");
                    }
                    fill(done);
                    m_shared->notify(Change::Catalog);
                });
        });
}

void CatalogSettings::changePassword()
{
    const auto loaded = shared::Config::load();
    if (!loaded || !*loaded) {
        return;
    }
    shared::Config cfg = **loaded;
    bool ok = false;
    const QString password = QInputDialog::getText(this, tr("Change the password?"),
        tr("The password for %1, as the server's setup script printed it. It's kept only if it connects, and "
           "then "
           "saved on the NAS for the other machines too.")
            .arg(cfg.describe()),
        QLineEdit::Password, QString(), &ok);
    if (!ok || password.isEmpty()) {
        return;
    }
    cfg.password = password;
    busy(tr("Trying the new password…"));
    inBackground<Result<void>>(
        this,
        [cfg]() -> Result<void> {
            GR_TRY(shared::tryConnect(cfg));
            GR_TRY(cfg.saveTo(shared::configPath()));
            shared::retryNow();
            saveOnNasQuietly(cfg);
            return {};
        },
        [this](const Result<void> &result) {
            if (result) {
                fill(std::nullopt);
            } else {
                fill(tr("Kept the old password: the new one didn't connect. (%1)")
                        .arg(result.error().message));
            }
            m_shared->notify(Change::Catalog);
        });
}

void CatalogSettings::confirmStop()
{
    const auto loaded = shared::Config::load();
    if (!loaded || !*loaded) {
        return;
    }
    const shared::Config cfg = **loaded;
    QMessageBox box(QMessageBox::Warning, tr("Stop sharing the catalog?"),
        tr("This machine goes back to a catalog of its own: its copy of %1 (brought up to date first if the "
           "server "
           "can be reached). The shared catalog stays as it is for other machines.")
            .arg(cfg.describe()),
        QMessageBox::Cancel, this);
    auto *go = box.addButton(tr("Stop Sharing"), QMessageBox::DestructiveRole);
    box.setDefaultButton(QMessageBox::Cancel);
    box.exec();
    if (box.clickedButton() != go) {
        return;
    }
    busy(tr("Stopping…"));
    inBackground<Result<bool>>(
        this, [cfg] { return shared::stop(cfg, libraryPath(), shared::configPath()); },
        [this](const Result<bool> &stopped) {
            if (!stopped) {
                fill(tr("Couldn't stop sharing: %1").arg(stopped.error().message));
            } else if (*stopped) {
                fill(tr("Stopped sharing: this machine's catalog is its copy, up to date."));
            } else {
                fill(tr("Stopped sharing: this machine's catalog is its last copy (the server couldn't be "
                        "reached "
                        "to bring it up to date)."));
            }
            m_shared->notify(Change::Catalog);
        });
}

} // namespace ghostrun::app
