#pragma once

#include <QByteArray>
#include <QFile>
#include <QString>
#include <QStringList>
#include <QtGlobal>
#include <optional>
#include <vector>

namespace mixxx {

/// The result of scanning all frame headers of an MP3 file.
struct Mp3SeekIndex {
    /// One MP3 frame, packed into 32 bits: The distance in bytes from the
    /// previous frame and the number of sample frames.
    static constexpr int kSampleFrameBits = 11;
    static constexpr quint32 kMaxSampleFrames = (1u << kSampleFrameBits) - 1;
    static constexpr quint32 kMaxByteDistance = (1u << (32 - kSampleFrameBits)) - 1;

    static quint32 packFrame(quint32 byteDistance, quint32 sampleFrames) {
        return (byteDistance << kSampleFrameBits) | sampleFrames;
    }
    static quint32 byteDistance(quint32 frame) {
        return frame >> kSampleFrameBits;
    }
    static quint32 sampleFrames(quint32 frame) {
        return frame & kMaxSampleFrames;
    }

    qint32 channelCount = 0;
    qint32 sampleRate = 0;
    /// In kbps, 0 if unknown
    qint32 bitrate = 0;
    /// The last frame has been decoded from a padded copy instead of
    /// from the file. Its byte distance is 0.
    bool lastFrameIsLeftover = false;
    /// File offset of the first frame. Its byte distance is 0.
    qint64 firstFrameOffset = 0;
    std::vector<quint32> frames;
};

/// Stores the seek index of large MP3 files on disk, so that only the first
/// open needs to read the whole file.
///
/// The index is only used if everything that was known about the file when it
/// has been scanned still matches. Otherwise the caller must scan the file.
/// An instance belongs to a single opened file and is not thread-safe, but any
/// number of instances may be used at the same time, even for the same file.
class Mp3SeekIndexCache {
  public:
    // Scanning takes about 10 ms per MB on a hard disk. Files below this size,
    // i.e. about 13 minutes with 320 kbps, are not worth an extra file.
    static constexpr qint64 kDefaultMinFileSize = 32 * 1024 * 1024;
    // About 240 hours of audio
    static constexpr qint64 kDefaultMaxCacheSize = 128 * 1024 * 1024;

    /// Sets the directory for all index files. The cache is disabled until
    /// this has been called and if the directory is empty.
    static void configure(const QString& directory,
            qint64 minFileSize = kDefaultMinFileSize,
            qint64 maxCacheSize = kDefaultMaxCacheSize);

    /// Deletes the index files of the given MP3 files in the background.
    static void remove(const QStringList& filePaths);

    /// The file must be open and mapped into memory. The decoder version
    /// ensures that an index is only used with the decoder that created it.
    Mp3SeekIndexCache(const QFile& file,
            const unsigned char* pFileData,
            const QString& decoderVersion);

    std::optional<Mp3SeekIndex> load() const;

    /// Writes the index in the background. Does nothing if the file has
    /// been modified since this instance has been created.
    void save(Mp3SeekIndex index) const;

    /// Detects edits that restore the size and the modification time.
    /// Checking the end of the file requires extra seeks on a hard disk.
    /// Only public for testing.
    static QByteArray contentDigest(const unsigned char* pFileData,
            qint64 fileSize,
            qint64 firstFrameOffset,
            bool includeEnd);

  private:
    struct FileStatus {
        qint64 size = -1;
        // Nanoseconds since epoch
        qint64 modified = 0;
        qint64 changed = 0;

        bool operator==(const FileStatus& other) const {
            return size == other.size && modified == other.modified &&
                    changed == other.changed;
        }
    };
    static FileStatus readFileStatus(const QFile& file);

    QByteArray contentDigest(qint64 firstFrameOffset) const;

    const QFile& m_file;
    const unsigned char* const m_pFileData;
    const QString m_version;
    const FileStatus m_fileStatus;
    QString m_filePath;
    /// Empty if the file must not be cached
    QString m_indexFilePath;
    qint64 m_maxCacheSize;
};

} // namespace mixxx
