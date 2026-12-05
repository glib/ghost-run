#!/bin/sh
# Says when ghost-run-next can't look like the desktop here: without the
# Breeze widget style and Plasma's Qt platform theme (fonts, icons, file
# dialogs), Qt falls back to its Fusion look with only the colours carried
# over. A distrobox doesn't have them unless they're installed in it.
plugins=$(qtpaths6 --query QT_INSTALL_PLUGINS 2>/dev/null || echo /usr/lib64/qt6/plugins)
missing=""
[ -e "$plugins/styles/breeze6.so" ] || missing="$missing plasma-breeze-qt6"
[ -e "$plugins/platformthemes/KDEPlasmaPlatformTheme6.so" ] || missing="$missing plasma-integration"
if [ -n "$missing" ]; then
  echo "Note: install$missing here (sudo dnf install$missing) for the desktop's look."
fi
