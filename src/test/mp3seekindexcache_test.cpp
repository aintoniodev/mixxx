#ifdef __MAD__

#include "sources/mp3seekindexcache.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QThreadPool>
#include <QUrl>
#include <QtEndian>
#include <functional>
#include <random>
#include <thread>

#include "sources/soundsourcemp3.h"
#include "test/mixxxtest.h"
#include "util/samplebuffer.h"
#include "util/versionstore.h"

namespace mixxx {

namespace {

constexpr int kHashSize = 20;

QByteArray readFile(const QString& filePath) {
    QFile file(filePath);
    EXPECT_TRUE(file.open(QIODevice::ReadOnly)) << qPrintable(filePath);
    return file.readAll();
}

void overwriteFile(const QString& filePath, const QByteArray& data) {
    QFile file(filePath);
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
    ASSERT_EQ(data.size(), file.write(data));
}

void setModified(const QString& filePath, const QDateTime& modified) {
    QFile file(filePath);
    ASSERT_TRUE(file.open(QIODevice::ReadWrite));
    ASSERT_TRUE(file.setFileTime(modified, QFileDevice::FileModificationTime));
}

QByteArray id3v2Tag(int size, char content = 0) {
    QByteArray tag("ID3\x04\x00\x00", 6);
    for (int shift = 21; shift >= 0; shift -= 7) {
        tag.append(static_cast<char>((size >> shift) & 0x7f));
    }
    return tag + QByteArray(size, content);
}

QByteArray randomBytes(int size, quint32 seed) {
    std::mt19937 random(seed);
    QByteArray data(size, 0);
    for (char& byte : data) {
        byte = static_cast<char>(random());
    }
    return data;
}

/// A silent MPEG-1 Layer III frame with 128 kbps
QByteArray silentFrame(int sampleRate, bool stereo) {
    const int sampleRateBits = sampleRate == 44100 ? 0 : (sampleRate == 48000 ? 1 : 2);
    QByteArray frame(144 * 128000 / sampleRate, 0);
    frame[0] = static_cast<char>(0xff);
    frame[1] = static_cast<char>(0xfb);
    frame[2] = static_cast<char>(0x90 | (sampleRateBits << 2));
    frame[3] = static_cast<char>(stereo ? 0x00 : 0xc0);
    return frame;
}

/// Everything that is observable after opening a file
struct Decoded {
    bool opened = false;
    int channelCount = 0;
    int sampleRate = 0;
    int bitrate = 0;
    SINT frameLength = 0;
    SINT readableFrames = 0;
    QByteArray digest;

    bool operator==(const Decoded& other) const {
        return opened == other.opened && channelCount == other.channelCount &&
                sampleRate == other.sampleRate && bitrate == other.bitrate &&
                frameLength == other.frameLength &&
                readableFrames == other.readableFrames && digest == other.digest;
    }
};

void PrintTo(const Decoded& decoded, std::ostream* pStream) {
    *pStream << "opened=" << decoded.opened << " channels=" << decoded.channelCount
             << " rate=" << decoded.sampleRate << " kbps=" << decoded.bitrate
             << " length=" << decoded.frameLength << " readable=" << decoded.readableFrames
             << " digest=" << decoded.digest.toHex().constData();
}

SoundSourcePointer openSource(const QString& filePath) {
    auto pSource = SoundSourceProviderMp3().newSoundSource(QUrl::fromLocalFile(filePath));
    if (pSource->open(SoundSource::OpenMode::Strict) != SoundSource::OpenResult::Succeeded) {
        return nullptr;
    }
    return pSource;
}

Decoded decodeSource(SoundSource* pSource) {
    Decoded decoded;
    if (!pSource) {
        return decoded;
    }
    decoded.opened = true;
    decoded.channelCount = pSource->getSignalInfo().getChannelCount();
    decoded.sampleRate = pSource->getSignalInfo().getSampleRate();
    decoded.bitrate = pSource->getBitrate().value();
    decoded.frameLength = pSource->frameLength();

    constexpr SINT kReadLength = 4096;
    SampleBuffer buffer(kReadLength * decoded.channelCount);
    QCryptographicHash hash(QCryptographicHash::Sha1);
    const auto read = [&](SINT start, SINT length) {
        const auto range = IndexRange::forward(
                start, std::min(length, decoded.frameLength - start));
        const auto readable = pSource->readSampleFrames(
                WritableSampleFrames(range, SampleBuffer::WritableSlice(buffer)));
        decoded.readableFrames += readable.frameLength();
        const SINT position = readable.frameIndexRange().start();
        hash.addData(QByteArray(reinterpret_cast<const char*>(&position), sizeof(position)));
        hash.addData(QByteArray(reinterpret_cast<const char*>(readable.readableData()),
                static_cast<int>(readable.readableLength() * sizeof(CSAMPLE))));
    };
    for (SINT start = 0; start < decoded.frameLength; start += kReadLength) {
        read(start, kReadLength);
    }
    std::mt19937 random(42);
    for (int i = 0; i < 100; ++i) {
        read(random() % decoded.frameLength, 1 + random() % kReadLength);
    }
    // Around the last MP3 frame, forward and backward
    for (const SINT distance : {5000, 1153, 1152, 1151, 1, 2305}) {
        if (distance <= decoded.frameLength) {
            read(decoded.frameLength - distance, kReadLength);
        }
    }
    read(0, 1);
    decoded.digest = hash.result();
    return decoded;
}

Decoded decodeFile(const QString& filePath) {
    return decodeSource(openSource(filePath).get());
}

} // anonymous namespace

class Mp3SeekIndexCacheTest : public MixxxTest {
  protected:
    void SetUp() override {
        m_cacheDir = getTestDataDir().filePath("cache");
        m_filePath = getTestDataDir().filePath("test.mp3");
        m_modified = QDateTime::currentDateTime().addSecs(-3600);
        enableCache();
    }

    void TearDown() override {
        waitForWrites();
        Mp3SeekIndexCache::configure(QString());
    }

    void enableCache(qint64 maxCacheSize = Mp3SeekIndexCache::kDefaultMaxCacheSize) {
        Mp3SeekIndexCache::configure(m_cacheDir, 0, maxCacheSize);
    }

    static void waitForWrites() {
        QThreadPool::globalInstance()->waitForDone();
    }

    /// The MP3 data of one of the test files without any tags
    QByteArray audioData(const QString& fileName) const {
        QByteArray data = readFile(getTestDir().filePath("id3-test-data/" + fileName));
        if (data.startsWith("ID3")) {
            int size = 0;
            for (int i = 6; i < 10; ++i) {
                size = (size << 7) | data[i];
            }
            data.remove(0, 10 + size);
        }
        if (data.size() > 128 && data.mid(data.size() - 128, 3) == "TAG") {
            data.chop(128);
        }
        return data;
    }

    void writeMp3(const QByteArray& data) const {
        overwriteFile(m_filePath, data);
        setModified(m_filePath, m_modified);
    }

    Decoded decodeWithoutCache() {
        Mp3SeekIndexCache::configure(QString());
        const Decoded decoded = decodeFile(m_filePath);
        enableCache();
        return decoded;
    }

    std::optional<Mp3SeekIndex> loadIndex() const {
        QFile file(m_filePath);
        EXPECT_TRUE(file.open(QIODevice::ReadOnly));
        const unsigned char* pData = file.map(0, file.size());
        return Mp3SeekIndexCache(file, pData, SoundSourceProviderMp3().getVersionString()).load();
    }

    QStringList indexFiles() const {
        QStringList filePaths;
        const auto files = QDir(m_cacheDir).entryInfoList(QDir::Files | QDir::Hidden);
        for (const auto& file : files) {
            filePaths.append(file.filePath());
        }
        return filePaths;
    }

    /// Changes the contents of an index file and fixes its checksum
    void patchIndexFile(const std::function<void(QByteArray*)>& patch) const {
        const QStringList filePaths = indexFiles();
        ASSERT_EQ(1, filePaths.size());
        QByteArray data = readFile(filePaths.first());
        data.chop(kHashSize);
        patch(&data);
        data.append(QCryptographicHash::hash(data, QCryptographicHash::Sha1));
        overwriteFile(filePaths.first(), data);
    }

    /// Opens the file without a cache, for writing the cache and with the cache
    void expectSameWithIndex() {
        const Decoded expected = decodeWithoutCache();
        ASSERT_TRUE(expected.opened);
        EXPECT_FALSE(loadIndex());
        EXPECT_EQ(expected, decodeFile(m_filePath));
        waitForWrites();
        ASSERT_TRUE(loadIndex());
        EXPECT_EQ(expected, decodeFile(m_filePath));
    }

    /// The existing index must be rejected and replaced
    void expectRescan() {
        EXPECT_FALSE(loadIndex());
        const Decoded expected = decodeWithoutCache();
        EXPECT_EQ(expected, decodeFile(m_filePath));
        waitForWrites();
        EXPECT_TRUE(loadIndex());
        EXPECT_EQ(expected, decodeFile(m_filePath));
    }

    void writeMp3WithIndex() {
        writeMp3(id3v2Tag(2000) + audioData("cover-test-vbr.mp3").repeated(3));
        decodeFile(m_filePath);
        waitForWrites();
        ASSERT_TRUE(loadIndex());
    }

    QString m_cacheDir;
    QString m_filePath;
    QDateTime m_modified;
};

TEST_F(Mp3SeekIndexCacheTest, constantBitrate) {
    writeMp3(audioData("cover-test-png.mp3").repeated(3));
    EXPECT_GT(decodeWithoutCache().readableFrames, 0);
    expectSameWithIndex();
}

TEST_F(Mp3SeekIndexCacheTest, variableBitrate) {
    writeMp3(audioData("cover-test-vbr.mp3").repeated(3));
    EXPECT_GT(decodeWithoutCache().readableFrames, 0);
    expectSameWithIndex();
}

TEST_F(Mp3SeekIndexCacheTest, tagsAndPadding) {
    const QByteArray audio = audioData("cover-test-vbr.mp3");
    const QByteArray id3v1 = "TAG" + QByteArray(125, ' ');
    writeMp3(id3v2Tag(100000) + audio + id3v1);
    expectSameWithIndex();
    writeMp3(id3v2Tag(10) + audio + QByteArray(5000, 0));
    expectSameWithIndex();
}

TEST_F(Mp3SeekIndexCacheTest, stereoAndMixedChannels) {
    // The decoder refuses to read frames with a different number of channels
    writeMp3(silentFrame(44100, true).repeated(100));
    expectSameWithIndex();
    writeMp3(audioData("cover-test-png.mp3") + silentFrame(44100, true).repeated(100));
    expectSameWithIndex();
}

TEST_F(Mp3SeekIndexCacheTest, mixedSampleRates) {
    const QByteArray audio = audioData("cover-test-png.mp3");
    writeMp3(audio + silentFrame(48000, false).repeated(20) + audio +
            silentFrame(32000, false).repeated(20));
    expectSameWithIndex();
}

TEST_F(Mp3SeekIndexCacheTest, junkBetweenFrames) {
    const QByteArray audio = audioData("cover-test-png.mp3");
    writeMp3(audio + randomBytes(3000, 1) + audio + id3v2Tag(70000, 'x') + audio +
            QByteArray(10000, 0) + audio + randomBytes(700, 2));
    expectSameWithIndex();
}

TEST_F(Mp3SeekIndexCacheTest, truncated) {
    const QByteArray audio = audioData("cover-test-vbr.mp3").repeated(2);
    for (const int missing : {1, 7, 8, 9, 100, 417, 1000}) {
        SCOPED_TRACE(missing);
        writeMp3(audio.left(audio.size() - missing));
        expectSameWithIndex();
    }
}

TEST_F(Mp3SeekIndexCacheTest, corrupt) {
    for (quint32 seed = 0; seed < 10; ++seed) {
        SCOPED_TRACE(seed);
        QByteArray audio = audioData(seed % 2 ? "cover-test-vbr.mp3" : "cover-test-png.mp3")
                                   .repeated(2);
        std::mt19937 random(seed);
        for (int i = 0; i < 50; ++i) {
            const int size = 1 + random() % 200;
            const int position = random() % (audio.size() - size);
            audio.replace(position, size, randomBytes(size, random()));
        }
        writeMp3(audio);
        expectSameWithIndex();
    }
}

TEST_F(Mp3SeekIndexCacheTest, withoutFrames) {
    for (const QByteArray& data : {QByteArray(),
                 QByteArray(50000, 0),
                 id3v2Tag(50000),
                 silentFrame(44100, true)}) {
        writeMp3(data);
        EXPECT_FALSE(decodeWithoutCache().opened);
        EXPECT_FALSE(decodeFile(m_filePath).opened);
        waitForWrites();
        EXPECT_FALSE(decodeFile(m_filePath).opened);
        EXPECT_TRUE(indexFiles().isEmpty());
    }
}

TEST_F(Mp3SeekIndexCacheTest, modificationTimeChanged) {
    writeMp3WithIndex();
    setModified(m_filePath, m_modified.addMSecs(1));
    expectRescan();
}

TEST_F(Mp3SeekIndexCacheTest, sizeChanged) {
    writeMp3WithIndex();
    writeMp3(readFile(m_filePath) + silentFrame(44100, false));
    expectRescan();
    // A larger tag moves all frames
    writeMp3(id3v2Tag(4000) + audioData("cover-test-vbr.mp3").repeated(3));
    expectRescan();
}

TEST_F(Mp3SeekIndexCacheTest, contentChangedWithSameSizeAndModificationTime) {
    const auto statusBytes = [this] {
        // The time of the last status change follows the modification time
        const QByteArray data = readFile(indexFiles().value(0));
        const QString version = VersionStore::version() + QChar('|') +
                SoundSourceProviderMp3().getVersionString();
        const int offset = 8 + 4 + 2 * version.size() + 4 + 2 * m_filePath.size() + 16;
        return data.mid(offset, 8);
    };
    const QByteArray audio = audioData("cover-test-vbr.mp3").repeated(3);
    const QList<QByteArray> edits{
            // Smaller tag at the front, padding at the end
            QByteArray(id3v2Tag(1000) + audio + QByteArray(1000, 0)),
            // Larger tag, audio cut off
            QByteArray(id3v2Tag(2100) + audio.left(audio.size() - 100)),
            // Same tag, different audio
            QByteArray(id3v2Tag(2000) +
                    audioData("cover-test-png.mp3").repeated(4).left(audio.size())),
    };
    for (const QByteArray& edited : edits) {
        writeMp3WithIndex();
        const QByteArray original = readFile(m_filePath);
        ASSERT_EQ(original.size(), edited.size());
        const QByteArray originalStatus = statusBytes();
        const QByteArray originalIndex = readFile(indexFiles().value(0));
        writeMp3(edited);
        EXPECT_FALSE(loadIndex());

        // Pretend that the file system does not store the time of the last
        // status change. Then only the contents reveal the modification.
        decodeFile(m_filePath);
        waitForWrites();
        const QByteArray editedStatus = statusBytes();
        overwriteFile(indexFiles().value(0), originalIndex);
        patchIndexFile([&](QByteArray* pData) {
            const auto position = pData->indexOf(originalStatus);
            ASSERT_GE(position, 0);
            pData->replace(position, 8, editedStatus);
        });
        expectRescan();
    }
}

TEST_F(Mp3SeekIndexCacheTest, contentDigest) {
    const auto digest = [](const QByteArray& data, bool includeEnd) {
        return Mp3SeekIndexCache::contentDigest(
                reinterpret_cast<const unsigned char*>(data.constData()),
                data.size(),
                20000,
                includeEnd);
    };
    const QByteArray data = randomBytes(100000, 4);
    for (const int position : {0, 16383, 20000, 36383}) {
        QByteArray edited = data;
        edited[position] = static_cast<char>(edited[position] ^ 1);
        EXPECT_NE(digest(data, false), digest(edited, false)) << position;
        EXPECT_NE(digest(data, true), digest(edited, true)) << position;
    }
    // Insertion with an unmodified start and the same size
    const QByteArray inserted =
            QByteArray(data).insert(50000, QByteArray(417, 0)).left(data.size());
    EXPECT_NE(digest(data, true), digest(inserted, true));
    EXPECT_EQ(digest(data, true), digest(data, true));
    // Smaller than a single block
    EXPECT_NE(digest(data.left(20001), true), digest(data.left(20002), true));
}

TEST_F(Mp3SeekIndexCacheTest, differentVersions) {
    writeMp3WithIndex();
    // Format version
    patchIndexFile([](QByteArray* pData) {
        (*pData)[7] = static_cast<char>((*pData)[7] + 1);
    });
    expectRescan();
    // Version of Mixxx or the decoder, a UTF-16 string after its length
    patchIndexFile([](QByteArray* pData) {
        (*pData)[13] = static_cast<char>((*pData)[13] ^ 1);
    });
    expectRescan();
}

TEST_F(Mp3SeekIndexCacheTest, indexOfOtherFile) {
    writeMp3WithIndex();
    const QString indexFilePath = indexFiles().first();
    const QByteArray index = readFile(indexFilePath);
    Mp3SeekIndexCache::remove({m_filePath});
    waitForWrites();
    ASSERT_TRUE(indexFiles().isEmpty());
    const QString otherFilePath = getTestDataDir().filePath("other.mp3");
    ASSERT_TRUE(QFile::rename(m_filePath, otherFilePath));
    m_filePath = otherFilePath;
    decodeFile(m_filePath);
    waitForWrites();
    ASSERT_EQ(1, indexFiles().size());
    overwriteFile(indexFiles().first(), index);
    expectRescan();
}

TEST_F(Mp3SeekIndexCacheTest, damagedIndexFile) {
    writeMp3WithIndex();
    const QString indexFilePath = indexFiles().first();
    const QByteArray index = readFile(indexFilePath);
    QList<QByteArray> damagedFiles{
            QByteArray(),
            QByteArray(1, 'x'),
            QByteArray(kHashSize, 0),
            QByteArray(index.size(), 0),
            randomBytes(index.size(), 3),
            QByteArray(index + QByteArray(1, 0)),
            index.left(kHashSize + 10),
            index.left(index.size() / 2),
            index.left(index.size() - 1),
    };
    for (int position = 0; position < index.size(); position += index.size() / 50) {
        QByteArray damaged = index;
        damaged[position] = static_cast<char>(damaged[position] ^ 0x10);
        damagedFiles.append(damaged);
    }
    for (const QByteArray& damaged : std::as_const(damagedFiles)) {
        overwriteFile(indexFilePath, damaged);
        EXPECT_FALSE(loadIndex());
    }
    expectRescan();
}

TEST_F(Mp3SeekIndexCacheTest, framesOutsideOfFile) {
    // Must be rejected even with a matching checksum
    writeMp3WithIndex();
    patchIndexFile([](QByteArray* pData) {
        qToLittleEndian<quint32>(
                Mp3SeekIndex::packFrame(Mp3SeekIndex::kMaxByteDistance, 1152),
                pData->data() + pData->size() - 40);
    });
    expectRescan();
    patchIndexFile([](QByteArray* pData) {
        qToLittleEndian<quint32>(0, pData->data() + pData->size() - 40);
    });
    expectRescan();
}

TEST_F(Mp3SeekIndexCacheTest, directoryNotWritable) {
    // A file instead of a directory
    overwriteFile(m_cacheDir, "x");
    writeMp3(audioData("cover-test-vbr.mp3"));
    const Decoded expected = decodeWithoutCache();
    for (int i = 0; i < 2; ++i) {
        EXPECT_EQ(expected, decodeFile(m_filePath));
        waitForWrites();
        EXPECT_FALSE(loadIndex());
    }
    EXPECT_EQ(QByteArray("x"), readFile(m_cacheDir));
}

TEST_F(Mp3SeekIndexCacheTest, disabledOrTooSmall) {
    writeMp3(audioData("cover-test-vbr.mp3"));
    decodeWithoutCache();
    Mp3SeekIndexCache::configure(m_cacheDir, QFileInfo(m_filePath).size() + 1);
    decodeFile(m_filePath);
    waitForWrites();
    EXPECT_TRUE(indexFiles().isEmpty());
}

TEST_F(Mp3SeekIndexCacheTest, recentlyModifiedFile) {
    writeMp3(audioData("cover-test-vbr.mp3"));
    setModified(m_filePath, QDateTime::currentDateTime());
    decodeFile(m_filePath);
    waitForWrites();
    EXPECT_TRUE(indexFiles().isEmpty());
}

TEST_F(Mp3SeekIndexCacheTest, modifiedWhileScanning) {
    writeMp3WithIndex();
    const auto index = loadIndex();
    ASSERT_TRUE(index);
    Mp3SeekIndexCache::remove({m_filePath});
    waitForWrites();

    QFile file(m_filePath);
    ASSERT_TRUE(file.open(QIODevice::ReadOnly));
    const Mp3SeekIndexCache cache(file, file.map(0, file.size()), QString());
    setModified(m_filePath, m_modified.addSecs(1));
    cache.save(*index);
    waitForWrites();
    EXPECT_TRUE(indexFiles().isEmpty());
}

#ifndef Q_OS_WIN
TEST_F(Mp3SeekIndexCacheTest, replacedWhileOpen) {
    writeMp3WithIndex();
    const Decoded original = decodeWithoutCache();
    const auto pSource = openSource(m_filePath);
    ASSERT_TRUE(pSource);

    ASSERT_TRUE(QFile::remove(m_filePath));
    writeMp3(audioData("cover-test-png.mp3").repeated(3));
    EXPECT_EQ(original, decodeSource(pSource.get()));
    expectRescan();
    EXPECT_EQ(original, decodeSource(pSource.get()));
}
#endif

TEST_F(Mp3SeekIndexCacheTest, concurrentOpen) {
    writeMp3(audioData("cover-test-vbr.mp3").repeated(3));
    const Decoded expected = decodeWithoutCache();
    constexpr int kThreadCount = 8;
    std::vector<Decoded> results(kThreadCount * 3);
    std::vector<std::thread> threads;
    for (int i = 0; i < kThreadCount; ++i) {
        threads.emplace_back([this, i, &results] {
            for (int j = 0; j < 3; ++j) {
                results[i * 3 + j] = decodeFile(m_filePath);
            }
        });
    }
    for (auto& thread : threads) {
        thread.join();
    }
    for (const auto& result : results) {
        EXPECT_EQ(expected, result);
    }
    waitForWrites();
    EXPECT_TRUE(loadIndex());
    // No temporary files left
    EXPECT_EQ(1, indexFiles().size());
}

TEST_F(Mp3SeekIndexCacheTest, limitedSize) {
    writeMp3WithIndex();
    const QString firstIndexFile = indexFiles().first();
    const qint64 indexSize = QFileInfo(firstIndexFile).size();
    setModified(firstIndexFile, m_modified);

    const QByteArray data = readFile(m_filePath);
    enableCache(indexSize * 5 / 2);
    for (int i = 0; i < 4; ++i) {
        m_filePath = getTestDataDir().filePath(QStringLiteral("%1.mp3").arg(i));
        writeMp3(data);
        decodeFile(m_filePath);
        waitForWrites();
        EXPECT_TRUE(loadIndex());
        EXPECT_EQ(2, indexFiles().size());
    }
    EXPECT_FALSE(indexFiles().contains(firstIndexFile));

    // An index that exceeds the limit on its own
    enableCache(indexSize / 2);
    m_filePath = getTestDataDir().filePath("large.mp3");
    writeMp3(data);
    decodeFile(m_filePath);
    waitForWrites();
    EXPECT_FALSE(loadIndex());
}

TEST_F(Mp3SeekIndexCacheTest, remove) {
    writeMp3WithIndex();
    Mp3SeekIndexCache::remove({getTestDataDir().filePath("other.mp3")});
    waitForWrites();
    EXPECT_TRUE(loadIndex());
    Mp3SeekIndexCache::remove({m_filePath});
    waitForWrites();
    EXPECT_TRUE(indexFiles().isEmpty());
}

} // namespace mixxx

#endif // __MAD__
