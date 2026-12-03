#pragma once

// The app's settings (was crates/app/src/settings_dialog.rs): appearance,
// footage folders, the run database and other files, overlays, where imports
// go and DaVinci Resolve. Each change is saved as it's made, as before.
// Sharing the catalog, Strava and updates join it with step 15 of decision
// 0010.

#include <KPageDialog>
#include <QString>
#include <optional>
#include <utility>
#include <vector>

namespace ghostrun::app {

class Shared;

/// The warning shown when other machines sharing the catalog keep their
/// local copies somewhere else than `local` (#77), if any does.
std::optional<QString> rootsWarningText(
    const std::optional<QString> &local, const std::vector<std::pair<QString, QString>> &others);

class SettingsDialog : public KPageDialog {
    Q_OBJECT

public:
    explicit SettingsDialog(Shared *shared, QWidget *parent = nullptr);

    /// Asks for a folder and adds it to the footage folders.
    static void addFolder(Shared *shared, QWidget *parent);
    /// Asks for the run database: an existing one, or (`create`) a new file name.
    static void chooseDatabase(Shared *shared, QWidget *parent, bool create);

private:
    QWidget *appearancePage();
    QWidget *footagePage();
    QWidget *filesPage();
    QWidget *overlaysPage();
    QWidget *importPage();
    QWidget *resolvePage();

    Shared *m_shared;
};

} // namespace ghostrun::app
