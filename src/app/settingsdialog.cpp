#include "app/settingsdialog.h"

#include "app/appearance.h"
#include "app/background.h"
#include "app/integrationsettings.h"
#include "app/shared.h"
#include "app/updates.h"
#include "ingest/paths.h"
#include "ingest/settings.h"
#include "library/power.h"
#include "library/store.h"

#include <KMessageWidget>
#include <QCheckBox>
#include <QComboBox>
#include <QFileDialog>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QToolButton>
#include <QVBoxLayout>
#include <array>
#include <cmath>
#include <functional>

namespace ghostrun::app {

namespace paths = ghostrun::ingest::paths;
using library::AppSettings;

std::optional<QString> rootsWarningText(
    const std::optional<QString> &local, const std::vector<std::pair<QString, QString>> &others)
{
    if (!local) {
        return std::nullopt;
    }
    QStringList differ;
    for (const auto &[machine, root] : others) {
        if (!paths::same(root, *local)) {
            differ << QStringLiteral("%1: %2").arg(machine, root);
        }
    }
    if (differ.isEmpty()) {
        return std::nullopt;
    }
    return QStringLiteral("This machine: %1. %2. Ghost Run still finds each other's copies, but a Resolve "
                          "project opened on one and "
                          "then the other is relinked to that machine's copies each time. Use the same "
                          "folder path on every machine "
                          "(a symlink at the same path works).")
        .arg(*local, differ.join(QStringLiteral("; ")));
}

namespace {

QLabel *heading(const QString &text, QWidget *parent)
{
    auto *label = new QLabel(text, parent);
    QFont bold = label->font();
    bold.setBold(true);
    label->setFont(bold);
    return label;
}

QLabel *help(const QString &text, QWidget *parent)
{
    auto *label = new QLabel(text, parent);
    label->setWordWrap(true);
    dim(label);
    return label;
}

/// Calls `refresh` now and after every change but the jobs drawer's progress
/// (it changes nothing a settings page shows).
void follow(Shared *shared, QWidget *owner, const std::function<void()> &refresh)
{
    refresh();
    QObject::connect(shared, &Shared::changed, owner, [refresh](Change c) {
        if (c != Change::Tasks) {
            refresh();
        }
    });
}

/// A filter for a file dialog: "YAML (*.yaml *.yml)".
QString filterFor(const QString &name, const QStringList &patterns)
{
    return QStringLiteral("%1 (%2)").arg(name, patterns.join(QLatin1Char(' ')));
}

using Getter = std::optional<QString> (*)(const AppSettings &);
using Setter = void (*)(AppSettings &, std::optional<QString>);

/// A row holding one file path or folder (no `patterns`), with Choose and Clear.
QWidget *fileRow(Shared *shared, QWidget *parent, const QString &title, const QString &text, Getter get,
    Setter set, const QString &filterName, const QStringList &patterns)
{
    auto *row = new QWidget(parent);
    auto *layout = new QGridLayout(row);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(heading(title, row), 0, 0);
    auto *path = new QLabel(row);
    path->setTextInteractionFlags(Qt::TextSelectableByMouse);
    path->setWordWrap(true);
    layout->addWidget(path, 1, 0);
    layout->addWidget(help(text, row), 2, 0);
    auto *choose = new QPushButton(QObject::tr("Choose…"), row);
    auto *clear = new QToolButton(row);
    clear->setIcon(QIcon::fromTheme(QStringLiteral("edit-clear")));
    clear->setToolTip(QObject::tr("Clear"));
    clear->setAccessibleName(QObject::tr("Clear %1").arg(title));
    clear->setAutoRaise(true);
    auto *buttons = new QHBoxLayout;
    buttons->addWidget(choose);
    buttons->addWidget(clear);
    layout->addLayout(buttons, 0, 1, 2, 1, Qt::AlignTop);
    layout->setColumnStretch(0, 1);
    follow(shared, row, [shared, path, get] {
        const auto value = get(shared->settings());
        path->setText(value ? *value : QObject::tr("Not set"));
    });
    QObject::connect(choose, &QPushButton::clicked, row, [=] {
        const QString start = get(shared->settings()).value_or(QString());
        const QString chosen = patterns.isEmpty()
            ? QFileDialog::getExistingDirectory(row, title, start)
            : QFileDialog::getOpenFileName(row, title, start, filterFor(filterName, patterns));
        if (!chosen.isEmpty()) {
            (void)shared->update([&](AppSettings &s) { set(s, chosen); });
        }
    });
    QObject::connect(clear, &QToolButton::clicked, row,
        [=] { (void)shared->update([&](AppSettings &s) { set(s, std::nullopt); }); });
    return row;
}

/// A row holding one of the Import page's destinations (Import's own
/// settings): originals (`nas`: must be on a network share) or editing copies.
QWidget *importRow(Shared *shared, QWidget *parent, const QString &title, const QString &text, bool nas)
{
    auto *row = new QWidget(parent);
    auto *layout = new QGridLayout(row);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(heading(title, row), 0, 0);
    auto *path = new QLabel(row);
    path->setTextInteractionFlags(Qt::TextSelectableByMouse);
    path->setWordWrap(true);
    layout->addWidget(path, 1, 0);
    layout->addWidget(help(text, row), 2, 0);
    auto *choose = new QPushButton(QObject::tr("Choose…"), row);
    layout->addWidget(choose, 0, 1, 2, 1, Qt::AlignTop);
    layout->setColumnStretch(0, 1);
    follow(shared, row, [path, nas] {
        const auto settings = ingest::Settings::load().value_or(ingest::Settings {});
        const auto &place = nas ? settings.archive : settings.editing;
        path->setText(place ? place->path : QObject::tr("Not set"));
    });
    QObject::connect(choose, &QPushButton::clicked, row, [=] {
        const QString chosen = QFileDialog::getExistingDirectory(row, title);
        if (chosen.isEmpty()) {
            return;
        }
        auto saved = [&]() -> Result<void> {
            GR_LET(d, ingest::Destination::select(chosen, nas));
            GR_LET(settings, ingest::Settings::load());
            (nas ? settings.archive : settings.editing) = d;
            return settings.save();
        }();
        if (saved) {
            shared->notify(Change::Settings);
        } else {
            path->setText(QObject::tr("Not changed: %1").arg(saved.error().message));
        }
    });
    return row;
}

/// A page's layout: a column of sections, top-aligned.
QVBoxLayout *column(QWidget *page)
{
    auto *layout = new QVBoxLayout(page);
    layout->setSpacing(page->style()->pixelMetric(QStyle::PM_LayoutVerticalSpacing) * 3);
    return layout;
}

} // namespace

SettingsDialog::SettingsDialog(Shared *shared, Updates *updates, QWidget *parent)
    : KPageDialog(parent)
    , m_shared(shared)
{
    setWindowTitle(tr("Settings"));
    setFaceType(KPageDialog::List);
    setStandardButtons(QDialogButtonBox::Close);
    setAttribute(Qt::WA_DeleteOnClose);
    addPage(appearancePage(), tr("Appearance"))
        ->setIcon(QIcon::fromTheme(QStringLiteral("preferences-desktop-theme")));
    addPage(footagePage(), tr("Footage"))->setIcon(QIcon::fromTheme(QStringLiteral("folder-videos")));
    addPage(filesPage(), tr("Files"))->setIcon(QIcon::fromTheme(QStringLiteral("document-open")));
    addPage(overlaysPage(), tr("Overlays"))
        ->setIcon(QIcon::fromTheme(QStringLiteral("view-media-visualization")));
    addPage(importPage(), tr("Import"))->setIcon(QIcon::fromTheme(QStringLiteral("folder-download")));
    addPage(resolvePage(), tr("DaVinci Resolve"))->setIcon(QIcon::fromTheme(QStringLiteral("video-display")));
    addPage(new CatalogSettings(m_shared, this), tr("Shared catalog"))
        ->setIcon(QIcon::fromTheme(QStringLiteral("network-server-database")));
    addPage(new StravaSettings(m_shared, this), tr("Strava"))
        ->setIcon(QIcon::fromTheme(QStringLiteral("cloud-download")));
    if (updates != nullptr) {
        addPage(updates->page(this), tr("Updates"))
            ->setIcon(QIcon::fromTheme(QStringLiteral("system-software-update")));
    }
    resize(760, 560);
}

void SettingsDialog::addFolder(Shared *shared, QWidget *parent)
{
    const QString folder = QFileDialog::getExistingDirectory(parent, tr("Add a footage folder"));
    if (folder.isEmpty()) {
        return;
    }
    (void)shared->update([&](AppSettings &s) {
        if (!s.footageFolders.contains(folder)) {
            s.footageFolders << folder;
        }
    });
}

void SettingsDialog::chooseDatabase(Shared *shared, QWidget *parent, bool create)
{
    const QString filter = filterFor(tr("YAML"), {QStringLiteral("*.yaml"), QStringLiteral("*.yml")});
    const QString path = create
        ? QFileDialog::getSaveFileName(
              parent, tr("New run database"), QStringLiteral("timer_db.yaml"), filter)
        : QFileDialog::getOpenFileName(parent, tr("Choose your run database"), QString(), filter);
    if (!path.isEmpty()) {
        (void)shared->update([&](AppSettings &s) { s.runDatabase = path; });
    }
}

QWidget *SettingsDialog::appearancePage()
{
    auto *page = new QWidget(this);
    auto *layout = column(page);
    layout->addWidget(
        help(tr("Text uses the desktop's font (System Settings → Text & Fonts in KDE), at its size or "
                "bigger. Colours are KDE's Breeze colour schemes."),
            page));
    auto *form = new QFormLayout;
    auto *colours = new QComboBox(page);
    colours->addItems({tr("Dark"), tr("Light"), tr("Follow the desktop")});
    colours->setCurrentIndex(static_cast<int>(m_shared->settings().appearance));
    connect(colours, &QComboBox::currentIndexChanged, this, [this](int i) {
        const auto choice = static_cast<library::Appearance>(std::clamp(i, 0, 2));
        if (m_shared->settings().appearance != choice) {
            m_shared->remember([&](AppSettings &s) { s.appearance = choice; });
            applyColours(choice);
        }
    });
    form->addRow(tr("Colours:"), colours);

    static constexpr std::array<double, 4> Sizes {1.0, 1.25, 1.5, 2.0};
    const auto [scale, contrast] = textSettings(m_shared->settings());
    auto *size = new QComboBox(page);
    size->addItems(
        {QStringLiteral("100%"), QStringLiteral("125%"), QStringLiteral("150%"), QStringLiteral("200%")});
    size->setToolTip(tr("Over the desktop's own size"));
    for (std::size_t i = 0; i < Sizes.size(); ++i) {
        if (std::abs(Sizes[i] - scale) < 0.01) {
            size->setCurrentIndex(static_cast<int>(i));
        }
    }
    connect(size, &QComboBox::currentIndexChanged, this, [this](int i) {
        const double chosen = Sizes.at(static_cast<std::size_t>(std::clamp(i, 0, 3)));
        m_shared->remember([&](AppSettings &s) { s.textScale = chosen; });
        applyText(*m_shared);
    });
    form->addRow(tr("Text size:"), size);
    auto *high = new QCheckBox(tr("High contrast"), page);
    high->setToolTip(tr("Full-strength text instead of dimmed"));
    high->setChecked(contrast);
    connect(high, &QCheckBox::toggled, this, [this](bool on) {
        m_shared->remember([&](AppSettings &s) { s.highContrast = on; });
        applyText(*m_shared);
    });
    form->addRow(QString(), high);
    layout->addLayout(form);
    layout->addStretch(1);
    return page;
}

QWidget *SettingsDialog::footagePage()
{
    auto *page = new QWidget(this);
    auto *layout = column(page);
    layout->addWidget(heading(tr("Footage folders"), page));
    layout->addWidget(
        help(tr("Every video in these folders and their subfolders is listed in the Library. Proxy, "
                "cache and backup folders are skipped."),
            page));
    auto *list = new QListWidget(page);
    list->setAccessibleName(tr("Footage folders"));
    layout->addWidget(list, 1);
    auto *buttons = new QHBoxLayout;
    auto *add = new QPushButton(QIcon::fromTheme(QStringLiteral("list-add")), tr("Add folder…"), page);
    auto *remove = new QPushButton(QIcon::fromTheme(QStringLiteral("list-remove")), tr("Remove"), page);
    remove->setToolTip(tr("Stop listing this folder (nothing is deleted)"));
    buttons->addWidget(add);
    buttons->addWidget(remove);
    buttons->addStretch(1);
    layout->addLayout(buttons);
    follow(m_shared, page, [this, list, remove] {
        list->clear();
        const QStringList folders = m_shared->settings().footageFolders;
        if (folders.isEmpty()) {
            auto *none = new QListWidgetItem(tr("No folders yet"), list);
            none->setFlags(Qt::NoItemFlags);
        }
        for (const QString &folder : folders) {
            auto *item = new QListWidgetItem(QIcon::fromTheme(QStringLiteral("folder")), folder, list);
            item->setData(Qt::UserRole, folder);
        }
        remove->setEnabled(!folders.isEmpty());
    });
    connect(add, &QPushButton::clicked, this, [this] { addFolder(m_shared, this); });
    connect(remove, &QPushButton::clicked, this, [this, list] {
        const auto *item = list->currentItem();
        if (item == nullptr) {
            return;
        }
        const QString folder = item->data(Qt::UserRole).toString();
        (void)m_shared->update([&](AppSettings &s) { s.footageFolders.removeAll(folder); });
    });
    return page;
}

QWidget *SettingsDialog::filesPage()
{
    auto *page = new QWidget(this);
    auto *layout = column(page);
    layout->addWidget(fileRow(
        m_shared, page, tr("Run database"), tr("timer_db.yaml: your courses and stored runs."),
        [](const AppSettings &s) { return s.runDatabase; },
        [](AppSettings &s, std::optional<QString> v) { s.runDatabase = std::move(v); }, tr("YAML"),
        {QStringLiteral("*.yaml"), QStringLiteral("*.yml")}));
    layout->addWidget(fileRow(
        m_shared, page, tr("Resolve project template"),
        tr("A .drp exported from Resolve. Not used yet: new Resolve projects will start from it."),
        [](const AppSettings &s) { return s.resolveTemplate; },
        [](AppSettings &s, std::optional<QString> v) { s.resolveTemplate = std::move(v); },
        tr("Resolve project"), {QStringLiteral("*.drp")}));
    layout->addWidget(fileRow(
        m_shared, page, tr("Video kinds folder"),
        tr("Your own kinds (*.toml, like the examples in Ghost Run's kinds folder), replacing the built-in "
           "ones with "
           "the same id. Not set: the six built-in kinds."),
        [](const AppSettings &s) { return s.kindsFolder; },
        [](AppSettings &s, std::optional<QString> v) { s.kindsFolder = std::move(v); }, tr("Folder"), {}));
    layout->addWidget(fileRow(
        m_shared, page, tr("Brand kit"),
        tr("A brand.toml: title, end and chart cards and captions take its colours, fonts and logos. Not "
           "set: Ghost "
           "Run's own look."),
        [](const AppSettings &s) { return s.brandKit; },
        [](AppSettings &s, std::optional<QString> v) { s.brandKit = std::move(v); }, tr("Brand kit"),
        {QStringLiteral("brand.toml"), QStringLiteral("*.toml")}));
    layout->addStretch(1);
    return page;
}

QWidget *SettingsDialog::overlaysPage()
{
    auto *page = new QWidget(this);
    auto *layout = column(page);
    auto *form = new QFormLayout;
    auto *compare = new QComboBox(page);
    compare->addItems({tr("Best lap so far"), tr("Optimal lap so far")});
    compare->setToolTip(
        tr("Best lap: the fastest run before this one. Optimal: the fastest of each sector before "
           "it, added up."));
    form->addRow(tr("Compare with:"), compare);
    auto *ghost = new QCheckBox(tr("Ghost"), page);
    ghost->setToolTip(
        tr("A live line under the timer: how far ahead or behind the comparison the run is, all the "
           "way down"));
    form->addRow(QString(), ghost);
    layout->addLayout(form);
    follow(m_shared, page, [this, compare, ghost] {
        const QSignalBlocker a(compare);
        const QSignalBlocker b(ghost);
        compare->setCurrentIndex(m_shared->settings().comparison == library::Comparison::Optimal ? 1 : 0);
        ghost->setChecked(m_shared->settings().ghost);
    });
    connect(compare, &QComboBox::currentIndexChanged, this, [this](int i) {
        const auto mode = i == 1 ? library::Comparison::Optimal : library::Comparison::BestLap;
        if (m_shared->settings().comparison != mode) {
            (void)m_shared->update([&](AppSettings &s) { s.comparison = mode; });
        }
    });
    connect(ghost, &QCheckBox::toggled, this, [this](bool on) {
        if (m_shared->settings().ghost != on) {
            (void)m_shared->update([&](AppSettings &s) { s.ghost = on; });
        }
    });
    layout->addWidget(fileRow(
        m_shared, page, tr("Overlay folder"),
        tr("Where rendered overlays go. Not set: an Overlays folder beside each clip."),
        [](const AppSettings &s) { return s.overlayFolder; },
        [](AppSettings &s, std::optional<QString> v) { s.overlayFolder = std::move(v); }, tr("Folder"), {}));
    layout->addStretch(1);
    return page;
}

QWidget *SettingsDialog::importPage()
{
    auto *page = new QWidget(this);
    auto *layout = column(page);
    layout->addWidget(
        help(tr("Where the Import page puts a card's clips: each original, checked byte for byte, and "
                "a copy to edit."),
            page));
    layout->addWidget(importRow(m_shared, page, tr("Originals"),
        tr("A folder on your NAS share (an SMB/CIFS mount). The only copy once the card is wiped."), true));
    layout->addWidget(importRow(m_shared, page, tr("Editing copies"),
        tr("A local folder: copies Resolve edits smoothly, kept in the same folders as the originals."),
        false));

    // Shown only when other machines sharing the catalog keep their local
    // copies somewhere else than this one (#77).
    auto *warning = new KMessageWidget(page);
    warning->setMessageType(KMessageWidget::Warning);
    warning->setWordWrap(true);
    warning->setCloseButtonVisible(false);
    warning->hide();
    layout->addWidget(warning);
    using Roots = std::optional<std::pair<std::optional<QString>, std::vector<std::pair<QString, QString>>>>;
    inBackground<Roots>(
        warning,
        []() -> Roots {
            auto settings = ingest::Settings::load();
            auto lib = library::Library::openDefault();
            if (!settings || !lib) {
                return std::nullopt;
            }
            auto others = lib->otherLocalRoots();
            if (!others) {
                return std::nullopt;
            }
            std::optional<QString> local;
            if (settings->editing) {
                local = settings->editing->path;
            }
            return std::pair {local, std::move(*others)};
        },
        [warning](Roots found) {
            if (!found) {
                return;
            }
            if (const auto text = rootsWarningText(found->first, found->second)) {
                warning->setText(QStringLiteral("<b>%1</b><br>%2")
                        .arg(tr("Other machines keep their copies elsewhere"), text->toHtmlEscaped()));
                warning->animatedShow();
            }
        });

    auto *form = new QFormLayout;
    auto *limit = new QSpinBox(page);
    limit->setRange(5, 5000);
    limit->setSingleStep(5);
    limit->setSuffix(tr(" GB"));
    limit->setToolTip(
        tr("Local copies of NAS clips are for editing. Past this, the Library suggests removing the "
           "ones you're done with."));
    limit->setValue(static_cast<int>(m_shared->settings().localCopiesGb.value_or(library::LocalCopiesGb)));
    connect(limit, &QSpinBox::valueChanged, this, [this](int gb) {
        const auto value = static_cast<std::uint32_t>(gb);
        if (m_shared->settings().localCopiesGb.value_or(library::LocalCopiesGb) != value) {
            (void)m_shared->update([&](AppSettings &s) { s.localCopiesGb = value; });
        }
    });
    form->addRow(tr("Suggest removing local copies past:"), limit);

    const bool laptop = library::power::hasBattery();
    auto *previews = new QComboBox(page);
    previews->addItems(
        {laptop ? tr("Automatic (here: only when needed)") : tr("Automatic (here: in the background)"),
            tr("In the background"), tr("Only when needed")});
    previews->setToolTip(tr(
        "Previews are the small copies of NAS clips that timing and auto-place read. They're kept on the "
        "NAS, so "
        "each is made once for every machine. In the background, this machine makes the missing ones after "
        "each "
        "scan, newest first, paused while on battery. Only when needed: when a clip is timed or auto-placed. "
        "Automatic is in the background, except on a machine with a battery."));
    const auto background = m_shared->settings().previewsInBackground;
    previews->setCurrentIndex(!background ? 0 : (*background ? 1 : 2));
    connect(previews, &QComboBox::currentIndexChanged, this, [this](int i) {
        const std::optional<bool> choice = i == 1 ? std::optional(true)
            : i == 2                              ? std::optional(false)
                                                  : std::nullopt;
        if (m_shared->settings().previewsInBackground != choice) {
            (void)m_shared->update([&](AppSettings &s) { s.previewsInBackground = choice; });
        }
    });
    form->addRow(tr("Make missing previews:"), previews);
    layout->addLayout(form);
    layout->addStretch(1);
    return page;
}

QWidget *SettingsDialog::resolvePage()
{
    auto *page = new QWidget(this);
    auto *layout = column(page);
    layout->addWidget(
        help(tr("Ghost Run reaches Resolve through its scripting API: Resolve Studio, running, with "
                "Preferences > System > General > External scripting using set to Local."),
            page));
    auto *form = new QFormLayout;
    auto *container = new QLineEdit(m_shared->settings().resolveContainer.value_or(QString()), page);
    container->setPlaceholderText(QStringLiteral("davincibox"));
    container->setClearButtonEnabled(true);
    connect(container, &QLineEdit::editingFinished, this, [this, container] {
        const QString text = container->text().trimmed();
        const std::optional<QString> value = text.isEmpty() ? std::nullopt : std::optional(text);
        if (m_shared->settings().resolveContainer != value) {
            (void)m_shared->update([&](AppSettings &s) { s.resolveContainer = value; });
        }
    });
    form->addRow(tr("Distrobox Resolve is in:"), container);
    auto *database = new QLineEdit(m_shared->settings().resolveDatabase.value_or(QString()), page);
    database->setPlaceholderText(tr("Find it"));
    database->setClearButtonEnabled(true);
    database->setToolTip(tr("The Videos page lists Resolve's projects from its database on the shared "
                            "catalog's server, read only"));
    connect(database, &QLineEdit::editingFinished, this, [this, database] {
        const QString text = database->text().trimmed();
        const std::optional<QString> value = text.isEmpty() ? std::nullopt : std::optional(text);
        if (m_shared->settings().resolveDatabase != value) {
            (void)m_shared->update([&](AppSettings &s) { s.resolveDatabase = value; });
        }
    });
    form->addRow(tr("Resolve's project database:"), database);
    layout->addLayout(form);
    layout->addStretch(1);
    return page;
}

} // namespace ghostrun::app
