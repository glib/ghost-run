#pragma once

// Writing frames to video with ffmpeg (ProRes 4444 with alpha), reading a
// source clip's size, rate and timecode with ffprobe, and timecode maths so
// the overlay can carry the clip's timecode (Resolve can then line it up by
// timecode, however the clip is trimmed). Was crates/timer-render/src/encode.rs.

#include "base/error.h"
#include "render/process.h"

#include <QString>
#include <cstdint>
#include <optional>
#include <tuple>

namespace ghostrun::render {

/// Error kinds (`Error::kind`) from this module and job.h.
enum EncodeErrorKind {
    SpawnError = 200, // could not run ffmpeg/ffprobe
    FailedError, // it ran and failed
    ProbeError, // could not read the source clip
    TimecodeError,
    FrameRateError, // the run's fps isn't the clip's
    IoError,
    CancelledError,
};

/// A frame rate as a fraction, so 59.94 is exactly 60000/1001.
struct FrameRate {
    std::uint32_t num = 0;
    std::uint32_t den = 1;

    /// The exact rate a camera's nominal rate stands for: 29.97 → 30000/1001.
    static FrameRate fromFps(double fps);
    /// `"60000/1001"`, as ffprobe prints rates.
    static std::optional<FrameRate> parse(const QString &s);
    [[nodiscard]] double fps() const { return double(num) / double(den); }
    /// Frames per timecode second: 30 for 29.97.
    [[nodiscard]] std::uint32_t nominal() const;
    [[nodiscard]] QString arg() const { return QStringLiteral("%1/%2").arg(num).arg(den); }
    bool operator==(const FrameRate &) const = default;
};

/// `HH:MM:SS:FF`, or `HH:MM:SS;FF` for drop-frame (29.97, 59.94).
struct Timecode {
    /// Frames since 00:00:00:00.
    std::int64_t frames = 0;
    bool dropFrame = false;

    static Result<Timecode> parse(const QString &s, FrameRate rate);
    [[nodiscard]] Timecode plus(std::int64_t n) const;
    [[nodiscard]] QString format(FrameRate rate) const;
    bool operator==(const Timecode &) const = default;
};

/// How to split a render across ffmpeg processes.
struct Plan {
    /// ffmpeg processes, each encoding its own stretch of frames.
    std::size_t jobs = 1;
    /// Encoder threads in each.
    std::size_t threads = 1;
    bool operator==(const Plan &) const = default;
};

/// The plan for `width × height` ProRes on this machine (see `planFor`).
Plan plan(std::uint32_t width, std::uint32_t height);

/// The most encoding that the processes' pad steps can feed, within `cores`
/// threads and half the `available` memory: each process takes about ten
/// frames' worth (about 660 MB at 4K) and each thread three and a half (about
/// 230 MB), so memory, not speed, is what can run a machine out. Running four
/// processes of four threads once took an 8 GB box down.
Plan planFor(
    std::uint32_t width, std::uint32_t height, std::size_t cores, std::optional<std::uint64_t> available);

/// What the overlay needs to know about the clip it goes over.
struct SourceInfo {
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    FrameRate rate;
    std::optional<std::int64_t> frames;
    std::optional<QString> timecode;
};

Result<SourceInfo> probe(const QString &path);

/// Where and how `Encoder` writes.
struct Output {
    QString path;
    /// The video's frame size.
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    /// Where the frames written go in it (x, y, width, height); the rest of
    /// each frame is transparent. Sending only the part that changes keeps
    /// the pipe, colour conversion and memory small.
    std::tuple<std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t> region;
    FrameRate rate;
    /// The first frame's timecode, in a `.mov`.
    std::optional<QString> timecode;
    /// The first frame's number, in an image sequence (`frame_%05d.png`).
    std::int64_t first = 0;
    /// Encoder threads (see `plan`).
    std::size_t threads = 1;
};

/// The ffmpeg arguments `Encoder` runs with.
QStringList encoderArgs(const Output &out);

/// An ffmpeg process taking raw RGBA frames on stdin.
class Encoder {
public:
    /// Starts writing: ProRes 4444 with alpha for `.mov`, else whatever ffmpeg
    /// picks for the extension (e.g. `frame_%05d.png`).
    static Result<Encoder> start(const Output &out);
    /// One region-sized RGBA frame.
    Result<void> writeFrame(const QByteArray &rgba);
    Result<void> finish();

private:
    std::optional<Process> m_process;
    qsizetype m_frameBytes = 0;
};

/// Joins `.mov` parts into `out` without re-encoding (ProRes frames stand
/// alone, so this is lossless), giving the result `timecode`.
Result<void> concat(const QStringList &parts, const QString &out, const std::optional<QString> &timecode);

} // namespace ghostrun::render
