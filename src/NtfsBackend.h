#pragma once

#include "Backend.h"

#include <QByteArray>
#include <QHash>

#include <memory>
#include <mutex>

class QFile;

// Read-only NTFS reader in user space: no kernel driver, no ntfs-3g.
// Opens the raw partition (directly if readable, otherwise via udisks2,
// which asks for authorisation through polkit) and parses NTFS itself.
class NtfsBackend : public Backend {
public:
    NtfsBackend(QString device, QString label);
    ~NtfsBackend() override;

    bool isLocal() const override { return false; }
    bool isReadOnly() const override { return true; }
    QString iconName() const override { return QStringLiteral("windows"); }
    QString displayName() const override;
    QString id() const override { return QStringLiteral("ntfs:") + m_device; }
    QString homePath() override { return QStringLiteral("/"); }

    QList<FileEntry> list(const QString &path) override;
    void makeDir(const QString &) override { readOnly(); }
    void remove(const QString &, bool, bool) override { readOnly(); }
    void rename(const QString &, const QString &) override { readOnly(); }
    bool exists(const QString &path) override;

    void copyToLocal(const QString &src, const QString &localDest, const ProgressFn &progress) override;
    void copyFromLocal(const QString &, const QString &, const ProgressFn &) override { readOnly(); }

    bool isAlive() override;
    void reconnect() override; // opens the device and reads the boot sector + $MFT

    // --- low level, public for tests
    struct Run {
        qint64 vcn, lcn, len; // lcn < 0 = sparse
    };
    struct Attr {
        quint32 type = 0;
        QString name;
        quint16 id = 0;
        quint16 flags = 0;
        bool nonResident = false;
        QByteArray resident;
        QList<Run> runs;
        qint64 startVcn = 0;
        qint64 dataSize = 0, allocSize = 0, initSize = 0;
        int compUnit = 0;
    };
    struct DirEntry {
        QString name;
        quint64 ref = 0;
        quint32 flags = 0; // FILE_NAME attribute flags
        qint64 size = 0;
        quint64 mtime = 0; // Windows FILETIME
        bool isDir = false;
    };

private:
    [[noreturn]] static void readOnly();
    void openDevice();
    void readAt(qint64 off, char *buf, qint64 len);
    QByteArray readRecord(quint64 n);
    void applyFixups(QByteArray &buf, const char *magic) const;
    QList<Attr> parseAttrs(const QByteArray &rec) const;
    QList<Attr> attributes(quint64 rec, quint32 type, const QString &name, bool anyName = false);
    Attr merged(const QList<Attr> &segments) const;
    QByteArray readAll(const Attr &a);
    void readRuns(const QList<Run> &runs, qint64 off, char *buf, qint64 len);
    QList<DirEntry> listDir(quint64 rec);
    quint64 resolve(const QString &path, int depth = 0);
    QString reparseTarget(quint64 rec, const QString &parentPath, quint32 *tag = nullptr);
    void parseIndexEntries(const QByteArray &buf, int start, int end, QList<DirEntry> &out) const;
    qint64 fileSize(quint64 rec);

    QString m_device;
    QString m_label;
    std::unique_ptr<QFile> m_dev;
    qint64 m_clusterSize = 4096;
    qint64 m_recordSize = 1024;
    qint64 m_indexSize = 4096;
    qint64 m_mftLcn = 0;
    QList<Run> m_mftRuns;
    QHash<quint64, QByteArray> m_recCache;
    QHash<quint64, QList<DirEntry>> m_dirCache;
    QHash<QString, quint64> m_pathCache;
    mutable std::recursive_mutex m_mx;
};

namespace Lznt1 {
// Decompresses LZNT1 data (NTFS compression); returns at most maxOut bytes.
QByteArray decompress(const QByteArray &in, qint64 maxOut);
}
