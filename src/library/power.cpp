#include "library/power.h"

#include <QDir>
#include <QFile>

namespace ghostrun::library::power {

namespace {

const QString Supplies = QStringLiteral("/sys/class/power_supply");

QString read(const QString &dir, const char *name)
{
    QFile f(dir + QLatin1Char('/') + QLatin1StringView(name));
    return f.open(QIODevice::ReadOnly) ? QString::fromUtf8(f.readAll()).trimmed() : QString();
}

/// The system's batteries (not a mouse's: those have `scope` Device).
QStringList batteries(const QString &root)
{
    QStringList out;
    for (const QString &name :
        QDir(root).entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot)) {
        const QString dir = root + QLatin1Char('/') + name;
        if (read(dir, "type") == QLatin1String("Battery") && read(dir, "scope") != QLatin1String("Device")) {
            out << dir;
        }
    }
    return out;
}

} // namespace

bool hasBattery()
{
    return hasBatteryIn(Supplies);
}

bool onBattery()
{
    return onBatteryIn(Supplies);
}

bool hasBatteryIn(const QString &root)
{
    return !batteries(root).isEmpty();
}

bool onBatteryIn(const QString &root)
{
    const QStringList all = batteries(root);
    return std::ranges::any_of(
        all, [](const QString &b) { return read(b, "status") == QLatin1String("Discharging"); });
}

} // namespace ghostrun::library::power
