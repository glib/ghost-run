#pragma once

// Courses, runs and timing results. Field names and meaning follow the YAML
// database (schema v2), which every earlier tool reads and writes too.

#include "base/error.h"
#include "timer/value.h"

#include <QString>
#include <cstdint>
#include <map>
#include <optional>
#include <vector>

namespace ghostrun::timer {

inline constexpr std::int64_t SchemaVersion = 2;

struct Course {
    QString id;
    QString name;
    std::int64_t sectorCount = 0;

    static Result<Course> fromValue(const Value &value);
    [[nodiscard]] Value toValue() const;
    bool operator==(const Course &) const = default;
};

/// Marker frames by name (`Start`, `S1`…, `Finish`), sorted by name.
using MarkerFrames = std::map<QString, std::int64_t>;

struct RawMarker {
    QString name;
    std::int64_t frame = 0;
    bool operator==(const RawMarker &) const = default;
};

/// Validated timing markers for one course: exactly `Start`, `S1`…`S(N-1)`,
/// `Finish`, in increasing frame order.
struct MarkerSnapshot {
    MarkerFrames frames;
    bool operator==(const MarkerSnapshot &) const = default;
};

struct SectorTiming {
    std::int64_t sector = 0;
    QString startMarker;
    QString endMarker;
    std::int64_t startFrame = 0;
    std::int64_t endFrame = 0;
    std::int64_t durationFrames = 0;
    double durationSeconds = 0;
    bool operator==(const SectorTiming &) const = default;
};

struct TimingResult {
    std::vector<SectorTiming> sectors;
    std::int64_t lapFrames = 0;
    double lapSeconds = 0;
    bool operator==(const TimingResult &) const = default;
};

struct RunRecord {
    QString id;
    QString courseId;
    QString date;
    QString filename;
    double sourceFps = 0;
    MarkerFrames markerFrames;
    std::optional<QString> captureTime;
    std::optional<QString> captureTimeSource;
    std::optional<QString> sourcePath;
    std::optional<QString> clipId;
    std::optional<QString> fingerprint;
    bool committed = true;
    bool ignored = false;
    std::optional<QString> committedAt;
    Mapping metadata;

    /// A committed, not-ignored run with only the required fields set.
    static RunRecord make(QString id, QString courseId, QString date, QString filename, double sourceFps,
        MarkerFrames markerFrames);
    /// Reads a run like the Python tool's `RunRecord.from_dict`: a missing
    /// date is today, and a missing capture time falls back to the date.
    static Result<RunRecord> fromValue(const Value &value);
    /// Writes a run in the Python tool's `to_dict` field order.
    [[nodiscard]] Value toValue() const;
    bool operator==(const RunRecord &) const = default;
};

/// Today in this computer's zone, `YYYY-MM-DD`.
QString localToday();
/// The current time as UTC `YYYY-MM-DDTHH:MM:SSZ`.
QString utcTimestamp();

/// `S<n>` and friends.
inline QString sectorStartMarker(std::int64_t sector)
{
    return sector == 1 ? QStringLiteral("Start") : QStringLiteral("S%1").arg(sector - 1);
}
inline QString sectorEndMarker(std::int64_t sector, std::int64_t count)
{
    return sector == count ? QStringLiteral("Finish") : QStringLiteral("S%1").arg(sector);
}

} // namespace ghostrun::timer
