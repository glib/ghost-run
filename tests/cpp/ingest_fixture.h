#pragma once

// Shared by the ingest tests: a source, archive, editing and journal folder
// in a temporary directory, and an event drain.

#include "ingest/fd.h"
#include "ingest/model.h"
#include "ingest/paths.h"
#include "ingest/settings.h"

#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QtGlobal>
#include <sys/stat.h>
#include <thread>

namespace ingest_test {

using namespace ghostrun;
using namespace ghostrun::ingest;

/// The value, or the test binary stops with the error (Rust's `unwrap`).
template<class T> T must(Result<T> r, const char *what = "")
{
    if (!r) {
        qFatal("%s: %s", what, qPrintable(r.error().message));
    }
    if constexpr (!std::is_void_v<T>) {
        return std::move(*r);
    }
}

inline void writeFile(const QString &path, const QByteArray &bytes)
{
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        qFatal("cannot write %s", qPrintable(path));
    }
    f.write(bytes);
}

inline QByteArray readFile(const QString &path)
{
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}

inline Identity identityOf(const QString &path)
{
    struct stat st {};
    if (::stat(QFile::encodeName(path).constData(), &st) != 0) {
        qFatal("cannot stat %s", qPrintable(path));
    }
    return Identity::of(st);
}

/// Receives (and drops) a job's events until it's destroyed.
class Drain {
public:
    Drain()
        : m_thread([ch = events] {
            while (true) {
                if (!ch->receive()) {
                    break;
                }
            }
        })
    {
    }
    ~Drain()
    {
        events->close();
        m_thread.join();
    }
    Drain(const Drain &) = delete;
    Drain &operator=(const Drain &) = delete;
    Drain(Drain &&) = delete;
    Drain &operator=(Drain &&) = delete;

    Events events = std::make_shared<EventChannel>(64);

private:
    std::thread m_thread;
};

struct Fixture {
    QTemporaryDir dir;
    Settings settings;

    Fixture()
    {
        for (const char *p : {"source", "archive", "editing", "jobs"}) {
            QDir(dir.path()).mkdir(QString::fromLatin1(p));
        }
        settings.source = path("source");
        settings.archive = must(Destination::select(path("archive"), false), "archive");
        settings.editing = must(Destination::select(path("editing"), false), "editing");
    }
    [[nodiscard]] QString path(const char *name) const
    {
        return paths::join(dir.path(), QString::fromLatin1(name));
    }
    [[nodiscard]] Candidate candidate(const QString &name) const
    {
        Candidate c;
        c.relative = name;
        c.identity = identityOf(paths::join(settings.source, name));
        c.probeError = QStringLiteral("Unprobeable original");
        c.selected = true;
        c.editing = false;
        return c;
    }
};

} // namespace ingest_test
