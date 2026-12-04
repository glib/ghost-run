#pragma once

// The overlay render queue (was in crates/app/src/output_page.rs): runs sent
// from the Library or Tracks, or every counted run whose overlay is missing
// or out of date, rendered one at a time (`render::job`) beside their clips
// or in the overlay folder, each recorded in the library with where it lines
// up. The jobs drawer shows the queue; this is its logic and the render
// itself, without widgets.

#include "base/error.h"
#include "library/settings.h"
#include "library/store.h"
#include "timer/database.h"
#include "timer/overlay.h"

#include <QHash>
#include <QString>
#include <atomic>
#include <functional>
#include <optional>
#include <vector>

namespace ghostrun::app::renders {

enum class Status : std::uint8_t { Queued, Rendering, Done, Failed, Stopped };

struct Item {
    QString runId;
    /// The course's name, if the run was found.
    QString course;
    std::optional<QString> clip;
    std::optional<QString> out;
    Status status = Status::Queued;
    /// How far a render has got.
    double fraction = 0;
    /// Where a finished overlay starts, or why it failed.
    QString detail;
};

/// Adds `ids` to the queue (once each), waiting; ones already there wait
/// again unless rendering.
void queue(std::vector<Item> &items, const QStringList &ids, const std::optional<timer::TimerDatabase> &db);
/// What a run's overlay is checked against: its markers' fingerprint, with
/// the ghost or without.
QString wantedFingerprint(const timer::RunRecord &run, bool ghost);
/// Whether a render is still there and of the run as it is now.
bool isCurrent(const library::Rendered &done, const timer::RunRecord &run, bool ghost);
/// Counted runs whose overlay is missing or out of date.
QStringList unrendered(
    const timer::TimerDatabase &db, const QHash<QString, library::Rendered> &renders, bool ghost);
/// `ids` split into those with an up-to-date overlay and those to render.
std::pair<std::vector<library::Rendered>, QStringList> splitRendered(const QStringList &ids,
    const timer::TimerDatabase &db, const QHash<QString, library::Rendered> &renders, bool ghost);
/// "2 rendered, 1 failed, 3 waiting." (empty for none).
QString summary(const std::vector<Item> &items);
/// The sidebar's part: "2 to render", "1 failed", "3 done" or nothing.
QString activityText(const std::vector<Item> &items);
/// What overlays compare with and where they go.
QString folderText(const library::AppSettings &settings);
/// A row's line under its title: the clip's name and the status.
QString itemText(const Item &item);
/// "Starts at clip frame N (timecode T)".
QString startsAt(const library::Rendered &rendered);

/// A run made ready to render.
struct Job {
    QString runId;
    timer::OverlayPayload payload;
    QString clip;
    QString out;
    QString fingerprint;
    bool ghost = false;
};
/// The run's payload, its clip and where its overlay goes.
Result<Job> prepare(const library::AppSettings &settings, const QString &runId);
/// Renders a job and records it in the library; `progress` gets the fraction done.
Result<library::Rendered> render(
    const Job &job, const std::atomic<bool> &cancel, const std::function<void(double)> &progress);

} // namespace ghostrun::app::renders
