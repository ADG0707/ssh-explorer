#include "Backend.h"

#include <QDir>

static bool isWinDrive(const QString &s)
{
    // "/C:" as used by Windows OpenSSH
    return s.size() == 3 && s[0] == '/' && s[1].isLetter() && s[2] == ':';
}

QString Backend::normalize(const QString &path) const
{
    QString p = path.trimmed();
    if (p.isEmpty())
        return QStringLiteral("/");
    p.replace('\\', '/');
    p = QDir::cleanPath(p);
    if (isWinDrive(p))
        p += '/';
    return p;
}

QString Backend::join(const QString &dir, const QString &name) const
{
    if (dir.endsWith('/'))
        return dir + name;
    return dir + '/' + name;
}

QString Backend::parent(const QString &path) const
{
    QString s = normalize(path);
    if (s == QLatin1String("/"))
        return s;
    if (s.endsWith('/'))
        s.chop(1);
    const int i = s.lastIndexOf('/');
    if (i <= 0)
        return QStringLiteral("/");
    QString r = s.left(i);
    if (isWinDrive(r))
        r += '/';
    return r;
}

QString Backend::fileName(const QString &path) const
{
    QString s = path;
    while (s.size() > 1 && s.endsWith('/'))
        s.chop(1);
    const int i = s.lastIndexOf('/');
    return i < 0 ? s : s.mid(i + 1);
}
