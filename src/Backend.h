#pragma once

#include <QDateTime>
#include <QList>
#include <QString>
#include <QStringList>

#include <functional>
#include <memory>
#include <stdexcept>

struct FileEntry {
    QString name;
    bool isDir = false;
    bool isLink = false;
    bool hidden = false;
    qint64 size = 0;
    QDateTime modified;
    quint32 permissions = 0; // unix mode bits (0777 etc.)
    QString owner;
    QString fullPath; // set for virtual folders (Recent), where items live elsewhere
    QString location; // parent folder shown for virtual folders
    QString iconName; // themed icon override (apps in Recently Installed)
};

class BackendError : public std::runtime_error {
public:
    explicit BackendError(const QString &msg) : std::runtime_error(msg.toStdString()) {}
};

class CancelledError : public BackendError {
public:
    CancelledError() : BackendError(QStringLiteral("Cancelled")) {}
};

// Called from worker threads during transfers. Return false to cancel.
using ProgressFn = std::function<bool(const QString &file, qint64 done, qint64 total)>;

// A filesystem the explorer can browse. All methods may block and may throw
// BackendError; the UI calls them from worker threads.
class Backend {
public:
    virtual ~Backend() = default;

    virtual bool isLocal() const = 0;
    virtual bool isReadOnly() const { return false; }
    virtual QString iconName() const { return QStringLiteral("server"); }
    virtual QString displayName() const = 0;
    virtual QString id() const = 0;
    virtual QString homePath() = 0;
    virtual QStringList roots() { return {QStringLiteral("/")}; }

    virtual QList<FileEntry> list(const QString &path) = 0;
    virtual void makeDir(const QString &path) = 0;
    virtual void remove(const QString &path, bool isDir, bool isLink) = 0;
    virtual void rename(const QString &from, const QString &to) = 0;
    virtual bool exists(const QString &path) = 0;

    // Recursive copies between this backend and the local filesystem.
    // Destinations are full paths (not directories to copy into).
    virtual void copyToLocal(const QString &src, const QString &localDest, const ProgressFn &progress) = 0;
    virtual void copyFromLocal(const QString &localSrc, const QString &dest, const ProgressFn &progress) = 0;

    // Path helpers (remote paths always use '/')
    virtual QString join(const QString &dir, const QString &name) const;
    virtual QString parent(const QString &path) const;
    virtual QString normalize(const QString &path) const;
    QString fileName(const QString &path) const;

    // Connection management (no-ops for local)
    virtual bool isAlive() { return true; }
    virtual void reconnect() {}
    virtual void keepAlive() {}
};
