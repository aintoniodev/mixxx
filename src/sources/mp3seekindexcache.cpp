#include "sources/mp3seekindexcache.h"

#include <QCryptographicHash>
#include <QDataStream>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QMutex>
#include <QMutexLocker>
#include <QSaveFile>
#include <QtConcurrentRun>
#include <QtEndian>
#include <algorithm>
#include <utility>

#ifdef Q_OS_UNIX
#include <sys/stat.h>
#endif

#include "util/logger.h"
#include "util/versionstore.h"

namespace mixxx {

namespace {

const Logger kLogger("Mp3SeekIndexCache");

constexpr quint32 kMagic = 0x4d334958; // "M3IX"
// Must be incremented if either the file format or the result of scanning
// an MP3 file changes.
constexpr quint32 kFormatVersion = 1;
constexpr auto kDataStreamVersion = QDataStream::Qt_5_12;

constexpr auto kHashAlgorithm = QCryptographicHash::Sha1;
constexpr int kHashSize = 20;

constexpr qint64 kDigestBlockSize = 16 * 1024;

// File systems like FAT store the modification time with a resolution of
// 2 seconds. A file that has just been modified could be modified once more
// without a visible difference.
constexpr qint64 kMinFileAgeMillis = 10 * 1000;

constexpr qint64 kNanosPerMilli = 1000 * 1000;

struct Config {
    QString directory;
    qint64 minFileSize = 0;
    qint64 maxCacheSize = 0;
};

QMutex s_configMutex;
Config s_config;

Config currentConfig() {
    const QMutexLocker locker(&s_configMutex);
    return s_config;
}

QString indexFilePath(const QString& directory, const QString& filePath) {
    return QDir(directory).filePath(QString::fromLatin1(
            QCryptographicHash::hash(filePath.toUtf8(), kHashAlgorithm).toHex()));
}

/// The decoder accesses the file without any further checks
bool isValid(const Mp3SeekIndex& index, qint64 fileSize) {
    if (index.channelCount < 1 || index.channelCount > 2 ||
            index.sampleRate <= 0 || index.bitrate < 0 ||
            index.firstFrameOffset < 0 || index.frames.empty()) {
        return false;
    }
    const std::size_t framesInFile =
            index.frames.size() - (index.lastFrameIsLeftover ? 1 : 0);
    if (framesInFile == 0) {
        return false;
    }
    qint64 offset = index.firstFrameOffset;
    for (std::size_t i = 0; i < index.frames.size(); ++i) {
        const quint32 byteDistance = Mp3SeekIndex::byteDistance(index.frames[i]);
        const bool expectDistance = i > 0 && i < framesInFile;
        if ((byteDistance > 0) != expectDistance ||
                Mp3SeekIndex::sampleFrames(index.frames[i]) == 0) {
            return false;
        }
        offset += byteDistance;
    }
    return offset < fileSize;
}

void limitCacheSize(const QString& directory, qint64 maxCacheSize) {
    // Newest first
    const QFileInfoList files = QDir(directory).entryInfoList(QDir::Files, QDir::Time);
    qint64 size = 0;
    for (const QFileInfo& file : files) {
        size += file.size();
        if (size > maxCacheSize) {
            QFile::remove(file.filePath());
        }
    }
}

void writeIndexFile(const QString& filePath, const QByteArray& data, qint64 maxCacheSize) {
    const QString directory = QFileInfo(filePath).path();
    if (!QDir().mkpath(directory)) {
        kLogger.info() << "Failed to create directory" << directory;
        return;
    }
    // Replaces the file atomically and removes the temporary file on failure
    QSaveFile file(filePath);
    if (!file.open(QIODevice::WriteOnly) || file.write(data) != data.size() ||
            !file.commit()) {
        kLogger.info() << "Failed to write" << filePath << file.errorString();
        return;
    }
    limitCacheSize(directory, maxCacheSize);
}

} // anonymous namespace

// static
void Mp3SeekIndexCache::configure(const QString& directory,
        qint64 minFileSize,
        qint64 maxCacheSize) {
    const QMutexLocker locker(&s_configMutex);
    s_config = Config{directory, minFileSize, maxCacheSize};
}

// static
void Mp3SeekIndexCache::remove(const QStringList& filePaths) {
    const QString directory = currentConfig().directory;
    if (directory.isEmpty()) {
        return;
    }
    const auto future = QtConcurrent::run([directory, filePaths] {
        if (!QDir(directory).exists()) {
            return;
        }
        for (const QString& filePath : filePaths) {
            QFile::remove(indexFilePath(directory, filePath));
        }
    });
}

// static
Mp3SeekIndexCache::FileStatus Mp3SeekIndexCache::readFileStatus(const QFile& file) {
    FileStatus status;
#ifdef Q_OS_UNIX
    // Use the open file, because its path might already refer to another file
    struct stat st;
    if (fstat(file.handle(), &st) != 0) {
        return status;
    }
#ifdef Q_OS_DARWIN
    const auto& modified = st.st_mtimespec;
    const auto& changed = st.st_ctimespec;
#else
    const auto& modified = st.st_mtim;
    const auto& changed = st.st_ctim;
#endif
    constexpr qint64 kNanosPerSecond = 1000 * kNanosPerMilli;
    status.modified = modified.tv_sec * kNanosPerSecond + modified.tv_nsec;
    status.changed = changed.tv_sec * kNanosPerSecond + changed.tv_nsec;
    status.size = st.st_size;
#else
    const QDateTime modified = file.fileTime(QFileDevice::FileModificationTime);
    const QDateTime changed = file.fileTime(QFileDevice::FileMetadataChangeTime);
    if (!modified.isValid()) {
        return status;
    }
    status.modified = modified.toMSecsSinceEpoch() * kNanosPerMilli;
    status.changed = changed.isValid() ? changed.toMSecsSinceEpoch() * kNanosPerMilli
                                       : status.modified;
    status.size = file.size();
#endif
    return status;
}

Mp3SeekIndexCache::Mp3SeekIndexCache(const QFile& file,
        const unsigned char* pFileData,
        const QString& decoderVersion)
        : m_file(file),
          m_pFileData(pFileData),
          m_version(VersionStore::version() + QChar('|') + decoderVersion),
          m_fileStatus(readFileStatus(file)),
          m_maxCacheSize(0) {
    const Config config = currentConfig();
    const qint64 fileAgeMillis = QDateTime::currentMSecsSinceEpoch() -
            m_fileStatus.modified / kNanosPerMilli;
    if (config.directory.isEmpty() || !m_pFileData || m_fileStatus.size <= 0 ||
            m_fileStatus.size < config.minFileSize ||
            fileAgeMillis < kMinFileAgeMillis) {
        return;
    }
    m_filePath = QFileInfo(file.fileName()).absoluteFilePath();
    m_indexFilePath = indexFilePath(config.directory, m_filePath);
    m_maxCacheSize = config.maxCacheSize;
}

// static
QByteArray Mp3SeekIndexCache::contentDigest(const unsigned char* pFileData,
        qint64 fileSize,
        qint64 firstFrameOffset,
        bool includeEnd) {
    QCryptographicHash hash(kHashAlgorithm);
    const auto addBlock = [&](qint64 offset) {
        hash.addData(QByteArray::fromRawData(
                reinterpret_cast<const char*>(pFileData + offset),
                static_cast<int>(std::min(kDigestBlockSize, fileSize - offset))));
    };
    // Tags at the front and the first frames, that are needed anyway
    // for starting to decode
    addBlock(0);
    addBlock(firstFrameOffset);
    if (includeEnd) {
        addBlock(std::max(qint64(0), fileSize - kDigestBlockSize));
    }
    return hash.result();
}

QByteArray Mp3SeekIndexCache::contentDigest(qint64 firstFrameOffset) const {
    // Every modification updates the time of the last status change and
    // applications cannot restore it. File systems that do not store it report
    // the modification time instead. Only then the end of the file is needed
    // for detecting that frames have been moved behind an unmodified start.
    const bool includeEnd = m_fileStatus.changed == m_fileStatus.modified;
    return contentDigest(m_pFileData, m_fileStatus.size, firstFrameOffset, includeEnd);
}

std::optional<Mp3SeekIndex> Mp3SeekIndexCache::load() const {
    if (m_indexFilePath.isEmpty()) {
        return std::nullopt;
    }
    QFile file(m_indexFilePath);
    if (!file.open(QIODevice::ReadOnly) || file.size() > m_maxCacheSize) {
        return std::nullopt;
    }
    const QByteArray data = file.readAll();
    const auto payloadSize = data.size() - kHashSize;
    if (payloadSize <= 0) {
        return std::nullopt;
    }
    const QByteArray payload = QByteArray::fromRawData(data.constData(), payloadSize);
    if (QCryptographicHash::hash(payload, kHashAlgorithm) != data.right(kHashSize)) {
        kLogger.info() << "Ignoring corrupt file" << m_indexFilePath;
        return std::nullopt;
    }

    QDataStream stream(payload);
    stream.setVersion(kDataStreamVersion);
    quint32 magic = 0;
    quint32 formatVersion = 0;
    stream >> magic >> formatVersion;
    if (magic != kMagic || formatVersion != kFormatVersion) {
        return std::nullopt;
    }
    QString version;
    QString filePath;
    FileStatus fileStatus;
    QByteArray digest;
    Mp3SeekIndex index;
    QByteArray frames;
    stream >> version >> filePath >> fileStatus.size >> fileStatus.modified >>
            fileStatus.changed >> digest >> index.channelCount >>
            index.sampleRate >> index.bitrate >> index.lastFrameIsLeftover >>
            index.firstFrameOffset >> frames;
    if (stream.status() != QDataStream::Ok || version != m_version ||
            filePath != m_filePath || !(fileStatus == m_fileStatus) ||
            frames.size() % sizeof(quint32) != 0) {
        return std::nullopt;
    }
    index.frames.resize(frames.size() / sizeof(quint32));
    qFromLittleEndian<quint32>(frames.constData(), index.frames.size(), index.frames.data());
    if (!isValid(index, m_fileStatus.size) ||
            digest != contentDigest(index.firstFrameOffset)) {
        return std::nullopt;
    }
    return index;
}

void Mp3SeekIndexCache::save(Mp3SeekIndex index) const {
    if (m_indexFilePath.isEmpty() || !isValid(index, m_fileStatus.size)) {
        return;
    }
    const QByteArray digest = contentDigest(index.firstFrameOffset);
    if (!(readFileStatus(m_file) == m_fileStatus)) {
        // Modified while scanning
        return;
    }
    const auto future = QtConcurrent::run([index = std::move(index),
                                                  digest,
                                                  version = m_version,
                                                  filePath = m_filePath,
                                                  fileStatus = m_fileStatus,
                                                  indexFilePath = m_indexFilePath,
                                                  maxCacheSize = m_maxCacheSize] {
        QByteArray frames(static_cast<int>(index.frames.size() * sizeof(quint32)),
                Qt::Uninitialized);
        qToLittleEndian<quint32>(index.frames.data(), index.frames.size(), frames.data());
        QByteArray data;
        QDataStream stream(&data, QIODevice::WriteOnly);
        stream.setVersion(kDataStreamVersion);
        stream << kMagic << kFormatVersion << version << filePath << fileStatus.size
               << fileStatus.modified << fileStatus.changed << digest
               << index.channelCount << index.sampleRate << index.bitrate
               << index.lastFrameIsLeftover << index.firstFrameOffset << frames;
        data.append(QCryptographicHash::hash(data, kHashAlgorithm));
        if (data.size() <= maxCacheSize) {
            writeIndexFile(indexFilePath, data, maxCacheSize);
        }
    });
}

} // namespace mixxx
