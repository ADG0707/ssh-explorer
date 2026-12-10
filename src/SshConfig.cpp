#include "SshConfig.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSet>
#include <QSettings>
#include <QTextStream>
#include <QUrl>

QString SshHost::tooltip() const
{
    QStringList lines;
    lines << QStringLiteral("<b>%1</b>").arg(alias.toHtmlEscaped());
    const QString h = hostName.isEmpty() ? target : hostName;
    const QString u = !user.isEmpty() ? user : configUser;
    const int p = port > 0 ? port : configPort;
    QString addr = h;
    if (!u.isEmpty())
        addr = u + '@' + addr;
    if (p > 0 && p != 22)
        addr += ':' + QString::number(p);
    lines << addr.toHtmlEscaped();
    if (!proxyJump.isEmpty())
        lines << QStringLiteral("via %1").arg(proxyJump.toHtmlEscaped());
    lines << QStringLiteral("<i>from %1</i>").arg(source);
    return lines.join(QStringLiteral("<br>"));
}

namespace SshConfig {

QString sshDir() { return QDir::homePath() + QStringLiteral("/.ssh"); }
QString configPath() { return sshDir() + QStringLiteral("/config"); }

static QString expandHome(QString p)
{
    if (p == QLatin1String("~") || p.startsWith(QLatin1String("~/")))
        p = QDir::homePath() + p.mid(1);
    return p;
}

// Splits on whitespace, honouring "double quotes".
static QStringList splitArgs(const QString &s)
{
    QStringList out;
    QString cur;
    bool quoted = false, any = false;
    for (QChar c : s) {
        if (c == '"') {
            quoted = !quoted;
            any = true;
        } else if (c.isSpace() && !quoted) {
            if (any || !cur.isEmpty())
                out << cur;
            cur.clear();
            any = false;
        } else {
            cur += c;
        }
    }
    if (any || !cur.isEmpty())
        out << cur;
    return out;
}

static bool isPattern(const QString &s)
{
    return s.contains('*') || s.contains('?') || s.startsWith('!');
}

static void parseConfig(const QString &path, QList<SshHost> &hosts, int depth)
{
    if (depth > 8)
        return;
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text))
        return;

    static const QRegularExpression re(QStringLiteral(R"(^(\S+?)\s*(?:=\s*|\s+)(.*)$)"));
    QList<int> current;
    QTextStream ts(&f);
    while (!ts.atEnd()) {
        const QString line = ts.readLine().trimmed();
        if (line.isEmpty() || line.startsWith('#'))
            continue;
        const auto m = re.match(line);
        if (!m.hasMatch())
            continue;
        const QString key = m.captured(1).toLower();
        const QString val = m.captured(2).trimmed();

        if (key == QLatin1String("include")) {
            for (QString inc : splitArgs(val)) {
                inc = expandHome(inc);
                if (QDir::isRelativePath(inc))
                    inc = sshDir() + '/' + inc;
                const QFileInfo fi(inc);
                const QDir dir(fi.path());
                const QStringList matches = dir.entryList({fi.fileName()}, QDir::Files, QDir::Name);
                for (const QString &name : matches)
                    parseConfig(dir.filePath(name), hosts, depth + 1);
            }
        } else if (key == QLatin1String("host")) {
            current.clear();
            for (const QString &pat : splitArgs(val)) {
                if (isPattern(pat))
                    continue;
                int idx = -1;
                for (int i = 0; i < hosts.size(); ++i)
                    if (hosts[i].alias.compare(pat, Qt::CaseInsensitive) == 0) { idx = i; break; }
                if (idx < 0) {
                    SshHost h;
                    h.alias = pat;
                    h.target = pat;
                    h.source = QStringLiteral("SSH Config");
                    hosts << h;
                    idx = hosts.size() - 1;
                }
                current << idx;
            }
        } else if (key == QLatin1String("match")) {
            current.clear();
        } else {
            // ssh semantics: first value wins
            for (int idx : current) {
                SshHost &h = hosts[idx];
                if (key == QLatin1String("hostname") && h.hostName.isEmpty())
                    h.hostName = val;
                else if (key == QLatin1String("user") && h.configUser.isEmpty())
                    h.configUser = val;
                else if (key == QLatin1String("port") && h.configPort == 0)
                    h.configPort = val.toInt();
                else if (key == QLatin1String("proxyjump") && h.proxyJump.isEmpty())
                    h.proxyJump = val;
            }
        }
    }
}

static void parseKnownHosts(const QString &path, QList<SshHost> &out, const QSet<QString> &skip)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text))
        return;
    QSet<QString> seen = skip;
    static const QRegularExpression bracketed(QStringLiteral(R"(^\[(.+)\]:(\d+)$)"));
    QTextStream ts(&f);
    while (!ts.atEnd()) {
        const QString line = ts.readLine().trimmed();
        if (line.isEmpty() || line.startsWith('#') || line.startsWith('@') || line.startsWith('|'))
            continue; // comments, markers, hashed hosts
        const QString first = line.section(QRegularExpression(QStringLiteral("\\s+")), 0, 0);
        const QString name = first.section(',', 0, 0);
        if (name.isEmpty() || isPattern(name))
            continue;
        QString host = name;
        int port = 0;
        const auto m = bracketed.match(name);
        if (m.hasMatch()) {
            host = m.captured(1);
            port = m.captured(2).toInt();
        }
        const QString key = (host + ':' + QString::number(port)).toLower();
        if (seen.contains(host.toLower()) || seen.contains(key))
            continue;
        seen.insert(key);

        SshHost h;
        h.alias = port > 0 ? QStringLiteral("%1:%2").arg(host).arg(port) : host;
        h.target = host;
        h.port = port;
        h.hostName = host;
        h.source = QStringLiteral("Known Hosts");
        out << h;
    }
}

#ifdef Q_OS_WIN
static void loadPuttySessions(QList<SshHost> &out)
{
    QSettings reg(QStringLiteral("HKEY_CURRENT_USER\\Software\\SimonTatham\\PuTTY\\Sessions"),
                  QSettings::NativeFormat);
    for (const QString &group : reg.childGroups()) {
        reg.beginGroup(group);
        QString host = reg.value(QStringLiteral("HostName")).toString();
        const QString proto = reg.value(QStringLiteral("Protocol"), QStringLiteral("ssh")).toString();
        if (!host.isEmpty() && proto == QLatin1String("ssh")) {
            SshHost h;
            h.alias = QUrl::fromPercentEncoding(group.toUtf8());
            h.user = reg.value(QStringLiteral("UserName")).toString();
            if (host.contains('@')) {
                if (h.user.isEmpty())
                    h.user = host.section('@', 0, 0);
                host = host.section('@', 1);
            }
            h.target = host;
            h.hostName = host;
            const int port = reg.value(QStringLiteral("PortNumber"), 22).toInt();
            h.port = port == 22 ? 0 : port;
            h.source = QStringLiteral("PuTTY");
            out << h;
        }
        reg.endGroup();
    }
}
#endif

QList<SshHost> loadHosts()
{
    QList<SshHost> hosts;
    parseConfig(configPath(), hosts, 0);

    QSet<QString> known;
    for (const SshHost &h : hosts) {
        known.insert(h.alias.toLower());
        if (!h.hostName.isEmpty())
            known.insert(h.hostName.toLower());
    }

    QList<SshHost> extra;
    parseKnownHosts(sshDir() + QStringLiteral("/known_hosts"), extra, known);
#ifdef Q_OS_WIN
    loadPuttySessions(extra);
#endif
    std::sort(extra.begin(), extra.end(), [](const SshHost &a, const SshHost &b) {
        return a.alias.compare(b.alias, Qt::CaseInsensitive) < 0;
    });
    hosts << extra;
    return hosts;
}

QString appendHost(const QString &alias, const QString &hostName, const QString &user, int port)
{
    QDir().mkpath(sshDir());
    QFile::setPermissions(sshDir(), QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);

    QFile f(configPath());
    const bool existed = f.exists();
    if (!f.open(QIODevice::Append | QIODevice::Text))
        return f.errorString();

    QTextStream ts(&f);
    if (existed && f.size() > 0)
        ts << '\n';
    ts << "Host " << alias << '\n';
    ts << "    HostName " << hostName << '\n';
    if (!user.isEmpty())
        ts << "    User " << user << '\n';
    if (port > 0 && port != 22)
        ts << "    Port " << port << '\n';
    ts.flush();
    f.close();
    if (!existed)
        QFile::setPermissions(configPath(), QFile::ReadOwner | QFile::WriteOwner);
    return {};
}

} // namespace SshConfig
