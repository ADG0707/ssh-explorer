#pragma once

#include "Backend.h"

// Virtual "recent" folders, browsed through the local backend with paths like "recent:today".
namespace Recent {

inline const QString Today = QStringLiteral("recent:today");
inline const QString Yesterday = QStringLiteral("recent:yesterday");
inline const QString Installed = QStringLiteral("recent:installed");

bool isVirtual(const QString &path);
QString label(const QString &path);
QString icon(const QString &path);

QList<FileEntry> list(const QString &path); // may take a moment: call from a worker thread

// Recently installed apps (pacman log, Flatpak, ~/.local/share/applications; registry on Windows)
QList<FileEntry> installedApps(int days = 30);
// Launch a .desktop entry. Returns an error message, empty on success.
QString launch(const QString &desktopFile);

} // namespace Recent
