#include "app/updates.h"

#include "app/background.h"
#include "app/shared.h"
#include "base/version.h"

#include <KMessageWidget>
#include <QAction>
#include <QComboBox>
#include <QCoreApplication>
#include <QDesktopServices>
#include <QDir>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QMessageBox>
#include <QProcess>
#include <QPushButton>
#include <QUrl>
#include <QVBoxLayout>
#include <QtLogging>
#include <chrono>

namespace ghostrun::app {

namespace update = library::update;
using library::UpdatePolicy;

namespace {

constexpr auto FirstCheck = std::chrono::seconds(5);
constexpr auto Every = std::chrono::hours(6);

/// What an install gives: the version and the binary to restart into.
using Done = Result<std::pair<update::Version, QString>>;

} // namespace

Updates::Updates(Shared *shared, QObject *parent)
    : QObject(parent)
    , m_shared(shared)
{
    m_every.setInterval(Every);
    connect(&m_every, &QTimer::timeout, this, [this] { check(false); });
}

update::Version Updates::version()
{
    return update::parseVersion(ghostrun::version());
}

std::optional<QString> Updates::installDir()
{
    // Releases carry `ghost-run`: only that binary is replaced by one.
    const QString exe = QCoreApplication::applicationFilePath();
    if (QFileInfo(exe).fileName() != QLatin1String("ghost-run")) {
        return std::nullopt;
    }
    return update::installDir(exe);
}

void Updates::start()
{
    QTimer::singleShot(FirstCheck, this, [this] { check(false); });
    m_every.start();
}

void Updates::set(State state)
{
    m_state = std::move(state);
    emit changed();
    m_shared->notify(Shared::Change::Update);
}

void Updates::check(bool byHand)
{
    const UpdatePolicy policy = m_shared->settings().updates;
    if ((policy == UpdatePolicy::Off && !byHand) || !installDir() || std::holds_alternative<Checking>(m_state)
        || std::holds_alternative<Installing>(m_state) || std::holds_alternative<Installed>(m_state)) {
        return;
    }
    set(Checking {});
    inBackground<Result<std::optional<update::Release>>>(
        this, [] { return update::check(update::base(), version()); },
        [this, byHand](Result<std::optional<update::Release>> result) {
            if (!result) {
                if (byHand) {
                    set(Failed {result.error().message, std::nullopt});
                } else {
                    qWarning().noquote() << "checking for updates:" << result.error().message;
                    set(Idle {});
                }
                return;
            }
            if (!*result) {
                set(UpToDate {});
                return;
            }
            set(Available {**result});
            const bool automatic = m_shared->settings().updates == UpdatePolicy::Automatic
                && update::isReleaseBuild(version());
            if (automatic && !byHand) {
                install();
            }
        });
}

void Updates::install()
{
    const auto *available = std::get_if<Available>(&m_state);
    if (available == nullptr) {
        return;
    }
    const update::Release release = available->release;
    set(Installing {release.version});
    inBackground<Done>(
        this,
        [release]() -> Done {
            const auto bin = installDir();
            if (!bin) {
                return fail(tr("this copy can't update itself"));
            }
            const QString staging = library::dataDir() + QStringLiteral("/updates");
            GR_LET(staged, update::download(release, version(), staging));
            GR_TRY(update::tryRun(staged, release.version));
            GR_TRY(update::install(staged, *bin));
            QDir(staging).removeRecursively();
            return std::pair {release.version, *bin + QStringLiteral("/ghost-run")};
        },
        [this, page = release.page](Done result) {
            if (result) {
                set(Installed {result->first, result->second});
            } else {
                set(Failed {result.error().message, page});
            }
        });
}

void Updates::askInstall(QWidget *parent)
{
    const auto *available = std::get_if<Available>(&m_state);
    if (available == nullptr) {
        return;
    }
    const update::Release &release = available->release;
    QString notes = update::plainNotes(release.notes);
    if (notes.size() > 1500) {
        notes = notes.left(1500) + QStringLiteral("…");
    }
    if (notes.isEmpty()) {
        notes = tr("No notes for this release.");
    }
    auto *box = new QMessageBox(QMessageBox::Question,
        tr("Update to Ghost Run %1?").arg(release.version.toString()),
        tr("You have %1. What's new:\n\n%2\n\nIt's downloaded, checked, and installed beside this one; "
           "restart "
           "Ghost Run afterwards to use it.")
            .arg(version().toString(), notes),
        QMessageBox::NoButton, parent);
    box->setAttribute(Qt::WA_DeleteOnClose);
    box->addButton(tr("Not Now"), QMessageBox::RejectRole);
    auto *go = box->addButton(tr("Update"), QMessageBox::AcceptRole);
    box->setDefaultButton(go);
    connect(box, &QMessageBox::buttonClicked, this, [this, go](QAbstractButton *b) {
        if (b == go) {
            install();
        }
    });
    box->open();
}

void Updates::askRestart(QWidget *parent)
{
    const auto *installed = std::get_if<Installed>(&m_state);
    if (installed == nullptr) {
        return;
    }
    const QString exe = installed->exe;
    auto *box = new QMessageBox(QMessageBox::Question, tr("Restart Ghost Run?"),
        tr("Renders and copies that are running stop. An import that's running asks first."),
        QMessageBox::NoButton, parent);
    box->setAttribute(Qt::WA_DeleteOnClose);
    box->addButton(tr("Not Now"), QMessageBox::RejectRole);
    auto *go = box->addButton(tr("Restart"), QMessageBox::AcceptRole);
    box->setDefaultButton(go);
    QWidget *window = parent->window();
    connect(box, &QMessageBox::buttonClicked, this, [this, go, exe, window](QAbstractButton *b) {
        if (b != go) {
            return;
        }
        // Waits for this process to go, then starts the new one.
        const bool started = QProcess::startDetached(QStringLiteral("sh"),
            {QStringLiteral("-c"),
                QStringLiteral("while kill -0 \"$1\" 2>/dev/null; do sleep 0.3; done; exec \"$0\""), exe,
                QString::number(QCoreApplication::applicationPid())});
        if (started) {
            window->close();
        } else {
            set(Failed {tr("couldn't restart"), std::nullopt});
        }
    });
    box->open();
}

void Updates::dismiss()
{
    set(Idle {});
}

std::optional<std::pair<QString, QString>> Updates::banner() const
{
    if (const auto *a = std::get_if<Available>(&m_state)) {
        return std::pair {tr("Ghost Run %1 is out").arg(a->release.version.toString()), tr("Update…")};
    }
    if (const auto *i = std::get_if<Installing>(&m_state)) {
        return std::pair {tr("Updating to %1…").arg(i->version.toString()), QString()};
    }
    if (const auto *i = std::get_if<Installed>(&m_state)) {
        return std::pair {
            tr("Ghost Run %1 is installed: restart to use it").arg(i->version.toString()), tr("Restart…")};
    }
    if (const auto *f = std::get_if<Failed>(&m_state); f != nullptr && f->page) {
        return std::pair {tr("Couldn't update: %1").arg(f->error), tr("Release page")};
    }
    return std::nullopt;
}

QString Updates::status() const
{
    if (!installDir()) {
        return QFileInfo(QCoreApplication::applicationFilePath()).fileName() == QLatin1String("ghost-run")
            ? tr("This copy runs from a build folder; install it with make install to get updates.")
            : tr("Releases update an installed ghost-run; this copy (%1) only checks when asked.")
                  .arg(QFileInfo(QCoreApplication::applicationFilePath()).fileName());
    }
    return std::visit(
        [](const auto &s) -> QString {
            using T = std::decay_t<decltype(s)>;
            if constexpr (std::is_same_v<T, Idle>) {
                return tr("Checks a few seconds after start and every 6 hours.");
            } else if constexpr (std::is_same_v<T, Checking>) {
                return tr("Checking…");
            } else if constexpr (std::is_same_v<T, UpToDate>) {
                return tr("Up to date.");
            } else if constexpr (std::is_same_v<T, Available>) {
                return tr("Ghost Run %1 is out: Update… is at the top of the window.")
                    .arg(s.release.version.toString());
            } else if constexpr (std::is_same_v<T, Installing>) {
                return tr("Updating to %1…").arg(s.version.toString());
            } else if constexpr (std::is_same_v<T, Installed>) {
                return tr("%1 is installed: restart to use it.").arg(s.version.toString());
            } else {
                return tr("Couldn't update: %1").arg(s.error);
            }
        },
        m_state);
}

bool Updates::canCheck() const
{
    return installDir().has_value() && !std::holds_alternative<Checking>(m_state)
        && !std::holds_alternative<Installing>(m_state) && !std::holds_alternative<Installed>(m_state);
}

QWidget *Updates::page(QWidget *parent)
{
    auto *page = new QWidget(parent);
    auto *layout = new QVBoxLayout(page);
    auto *about = new QLabel(tr("This is Ghost Run %1. New releases come from GitHub (%2).")
                                 .arg(version().toString(), QLatin1StringView(update::Repo)),
        page);
    about->setWordWrap(true);
    layout->addWidget(about);
    auto *form = new QFormLayout;
    auto *policy = new QComboBox(page);
    policy->addItems({tr("Ask before installing"), tr("Install automatically"), tr("Don't check")});
    policy->setCurrentIndex(static_cast<int>(m_shared->settings().updates));
    connect(policy, &QComboBox::activated, this, [this](int index) {
        const auto choice = static_cast<UpdatePolicy>(index);
        if (m_shared->settings().updates != choice) {
            (void)m_shared->update([&](library::AppSettings &s) { s.updates = choice; });
        }
    });
    form->addRow(tr("New releases:"), policy);
    auto *row = new QHBoxLayout;
    auto *status = new QLabel(page);
    status->setWordWrap(true);
    auto *checkNow = new QPushButton(tr("Check now"), page);
    row->addWidget(status, 1);
    row->addWidget(checkNow);
    form->addRow(tr("Check for updates:"), row);
    layout->addLayout(form);
    layout->addStretch(1);
    const auto show = [this, status, checkNow] {
        status->setText(this->status());
        checkNow->setEnabled(canCheck());
    };
    show();
    connect(this, &Updates::changed, page, show);
    connect(checkNow, &QPushButton::clicked, this, [this] { check(true); });
    return page;
}

KMessageWidget *updateBanner(Updates *updates, QWidget *parent)
{
    auto *banner = new KMessageWidget(parent);
    banner->setMessageType(KMessageWidget::Information);
    banner->setWordWrap(true);
    // Closing it hides it until there's something new to say.
    banner->setCloseButtonVisible(true);
    auto *action = new QAction(banner);
    banner->addAction(action);
    QObject::connect(action, &QAction::triggered, banner, [updates, banner] {
        const auto &state = updates->state();
        if (std::holds_alternative<Updates::Available>(state)) {
            updates->askInstall(banner);
        } else if (std::holds_alternative<Updates::Installed>(state)) {
            updates->askRestart(banner);
        } else if (const auto *f = std::get_if<Updates::Failed>(&state); f != nullptr && f->page) {
            QDesktopServices::openUrl(QUrl(*f->page));
            updates->dismiss();
        }
    });
    const auto show = [updates, banner, action] {
        const auto says = updates->banner();
        if (!says) {
            banner->hide();
            return;
        }
        if (banner->isVisible() && banner->text() == says->first) {
            return;
        }
        banner->setMessageType(std::holds_alternative<Updates::Failed>(updates->state())
                ? KMessageWidget::Error
                : KMessageWidget::Information);
        banner->setText(says->first);
        action->setText(says->second);
        action->setVisible(!says->second.isEmpty());
        banner->animatedShow();
    };
    show();
    QObject::connect(updates, &Updates::changed, banner, show);
    return banner;
}

} // namespace ghostrun::app
