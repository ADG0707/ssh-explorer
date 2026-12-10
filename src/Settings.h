#pragma once

#include <QList>
#include <QObject>
#include <QString>

// Something pinned to the sidebar
struct Pin {
    QString label;
    QString kind;   // "local", "ssh", "ntfs"
    QString path;
    QString target; // ssh host (alias/hostname) or ntfs device
    QString user;
    int port = 0;
    bool isDir = true;
}; 

// Every user preference, persisted with QSettings.
struct AppSettings {
    // Appearance
    QString theme = QStringLiteral("Dark");
    QString accent;       // empty = the theme's own accent
    int opacity = 100;    // window background opacity, 40..100 (%)
    int iconSize = 64;    // grid icon size in px
    bool thumbnails = true;

    // Behaviour
    int viewMode = 0;     // 0 grid, 1 list
    bool showHidden = false;
    bool singleClick = false;
    bool confirmTrash = true;
    bool restoreLast = false;
    QString lastPath;
    QString terminal;     // empty = auto-detect
    bool fastTransfers = true; // stream files/folders through the SSH shell on Linux/macOS servers

    // Sidebar
    bool showKnownHosts = true;
    bool showUnmounted = true;
    bool showRecent = true;
    int ntfsMode = 0;     // 0 built-in reader, 1 mount with kernel driver (udisks2)
    QList<Pin> pins;

    static AppSettings &get();
    void load();
    void save() const;
};

// Emits changed() whenever settings are modified from the UI.
class SettingsBus : public QObject {
    Q_OBJECT
public:
    static SettingsBus *instance();
    void notify() { emit changed(); }

signals:
    void changed();
};
