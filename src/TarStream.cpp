#include "TarStream.h"

#include "Backend.h"

#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QFileInfo>

#include <cstring>

#ifndef Q_OS_WIN
#include <sys/stat.h>
#endif

namespace {

constexpr int kBlock = 512;

void putOctal(char *field, int width, quint64 value)
{
    // width includes the terminating NUL
    std::memset(field, '0', size_t(width - 1));
    field[width - 1] = '\0';
    for (int i = width - 2; i >= 0 && value; --i) {
        field[i] = char('0' + (value & 7));
        value >>= 3;
    }
}

quint64 getNumber(const char *field, int width)
{
    // base-256 (GNU) for large values
    if (quint8(field[0]) & 0x80) {
        quint64 v = quint8(field[0]) & 0x7F;
        for (int i = 1; i < width; ++i)
            v = (v << 8) | quint8(field[i]);
        return v;
    }
    quint64 v = 0;
    for (int i = 0; i < width; ++i) {
        const char c = field[i];
        if (c == ' ' && v == 0)
            continue;
        if (c < '0' || c > '7')
            break;
        v = (v << 3) | quint64(c - '0');
    }
    return v;
}

QString fieldString(const char *field, int width)
{
    int n = 0;
    while (n < width && field[n])
        ++n;
    return QString::fromUtf8(field, n);
}

// "LEN key=value\n" where LEN counts the whole record
QByteArray paxRecord(const QByteArray &key, const QByteArray &value)
{
    const int base = key.size() + value.size() + 3; // space, '=', '\n'
    int len = base + 1;
    while (QByteArray::number(len).size() + base != len)
        ++len;
    return QByteArray::number(len) + ' ' + key + '=' + value + '\n';
}

QByteArray header(const QByteArray &name, char type, quint64 mode, quint64 size, qint64 mtime,
                  const QByteArray &link = {})
{
    QByteArray h(kBlock, '\0');
    char *b = h.data();
    std::memcpy(b, name.constData(), size_t(std::min<qsizetype>(name.size(), 100)));
    putOctal(b + 100, 8, mode & 07777);
    putOctal(b + 108, 8, 0); // uid
    putOctal(b + 116, 8, 0); // gid
    putOctal(b + 124, 12, size);
    putOctal(b + 136, 12, quint64(std::max<qint64>(0, mtime)));
    b[156] = type;
    std::memcpy(b + 157, link.constData(), size_t(std::min<qsizetype>(link.size(), 100)));
    std::memcpy(b + 257, "ustar", 6);
    std::memcpy(b + 263, "00", 2);
    std::memset(b + 148, ' ', 8);
    quint32 sum = 0;
    for (int i = 0; i < kBlock; ++i)
        sum += quint8(b[i]);
    putOctal(b + 148, 7, sum);
    b[155] = ' ';
    return h;
}

quint64 localMode(const QFileInfo &fi)
{
#ifndef Q_OS_WIN
    struct stat st {};
    if (::lstat(QFile::encodeName(fi.absoluteFilePath()).constData(), &st) == 0)
        return st.st_mode & 07777;
#endif
    return fi.isDir() ? 0755 : (fi.isExecutable() ? 0755 : 0644);
}

void emitEntry(const Tar::Sink &sink, const QByteArray &name, char type, quint64 mode, quint64 size, qint64 mtime,
               const QByteArray &link = {})
{
    QByteArray pax;
    if (name.size() > 99)
        pax += paxRecord("path", name);
    if (link.size() > 99)
        pax += paxRecord("linkpath", link);
    if (size > 077777777777ULL)
        pax += paxRecord("size", QByteArray::number(size));
    if (!pax.isEmpty()) {
        QByteArray h = header("PaxHeader", 'x', 0644, quint64(pax.size()), mtime);
        sink(h.constData(), h.size());
        pax.append(QByteArray((kBlock - pax.size() % kBlock) % kBlock, '\0'));
        sink(pax.constData(), pax.size());
    }
    const QByteArray h = header(name.left(100), type, mode, size > 077777777777ULL ? 0 : size, mtime, link.left(100));
    sink(h.constData(), h.size());
}

} // namespace

namespace Tar {

qint64 treeSize(const QString &localRoot)
{
    qint64 total = 0;
    QDirIterator it(localRoot, QDir::Files | QDir::Hidden | QDir::System | QDir::NoSymLinks, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        it.next();
        total += it.fileInfo().size();
    }
    return total;
}

void writeTree(const QString &localRoot, const Sink &sink, const Progress &progress)
{
    const QDir root(localRoot);
    qint64 done = 0;
    QByteArray buf(1 << 20, Qt::Uninitialized);

    // depth-first, folders before their contents
    QStringList stack{localRoot};
    while (!stack.isEmpty()) {
        const QString dir = stack.takeLast();
        const QFileInfoList kids = QDir(dir).entryInfoList(
            QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System, QDir::Name | QDir::DirsFirst);
        QStringList subdirs;
        for (const QFileInfo &fi : kids) {
            const QByteArray rel = root.relativeFilePath(fi.absoluteFilePath()).toUtf8();
            const qint64 mtime = fi.lastModified().toSecsSinceEpoch();
            if (fi.isSymLink()) {
                emitEntry(sink, rel, '2', 0777, 0, mtime, QFile::encodeName(fi.symLinkTarget()));
                continue;
            }
            if (fi.isDir()) {
                emitEntry(sink, rel + '/', '5', localMode(fi), 0, mtime);
                subdirs.prepend(fi.absoluteFilePath());
                continue;
            }
            if (!fi.isFile())
                continue; // sockets, fifos, devices

            QFile in(fi.absoluteFilePath());
            if (!in.open(QIODevice::ReadOnly))
                throw BackendError(QStringLiteral("Cannot read %1: %2").arg(fi.absoluteFilePath(), in.errorString()));
            const qint64 size = in.size();
            emitEntry(sink, rel, '0', localMode(fi), quint64(size), mtime);
            qint64 left = size;
            while (left > 0) {
                const qint64 n = in.read(buf.data(), std::min<qint64>(buf.size(), left));
                if (n <= 0)
                    throw BackendError(QStringLiteral("Read error on %1").arg(fi.absoluteFilePath()));
                sink(buf.constData(), n);
                left -= n;
                done += n;
                if (progress && !progress(fi.fileName(), done))
                    throw CancelledError();
            }
            const qint64 pad = (kBlock - size % kBlock) % kBlock;
            if (pad) {
                static const QByteArray zeros(kBlock, '\0');
                sink(zeros.constData(), pad);
            }
            if (progress && !progress(fi.fileName(), done))
                throw CancelledError();
        }
        stack << subdirs; // reversed via prepend, so they pop in name order
    }
    const QByteArray end(kBlock * 2, '\0');
    sink(end.constData(), end.size());
}

// ------------------------------------------------------------------ Extractor

Extractor::Extractor(const QString &destRoot) : m_root(QDir::cleanPath(destRoot))
{
    if (!QDir().mkpath(m_root))
        throw BackendError(QStringLiteral("Could not create folder %1").arg(m_root));
    m_rootCanonical = QFileInfo(m_root).canonicalFilePath();
}

Extractor::~Extractor() = default;

QString Extractor::safePath(const QString &name) const
{
    QString n = name;
    while (n.startsWith(QLatin1String("./")))
        n = n.mid(2);
    if (n.isEmpty() || n == QLatin1String(".") || n.startsWith('/') || QDir::isAbsolutePath(n))
        return {};
    const QStringList parts = n.split('/', Qt::SkipEmptyParts);
    for (const QString &p : parts)
        if (p == QLatin1String(".."))
            return {};
    const QString full = m_root + '/' + parts.join('/');
    // the parent must really be inside the destination (no escaping via symlinks)
    const QString parent = QFileInfo(full).absolutePath();
    QDir().mkpath(parent);
    const QString canon = QFileInfo(parent).canonicalFilePath();
    if (canon.isEmpty() || (canon != m_rootCanonical && !canon.startsWith(m_rootCanonical + '/')))
        return {};
    return full;
}

void Extractor::feed(const char *data, qint64 len)
{
    while (len > 0) {
        if (m_remaining > 0) {
            const qint64 n = std::min(len, m_remaining);
            if (m_type == 'x' || m_type == 'L' || m_type == 'K') {
                m_meta.append(data, int(n));
            } else if (m_file) {
                if (m_file->write(data, n) != n)
                    throw BackendError(QStringLiteral("Write error on %1: %2").arg(m_file->fileName(), m_file->errorString()));
                m_written += n;
            }
            data += n;
            len -= n;
            m_remaining -= n;
            if (m_remaining == 0 && m_padding == 0)
                endEntry();
            continue;
        }
        if (m_padding > 0) {
            const qint64 n = std::min(len, m_padding);
            data += n;
            len -= n;
            m_padding -= n;
            if (m_padding == 0)
                endEntry();
            continue;
        }
        const qint64 need = kBlock - m_header.size();
        const qint64 n = std::min(len, need);
        m_header.append(data, int(n));
        data += n;
        len -= n;
        if (m_header.size() == kBlock) {
            handleHeader();
            m_header.clear();
        }
    }
}

void Extractor::handleHeader()
{
    const char *h = m_header.constData();
    bool zero = true;
    for (int i = 0; i < kBlock && zero; ++i)
        zero = h[i] == 0;
    if (zero) {
        ++m_zeroBlocks;
        return;
    }
    m_zeroBlocks = 0;

    m_type = h[156] ? h[156] : '0';
    m_mode = int(getNumber(h + 100, 8));
    m_mtime = qint64(getNumber(h + 136, 12));
    qint64 size = qint64(getNumber(h + 124, 12));
    QString name = fieldString(h, 100);
    if (std::memcmp(h + 257, "ustar", 5) == 0) {
        const QString prefix = fieldString(h + 345, 155);
        if (!prefix.isEmpty())
            name = prefix + '/' + name;
    }
    m_link = fieldString(h + 157, 100);

    // overrides from a preceding pax header / GNU long name
    if (!m_paxPath.isEmpty() && m_type != 'x' && m_type != 'g' && m_type != 'L' && m_type != 'K') {
        name = m_paxPath;
        m_paxPath.clear();
    }
    if (!m_paxLink.isEmpty() && m_type != 'x' && m_type != 'L' && m_type != 'K') {
        m_link = m_paxLink;
        m_paxLink.clear();
    }
    if (m_paxSize >= 0 && m_type != 'x' && m_type != 'L' && m_type != 'K') {
        size = m_paxSize;
        m_paxSize = -1;
    }
    m_name = name;
    m_remaining = (m_type == '5' || m_type == '2' || m_type == '1') ? 0 : size;
    m_padding = (kBlock - m_remaining % kBlock) % kBlock;
    beginEntry();
    if (m_remaining == 0 && m_padding == 0)
        endEntry();
}

void Extractor::beginEntry()
{
    m_meta.clear();
    m_skip = false;
    if (m_type == 'x' || m_type == 'L' || m_type == 'K')
        return; // payload collected in m_meta
    if (m_type == 'g') {
        m_skip = true;
        return;
    }

    const QString path = safePath(m_name);
    if (path.isEmpty()) {
        m_skip = true;
        return;
    }
    m_current = QFileInfo(path).fileName();

    switch (m_type) {
    case '5':
        QDir().mkpath(path);
        break;
    case '2':
#ifndef Q_OS_WIN
        QFile::remove(path);
        QFile::link(m_link, path);
#endif
        break;
    case '0':
    case '7': {
        QFile::remove(path); // replace, don't write through an existing symlink
        m_file = std::make_unique<QFile>(path);
        if (!m_file->open(QIODevice::WriteOnly | QIODevice::Truncate))
            throw BackendError(QStringLiteral("Cannot write %1: %2").arg(path, m_file->errorString()));
        break;
    }
    default:
        m_skip = true; // hard links, devices, fifos: not needed for file transfers
        break;
    }
}

void Extractor::endEntry()
{
    if (m_type == 'x') {
        // "LEN key=value\n" records
        int p = 0;
        while (p < m_meta.size()) {
            const int sp = m_meta.indexOf(' ', p);
            if (sp < 0)
                break;
            const int len = m_meta.mid(p, sp - p).toInt();
            if (len <= 0 || p + len > m_meta.size())
                break;
            const QByteArray rec = m_meta.mid(sp + 1, len - (sp - p) - 2);
            const int eq = rec.indexOf('=');
            if (eq > 0) {
                const QByteArray key = rec.left(eq), val = rec.mid(eq + 1);
                if (key == "path")
                    m_paxPath = QString::fromUtf8(val);
                else if (key == "linkpath")
                    m_paxLink = QString::fromUtf8(val);
                else if (key == "size")
                    m_paxSize = val.toLongLong();
            }
            p += len;
        }
    } else if (m_type == 'L') {
        m_paxPath = QString::fromUtf8(m_meta.constData(), int(qstrnlen(m_meta.constData(), uint(m_meta.size()))));
    } else if (m_type == 'K') {
        m_paxLink = QString::fromUtf8(m_meta.constData(), int(qstrnlen(m_meta.constData(), uint(m_meta.size()))));
    }
    m_meta.clear();

    if (m_file) {
        const QString fn = m_file->fileName();
        m_file->close();
        m_file.reset();
#ifndef Q_OS_WIN
        QFile::setPermissions(fn, QFileDevice::Permissions(
                                      ((m_mode & 0400) ? QFile::ReadOwner | QFile::ReadUser : QFileDevice::Permissions()) |
                                      ((m_mode & 0200) ? QFile::WriteOwner | QFile::WriteUser : QFileDevice::Permissions()) |
                                      ((m_mode & 0100) ? QFile::ExeOwner | QFile::ExeUser : QFileDevice::Permissions()) |
                                      ((m_mode & 0040) ? QFile::ReadGroup : QFileDevice::Permissions()) |
                                      ((m_mode & 0020) ? QFile::WriteGroup : QFileDevice::Permissions()) |
                                      ((m_mode & 0010) ? QFile::ExeGroup : QFileDevice::Permissions()) |
                                      ((m_mode & 0004) ? QFile::ReadOther : QFileDevice::Permissions()) |
                                      ((m_mode & 0002) ? QFile::WriteOther : QFileDevice::Permissions()) |
                                      ((m_mode & 0001) ? QFile::ExeOther : QFileDevice::Permissions())));
#endif
        if (m_mtime > 0) {
            QFile f(fn);
            if (f.open(QIODevice::ReadWrite))
                f.setFileTime(QDateTime::fromSecsSinceEpoch(m_mtime), QFileDevice::FileModificationTime);
        }
    }
    m_type = 0;
}

void Extractor::finish()
{
    if (m_remaining > 0 || m_padding > 0 || m_file)
        throw BackendError(QStringLiteral("The transfer was cut off before it finished"));
}

} // namespace Tar
