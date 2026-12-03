#include "library/backup.h"

namespace ghostrun::library::backup {

QHash<QString, Backup> states(const QStringList &clips, const std::vector<Archived> &archived,
    const std::function<bool(const QString &)> &exists)
{
    QHash<QString, const Archived *> byPath;
    for (const Archived &a : archived) {
        byPath.insert(a.original, &a);
        if (a.editing) {
            byPath.insert(*a.editing, &a);
        }
    }
    QHash<QString, Backup> out;
    for (const QString &clip : clips) {
        Backup state;
        if (const Archived *a = byPath.value(clip)) {
            if (!exists(a->original)) {
                state = {Backup::Kind::Missing, a->original, {}};
            } else if (a->original == clip) {
                state = {Backup::Kind::IsOriginal, {}, a->verifiedAt};
            } else {
                state = {Backup::Kind::OnNas, a->original, a->verifiedAt};
            }
        }
        out.insert(clip, state);
    }
    return out;
}

} // namespace ghostrun::library::backup
