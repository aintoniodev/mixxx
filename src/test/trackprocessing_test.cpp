#include "library/trackprocessing.h"

#ifdef __SQLITE3__

#include <gmock/gmock.h>
#include <gtest/gtest.h>
#include <sqlite3.h>

#include <QSqlDriver>
#include <QSqlQuery>
#include <functional>

#include "test/librarytest.h"
#include "track/track.h"

namespace {

using mixxx::ModalTrackBatchOperationProcessor;
using mixxx::ModalTrackBatchProcessor;

constexpr int kNewRating = 4;

/// Loads the tracks on demand like TrackPointerModelIterator
class LoadingTrackIterator final : public mixxx::TrackPointerIterator {
  public:
    LoadingTrackIterator(
            const TrackCollectionManager* pTrackCollectionManager,
            const QList<TrackId>& trackIds)
            : m_pTrackCollectionManager(pTrackCollectionManager),
              m_trackIds(trackIds) {
    }

    void reset() override {
        m_next = 0;
    }
    std::optional<int> estimateItemsRemaining() override {
        return static_cast<int>(m_trackIds.size()) - m_next;
    }
    std::optional<TrackPointer> nextItem() override {
        if (m_next >= m_trackIds.size()) {
            return std::nullopt;
        }
        return m_pTrackCollectionManager->getTrackById(m_trackIds.at(m_next++));
    }

  private:
    const TrackCollectionManager* const m_pTrackCollectionManager;
    const QList<TrackId> m_trackIds;
    int m_next{0};
};

class FunctionOperation final : public mixxx::TrackPointerOperation {
  public:
    explicit FunctionOperation(std::function<void(const TrackPointer&)> function)
            : m_function(std::move(function)) {
    }

  private:
    void doApply(const TrackPointer& pTrack) const override {
        m_function(pTrack);
    }

    const std::function<void(const TrackPointer&)> m_function;
};

void setNewRating(const TrackPointer& pTrack) {
    pTrack->setRating(kNewRating);
}

/// Modifies tracks and aborts when reaching the given track
class AbortingProcessor final : public ModalTrackBatchProcessor {
  public:
    explicit AbortingProcessor(TrackId abortAt)
            : m_abortAt(abortAt) {
    }

  private:
    ProcessNextTrackResult doProcessNextTrack(const TrackPointer& pTrack) override {
        if (pTrack->getId() == m_abortAt) {
            return ProcessNextTrackResult::AbortProcessing;
        }
        setNewRating(pTrack);
        return ProcessNextTrackResult::ContinueProcessing;
    }

    const TrackId m_abortAt;
};

} // namespace

class TrackProcessingTest : public LibraryTest {
  protected:
    ~TrackProcessingTest() override {
        sqlite3_commit_hook(sqliteHandle(), nullptr, nullptr);
    }

    QList<TrackId> addTracks(int count) {
        QList<TrackId> trackIds;
        QSqlQuery query(dbConnection());
        for (int i = 1; i <= count; ++i) {
            // The files do not exist
            const auto fileName = QStringLiteral("%1.mp3").arg(i);
            query.prepare(QStringLiteral(
                    "INSERT INTO track_locations "
                    "(id,location,filename,directory,filesize,fs_deleted,needs_verification) "
                    "VALUES (:id,:location,:filename,:directory,0,0,0)"));
            query.bindValue(QStringLiteral(":id"), i);
            query.bindValue(QStringLiteral(":location"), getTestDataDir().filePath(fileName));
            query.bindValue(QStringLiteral(":filename"), fileName);
            query.bindValue(QStringLiteral(":directory"), getTestDataDir().path());
            EXPECT_TRUE(query.exec());
            query.prepare(QStringLiteral(
                    "INSERT INTO library "
                    "(id,location,filetype,datetime_added,header_parsed,mixxx_deleted) "
                    "VALUES (:id,:id,'mp3','2020-01-01 00:00:00',1,0)"));
            query.bindValue(QStringLiteral(":id"), i);
            EXPECT_TRUE(query.exec());
            trackIds.append(TrackId(QVariant(i)));
        }
        // Count or reject all commits from now on
        sqlite3_commit_hook(
                sqliteHandle(),
                [](void* pThis) {
                    return static_cast<TrackProcessingTest*>(pThis)->onCommit();
                },
                this);
        return trackIds;
    }

    int process(const QList<TrackId>& trackIds,
            const mixxx::TrackPointerOperation& operation,
            ModalTrackBatchOperationProcessor::Mode mode =
                    ModalTrackBatchOperationProcessor::Mode::Apply) {
        LoadingTrackIterator iterator(trackCollectionManager(), trackIds);
        ModalTrackBatchOperationProcessor processor(&operation, mode);
        return processor.processTracks(QString(), trackCollectionManager(), &iterator);
    }

    /// Reads from the database and not from the cached track objects
    int ratingInDatabase(TrackId trackId) const {
        return queryInt(QStringLiteral("SELECT rating FROM library WHERE id=%1")
                        .arg(trackId.toString()));
    }

    int countNewRatings() const {
        return queryInt(QStringLiteral("SELECT COUNT(*) FROM library WHERE rating=%1")
                        .arg(kNewRating));
    }

    int queryInt(const QString& statement) const {
        QSqlQuery query(dbConnection());
        EXPECT_TRUE(query.exec(statement));
        return query.next() ? query.value(0).toInt() : -1;
    }

    int m_commitCount{0};
    int m_commitsToReject{0};

  private:
    sqlite3* sqliteHandle() const {
        return *static_cast<sqlite3* const*>(dbConnection().driver()->handle().constData());
    }

    int onCommit() {
        if (m_commitsToReject > 0) {
            --m_commitsToReject;
            return 1; // rollback
        }
        ++m_commitCount;
        return 0;
    }
};

TEST_F(TrackProcessingTest, savesManyTracksWithFewTransactions) {
    const auto trackIds = addTracks(250);
    QSet<TrackId> cleanTrackIds;
    QObject::connect(&internalCollection()->getTrackDAO(),
            &TrackDAO::trackClean,
            [&](TrackId trackId) { cleanTrackIds.insert(trackId); });

    EXPECT_EQ(250, process(trackIds, FunctionOperation(setNewRating)));

    EXPECT_EQ(250, countNewRatings());
    EXPECT_EQ(QSet<TrackId>(trackIds.begin(), trackIds.end()), cleanTrackIds);
    EXPECT_TRUE(GlobalTrackCacheLocker().isEmpty());
    // Usually 3, but more on very slow systems
    EXPECT_GE(m_commitCount, 3);
    EXPECT_LT(m_commitCount, 125);
}

TEST_F(TrackProcessingTest, unmodifiedTracksAreNotSaved) {
    const auto trackIds = addTracks(5);
    EXPECT_EQ(5, process(trackIds, FunctionOperation([](const TrackPointer&) {})));
    EXPECT_EQ(0, m_commitCount);
}

// The progress dialog processes events between tracks. Code that is invoked
// from there must be able to use its own transactions.
TEST_F(TrackProcessingTest, noActiveTransactionBetweenTracks) {
    const auto trackIds = addTracks(120);
    int transactions = 0;
    const FunctionOperation operation([&](const TrackPointer& pTrack) {
        auto database = dbConnection();
        if (database.transaction()) {
            ++transactions;
            EXPECT_TRUE(database.rollback());
        }
        setNewRating(pTrack);
    });
    EXPECT_EQ(120, process(trackIds, operation));
    EXPECT_EQ(120, transactions);
    EXPECT_EQ(120, countNewRatings());
}

TEST_F(TrackProcessingTest, retriesIndividuallyIfCommitFails) {
    const auto trackIds = addTracks(10);
    const auto position = mixxx::audio::FramePos(1000);
    // 1st pass: New cues without a row in the database
    m_commitsToReject = 1;
    process(trackIds, FunctionOperation([&](const TrackPointer& pTrack) {
        setNewRating(pTrack);
        pTrack->createAndAddCue(mixxx::CueType::HotCue,
                0,
                position,
                mixxx::audio::kInvalidFramePos);
    }));
    EXPECT_EQ(0, m_commitsToReject);
    EXPECT_EQ(10, countNewRatings());
    EXPECT_EQ(10, queryInt(QStringLiteral("SELECT COUNT(DISTINCT track_id) FROM cues")));
    EXPECT_EQ(10, queryInt(QStringLiteral("SELECT COUNT(*) FROM cues")));

    // 2nd pass: Modify existing cues
    m_commitsToReject = 1;
    process(trackIds, FunctionOperation([&](const TrackPointer& pTrack) {
        pTrack->getCuePoints().constFirst()->setLabel(QStringLiteral("new"));
    }));
    EXPECT_EQ(0, m_commitsToReject);
    EXPECT_EQ(10, queryInt(QStringLiteral("SELECT COUNT(*) FROM cues WHERE label='new'")));
}

TEST_F(TrackProcessingTest, tracksRemainDirtyIfSavingFails) {
    const auto trackIds = addTracks(5);
    QList<TrackPointer> tracks;
    for (const auto& trackId : trackIds) {
        tracks.append(trackCollectionManager()->getTrackById(trackId));
    }

    // The transaction and each individual attempt
    m_commitsToReject = 1 + 5;
    process(trackIds,
            FunctionOperation([](const TrackPointer& pTrack) {
                setNewRating(pTrack);
                pTrack->setMainCuePosition(mixxx::audio::FramePos(1000));
            }),
            ModalTrackBatchOperationProcessor::Mode::ApplyAndSave);
    EXPECT_EQ(0, m_commitsToReject);
    EXPECT_EQ(0, countNewRatings());
    for (const auto& pTrack : std::as_const(tracks)) {
        EXPECT_TRUE(pTrack->isDirty());
    }

    trackCollectionManager()->releaseTracks(std::move(tracks));
    EXPECT_EQ(5, countNewRatings());
    EXPECT_EQ(5, queryInt(QStringLiteral("SELECT COUNT(DISTINCT track_id) FROM cues")));
}

// One track that cannot be saved must not affect the others
TEST_F(TrackProcessingTest, savesOtherTracksIfOneFails) {
    const auto trackIds = addTracks(10);
    const auto missingTrackId = trackIds.at(5);
    process(trackIds, FunctionOperation([&](const TrackPointer& pTrack) {
        setNewRating(pTrack);
        if (pTrack->getId() == missingTrackId) {
            QSqlQuery query(dbConnection());
            EXPECT_TRUE(query.exec(QStringLiteral("DELETE FROM library WHERE id=%1")
                            .arg(missingTrackId.toString())));
        }
    }));
    EXPECT_EQ(9, countNewRatings());
}

TEST_F(TrackProcessingTest, abortKeepsFinishedTracks) {
    const auto trackIds = addTracks(130);
    LoadingTrackIterator iterator(trackCollectionManager(), trackIds);
    AbortingProcessor processor(trackIds.at(120));
    EXPECT_EQ(120,
            processor.processTracks(QString(), trackCollectionManager(), &iterator));
    EXPECT_EQ(120, countNewRatings());
    EXPECT_NE(kNewRating, ratingInDatabase(trackIds.at(120)));
}

TEST_F(TrackProcessingTest, abortByUserKeepsFinishedTracks) {
    const auto trackIds = addTracks(20);
    ModalTrackBatchProcessor* pProcessor = nullptr;
    const FunctionOperation operation([&](const TrackPointer& pTrack) {
        setNewRating(pTrack);
        if (pTrack->getId() == trackIds.at(9)) {
            QMetaObject::invokeMethod(pProcessor, "slotAbortTask");
        }
    });
    ModalTrackBatchOperationProcessor processor(
            &operation, ModalTrackBatchOperationProcessor::Mode::Apply);
    pProcessor = &processor;
    LoadingTrackIterator iterator(trackCollectionManager(), trackIds);
    EXPECT_EQ(10,
            processor.processTracks(QString(), trackCollectionManager(), &iterator));
    EXPECT_EQ(10, countNewRatings());
}

TEST_F(TrackProcessingTest, applyDoesNotSaveTracksInUse) {
    const auto trackIds = addTracks(3);
    auto pTrack = trackCollectionManager()->getTrackById(trackIds.at(1));

    process(trackIds, FunctionOperation(setNewRating));
    EXPECT_EQ(2, countNewRatings());
    EXPECT_TRUE(pTrack->isDirty());

    pTrack.reset();
    EXPECT_EQ(3, countNewRatings());
}

TEST_F(TrackProcessingTest, applyAndSaveSavesTracksInUse) {
    const auto trackIds = addTracks(3);
    const auto pTrack = trackCollectionManager()->getTrackById(trackIds.at(1));

    process(trackIds,
            FunctionOperation(setNewRating),
            ModalTrackBatchOperationProcessor::Mode::ApplyAndSave);
    EXPECT_EQ(3, countNewRatings());
    EXPECT_EQ(1, m_commitCount);
    EXPECT_FALSE(pTrack->isDirty());
}

// A playlist might contain the same track multiple times
TEST_F(TrackProcessingTest, duplicateTracks) {
    auto trackIds = addTracks(3);
    trackIds.append(trackIds);
    int counter = 0;
    const FunctionOperation operation([&](const TrackPointer& pTrack) {
        pTrack->setComment(QString::number(++counter));
    });
    for (const auto mode : {ModalTrackBatchOperationProcessor::Mode::Apply,
                 ModalTrackBatchOperationProcessor::Mode::ApplyAndSave}) {
        counter = 0;
        EXPECT_EQ(6, process(trackIds, operation, mode));
        // The last modification wins
        for (int i = 0; i < 3; ++i) {
            EXPECT_EQ(i + 4,
                    queryInt(QStringLiteral("SELECT comment FROM library WHERE id=%1")
                                    .arg(trackIds.at(i).toString())));
        }
        process(trackIds, FunctionOperation([](const TrackPointer& pTrack) {
            pTrack->clearComment();
        }));
        EXPECT_TRUE(GlobalTrackCacheLocker().isEmpty());
    }
}

// Files are modified when saving these tracks, which cannot be rolled back
TEST_F(TrackProcessingTest, metadataExportPreventsTransaction) {
    const auto trackIds = addTracks(1);
    const auto pTrack = trackCollectionManager()->getTrackById(trackIds.constFirst());
    EXPECT_FALSE(trackCollectionManager()->canSaveInTransaction(pTrack));
    setNewRating(pTrack);
    EXPECT_TRUE(trackCollectionManager()->canSaveInTransaction(pTrack));
    pTrack->markForMetadataExport();
    EXPECT_FALSE(trackCollectionManager()->canSaveInTransaction(pTrack));
}

TEST_F(TrackProcessingTest, releaseManyTracksWithFewTransactions) {
    const auto trackIds = addTracks(201);
    QList<TrackPointer> tracks;
    for (const auto& trackId : trackIds) {
        tracks.append(trackCollectionManager()->getTrackById(trackId));
        setNewRating(tracks.constLast());
    }
    EXPECT_EQ(0, countNewRatings());

    trackCollectionManager()->releaseTracks(std::move(tracks));
    EXPECT_EQ(201, countNewRatings());
    EXPECT_EQ(3, m_commitCount);
    EXPECT_TRUE(GlobalTrackCacheLocker().isEmpty());
}

#endif // __SQLITE3__
