#pragma once

#include <QList>
#include <QObject>
#include <QString>

#include <functional>

struct Drive {
    QString device;     // /dev/nvme0n1p3 (empty on Windows)
    QString name;       // display name
    QString fsType;
    QString mountPoint; // empty = not mounted
    qint64 size = 0;    // partition size
    qint64 fsSize = 0;  // filesystem size (mounted only)
    qint64 avail = 0;   // free bytes (mounted only)
    bool isWindows = false;
    bool isRoot = false;
    bool removable = false;
    bool userMounted = false; // mounted under /run/media etc., so the user can unmount it

    bool mounted() const { return !mountPoint.isEmpty(); }
};

namespace Drives {

// Mounted and (on Linux) mountable-but-unmounted partitions, e.g. a dual-boot Windows drive.
QList<Drive> list(bool includeUnmounted);

// Change-detection key for polling.
QString signature(const QList<Drive> &drives);

// udisks2 mount/unmount (Linux). done(ok, mountPointOrError) runs on the GUI thread.
void mount(const QString &device, bool readOnly, QObject *ctx, std::function<void(bool, QString)> done,
           const QString &fsType = {});
void unmount(const QString &device, QObject *ctx, std::function<void(bool, QString)> done);

// True when an NTFS mount failed because Windows hibernated / Fast Startup left it dirty.
bool isDirtyNtfsError(const QString &error);

} // namespace Drives
