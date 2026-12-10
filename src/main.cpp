#include "MainWindow.h"
#include "Settings.h"
#include "SftpBackend.h"
#include "Theme.h"

#include <QApplication>
#include <QDir>
#include <QIcon>
#include <QSettings>

#include <libssh/libssh.h>

#ifndef _WIN32
#include <csignal>
#endif

// Window managers like Hyprland often run Qt apps without a platform theme,
// which leaves QIcon::fromTheme() empty. Pick an installed icon theme if so.
static void ensureIconTheme()
{
#ifdef Q_OS_LINUX
    const QString current = QIcon::themeName();
    if (!current.isEmpty() && current != QLatin1String("hicolor"))
        return;
    const QStringList candidates{QStringLiteral("Papirus-Dark"), QStringLiteral("Papirus"), QStringLiteral("breeze-dark"),
                                 QStringLiteral("breeze"), QStringLiteral("Adwaita"), QStringLiteral("elementary")};
    QStringList dirs = QIcon::themeSearchPaths();
    dirs << QDir::homePath() + QStringLiteral("/.local/share/icons") << QStringLiteral("/usr/share/icons");
    for (const QString &theme : candidates)
        for (const QString &d : dirs)
            if (QFile::exists(d + '/' + theme + QStringLiteral("/index.theme"))) {
                QIcon::setThemeName(theme);
                return;
            }
#endif
}

int main(int argc, char *argv[])
{
#ifndef _WIN32
    std::signal(SIGPIPE, SIG_IGN); // dead SSH sockets must not kill the app
#endif
    ssh_init();

    int rc = 0;
    {
        QApplication app(argc, argv);
        QApplication::setApplicationName(QStringLiteral("SSH Explorer"));
        QApplication::setOrganizationName(QStringLiteral("ssh-explorer"));
        QApplication::setDesktopFileName(QStringLiteral("ssh-explorer"));
        ensureIconTheme();
        AppSettings::get().load();
        if (QSettings().contains(QStringLiteral("dark")) && !QSettings().contains(QStringLiteral("theme"))) {
            // migrate the old dark/light toggle
            AppSettings::get().theme = QSettings().value(QStringLiteral("dark")).toBool() ? QStringLiteral("Dark") : QStringLiteral("Light");
            AppSettings::get().save();
        }
        Theme::apply();
        SftpBackend::setStreamingEnabled(AppSettings::get().fastTransfers);
        QIcon appIcon = QIcon::fromTheme(QStringLiteral("ssh-explorer"));
        if (appIcon.isNull()) // running from the build folder
            appIcon = QIcon(QCoreApplication::applicationDirPath() + QStringLiteral("/../icons/ssh-explorer.svg"));
        if (appIcon.isNull())
            appIcon = QIcon::fromTheme(QStringLiteral("system-file-manager"));
        QApplication::setWindowIcon(appIcon);

        MainWindow w;
        w.show();
        rc = app.exec();
    }

    ssh_finalize();
    return rc;
}
