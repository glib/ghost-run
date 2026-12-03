#include "ingest/layout.h"

#include "ingest/catalog.h"
#include "ingest/paths.h"

#include <QSet>
#include <QTimeZone>
#include <map>

namespace ghostrun::ingest::layout {

namespace {

/// The highest numbered folder tried before giving up on a name.
constexpr int MaxFolder = 99;

QString fold(const QString &p)
{
    return p.toLower();
}

QString dayText(const QDate &d)
{
    return d.toString(QStringLiteral("yyyy-MM-dd"));
}

} // namespace

QDate day(const Candidate &c)
{
    const Recorded r = recorded(c);
    if (r.origin.startsWith(QLatin1String("File modification"))) {
        return QDateTime::fromSecsSinceEpoch(c.identity.mtime, QTimeZone::LocalTime).date();
    }
    return r.date.date();
}

Result<QString> smbName(const QString &name)
{
    if (name.isEmpty()) {
        return fail(QStringLiteral("Empty file name"));
    }
    const auto chars = name.toUcs4();
    QString out;
    for (qsizetype i = 0; i < chars.size(); ++i) {
        const char32_t ch = chars[i];
        const bool control = ch < 0x20 || (ch >= 0x7F && ch <= 0x9F);
        const bool last = i == chars.size() - 1;
        const bool unsafeChar = ch == U'\\' || ch == U'/' || ch == U':' || ch == U'*' || ch == U'?'
            || ch == U'"' || ch == U'<' || ch == U'>' || ch == U'|' || ch == U'~' || control
            || (last && (ch == U' ' || ch == U'.'));
        const QString text = QString::fromUcs4(&ch, 1);
        if (unsafeChar) {
            for (const char b : text.toUtf8()) {
                out += QStringLiteral("~%1").arg(static_cast<unsigned char>(b), 2, 16, QLatin1Char('0'));
            }
        } else {
            out += text;
        }
    }
    if (out.toUtf8().size() > 220) {
        return fail(
            QStringLiteral("File name too long for the archive: %1. Rename a copy of it before importing.")
                .arg(name));
    }
    return out;
}

Result<QStringList> archivePaths(const std::vector<Candidate> &all,
    const std::vector<const Candidate *> &selected, const std::function<Result<bool>(const QString &)> &taken)
{
    std::map<QString, QDate> days;
    for (const Candidate &c : all) {
        days[c.relative] = day(c);
    }
    // A video and its sidecars move together, under the video's day.
    std::vector<std::pair<QString, std::vector<std::size_t>>> groups;
    for (std::size_t i = 0; i < selected.size(); ++i) {
        const QString key = selected[i]->sidecarFor.value_or(selected[i]->relative);
        auto found = std::ranges::find_if(groups, [&](const auto &g) { return paths::same(g.first, key); });
        if (found != groups.end()) {
            found->second.push_back(i);
        } else {
            groups.push_back({key, {i}});
        }
    }
    QSet<QString> used;
    QStringList out(static_cast<qsizetype>(selected.size()));
    for (const auto &[key, members] : groups) {
        const auto known = days.find(key);
        const QDate d = known != days.end() ? known->second : day(*selected[members[0]]);
        const QString folder = paths::join(d.toString(QStringLiteral("yyyy")), dayText(d));
        QStringList names;
        for (const std::size_t i : members) {
            const auto name = paths::fileName(selected[i]->relative);
            if (!name) {
                return fail(QStringLiteral("Missing file name"));
            }
            auto smb = smbName(*name);
            if (!smb) {
                return std::unexpected(smb.error());
            }
            names << *smb;
        }
        bool placed = false;
        for (int n = 1; n <= MaxFolder && !placed; ++n) {
            const QString dir = n == 1 ? folder : paths::join(folder, QString::number(n));
            QStringList candidates;
            for (const QString &name : names) {
                candidates << paths::join(dir, name);
            }
            bool free = true;
            for (const QString &p : candidates) {
                if (used.contains(fold(p))) {
                    free = false;
                    break;
                }
                auto t = taken(p);
                if (!t) {
                    return std::unexpected(t.error());
                }
                if (*t) {
                    free = false;
                    break;
                }
            }
            if (free) {
                for (qsizetype k = 0; k < candidates.size(); ++k) {
                    used.insert(fold(candidates[k]));
                    out[static_cast<qsizetype>(members[static_cast<std::size_t>(k)])] = candidates[k];
                }
                placed = true;
            }
        }
        if (!placed) {
            return fail(
                QStringLiteral("%1 is already in the archive %2 times for %3. Check the archive folder.")
                    .arg(names[0])
                    .arg(MaxFolder)
                    .arg(dayText(d)));
        }
    }
    return out;
}

Result<QString> editingPath(const QString &archivePath)
{
    const auto name = paths::fileName(archivePath);
    if (!name) {
        return fail(QStringLiteral("Missing file name"));
    }
    const auto parts = paths::components(archivePath);
    if (parts.size() >= 4 && parts[2].name == QLatin1String("originals")) {
        QString base;
        for (std::size_t i = 0; i < 2; ++i) {
            base
                = parts[i].part == paths::Part::Root ? QStringLiteral("/") : paths::join(base, parts[i].name);
        }
        QString relative;
        for (std::size_t i = 3; i < parts.size(); ++i) {
            relative = paths::join(relative, parts[i].name);
        }
        return paths::withFileName(paths::join(paths::join(base, QStringLiteral("clips")), relative),
            *name + QStringLiteral(".mov"));
    }
    return paths::withFileName(archivePath, *name + QStringLiteral(".mov"));
}

} // namespace ghostrun::ingest::layout
