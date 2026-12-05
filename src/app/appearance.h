#pragma once

// Dark, light or the desktop's colours, text size and high contrast
// (Settings → Appearance), and the main window's remembered size (was
// crates/app/src/appearance.rs). Colours are KDE colour schemes, never a
// stylesheet of our own: the desktop's own when it's already dark or light
// as asked, else Breeze Dark or Breeze Light.

#include "library/settings.h"

#include <QColor>
#include <QString>
#include <utility>

class QLabel;
class QWidget;

namespace ghostrun::app {

class Shared;

/// The colour scheme for `appearance`: Breeze Dark or Breeze Light, or
/// none for the desktop's own.
QString schemeFor(library::Appearance appearance);
/// The same, on a desktop that is dark or light already: none when it
/// matches, so Dark on a dark desktop keeps its own colours and accent.
QString schemeFor(library::Appearance appearance, bool desktopDark);
/// Whether the desktop's own colours are dark.
bool desktopIsDark();
/// Sets dark, light or the desktop's colours. A machine without the Breeze
/// schemes keeps the desktop's.
void applyColours(library::Appearance appearance);

/// Text size (1.0–2.0) and high contrast: the app's own, else what the
/// Import settings had (where they were set before).
std::pair<double, bool> textSettings(const library::AppSettings &settings);
/// Applies `textSettings`: the application font at that size over the
/// desktop's, and high contrast (full-strength text where it's dimmed).
void applyText(const Shared &shared);
/// Whether high contrast is on now.
bool highContrast();

/// Marks `label` as secondary text: dimmed, unless high contrast is on.
void dim(QLabel *label);
/// A section's heading: the text bold, at the desktop's size.
QLabel *heading(const QString &text, QWidget *parent);
/// The fastest sector or lap's colour: purple, as in race timing, lighter on dark colours.
QColor fastest(const QWidget *on);

} // namespace ghostrun::app
