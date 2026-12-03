#pragma once

// FFmpeg and ffprobe, supervised (was the process half of crates/ingest/src/media.rs).

#include "ingest/fd.h"
#include "ingest/model.h"

#include <QByteArray>
#include <chrono>

namespace ghostrun::ingest::media {

/// Locate the media tools shipped with an installation before consulting PATH.
/// `GHOST_RUN_FFMPEG_DIR` (or the older `RESOLVE_INGEST_FFMPEG_DIR`) is useful
/// for portable installs and development.
QString toolPath(const QString &tool);

struct ProcessOutput {
    QByteArray stdoutText;
    QString stderrText;
};

/// Where a process's `out_time_us=` progress goes.
struct ProgressTarget {
    Events events;
    std::size_t index = 0;
    QString stage;
    double duration = 0;
};

/// Runs `tool` to completion. The child inherits only `files`, and `lock`
/// (the journal's, so recovery can't race a child that is still exiting);
/// it dies with this process. Cancel (or `timeout`) stops it: SIGTERM, then
/// SIGKILL after 2 s.
Result<ProcessOutput> process(const QString &tool, const QStringList &args,
    const std::vector<const Fd *> &files, std::optional<int> lock, const Cancel &cancel,
    const std::optional<ProgressTarget> &progress = std::nullopt,
    std::optional<std::chrono::milliseconds> timeout = std::nullopt);

/// The descriptor's path for a child: "/proc/self/fd/7".
QString fdPath(const Fd &file);
Result<Probe> probe(const Fd &file, std::optional<int> lock, const Cancel &cancel);
/// The first line of `ffmpeg -version`, once FFmpeg is known to have what conversion needs.
Result<QString> checkTools(const Cancel &cancel);
/// Writes the editing copy of `input` to `output`; FFmpeg's diagnostics.
Result<QString> convert(const Fd &input, const Fd &output, const Probe &expected, int lock,
    const Cancel &cancel, const Events &events, std::size_t index);
/// Decodes every audio and video stream, failing on any error.
Result<QString> decode(const Fd &file, const Probe &probe, int lock, const Cancel &cancel,
    const Events &events, std::size_t index);

} // namespace ghostrun::ingest::media
