#include "Drives.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocale>
#include <QPointer>
#include <QProcess>
#include <QSet>
#include <QStorageInfo>

namespace {

QString fmtSize(qint64 b) { return QLocale().formattedDataSize(b, 1, QLocale::DataSizeTraditionalFormat); }

qint64 num(const QJsonValue &v)
{
    if (v.isDouble())
        return static_cast<qint64>(v.toDouble());
    return v.toString().toLongLong();
}

bool flag(const QJsonValue &v)
{
    if (v.isBool())
        return v.toBool();
    return v.toString() == QLatin1String("1") || v.toString() == QLatin1String("true");
}

bool hiddenMount(const QString &mp)
{
    static const QStringList prefixes{"/boot", "/efi", "/snap", "/var", "/srv", "/tmp", "/opt", "/usr", "/root", "/home", "/nix"};
    if (mp == QLatin1String("[SWAP]"))
        return true;
    for (const QString &p : prefixes)
        if (mp == p || mp.startsWith(p + '/'))
            return true;
    return false;
}

#ifdef Q_OS_LINUX
QJsonDocument runLsblk()
{
    // test hook: feed recorded lsblk output
    if (const QString f = qEnvironmentVariable("SSH_EXPLORER_LSBLK_JSON"); !f.isEmpty()) {
        QFile file(f);
        if (file.open(QIODevice::ReadOnly))
            return QJsonDocument::fromJson(file.readAll());
    }
    const QStringList baseCols{"PATH", "LABEL", "PARTLABEL", "FSTYPE", "SIZE", "FSAVAIL", "FSSIZE", "TYPE", "RM", "HOTPLUG", "PARTTYPENAME"};
    for (const QString &mpCol : {QStringLiteral("MOUNTPOINTS"), QStringLiteral("MOUNTPOINT")}) {
        QProcess p;
        p.start(QStringLiteral("lsblk"), {"-J", "-b", "-o", (baseCols + QStringList{mpCol}).join(',')});
        if (!p.waitForFinished(3000) || p.exitCode() != 0)
            continue;
        const QJsonDocument doc = QJsonDocument::fromJson(p.readAllStandardOutput());
        if (doc.isObject())
            return doc;
    }
    return {};
}

void walk(const QJsonArray &nodes, QList<Drive> &out, QSet<QString> &seen, bool includeUnmounted)
{
    for (const QJsonValue &nv : nodes) {
        const QJsonObject n = nv.toObject();
        if (n.contains("children"))
            walk(n.value("children").toArray(), out, seen, includeUnmounted);

        const QString fs = n.value("fstype").toString();
        const QString type = n.value("type").toString();
        const QString dev = n.value("path").toString();
        const QString partType = n.value("parttypename").toString();
        if (fs.isEmpty() || dev.isEmpty() || seen.contains(dev))
            continue;
        if (fs == QLatin1String("swap") || fs == QLatin1String("crypto_LUKS") || fs == QLatin1String("LVM2_member") ||
            fs == QLatin1String("linux_raid_member") || fs == QLatin1String("squashfs") || fs == QLatin1String("BitLocker"))
            continue;
        if (type == QLatin1String("loop") || type == QLatin1String("rom"))
            continue;
        if (partType.contains("EFI System", Qt::CaseInsensitive) || partType.contains("Microsoft reserved", Qt::CaseInsensitive) ||
            partType.contains("recovery", Qt::CaseInsensitive) || partType.contains("BIOS boot", Qt::CaseInsensitive))
            continue;

        // pick the most meaningful mount point (btrfs has many subvolumes on one device)
        QStringList mps;
        if (n.contains("mountpoints")) {
            for (const QJsonValue &m : n.value("mountpoints").toArray())
                if (!m.isNull() && !m.toString().isEmpty())
                    mps << m.toString();
        } else if (!n.value("mountpoint").isNull() && !n.value("mountpoint").toString().isEmpty()) {
            mps << n.value("mountpoint").toString();
        }
        std::sort(mps.begin(), mps.end(), [](const QString &a, const QString &b) { return a.size() < b.size(); });
        QString mp;
        for (const QString &m : mps)
            if (m == QLatin1String("/") || !hiddenMount(m)) {
                mp = m;
                break;
            }
        if (!mps.isEmpty() && mp.isEmpty())
            continue; // only mounted somewhere uninteresting (/boot/efi, /var/...)

        Drive d;
        d.device = dev;
        d.fsType = fs;
        d.size = num(n.value("size"));
        d.mountPoint = mp;
        d.removable = flag(n.value("rm")) || flag(n.value("hotplug"));
        d.isWindows = fs.startsWith(QLatin1String("ntfs"));
        d.isRoot = mp == QLatin1String("/");
        d.userMounted = mp.startsWith(QLatin1String("/run/media/")) || mp.startsWith(QLatin1String("/media/")) ||
                        mp.startsWith(QLatin1String("/mnt/"));

        if (!d.mounted()) {
            if (!includeUnmounted)
                continue;
            // tiny unmounted partitions are recovery/boot leftovers
            if (d.size < 1500LL * 1024 * 1024)
                continue;
        }

        if (d.mounted()) {
            d.fsSize = num(n.value("fssize"));
            d.avail = num(n.value("fsavail"));
            if (d.fsSize <= 0) {
                const QStorageInfo si(mp);
                d.fsSize = si.bytesTotal();
                d.avail = si.bytesAvailable();
            }
            if (d.isWindows && QFileInfo::exists(mp + QStringLiteral("/Windows/System32")))
                d.name = QStringLiteral("Windows");
        }

        const QString label = n.value("label").toString();
        const QString partLabel = n.value("partlabel").toString();
        if (!d.name.isEmpty()) {
        } else if (d.isRoot) {
            d.name = QStringLiteral("File System");
        } else if (!label.isEmpty()) {
            d.name = label;
        } else if (d.isWindows && d.size > 30LL * 1024 * 1024 * 1024) {
            d.name = QStringLiteral("Windows");
        } else if (!partLabel.isEmpty() && partLabel != QLatin1String("Basic data partition")) {
            d.name = partLabel;
        } else {
            d.name = QStringLiteral("%1 Volume").arg(fmtSize(d.size));
        }

        seen.insert(dev);
        out << d;
    }
}
#endif

QList<Drive> fromStorageInfo()
{
    QList<Drive> out;
    QSet<QByteArray> seen;
    QList<QStorageInfo> vols = QStorageInfo::mountedVolumes();
    std::sort(vols.begin(), vols.end(), [](const QStorageInfo &a, const QStorageInfo &b) {
        return a.rootPath().size() < b.rootPath().size();
    });
    for (const QStorageInfo &v : vols) {
        if (!v.isValid() || !v.isReady() || v.bytesTotal() <= 0)
            continue;
        const QString root = v.rootPath();
#ifndef Q_OS_WIN
        if (!v.device().startsWith("/dev/") || v.device().startsWith("/dev/loop") || hiddenMount(root))
            continue;
        if (seen.contains(v.device()))
            continue;
        seen.insert(v.device());
#endif
        Drive d;
        d.device = QString::fromLocal8Bit(v.device());
        d.mountPoint = root;
        d.fsType = QString::fromLatin1(v.fileSystemType());
        d.size = d.fsSize = v.bytesTotal();
        d.avail = v.bytesAvailable();
        d.isRoot = root == QLatin1String("/");
#ifdef Q_OS_WIN
        d.name = v.displayName() == root || v.displayName().isEmpty()
                     ? QStringLiteral("Local Disk (%1)").arg(root.left(2))
                     : QStringLiteral("%1 (%2)").arg(v.displayName(), root.left(2));
        d.isWindows = root.startsWith(QLatin1String("C:"), Qt::CaseInsensitive);
#else
        d.name = d.isRoot ? QStringLiteral("File System") : v.displayName();
        if (d.name == root)
            d.name = QFileInfo(root).fileName();
#endif
        out << d;
    }
    return out;
}

void runUdisks(const QStringList &args, QObject *ctx, std::function<void(QString out, bool ok)> done)
{
    auto *p = new QProcess(ctx);
    p->setProcessChannelMode(QProcess::MergedChannels);
    QObject::connect(p, &QProcess::errorOccurred, ctx, [p, done](QProcess::ProcessError e) {
        if (e == QProcess::FailedToStart) {
            p->deleteLater();
            done(QStringLiteral("udisksctl was not found. Install udisks2 (sudo pacman -S udisks2)."), false);
        }
    });
    QObject::connect(p, &QProcess::finished, ctx, [p, done](int code, QProcess::ExitStatus st) {
        p->deleteLater();
        const QString out = QString::fromLocal8Bit(p->readAll()).trimmed();
        done(out, st == QProcess::NormalExit && code == 0);
    });
    p->start(QStringLiteral("udisksctl"), args);
}

} // namespace

namespace Drives {

QList<Drive> list(bool includeUnmounted)
{
#ifdef Q_OS_LINUX
    const QJsonDocument doc = runLsblk();
    if (doc.isObject()) {
        QList<Drive> out;
        QSet<QString> seen;
        walk(doc.object().value("blockdevices").toArray(), out, seen, includeUnmounted);
        if (out.isEmpty())
            return fromStorageInfo(); // containers / unusual setups
        // root first, then mounted, then unmounted; Windows near the top
        std::stable_sort(out.begin(), out.end(), [](const Drive &a, const Drive &b) {
            auto rank = [](const Drive &d) { return d.isRoot ? 0 : d.mounted() ? 1 : d.isWindows ? 2 : 3; };
            return rank(a) < rank(b);
        });
        return out;
    }
#endif
    Q_UNUSED(includeUnmounted)
    return fromStorageInfo();
}

QString signature(const QList<Drive> &drives)
{
    QStringList parts;
    for (const Drive &d : drives)
        parts << d.device + '|' + d.mountPoint + '|' + QString::number(d.avail / (256LL * 1024 * 1024));
    return parts.join(';');
}

void mount(const QString &device, bool readOnly, QObject *ctx, std::function<void(bool, QString)> done, const QString &fsType)
{
    if (fsType.startsWith(QLatin1String("ntfs"))) {
        // Prefer the in-kernel ntfs3 driver; fall back to whatever udisks picks (ntfs-3g)
        QStringList args{QStringLiteral("mount"), QStringLiteral("-b"), device, QStringLiteral("-t"), QStringLiteral("ntfs3")};
        if (readOnly)
            args << QStringLiteral("-o") << QStringLiteral("ro");
        QPointer<QObject> guard(ctx);
        runUdisks(args, ctx, [=](const QString &out, bool ok) {
            if (ok) {
                QString mp = out.section(QStringLiteral(" at "), 1).trimmed();
                if (mp.endsWith('.'))
                    mp.chop(1);
                done(true, mp);
            } else if (guard) {
                mount(device, readOnly, guard, [=](bool ok2, const QString &r2) {
                    done(ok2, ok2 ? r2 : out + QStringLiteral("\n\n") + r2);
                });
            }
        });
        return;
    }
    QStringList args{QStringLiteral("mount"), QStringLiteral("-b"), device};
    if (readOnly)
        args << QStringLiteral("-o") << QStringLiteral("ro");
    runUdisks(args, ctx, [done](const QString &out, bool ok) {
        if (!ok) {
            done(false, out.isEmpty() ? QStringLiteral("Mount failed") : out);
            return;
        }
        // "Mounted /dev/sda1 at /run/media/adrian/DATA"
        QString mp = out.section(QStringLiteral(" at "), 1).trimmed();
        if (mp.endsWith('.'))
            mp.chop(1);
        done(true, mp);
    });
}

void unmount(const QString &device, QObject *ctx, std::function<void(bool, QString)> done)
{
    runUdisks({QStringLiteral("unmount"), QStringLiteral("-b"), device}, ctx,
              [done](const QString &out, bool ok) { done(ok, out); });
}

bool isDirtyNtfsError(const QString &e)
{
    for (const char *k : {"unclean", "hibernat", "Fast Startup", "fast startup", "dirty", "wrong fs type", "metadata kept in Windows cache"})
        if (e.contains(QLatin1String(k), Qt::CaseInsensitive))
            return true;
    return false;
}

} // namespace Drives
