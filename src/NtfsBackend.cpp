#include "NtfsBackend.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>

#include <algorithm>
#include <cstring>

#ifdef Q_OS_LINUX
#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusMetaType>
#include <QDBusInterface>
#include <QDBusMessage>
#include <QDBusObjectPath>
#include <QDBusUnixFileDescriptor>
#include <QDBusVariant>
#include <unistd.h>
#endif

namespace {

constexpr quint32 AT_STANDARD_INFORMATION = 0x10;
constexpr quint32 AT_ATTRIBUTE_LIST = 0x20;
constexpr quint32 AT_FILE_NAME = 0x30;
constexpr quint32 AT_DATA = 0x80;
constexpr quint32 AT_INDEX_ROOT = 0x90;
constexpr quint32 AT_INDEX_ALLOCATION = 0xA0;
constexpr quint32 AT_BITMAP = 0xB0;
constexpr quint32 AT_REPARSE_POINT = 0xC0;
constexpr quint32 AT_END = 0xFFFFFFFF;

constexpr quint16 ATTR_COMPRESSED = 0x0001;
constexpr quint16 ATTR_ENCRYPTED = 0x4000;

constexpr quint32 FILE_ATTR_HIDDEN = 0x0002;
constexpr quint32 FILE_ATTR_SYSTEM = 0x0004;
constexpr quint32 FILE_ATTR_REPARSE = 0x0400;
constexpr quint32 FILE_ATTR_DIRECTORY = 0x10000000;

constexpr quint32 TAG_MOUNT_POINT = 0xA0000003;
constexpr quint32 TAG_SYMLINK = 0xA000000C;
constexpr quint32 TAG_WOF = 0x80000017;

constexpr quint64 ROOT_RECORD = 5;
constexpr quint64 REF_MASK = 0x0000FFFFFFFFFFFFULL;

inline quint8 u8(const QByteArray &b, qint64 o) { return o >= 0 && o < b.size() ? quint8(b[o]) : 0; }
inline quint16 u16(const QByteArray &b, qint64 o)
{
    if (o < 0 || o + 2 > b.size())
        return 0;
    return quint16(quint8(b[o])) | quint16(quint8(b[o + 1])) << 8;
}
inline quint32 u32(const QByteArray &b, qint64 o)
{
    if (o < 0 || o + 4 > b.size())
        return 0;
    return quint32(u16(b, o)) | quint32(u16(b, o + 2)) << 16;
}
inline quint64 u64(const QByteArray &b, qint64 o)
{
    if (o < 0 || o + 8 > b.size())
        return 0;
    return quint64(u32(b, o)) | quint64(u32(b, o + 4)) << 32;
}
inline void w16(QByteArray &b, qint64 o, quint16 v)
{
    b[o] = char(v & 0xFF);
    b[o + 1] = char(v >> 8);
}

QString utf16(const QByteArray &b, qint64 off, int chars)
{
    if (off < 0 || chars <= 0 || off + qint64(chars) * 2 > b.size())
        return {};
    QString s(chars, Qt::Uninitialized);
    for (int i = 0; i < chars; ++i)
        s[i] = QChar(u16(b, off + i * 2));
    return s;
}

QDateTime fromFileTime(quint64 ft)
{
    if (ft == 0)
        return {};
    // 100ns intervals since 1601-01-01
    const qint64 secs = qint64(ft / 10000000ULL) - 11644473600LL;
    return QDateTime::fromSecsSinceEpoch(secs);
}

[[noreturn]] void corrupt(const QString &what)
{
    throw BackendError(QStringLiteral("NTFS: %1 (the partition may be damaged, or Windows left it in an inconsistent state)").arg(what));
}

} // namespace

// ============================================================ LZNT1

namespace Lznt1 {

QByteArray decompress(const QByteArray &in, qint64 maxOut)
{
    QByteArray out;
    out.reserve(int(std::min<qint64>(maxOut, 1 << 20)));
    qint64 p = 0;
    while (p + 2 <= in.size() && out.size() < maxOut) {
        const quint16 h = u16(in, p);
        p += 2;
        if (h == 0)
            break;
        qint64 size = (h & 0x0FFF) + 1;
        if (p + size > in.size())
            size = in.size() - p;
        const qint64 chunkStart = out.size();

        if (!(h & 0x8000)) {
            out.append(in.constData() + p, int(size)); // stored uncompressed
        } else {
            const qint64 end = p + size;
            qint64 q = p;
            while (q < end) {
                const quint8 flags = quint8(in[q++]);
                for (int bit = 0; bit < 8 && q < end; ++bit) {
                    if (!(flags & (1 << bit))) {
                        out.append(in[q++]);
                        continue;
                    }
                    if (q + 2 > end) {
                        q = end;
                        break;
                    }
                    const quint16 token = u16(in, q);
                    q += 2;
                    const qint64 pos = out.size() - chunkStart;
                    int offBits = 4;
                    for (qint64 i = pos - 1; i >= 0x10; i >>= 1)
                        ++offBits;
                    const int lenBits = 16 - offBits;
                    const qint64 length = (token & ((1 << lenBits) - 1)) + 3;
                    const qint64 disp = (token >> lenBits) + 1;
                    if (disp > pos)
                        corrupt(QStringLiteral("bad LZNT1 back-reference"));
                    const qint64 from = out.size() - disp;
                    for (qint64 k = 0; k < length; ++k)
                        out.append(out.at(from + k));
                }
            }
        }
        p += size;
        // every chunk stands for 4096 bytes of output
        const qint64 produced = out.size() - chunkStart;
        if (produced < 4096 && p + 2 <= in.size() && u16(in, p) != 0)
            out.append(QByteArray(int(4096 - produced), '\0'));
    }
    if (out.size() > maxOut)
        out.truncate(int(maxOut));
    return out;
}

} // namespace Lznt1

// ============================================================ NtfsBackend

NtfsBackend::NtfsBackend(QString device, QString label) : m_device(std::move(device)), m_label(std::move(label)) {}

NtfsBackend::~NtfsBackend() = default;

void NtfsBackend::readOnly()
{
    throw BackendError(QStringLiteral("This Windows drive is open read-only (built-in NTFS reader). "
                                      "Copy files out of it instead."));
}

QString NtfsBackend::displayName() const
{
    return m_label.isEmpty() ? QStringLiteral("Windows") : m_label;
}

bool NtfsBackend::isAlive()
{
    std::unique_lock<std::recursive_mutex> lk(m_mx, std::try_to_lock);
    if (!lk.owns_lock())
        return true;
    return m_dev && m_dev->isOpen();
}

void NtfsBackend::openDevice()
{
    m_dev.reset();
    auto f = std::make_unique<QFile>(m_device);
    if (f->open(QIODevice::ReadOnly)) { // root, the "disk" group, or an image file
        m_dev = std::move(f);
        return;
    }
#ifdef Q_OS_LINUX
    // Ask udisks2 for a read-only file descriptor; polkit shows the password prompt.
    QDBusConnection bus = QDBusConnection::systemBus();
    if (!bus.isConnected())
        throw BackendError(QStringLiteral("Cannot read %1 (permission denied) and the system D-Bus is not available.").arg(m_device));

    QString objPath;
    {
        QDBusInterface mgr(QStringLiteral("org.freedesktop.UDisks2"), QStringLiteral("/org/freedesktop/UDisks2/Manager"),
                           QStringLiteral("org.freedesktop.UDisks2.Manager"), bus);
        QVariantMap spec{{QStringLiteral("path"), m_device}};
        const QDBusMessage r = mgr.call(QStringLiteral("ResolveDevice"), spec, QVariantMap{});
        if (r.type() == QDBusMessage::ReplyMessage && !r.arguments().isEmpty()) {
            const auto paths = qdbus_cast<QList<QDBusObjectPath>>(r.arguments().at(0));
            if (!paths.isEmpty())
                objPath = paths.first().path();
        }
    }
    if (objPath.isEmpty()) {
        QString name = QFileInfo(m_device).fileName();
        QString esc;
        for (QChar c : name)
            esc += (c.isLetterOrNumber() && c.unicode() < 128) ? QString(c) : QStringLiteral("_%1").arg(uint(c.unicode()), 2, 16, QChar('0'));
        objPath = QStringLiteral("/org/freedesktop/UDisks2/block_devices/") + esc;
    }

    QDBusInterface block(QStringLiteral("org.freedesktop.UDisks2"), objPath, QStringLiteral("org.freedesktop.UDisks2.Block"), bus);
    block.setTimeout(5 * 60 * 1000); // the user may take a while to type the password
    const QDBusMessage reply = block.call(QStringLiteral("OpenForBackup"), QVariantMap{});
    if (reply.type() != QDBusMessage::ReplyMessage || reply.arguments().isEmpty()) {
        const QString err = reply.errorMessage();
        if (reply.errorName().contains(QLatin1String("NotAuthorized")))
            throw CancelledError();
        throw BackendError(QStringLiteral("Could not open %1 for reading: %2\n\nIs udisks2 installed and a polkit agent running?")
                               .arg(m_device, err.isEmpty() ? QStringLiteral("no reply from udisks2") : err));
    }
    const auto fd = reply.arguments().at(0).value<QDBusUnixFileDescriptor>();
    if (!fd.isValid())
        throw BackendError(QStringLiteral("udisks2 returned no file descriptor for %1").arg(m_device));
    const int dupFd = ::dup(fd.fileDescriptor());
    auto df = std::make_unique<QFile>();
    if (dupFd < 0 || !df->open(dupFd, QIODevice::ReadOnly, QFileDevice::AutoCloseHandle))
        throw BackendError(QStringLiteral("Could not use the file descriptor for %1").arg(m_device));
    m_dev = std::move(df);
#else
    throw BackendError(QStringLiteral("Cannot open %1: %2").arg(m_device, f->errorString()));
#endif
}

void NtfsBackend::readAt(qint64 off, char *buf, qint64 len)
{
    if (!m_dev || !m_dev->seek(off))
        throw BackendError(QStringLiteral("NTFS: seek failed at offset %1").arg(off));
    qint64 done = 0;
    while (done < len) {
        const qint64 n = m_dev->read(buf + done, len - done);
        if (n <= 0)
            throw BackendError(QStringLiteral("NTFS: read failed at offset %1").arg(off + done));
        done += n;
    }
}

void NtfsBackend::reconnect()
{
    std::lock_guard<std::recursive_mutex> lk(m_mx);
    m_recCache.clear();
    m_dirCache.clear();
    m_pathCache.clear();
    m_mftRuns.clear();
    openDevice();

    QByteArray bs(512, '\0');
    readAt(0, bs.data(), 512);
    if (bs.mid(3, 8) != QByteArrayLiteral("NTFS    "))
        throw BackendError(QStringLiteral("%1 is not an NTFS partition").arg(m_device));

    const quint16 bps = u16(bs, 0x0B);
    const quint8 spcRaw = u8(bs, 0x0D);
    const qint64 spc = spcRaw <= 0x80 ? spcRaw : (qint64(1) << (256 - spcRaw));
    m_clusterSize = qint64(bps) * spc;
    m_mftLcn = qint64(u64(bs, 0x30));
    const qint8 cpr = qint8(bs[0x40]);
    m_recordSize = cpr > 0 ? cpr * m_clusterSize : (qint64(1) << -cpr);
    const qint8 cpi = qint8(bs[0x44]);
    m_indexSize = cpi > 0 ? cpi * m_clusterSize : (qint64(1) << -cpi);
    if (bps < 256 || m_clusterSize <= 0 || m_clusterSize > (2 << 20) || m_recordSize < 512 || m_recordSize > 65536)
        throw BackendError(QStringLiteral("%1: unsupported NTFS geometry").arg(m_device));

    // $MFT record 0 sits at the MFT's first cluster; its $DATA maps the rest of the MFT.
    QByteArray rec0(int(m_recordSize), '\0');
    readAt(m_mftLcn * m_clusterSize, rec0.data(), m_recordSize);
    applyFixups(rec0, "FILE");
    for (const Attr &a : parseAttrs(rec0))
        if (a.type == AT_DATA && a.name.isEmpty() && a.nonResident)
            m_mftRuns << a.runs;
    if (m_mftRuns.isEmpty())
        corrupt(QStringLiteral("$MFT has no data runs"));
    m_recCache.insert(0, rec0);

    // A heavily fragmented $MFT keeps the rest of its runlist in extension records
    bool hasList = false;
    for (const Attr &a : parseAttrs(rec0))
        hasList |= a.type == AT_ATTRIBUTE_LIST;
    if (hasList) {
        const Attr all = merged(attributes(0, AT_DATA, QString()));
        if (!all.runs.isEmpty())
            m_mftRuns = all.runs;
    }

    if (m_label.isEmpty()) {
        // $Volume (record 3) has the volume name (attribute 0x60)
        try {
            for (const Attr &a : parseAttrs(readRecord(3)))
                if (a.type == 0x60 && !a.nonResident)
                    m_label = utf16(a.resident, 0, a.resident.size() / 2);
        } catch (...) {
        }
    }
}

void NtfsBackend::applyFixups(QByteArray &buf, const char *magic) const
{
    if (buf.size() < 48 || std::memcmp(buf.constData(), magic, 4) != 0) {
        if (std::memcmp(buf.constData(), "BAAD", 4) == 0)
            corrupt(QStringLiteral("record marked bad"));
        corrupt(QStringLiteral("expected %1 record").arg(QString::fromLatin1(magic)));
    }
    const quint16 usaOff = u16(buf, 4);
    const quint16 usaCount = u16(buf, 6);
    if (usaOff + qint64(usaCount) * 2 > buf.size())
        corrupt(QStringLiteral("bad update sequence array"));
    const quint16 usn = u16(buf, usaOff);
    for (int i = 1; i < usaCount; ++i) {
        const qint64 pos = qint64(i) * 512 - 2;
        if (pos + 2 > buf.size())
            break;
        if (u16(buf, pos) != usn)
            corrupt(QStringLiteral("torn write detected (update sequence mismatch)"));
        w16(buf, pos, u16(buf, usaOff + i * 2));
    }
}

void NtfsBackend::readRuns(const QList<Run> &runs, qint64 off, char *buf, qint64 len)
{
    std::memset(buf, 0, size_t(len));
    const qint64 end = off + len;
    for (const Run &r : runs) {
        const qint64 rs = r.vcn * m_clusterSize;
        const qint64 re = (r.vcn + r.len) * m_clusterSize;
        const qint64 a = std::max(rs, off);
        const qint64 b = std::min(re, end);
        if (a >= b)
            continue;
        if (r.lcn >= 0)
            readAt(r.lcn * m_clusterSize + (a - rs), buf + (a - off), b - a);
    }
}

QByteArray NtfsBackend::readRecord(quint64 n)
{
    auto it = m_recCache.constFind(n);
    if (it != m_recCache.constEnd())
        return *it;
    QByteArray rec(int(m_recordSize), '\0');
    readRuns(m_mftRuns, qint64(n) * m_recordSize, rec.data(), m_recordSize);
    applyFixups(rec, "FILE");
    if (m_recCache.size() > 20000)
        m_recCache.clear();
    m_recCache.insert(n, rec);
    return rec;
}

QList<NtfsBackend::Attr> NtfsBackend::parseAttrs(const QByteArray &rec) const
{
    QList<Attr> out;
    qint64 off = u16(rec, 0x14);
    while (off + 16 <= rec.size()) {
        const quint32 type = u32(rec, off);
        if (type == AT_END)
            break;
        const quint32 len = u32(rec, off + 4);
        if (len < 16 || off + len > rec.size())
            break;
        Attr a;
        a.type = type;
        a.nonResident = u8(rec, off + 8) != 0;
        const int nameLen = u8(rec, off + 9);
        const quint16 nameOff = u16(rec, off + 0x0A);
        a.flags = u16(rec, off + 0x0C);
        a.id = u16(rec, off + 0x0E);
        a.name = utf16(rec, off + nameOff, nameLen);
        if (!a.nonResident) {
            const quint32 vlen = u32(rec, off + 0x10);
            const quint16 voff = u16(rec, off + 0x14);
            if (voff + vlen <= len)
                a.resident = rec.mid(int(off + voff), int(vlen));
            a.dataSize = a.allocSize = a.initSize = a.resident.size();
        } else {
            a.startVcn = qint64(u64(rec, off + 0x10));
            const quint16 runOff = u16(rec, off + 0x20);
            a.compUnit = u16(rec, off + 0x22);
            a.allocSize = qint64(u64(rec, off + 0x28));
            a.dataSize = qint64(u64(rec, off + 0x30));
            a.initSize = qint64(u64(rec, off + 0x38));

            qint64 p = off + runOff;
            const qint64 end = off + len;
            qint64 vcn = a.startVcn;
            qint64 lcn = 0;
            while (p < end) {
                const quint8 h = u8(rec, p);
                if (h == 0)
                    break;
                const int lenSize = h & 0x0F, offSize = h >> 4;
                ++p;
                if (lenSize == 0 || lenSize > 8 || offSize > 8 || p + lenSize + offSize > end)
                    break;
                quint64 length = 0;
                for (int i = 0; i < lenSize; ++i)
                    length |= quint64(u8(rec, p + i)) << (8 * i);
                p += lenSize;
                if (offSize == 0) {
                    a.runs << Run{vcn, -1, qint64(length)};
                } else {
                    qint64 delta = 0;
                    for (int i = 0; i < offSize; ++i)
                        delta |= qint64(u8(rec, p + i)) << (8 * i);
                    if (u8(rec, p + offSize - 1) & 0x80) // sign-extend
                        delta |= ~((qint64(1) << (8 * offSize)) - 1);
                    lcn += delta;
                    a.runs << Run{vcn, lcn, qint64(length)};
                }
                p += offSize;
                vcn += qint64(length);
            }
        }
        out << a;
        off += len;
    }
    return out;
}

QList<NtfsBackend::Attr> NtfsBackend::attributes(quint64 rec, quint32 type, const QString &name, bool anyName)
{
    const QByteArray base = readRecord(rec);
    const QList<Attr> baseAttrs = parseAttrs(base);
    const Attr *list = nullptr;
    for (const Attr &a : baseAttrs)
        if (a.type == AT_ATTRIBUTE_LIST)
            list = &a;

    auto matches = [&](const Attr &a) { return a.type == type && (anyName || a.name == name); };

    QList<Attr> out;
    if (!list) {
        for (const Attr &a : baseAttrs)
            if (matches(a))
                out << a;
        return out;
    }

    // $ATTRIBUTE_LIST: the attribute's pieces may live in other MFT records
    const QByteArray data = list->nonResident ? readAll(*list) : list->resident;
    QHash<quint64, QList<Attr>> recAttrs;
    recAttrs.insert(rec, baseAttrs);
    qint64 p = 0;
    while (p + 0x1A <= data.size()) {
        const quint32 t = u32(data, p);
        const quint16 len = u16(data, p + 4);
        if (len < 0x1A)
            break;
        const int nameLen = u8(data, p + 6);
        const int nameOff = u8(data, p + 7);
        const quint64 ref = u64(data, p + 0x10) & REF_MASK;
        const quint16 attrId = u16(data, p + 0x18);
        const QString n = utf16(data, p + nameOff, nameLen);
        if (t == type && (anyName || n == name)) {
            if (!recAttrs.contains(ref))
                recAttrs.insert(ref, parseAttrs(readRecord(ref)));
            for (const Attr &a : recAttrs.value(ref))
                if (a.type == t && a.id == attrId && a.name == n) {
                    out << a;
                    break;
                }
        }
        p += len;
    }
    return out;
}

NtfsBackend::Attr NtfsBackend::merged(const QList<Attr> &segments) const
{
    if (segments.isEmpty())
        return {};
    QList<Attr> segs = segments;
    std::sort(segs.begin(), segs.end(), [](const Attr &a, const Attr &b) { return a.startVcn < b.startVcn; });
    Attr m = segs.first();
    for (int i = 1; i < segs.size(); ++i)
        m.runs << segs[i].runs;
    return m;
}

QByteArray NtfsBackend::readAll(const Attr &a)
{
    if (!a.nonResident)
        return a.resident;
    if (a.dataSize < 0 || a.dataSize > (256LL << 20))
        corrupt(QStringLiteral("metadata attribute too large"));
    QByteArray out(int(a.dataSize), '\0');
    readRuns(a.runs, 0, out.data(), a.dataSize);
    return out;
}

void NtfsBackend::parseIndexEntries(const QByteArray &buf, int start, int end, QList<DirEntry> &out) const
{
    qint64 p = start;
    end = std::min<int>(end, buf.size());
    while (p + 0x10 <= end) {
        const quint64 ref = u64(buf, p);
        const quint16 elen = u16(buf, p + 8);
        const quint16 klen = u16(buf, p + 0x0A);
        const quint16 flags = u16(buf, p + 0x0C);
        if (flags & 0x2) // last entry (no key)
            break;
        if (elen < 0x10 || p + elen > end)
            break;
        if (klen >= 0x42) {
            const qint64 fn = p + 0x10;
            const int nameLen = u8(buf, fn + 0x40);
            const int ns = u8(buf, fn + 0x41);
            if (ns != 2) { // skip DOS 8.3 aliases
                DirEntry e;
                e.ref = ref & REF_MASK;
                e.name = utf16(buf, fn + 0x42, nameLen);
                e.flags = u32(buf, fn + 0x38);
                e.size = qint64(u64(buf, fn + 0x30));
                e.mtime = u64(buf, fn + 0x10);
                e.isDir = e.flags & FILE_ATTR_DIRECTORY;
                if (!e.name.isEmpty() && e.name != QLatin1String("."))
                    out << e;
            }
        }
        p += elen;
    }
}

QList<NtfsBackend::DirEntry> NtfsBackend::listDir(quint64 rec)
{
    auto cached = m_dirCache.constFind(rec);
    if (cached != m_dirCache.constEnd())
        return *cached;

    const QList<Attr> roots = attributes(rec, AT_INDEX_ROOT, QStringLiteral("$I30"));
    if (roots.isEmpty())
        throw BackendError(QStringLiteral("Not a folder"));
    QList<DirEntry> out;

    const QByteArray &ir = roots.first().resident;
    parseIndexEntries(ir, int(0x10 + u32(ir, 0x10)), int(0x10 + u32(ir, 0x14)), out);

    const Attr alloc = merged(attributes(rec, AT_INDEX_ALLOCATION, QStringLiteral("$I30")));
    if (alloc.nonResident && alloc.dataSize > 0) {
        QByteArray bitmap;
        const QList<Attr> bm = attributes(rec, AT_BITMAP, QStringLiteral("$I30"));
        if (!bm.isEmpty())
            bitmap = readAll(merged(bm));
        const qint64 blocks = alloc.dataSize / m_indexSize;
        QByteArray block(int(m_indexSize), '\0');
        for (qint64 b = 0; b < blocks; ++b) {
            if (!bitmap.isEmpty() && !(u8(bitmap, b / 8) & (1 << (b % 8))))
                continue; // unused block may hold stale entries
            readRuns(alloc.runs, b * m_indexSize, block.data(), m_indexSize);
            if (std::memcmp(block.constData(), "INDX", 4) != 0)
                continue;
            QByteArray fixed = block;
            applyFixups(fixed, "INDX");
            parseIndexEntries(fixed, int(0x18 + u32(fixed, 0x18)), int(0x18 + u32(fixed, 0x1C)), out);
        }
    }

    // index B-trees are sorted per node, not globally; dedupe hard-link/namespace duplicates
    QHash<QString, int> seen;
    QList<DirEntry> unique;
    for (const DirEntry &e : out) {
        const QString key = QString::number(e.ref) + '/' + e.name;
        if (seen.contains(key))
            continue;
        seen.insert(key, 1);
        unique << e;
    }
    if (m_dirCache.size() > 2000)
        m_dirCache.clear();
    m_dirCache.insert(rec, unique);
    return unique;
}

qint64 NtfsBackend::fileSize(quint64 rec)
{
    const QList<Attr> segs = attributes(rec, AT_DATA, QString());
    if (segs.isEmpty())
        return 0;
    const Attr m = merged(segs);
    return m.dataSize;
}

QString NtfsBackend::reparseTarget(quint64 rec, const QString &parentPath, quint32 *tagOut)
{
    const QList<Attr> rp = attributes(rec, AT_REPARSE_POINT, QString(), true);
    if (rp.isEmpty())
        return {};
    const QByteArray d = readAll(merged(rp));
    const quint32 tag = u32(d, 0);
    if (tagOut)
        *tagOut = tag;
    QString target;
    bool relative = false;
    if (tag == TAG_MOUNT_POINT) {
        const quint16 so = u16(d, 8), sl = u16(d, 10), po = u16(d, 12), pl = u16(d, 14);
        target = utf16(d, 16 + po, pl / 2);
        if (target.isEmpty())
            target = utf16(d, 16 + so, sl / 2);
    } else if (tag == TAG_SYMLINK) {
        const quint16 so = u16(d, 8), sl = u16(d, 10), po = u16(d, 12), pl = u16(d, 14);
        relative = u32(d, 16) & 1;
        target = utf16(d, 20 + po, pl / 2);
        if (target.isEmpty())
            target = utf16(d, 20 + so, sl / 2);
    } else {
        return {};
    }
    if (target.startsWith(QLatin1String("\\??\\")))
        target = target.mid(4);
    target.replace('\\', '/');
    if (relative)
        return normalize(join(parentPath, target));
    // "C:/Users/Default" -> "/Users/Default" (assume links point into this volume)
    if (target.size() >= 2 && target[1] == ':')
        target = target.mid(2);
    if (!target.startsWith('/'))
        target.prepend('/');
    return normalize(target);
}

quint64 NtfsBackend::resolve(const QString &path, int depth)
{
    if (depth > 8)
        throw BackendError(QStringLiteral("Too many levels of links at %1").arg(path));
    const QString norm = normalize(path);
    if (norm == QLatin1String("/"))
        return ROOT_RECORD;
    auto cached = m_pathCache.constFind(norm.toLower());
    if (cached != m_pathCache.constEnd())
        return *cached;

    quint64 rec = ROOT_RECORD;
    QString cur = QStringLiteral("/");
    for (const QString &comp : norm.split('/', Qt::SkipEmptyParts)) {
        const QList<DirEntry> entries = listDir(rec);
        const DirEntry *hit = nullptr;
        for (const DirEntry &e : entries)
            if (e.name == comp) {
                hit = &e;
                break;
            }
        if (!hit)
            for (const DirEntry &e : entries)
                if (e.name.compare(comp, Qt::CaseInsensitive) == 0) {
                    hit = &e;
                    break;
                }
        if (!hit)
            throw BackendError(QStringLiteral("No such file or folder: %1").arg(norm));
        const QString next = join(cur, hit->name);
        {
            quint32 tag = 0;
            const QString target = reparseTarget(hit->ref, cur, &tag);
            if (tag != TAG_WOF && !target.isEmpty() && target != next) {
                rec = resolve(target, depth + 1);
                cur = next;
                continue;
            }
        }
        rec = hit->ref;
        cur = next;
    }
    if (m_pathCache.size() > 20000)
        m_pathCache.clear();
    m_pathCache.insert(norm.toLower(), rec);
    return rec;
}

QList<FileEntry> NtfsBackend::list(const QString &path)
{
    std::lock_guard<std::recursive_mutex> lk(m_mx);
    if (!m_dev)
        throw BackendError(QStringLiteral("%1 is not open").arg(m_device));
    const quint64 rec = resolve(path);
    const QList<DirEntry> entries = listDir(rec);
    const bool exactSizes = entries.size() <= 4000;

    QList<FileEntry> out;
    out.reserve(entries.size());
    for (const DirEntry &d : entries) {
        FileEntry e;
        e.name = d.name;
        e.isDir = d.isDir;
        quint32 fileAttrs = d.flags;
        e.modified = fromFileTime(d.mtime);
        if (!d.isDir)
            e.size = d.size;

        // The record is authoritative: index copies of sizes/flags are often stale.
        if (exactSizes) {
            try {
                const QList<Attr> attrs = parseAttrs(readRecord(d.ref));
                for (const Attr &a : attrs) {
                    if (a.type == AT_STANDARD_INFORMATION && a.resident.size() >= 0x24) {
                        fileAttrs = u32(a.resident, 0x20) | (d.flags & FILE_ATTR_DIRECTORY);
                        e.modified = fromFileTime(u64(a.resident, 0x08));
                    } else if (a.type == AT_REPARSE_POINT) {
                        fileAttrs |= FILE_ATTR_REPARSE;
                    }
                }
                if (!d.isDir)
                    e.size = fileSize(d.ref);
            } catch (...) {
            }
        }
        e.isLink = fileAttrs & FILE_ATTR_REPARSE;
        e.hidden = (fileAttrs & (FILE_ATTR_HIDDEN | FILE_ATTR_SYSTEM)) || d.name.startsWith('$') || d.ref < 16;
        e.permissions = e.isDir ? 0755 : 0644;

        if (e.isLink) {
            try {
                quint32 tag = 0;
                const QString t = reparseTarget(d.ref, path, &tag);
                if (tag == TAG_WOF) {
                    e.isLink = false; // CompactOS-compressed file, not a link
                } else if (!t.isEmpty()) {
                    const quint64 tr = resolve(t, 1);
                    e.isDir = !attributes(tr, AT_INDEX_ROOT, QStringLiteral("$I30")).isEmpty();
                    if (!e.isDir)
                        e.size = fileSize(tr);
                }
            } catch (...) {
            }
        }
        out << e;
    }
    return out;
}

bool NtfsBackend::exists(const QString &path)
{
    std::lock_guard<std::recursive_mutex> lk(m_mx);
    try {
        resolve(path);
        return true;
    } catch (const BackendError &) {
        return false;
    }
}

void NtfsBackend::copyToLocal(const QString &src, const QString &localDest, const ProgressFn &progress)
{
    std::lock_guard<std::recursive_mutex> lk(m_mx);
    if (!m_dev)
        throw BackendError(QStringLiteral("%1 is not open").arg(m_device));

    const quint64 rec = resolve(src); // follows links
    if (!attributes(rec, AT_INDEX_ROOT, QStringLiteral("$I30")).isEmpty()) {
        if (!QDir().mkpath(localDest))
            throw BackendError(QStringLiteral("Could not create folder %1").arg(localDest));
        for (const FileEntry &e : list(src)) {
            if (e.isLink && e.isDir)
                continue; // don't follow junctions while copying trees
            copyToLocal(join(src, e.name), localDest + '/' + e.name, progress);
        }
        return;
    }

    const QString shown = fileName(src);
    quint32 tag = 0;
    reparseTarget(rec, parent(src), &tag);
    if (tag == TAG_WOF)
        throw BackendError(QStringLiteral("%1 is compressed with Windows CompactOS (WOF), which the built-in reader can't decompress yet.").arg(shown));

    const QList<Attr> segs = attributes(rec, AT_DATA, QString());
    QFile out(localDest);
    if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate))
        throw BackendError(QStringLiteral("Cannot write %1: %2").arg(localDest, out.errorString()));
    auto cancel = [&] {
        out.close();
        out.remove();
        throw CancelledError();
    };

    if (segs.isEmpty()) {
        if (progress && !progress(shown, 0, 0))
            cancel();
        return;
    }
    const Attr a = merged(segs);
    if (a.flags & ATTR_ENCRYPTED)
        throw BackendError(QStringLiteral("%1 is encrypted with EFS and can only be read from Windows.").arg(shown));

    const qint64 total = a.dataSize;
    if (progress && !progress(shown, 0, total))
        cancel();

    if (!a.nonResident) {
        out.write(a.resident);
        if (progress)
            progress(shown, total, total);
        return;
    }

    const bool compressed = (a.flags & ATTR_COMPRESSED) && a.compUnit > 0;
    if (!compressed) {
        const qint64 chunk = 4 << 20;
        QByteArray buf(int(chunk), '\0');
        for (qint64 off = 0; off < total; off += chunk) {
            const qint64 n = std::min(chunk, total - off);
            readRuns(a.runs, off, buf.data(), n);
            if (off + n > a.initSize) { // past "valid data length" reads as zeros
                const qint64 from = std::max<qint64>(0, a.initSize - off);
                std::memset(buf.data() + from, 0, size_t(n - from));
            }
            if (out.write(buf.constData(), n) != n)
                throw BackendError(QStringLiteral("Write error on %1: %2").arg(localDest, out.errorString()));
            if (progress && !progress(shown, off + n, total))
                cancel();
        }
        return;
    }

    // LZNT1: data is stored per compression unit (usually 16 clusters)
    const qint64 cuClusters = qint64(1) << a.compUnit;
    const qint64 cuBytes = cuClusters * m_clusterSize;
    for (qint64 off = 0; off < total; off += cuBytes) {
        const qint64 cuVcn = off / m_clusterSize;
        qint64 allocated = 0;
        for (const Run &r : a.runs) {
            const qint64 s = std::max(r.vcn, cuVcn), e = std::min(r.vcn + r.len, cuVcn + cuClusters);
            if (s < e && r.lcn >= 0)
                allocated += e - s;
        }
        QByteArray data;
        if (allocated >= cuClusters) {
            data.resize(int(cuBytes));
            readRuns(a.runs, off, data.data(), cuBytes);
        } else if (allocated == 0) {
            data = QByteArray(int(cuBytes), '\0');
        } else {
            QByteArray raw(int(allocated * m_clusterSize), '\0');
            readRuns(a.runs, off, raw.data(), raw.size());
            data = Lznt1::decompress(raw, cuBytes);
            if (data.size() < cuBytes)
                data.append(QByteArray(int(cuBytes - data.size()), '\0'));
        }
        const qint64 n = std::min(cuBytes, total - off);
        if (out.write(data.constData(), n) != n)
            throw BackendError(QStringLiteral("Write error on %1: %2").arg(localDest, out.errorString()));
        if (progress && !progress(shown, off + n, total))
            cancel();
    }
}
