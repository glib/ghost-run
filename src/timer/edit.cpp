#include "timer/edit.h"

#include <QSet>
#include <algorithm>

namespace ghostrun::timer::edit {

namespace {

Result<void> checkRuns(const TimerDatabase &db, const QStringList &ids)
{
    QSet<QString> known;
    for (const auto &r : db.runs) {
        known.insert(r.id);
    }
    for (const QString &id : ids) {
        if (!known.contains(id)) {
            return fail(NoRun, QStringLiteral("no run %1").arg(id));
        }
    }
    return {};
}

bool asciiEqualIgnoreCase(const QString &a, const QString &b)
{
    if (a.size() != b.size()) {
        return false;
    }
    for (qsizetype i = 0; i < a.size(); ++i) {
        char16_t x = a[i].unicode();
        char16_t y = b[i].unicode();
        if (x >= u'A' && x <= u'Z') {
            x = char16_t(x + 32);
        }
        if (y >= u'A' && y <= u'Z') {
            y = char16_t(y + 32);
        }
        if (x != y) {
            return false;
        }
    }
    return true;
}

} // namespace

Result<void> moveRuns(TimerDatabase &db, const QStringList &ids, const QString &courseId)
{
    if (auto ok = checkRuns(db, ids); !ok) {
        return ok;
    }
    const Course *course = nullptr;
    for (const auto &c : db.courses) {
        if (c.id == courseId) {
            course = &c;
            break;
        }
    }
    if (course == nullptr) {
        return fail(NoCourse, QStringLiteral("no course %1").arg(courseId));
    }
    for (const auto &run : db.runs) {
        if (!ids.contains(run.id)) {
            continue;
        }
        // Start and Finish, plus one marker between each pair of sectors.
        const auto has = run.markerFrames.empty() ? 0 : std::int64_t(run.markerFrames.size()) - 1;
        if (has != course->sectorCount) {
            return fail(SectorMismatch,
                QStringLiteral("%1 has markers for %2 sectors, but %3 has %4: place its markers again for "
                               "that course instead")
                    .arg(run.id)
                    .arg(has)
                    .arg(course->name)
                    .arg(course->sectorCount));
        }
    }
    const QString id = course->id;
    for (auto &run : db.runs) {
        if (ids.contains(run.id)) {
            run.courseId = id;
        }
    }
    return {};
}

Result<void> setIgnored(TimerDatabase &db, const QStringList &ids, bool ignored)
{
    if (auto ok = checkRuns(db, ids); !ok) {
        return ok;
    }
    for (auto &run : db.runs) {
        if (ids.contains(run.id)) {
            run.ignored = ignored;
        }
    }
    return {};
}

Result<void> deleteRuns(TimerDatabase &db, const QStringList &ids)
{
    if (auto ok = checkRuns(db, ids); !ok) {
        return ok;
    }
    std::erase_if(db.runs, [&](const RunRecord &r) { return ids.contains(r.id); });
    return {};
}

Result<QString> addCourse(TimerDatabase &db, const QString &rawName, std::int64_t sectorCount)
{
    const QString name = rawName.trimmed();
    if (name.isEmpty()) {
        return fail(NoName, QStringLiteral("a course needs a name"));
    }
    if (sectorCount < 1) {
        return fail(NoSectors, QStringLiteral("a course needs at least one sector"));
    }
    for (const auto &c : db.courses) {
        if (asciiEqualIgnoreCase(c.name, name)) {
            return fail(DuplicateName, QStringLiteral("there is already a course called %1").arg(name));
        }
    }
    QString base;
    for (const char32_t c : name.toLower().toUcs4()) {
        const bool alnum = (c >= U'a' && c <= U'z') || (c >= U'A' && c <= U'Z') || (c >= U'0' && c <= U'9');
        base += alnum ? QChar(char16_t(c)) : QLatin1Char('_');
    }
    while (base.contains(QLatin1String("__"))) {
        base.replace(QLatin1String("__"), QLatin1String("_"));
    }
    while (base.startsWith(QLatin1Char('_'))) {
        base.remove(0, 1);
    }
    while (base.endsWith(QLatin1Char('_'))) {
        base.chop(1);
    }
    if (base.isEmpty()) {
        base = QStringLiteral("course");
    }
    QString id = base;
    int n = 2;
    auto taken = [&](const QString &candidate) {
        return std::any_of(
            db.courses.begin(), db.courses.end(), [&](const Course &c) { return c.id == candidate; });
    };
    while (taken(id)) {
        id = QStringLiteral("%1_%2").arg(base).arg(n++);
    }
    db.courses.push_back({ id, name, sectorCount });
    return id;
}

Result<void> renameCourse(TimerDatabase &db, const QString &courseId, const QString &rawName)
{
    const QString name = rawName.trimmed();
    if (name.isEmpty()) {
        return fail(NoName, QStringLiteral("a course needs a name"));
    }
    for (const auto &c : db.courses) {
        if (c.id != courseId && asciiEqualIgnoreCase(c.name, name)) {
            return fail(DuplicateName, QStringLiteral("there is already a course called %1").arg(name));
        }
    }
    for (auto &c : db.courses) {
        if (c.id == courseId) {
            c.name = name;
            return {};
        }
    }
    return fail(NoCourse, QStringLiteral("no course %1").arg(courseId));
}

} // namespace ghostrun::timer::edit
