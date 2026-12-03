#include "ingest/storage.h"

#include "ingest/model.h"
#include "ingest/paths.h"

#include <QFile>
#include <QRegularExpression>
#include <cerrno>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <sys/statvfs.h>
#include <unistd.h>

namespace ghostrun::ingest {

QString Mount::stable() const
{
    return QStringLiteral("%1|%2|%3").arg(fsType, source, root);
}

namespace {

QString unescape(QString s)
{
    return s.replace(QLatin1String("\\040"), QLatin1String(" "))
        .replace(QLatin1String("\\011"), QLatin1String("\t"))
        .replace(QLatin1String("\\012"), QLatin1String("\n"))
        .replace(QLatin1String("\\134"), QLatin1String("\\"));
}

Result<QString> readText(const QString &path)
{
    auto fd = Fd::open(path, O_RDONLY);
    if (!fd) {
        return std::unexpected(fd.error());
    }
    QByteArray out;
    std::array<char, 4096> buf {};
    while (true) {
        auto n = fd->read(buf);
        if (!n) {
            return std::unexpected(n.error());
        }
        if (*n == 0) {
            break;
        }
        out.append(buf.data(), static_cast<qsizetype>(*n));
    }
    return QString::fromUtf8(out);
}

/// The mount ID the kernel reports for a descriptor.
Result<std::optional<QString>> mountId(const Fd &fd)
{
    auto text = readText(QStringLiteral("/proc/self/fdinfo/%1").arg(fd.get()));
    if (!text) {
        return std::unexpected(text.error());
    }
    for (const QString &line : text->split(QLatin1Char('\n'))) {
        if (line.startsWith(QLatin1String("mnt_id:"))) {
            return std::optional<QString>(line.mid(7).trimmed());
        }
    }
    return std::optional<QString>();
}

Result<Fd> openDirAt(const Fd &parent, const QString &name)
{
    return Fd::check(::openat(
        parent.get(), QFile::encodeName(name).constData(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
}

Result<Fd> absoluteDir(const QString &path)
{
    if (!path.startsWith(QLatin1Char('/'))) {
        return fail(QStringLiteral("Location must be absolute"));
    }
    auto fd = Fd::open(QStringLiteral("/"), O_RDONLY);
    if (!fd) {
        return fd;
    }
    for (const auto &c : paths::components(path)) {
        if (c.part == paths::Part::Root) {
            continue;
        }
        if (c.part != paths::Part::Normal) {
            return fail(QStringLiteral("Unsafe location"));
        }
        auto next = openDirAt(*fd, c.name);
        if (!next) {
            return next;
        }
        fd = std::move(next);
    }
    return fd;
}

} // namespace

std::vector<Mount> parseMounts(const QString &text)
{
    std::vector<Mount> out;
    for (const QString &line : text.split(QLatin1Char('\n'))) {
        const qsizetype split = line.indexOf(QLatin1String(" - "));
        if (split < 0) {
            continue;
        }
        const QStringList a
            = line.left(split).split(QRegularExpression(QStringLiteral("\\s+")), Qt::SkipEmptyParts);
        const QStringList b
            = line.mid(split + 3).split(QRegularExpression(QStringLiteral("\\s+")), Qt::SkipEmptyParts);
        if (a.size() < 6 || b.size() < 2) {
            continue;
        }
        Mount m;
        m.id = a[0];
        m.device = a[2];
        m.root = unescape(a[3]);
        m.point = unescape(a[4]);
        m.fsType = b[0];
        m.source = unescape(b[1]);
        out.push_back(std::move(m));
    }
    return out;
}

Result<Mount> mountFor(const QString &path)
{
    auto text = readText(QStringLiteral("/proc/self/mountinfo"));
    if (!text) {
        return std::unexpected(text.error());
    }
    std::optional<Mount> best;
    for (Mount &m : parseMounts(*text)) {
        // max_by_key keeps the last of equals: the mount on top.
        if (paths::startsWith(path, m.point)
            && (!best || m.point.toUtf8().size() >= best->point.toUtf8().size())) {
            best = std::move(m);
        }
    }
    if (!best) {
        return fail(QStringLiteral("Cannot identify the mounted filesystem"));
    }
    return *best;
}

Result<Root> Root::source(const QString &path)
{
    return open(path, std::nullopt);
}

Result<Root> Root::destination(const Destination &d)
{
    return open(d.path, d);
}

Result<Root> Root::open(const QString &path, std::optional<Destination> expected)
{
    auto mount = mountFor(path);
    if (!mount) {
        return std::unexpected(mount.error());
    }
    if (expected) {
        if (mount->stable() != expected->expectedMount) {
            return fail(QStringLiteral(
                "Destination unavailable or share changed. Reconnect the expected share, then retry."));
        }
        if (mount->fsType.startsWith(QLatin1String("fuse"))) {
            return fail(QStringLiteral("Unsupported FUSE destination; use an OS-mounted CIFS share."));
        }
        if (expected->shared && mount->fsType != QLatin1String("cifs")
            && mount->fsType != QLatin1String("smb3")) {
            return fail(QStringLiteral("Expected CIFS mount is absent. Reconnect the share."));
        }
    }
    auto dir = withContext(absoluteDir(path),
        QStringLiteral("Cannot open location securely. Select an existing folder without symlinks."));
    if (!dir) {
        return std::unexpected(dir.error());
    }
    auto st = dir->stat();
    if (!st) {
        return std::unexpected(st.error());
    }
    Root r;
    r.m_path = path;
    r.m_dir = std::move(*dir);
    r.m_mount = std::move(*mount);
    r.m_dev = st->st_dev;
    r.m_ino = st->st_ino;
    r.m_expected = std::move(expected);
    if (auto v = r.validate(); !v) {
        return std::unexpected(v.error());
    }
    return r;
}

Result<void> Root::validate() const
{
    auto current = mountFor(m_path);
    if (!current) {
        return std::unexpected(current.error());
    }
    if (current->id != m_mount.id || current->stable() != m_mount.stable()) {
        return fail(
            QStringLiteral("Destination mount changed during work. Reconnect the expected share and retry."));
    }
    if (m_expected && m_expected->expectedMount != current->stable()) {
        return fail(QStringLiteral("Expected share is unavailable"));
    }
    auto dir = absoluteDir(m_path);
    if (!dir) {
        return std::unexpected(dir.error());
    }
    auto st = dir->stat();
    if (!st) {
        return std::unexpected(st.error());
    }
    if (st->st_dev != m_dev || st->st_ino != m_ino) {
        return fail(QStringLiteral("Location was replaced. Stop and select the mounted folder again."));
    }
    return {};
}

Result<Root::Parent> Root::parent(const QString &relative, bool create) const
{
    if (auto v = validate(); !v) {
        return std::unexpected(v.error());
    }
    const auto parts = paths::components(relative);
    auto dir = m_dir.duplicate();
    if (!dir) {
        return std::unexpected(dir.error());
    }
    for (std::size_t i = 0; i < parts.size(); ++i) {
        if (parts[i].part != paths::Part::Normal) {
            return fail(QStringLiteral("Unsafe relative path: %1").arg(relative));
        }
        const QByteArray name = QFile::encodeName(parts[i].name);
        if (i + 1 == parts.size()) {
            return Parent {std::move(*dir), name};
        }
        if (create) {
            const int result = ::mkdirat(dir->get(), name.constData(), 0755);
            if (result < 0 && errno != EEXIST) {
                return std::unexpected(lastOsError());
            }
            if (result == 0) {
                if (auto s = syncDir(*dir); !s) {
                    return std::unexpected(s.error());
                }
            }
        }
        auto next = openDirAt(*dir, parts[i].name);
        if (!next) {
            return std::unexpected(next.error());
        }
        dir = std::move(next);
        auto st = dir->stat();
        if (!st) {
            return std::unexpected(st.error());
        }
        if (st->st_dev != m_dev) {
            return fail(QStringLiteral("Nested mount crossed; choose a single filesystem root"));
        }
        // st_dev alone misses same-device bind mounts. fdinfo exposes the actual mount ID.
        auto id = mountId(*dir);
        if (!id) {
            return std::unexpected(id.error());
        }
        if (!*id) {
            return fail(QStringLiteral("Mount ID unavailable"));
        }
        if (**id != m_mount.id) {
            return fail(QStringLiteral("Nested bind mount crossed; select its root explicitly"));
        }
    }
    return fail(QStringLiteral("Empty relative path"));
}

Result<Fd> Root::read(const QString &relative) const
{
    auto p = parent(relative, false);
    if (!p) {
        return std::unexpected(p.error());
    }
    // O_NONBLOCK prevents FIFO opens from hanging before the regular-file check.
    auto file = Fd::check(
        ::openat(p->dir.get(), p->name.constData(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK));
    if (!file) {
        return file;
    }
    auto st = file->stat();
    if (!st) {
        return std::unexpected(st.error());
    }
    if (!S_ISREG(st->st_mode)) {
        return fail(QStringLiteral("Source is not a regular file"));
    }
    if (st->st_dev != m_dev) {
        return fail(QStringLiteral("File belongs to a different filesystem"));
    }
    auto id = mountId(*file);
    if (!id) {
        return std::unexpected(id.error());
    }
    if (*id != m_mount.id) {
        return fail(QStringLiteral("File is a nested mount alias; refusing to ingest it"));
    }
    return file;
}

Result<Fd> Root::create(const QString &relative) const
{
    auto p = parent(relative, true);
    if (!p) {
        return std::unexpected(p.error());
    }
    return Fd::check(::openat(
        p->dir.get(), p->name.constData(), O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600));
}

Result<bool> Root::exists(const QString &relative) const
{
    auto file = read(relative);
    if (file) {
        return true;
    }
    if (file.error().os == ENOENT) {
        return false;
    }
    return std::unexpected(file.error());
}

Result<bool> Root::publish(const QString &tmp, const QString &target) const
{
    if (auto v = validate(); !v) {
        return std::unexpected(v.error());
    }
    auto from = parent(tmp, false);
    if (!from) {
        return std::unexpected(from.error());
    }
    auto to = parent(target, false);
    if (!to) {
        return std::unexpected(to.error());
    }
    if (::renameat2(
            from->dir.get(), from->name.constData(), to->dir.get(), to->name.constData(), RENAME_NOREPLACE)
        != 0) {
        return std::unexpected(context(lastOsError(),
            QStringLiteral("Cannot publish without overwriting. Check filesystem support or an existing-file "
                           "conflict.")));
    }
    auto supported = syncDir(to->dir);
    if (!supported) {
        return supported;
    }
    if (auto v = validate(); !v) {
        return std::unexpected(v.error());
    }
    return *supported;
}

Result<void> Root::removeOwned(const QString &relative) const
{
    const auto name = paths::fileName(relative);
    if (!name || !name->startsWith(QLatin1String(".ri-")) || !name->endsWith(QLatin1String(".partial"))) {
        return fail(QStringLiteral("Refusing to remove an unowned filename"));
    }
    auto p = parent(relative, false);
    if (!p) {
        return std::unexpected(p.error());
    }
    if (::unlinkat(p->dir.get(), p->name.constData(), 0) != 0) {
        return std::unexpected(lastOsError());
    }
    if (auto s = syncDir(p->dir); !s) {
        return std::unexpected(s.error());
    }
    return {};
}

Result<QString> Root::capabilities() const
{
    const QString id = newId();
    const QString a = QStringLiteral(".ri-%1-a.partial").arg(id);
    const QString b = QStringLiteral(".ri-%1-b.partial").arg(id);
    {
        auto file = create(a);
        if (!file) {
            return std::unexpected(file.error());
        }
        if (auto s = file->sync(); !s) {
            return std::unexpected(s.error());
        }
    }
    const auto check = [&]() -> Result<QString> {
        {
            auto file = create(b);
            if (!file) {
                return std::unexpected(file.error());
            }
            if (auto s = file->sync(); !s) {
                return std::unexpected(s.error());
            }
        }
        auto conflict = publish(a, b);
        if (conflict) {
            return fail(
                QStringLiteral("Storage overwrote a capability test file despite RENAME_NOREPLACE. This "
                               "filesystem is unsupported."));
        }
        if (conflict.error().os != EEXIST) {
            return fail(QStringLiteral("Storage lacks required no-clobber publication: %1")
                    .arg(conflict.error().message));
        }
        if (auto r = removeOwned(b); !r) {
            return std::unexpected(r.error());
        }
        auto synced = publish(a, b);
        if (!synced) {
            return std::unexpected(synced.error());
        }
        return QStringLiteral("%1: no-clobber publication checked; directory sync %2")
            .arg(m_path,
                *synced ? QStringLiteral("supported")
                        : QStringLiteral("unsupported (no directory durability promise)"));
    };
    auto result = check();
    for (const QString &p : {a, b}) {
        if (exists(p).value_or(false)) {
            (void)removeOwned(p);
        }
    }
    return result;
}

Result<std::uint64_t> Root::freeBytes() const
{
    struct statvfs st {};
    if (::fstatvfs(m_dir.get(), &st) != 0) {
        return std::unexpected(lastOsError());
    }
    return static_cast<std::uint64_t>(st.f_frsize) * static_cast<std::uint64_t>(st.f_bavail);
}

bool Root::sameFilesystem(const Root &other) const
{
    const bool cifs = m_mount.fsType == QLatin1String("cifs") || m_mount.fsType == QLatin1String("smb3");
    return device() == other.device()
        || (cifs && m_mount.fsType == other.m_mount.fsType && m_mount.source == other.m_mount.source);
}

Result<bool> syncDir(const Fd &dir)
{
    if (::fsync(dir.get()) == 0) {
        return true;
    }
    if (errno == EINVAL || errno == EOPNOTSUPP) {
        return false;
    }
    return std::unexpected(
        context(lastOsError(), QStringLiteral("Directory sync failed; publication durability is uncertain")));
}

Result<QString> canonicalize(const QString &path)
{
    char *resolved = ::realpath(QFile::encodeName(path).constData(), nullptr);
    if (resolved == nullptr) {
        return std::unexpected(lastOsError());
    }
    QString out = QFile::decodeName(resolved);
    std::free(resolved);
    return out;
}

Result<void> rejectOverlap(const QStringList &input)
{
    QStringList list;
    for (const QString &p : input) {
        auto c = canonicalize(p);
        if (!c) {
            return std::unexpected(c.error());
        }
        list << *c;
    }
    for (qsizetype i = 0; i < list.size(); ++i) {
        for (qsizetype j = i + 1; j < list.size(); ++j) {
            const QString &a = list[i];
            const QString &b = list[j];
            if (paths::startsWith(a, b) || paths::startsWith(b, a)) {
                return fail(QStringLiteral("Locations overlap: %1 and %2").arg(a, b));
            }
            auto am = mountFor(a);
            if (!am) {
                return std::unexpected(am.error());
            }
            auto bm = mountFor(b);
            if (!bm) {
                return std::unexpected(bm.error());
            }
            if (am->device == bm->device || (am->source == bm->source && am->fsType == bm->fsType)) {
                const QString ap
                    = paths::join(am->root, paths::stripPrefix(a, am->point).value_or(QString()));
                const QString bp
                    = paths::join(bm->root, paths::stripPrefix(b, bm->point).value_or(QString()));
                if (paths::startsWith(ap, bp) || paths::startsWith(bp, ap)) {
                    return fail(
                        QStringLiteral("Locations overlap through mount aliases: %1 and %2").arg(a, b));
                }
            }
        }
    }
    return {};
}

Result<QString> safeRelative(const QString &path)
{
    QStringList out;
    for (const auto &c : paths::components(path)) {
        if (c.part != paths::Part::Normal) {
            return fail(QStringLiteral("Unsafe source path"));
        }
        QString s = QStringLiteral("f-");
        for (const char ch : QFile::encodeName(c.name)) {
            const auto b = static_cast<unsigned char>(ch);
            if ((b >= 'a' && b <= 'z') || (b >= '0' && b <= '9') || b == '-' || b == '_') {
                s += QLatin1Char(ch);
            } else {
                s += QStringLiteral("~%1").arg(b, 2, 16, QLatin1Char('0'));
            }
        }
        if (s.size() > 220) {
            return fail(QStringLiteral(
                "Filename too long after safe mapping: %1. Rename a copy of this source before "
                "ingest.")
                    .arg(path));
        }
        out << s;
    }
    QString joined = out.join(QLatin1Char('/'));
    if (joined.size() > 3000) {
        return fail(QStringLiteral("Mapped path is too long: %1").arg(path));
    }
    return joined;
}

} // namespace ghostrun::ingest
