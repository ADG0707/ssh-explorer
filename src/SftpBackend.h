#pragma once

#include "Backend.h"

#include <libssh/callbacks.h>
#include <libssh/libssh.h>
#include <libssh/sftp.h>

#include <atomic>
#include <mutex>
#include <optional>

// Async SFTP reads/writes exist from libssh 0.11 on
#if defined(LIBSSH_VERSION_INT) && LIBSSH_VERSION_INT >= SSH_VERSION_INT(0, 11, 0)
#define SSHX_HAVE_SFTP_AIO 1
#endif

// UI callbacks used during connect. They are invoked from the worker thread
// and must marshal to the GUI thread themselves.
struct Prompter {
    std::function<bool(const QString &title, const QString &text)> confirm;
    std::function<std::optional<QString>(const QString &title, const QString &label, bool secret)> ask;
};

class SftpBackend : public Backend {
public:
    // host: an alias from ~/.ssh/config, a hostname, or user@host.
    // user/port override what the ssh config says (empty / 0 = use config).
    SftpBackend(QString host, QString user, int port, Prompter prompter);
    ~SftpBackend() override;

    bool isLocal() const override { return false; }
    QString displayName() const override;
    QString id() const override;
    QString homePath() override;

    QList<FileEntry> list(const QString &path) override;
    void makeDir(const QString &path) override;
    void remove(const QString &path, bool isDir, bool isLink) override;
    void rename(const QString &from, const QString &to) override;
    bool exists(const QString &path) override;

    void copyToLocal(const QString &src, const QString &localDest, const ProgressFn &progress) override;
    void copyFromLocal(const QString &localSrc, const QString &dest, const ProgressFn &progress) override;

    bool isAlive() override;
    void reconnect() override;
    void keepAlive() override;

    QString hostTarget() const { return m_host; }
    QString userOverride() const { return m_user; }
    int portOverride() const { return m_port; }

    // Arguments for running `ssh` in a terminal against the same host.
    QStringList sshCommand() const;

    // "stream" (cat/tar over the SSH shell), "sftp-async" or "sftp"
    QString transferMode() const;

    // Global switch (Settings → Behaviour → Fast transfers)
    static void setStreamingEnabled(bool on) { s_streaming = on; }

private:
    void connectNoLock();
    void disconnectNoLock();
    void ensure();
    void verifyHostKey();
    void authenticate();
    int authKeyboardInteractive();
    QString sftpErr(const QString &what) const;
    void probeShell();

    // --- shell streaming (Linux/macOS/BSD servers)
    bool canStream(const QString &remotePath) const;
    ssh_channel openExec(const QString &cmd);
    QString execCapture(const QString &cmd, int *exitCode);
    int finishExec(ssh_channel ch, QString *stderrText, bool sendEof);
    void streamDownloadFile(const QString &src, const QString &localDest, const ProgressFn &progress);
    void streamDownloadParallel(const QString &src, const QString &localDest, qint64 size, const ProgressFn &progress);
    void streamUploadFile(const QString &localSrc, const QString &dest, const ProgressFn &progress);
    void streamDownloadDir(const QString &src, const QString &localDest, const ProgressFn &progress);
    void streamUploadDir(const QString &localSrc, const QString &dest, const ProgressFn &progress);

    // --- SFTP
    void removeRecursive(const QString &path, int depth);
    void downloadFile(const QString &src, const QString &localDest, const ProgressFn &progress);
    void uploadFile(const QString &localSrc, const QString &dest, const ProgressFn &progress);
    void download(const QString &src, const QString &localDest, const ProgressFn &progress, int depth);
    void upload(const QString &localSrc, const QString &dest, const ProgressFn &progress, int depth);

    static int authCallback(const char *prompt, char *buf, size_t len, int echo, int verify, void *userdata);

    QString m_host;
    QString m_user;
    int m_port = 0;
    Prompter m_prompt;

    ssh_session m_ssh = nullptr;
    sftp_session m_sftp = nullptr;
    ssh_callbacks_struct m_cb{};
    QString m_home;
    QString m_display;

    bool m_shellOk = false;    // remote shell can run cat/tar cleanly
    quint32 m_readChunk = 32768;
    quint32 m_writeChunk = 32768;

    static std::atomic<bool> s_streaming;
    mutable std::recursive_mutex m_mx;
};
