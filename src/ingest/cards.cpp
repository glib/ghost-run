#include "ingest/cards.h"

#include "ingest/paths.h"
#include "ingest/storage.h"

#include <QDir>
#include <QFile>
#include <algorithm>

namespace ghostrun::ingest::cards {

namespace {

bool hasDcim(const QString &point)
{
    const QDir dir(point);
    const auto entries
        = dir.entryInfoList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
    return std::ranges::any_of(entries, [](const QFileInfo &e) {
        return e.fileName().compare(QLatin1String("DCIM"), Qt::CaseInsensitive) == 0 && e.isDir();
    });
}

} // namespace

std::vector<Card> find()
{
    QFile file(QStringLiteral("/proc/self/mountinfo"));
    QString text;
    if (file.open(QIODevice::ReadOnly)) {
        text = QString::fromUtf8(file.readAll());
    }
    return parse(text, hasDcim);
}

std::vector<Card> parse(const QString &mountinfo, const std::function<bool(const QString &)> &camera)
{
    std::vector<Card> cards;
    for (const Mount &m : parseMounts(mountinfo)) {
        static const QStringList Removable {QStringLiteral("vfat"), QStringLiteral("exfat"),
            QStringLiteral("ntfs"), QStringLiteral("ntfs3"), QStringLiteral("fuseblk"),
            QStringLiteral("msdos")};
        if (!Removable.contains(m.fsType)) {
            continue;
        }
        const auto parts = paths::components(m.point);
        if (std::ranges::none_of(
                parts, [](const paths::Component &c) { return c.name == QLatin1String("media"); })) {
            continue;
        }
        if (!camera(m.point)) {
            continue;
        }
        cards.push_back({m.point, paths::fileName(m.point).value_or(QString())});
    }
    std::ranges::stable_sort(
        cards, [](const Card &a, const Card &b) { return paths::compare(a.path, b.path) < 0; });
    const auto [first, last] = std::ranges::unique(cards);
    cards.erase(first, last);
    return cards;
}

} // namespace ghostrun::ingest::cards
