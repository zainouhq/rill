#include "Patch.h"
#include <QDataStream>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <algorithm>
#include <bit>
#include <fcntl.h>
#include <memory>
#include <sys/stat.h>
#include <unistd.h>
#include <zstd.h>
#ifdef Q_OS_DARWIN
#include <copyfile.h>
#include <sys/mman.h>
#include <sys/xattr.h>
#endif

// The file is a QDataStream: Magic, the number of entries, then for each its path, kind and
//   Link: where it points
//   Same: its permissions, the old version has the rest
//   New:  its permissions, size and a zstd frame, whose dictionary is the old file at that path if there is one
// Folders come before what is in them. A single file is one entry with the path ".".
namespace {
constexpr quint32 Magic = 0x52494c31;   // RIL1
enum Kind : quint8 { Folder, Link, Same, New };

// A failed step ends the work with what it says.
struct Error { QString text; };
[[noreturn]] void stop(const QString& what, const QString& path) { throw Error{what + ' ' + path}; }

mode_t modeOf(const QString& path) {
    struct stat s;
    if (lstat(QFile::encodeName(path).constData(), &s) != 0) stop(QStringLiteral("cannot read"), path);
    return s.st_mode;
}

// The content without reading it into memory: the browser engine alone has 500 MB.
class Mapped {
public:
    explicit Mapped(const QString& path) : m_file(path) {
        if (!m_file.open(QIODevice::ReadOnly) || (m_file.size() > 0 && !(m_data = m_file.map(0, m_file.size()))))
            stop(QStringLiteral("cannot read"), path);
    }
    // A new file of this size. Its space is reserved first, because a full disk would crash a mapped write.
    Mapped(const QString& path, qint64 size) : m_file(path) {
        if (size < 0 || !m_file.open(QIODevice::ReadWrite | QIODevice::NewOnly)) stop(QStringLiteral("cannot write"), path);
        if (size == 0) return;
#ifdef Q_OS_DARWIN
        fstore_t space{F_ALLOCATEALL, F_PEOFPOSMODE, 0, size, 0};
        const bool reserved = fcntl(m_file.handle(), F_PREALLOCATE, &space) == 0 && m_file.resize(size);
#else
        const bool reserved = posix_fallocate(m_file.handle(), 0, size) == 0;
#endif
        if (!reserved) stop(QStringLiteral("not enough space for"), path);
        if (!(m_data = m_file.map(0, size))) stop(QStringLiteral("cannot write"), path);
    }
    uchar* data() { return m_data; }
    size_t size() const { return size_t(m_file.size()); }
    bool sync() {
#ifdef Q_OS_DARWIN
        // macOS kills a signed program at pages that were written through a mapping, until it reads them from the disk.
        if (m_data && msync(m_data, size(), MS_SYNC | MS_INVALIDATE) != 0) return false;
#endif
        return (m_data == nullptr || m_file.unmap(m_data)) && fsync(m_file.handle()) == 0;
    }
private:
    QFile m_file;
    uchar* m_data = nullptr;
};

bool isPlainFile(const QString& path) {
    struct stat s;
    return lstat(QFile::encodeName(path).constData(), &s) == 0 && S_ISREG(s.st_mode);
}

QByteArray compress(const QString& from, const QString& to) {
    Mapped content(to);
    std::unique_ptr<Mapped> old;
    if (isPlainFile(from)) old = std::make_unique<Mapped>(from);
    const std::unique_ptr<ZSTD_CCtx, decltype(&ZSTD_freeCCtx)> zstd(ZSTD_createCCtx(), ZSTD_freeCCtx);
    const size_t reach = content.size() + (old ? old->size() : 0);
    // Matches may lie as far back as the start of the old file.
    ZSTD_CCtx_setParameter(zstd.get(), ZSTD_c_compressionLevel, 12);
    ZSTD_CCtx_setParameter(zstd.get(), ZSTD_c_windowLog, std::clamp(int(std::bit_width(reach)), 20, 31));
    ZSTD_CCtx_setParameter(zstd.get(), ZSTD_c_enableLongDistanceMatching, 1);
    ZSTD_CCtx_setParameter(zstd.get(), ZSTD_c_checksumFlag, 1);
    if (old) ZSTD_CCtx_refPrefix(zstd.get(), old->data(), old->size());
    QByteArray frame(qsizetype(ZSTD_compressBound(content.size())), Qt::Uninitialized);
    const size_t size = ZSTD_compress2(zstd.get(), frame.data(), size_t(frame.size()), content.data(), content.size());
    if (ZSTD_isError(size)) stop(QString::fromLatin1(ZSTD_getErrorName(size)), to);
    frame.truncate(qsizetype(size));
    return frame;
}

void decompress(const QString& from, const QByteArray& frame, qint64 size, const QString& to) {
    Mapped content(to, size);
    std::unique_ptr<Mapped> old;
    if (isPlainFile(from)) old = std::make_unique<Mapped>(from);
    const std::unique_ptr<ZSTD_DCtx, decltype(&ZSTD_freeDCtx)> zstd(ZSTD_createDCtx(), ZSTD_freeDCtx);
    if (old) ZSTD_DCtx_refPrefix(zstd.get(), old->data(), old->size());
    const size_t done = ZSTD_decompressDCtx(zstd.get(), content.data(), content.size(), frame.constData(), size_t(frame.size()));
    if (ZSTD_isError(done) || done != content.size()) stop(QStringLiteral("the patch does not fit"), to);
    if (!content.sync()) stop(QStringLiteral("cannot write"), to);
}

bool sameContent(const QString& a, const QString& b) {
    if (!isPlainFile(a) || QFileInfo(a).size() != QFileInfo(b).size()) return false;
    Mapped x(a), y(b);
    return x.size() == 0 || std::equal(x.data(), x.data() + x.size(), y.data());
}

void copy(const QString& from, const QString& to) {
#ifdef Q_OS_DARWIN
    // Shares the blocks on APFS. The attributes would include the quarantine of the original download.
    const bool copied = copyfile(QFile::encodeName(from).constData(), QFile::encodeName(to).constData(), nullptr,
                                 COPYFILE_CLONE) == 0;
    if (copied) removexattr(QFile::encodeName(to).constData(), "com.apple.quarantine", 0);
#else
    const bool copied = QFile::copy(from, to);
#endif
    if (!copied) stop(QStringLiteral("cannot copy"), from);
}

QString at(const QString& root, const QString& path) { return path == u"." ? root : root + '/' + path; }

QStringList entriesOf(const QString& folder) {
    const QString root = QFileInfo(folder).absoluteFilePath();
    QStringList paths{QStringLiteral(".")};
    if (S_ISDIR(modeOf(root))) {
        // Without FollowSymlinks. Sorted, a folder comes before what is in it.
        QDirIterator it(root, QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
        while (it.hasNext()) paths << QDir(root).relativeFilePath(it.next());
        std::sort(paths.begin() + 1, paths.end());
    }
    return paths;
}
}

QString makePatch(const QString& from, const QString& to, const QString& patch) {
    try {
        QFile file(patch);
        if (!file.open(QIODevice::WriteOnly)) stop(QStringLiteral("cannot write"), patch);
        QDataStream out(&file);
        out.setVersion(QDataStream::Qt_6_0);
        const QStringList paths = entriesOf(to);
        out << Magic << quint32(paths.size());
        for (const QString& path : paths) {
            const QString old = at(from, path), current = at(to, path);
            const mode_t mode = modeOf(current);
            const quint16 permissions = mode & 0777;
            if (S_ISDIR(mode)) out << path << quint8(Folder);
            else if (S_ISLNK(mode)) out << path << quint8(Link) << QFileInfo(current).readSymLink();
            else if (!S_ISREG(mode)) stop(QStringLiteral("not a file:"), current);
            else if (sameContent(old, current)) out << path << quint8(Same) << permissions;
            else out << path << quint8(New) << permissions << qint64(QFileInfo(current).size()) << compress(old, current);
        }
        if (out.status() != QDataStream::Ok || !file.flush()) stop(QStringLiteral("cannot write"), patch);
        return {};
    } catch (const Error& e) {
        QFile::remove(patch);
        return e.text;
    }
}

QString applyPatch(const QString& from, const QString& patch, const QString& to, const std::atomic<bool>* cancelled) {
    try {
        QFile file(patch);
        if (!file.open(QIODevice::ReadOnly)) stop(QStringLiteral("cannot read"), patch);
        QDataStream in(&file);
        in.setVersion(QDataStream::Qt_6_0);
        quint32 magic = 0, count = 0;
        in >> magic >> count;
        if (in.status() != QDataStream::Ok || magic != Magic) stop(QStringLiteral("not a patch:"), patch);
        QList<std::pair<QString, QString>> links;
        for (quint32 i = 0; i < count; ++i) {
            if (cancelled && *cancelled) stop(QStringLiteral("cancelled"), to);
            QString path;
            quint8 kind = 0;
            in >> path >> kind;
            if (in.status() != QDataStream::Ok || path.isEmpty() || path != QDir::cleanPath(path) || path.startsWith('/')
                || path == u".." || path.startsWith(QLatin1String("../")))
                stop(QStringLiteral("the patch is damaged at"), path);
            const QString old = at(from, path), current = at(to, path);
            if (kind == Folder) {
                if (!QDir().mkdir(current)) stop(QStringLiteral("cannot create"), current);
                continue;      // everyone may enter Rill's folders, which mkdir allows
            }
            if (kind == Link) {
                QString target;
                in >> target;
                links.append({target, current});    // last, so that nothing is written through one
                continue;
            }
            quint16 permissions = 0;
            in >> permissions;
            if (kind == Same) {
                if (!isPlainFile(old)) stop(QStringLiteral("the old version lacks"), path);
                copy(old, current);
            } else if (kind == New) {
                qint64 size = 0;
                QByteArray frame;
                in >> size >> frame;
                if (in.status() != QDataStream::Ok) stop(QStringLiteral("the patch is damaged at"), path);
                decompress(old, frame, size, current);
            } else {
                stop(QStringLiteral("the patch is damaged at"), path);
            }
            if (chmod(QFile::encodeName(current).constData(), permissions & 0777) != 0) stop(QStringLiteral("cannot write"), current);
        }
        for (const auto& [target, link] : std::as_const(links))
            if (symlink(QFile::encodeName(target).constData(), QFile::encodeName(link).constData()) != 0)
                stop(QStringLiteral("cannot create"), link);
        if (in.status() != QDataStream::Ok || !in.atEnd()) stop(QStringLiteral("the patch is damaged:"), patch);
        return {};
    } catch (const Error& e) {
        return e.text;
    }
}
