#pragma once

#include <QColor>
#include <QIcon>
#include <QString>
#include <QStringList>

namespace Theme {

QStringList presetNames();
QColor presetAccent(const QString &preset);
QStringList accentSwatches();

// Applies Fusion + palette + stylesheet from AppSettings (theme, accent, opacity).
void apply();
bool isDark();

QColor accent();
QColor dimText();
QColor windowColor(); // sidebar/background colour without transparency

// Monochrome UI icon drawn from built-in SVG; follows the current palette.
QIcon icon(const QString &name);

// Coloured fallbacks for when the system icon theme has nothing.
QIcon folderIcon();
QIcon fileIcon();

} // namespace Theme
