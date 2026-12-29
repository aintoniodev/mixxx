#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "test/deadlocktest.h"
#include <QFile>
#include <QSignalSpy>
#include <QTemporaryDir>

#include <QCryptographicHash>
#include <QThreadPool>

#include "sources/mp3seekindexcache.h"
#include "test/librarytest.h"
#include "track/globaltrackcache.h"
#include "track/track.h"

using ::testing::UnorderedElementsAre;

class TrackDAOTest : public LibraryTest {
};

class DetectMovedTracksTest : public LibraryTest {
  protected:
    TrackId addTrack(const QString& location, double duration, bool missing = false) {
        const mixxx::FileInfo fileInfo(location);
        QSqlQuery query(dbConnection());
        query.prepare(
                "INSERT INTO track_locations "
                "(location,directory,filename,fs_deleted,needs_verification) "
                "VALUES (:location,:directory,:filename,:fs_deleted,0)");
        query.bindValue(":location", fileInfo.location());
        query.bindValue(":directory", fileInfo.locationPath());
        query.bindValue(":filename", fileInfo.fileName());
        query.bindValue(":fs_deleted", missing ? 1 : 0);
        EXPECT_TRUE(query.exec());
        const QVariant locationId = query.lastInsertId();
        query.prepare(
                "INSERT INTO library (location,duration) "
                "VALUES (:location,:duration)");
        query.bindValue(":location", locationId);
        query.bindValue(":duration", duration);
        EXPECT_TRUE(query.exec());
        return TrackId(query.lastInsertId());
    }

    TrackId addMissingTrack(const QString& location, double duration) {
        return addTrack(location, duration, true);
    }

    QList<RelocatedTrack> detectMovedTracks(const QStringList& addedTracks) {
        QList<RelocatedTrack> relocatedTracks;
        const bool cancel = false;
        EXPECT_TRUE(internalCollection()->getTrackDAO().detectMovedTracks(
                &relocatedTracks, addedTracks, &cancel));
        return relocatedTracks;
    }

    /// All tracks in the library as pairs of id and location
    QSet<QString> library() {
        QSet<QString> tracks;
        QSqlQuery query(dbConnection());
        EXPECT_TRUE(query.exec(
                "SELECT library.id, track_locations.location FROM library "
                "INNER JOIN track_locations ON library.location=track_locations.id"));
        while (query.next()) {
            tracks.insert(entry(TrackId(query.value(0)), query.value(1).toString()));
        }
        return tracks;
    }

    static QString entry(TrackId trackId, const QString& location) {
        return trackId.toString() + QChar(' ') + location;
    }
};

TEST_F(TrackDAOTest, detectMovedTracks) {
    TrackDAO& trackDAO = internalCollection()->getTrackDAO();

    QString filename = QStringLiteral("file.mp3");

    mixxx::FileInfo oldFile(QDir(QDir::tempPath() + QStringLiteral("/old/dir1")), filename);
    mixxx::FileInfo newFile(QDir(QDir::tempPath() + QStringLiteral("/new/dir1")), filename);
    mixxx::FileInfo otherFile(QDir(QDir::tempPath() + QStringLiteral("/new")), filename);

    TrackPointer pOldTrack = Track::newTemporary(mixxx::FileAccess(oldFile));
    TrackPointer pNewTrack = Track::newTemporary(mixxx::FileAccess(newFile));
    TrackPointer pOtherTrack = Track::newTemporary(mixxx::FileAccess(otherFile));

    // Arbitrary duration
    pOldTrack->setDuration(135);
    pNewTrack->setDuration(135.7);
    pOtherTrack->setDuration(135.7);

    TrackId oldId = internalCollection()->addTrack(pOldTrack, false);
    TrackId newId = internalCollection()->addTrack(pNewTrack, false);
    internalCollection()->addTrack(pOtherTrack, false);

    // Mark as missing
    QSqlQuery query(dbConnection());
    query.prepare("UPDATE track_locations SET fs_deleted=1 WHERE location=:location");
    query.bindValue(":location", oldFile.location());
    query.exec();

    QList<RelocatedTrack> relocatedTracks;
    QStringList addedTracks(newFile.location());
    bool cancel = false;
    trackDAO.detectMovedTracks(&relocatedTracks, addedTracks, &cancel);

    QSet<TrackId> updatedTrackIds;
    QSet<TrackId> removedTrackIds;
    for (const auto& relocatedTrack : std::as_const(relocatedTracks)) {
        updatedTrackIds.insert(relocatedTrack.updatedTrackRef().getId());
        removedTrackIds.insert(relocatedTrack.deletedTrackId());
    }

    EXPECT_THAT(updatedTrackIds, UnorderedElementsAre(oldId));
    EXPECT_THAT(removedTrackIds, UnorderedElementsAre(newId));

    QSet<QString> trackLocations = trackDAO.getAllTrackLocations();
    EXPECT_THAT(trackLocations, UnorderedElementsAre(newFile.location(), otherFile.location()));
}

TEST_F(DetectMovedTracksTest, matchesFilenameAndDuration) {
    const auto quoted = QStringLiteral("/old/a/it's 100% \u00e4\u6f22.mp3");
    const auto quotedMoved = QStringLiteral("/new/a/it's 100% \u00e4\u6f22.mp3");
    const TrackId quotedId = addMissingTrack(quoted, 100);
    const TrackId withinToleranceId = addMissingTrack("/old/within.mp3", 200);
    const TrackId outOfToleranceId = addMissingTrack("/old/outside.mp3", 200);
    const TrackId otherCaseId = addMissingTrack("/old/case.mp3", 200);
    const TrackId notAddedId = addMissingTrack("/old/known.mp3", 200);

    // Not added by this scan
    const TrackId knownId = addTrack("/new/known.mp3", 200);

    addTrack(quotedMoved, 100);
    addTrack("/new/within.mp3", 200.99);
    const TrackId outOfToleranceNewId = addTrack("/new/outside.mp3", 201);
    const TrackId otherCaseNewId = addTrack("/new/Case.mp3", 200);

    const auto relocated = detectMovedTracks({quotedMoved,
            "/new/within.mp3",
            "/new/outside.mp3",
            "/new/Case.mp3"});

    EXPECT_EQ(2, relocated.size());
    EXPECT_THAT(library(),
            UnorderedElementsAre(entry(quotedId, quotedMoved),
                    entry(withinToleranceId, "/new/within.mp3"),
                    entry(outOfToleranceId, "/old/outside.mp3"),
                    entry(outOfToleranceNewId, "/new/outside.mp3"),
                    entry(otherCaseId, "/old/case.mp3"),
                    entry(otherCaseNewId, "/new/Case.mp3"),
                    entry(notAddedId, "/old/known.mp3"),
                    entry(knownId, "/new/known.mp3")));
}

TEST_F(DetectMovedTracksTest, longestPathSuffixWins) {
    const TrackId rock = addMissingTrack("/old/rock/01.mp3", 200);
    const TrackId jazz = addMissingTrack("/old/jazz/01.mp3", 200);

    addTrack("/new/jazz/01.mp3", 200);
    addTrack("/new/rock/01.mp3", 200);

    const auto relocated = detectMovedTracks({"/new/jazz/01.mp3", "/new/rock/01.mp3"});

    EXPECT_EQ(2, relocated.size());
    EXPECT_THAT(library(),
            UnorderedElementsAre(entry(rock, "/new/rock/01.mp3"),
                    entry(jazz, "/new/jazz/01.mp3")));
}

TEST_F(DetectMovedTracksTest, lowestTrackIdWinsTie) {
    const TrackId missing = addMissingTrack("/old/01.mp3", 200);

    // Neither the order of the locations nor the order of
    // the added tracks matters.
    const TrackId first = addTrack("/new/m/01.mp3", 200);
    const TrackId second = addTrack("/new/a/01.mp3", 200);
    const TrackId third = addTrack("/new/z/01.mp3", 200);
    ASSERT_TRUE(first < second);
    ASSERT_TRUE(second < third);

    const auto relocated = detectMovedTracks(
            {"/new/z/01.mp3", "/new/a/01.mp3", "/new/m/01.mp3"});

    ASSERT_EQ(1, relocated.size());
    EXPECT_EQ(missing, relocated.first().updatedTrackRef().getId());
    EXPECT_EQ(first, relocated.first().deletedTrackId());
    EXPECT_THAT(library(),
            UnorderedElementsAre(entry(missing, "/new/m/01.mp3"),
                    entry(second, "/new/a/01.mp3"),
                    entry(third, "/new/z/01.mp3")));
}

TEST_F(DetectMovedTracksTest, multipleMissingTracksShareOneCandidate) {
    const TrackId missing1 = addMissingTrack("/old/a/01.mp3", 200);
    const TrackId missing2 = addMissingTrack("/old/b/01.mp3", 200);
    const TrackId added = addTrack("/new/01.mp3", 200);

    const auto relocated = detectMovedTracks({"/new/01.mp3"});

    // The candidate already belongs to the first missing track
    // when it is assigned to the second one.
    ASSERT_EQ(2, relocated.size());
    EXPECT_EQ(missing1, relocated.at(0).updatedTrackRef().getId());
    EXPECT_EQ(added, relocated.at(0).deletedTrackId());
    EXPECT_EQ(missing2, relocated.at(1).updatedTrackRef().getId());
    EXPECT_EQ(missing1, relocated.at(1).deletedTrackId());
    EXPECT_THAT(library(), UnorderedElementsAre(entry(missing2, "/new/01.mp3")));
}

TEST_F(DetectMovedTracksTest, canceled) {
    const TrackId missing = addMissingTrack("/old/01.mp3", 200);
    const TrackId added = addTrack("/new/01.mp3", 200);

    QList<RelocatedTrack> relocatedTracks;
    const bool cancel = true;
    EXPECT_FALSE(internalCollection()->getTrackDAO().detectMovedTracks(
            &relocatedTracks, {"/new/01.mp3"}, &cancel));

    EXPECT_TRUE(relocatedTracks.isEmpty());
    EXPECT_THAT(library(),
            UnorderedElementsAre(entry(missing, "/old/01.mp3"),
                    entry(added, "/new/01.mp3")));
}

TEST_F(TrackDAOTest, markTrackLocationsAsVerifiedRecoversPresentFilesOnly) {
    // Regression cover for both directions of mixxxdj/mixxx#13533:
    //   1. A track erroneously flagged fs_deleted=1 must be revived when the
    //      file is still present in an unchanged-hash directory (the original
    //      bug).
    //   2. A track legitimately flagged fs_deleted=1 because the file was
    //      removed before the saved directory hash was last updated must NOT
    //      be revived on a subsequent unchanged-hash rescan.
    //
    // markTrackLocationsAsVerified is the cleanup-phase entry point that the
    // scanner uses for every verified location, including those collected
    // from unchanged-hash directories. It should clear fs_deleted /
    // needs_verification for exactly the locations passed in, and leave
    // unrelated rows untouched.
    TrackDAO& trackDAO = internalCollection()->getTrackDAO();

    QDir dir(QDir::tempPath() + QStringLiteral("/verified_dir"));
    mixxx::FileInfo presentFile(dir, QStringLiteral("present.mp3"));
    mixxx::FileInfo deletedFile(dir, QStringLiteral("deleted.mp3"));

    TrackPointer pPresent = Track::newTemporary(mixxx::FileAccess(presentFile));
    TrackPointer pDeleted = Track::newTemporary(mixxx::FileAccess(deletedFile));
    pPresent->setDuration(180);
    pDeleted->setDuration(180);

    TrackId presentId = internalCollection()->addTrack(pPresent, false);
    TrackId deletedId = internalCollection()->addTrack(pDeleted, false);
    ASSERT_TRUE(presentId.isValid());
    ASSERT_TRUE(deletedId.isValid());

    // Both rows simulate the post-`invalidateTrackLocationsInLibrary` state at
    // the start of a scan. The "deleted" row additionally carries the
    // fs_deleted=1 that the previous scan's verifyRemainingTracks set when
    // the file disappeared from disk between scans.
    QSqlQuery setQuery(dbConnection());
    setQuery.prepare(
            "UPDATE track_locations "
            "SET fs_deleted=:fs_deleted, needs_verification=1 "
            "WHERE location=:location");
    setQuery.bindValue(":fs_deleted", 1);
    setQuery.bindValue(":location", presentFile.location());
    ASSERT_TRUE(setQuery.exec());
    setQuery.bindValue(":fs_deleted", 1);
    setQuery.bindValue(":location", deletedFile.location());
    ASSERT_TRUE(setQuery.exec());

    // The recursive scanner only feeds locations whose file is currently
    // present in the directory into markTrackLocationsAsVerified. Simulate
    // that for a delete-then-rescan: only `presentFile` is in the list.
    trackDAO.markTrackLocationsAsVerified(QStringList{presentFile.location()});

    QSqlQuery readQuery(dbConnection());
    readQuery.prepare(
            "SELECT fs_deleted, needs_verification FROM track_locations "
            "WHERE location=:location");

    readQuery.bindValue(":location", presentFile.location());
    ASSERT_TRUE(readQuery.exec());
    ASSERT_TRUE(readQuery.next());
    EXPECT_EQ(0, readQuery.value(0).toInt())
            << "fs_deleted should be cleared for a still-present file";
    EXPECT_EQ(0, readQuery.value(1).toInt())
            << "needs_verification should be cleared for a still-present file";

    readQuery.bindValue(":location", deletedFile.location());
    ASSERT_TRUE(readQuery.exec());
    ASSERT_TRUE(readQuery.next());
    EXPECT_EQ(1, readQuery.value(0).toInt())
            << "fs_deleted must be preserved for a file no longer in the directory";
    EXPECT_EQ(1, readQuery.value(1).toInt())
            << "needs_verification must remain set so verifyRemainingTracks can confirm deletion";
}

namespace {

TrackId insertTrack(const QSqlDatabase& database, const QString& location) {
    QSqlQuery query(database);
    query.prepare(
            "INSERT INTO track_locations (location,fs_deleted,needs_verification) "
            "VALUES (:location,0,1)");
    query.bindValue(":location", location);
    EXPECT_TRUE(query.exec());
    const QVariant locationId = query.lastInsertId();
    query.prepare("INSERT INTO library (location) VALUES (:location)");
    query.bindValue(":location", locationId);
    EXPECT_TRUE(query.exec());
    return TrackId(query.lastInsertId());
}

} // namespace

TEST_F(TrackDAOTest, verifyRemainingTracksEmitsAllChangedTracks) {
    TrackDAO& trackDAO = internalCollection()->getTrackDAO();

    QTemporaryDir libraryDir;
    QTemporaryDir outsideDir;
    ASSERT_TRUE(libraryDir.isValid());
    ASSERT_TRUE(outsideDir.isValid());

    const auto addTrack = [this](const QString& location) {
        return insertTrack(dbConnection(), location);
    };
    const auto setState = [this](const QString& location,
                                  int fsDeleted,
                                  int needsVerification) {
        QSqlQuery query(dbConnection());
        query.prepare(
                "UPDATE track_locations "
                "SET fs_deleted=:fs_deleted, needs_verification=:needs_verification "
                "WHERE location=:location");
        query.bindValue(":fs_deleted", fsDeleted);
        query.bindValue(":needs_verification", needsVerification);
        query.bindValue(":location", location);
        return query.exec() && query.numRowsAffected() == 1;
    };
    const auto isDeleted = [this](const QString& location) {
        QSqlQuery query(dbConnection());
        query.prepare(
                "SELECT fs_deleted, needs_verification FROM track_locations "
                "WHERE location=:location");
        query.bindValue(":location", location);
        EXPECT_TRUE(query.exec() && query.next());
        EXPECT_EQ(0, query.value(1).toInt()) << location.toStdString();
        return query.value(0).toInt() == 1;
    };
    const auto createFile = [](const QString& location) {
        QFile file(location);
        return file.open(QIODevice::WriteOnly);
    };

    // Inside of the library, not found by the scan
    const QString missing1 = libraryDir.filePath("missing 'one'.mp3");
    const QString missing2 = libraryDir.filePath("missing2.mp3");
    const QString stillMissing = libraryDir.filePath("still_missing.mp3");
    const QString verified = libraryDir.filePath("verified.mp3");
    // Outside of the library
    const QString outsideMissing = outsideDir.filePath("missing.mp3");
    const QString outsideFound = outsideDir.filePath("found.mp3");
    const QString outsideUnchanged = outsideDir.filePath("unchanged.mp3");
    // Not referenced by any track
    const QString orphaned = libraryDir.filePath("orphaned.mp3");

    // The ids of tracks and locations must differ
    const TrackId orphanedId = addTrack(orphaned);
    ASSERT_TRUE(orphanedId.isValid());
    QSqlQuery query(dbConnection());
    ASSERT_TRUE(query.exec("DELETE FROM library"));
    ASSERT_TRUE(query.exec("UPDATE sqlite_sequence SET seq=100 WHERE name='library'"));

    const TrackId missing1Id = addTrack(missing1);
    const TrackId verifiedId = addTrack(verified);
    const TrackId missing2Id = addTrack(missing2);
    const TrackId stillMissingId = addTrack(stillMissing);
    const TrackId outsideMissingId = addTrack(outsideMissing);
    const TrackId outsideFoundId = addTrack(outsideFound);
    const TrackId outsideUnchangedId = addTrack(outsideUnchanged);
    ASSERT_TRUE(verifiedId.isValid());
    ASSERT_TRUE(stillMissingId.isValid());
    ASSERT_TRUE(outsideUnchangedId.isValid());

    ASSERT_TRUE(createFile(outsideFound));
    ASSERT_TRUE(createFile(outsideUnchanged));

    ASSERT_TRUE(setState(missing1, 0, 1));
    ASSERT_TRUE(setState(missing2, 0, 1));
    ASSERT_TRUE(setState(stillMissing, 1, 1));
    ASSERT_TRUE(setState(verified, 0, 0));
    ASSERT_TRUE(setState(outsideMissing, 0, 1));
    ASSERT_TRUE(setState(outsideFound, 1, 1));
    ASSERT_TRUE(setState(outsideUnchanged, 0, 1));
    ASSERT_TRUE(setState(orphaned, 0, 1));

    QSignalSpy changedSpy(&trackDAO, &TrackDAO::tracksChanged);
    QSignalSpy progressSpy(&trackDAO, &TrackDAO::progressVerifyTracksOutside);
    const QList<mixxx::FileInfo> rootDirs{mixxx::FileInfo(libraryDir.path())};
    const bool cancel = false;
    ASSERT_TRUE(trackDAO.verifyRemainingTracks(rootDirs, &cancel));

    ASSERT_EQ(1, changedSpy.count());
    EXPECT_THAT(changedSpy.first().first().value<QSet<TrackId>>(),
            UnorderedElementsAre(
                    missing1Id, missing2Id, outsideMissingId, outsideFoundId));
    EXPECT_EQ(7, progressSpy.count());

    EXPECT_TRUE(isDeleted(missing1));
    EXPECT_TRUE(isDeleted(missing2));
    EXPECT_TRUE(isDeleted(stillMissing));
    EXPECT_FALSE(isDeleted(verified));
    EXPECT_TRUE(isDeleted(outsideMissing));
    EXPECT_FALSE(isDeleted(outsideFound));
    EXPECT_FALSE(isDeleted(outsideUnchanged));
    EXPECT_TRUE(isDeleted(orphaned));

    // Nothing left to verify
    ASSERT_TRUE(trackDAO.verifyRemainingTracks(rootDirs, &cancel));
    EXPECT_EQ(1, changedSpy.count());
    EXPECT_EQ(7, progressSpy.count());
}

TEST_F(TrackDAOTest, verifyRemainingTracksCanceled) {
    TrackDAO& trackDAO = internalCollection()->getTrackDAO();

    QTemporaryDir libraryDir;
    ASSERT_TRUE(libraryDir.isValid());
    for (int i = 0; i < 3; ++i) {
        const QString location = libraryDir.filePath(QStringLiteral("%1.mp3").arg(i));
        ASSERT_TRUE(insertTrack(dbConnection(), location).isValid());
    }

    QSignalSpy changedSpy(&trackDAO, &TrackDAO::tracksChanged);
    bool cancel = false;
    QObject::connect(&trackDAO,
            &TrackDAO::progressVerifyTracksOutside,
            &trackDAO,
            [&cancel] { cancel = true; });
    // The caller discards all changes after the scan has been canceled
    EXPECT_FALSE(trackDAO.verifyRemainingTracks(
            {mixxx::FileInfo(libraryDir.path())}, &cancel));
    EXPECT_EQ(0, changedSpy.count());
    QSqlQuery query(dbConnection());
    ASSERT_TRUE(query.exec(
            "SELECT COUNT(*) FROM track_locations WHERE needs_verification=1"));
    ASSERT_TRUE(query.next());
    EXPECT_EQ(2, query.value(0).toInt());
}

TEST_F(TrackDAOTest, deletingHistoryPlaylistsUpdatesPlayCounter) {
    const TrackPointer pTrack = getOrAddTrackByLocation(
            getTestDir().filePath(QStringLiteral("id3-test-data/cover-test-png.mp3")));
    ASSERT_TRUE(pTrack);
    const TrackId trackId = pTrack->getId();
    ASSERT_TRUE(trackId.isValid());

    PlaylistDAO& playlistDao = internalCollection()->getPlaylistDAO();
    const int historyId = playlistDao.createPlaylist(
            QStringLiteral("history"), PlaylistDAO::PLHT_SET_LOG);
    ASSERT_NE(kInvalidPlaylistId, historyId);
    ASSERT_TRUE(playlistDao.appendTrackToPlaylist(trackId, historyId));

    QSqlQuery query(dbConnection());
    ASSERT_TRUE(query.prepare("UPDATE library SET timesplayed=1 WHERE id=:id"));
    query.bindValue(":id", trackId.toVariant());
    ASSERT_TRUE(query.exec());

    ASSERT_TRUE(playlistDao.deletePlaylists(QStringList{QString::number(historyId)}));

    ASSERT_TRUE(query.prepare("SELECT timesplayed FROM library WHERE id=:id"));
    query.bindValue(":id", trackId.toVariant());
    ASSERT_TRUE(query.exec());
    ASSERT_TRUE(query.next());
    EXPECT_EQ(0, query.value(0).toInt());
}

#ifndef MIXXX_DEBUG_ASSERTIONS_FATAL
// Failed queries trigger a debug assertion
TEST_F(TrackDAOTest, getOrAddTrackWhenInsertFails) {
    const QString location = getTestDir().filePath(
            QStringLiteral("id3-test-data/cover-test-png.mp3"));

    QSqlQuery query(dbConnection());
    ASSERT_TRUE(query.exec(QStringLiteral(
            "CREATE TRIGGER reject_insert BEFORE INSERT ON library "
            "BEGIN SELECT RAISE(ABORT, 'rejected by test'); END")));

    const auto addTrack = [&] {
        EXPECT_EQ(nullptr, getOrAddTrackByLocation(location));
    };
    MIXXX_ASSERT_NO_DEADLOCK(addTrack);
    addTrack();

    // Neither the cache nor the database must contain any leftovers
    EXPECT_TRUE(GlobalTrackCacheLocker().isEmpty());
    EXPECT_TRUE(internalCollection()->getTrackDAO().getAllTrackLocations().isEmpty());

    // Adding the same file succeeds as soon as the database accepts it
    ASSERT_TRUE(query.exec(QStringLiteral("DROP TRIGGER reject_insert")));
    const TrackPointer pTrack = getOrAddTrackByLocation(location);
    ASSERT_TRUE(pTrack);
    EXPECT_TRUE(pTrack->getId().isValid());
    EXPECT_FALSE(pTrack->getTitle().isEmpty());
}
#endif
TEST_F(TrackDAOTest, purgeRemovesMp3SeekIndex) {
    const QDir cacheDir(getTestDataDir().filePath("mp3seekindex"));
    ASSERT_TRUE(cacheDir.mkpath("."));
    mixxx::Mp3SeekIndexCache::configure(cacheDir.path());

    QList<TrackRef> trackRefs;
    QStringList indexFilePaths;
    for (const auto& fileName : {QStringLiteral("a.mp3"), QStringLiteral("b.mp3")}) {
        const mixxx::FileInfo fileInfo(getTestDataDir(), fileName);
        mixxxtest::copyFile(getTestDir().filePath("id3-test-data/cover-test-vbr.mp3"),
                fileInfo.location());
        const TrackPointer pTrack = getOrAddTrackByLocation(fileInfo.location());
        ASSERT_TRUE(pTrack);
        trackRefs.append(TrackRef::fromFileInfo(fileInfo, pTrack->getId()));
        indexFilePaths.append(cacheDir.filePath(QString::fromLatin1(
                QCryptographicHash::hash(
                        fileInfo.location().toUtf8(), QCryptographicHash::Sha1)
                        .toHex())));
        QFile file(indexFilePaths.last());
        ASSERT_TRUE(file.open(QIODevice::WriteOnly));
    }

    trackCollectionManager()->purgeTracks({trackRefs.first()});
    QThreadPool::globalInstance()->waitForDone();
    mixxx::Mp3SeekIndexCache::configure(QString());

    EXPECT_FALSE(QFile::exists(indexFilePaths.first()));
    EXPECT_TRUE(QFile::exists(indexFilePaths.last()));
}
