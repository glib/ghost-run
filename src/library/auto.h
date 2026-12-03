#pragma once

// Auto-markers in the app (was crates/library/src/auto.rs): each course has
// a reference run (one chosen by hand, else its best lap whose clip can be
// found); a clip's markers are placed by lining its footage up with the
// reference's (`align::align`), and the course a clip is from is the one
// whose reference matches it best. Footage is read from proxies when there
// are any, and decoded frames are cached.

#include "base/error.h"
#include "library/store.h"
#include "timer/database.h"
#include "timer/models.h"

#include <QString>
#include <QStringList>
#include <map>
#include <optional>
#include <vector>

namespace ghostrun::library::automarkers {

/// A placed marker less sure than this is worth checking by eye.
inline constexpr double CheckBelow = 0.3;
/// A match this poor or worse means the run probably isn't in the clip.
inline constexpr double PoorMatch = 0.5;

/// A course's reference: a run with its markers, and the footage to read.
struct Reference {
    QString courseId;
    QString runId;
    double lapSeconds = 0;
    /// The file read: the run's clip's proxy, preview or local copy, else the clip.
    QString footage;
    /// Marker name → frame, in order along the course.
    std::vector<std::pair<QString, std::int64_t>> markers;
    /// Chosen by hand (rather than the best lap with footage).
    bool chosen = false;
    bool operator==(const Reference &) const = default;
};

/// Markers placed in a clip from a course's reference.
struct Placement {
    QString courseId;
    QString referenceRun;
    timer::MarkerFrames markers;
    std::map<QString, double> confidence;
    /// 0 is identical footage, 1 unrelated (see `PoorMatch`).
    double matchCost = 0;

    /// Markers worth checking by eye, in course order.
    [[nodiscard]] QStringList toCheck() const;
    /// "good", "fair" or "poor".
    [[nodiscard]] QString quality() const;
    bool operator==(const Placement &) const = default;
};

/// The file to read a clip's frames from (`Clip::framesFrom`).
QString footage(const Clip &clip);
/// The library clip a stored run was timed on: its source path if that's
/// still there (also through links), else a clip with the run's file name.
std::optional<Clip> runClip(const timer::RunRecord &run, const std::vector<Clip> &clips);
/// `course`'s reference: the run chosen for it if its footage can be found,
/// else the fastest counted run whose footage can be.
Result<std::optional<Reference>> reference(const timer::TimerDatabase &db, const timer::Course &course,
    Library &library, const std::vector<Clip> &clips);
/// Every course's reference.
Result<std::vector<Reference>> references(
    const timer::TimerDatabase &db, Library &library, const std::vector<Clip> &clips);
/// Places `reference`'s markers in the clip whose frames are in `footage`.
Result<Placement> place(
    const Reference &reference, const QString &footage, const std::optional<QString> &cache);
/// Places the clip against every reference; best match first.
Result<std::vector<Placement>> matchCourses(
    const std::vector<Reference> &references, const QString &footage, const std::optional<QString> &cache);
/// Where decoded frames are cached: the same place as `rtimer auto-markers`.
std::optional<QString> cacheDir();

} // namespace ghostrun::library::automarkers
