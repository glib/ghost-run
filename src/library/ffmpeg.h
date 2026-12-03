#pragma once

// Running ffmpeg for the library's media work (was `proxy::run` and the
// `Command::new("ffmpeg")` calls in crates/library): on PATH, dying with this
// process, stopped by a Cancel.

#include "base/error.h"
#include "library/scan.h"

#include <QByteArray>
#include <QStringList>
#include <functional>
#include <optional>

namespace ghostrun::library::ffmpeg {

/// Runs ffmpeg with `args` (which write `-progress pipe:1`), reporting the
/// share of `total` frames done; kills it when `cancel` is set. Errors are
/// "cancelled" or "ffmpeg failed: <its message>".
Result<void> run(const QStringList &args, std::optional<std::int64_t> total, const Cancel &cancel,
    const std::function<void(double)> &progress);

struct Output {
    bool ok = false;
    QByteArray out;
    QByteArray err;
};
/// Runs `program` (ffmpeg, ffprobe) with `args` to the end, stdin closed;
/// fails only when it can't be started ("could not run ffmpeg").
Result<Output> output(const QString &program, const QStringList &args);

/// Removes a file, ignoring errors (Rust's `let _ = remove_file(…)`).
void removeFile(const QString &path);
/// Renames `from` to `to`, replacing it; errors read "writing <to>: …".
Result<void> rename(const QString &from, const QString &to);
/// Creates `dir` and its parents; errors read "creating <dir>: …".
Result<void> createDirAll(const QString &dir);

} // namespace ghostrun::library::ffmpeg
