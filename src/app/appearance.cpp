#include "app/appearance.h"

#include "app/shared.h"
#include "ingest/settings.h"

#include <KColorSchemeManager>
#include <QApplication>
#include <QLabel>
#include <QModelIndex>
#include <QWidget>
#include <algorithm>
#include <cmath>

namespace ghostrun::app {

namespace {

/// The property that marks a label as dimmed.
constexpr const char *DimProperty = "ghostrunDim";

bool g_highContrast = false;

/// The desktop's own font, before any text size of ours.
QFont desktopFont()
{
    static const QFont font = QApplication::font();
    return font;
}

void showDim(QLabel *label)
{
    label->setForegroundRole(g_highContrast ? QPalette::WindowText : QPalette::PlaceholderText);
}

} // namespace

QString schemeFor(library::Appearance appearance)
{
    switch (appearance) {
    case library::Appearance::Dark:
        return QStringLiteral("BreezeDark");
    case library::Appearance::Light:
        return QStringLiteral("BreezeLight");
    case library::Appearance::System:
        break;
    }
    return {};
}

void applyColours(library::Appearance appearance)
{
    KColorSchemeManager *manager = KColorSchemeManager::instance();
    // The choice is ours, in settings.toml: not written to KDE's config.
    manager->setAutosaveChanges(false);
    const QString id = schemeFor(appearance);
    // An invalid index is the desktop's own scheme.
    manager->activateScheme(id.isEmpty() ? QModelIndex() : manager->indexForSchemeId(id));
}

std::pair<double, bool> textSettings(const library::AppSettings &settings)
{
    std::optional<ingest::Settings> old;
    auto importSettings = [&]() -> const ingest::Settings & {
        if (!old) {
            old = ingest::Settings::load().value_or(ingest::Settings {});
        }
        return *old;
    };
    const double scale = settings.textScale ? *settings.textScale : importSettings().textScale;
    const bool contrast = settings.highContrast ? *settings.highContrast : importSettings().highContrast;
    return {std::clamp(scale, 1.0, 2.0), contrast};
}

void applyText(const Shared &shared)
{
    const auto [scale, contrast] = textSettings(shared.settings());
    QFont font = desktopFont();
    // 100% leaves the desktop's own font alone.
    if (std::abs(scale - 1.0) >= 0.01) {
        if (font.pointSizeF() > 0) {
            font.setPointSizeF(font.pointSizeF() * scale);
        } else {
            font.setPixelSize(static_cast<int>(std::lround(font.pixelSize() * scale)));
        }
    }
    QApplication::setFont(font);
    g_highContrast = contrast;
    for (QWidget *w : QApplication::allWidgets()) {
        if (auto *label = qobject_cast<QLabel *>(w);
            label != nullptr && label->property(DimProperty).toBool()) {
            showDim(label);
        }
    }
}

bool highContrast()
{
    return g_highContrast;
}

void dim(QLabel *label)
{
    label->setProperty(DimProperty, true);
    showDim(label);
}

QColor fastest(const QWidget *on)
{
    const bool dark = on->palette().color(QPalette::Window).lightness() < 128;
    return dark ? QColor(0xc3, 0xa6, 0xff) : QColor(0x73, 0x39, 0xc6);
}

} // namespace ghostrun::app
