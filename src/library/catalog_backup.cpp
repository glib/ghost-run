#include "library/catalog_backup.h"

#include "ingest/fd.h"
#include "ingest/paths.h"
#include "library/machine.h"

#include <QDir>
#include <QFileInfo>
#include <QRegularExpression>
#include <algorithm>
#include <cerrno>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <fcntl.h>
#include <memory>
#include <mutex>
#include <span>
#include <thread>
#include <unistd.h>

namespace ghostrun::library::catalog_backup {

namespace paths = ingest::paths;
using ingest::Fd;

namespace {

/// What the share's thread has finished, for the caller to wait on.
struct Outcomes {
    std::mutex mutex;
    std::condition_variable changed;
    std::deque<std::pair<QString, Result<QString>>> done;
};

void removeFile(const QString &path)
{
    (void)::unlink(QFile::encodeName(path).constData());
}

QStringList names(const QString &dir)
{
    return QDir(dir).entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
}

/// chrono's `NaiveDate` from "%Y-%m-%d".
std::optional<QDate> parseDate(const QString &text)
{
    static const QRegularExpression Re(QStringLiteral(R"(^(\d{4})-(\d{1,2})-(\d{1,2})$)"));
    const auto m = Re.match(text);
    if (!m.hasMatch()) {
        return std::nullopt;
    }
    const QDate d(m.captured(1).toInt(), m.captured(2).toInt(), m.captured(3).toInt());
    return d.isValid() ? std::optional<QDate>(d) : std::nullopt;
}

/// Removes temporary copies earlier runs left, once today's copies are in.
Result<void> removePartials(const QString &dir)
{
    for (const QString &name : names(dir)) {
        const bool ours
            = name.startsWith(QLatin1String(".library-")) || name.startsWith(QLatin1String(".timer_db-"));
        if (ours && name.endsWith(QLatin1String(".partial"))) {
            if (::unlink(QFile::encodeName(paths::join(dir, name)).constData()) != 0) {
                return std::unexpected(osError(errno));
            }
        }
    }
    return {};
}

/// Removes all but the newest `Keep` `<prefix>YYYY-MM-DD<suffix>` files
/// (another machine's `<kind><machine>-<date>` doesn't parse as a date after
/// a shorter prefix, so it's never counted).
Result<std::size_t> prune(const QString &dir, const QString &prefix, const QString &suffix)
{
    std::vector<std::pair<QDate, QString>> dated;
    for (const QString &name : names(dir)) {
        if (!name.startsWith(prefix) || !name.endsWith(suffix)
            || name.size() < prefix.size() + suffix.size()) {
            continue;
        }
        const QString date = name.mid(prefix.size(), name.size() - prefix.size() - suffix.size());
        if (const auto d = parseDate(date)) {
            dated.emplace_back(*d, paths::join(dir, name));
        }
    }
    std::ranges::sort(dated);
    const std::size_t extra = dated.size() > Keep ? dated.size() - Keep : 0;
    for (std::size_t i = 0; i < extra; ++i) {
        if (::unlink(QFile::encodeName(dated[i].second).constData()) != 0) {
            return std::unexpected(osError(errno));
        }
    }
    return extra;
}

} // namespace

QString folder(const QString &archive)
{
    return paths::join(archive, QStringLiteral(".ghost-run/backups"));
}

Result<Report> run(Library &library, const std::optional<QString> &runDatabase, const QString &archive,
    const QDate &today, const QString &staging)
{
    return runWith(library, runDatabase, archive, today, staging, machine::name(), ShareTimeout);
}

Result<Report> runWith(Library &library, const std::optional<QString> &runDatabase, const QString &archive,
    const QDate &today, const QString &staging, const QString &machine, std::chrono::milliseconds timeout)
{
    if (!QFileInfo(archive).isDir()) {
        return fail(QStringLiteral("the NAS archive %1 isn't there (is the share mounted?)").arg(archive));
    }
    const QString dir = folder(archive);
    if (!QDir().mkpath(dir)) {
        return fail(QStringLiteral("creating %1").arg(dir));
    }
    Report report;
    const QString day = today.toString(QStringLiteral("yyyy-MM-dd"));
    // (local file, name on the share)
    std::vector<std::pair<QString, QString>> copies;
    const QString libraryName = QStringLiteral("library-%1-%2.sqlite3").arg(machine, day);
    // A shared catalog is backed up where it's kept, not by each machine.
    if (!library.isShared() && !QFileInfo::exists(paths::join(dir, libraryName))) {
        const QString staged = paths::join(staging, libraryName);
        Result<void> made;
        if (!QDir().mkpath(staging)) {
            made = std::unexpected(context(osError(EEXIST), QStringLiteral("creating %1").arg(staging)));
        } else {
            removeFile(staged);
            made = library.copyTo(staged);
        }
        if (made) {
            copies.emplace_back(staged, libraryName);
        } else {
            report.failed << QStringLiteral("the library: ") + made.error().message;
        }
    }
    if (runDatabase && QFileInfo(*runDatabase).isFile()) {
        const QString name = QStringLiteral("timer_db-%1-%2.yaml").arg(machine, day);
        if (!QFileInfo::exists(paths::join(dir, name))) {
            copies.emplace_back(*runDatabase, name);
        }
    }

    // The share's part, on a thread of its own with a time limit.
    QStringList pending;
    for (const auto &c : copies) {
        pending << c.second;
    }
    auto outcomes = std::make_shared<Outcomes>();
    std::thread([outcomes, copies, dir] {
        for (const auto &[src, name] : copies) {
            auto result = copyChecked(src, dir, name);
            const std::scoped_lock lock(outcomes->mutex);
            outcomes->done.emplace_back(name, std::move(result));
            outcomes->changed.notify_all();
        }
    }).detach();
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    qsizetype done = 0;
    while (done < pending.size()) {
        std::unique_lock lock(outcomes->mutex);
        if (!outcomes->changed.wait_until(lock, deadline, [&] { return !outcomes->done.empty(); })) {
            report.failed << QStringLiteral("%1: the share didn't finish writing within %2 s")
                                 .arg(pending.mid(done).join(QStringLiteral(", ")))
                                 .arg(std::chrono::duration_cast<std::chrono::seconds>(timeout).count());
            break;
        }
        auto [name, result] = std::move(outcomes->done.front());
        outcomes->done.pop_front();
        lock.unlock();
        ++done;
        if (result) {
            report.written << *result;
        } else {
            report.failed << name + QStringLiteral(": ") + result.error().message;
        }
    }
    removeFile(paths::join(staging, libraryName));
    if (report.failed.isEmpty()) {
        for (const auto &[kind, suffix] :
            {std::pair {"library-", ".sqlite3"}, std::pair {"timer_db-", ".yaml"}}) {
            const QString k = QLatin1StringView(kind).toString();
            const QString s = QLatin1StringView(suffix).toString();
            GR_LET(mine, prune(dir, k + machine + QLatin1Char('-'), s));
            GR_LET(old, prune(dir, k, s));
            report.removed += mine + old;
        }
        GR_TRY(removePartials(dir));
    }
    return report;
}

Result<QString> copyChecked(const QString &src, const QString &dir, const QString &name)
{
    const QString tmp = paths::join(dir, QLatin1Char('.') + name + QStringLiteral(".partial"));
    const QString target = paths::join(dir, name);
    removeFile(tmp);
    const auto written = [&]() -> Result<void> {
        auto from = Fd::open(src, O_RDONLY);
        if (!from) {
            return std::unexpected(context(from.error(), QStringLiteral("reading %1").arg(src)));
        }
        auto to = Fd::open(tmp, O_WRONLY | O_CREAT | O_TRUNC);
        if (!to) {
            return std::unexpected(context(to.error(), QStringLiteral("creating %1").arg(tmp)));
        }
        std::vector<char> buffer(std::size_t {1} << 16);
        while (true) {
            GR_LET(n, from->read(buffer));
            if (n == 0) {
                break;
            }
            GR_TRY(to->writeAll(QByteArrayView(buffer.data(), static_cast<qsizetype>(n))));
        }
        GR_TRY(to->sync());
        *to = Fd();
        GR_LET(same, sameBytes(src, tmp));
        if (!same) {
            return fail(QStringLiteral("the copy read back differently"));
        }
        if (std::rename(QFile::encodeName(tmp).constData(), QFile::encodeName(target).constData()) != 0) {
            return std::unexpected(osError(errno));
        }
        return {};
    }();
    if (!written) {
        removeFile(tmp);
        return std::unexpected(written.error());
    }
    return target;
}

Result<bool> sameBytes(const QString &a, const QString &b)
{
    GR_LET(x, Fd::open(a, O_RDONLY));
    GR_LET(y, Fd::open(b, O_RDONLY));
    GR_LET(xs, x.stat());
    GR_LET(ys, y.stat());
    if (xs.st_size != ys.st_size) {
        return false;
    }
    std::vector<char> bx(std::size_t {1} << 16);
    std::vector<char> by(std::size_t {1} << 16);
    while (true) {
        GR_LET(n, x.read(bx));
        if (n == 0) {
            return true;
        }
        std::size_t got = 0;
        while (got < n) {
            GR_LET(m, y.read(std::span(by).subspan(got, n - got)));
            if (m == 0) {
                return fail(QStringLiteral("failed to fill whole buffer"));
            }
            got += m;
        }
        if (!std::equal(bx.begin(), bx.begin() + static_cast<std::ptrdiff_t>(n), by.begin())) {
            return false;
        }
    }
}

} // namespace ghostrun::library::catalog_backup
