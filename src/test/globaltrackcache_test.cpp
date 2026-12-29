#include "track/globaltrackcache.h"

#include <QTemporaryDir>
#include <QThread>
#include <QtDebug>
#include <atomic>
#include <thread>

#include "test/deadlocktest.h"
#include "test/mixxxtest.h"
#include "track/track.h"

namespace {

const QString kTestFile = QStringLiteral("id3-test-data/cover-test.flac");
const QString kTestFile2 = QStringLiteral("id3-test-data/cover-test.ogg");

class TrackTitleThread: public QThread {
  public:
    explicit TrackTitleThread()
        : m_stop(false) {
    }

    void stop() {
        m_stop.store(true);
    }

    void run() override {
        int loopCount = 0;
        while (!(m_stop.load() && GlobalTrackCacheLocker().isEmpty())) {
            // Drop the previous reference to avoid resolving the
            // same track twice
            m_recentTrackPtr.reset();
            // Try to resolve the next track by guessing the id
            const TrackId trackId(QVariant(loopCount % 2));
            auto track = GlobalTrackCacheLocker().lookupTrackById(trackId);
            if (track) {
                ASSERT_EQ(trackId, track->getId());
                // #9097: Accessing the track from multiple threads is
                // required to cause a SIGSEGV
                if (track->getTitle().isEmpty()) {
                    track->setTitle(
                            QString("Title %1").arg(QString::number(loopCount)));
                } else {
                    track->setTitle(QString());
                }
                ASSERT_TRUE(track->isDirty());
            }
            // Replace the current reference with this one and keep it alive
            // until the next loop cycle
            m_recentTrackPtr = std::move(track);
            ++loopCount;
        }
        // If the cache is empty all references must have been dropped.
        // Why? m_recentTrackPtr is only valid if a pointer has been found
        // in the cache during the previous cycle, i.e. the cache could not
        // have been empty. In this case at least another loop cycle follow,
        // and so on...
        ASSERT_TRUE(!m_recentTrackPtr);
        qDebug() << "Finished" << loopCount << " thread loops";
    }

  private:
    TrackPointer m_recentTrackPtr;

    std::atomic<bool> m_stop;
};

void deleteTrack(Track* pTrack) {
    // Delete track objects directly in unit tests with
    // no main event loop
    delete pTrack;
};

} // anonymous namespace

class GlobalTrackCacheTest: public MixxxTest, public virtual GlobalTrackCacheSaver {
  public:
    void saveEvictedTrack(Track* pTrack) noexcept override {
        ASSERT_FALSE(pTrack == nullptr);
    }

  protected:
    GlobalTrackCacheTest() {
        GlobalTrackCache::createInstance(this, deleteTrack);
    }
    ~GlobalTrackCacheTest() {
        GlobalTrackCache::destroyInstance();
    }

    TrackPointer m_recentTrackPtr;
};

TEST_F(GlobalTrackCacheTest, resolveByFileInfo) {
    ASSERT_TRUE(GlobalTrackCacheLocker().isEmpty());

    const TrackId trackId(QVariant(1));

    TrackPointer pTrack;
    { // resolver scope
        auto testFileAccess = mixxx::FileAccess(mixxx::FileInfo(getTestDir().filePath(kTestFile)));
        auto resolver = GlobalTrackCacheResolver(testFileAccess);
        pTrack = resolver.getTrack();
        EXPECT_TRUE(static_cast<bool>(pTrack));
        // track, GlobalTrackCacheResolver::m_strongPtr and GlobalTrackCache::m_incompleteTrack
        EXPECT_EQ(3, pTrack.use_count());

        resolver.initTrackIdAndUnlockCache(trackId);
        EXPECT_EQ(2, pTrack.use_count());
    }
    EXPECT_EQ(1, pTrack.use_count());

    TrackWeakPointer trackWeak(pTrack);
    EXPECT_EQ(1, trackWeak.use_count());

    TrackPointer trackCopy = pTrack;
    EXPECT_EQ(2, trackCopy.use_count());
    EXPECT_EQ(2, pTrack.use_count());
    EXPECT_EQ(2, trackWeak.use_count());

    trackCopy.reset();
    EXPECT_EQ(1, pTrack.use_count());
    EXPECT_EQ(1, trackWeak.use_count());

    auto trackById = GlobalTrackCacheLocker().lookupTrackById(trackId);
    EXPECT_EQ(pTrack, trackById);
    EXPECT_EQ(2, trackById.use_count());
    EXPECT_EQ(2, pTrack.use_count());
    EXPECT_EQ(2, trackWeak.use_count());

    trackById.reset();
    EXPECT_EQ(1, trackWeak.use_count());
    EXPECT_EQ(pTrack, TrackPointer(trackWeak.lock()));

    pTrack.reset();
    EXPECT_EQ(0, trackWeak.use_count());
    EXPECT_EQ(TrackPointer(), TrackPointer(trackWeak.lock()));

    {
        GlobalTrackCacheLocker cacheLocker;
        trackById = cacheLocker.lookupTrackById(trackId);
        EXPECT_EQ(TrackPointer(), trackById);
        EXPECT_TRUE(cacheLocker.isEmpty());
    }
}

TEST_F(GlobalTrackCacheTest, concurrentDelete) {
    ASSERT_TRUE(GlobalTrackCacheLocker().isEmpty());

    TrackTitleThread workerThread;
    workerThread.start();

    const auto testFile = mixxx::FileInfo(getTestDir().filePath(kTestFile));

    // #9097: A decent number of iterations is needed to reliably
    // reveal potential race conditions while evicting tracks from
    // the cache!
    // NOTE(2019-12-14, uklotzde): On Travis and macOS executing 10_000
    // iterations takes ~1 sec. In order to safely finish this test within
    // the timeout limit of 30 sec. we use 20 * 10_000 = 200_000 iterations.
    //
    // NOTE(2024-06-03, daschuer): Reduced to 100000 because the we hit a
    // timeout on the macos-12 GitHub workflow runner
    // With 200000 we had:
    // ubuntu-22.04 0.73 sec
    // windows-2019 9.86 sec
    // macos-11 5.81 sec
    // macos-12 timeout after 45.02 sec (24.55 sec with 100000)

    // NOTE(2024-08-31, daschuer): Reduced to 50000 to avoid timeouts
    // With 100000 we hit a timeout on macos-13 see #14919

    for (int i = 0; i < 50000; ++i) {
        m_recentTrackPtr.reset();

        TrackId trackId;

        TrackPointer track;
        {
            auto testFileAccess = mixxx::FileAccess(testFile);
            auto resolver = GlobalTrackCacheResolver(testFileAccess);
            track = resolver.getTrack();
            EXPECT_TRUE(static_cast<bool>(track));
            trackId = track->getId();
            if (!trackId.isValid()) {
                trackId = TrackId(QVariant(i % 2));
                resolver.initTrackIdAndUnlockCache(trackId);
            }
        }

        track = GlobalTrackCacheLocker().lookupTrackById(trackId);
        EXPECT_TRUE(static_cast<bool>(track));

        // #9097: Accessing the track from multiple threads is
        // required to cause a SIGSEGV
        track->setArtist(QString("Artist %1").arg(QString::number(i)));

        m_recentTrackPtr = std::move(track);

        // Lookup the track again
        track = GlobalTrackCacheLocker().lookupTrackById(trackId);
        EXPECT_TRUE(static_cast<bool>(track));

        // Ensure that track objects are evicted and deleted
        QCoreApplication::processEvents();
    }
    m_recentTrackPtr.reset();

    workerThread.stop();

    // Ensure that all track objects have been deleted
    while (!GlobalTrackCacheLocker().isEmpty()) {
        QCoreApplication::processEvents();
    }

    workerThread.wait();
}

TEST_F(GlobalTrackCacheTest, evictWhileMoving) {
    ASSERT_TRUE(GlobalTrackCacheLocker().isEmpty());

    TrackPointer track1 = GlobalTrackCacheResolver(
            mixxx::FileAccess(mixxx::FileInfo(getTestDir().filePath(kTestFile))))
                                  .getTrack();
    EXPECT_TRUE(static_cast<bool>(track1));

    TrackPointer track2 = GlobalTrackCacheResolver(
            mixxx::FileAccess(mixxx::FileInfo(getTestDir().filePath(kTestFile2))))
                                  .getTrack();
    EXPECT_TRUE(static_cast<bool>(track2));

    track1 = std::move(track2);

    EXPECT_TRUE(static_cast<bool>(track1));
    EXPECT_FALSE(static_cast<bool>(track2));

    track1.reset();

    EXPECT_TRUE(GlobalTrackCacheLocker().isEmpty());
}

TEST_F(GlobalTrackCacheTest, discardIncompleteTrack) {
    ASSERT_TRUE(GlobalTrackCacheLocker().isEmpty());

    const auto testFileAccess = mixxx::FileAccess(
            mixxx::FileInfo(getTestDir().filePath(kTestFile)));

    const auto discard = [&testFileAccess] {
        // The resolver owns the last reference when it goes out of scope
        // without initializing the track id.
        const auto resolver = GlobalTrackCacheResolver(testFileAccess);
        EXPECT_EQ(GlobalTrackCacheLookupResult::Miss, resolver.getLookupResult());
        EXPECT_TRUE(static_cast<bool>(resolver.getTrack()));
    };
    MIXXX_ASSERT_NO_DEADLOCK(discard);

    discard();
    EXPECT_TRUE(GlobalTrackCacheLocker().isEmpty());

    // The same file can be resolved again
    discard();
    EXPECT_TRUE(GlobalTrackCacheLocker().isEmpty());
}

TEST_F(GlobalTrackCacheTest, discardIncompleteTrackWhileOtherThreadIsWaiting) {
    ASSERT_TRUE(GlobalTrackCacheLocker().isEmpty());

    const auto testFileAccess = mixxx::FileAccess(
            mixxx::FileInfo(getTestDir().filePath(kTestFile)));
    const TrackId trackId(QVariant(1));

    const auto discardWhileWaiting = [&testFileAccess, &trackId] {
        for (int i = 0; i < 200; ++i) {
            std::atomic<bool> discarded = false;
            std::atomic<bool> started = false;
            std::thread worker;
            {
                const auto resolver = GlobalTrackCacheResolver(testFileAccess, trackId);
                EXPECT_TRUE(static_cast<bool>(resolver.getTrack()));
                worker = std::thread([&testFileAccess, &trackId, &discarded, &started] {
                    started = true;
                    // Blocks until the incomplete track has been discarded
                    const auto resolver = GlobalTrackCacheResolver(testFileAccess, trackId);
                    EXPECT_TRUE(discarded.load());
                    // Either the discarded track or a new one, but never
                    // a track that has already been evicted.
                    const TrackPointer pTrack = resolver.getTrack();
                    ASSERT_TRUE(static_cast<bool>(pTrack));
                    EXPECT_EQ(trackId, pTrack->getId());
                    EXPECT_FALSE(pTrack->signalsBlocked());
                    pTrack->setTitle(QStringLiteral("title"));
                });
                while (!started) {
                    std::this_thread::yield();
                }
                discarded = true;
            }
            worker.join();
            // Evict the track that has been released by the worker thread
            QCoreApplication::processEvents();
            EXPECT_TRUE(GlobalTrackCacheLocker().isEmpty());
        }
    };
    MIXXX_ASSERT_NO_DEADLOCK(discardWhileWaiting);
    discardWhileWaiting();
}

#ifndef Q_OS_WIN
// Requires symbolic links
TEST_F(GlobalTrackCacheTest, conflictWithReleasedTrack) {
    ASSERT_TRUE(GlobalTrackCacheLocker().isEmpty());

    const QTemporaryDir tempDir;
    ASSERT_TRUE(tempDir.isValid());
    const QString location = getTestDir().filePath(kTestFile);
    const QString aliasLocation = tempDir.filePath(QStringLiteral("alias.flac"));
    ASSERT_TRUE(QFile::link(location, aliasLocation));

    // Leaves a track in the cache that has been released by another thread,
    // but that has not been evicted by the main thread yet.
    const auto releaseTrackInOtherThread = [&location] {
        TrackPointer pTrack;
        {
            auto resolver = GlobalTrackCacheResolver(
                    mixxx::FileAccess(mixxx::FileInfo(location)));
            pTrack = resolver.getTrack();
            resolver.initTrackIdAndUnlockCache(TrackId(QVariant(1)));
        }
        std::thread([pTrack = std::move(pTrack)]() mutable {
            pTrack.reset();
        }).join();
        EXPECT_FALSE(GlobalTrackCacheLocker().isEmpty());
    };

    const auto lookup = [&] {
        releaseTrackInOtherThread();
        EXPECT_EQ(nullptr,
                GlobalTrackCacheLocker().lookupTrackByRef(
                        TrackRef::fromFilePath(aliasLocation)));
        QCoreApplication::processEvents();
    };
    MIXXX_ASSERT_NO_DEADLOCK(lookup);
    lookup();
    EXPECT_TRUE(GlobalTrackCacheLocker().isEmpty());

    for (const bool temporary : {false, true}) {
        const auto resolve = [&] {
            releaseTrackInOtherThread();
            {
                const auto resolver = GlobalTrackCacheResolver(
                        mixxx::FileAccess(mixxx::FileInfo(aliasLocation)),
                        temporary);
                EXPECT_EQ(GlobalTrackCacheLookupResult::ConflictCanonicalLocation,
                        resolver.getLookupResult());
                EXPECT_EQ(nullptr, resolver.getTrack());
                EXPECT_EQ(location, resolver.getTrackRef().getLocation());
            }
            QCoreApplication::processEvents();
        };
        MIXXX_ASSERT_NO_DEADLOCK(resolve);
        resolve();
        EXPECT_TRUE(GlobalTrackCacheLocker().isEmpty());
    }
}
#endif
