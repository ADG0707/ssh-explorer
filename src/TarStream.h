#pragma once

#include <QFile>
#include <QString>

#include <functional>
#include <memory>

// Minimal streaming tar (ustar + pax/GNU long names) used to move whole folders
// over one SSH channel instead of thousands of SFTP round trips.
namespace Tar {

// Called with each block of archive data; throw to abort.
using Sink = std::function<void(const char *data, qint64 len)>;
// Progress: current file, bytes of file data done so far. Return false to cancel.
using Progress = std::function<bool(const QString &file, qint64 done)>;

// Total size of regular files under a local folder (for progress bars).
qint64 treeSize(const QString &localRoot);

// Streams the contents of localRoot (not the folder itself) as a tar archive.
void writeTree(const QString &localRoot, const Sink &sink, const Progress &progress);

// Incremental extractor: feed it archive bytes as they arrive.
// Entries are created inside destRoot; anything that tries to escape it is skipped.
class Extractor {
public:
    explicit Extractor(const QString &destRoot);
    ~Extractor();

    void feed(const char *data, qint64 len);
    void finish(); // throws if the archive was cut off

    qint64 bytesWritten() const { return m_written; }
    QString currentFile() const { return m_current; }
    bool sawEnd() const { return m_zeroBlocks >= 1; }

private:
    void handleHeader();
    void beginEntry();
    void endEntry();
    QString safePath(const QString &name) const;

    QString m_root;
    QString m_rootCanonical;
    QByteArray m_header;         // collects a 512-byte header
    QByteArray m_meta;           // collects pax / GNU long-name payloads
    char m_type = 0;
    qint64 m_remaining = 0;      // data bytes left in the current entry
    qint64 m_padding = 0;        // padding bytes after the entry
    int m_mode = 0644;
    qint64 m_mtime = 0;
    QString m_name, m_link;
    QString m_paxPath, m_paxLink; // overrides for the next entry
    qint64 m_paxSize = -1;
    std::unique_ptr<QFile> m_file;
    qint64 m_written = 0;
    QString m_current;
    int m_zeroBlocks = 0;
    bool m_skip = false;
};

} // namespace Tar
