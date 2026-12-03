#include "base/version.h"

#include "build_info.h"

#include <QStringList>

namespace ghostrun {

std::optional<QString> versionFromDescribe(const QString &describe)
{
    QString rest = describe.trimmed();
    const bool dirty = rest.endsWith(QLatin1String("-dirty"));
    if (dirty) {
        rest.chop(6);
    }
    // The tag itself may hold dashes (v1.2.3-rc.1), so split from the right.
    const qsizetype hashAt = rest.lastIndexOf(QLatin1Char('-'));
    if (hashAt <= 0) {
        return std::nullopt;
    }
    const qsizetype countAt = rest.lastIndexOf(QLatin1Char('-'), hashAt - 1);
    if (countAt <= 0) {
        return std::nullopt;
    }
    const QString hash = rest.mid(hashAt + 1);
    bool ok = false;
    const uint count = rest.mid(countAt + 1, hashAt - countAt - 1).toUInt(&ok);
    if (!ok || hash.isEmpty()) {
        return std::nullopt;
    }
    QString tag = rest.left(countAt);
    while (tag.startsWith(QLatin1Char('v'))) {
        tag.remove(0, 1);
    }
    QStringList meta;
    if (count > 0) {
        meta << QString::number(count) << hash;
    }
    if (dirty) {
        meta << QStringLiteral("dirty");
    }
    return meta.isEmpty() ? tag : tag + QLatin1Char('+') + meta.join(QLatin1Char('.'));
}

QString version()
{
    QString release = QStringLiteral(GHOST_RUN_RELEASE_VERSION).trimmed();
    if (!release.isEmpty()) {
        while (release.startsWith(QLatin1Char('v'))) {
            release.remove(0, 1);
        }
        return release;
    }
    return versionFromDescribe(QStringLiteral(GHOST_RUN_DESCRIBE)).value_or(QStringLiteral("0.0.0+dev"));
}

} // namespace ghostrun
