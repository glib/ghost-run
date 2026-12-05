#pragma once

// The Inbox page (was crates/app/src/import_page.rs): camera card in,
// originals verified on the NAS, editing copies made, and a plain answer at
// the end. Cards are found from the mount table every couple of seconds
// (`ingest::cards`), so a card is picked up however often it's reinserted; a
// folder can be imported instead. The card's clips are listed by recording
// day with thumbnails, and clips the import journal already verified on the
// NAS (same path on the card, size and time; still there) are marked and
// left out. One button plans and runs the batch (importworker.h); each clip
// shows how far it has got, and the end says whether the card is safe to
// wipe. The old History and recovery window isn't here (decision 0010).

#include "app/importstate.h"
#include "app/importworker.h"
#include "app/libraryworker.h"
#include "app/page.h"
#include "app/runner.h"

#include <QHash>
#include <QStringList>
#include <QWidget>
#include <memory>
#include <vector>

class KMessageWidget;
class QAction;
class QButtonGroup;
class QCheckBox;
class QHBoxLayout;
class QLabel;
class QProgressBar;
class QPushButton;
class QStackedWidget;
class QTimer;
class QToolButton;
class QVBoxLayout;

namespace ghostrun::app {

class Shared;

class ImportPage : public QWidget, public Page {
    Q_OBJECT

public:
    [[nodiscard]] QList<QAction *> toolbarActions() const override;
    [[nodiscard]] bool canReload() const override;
    void reloadPage() override;
    bool findInPage() override;

    explicit ImportPage(Shared *shared, QWidget *parent = nullptr);
    ~ImportPage() override;
    ImportPage(const ImportPage &) = delete;
    ImportPage &operator=(const ImportPage &) = delete;
    ImportPage(ImportPage &&) = delete;
    ImportPage &operator=(ImportPage &&) = delete;

    [[nodiscard]] const importpage::State &state() const { return m_state; }
    /// The footer's words.
    [[nodiscard]] QString summary() const;
    /// The result over the list, if one is showing.
    [[nodiscard]] QString result() const;
    /// A listed clip's status ("New", "On the NAS", "Done ✓"…).
    [[nodiscard]] QString clipStatus(const QString &relative) const;
    /// Lists a card's or folder's clips.
    void scan(const QString &source);
    /// Ticks or unticks a listed clip.
    void tick(const QString &relative, bool on);
    /// Keeps a ticked clip's local copy after the import.
    void keepHere(const QString &relative, bool on);
    /// Imports the ticked clips.
    void startImport();

Q_SIGNALS:
    /// "Change…" or "Settings…": the window opens Settings.
    void wantSettings();

private:
    struct Row {
        QCheckBox *check = nullptr;
        QLabel *thumb = nullptr;
        QLabel *status = nullptr;
        QCheckBox *keep = nullptr;
    };
    /// A day's heading, which ticks its new clips.
    struct Day {
        QCheckBox *box = nullptr;
        QStringList clips;
    };

    void build();
    void pollCards();
    void pollEvents();
    void begin(importpage::Busy busy);
    void chooseFolder();
    void scanned(importpage::Scanned scanned);
    void imported(Result<importpage::Imported> result);
    void failed(const QString &why);
    void retry();
    /// Posts the batch, once planned, to the page.
    std::function<void(const ingest::Batch &)> startedReporter();
    /// Posts the settling's progress to the page.
    importpage::Settling settlingReporter();
    void openNasFolder();
    void fill();
    QWidget *clipRow(const ingest::Candidate &clip);
    void updateProgress();
    void refresh();
    void fillSources();
    void syncKeeps();
    void thumbReady(const QString &path, const QString &png);
    /// Runs `job` on the worker with a fresh cancel.
    void work(std::function<void(const ingest::Cancel &)> job);

    Shared *m_shared;
    importpage::State m_state;
    std::unique_ptr<Runner> m_runner;
    std::unique_ptr<librarypage::Maker> m_thumbs;
    ingest::Cancel m_cancel;
    ingest::Events m_events;
    QHash<QString, Row> m_rows;
    std::vector<Day> m_days;
    /// Set while the rows follow the state, so that isn't taken as a click.
    bool m_syncing = false;

    QLabel *m_where = nullptr;
    KMessageWidget *m_setup = nullptr;
    QHBoxLayout *m_sources = nullptr;
    QButtonGroup *m_cardGroup = nullptr;
    QStackedWidget *m_views = nullptr;
    QWidget *m_empty = nullptr;
    QWidget *m_listArea = nullptr;
    KMessageWidget *m_result = nullptr;
    QAction *m_retry = nullptr;
    QAction *m_openNas = nullptr;
    QAction *m_showLibrary = nullptr;
    QVBoxLayout *m_list = nullptr;
    QLabel *m_summary = nullptr;
    QCheckBox *m_keepAll = nullptr;
    QAction *m_importAction = nullptr;
    QAction *m_stopAction = nullptr;
    QAction *m_fromFolder = nullptr;
    QAction *m_destinations = nullptr;
    QAction *m_separator = nullptr;
    QProgressBar *m_progress = nullptr;
    QTimer *m_eventTimer = nullptr;
    QTimer *m_cardTimer = nullptr;
};

} // namespace ghostrun::app
