#include "Recent.h"

#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QLocale>
#include <QProcess>
#include <QRegularExpression>
#include <QSet>
#include <QSettings>
#include <QStandardPaths>
#include <QTextStream>

#include <sys/stat.h>

namespace {

QString prettyDir(const QString &dir)
{
    const QString home = QDir::homePath();
    if (dir == home)
        return QStringLiteral("~");
    if (dir.startsWith(home + '/'))
        return QStringLiteral("~") + dir.mid(home.size());
    return dir;
}

// Files in $HOME modified within [from, to). Skips hidden folders and build junk.
QList<FileEntry> modifiedBetween(const QDateTime &from, const QDateTime &to)
{
    static const QSet<QString> skip{"node_modules", "__pycache__", "site-packages", "venv", "target",
                                    "CMakeFiles", "steamapps", "Steam", "snap", "go", "Trash"};
    QList<FileEntry> out;
    QElapsedTimer timer;
    timer.start();
    QStringList stack{QDir::homePath()};
    qint64 visited = 0;

    while (!stack.isEmpty() && timer.elapsed() < 6000 && visited < 400000) {
        const QString dir = stack.takeLast();
        const QFileInfoList infos = QDir(dir).entryInfoList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::NoSymLinks, QDir::NoSort);
        for (const QFileInfo &fi : infos) {
            ++visited;
            if (fi.isDir()) {
                if (!skip.contains(fi.fileName()))
                    stack << fi.absoluteFilePath();
                continue;
            }
            const QDateTime m = fi.lastModified();
            if (m < from || m >= to)
                continue;
            FileEntry e;
            e.name = fi.fileName();
            e.fullPath = fi.absoluteFilePath();
            e.location = prettyDir(fi.absolutePath());
            e.size = fi.size();
            e.modified = m;
            e.permissions = 0644;
            e.owner = fi.owner();
            out << e;
        }
    }
    std::sort(out.begin(), out.end(), [](const FileEntry &a, const FileEntry &b) { return a.modified > b.modified; });
    if (out.size() > 2000)
        out.erase(out.begin() + 2000, out.end());
    return out;
}

struct DesktopInfo {
    QString name, icon, exec;
    bool terminal = false;
    bool valid = false;
};

DesktopInfo readDesktop(const QString &path)
{
    DesktopInfo d;
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text))
        return d;
    QTextStream ts(&f);
    bool inEntry = false;
    QString localName;
    const QString lang = QLocale().name().section('_', 0, 0);
    bool noDisplay = false, hidden = false;
    QString type;
    while (!ts.atEnd()) {
        const QString line = ts.readLine().trimmed();
        if (line.startsWith('[')) {
            inEntry = line == QLatin1String("[Desktop Entry]");
            continue;
        }
        if (!inEntry || line.isEmpty() || line.startsWith('#'))
            continue;
        const int eq = line.indexOf('=');
        if (eq < 0)
            continue;
        const QString key = line.left(eq).trimmed(), val = line.mid(eq + 1).trimmed();
        if (key == QLatin1String("Name"))
            d.name = val;
        else if (key == QStringLiteral("Name[%1]").arg(lang))
            localName = val;
        else if (key == QLatin1String("Icon"))
            d.icon = val;
        else if (key == QLatin1String("Exec"))
            d.exec = val;
        else if (key == QLatin1String("Terminal"))
            d.terminal = val == QLatin1String("true");
        else if (key == QLatin1String("NoDisplay"))
            noDisplay = val == QLatin1String("true");
        else if (key == QLatin1String("Hidden"))
            hidden = val == QLatin1String("true");
        else if (key == QLatin1String("Type"))
            type = val;
    }
    if (!localName.isEmpty())
        d.name = localName;
    d.valid = !d.name.isEmpty() && !noDisplay && !hidden && (type.isEmpty() || type == QLatin1String("Application"));
    return d;
}

QDateTime lstatTime(const QString &path)
{
#ifndef Q_OS_WIN
    struct stat st {};
    if (::lstat(QFile::encodeName(path).constData(), &st) == 0)
        return QDateTime::fromSecsSinceEpoch(st.st_mtime);
#endif
    return QFileInfo(path).lastModified();
}

void addApp(QList<FileEntry> &out, QSet<QString> &seen, const QString &desktopPath, const QDateTime &when, const QString &source)
{
    const QString id = QFileInfo(desktopPath).fileName();
    if (seen.contains(id))
        return;
    const DesktopInfo d = readDesktop(desktopPath);
    if (!d.valid)
        return;
    seen.insert(id);
    FileEntry e;
    e.name = d.name;
    e.fullPath = desktopPath;
    e.iconName = d.icon;
    e.location = source;
    e.modified = when;
    e.permissions = 0644;
    out << e;
}

} // namespace

namespace Recent {

bool isVirtual(const QString &path) { return path.startsWith(QLatin1String("recent:")); }

QString label(const QString &path)
{
    if (path == Today)
        return QObject::tr("Modified Today");
    if (path == Yesterday)
        return QObject::tr("Modified Yesterday");
    if (path == Installed)
        return QObject::tr("Recently Installed");
    return path;
}

QString icon(const QString &path)
{
    if (path == Installed)
        return QStringLiteral("package");
    if (path == Yesterday)
        return QStringLiteral("history");
    return QStringLiteral("clock");
}

QList<FileEntry> list(const QString &path)
{
    const QDateTime startToday(QDate::currentDate(), QTime(0, 0));
    if (path == Today)
        return modifiedBetween(startToday, QDateTime::currentDateTime().addSecs(3600));
    if (path == Yesterday)
        return modifiedBetween(startToday.addDays(-1), startToday);
    if (path == Installed)
        return installedApps();
    throw BackendError(QStringLiteral("Unknown location %1").arg(path));
}

QList<FileEntry> installedApps(int days)
{
    QList<FileEntry> out;
    QSet<QString> seen;
    const QDateTime since = QDateTime::currentDateTime().addDays(-days);

#ifdef Q_OS_WIN
    for (const QString &root : {QStringLiteral("HKEY_LOCAL_MACHINE\\Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall"),
                                QStringLiteral("HKEY_CURRENT_USER\\Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall")}) {
        QSettings reg(root, QSettings::NativeFormat);
        for (const QString &g : reg.childGroups()) {
            reg.beginGroup(g);
            const QString name = reg.value("DisplayName").toString();
            const QDate date = QDate::fromString(reg.value("InstallDate").toString(), QStringLiteral("yyyyMMdd"));
            reg.endGroup();
            if (name.isEmpty() || !date.isValid() || QDateTime(date, QTime(12, 0)) < since || seen.contains(name))
                continue;
            seen.insert(name);
            FileEntry e;
            e.name = name;
            e.modified = QDateTime(date, QTime(12, 0));
            e.location = QStringLiteral("Windows");
            out << e;
        }
    }
#else
    // pacman: "[2026-11-20T14:02:11+0100] [ALPM] installed foo (1.0-1)"
    QHash<QString, QDateTime> installed;
    QFile log(QStringLiteral("/var/log/pacman.log"));
    if (log.open(QIODevice::ReadOnly | QIODevice::Text)) {
        if (log.size() > 8 * 1024 * 1024)
            log.seek(log.size() - 8 * 1024 * 1024);
        static const QRegularExpression re(QStringLiteral(R"(^\[([^\]]+)\] \[ALPM\] installed (\S+) )"));
        QTextStream ts(&log);
        while (!ts.atEnd()) {
            const auto m = re.match(ts.readLine());
            if (!m.hasMatch())
                continue;
            QDateTime t = QDateTime::fromString(m.captured(1), Qt::ISODate);
            if (!t.isValid())
                t = QDateTime::fromString(m.captured(1).left(16), QStringLiteral("yyyy-MM-dd HH:mm"));
            if (t.isValid() && t >= since)
                installed.insert(m.captured(2), t);
        }
    }
    if (!installed.isEmpty()) {
        // /var/lib/pacman/local/<name>-<ver>-<rel>/files lists the package's .desktop files
        const QDir local(QStringLiteral("/var/lib/pacman/local"));
        for (const QString &dir : local.entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
            const QString pkg = dir.section('-', 0, -3);
            auto it = installed.constFind(pkg);
            if (it == installed.constEnd())
                continue;
            QFile files(local.filePath(dir + QStringLiteral("/files")));
            if (!files.open(QIODevice::ReadOnly | QIODevice::Text))
                continue;
            QTextStream ts(&files);
            while (!ts.atEnd()) {
                const QString line = ts.readLine();
                if (line.startsWith(QLatin1String("usr/share/applications/")) && line.endsWith(QLatin1String(".desktop")))
                    addApp(out, seen, '/' + line, *it, QStringLiteral("pacman · %1").arg(pkg));
            }
        }
    }

    // Flatpak (export symlinks are created at install time) and per-user entries (Steam games, etc.)
    const QList<std::pair<QString, QString>> dirs{
        {QStringLiteral("/var/lib/flatpak/exports/share/applications"), QStringLiteral("Flatpak")},
        {QDir::homePath() + QStringLiteral("/.local/share/flatpak/exports/share/applications"), QStringLiteral("Flatpak (user)")},
        {QDir::homePath() + QStringLiteral("/.local/share/applications"), QStringLiteral("User")},
    };
    for (const auto &[dir, source] : dirs) {
        const QDir d(dir);
        for (const QString &f : d.entryList({QStringLiteral("*.desktop")}, QDir::Files | QDir::System)) {
            const QString p = d.filePath(f);
            const QDateTime t = lstatTime(p);
            if (t >= since)
                addApp(out, seen, p, t, source);
        }
    }
#endif
    std::sort(out.begin(), out.end(), [](const FileEntry &a, const FileEntry &b) { return a.modified > b.modified; });
    return out;
}

QString launch(const QString &desktopFile)
{
    const DesktopInfo d = readDesktop(desktopFile);
    if (d.exec.isEmpty())
        return QObject::tr("%1 has no command to run.").arg(QFileInfo(desktopFile).fileName());
    QString cmd = d.exec;
    cmd.remove(QRegularExpression(QStringLiteral("%[fFuUdDnNickvm]")));
    cmd.replace(QStringLiteral("%%"), QStringLiteral("%"));
    cmd = cmd.trimmed();
    bool ok;
    if (d.terminal) {
        const QString term = QStandardPaths::findExecutable(qEnvironmentVariable("TERMINAL", QStringLiteral("kitty")));
        ok = !term.isEmpty() && QProcess::startDetached(term, {QStringLiteral("-e"), QStringLiteral("sh"), QStringLiteral("-c"), cmd});
    } else {
        ok = QProcess::startDetached(QStringLiteral("sh"), {QStringLiteral("-c"), cmd}, QDir::homePath());
    }
    return ok ? QString() : QObject::tr("Could not start: %1").arg(cmd);
}

} // namespace Recent
