#pragma once

// The Videos page (decision 0005; was crates/app/src/videos_page.rs): the
// videos in the catalog (`library::videos`), newest first, and the one
// picked: its title, status (planned, in Resolve, published), YouTube link
// and date, the Resolve project it was built as, and its clips and cards in
// order, each clip with a caption and, when it's a timed run, a Timer switch
// (its overlay goes over the timed part). Build in Resolve hands it to the
// jobs drawer (`Shared::buildVideo`).
//
// Clips are added from the Library (Organise → Add to video…), a kind makes
// a whole video from a run, course, tag, collection, ride or feature (New
// video…), or the timeline open in Resolve is linked (Link open timeline).
// Read back records what the final timeline uses; setting a video to
// Published reads it back if it was built, then offers to remove the local
// copies of its clips that no unfinished video needs (Remove local copies…
// does the same any time). Resolve's projects, Bring back footage and Open
// in Resolve come with the rest of step 14.

#include "app/librarystate.h"
#include "app/resolvebridge.h"
#include "app/runner.h"
#include "library/store.h"
#include "library/videos.h"

#include <QHash>
#include <QWidget>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <vector>

class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;
class QScrollArea;
class QStackedWidget;
class QToolButton;

namespace ghostrun::app {

class Shared;

class VideosPage : public QWidget {
    Q_OBJECT

public:
    explicit VideosPage(Shared *shared, QWidget *parent = nullptr);
    ~VideosPage() override;
    VideosPage(const VideosPage &) = delete;
    VideosPage &operator=(const VideosPage &) = delete;
    VideosPage(VideosPage &&) = delete;
    VideosPage &operator=(VideosPage &&) = delete;

    /// Reads the videos, clips and runs again, and shows them.
    void reload();
    /// The list's rows: each video's title and the line under it.
    [[nodiscard]] QStringList listed() const;
    [[nodiscard]] std::optional<std::int64_t> selected() const { return m_selected; }
    /// Shows this video.
    void select(std::int64_t id);
    /// Narrows the list to what matches.
    void setSearch(const QString &text);

    /// Edits to the video shown, saved at once.
    void setTitle(const QString &title);
    void setStatus(library::videos::Status status);
    void setLink(const QString &link);
    /// Sets the date it was published (YYYY-MM-DD; empty clears it).
    void setPublished(const QString &date);
    void moveItem(std::size_t index, int by);
    void removeItem(std::size_t index);
    void setCaption(std::size_t index, const QString &caption);
    void setTimer(std::size_t index, bool on);
    void setCard(std::size_t index, const library::videos::Card &card);
    /// Makes a video: of the clips picked later in the Library with no kind,
    /// else kind `kindId` made of `input`; named `title` (the kind's own
    /// title when empty). Its id, or why not (said in the footer too).
    Result<std::int64_t> make(
        const QString &title, const std::optional<QString> &kindId, const QString &input);
    /// Deletes the video shown (Delete video… asks first).
    void deleteShown();

    /// The words showing: the footer, the In Resolve line, each item's
    /// title and line.
    [[nodiscard]] QString status() const;
    [[nodiscard]] QString resolveLine() const;
    [[nodiscard]] QStringList items() const;

private:
    struct Reply;

    void build();
    void fillList();
    void showDetail();
    QWidget *itemRow(const library::videos::Video &video, std::size_t index, QWidget *parent);
    void save(const std::function<void(library::videos::Video &)> &edit);
    void saveItems(const std::function<void(std::vector<library::videos::Item> &)> &edit);
    [[nodiscard]] const library::videos::Video *shown() const;
    [[nodiscard]] library::videos::Video *shownForEdit();
    void newVideoDialog();
    void editCard(std::size_t index, const library::videos::Card &card);
    void editCaption(std::size_t index, const QString &current);
    void askDelete();
    void withBridge(const QString &doing, std::function<Reply(const resolve::Bridge &)> work);
    void handle(const Reply &reply);
    void readBack(std::int64_t id, bool thenFree);
    void published();
    void offerToFree(std::vector<library::Clip> clips, const QString &note);
    void linkOpenTimeline();
    void say(const QString &text);

    Shared *m_shared;
    std::vector<library::videos::Video> m_videos;
    library::videos::Usage m_usage;
    /// Videos whose usage was read from their timeline.
    std::set<std::int64_t> m_readBack;
    /// Kind id → its name.
    QHash<QString, QString> m_kinds;
    /// Clip key → the clip as catalogued.
    QHash<QString, library::Clip> m_clips;
    /// Lower-case clip name (`runKey`) → its counted run.
    QHash<QString, librarypage::RunInfo> m_runs;
    std::optional<std::int64_t> m_selected;
    /// What the search box says, in lower case.
    QString m_search;
    /// A bridge call or removal is running.
    bool m_busy = false;
    /// Set while the list follows the state, so that isn't taken as a click.
    bool m_filling = false;
    /// For the bridge and removing local copies; made when first needed.
    std::unique_ptr<Runner> m_runner;

    QListWidget *m_list = nullptr;
    QStackedWidget *m_stack = nullptr;
    QScrollArea *m_scroll = nullptr;
    QWidget *m_bar = nullptr;
    QToolButton *m_resolveMenu = nullptr;
    QLabel *m_resolveLine = nullptr;
    QLabel *m_status = nullptr;
};

} // namespace ghostrun::app
