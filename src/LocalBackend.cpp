#include "LocalBackend.h"

#include "Recent.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSysInfo>

std::shared_ptr<LocalBackend> LocalBackend::instance()
{
    static auto inst = std::make_shared<LocalBackend>();
    return inst;
}

QString LocalBackend::displayName() const
{
    return QSysInfo::machineHostName().isEmpty() ? QStringLiteral("This PC") : QSysInfo::machineHostName();
}

QString LocalBackend::homePath() { return QDir::homePath(); }

QStringList LocalBackend::roots()
{
    QStringList out;
    for (const QFileInfo &fi : QDir::drives())
        out << fi.absoluteFilePath();
    return out;
}

static quint32 toUnixPerms(QFile::Permissions p)
{
    quint32 m = 0;
    if (p & QFile::ReadOwner) m |= 0400;
    if (p & QFile::WriteOwner) m |= 0200;
    if (p & QFile::ExeOwner) m |= 0100;
    if (p & QFile::ReadGroup) m |= 0040;
    if (p & QFile::WriteGroup) m |= 0020;
    if (p & QFile::ExeGroup) m |= 0010;
    if (p & QFile::ReadOther) m |= 0004;
    if (p & QFile::WriteOther) m |= 0002;
    if (p & QFile::ExeOther) m |= 0001;
    return m;
}

QList<FileEntry> LocalBackend::list(const QString &path)
{
    if (Recent::isVirtual(path))
        return Recent::list(path);
    QDir d(path);
    if (!d.exists())
        throw BackendError(QStringLiteral("No such directory: %1").arg(path));
    if (!QFileInfo(path).isReadable())
        throw BackendError(QStringLiteral("Permission denied: %1").arg(path));

    const QFileInfoList infos = d.entryInfoList(
        QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System, QDir::NoSort);
    QList<FileEntry> out;
    out.reserve(infos.size());
    for (const QFileInfo &fi : infos) {
        FileEntry e;
        e.name = fi.fileName();
        e.isDir = fi.isDir();
        e.isLink = fi.isSymLink();
        e.hidden = fi.isHidden();
        e.size = fi.isDir() ? 0 : fi.size();
        e.modified = fi.lastModified();
        e.permissions = toUnixPerms(fi.permissions());
        e.owner = fi.owner();
        out << e;
    }
    return out;
}

void LocalBackend::makeDir(const QString &path)
{
    if (!QDir().mkdir(path))
        throw BackendError(QStringLiteral("Could not create folder %1").arg(path));
}

void LocalBackend::remove(const QString &path, bool, bool)
{
    // Local deletes go to the trash so they can be undone.
    if (!QFile::moveToTrash(path))
        throw BackendError(QStringLiteral("Could not move %1 to the trash").arg(path));
}

void LocalBackend::rename(const QString &from, const QString &to)
{
    if (QFileInfo::exists(to))
        throw BackendError(QStringLiteral("%1 already exists").arg(to));
    if (!QDir().rename(from, to))
        throw BackendError(QStringLiteral("Could not rename %1 to %2").arg(from, to));
}

bool LocalBackend::exists(const QString &path) { return QFileInfo::exists(path); }

void LocalBackend::copyLocal(const QString &src, const QString &dest, const ProgressFn &progress, int depth)
{
    if (depth > 64)
        throw BackendError(QStringLiteral("Folder nesting too deep at %1").arg(src));
    QFileInfo fi(src);
    if (!fi.exists())
        throw BackendError(QStringLiteral("No such file: %1").arg(src));

    if (fi.isDir()) {
        if (!QDir().mkpath(dest))
            throw BackendError(QStringLiteral("Could not create folder %1").arg(dest));
        const QFileInfoList kids = QDir(src).entryInfoList(
            QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System);
        for (const QFileInfo &k : kids)
            copyLocal(k.absoluteFilePath(), dest + '/' + k.fileName(), progress, depth + 1);
        return;
    }

    QFile in(src);
    if (!in.open(QIODevice::ReadOnly))
        throw BackendError(QStringLiteral("Cannot read %1: %2").arg(src, in.errorString()));
    QFile out(dest);
    if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate))
        throw BackendError(QStringLiteral("Cannot write %1: %2").arg(dest, out.errorString()));

    const qint64 total = in.size();
    qint64 done = 0;
    QByteArray buf(1 << 20, Qt::Uninitialized);
    if (progress && !progress(fi.fileName(), 0, total))
        throw CancelledError();
    while (true) {
        const qint64 n = in.read(buf.data(), buf.size());
        if (n < 0)
            throw BackendError(QStringLiteral("Read error on %1").arg(src));
        if (n == 0)
            break;
        if (out.write(buf.constData(), n) != n)
            throw BackendError(QStringLiteral("Write error on %1: %2").arg(dest, out.errorString()));
        done += n;
        if (progress && !progress(fi.fileName(), done, total)) {
            out.close();
            out.remove();
            throw CancelledError();
        }
    }
    out.setPermissions(in.permissions());
}

void LocalBackend::copyToLocal(const QString &src, const QString &localDest, const ProgressFn &progress)
{
    copyLocal(src, localDest, progress);
}

void LocalBackend::copyFromLocal(const QString &localSrc, const QString &dest, const ProgressFn &progress)
{
    copyLocal(localSrc, dest, progress);
}

QString LocalBackend::join(const QString &dir, const QString &name) const
{
    return QDir(dir).filePath(name);
}

QString LocalBackend::parent(const QString &path) const
{
    if (Recent::isVirtual(path))
        return path;
    QDir d(path);
    if (!d.cdUp())
        return normalize(path);
    return d.absolutePath();
}

QString LocalBackend::normalize(const QString &path) const
{
    QString p = path.trimmed();
    if (p.isEmpty())
        return QDir::homePath();
    if (Recent::isVirtual(p))
        return p;
    if (p == QLatin1String("~") || p.startsWith(QLatin1String("~/")))
        p = QDir::homePath() + p.mid(1);
    return QDir::cleanPath(QDir(p).absolutePath());
}
