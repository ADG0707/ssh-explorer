#pragma once

#include <QList>
#include <QString>

struct SshHost {
    QString alias;      // name shown in the sidebar
    QString target;     // passed to libssh as the host (alias for ssh-config entries)
    QString user;       // explicit override, empty = from ssh config
    int port = 0;       // explicit override, 0 = from ssh config
    QString hostName;   // informational (HostName from config)
    QString configUser; // informational (User from config)
    int configPort = 0; // informational (Port from config)
    QString proxyJump;  // informational
    QString source;     // "SSH Config", "Known Hosts", "PuTTY"

    QString tooltip() const;
};

namespace SshConfig {

QString sshDir();
QString configPath();

// All saved hosts on this PC: ~/.ssh/config (with Include), ~/.ssh/known_hosts
// (unhashed entries), and PuTTY sessions on Windows.
QList<SshHost> loadHosts();

// Appends a Host block to ~/.ssh/config. Returns an error message or empty on success.
QString appendHost(const QString &alias, const QString &hostName, const QString &user, int port);

} // namespace SshConfig
