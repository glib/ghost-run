#include "ingest/errors.h"

#include <cerrno>

namespace ghostrun::ingest {

QString nextStep(Category category)
{
    switch (category) {
    case Category::SourceChanged:
        return QStringLiteral("Source removed or changed. Reconnect the card or rescan for a new batch.");
    case Category::DestinationUnavailable:
        return QStringLiteral("Destination unavailable. Reconnect the expected share, then retry.");
    case Category::PermissionDenied:
        return QStringLiteral("Permission denied. Check folder permissions before retrying.");
    case Category::InsufficientSpace:
        return QStringLiteral("Insufficient space. Free space or increase the share quota, then retry.");
    case Category::Conflict:
        return QStringLiteral(
            "Existing-file conflict. Preserve both files and choose a new batch; no file was overwritten.");
    case Category::ChecksumMismatch:
        return QStringLiteral("Checksum mismatch. Investigate the source and storage before retrying.");
    case Category::MalformedMedia:
        return QStringLiteral("Malformed media. Keep the original; try Archive only or another media tool.");
    case Category::MissingTool:
        return QStringLiteral("Missing tool or codec. Install a suitable FFmpeg build, then retry.");
    case Category::Conversion:
        return QStringLiteral("Conversion failed. Inspect details for unsupported streams or damaged media.");
    case Category::Verification:
        return QStringLiteral(
            "Verification failed. The editing copy is incomplete; inspect details and retry.");
    case Category::TransientIo:
        break;
    }
    return QStringLiteral("Temporary I/O failure. Waiting briefly before a bounded retry.");
}

Category classify(const Error &error)
{
    const QString text = error.message.toLower();
    const auto has = [&](const char *s) { return text.contains(QLatin1String(s)); };
    if (has("source changed") || has("source removed") || has("source unavailable")) {
        return Category::SourceChanged;
    }
    if (has("share") && (has("unavailable") || has("changed") || has("absent"))) {
        return Category::DestinationUnavailable;
    }
    switch (error.os) {
    case ENOSPC:
    case EDQUOT:
        return Category::InsufficientSpace;
    case ESTALE:
    case ENODEV:
    case ENOTCONN:
    case EHOSTDOWN:
    case EHOSTUNREACH:
        return Category::DestinationUnavailable;
    // Rust's io::ErrorKind for these.
    case EACCES:
    case EPERM:
        return Category::PermissionDenied;
    case EEXIST:
        return Category::Conflict;
    case EINTR:
    case ETIMEDOUT:
    case ECONNRESET:
    case EAGAIN:
        return Category::TransientIo;
    default:
        break;
    }
    if (has("checksum mismatch")) {
        return Category::ChecksumMismatch;
    }
    if (has("insufficient")) {
        return Category::InsufficientSpace;
    }
    if (has("conflict") || has("existing archive") || has("existing editing")) {
        return Category::Conflict;
    }
    if (has("cannot start") || has("lacks")) {
        return Category::MissingTool;
    }
    if (has("ffprobe failed") || has("no media")) {
        return Category::MalformedMedia;
    }
    if (has("ffmpeg failed")) {
        return Category::Conversion;
    }
    return Category::Verification;
}

} // namespace ghostrun::ingest
