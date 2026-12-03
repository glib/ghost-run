#include "ingest/diagnostics.h"

#include "ingest/fd.h"

#include <fcntl.h>

namespace ghostrun::ingest::diagnostics {

Result<void> exportReport(const Batch &batch, const QString &path)
{
    // Reports never overwrite an existing file, and include bounded per-attempt diagnostics.
    auto file = Fd::open(path, O_WRONLY | O_CREAT | O_EXCL, 0666);
    if (!file) {
        return std::unexpected(file.error());
    }
    if (auto r = file->writeAll(toJson(batch).pretty()); !r) {
        return r;
    }
    return file->sync();
}

QString humanBytes(std::uint64_t bytes)
{
    const auto b = static_cast<double>(bytes);
    if (bytes >= 1024ULL * 1024 * 1024) {
        return QStringLiteral("%1 GiB").arg(b / (1024. * 1024. * 1024.), 0, 'f', 1);
    }
    if (bytes >= 1024ULL * 1024) {
        return QStringLiteral("%1 MiB").arg(b / (1024. * 1024.), 0, 'f', 1);
    }
    if (bytes >= 1024) {
        return QStringLiteral("%1 KiB").arg(b / 1024., 0, 'f', 1);
    }
    return QStringLiteral("%1 B").arg(bytes);
}

} // namespace ghostrun::ingest::diagnostics
