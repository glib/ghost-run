#pragma once

// Dark, light or the desktop's colours, text size and high contrast
// (Settings → Appearance), and the main window's remembered size (was
// crates/app/src/appearance.rs). Colours are KDE colour schemes (Breeze
// Dark and Breeze Light), never a stylesheet of our own.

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
/// The fastest sector or lap's colour: purple, as in race timing, lighter on dark colours.
QColor fastest(const QWidget *on);

} // namespace ghostrun::app
