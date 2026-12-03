#include "timer/database.h"

#include "timer/py.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <cerrno>
#include <fcntl.h>
#include <unistd.h>

namespace ghostrun::timer {

namespace {

/// An OS error the way Rust's io::Error prints one: `No such file or
/// directory (os error 2)`.
QString osError(int err)
{
    return QStringLiteral("%1 (os error %2)").arg(osErrorText(err)).arg(err);
}

} // namespace

Result<TimerDatabase> TimerDatabase::load(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        const int err = errno;
        if (!QFileInfo::exists(path) && err == ENOENT) {
            return TimerDatabase();
        }
        return fail(DbRead, QStringLiteral("could not read database %1: %2").arg(path, osError(err)));
    }
    const QByteArray bytes = file.readAll();
    QString text = QString::fromUtf8(bytes);
    if (text.toUtf8() != bytes) {
        return fail(DbRead,
            QStringLiteral("could not read database %1: stream did not contain valid UTF-8").arg(path));
    }
    return fromYaml(text, path);
}

Result<TimerDatabase> TimerDatabase::fromYaml(const QString &text, const QString &path)
{
    Value raw;
    if (!text.trimmed().isEmpty()) {
        auto parsed = parseYaml(text);
        if (!parsed) {
            return fail(
                DbParse, QStringLiteral("could not parse database %1: %2").arg(path, parsed.error().message));
        }
        raw = std::move(*parsed);
    }
    Mapping root;
    if (raw.isNull()) {
        // PyYAML gave None for an empty document; Python then used `{}`.
    } else if (const auto *m = raw.asMapping()) {
        root = *m;
    } else {
        return fail(DbNotMapping, QStringLiteral("database %1 must contain a YAML mapping").arg(path));
    }

    // Python's `version in {1, 2}`: numerically equal (2.0 and true count).
    const Value *version = root.get(u"schema_version");
    std::optional<double> numeric;
    if (version != nullptr) {
        if (version->isNumber()) {
            numeric = version->numberAsDouble();
        } else if (const bool *b = version->asBool()) {
            numeric = *b ? 1.0 : 0.0;
        }
    }
    if (!numeric || (*numeric != 1.0 && *numeric != double(SchemaVersion))) {
        return fail(DbUnsupportedSchema,
            QStringLiteral("unsupported schema_version %1; expected one of 1, 2").arg(py::repr(version)));
    }

    auto list = [&](const QString &key) -> Result<Sequence> {
        const Value *v = root.get(key);
        if (v == nullptr) {
            return Sequence();
        }
        if (const auto *s = v->asSequence()) {
            return *s;
        }
        return fail(DbInvalid,
            QStringLiteral("invalid database %1: %2 must be a list, not %3").arg(path, key, py::repr(v)));
    };
    TimerDatabase db;
    auto courses = list(QStringLiteral("courses"));
    if (!courses) {
        return std::unexpected(courses.error());
    }
    auto runs = list(QStringLiteral("runs"));
    if (!runs) {
        return std::unexpected(runs.error());
    }
    for (const Value &v : *courses) {
        auto c = Course::fromValue(v);
        if (!c) {
            return fail(DbInvalid, QStringLiteral("invalid database %1: %2").arg(path, c.error().message));
        }
        db.courses.push_back(std::move(*c));
    }
    for (const Value &v : *runs) {
        auto r = RunRecord::fromValue(v);
        if (!r) {
            return fail(DbInvalid, QStringLiteral("invalid database %1: %2").arg(path, r.error().message));
        }
        db.runs.push_back(std::move(*r));
    }
    return db;
}

QString TimerDatabase::toYaml() const
{
    Mapping root;
    root.insert(QStringLiteral("schema_version"), SchemaVersion);
    Sequence c;
    for (const auto &course : courses) {
        c.push_back(course.toValue());
    }
    root.insert(QStringLiteral("courses"), std::move(c));
    Sequence r;
    for (const auto &run : runs) {
        r.push_back(run.toValue());
    }
    root.insert(QStringLiteral("runs"), std::move(r));
    return emitYaml(root);
}

Result<void> TimerDatabase::save(const QString &path) const
{
    auto failWith = [&](int err) {
        return fail(DbWrite, QStringLiteral("could not write database %1: %2").arg(path, osError(err)));
    };
    const QFileInfo info(path);
    const QString parent = info.path();
    if (!parent.isEmpty() && !QDir().mkpath(parent)) {
        return failWith(errno ? errno : EACCES);
    }
    const QString tmp = info.dir().filePath(info.fileName() + QStringLiteral(".tmp"));
    const QByteArray bytes = toYaml().toUtf8();
    const QByteArray tmpName = QFile::encodeName(tmp);
    const int fd = ::open(tmpName.constData(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) {
        return failWith(errno);
    }
    int err = 0;
    qsizetype written = 0;
    while (written < bytes.size()) {
        const ssize_t n = ::write(fd, bytes.constData() + written, std::size_t(bytes.size() - written));
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            err = errno;
            break;
        }
        written += n;
    }
    if (err == 0 && ::fsync(fd) != 0) {
        err = errno;
    }
    ::close(fd);
    if (err == 0 && ::rename(tmpName.constData(), QFile::encodeName(path).constData()) != 0) {
        err = errno;
    }
    if (err != 0) {
        ::unlink(tmpName.constData());
        return failWith(err);
    }
    return {};
}

Result<const Course *> TimerDatabase::courseById(const QString &courseId) const
{
    for (const auto &c : courses) {
        if (c.id == courseId) {
            return &c;
        }
    }
    return fail(DbCourseNotFound, QStringLiteral("course not found: %1").arg(courseId));
}

const RunRecord *TimerDatabase::runById(const QString &runId) const
{
    for (const auto &r : runs) {
        if (r.id == runId) {
            return &r;
        }
    }
    return nullptr;
}

void TimerDatabase::upsertRun(RunRecord run)
{
    for (auto &r : runs) {
        if (r.id == run.id) {
            r = std::move(run);
            return;
        }
    }
    runs.push_back(std::move(run));
}

} // namespace ghostrun::timer
