#include "SftpBackend.h"

#include "TarStream.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>

#include <fcntl.h>
#include <sys/stat.h>

#include <algorithm>
#include <cstring>
#include <deque>
#include <vector>

namespace {

struct AttrDeleter {
    void operator()(sftp_attributes a) const { if (a) sftp_attributes_free(a); }
};
using Attr = std::unique_ptr<sftp_attributes_struct, AttrDeleter>;

struct FileCloser {
    void operator()(sftp_file f) const { if (f) sftp_close(f); }
};
using SFile = std::unique_ptr<sftp_file_struct, FileCloser>;

QByteArray u8(const QString &s) { return s.toUtf8(); }

QString takeCStr(char *s)
{
    if (!s)
        return {};
    QString r = QString::fromUtf8(s);
    ssh_string_free_char(s);
    return r;
}

constexpr uint32_t kChunk = 32768; // SFTP payload every server accepts (used when limits are unknown)

// AES-GCM first: with AES-NI it is several times faster than ChaCha20. A Ciphers line in
// ~/.ssh/config still wins because the config is parsed after this.
const char *const kCiphers = "aes128-gcm@openssh.com,aes256-gcm@openssh.com,chacha20-poly1305@openssh.com,"
                             "aes128-ctr,aes192-ctr,aes256-ctr";

} // namespace

std::atomic<bool> SftpBackend::s_streaming{true};

SftpBackend::SftpBackend(QString host, QString user, int port, Prompter prompter)
    : m_host(std::move(host)), m_user(std::move(user)), m_port(port), m_prompt(std::move(prompter))
{
    m_display = m_user.isEmpty() ? m_host : m_user + '@' + m_host;
}

SftpBackend::~SftpBackend()
{
    std::lock_guard<std::recursive_mutex> lk(m_mx);
    disconnectNoLock();
}

QString SftpBackend::displayName() const
{
    std::lock_guard<std::recursive_mutex> lk(m_mx);
    return m_display;
}

QString SftpBackend::id() const
{
    return QStringLiteral("ssh:%1|%2|%3").arg(m_host, m_user).arg(m_port);
}

QString SftpBackend::homePath()
{
    std::lock_guard<std::recursive_mutex> lk(m_mx);
    return m_home.isEmpty() ? QStringLiteral("/") : m_home;
}

QStringList SftpBackend::sshCommand() const
{
    QStringList args{QStringLiteral("ssh")};
    if (!m_user.isEmpty())
        args << QStringLiteral("-l") << m_user;
    if (m_port > 0)
        args << QStringLiteral("-p") << QString::number(m_port);
    args << m_host;
    return args;
}

// ---------------------------------------------------------------- connection

void SftpBackend::reconnect()
{
    std::lock_guard<std::recursive_mutex> lk(m_mx);
    connectNoLock();
}

bool SftpBackend::isAlive()
{
    std::unique_lock<std::recursive_mutex> lk(m_mx, std::try_to_lock);
    if (!lk.owns_lock())
        return true; // busy == alive enough
    return m_ssh && m_sftp && ssh_is_connected(m_ssh);
}

void SftpBackend::keepAlive()
{
    std::unique_lock<std::recursive_mutex> lk(m_mx, std::try_to_lock);
    if (lk.owns_lock() && m_ssh && ssh_is_connected(m_ssh))
        ssh_send_ignore(m_ssh, "keepalive");
}

void SftpBackend::ensure()
{
    if (!m_ssh || !m_sftp || !ssh_is_connected(m_ssh))
        throw BackendError(QStringLiteral("Not connected to %1").arg(m_display));
}

void SftpBackend::disconnectNoLock()
{
    if (m_sftp) {
        sftp_free(m_sftp);
        m_sftp = nullptr;
    }
    if (m_ssh) {
        if (ssh_is_connected(m_ssh))
            ssh_disconnect(m_ssh);
        ssh_free(m_ssh);
        m_ssh = nullptr;
    }
}

void SftpBackend::connectNoLock()
{
    disconnectNoLock();

    m_ssh = ssh_new();
    if (!m_ssh)
        throw BackendError(QStringLiteral("Out of memory creating SSH session"));

    try {
        ssh_options_set(m_ssh, SSH_OPTIONS_HOST, u8(m_host).constData());
        ssh_options_set(m_ssh, SSH_OPTIONS_CIPHERS_C_S, kCiphers);
        ssh_options_set(m_ssh, SSH_OPTIONS_CIPHERS_S_C, kCiphers);
        // Reads ~/.ssh/config: HostName, User, Port, IdentityFile, ProxyJump, ...
        ssh_options_parse_config(m_ssh, nullptr);
        if (!m_user.isEmpty())
            ssh_options_set(m_ssh, SSH_OPTIONS_USER, u8(m_user).constData());
        if (m_port > 0) {
            unsigned int p = static_cast<unsigned int>(m_port);
            ssh_options_set(m_ssh, SSH_OPTIONS_PORT, &p);
        }
        long timeout = 20;
        ssh_options_set(m_ssh, SSH_OPTIONS_TIMEOUT, &timeout);

        m_cb = ssh_callbacks_struct{};
        m_cb.userdata = this;
        m_cb.auth_function = &SftpBackend::authCallback;
        ssh_callbacks_init(&m_cb);
        ssh_set_callbacks(m_ssh, &m_cb);

        if (ssh_connect(m_ssh) != SSH_OK)
            throw BackendError(QStringLiteral("Could not connect to %1: %2")
                                   .arg(m_host, QString::fromUtf8(ssh_get_error(m_ssh))));

        verifyHostKey();
        authenticate();

        m_sftp = sftp_new(m_ssh);
        if (!m_sftp)
            throw BackendError(QStringLiteral("Could not start SFTP: %1").arg(QString::fromUtf8(ssh_get_error(m_ssh))));
        if (sftp_init(m_sftp) != SSH_OK)
            throw BackendError(QStringLiteral("The server does not provide SFTP (code %1). "
                                              "On Windows make sure the OpenSSH Server feature is installed.")
                                   .arg(sftp_get_error(m_sftp)));

        m_readChunk = m_writeChunk = kChunk;
#ifdef SSHX_HAVE_SFTP_AIO
        // Use the biggest packets the server allows (OpenSSH: ~255 KiB)
        if (sftp_limits_t lim = sftp_limits(m_sftp)) {
            if (lim->max_read_length >= 4096)
                m_readChunk = quint32(std::min<uint64_t>(lim->max_read_length, 256 * 1024));
            if (lim->max_write_length >= 4096)
                m_writeChunk = quint32(std::min<uint64_t>(lim->max_write_length, 256 * 1024));
            sftp_limits_free(lim);
        }
#endif
        probeShell();

        m_home = takeCStr(sftp_canonicalize_path(m_sftp, "."));
        if (m_home.isEmpty())
            m_home = QStringLiteral("/");

        char *user = nullptr;
        QString realUser;
        if (ssh_options_get(m_ssh, SSH_OPTIONS_USER, &user) == SSH_OK)
            realUser = takeCStr(user);
        m_display = realUser.isEmpty() ? m_host : realUser + '@' + m_host;
    } catch (...) {
        disconnectNoLock();
        throw;
    }
}

void SftpBackend::verifyHostKey()
{
    ssh_key key = nullptr;
    if (ssh_get_server_publickey(m_ssh, &key) < 0)
        throw BackendError(QStringLiteral("Could not read server key: %1").arg(QString::fromUtf8(ssh_get_error(m_ssh))));

    unsigned char *hash = nullptr;
    size_t hlen = 0;
    const int rc = ssh_get_publickey_hash(key, SSH_PUBLICKEY_HASH_SHA256, &hash, &hlen);
    const QString keyType = QString::fromUtf8(ssh_key_type_to_char(ssh_key_type(key)));
    ssh_key_free(key);
    if (rc < 0)
        throw BackendError(QStringLiteral("Could not hash server key"));
    const QString fp = takeCStr(ssh_get_fingerprint_hash(SSH_PUBLICKEY_HASH_SHA256, hash, hlen));
    ssh_clean_pubkey_hash(&hash);

    char *hostC = nullptr;
    QString realHost = m_host;
    if (ssh_options_get(m_ssh, SSH_OPTIONS_HOST, &hostC) == SSH_OK)
        realHost = takeCStr(hostC);

    switch (ssh_session_is_known_server(m_ssh)) {
    case SSH_KNOWN_HOSTS_OK:
        return;
    case SSH_KNOWN_HOSTS_CHANGED:
        throw BackendError(QStringLiteral(
            "WARNING: the host key for %1 has CHANGED.\n\n"
            "New %2 fingerprint: %3\n\n"
            "Someone could be intercepting the connection. If you know the server was "
            "reinstalled, remove the old key with:\n    ssh-keygen -R %1")
                               .arg(realHost, keyType, fp));
    case SSH_KNOWN_HOSTS_OTHER:
        throw BackendError(QStringLiteral(
            "The server %1 offered a %2 key, but known_hosts has a different key type for it. "
            "This could be an attack. Check the server, then run: ssh-keygen -R %1")
                               .arg(realHost, keyType));
    case SSH_KNOWN_HOSTS_NOT_FOUND:
    case SSH_KNOWN_HOSTS_UNKNOWN: {
        const bool ok = m_prompt.confirm && m_prompt.confirm(
            QStringLiteral("Unknown host"),
            QStringLiteral("The authenticity of host '%1' can't be established.\n\n"
                           "%2 key fingerprint:\n%3\n\n"
                           "Trust this host and add it to known_hosts?")
                .arg(realHost, keyType, fp));
        if (!ok)
            throw CancelledError();
        ssh_session_update_known_hosts(m_ssh); // failure here is non-fatal
        return;
    }
    case SSH_KNOWN_HOSTS_ERROR:
    default:
        throw BackendError(QStringLiteral("Host key check failed: %1").arg(QString::fromUtf8(ssh_get_error(m_ssh))));
    }
}

int SftpBackend::authCallback(const char *prompt, char *buf, size_t len, int echo, int, void *userdata)
{
    auto *self = static_cast<SftpBackend *>(userdata);
    if (!self->m_prompt.ask)
        return -1;
    auto answer = self->m_prompt.ask(QStringLiteral("Key passphrase"), QString::fromUtf8(prompt), !echo);
    if (!answer)
        return -1;
    const QByteArray b = answer->toUtf8();
    if (static_cast<size_t>(b.size()) >= len)
        return -1;
    std::memcpy(buf, b.constData(), b.size());
    buf[b.size()] = '\0';
    return 0;
}

int SftpBackend::authKeyboardInteractive()
{
    int rc = ssh_userauth_kbdint(m_ssh, nullptr, nullptr);
    while (rc == SSH_AUTH_INFO) {
        const QString name = QString::fromUtf8(ssh_userauth_kbdint_getname(m_ssh));
        const QString instr = QString::fromUtf8(ssh_userauth_kbdint_getinstruction(m_ssh));
        const int n = ssh_userauth_kbdint_getnprompts(m_ssh);
        for (int i = 0; i < n; ++i) {
            char echo = 0;
            const QString prompt = QString::fromUtf8(ssh_userauth_kbdint_getprompt(m_ssh, i, &echo));
            QString label = instr.isEmpty() ? prompt : instr + '\n' + prompt;
            if (label.trimmed().isEmpty())
                label = QStringLiteral("Response:");
            auto a = m_prompt.ask(name.isEmpty() ? QStringLiteral("Login to %1").arg(m_display) : name, label, !echo);
            if (!a)
                throw CancelledError();
            ssh_userauth_kbdint_setanswer(m_ssh, i, u8(*a).constData());
        }
        rc = ssh_userauth_kbdint(m_ssh, nullptr, nullptr);
    }
    return rc;
}

void SftpBackend::authenticate()
{
    int rc = ssh_userauth_none(m_ssh, nullptr);
    if (rc == SSH_AUTH_SUCCESS)
        return;
    if (rc == SSH_AUTH_ERROR)
        throw BackendError(QStringLiteral("Authentication error: %1").arg(QString::fromUtf8(ssh_get_error(m_ssh))));

    char *userC = nullptr;
    QString user = m_user;
    if (ssh_options_get(m_ssh, SSH_OPTIONS_USER, &userC) == SSH_OK)
        user = takeCStr(userC);

    bool triedKey = false, triedKbd = false, triedPw = false;
    QStringList tried;

    for (int round = 0; round < 8; ++round) {
        const int methods = ssh_userauth_list(m_ssh, nullptr);

        if ((methods & SSH_AUTH_METHOD_PUBLICKEY) && !triedKey) {
            triedKey = true;
            tried << QStringLiteral("public key");
            // ssh-agent, ~/.ssh/id_* and IdentityFile from the ssh config
            rc = ssh_userauth_publickey_auto(m_ssh, nullptr, nullptr);
        } else if ((methods & SSH_AUTH_METHOD_INTERACTIVE) && !triedKbd) {
            triedKbd = true;
            tried << QStringLiteral("keyboard-interactive");
            rc = authKeyboardInteractive();
        } else if ((methods & SSH_AUTH_METHOD_PASSWORD) && !triedPw) {
            triedPw = true;
            tried << QStringLiteral("password");
            rc = SSH_AUTH_DENIED;
            for (int attempt = 0; attempt < 3 && rc == SSH_AUTH_DENIED; ++attempt) {
                auto pw = m_prompt.ask(QStringLiteral("Password"),
                                       attempt == 0 ? QStringLiteral("Password for %1@%2:").arg(user, m_host)
                                                    : QStringLiteral("Wrong password, try again for %1@%2:").arg(user, m_host),
                                       true);
                if (!pw)
                    throw CancelledError();
                rc = ssh_userauth_password(m_ssh, nullptr, u8(*pw).constData());
            }
        } else {
            break; // nothing left to try
        }

        if (rc == SSH_AUTH_SUCCESS)
            return;
        if (rc == SSH_AUTH_ERROR)
            throw BackendError(QStringLiteral("Authentication error: %1").arg(QString::fromUtf8(ssh_get_error(m_ssh))));
        // SSH_AUTH_PARTIAL (2FA) or DENIED: continue with the next method
    }

    throw BackendError(QStringLiteral("Authentication failed for %1@%2 (tried: %3)")
                           .arg(user, m_host, tried.isEmpty() ? QStringLiteral("nothing supported") : tried.join(", ")));
}

QString SftpBackend::sftpErr(const QString &what) const
{
    QString detail;
    switch (m_sftp ? sftp_get_error(m_sftp) : -1) {
    case SSH_FX_NO_SUCH_FILE: detail = QStringLiteral("No such file or directory"); break;
    case SSH_FX_PERMISSION_DENIED: detail = QStringLiteral("Permission denied"); break;
    case SSH_FX_FILE_ALREADY_EXISTS: detail = QStringLiteral("Already exists"); break;
    case SSH_FX_NO_CONNECTION:
    case SSH_FX_CONNECTION_LOST: detail = QStringLiteral("Connection lost"); break;
    case SSH_FX_OP_UNSUPPORTED: detail = QStringLiteral("Not supported by the server"); break;
    case SSH_FX_FAILURE: detail = QStringLiteral("Operation failed (folder not empty or target exists?)"); break;
    default: detail = m_ssh ? QString::fromUtf8(ssh_get_error(m_ssh)) : QStringLiteral("Not connected"); break;
    }
    return what + QStringLiteral(": ") + detail;
}

// ---------------------------------------------------------------- operations

QList<FileEntry> SftpBackend::list(const QString &path)
{
    std::lock_guard<std::recursive_mutex> lk(m_mx);
    ensure();

    sftp_dir dir = sftp_opendir(m_sftp, u8(path).constData());
    if (!dir)
        throw BackendError(sftpErr(QStringLiteral("Cannot open %1").arg(path)));

    QList<FileEntry> out;
    while (Attr a{sftp_readdir(m_sftp, dir)}) {
        const QString name = QString::fromUtf8(a->name ? a->name : "");
        if (name.isEmpty() || name == QLatin1String(".") || name == QLatin1String(".."))
            continue;
        FileEntry e;
        e.name = name;
        e.isDir = a->type == SSH_FILEXFER_TYPE_DIRECTORY;
        e.isLink = a->type == SSH_FILEXFER_TYPE_SYMLINK;
        e.hidden = name.startsWith('.');
        e.size = static_cast<qint64>(a->size);
        e.modified = QDateTime::fromSecsSinceEpoch(a->mtime);
        e.permissions = a->permissions & 07777;
        e.owner = a->owner ? QString::fromUtf8(a->owner) : QString::number(a->uid);
        if (e.isLink) {
            Attr t{sftp_stat(m_sftp, u8(join(path, name)).constData())};
            if (t) {
                e.isDir = t->type == SSH_FILEXFER_TYPE_DIRECTORY;
                e.size = static_cast<qint64>(t->size);
            }
        }
        if (e.isDir)
            e.size = 0;
        out << e;
    }
    const bool eof = sftp_dir_eof(dir);
    sftp_closedir(dir);
    if (!eof)
        throw BackendError(sftpErr(QStringLiteral("Error reading %1").arg(path)));
    return out;
}

void SftpBackend::makeDir(const QString &path)
{
    std::lock_guard<std::recursive_mutex> lk(m_mx);
    ensure();
    if (sftp_mkdir(m_sftp, u8(path).constData(), 0755) < 0)
        throw BackendError(sftpErr(QStringLiteral("Cannot create %1").arg(path)));
}

void SftpBackend::removeRecursive(const QString &path, int depth)
{
    if (depth > 64)
        throw BackendError(QStringLiteral("Folder nesting too deep at %1").arg(path));
    for (const FileEntry &e : list(path)) {
        const QString child = join(path, e.name);
        if (e.isDir && !e.isLink) {
            removeRecursive(child, depth + 1);
        } else if (sftp_unlink(m_sftp, u8(child).constData()) < 0) {
            throw BackendError(sftpErr(QStringLiteral("Cannot delete %1").arg(child)));
        }
    }
    if (sftp_rmdir(m_sftp, u8(path).constData()) < 0)
        throw BackendError(sftpErr(QStringLiteral("Cannot delete %1").arg(path)));
}

void SftpBackend::remove(const QString &path, bool isDir, bool isLink)
{
    std::lock_guard<std::recursive_mutex> lk(m_mx);
    ensure();
    if (isDir && !isLink) {
        removeRecursive(path, 0);
    } else if (sftp_unlink(m_sftp, u8(path).constData()) < 0) {
        throw BackendError(sftpErr(QStringLiteral("Cannot delete %1").arg(path)));
    }
}

void SftpBackend::rename(const QString &from, const QString &to)
{
    std::lock_guard<std::recursive_mutex> lk(m_mx);
    ensure();
    if (exists(to))
        throw BackendError(QStringLiteral("%1 already exists").arg(to));
    if (sftp_rename(m_sftp, u8(from).constData(), u8(to).constData()) < 0)
        throw BackendError(sftpErr(QStringLiteral("Cannot rename %1").arg(from)));
}

bool SftpBackend::exists(const QString &path)
{
    std::lock_guard<std::recursive_mutex> lk(m_mx);
    ensure();
    Attr a{sftp_lstat(m_sftp, u8(path).constData())};
    return static_cast<bool>(a);
}

// ---------------------------------------------------------------- shell streaming
//
// On Linux/macOS/BSD servers whole files go through `cat` and folders through one
// `tar` stream on an SSH exec channel. SSH's own flow control keeps the pipe full,
// so there is no request/response round trip per chunk or per file.

void SftpBackend::probeShell()
{
    m_shellOk = false;
    int code = -1;
    QString out;
    try {
        out = execCapture(QStringLiteral("printf SSHX1; uname -s; command -v tar; command -v du"), &code);
    } catch (const BackendError &) {
        return; // exec not allowed (sftp-only account, ForceCommand, ...)
    }
    // Must start exactly with the marker: login scripts that print text would corrupt streams
    if (!out.startsWith(QLatin1String("SSHX1")))
        return;
    const QStringList lines = out.mid(5).split('\n', Qt::SkipEmptyParts);
    if (lines.size() < 3)
        return;
    static const QStringList unixes{"Linux", "Darwin", "FreeBSD", "OpenBSD", "NetBSD", "DragonFly"};
    if (!unixes.contains(lines[0].trimmed()))
        return;
    m_shellOk = lines[1].contains('/') && lines[2].contains('/');
}

QString SftpBackend::transferMode() const
{
    std::lock_guard<std::recursive_mutex> lk(m_mx);
    if (m_shellOk && s_streaming)
        return QStringLiteral("stream");
#ifdef SSHX_HAVE_SFTP_AIO
    return QStringLiteral("sftp-async");
#else
    return QStringLiteral("sftp");
#endif
}

bool SftpBackend::canStream(const QString &remotePath) const
{
    if (!m_shellOk || !s_streaming)
        return false;
    for (QChar c : remotePath)
        if (c == '\\' || c.unicode() < 0x20 || c == QChar(0x7F))
            return false; // let SFTP handle paths the shell might misread
    return true;
}

ssh_channel SftpBackend::openExec(const QString &cmd)
{
    ssh_channel ch = ssh_channel_new(m_ssh);
    if (!ch)
        throw BackendError(QStringLiteral("Could not open an SSH channel: %1").arg(QString::fromUtf8(ssh_get_error(m_ssh))));
    if (ssh_channel_open_session(ch) != SSH_OK) {
        const QString e = QString::fromUtf8(ssh_get_error(m_ssh));
        ssh_channel_free(ch);
        throw BackendError(QStringLiteral("Could not open an SSH channel: %1").arg(e));
    }
    if (ssh_channel_request_exec(ch, u8(cmd).constData()) != SSH_OK) {
        const QString e = QString::fromUtf8(ssh_get_error(m_ssh));
        ssh_channel_close(ch);
        ssh_channel_free(ch);
        throw BackendError(QStringLiteral("The server refused to run a command: %1").arg(e));
    }
    return ch;
}

int SftpBackend::finishExec(ssh_channel ch, QString *stderrText, bool sendEof)
{
    if (sendEof)
        ssh_channel_send_eof(ch);
    char buf[16384];
    // drain stdout, then collect stderr
    while (true) {
        const int n = ssh_channel_read_timeout(ch, buf, sizeof buf, 0, 60000);
        if (n <= 0)
            break;
    }
    QByteArray err;
    while (true) {
        const int n = ssh_channel_read_timeout(ch, buf, sizeof buf, 1, 10000);
        if (n <= 0)
            break;
        if (err.size() < 65536)
            err.append(buf, n);
    }
    const int status = ssh_channel_get_exit_status(ch);
    ssh_channel_close(ch);
    ssh_channel_free(ch);
    if (stderrText)
        *stderrText = QString::fromUtf8(err).trimmed();
    return status;
}

QString SftpBackend::execCapture(const QString &cmd, int *exitCode)
{
    ssh_channel ch = openExec(cmd);
    QByteArray out;
    char buf[8192];
    while (true) {
        const int n = ssh_channel_read_timeout(ch, buf, sizeof buf, 0, 8000);
        if (n <= 0)
            break;
        out.append(buf, n);
        if (out.size() > 1 << 20)
            break;
    }
    const int code = finishExec(ch, nullptr, false);
    if (exitCode)
        *exitCode = code;
    return QString::fromUtf8(out);
}

namespace {

// POSIX single quotes: also correct for bash, zsh and fish
QString q(const QString &path)
{
    QString s = path;
    s.replace('\'', QStringLiteral("'\\''"));
    return '\'' + s + '\'';
}

struct ChannelGuard {
    ssh_channel ch = nullptr;
    ~ChannelGuard()
    {
        if (ch) {
            ssh_channel_close(ch);
            ssh_channel_free(ch);
        }
    }
    ssh_channel release()
    {
        ssh_channel c = ch;
        ch = nullptr;
        return c;
    }
};

constexpr int kStreamBuf = 256 * 1024;

} // namespace

// Big files: several channels each stream one byte range, because libssh's per-channel
// receive window (~1.25 MiB) would otherwise cap downloads on links with latency.
void SftpBackend::streamDownloadParallel(const QString &src, const QString &localDest, qint64 size, const ProgressFn &progress)
{
    const QString shown = fileName(src);
    const int parts = 4;
    QFile out(localDest);
    if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate) || !out.resize(size))
        throw BackendError(QStringLiteral("Cannot write %1: %2").arg(localDest, out.errorString()));

    struct Part {
        ssh_channel ch = nullptr;
        qint64 start = 0, len = 0, got = 0;
        bool eof = false;
    };
    std::vector<Part> ps(parts);
    auto closeAll = [&] {
        for (Part &p : ps)
            if (p.ch) {
                ssh_channel_close(p.ch);
                ssh_channel_free(p.ch);
                p.ch = nullptr;
            }
    };
    auto fail = [&](const QString &msg, bool cancelled = false) {
        closeAll();
        out.close();
        out.remove();
        if (cancelled)
            throw CancelledError();
        throw BackendError(msg);
    };

    const qint64 slice = (size + parts - 1) / parts;
    try {
        for (int i = 0; i < parts; ++i) {
            ps[i].start = i * slice;
            ps[i].len = std::max<qint64>(0, std::min(slice, size - ps[i].start));
            if (ps[i].len == 0) {
                ps[i].eof = true;
                continue;
            }
            // tail/head -c work on Linux, macOS and the BSDs
            ps[i].ch = openExec(QStringLiteral("tail -c +%1 %2 | head -c %3").arg(ps[i].start + 1).arg(q(src)).arg(ps[i].len));
        }
    } catch (const BackendError &e) {
        fail(QString::fromUtf8(e.what()));
    }

    QByteArray buf(kStreamBuf, Qt::Uninitialized);
    qint64 done = 0;
    if (progress && !progress(shown, 0, size))
        fail({}, true);
    while (true) {
        bool any = false, active = false;
        for (Part &p : ps) {
            if (p.eof)
                continue;
            active = true;
            const int n = ssh_channel_read_nonblocking(p.ch, buf.data(), uint32_t(buf.size()), 0);
            if (n == SSH_ERROR)
                fail(QStringLiteral("Transfer of %1 failed: %2").arg(shown, QString::fromUtf8(ssh_get_error(m_ssh))));
            if (n > 0) {
                if (p.got + n > p.len)
                    fail(QStringLiteral("Transfer of %1 failed: the file changed while it was being copied").arg(shown));
                out.seek(p.start + p.got);
                if (out.write(buf.constData(), n) != n)
                    fail(QStringLiteral("Write error on %1: %2").arg(localDest, out.errorString()));
                p.got += n;
                done += n;
                any = true;
            } else if (ssh_channel_is_eof(p.ch) || !ssh_channel_is_open(p.ch)) {
                p.eof = true;
            }
        }
        if (!active)
            break;
        if (progress && any && !progress(shown, done, size))
            fail({}, true);
        if (!any) {
            // nothing buffered: block briefly on one open channel (libssh fills the others meanwhile)
            for (Part &p : ps)
                if (!p.eof) {
                    const int n = ssh_channel_read_timeout(p.ch, buf.data(), uint32_t(buf.size()), 0, 100);
                    if (n == SSH_ERROR)
                        fail(QStringLiteral("Transfer of %1 failed: %2").arg(shown, QString::fromUtf8(ssh_get_error(m_ssh))));
                    if (n > 0) {
                        if (p.got + n > p.len)
                            fail(QStringLiteral("Transfer of %1 failed: the file changed while it was being copied").arg(shown));
                        out.seek(p.start + p.got);
                        if (out.write(buf.constData(), n) != n)
                            fail(QStringLiteral("Write error on %1: %2").arg(localDest, out.errorString()));
                        p.got += n;
                        done += n;
                    }
                    break;
                }
        }
    }
    for (Part &p : ps) {
        if (!p.ch)
            continue;
        QString err;
        const int status = finishExec(p.ch, &err, false);
        p.ch = nullptr;
        if (status != 0 || p.got != p.len)
            fail(QStringLiteral("Could not read %1: %2").arg(src, err.isEmpty() ? QStringLiteral("incomplete data") : err));
    }
    out.close();
}

void SftpBackend::streamDownloadFile(const QString &src, const QString &localDest, const ProgressFn &progress)
{
    const QString shown = fileName(src);
    qint64 size = 0;
    if (Attr st{sftp_stat(m_sftp, u8(src).constData())})
        size = qint64(st->size);
    if (size >= (16LL << 20)) {
        streamDownloadParallel(src, localDest, size, progress);
        return;
    }

    QFile out(localDest);
    if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate))
        throw BackendError(QStringLiteral("Cannot write %1: %2").arg(localDest, out.errorString()));

    ChannelGuard g{openExec(QStringLiteral("cat ") + q(src))};
    QByteArray buf(kStreamBuf, Qt::Uninitialized);
    qint64 done = 0;
    if (progress && !progress(shown, 0, size)) {
        out.close();
        out.remove();
        throw CancelledError();
    }
    while (true) {
        const int n = ssh_channel_read(g.ch, buf.data(), uint32_t(buf.size()), 0);
        if (n == SSH_ERROR) {
            out.close();
            out.remove();
            throw BackendError(QStringLiteral("Transfer of %1 failed: %2").arg(shown, QString::fromUtf8(ssh_get_error(m_ssh))));
        }
        if (n == 0) {
            if (ssh_channel_is_eof(g.ch) || !ssh_channel_is_open(g.ch))
                break;
            continue;
        }
        if (out.write(buf.constData(), n) != n) {
            out.close();
            out.remove();
            throw BackendError(QStringLiteral("Write error on %1: %2").arg(localDest, out.errorString()));
        }
        done += n;
        if (progress && !progress(shown, done, std::max(size, done))) {
            out.close();
            out.remove();
            throw CancelledError();
        }
    }
    QString err;
    const int status = finishExec(g.release(), &err, false);
    out.close();
    if (status != 0) {
        out.remove();
        throw BackendError(QStringLiteral("Could not read %1: %2").arg(src, err.isEmpty() ? QStringLiteral("exit status %1").arg(status) : err));
    }
}

void SftpBackend::streamUploadFile(const QString &localSrc, const QString &dest, const ProgressFn &progress)
{
    QFileInfo fi(localSrc);
    QFile in(localSrc);
    if (!in.open(QIODevice::ReadOnly))
        throw BackendError(QStringLiteral("Cannot read %1: %2").arg(localSrc, in.errorString()));
    const bool existed = static_cast<bool>(Attr{sftp_lstat(m_sftp, u8(dest).constData())});

    ChannelGuard g{openExec(QStringLiteral("cat > ") + q(dest))};
    const qint64 total = in.size();
    qint64 done = 0;
    QByteArray buf(kStreamBuf, Qt::Uninitialized);
    auto abort = [&](bool cancelled, const QString &why) {
        finishExec(g.release(), nullptr, true); // let the remote cat exit before deleting its file
        sftp_unlink(m_sftp, u8(dest).constData());
        if (cancelled)
            throw CancelledError();
        throw BackendError(why);
    };
    if (progress && !progress(fi.fileName(), 0, total))
        abort(true, {});
    while (true) {
        const qint64 n = in.read(buf.data(), buf.size());
        if (n < 0)
            abort(false, QStringLiteral("Read error on %1").arg(localSrc));
        if (n == 0)
            break;
        if (ssh_channel_write(g.ch, buf.constData(), uint32_t(n)) != n) {
            QString err;
            const int status = finishExec(g.release(), &err, false);
            sftp_unlink(m_sftp, u8(dest).constData());
            throw BackendError(QStringLiteral("Could not write %1: %2").arg(dest, err.isEmpty() ? QStringLiteral("connection error (exit %1)").arg(status) : err));
        }
        done += n;
        if (progress && !progress(fi.fileName(), done, total))
            abort(true, {});
    }
    QString err;
    const int status = finishExec(g.release(), &err, true);
    if (status != 0)
        throw BackendError(QStringLiteral("Could not write %1: %2").arg(dest, err.isEmpty() ? QStringLiteral("exit status %1").arg(status) : err));
#ifndef Q_OS_WIN
    if (!existed && (fi.permissions() & QFile::ExeOwner))
        sftp_chmod(m_sftp, u8(dest).constData(), 0755);
#else
    Q_UNUSED(existed)
#endif
}

void SftpBackend::streamDownloadDir(const QString &src, const QString &localDest, const ProgressFn &progress)
{
    // size estimate for the progress bar (du is POSIX, in KiB)
    qint64 total = 0;
    int code = 0;
    const QString du = execCapture(QStringLiteral("du -sk ") + q(src) + QStringLiteral(" 2>/dev/null"), &code);
    total = du.section(QRegularExpression(QStringLiteral("\\s+")), 0, 0).toLongLong() * 1024;

    Tar::Extractor ex(localDest);
    ChannelGuard g{openExec(QStringLiteral("cd ") + q(src) + QStringLiteral(" && tar -cf - ."))};
    QByteArray buf(kStreamBuf, Qt::Uninitialized);
    while (true) {
        const int n = ssh_channel_read(g.ch, buf.data(), uint32_t(buf.size()), 0);
        if (n == SSH_ERROR)
            throw BackendError(QStringLiteral("Transfer of %1 failed: %2").arg(src, QString::fromUtf8(ssh_get_error(m_ssh))));
        if (n == 0) {
            if (ssh_channel_is_eof(g.ch) || !ssh_channel_is_open(g.ch))
                break;
            continue;
        }
        ex.feed(buf.constData(), n);
        const qint64 done = ex.bytesWritten();
        if (progress && !progress(ex.currentFile(), done, std::max(total, done)))
            throw CancelledError(); // guard closes the channel; remote tar gets SIGPIPE
    }
    QString err;
    const int status = finishExec(g.release(), &err, false);
    // GNU tar exits 1 for "file changed as we read it": data is still usable
    if (status > 1 || !ex.sawEnd())
        throw BackendError(QStringLiteral("Could not download %1: %2").arg(src, err.isEmpty() ? QStringLiteral("exit status %1").arg(status) : err));
    ex.finish();
}

void SftpBackend::streamUploadDir(const QString &localSrc, const QString &dest, const ProgressFn &progress)
{
    const qint64 total = Tar::treeSize(localSrc);
    ChannelGuard g{openExec(QStringLiteral("mkdir -p ") + q(dest) + QStringLiteral(" && cd ") + q(dest) +
                            QStringLiteral(" && tar -xf -"))};

    auto writeAll = [&](const char *data, qint64 len) {
        if (len <= 0)
            return;
        if (ssh_channel_write(g.ch, data, uint32_t(len)) != len) {
            QString err;
            const int status = finishExec(g.release(), &err, false);
            throw BackendError(QStringLiteral("Could not upload to %1: %2").arg(dest, err.isEmpty() ? QStringLiteral("connection error (exit %1)").arg(status) : err));
        }
    };
    // batch tiny headers/files so thousands of small files still go out in big packets
    QByteArray pending;
    pending.reserve(kStreamBuf);
    auto flush = [&] {
        writeAll(pending.constData(), pending.size());
        pending.clear();
    };
    Tar::writeTree(
        localSrc,
        [&](const char *data, qint64 len) {
            if (pending.size() + len > kStreamBuf)
                flush();
            if (len >= kStreamBuf)
                writeAll(data, len);
            else
                pending.append(data, int(len));
        },
        [&](const QString &file, qint64 done) { return !progress || progress(file, done, std::max(total, done)); });
    flush();

    QString err;
    const int status = finishExec(g.release(), &err, true);
    if (status != 0)
        throw BackendError(QStringLiteral("Could not upload to %1: %2").arg(dest, err.isEmpty() ? QStringLiteral("exit status %1").arg(status) : err));
}

// ---------------------------------------------------------------- SFTP transfers

void SftpBackend::downloadFile(const QString &src, const QString &localDest, const ProgressFn &progress)
{
    const QString shown = fileName(src);
    SFile f{sftp_open(m_sftp, u8(src).constData(), O_RDONLY, 0)};
    if (!f)
        throw BackendError(sftpErr(QStringLiteral("Cannot open %1").arg(src)));

    qint64 size = 0;
    if (Attr st{sftp_fstat(f.get())})
        size = static_cast<qint64>(st->size);

    QFile out(localDest);
    if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate))
        throw BackendError(QStringLiteral("Cannot write %1: %2").arg(localDest, out.errorString()));

    const quint32 chunk = m_readChunk;
    // keep ~8 MiB in flight: enough to fill most links
    const size_t depth = std::clamp<size_t>((8u << 20) / chunk, 16, 128);
    QByteArray buf(int(chunk), Qt::Uninitialized);
    qint64 done = 0;
    qint64 requested = 0;

    auto fail = [&](const QString &msg) {
        out.close();
        out.remove();
        throw BackendError(msg);
    };
    auto cancel = [&] {
        out.close();
        out.remove();
        throw CancelledError();
    };

    if (progress && !progress(shown, 0, size))
        cancel();

#ifdef SSHX_HAVE_SFTP_AIO
    std::deque<std::pair<sftp_aio, qint64>> queue;
    auto drain = [&] {
        while (!queue.empty()) {
            sftp_aio a = queue.front().first;
            queue.pop_front();
            sftp_aio_wait_read(&a, buf.data(), size_t(buf.size()));
            SFTP_AIO_FREE(a);
        }
    };
    auto issue = [&] {
        while (queue.size() < depth && requested < size) {
            sftp_aio a = nullptr;
            const ssize_t n = sftp_aio_begin_read(f.get(), size_t(std::min<qint64>(chunk, size - requested)), &a);
            if (n <= 0) {
                drain();
                fail(sftpErr(QStringLiteral("Read request failed for %1").arg(src)));
            }
            queue.emplace_back(a, qint64(n));
            requested += n;
        }
    };
    issue();
    while (!queue.empty()) {
        auto [a, want] = queue.front();
        queue.pop_front();
        const ssize_t r = sftp_aio_wait_read(&a, buf.data(), size_t(buf.size()));
        if (r < 0) {
            drain();
            fail(sftpErr(QStringLiteral("Read failed for %1").arg(src)));
        }
        if (r > 0 && out.write(buf.constData(), r) != r) {
            drain();
            fail(QStringLiteral("Write error on %1: %2").arg(localDest, out.errorString()));
        }
        done += r;
        if (r < want) { // short read: finish sequentially
            drain();
            break;
        }
        if (progress && !progress(shown, done, size)) {
            drain();
            cancel();
        }
        issue();
    }
#else
    std::deque<std::pair<int, uint32_t>> queue;
    auto drain = [&] {
        while (!queue.empty()) {
            sftp_async_read(f.get(), buf.data(), queue.front().second, queue.front().first);
            queue.pop_front();
        }
    };
    auto issue = [&] {
        while (queue.size() < depth && requested < size) {
            const uint32_t n = static_cast<uint32_t>(std::min<qint64>(chunk, size - requested));
            const int id = sftp_async_read_begin(f.get(), n);
            if (id < 0) {
                drain();
                fail(sftpErr(QStringLiteral("Read request failed for %1").arg(src)));
            }
            queue.emplace_back(id, n);
            requested += n;
        }
    };
    issue();
    while (!queue.empty()) {
        const auto [id, n] = queue.front();
        queue.pop_front();
        const int r = sftp_async_read(f.get(), buf.data(), n, id);
        if (r < 0) {
            drain();
            fail(sftpErr(QStringLiteral("Read failed for %1").arg(src)));
        }
        if (r > 0 && out.write(buf.constData(), r) != r) {
            drain();
            fail(QStringLiteral("Write error on %1: %2").arg(localDest, out.errorString()));
        }
        done += r;
        if (static_cast<uint32_t>(r) < n) { // short read: finish sequentially
            drain();
            break;
        }
        if (progress && !progress(shown, done, size)) {
            drain();
            cancel();
        }
        issue();
    }
#endif

    // Sequential tail: covers short reads, files that grew, and size-less files
    sftp_seek64(f.get(), static_cast<uint64_t>(done));
    while (true) {
        const ssize_t r = sftp_read(f.get(), buf.data(), chunk);
        if (r < 0)
            fail(sftpErr(QStringLiteral("Read failed for %1").arg(src)));
        if (r == 0)
            break;
        if (out.write(buf.constData(), r) != r)
            fail(QStringLiteral("Write error on %1: %2").arg(localDest, out.errorString()));
        done += r;
        if (progress && !progress(shown, done, std::max(size, done)))
            cancel();
    }
}

void SftpBackend::uploadFile(const QString &localSrc, const QString &dest, const ProgressFn &progress)
{
    QFileInfo fi(localSrc);
    QFile in(localSrc);
    if (!in.open(QIODevice::ReadOnly))
        throw BackendError(QStringLiteral("Cannot read %1: %2").arg(localSrc, in.errorString()));

    int mode = 0644;
#ifndef Q_OS_WIN
    if (fi.permissions() & QFile::ExeOwner)
        mode = 0755;
#endif
    SFile f{sftp_open(m_sftp, u8(dest).constData(), O_WRONLY | O_CREAT | O_TRUNC, mode)};
    if (!f)
        throw BackendError(sftpErr(QStringLiteral("Cannot create %1").arg(dest)));

    const qint64 total = in.size();
    qint64 done = 0;
    bool ok = false;
    // a cancelled or failed upload doesn't leave a half-written file behind
    struct Cleanup {
        SftpBackend *self;
        SFile &file;
        const QString &dest;
        bool &ok;
        ~Cleanup()
        {
            if (!ok) {
                file.reset();
                sftp_unlink(self->m_sftp, dest.toUtf8().constData());
            }
        }
    } cleanup{this, f, dest, ok};
    if (progress && !progress(fi.fileName(), 0, total))
        throw CancelledError();

#ifdef SSHX_HAVE_SFTP_AIO
    // Pipelined writes: many requests in flight instead of one round trip per chunk
    const quint32 chunk = m_writeChunk;
    const size_t depth = std::clamp<size_t>((8u << 20) / chunk, 16, 128);
    QByteArray buf(int(chunk), Qt::Uninitialized);
    std::deque<sftp_aio> queue;
    auto waitOne = [&] {
        sftp_aio a = queue.front();
        queue.pop_front();
        const ssize_t w = sftp_aio_wait_write(&a);
        SFTP_AIO_FREE(a);
        return w;
    };
    auto drain = [&] {
        while (!queue.empty())
            waitOne();
    };
    while (true) {
        const qint64 n = in.read(buf.data(), buf.size());
        if (n < 0) {
            drain();
            throw BackendError(QStringLiteral("Read error on %1").arg(localSrc));
        }
        if (n == 0)
            break;
        qint64 off = 0;
        while (off < n) {
            sftp_aio a = nullptr;
            const ssize_t w = sftp_aio_begin_write(f.get(), buf.constData() + off, size_t(n - off), &a);
            if (w <= 0) {
                drain();
                throw BackendError(sftpErr(QStringLiteral("Write failed for %1").arg(dest)));
            }
            queue.push_back(a);
            off += w;
            if (queue.size() >= depth && waitOne() < 0) {
                drain();
                throw BackendError(sftpErr(QStringLiteral("Write failed for %1").arg(dest)));
            }
        }
        done += n;
        if (progress && !progress(fi.fileName(), done, total)) {
            drain();
            throw CancelledError();
        }
    }
    while (!queue.empty())
        if (waitOne() < 0) {
            drain();
            throw BackendError(sftpErr(QStringLiteral("Write failed for %1").arg(dest)));
        }
    ok = true;
    return;
#else
    QByteArray buf(kChunk, Qt::Uninitialized);
    while (true) {
        const qint64 n = in.read(buf.data(), buf.size());
        if (n < 0)
            throw BackendError(QStringLiteral("Read error on %1").arg(localSrc));
        if (n == 0)
            break;
        qint64 off = 0;
        while (off < n) {
            const ssize_t w = sftp_write(f.get(), buf.constData() + off, static_cast<size_t>(n - off));
            if (w <= 0)
                throw BackendError(sftpErr(QStringLiteral("Write failed for %1").arg(dest)));
            off += w;
        }
        done += n;
        if (progress && !progress(fi.fileName(), done, total))
            throw CancelledError();
    }
#endif
    ok = true;
}

void SftpBackend::download(const QString &src, const QString &localDest, const ProgressFn &progress, int depth)
{
    if (depth > 64)
        throw BackendError(QStringLiteral("Folder nesting too deep at %1").arg(src));
    Attr st{sftp_stat(m_sftp, u8(src).constData())};
    if (!st)
        throw BackendError(sftpErr(QStringLiteral("Cannot access %1").arg(src)));

    if (st->type == SSH_FILEXFER_TYPE_DIRECTORY) {
        if (!QDir().mkpath(localDest))
            throw BackendError(QStringLiteral("Could not create folder %1").arg(localDest));
        for (const FileEntry &e : list(src))
            download(join(src, e.name), localDest + '/' + e.name, progress, depth + 1);
    } else {
        downloadFile(src, localDest, progress);
#ifndef Q_OS_WIN
        const quint32 m = st->permissions;
        QFileDevice::Permissions perms;
        if (m & 0400) perms |= QFile::ReadOwner | QFile::ReadUser;
        if (m & 0200) perms |= QFile::WriteOwner | QFile::WriteUser;
        if (m & 0100) perms |= QFile::ExeOwner | QFile::ExeUser;
        if (m & 0040) perms |= QFile::ReadGroup;
        if (m & 0020) perms |= QFile::WriteGroup;
        if (m & 0010) perms |= QFile::ExeGroup;
        if (m & 0004) perms |= QFile::ReadOther;
        if (m & 0002) perms |= QFile::WriteOther;
        if (m & 0001) perms |= QFile::ExeOther;
        if (m & 0777)
            QFile::setPermissions(localDest, perms);
#endif
    }
}

void SftpBackend::upload(const QString &localSrc, const QString &dest, const ProgressFn &progress, int depth)
{
    if (depth > 64)
        throw BackendError(QStringLiteral("Folder nesting too deep at %1").arg(localSrc));
    QFileInfo fi(localSrc);
    if (!fi.exists())
        throw BackendError(QStringLiteral("No such file: %1").arg(localSrc));

    if (fi.isDir()) {
        Attr st{sftp_stat(m_sftp, u8(dest).constData())};
        if (!st) {
            if (sftp_mkdir(m_sftp, u8(dest).constData(), 0755) < 0)
                throw BackendError(sftpErr(QStringLiteral("Cannot create %1").arg(dest)));
        } else if (st->type != SSH_FILEXFER_TYPE_DIRECTORY) {
            throw BackendError(QStringLiteral("%1 exists and is not a folder").arg(dest));
        }
        const QFileInfoList kids = QDir(localSrc).entryInfoList(
            QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System);
        for (const QFileInfo &k : kids)
            upload(k.absoluteFilePath(), join(dest, k.fileName()), progress, depth + 1);
    } else {
        uploadFile(localSrc, dest, progress);
    }
}

// ---------------------------------------------------------------- entry points

void SftpBackend::copyToLocal(const QString &src, const QString &localDest, const ProgressFn &progress)
{
    std::lock_guard<std::recursive_mutex> lk(m_mx);
    ensure();
    if (canStream(src)) {
        Attr st{sftp_stat(m_sftp, u8(src).constData())};
        if (!st)
            throw BackendError(sftpErr(QStringLiteral("Cannot access %1").arg(src)));
        if (st->type == SSH_FILEXFER_TYPE_DIRECTORY)
            streamDownloadDir(src, localDest, progress);
        else
            streamDownloadFile(src, localDest, progress);
        return;
    }
    download(src, localDest, progress, 0);
}

void SftpBackend::copyFromLocal(const QString &localSrc, const QString &dest, const ProgressFn &progress)
{
    std::lock_guard<std::recursive_mutex> lk(m_mx);
    ensure();
    if (canStream(dest)) {
        if (QFileInfo(localSrc).isDir())
            streamUploadDir(localSrc, dest, progress);
        else
            streamUploadFile(localSrc, dest, progress);
        return;
    }
    upload(localSrc, dest, progress, 0);
}
