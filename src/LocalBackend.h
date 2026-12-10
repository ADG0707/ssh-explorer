#pragma once

#include "Backend.h"

class LocalBackend : public Backend {
public:
    static std::shared_ptr<LocalBackend> instance();

    bool isLocal() const override { return true; }
    QString displayName() const override;
    QString id() const override { return QStringLiteral("local"); }
    QString homePath() override;
    QStringList roots() override;

    QList<FileEntry> list(const QString &path) override;
    void makeDir(const QString &path) override;
    void remove(const QString &path, bool isDir, bool isLink) override;
    void rename(const QString &from, const QString &to) override;
    bool exists(const QString &path) override;

    void copyToLocal(const QString &src, const QString &localDest, const ProgressFn &progress) override;
    void copyFromLocal(const QString &localSrc, const QString &dest, const ProgressFn &progress) override;

    QString join(const QString &dir, const QString &name) const override;
    QString parent(const QString &path) const override;
    QString normalize(const QString &path) const override;

    static void copyLocal(const QString &src, const QString &dest, const ProgressFn &progress, int depth = 0);
};
