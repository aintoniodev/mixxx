#include <gtest/gtest.h>

#ifdef __SQLITE3__
#include <sqlite3.h>
#endif // __SQLITE3__

#include <QAction>
#include <QApplication>
#include <QFile>
#include <QMenu>
#include <QSqlDriver>
#include <QSqlError>
#include <QSqlQuery>
#include <QTemporaryDir>
#include <QTimer>
#include <utility>

#include "control/controlindicatortimer.h"
#include "database/mixxxdb.h"
#include "effects/effectsmanager.h"
#include "engine/enginemixer.h"
#include "library/baseexternallibraryfeature.h"
#include "library/basetrackcache.h"
#include "library/coverartcache.h"
#include "library/itunes/itunesplaylistmodel.h"
#include "library/library.h"
#include "library/trackcollection.h"
#include "library/trackcollectionmanager.h"
#include "library/treeitem.h"
#include "library/treeitemmodel.h"
#include "mixer/playerinfo.h"
#include "mixer/playermanager.h"
#include "recording/recordingmanager.h"
#include "soundio/soundmanager.h"
#include "test/mixxxdbtest.h"
#include "test/soundsourceproviderregistration.h"
#include "track/globaltrackcache.h"
#include "track/track.h"
#include "util/db/dbconnection.h"
#include "util/db/sqltransaction.h"

namespace {

const QString kPlaylistName = QStringLiteral("External Playlist");

void deleteTrack(Track* pTrack) {
    // Delete track objects directly in unit tests with
    // no main event loop
    delete pTrack;
}

/// Reads the playlists from the iTunes tables
class ExternalFeature : public BaseExternalLibraryFeature {
  public:
    ExternalFeature(Library* pLibrary, UserSettingsPointer pConfig)
            : BaseExternalLibraryFeature(pLibrary, pConfig, QStringLiteral("itunes")) {
        m_trackSource = QSharedPointer<BaseTrackCache>::create(
                pLibrary->trackCollectionManager()->internalCollection(),
                QStringLiteral("itunes_library"),
                QStringLiteral("id"),
                QStringList{"id", "artist", "title", "album", "year", "genre", "location", "bpm"},
                QStringList{"title"},
                false);
        auto pRootItem = TreeItem::newRoot(this);
        pRootItem->appendChild(kPlaylistName, kPlaylistName);
        m_sidebarModel.setRootItem(std::move(pRootItem));
    }

    QVariant title() override {
        return QStringLiteral("External");
    }
    TreeItemModel* sidebarModel() const override {
        return const_cast<TreeItemModel*>(&m_sidebarModel);
    }
    void activate() override {
    }

    /// Opens the context menu of the playlist and triggers an action
    void triggerAction(const QString& text) {
        bool triggered = false;
        QTimer::singleShot(0, this, [&] {
            auto* pMenu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
            ASSERT_NE(nullptr, pMenu);
            const auto actions = pMenu->actions();
            for (auto* pAction : actions) {
                if (pAction->text() == text) {
                    pAction->trigger();
                    triggered = true;
                }
            }
            pMenu->close();
        });
        onRightClickChild(QPoint(), m_sidebarModel.index(0, 0));
        ASSERT_TRUE(triggered);
    }

  protected:
    std::unique_ptr<BaseSqlTableModel> createPlaylistModelForPlaylist(
            const QVariant& data) override {
        m_trackSource->buildIndex();
        auto pModel = std::make_unique<ITunesPlaylistModel>(
                this, m_pLibrary->trackCollectionManager(), m_trackSource);
        pModel->setPlaylist(data.toString());
        return pModel;
    }

  private:
    TreeItemModel m_sidebarModel;
    QSharedPointer<BaseTrackCache> m_trackSource;
};

#ifdef __SQLITE3__
/// Counts the commits of a connection and optionally rejects one of them
class CommitHook {
  public:
    explicit CommitHook(const QSqlDatabase& database)
            : m_pHandle(*static_cast<sqlite3* const*>(database.driver()->handle().constData())) {
        sqlite3_commit_hook(m_pHandle, &CommitHook::onCommit, this);
    }
    ~CommitHook() {
        sqlite3_commit_hook(m_pHandle, nullptr, nullptr);
    }

    int commits = 0;
    bool rejectNext = false;

  private:
    static int onCommit(void* pUserData) {
        auto* pThis = static_cast<CommitHook*>(pUserData);
        ++pThis->commits;
        return std::exchange(pThis->rejectNext, false) ? 1 : 0;
    }

    sqlite3* const m_pHandle;
};
#endif // __SQLITE3__

} // namespace

class ExternalLibraryImportTest : public MixxxDbTest, SoundSourceProviderRegistration {
  protected:
    void SetUp() override {
        const auto pChannelHandleFactory = std::make_shared<ChannelHandleFactory>();
        m_pEffectsManager = std::make_shared<EffectsManager>(config(), pChannelHandleFactory);
        m_pEngine = std::make_shared<EngineMixer>(config(),
                "[Master]",
                m_pEffectsManager.get(),
                pChannelHandleFactory,
                true);
        m_pSoundManager = std::make_shared<SoundManager>(config(), m_pEngine.get());
        m_pControlIndicatorTimer = std::make_shared<mixxx::ControlIndicatorTimer>(nullptr);
        m_pEngine->registerNonEngineChannelSoundIO(m_pSoundManager.get());
        CoverArtCache::createInstance();
        m_pPlayerManager = std::make_shared<PlayerManager>(config(),
                m_pSoundManager.get(),
                m_pEffectsManager.get(),
                m_pEngine.get());
        PlayerInfo::create();
        ASSERT_TRUE(MixxxDb::initDatabaseSchema(database()));
        m_pTrackCollectionManager = std::make_unique<TrackCollectionManager>(
                nullptr, config(), dbConnectionPooler(), deleteTrack);
        m_pRecordingManager = std::make_shared<RecordingManager>(config(), m_pEngine.get());
        m_pLibrary = std::make_shared<Library>(nullptr,
                config(),
                dbConnectionPooler(),
                m_pTrackCollectionManager.get(),
                m_pPlayerManager.get(),
                m_pRecordingManager.get());
        m_pFeature = std::make_unique<ExternalFeature>(m_pLibrary.get(), config());
        ASSERT_TRUE(m_musicDir.isValid());
    }

    void TearDown() override {
        m_pFeature.reset();
        m_pSoundManager.reset();
        m_pPlayerManager.reset();
        PlayerInfo::destroy();
        m_pLibrary.reset();
        m_pRecordingManager.reset();
        m_pEngine.reset();
        m_pEffectsManager.reset();
        m_pTrackCollectionManager.reset();
        m_pControlIndicatorTimer.reset();
        CoverArtCache::destroy();
    }

    QSqlDatabase database() const {
        return mixxx::DbConnectionPooled(dbConnectionPooler());
    }

    QString copyFile(const QString& testFile, const QString& name) const {
        const QString location = m_musicDir.filePath(name);
        mixxxtest::copyFile(
                getTestDir().filePath(QStringLiteral("id3-test-data/") + testFile), location);
        return mixxx::FileInfo(location).location();
    }
    QString newTrackWithCover(const QString& name) const {
        return copyFile(QStringLiteral("cover-test-png.mp3"), name);
    }
    QString newTrackWithoutCover(const QString& name) const {
        return copyFile(QStringLiteral("artist.mp3"), name);
    }

    TrackId addTrack(const QString& location, const QString& title) const {
        const auto pTrack = m_pTrackCollectionManager->getOrAddTrack(
                TrackRef::fromFilePath(location));
        pTrack->setTitle(title);
        return pTrack->getId();
    }

    void exec(const QString& statement) const {
        QSqlQuery query(database());
        ASSERT_TRUE(query.exec(statement)) << query.lastError().text().toStdString();
    }

    /// Titles in the external library are "Title 1", "Title 2", ...
    void setExternalPlaylist(const QStringList& locations) const {
        exec(QStringLiteral("INSERT INTO itunes_playlists (id, name) VALUES (1, '%1')")
                        .arg(kPlaylistName));
        QStringList uniqueLocations;
        QSqlQuery query(database());
        for (int i = 0; i < locations.size(); ++i) {
            if (!uniqueLocations.contains(locations[i])) {
                uniqueLocations.append(locations[i]);
                const int id = static_cast<int>(uniqueLocations.size());
                query.prepare(
                        "INSERT INTO itunes_library (id, artist, title, album, year, "
                        "genre, location, bpm) VALUES (:id, 'Artist', :title, 'Record', "
                        "'1999', 'Genre', :location, 123)");
                query.bindValue(":id", id);
                query.bindValue(":title", QStringLiteral("Title %1").arg(id));
                query.bindValue(":location", locations[i]);
                ASSERT_TRUE(query.exec());
            }
            exec(QStringLiteral(
                    "INSERT INTO itunes_playlist_tracks "
                    "(playlist_id, track_id, position) VALUES (1, %1, %2)")
                            .arg(QString::number(uniqueLocations.indexOf(locations[i]) + 1),
                                    QString::number(i + 1)));
        }
    }

    /// The titles of all tracks in the most recently created playlist
    QStringList playlistTitles() const {
        return strings(QStringLiteral(
                "SELECT coalesce(title, 'NULL') FROM PlaylistTracks "
                "LEFT JOIN library ON library.id = track_id "
                "WHERE playlist_id = (SELECT max(id) FROM Playlists) ORDER BY position"));
    }

    QStringList strings(const QString& statement) const {
        QStringList result;
        QSqlQuery query(database());
        EXPECT_TRUE(query.exec(statement));
        while (query.next()) {
            result.append(query.value(0).toString());
        }
        return result;
    }

    QTemporaryDir m_musicDir;
    std::shared_ptr<EffectsManager> m_pEffectsManager;
    std::shared_ptr<mixxx::ControlIndicatorTimer> m_pControlIndicatorTimer;
    std::shared_ptr<EngineMixer> m_pEngine;
    std::shared_ptr<SoundManager> m_pSoundManager;
    std::shared_ptr<PlayerManager> m_pPlayerManager;
    std::unique_ptr<TrackCollectionManager> m_pTrackCollectionManager;
    std::shared_ptr<RecordingManager> m_pRecordingManager;
    std::shared_ptr<Library> m_pLibrary;
    std::unique_ptr<ExternalFeature> m_pFeature;
};

TEST_F(ExternalLibraryImportTest, ImportPlaylist) {
    const QString known = newTrackWithCover("known.mp3");
    const QString hidden = newTrackWithCover("hidden.mp3");
    const QString cover = newTrackWithCover("cover.mp3");
    const QString noCover = newTrackWithoutCover("nocover.mp3");
    const QString last = newTrackWithoutCover("last.mp3");
    const QString unsupported = m_musicDir.filePath("unsupported.txt");
    addTrack(known, "Known");
    const TrackId hiddenId = addTrack(hidden, "Hidden");
    ASSERT_TRUE(m_pTrackCollectionManager->hideTracks({hiddenId}));
    setExternalPlaylist({cover, known, noCover, noCover, unsupported, hidden, cover, last});

    m_pFeature->triggerAction("Import as Playlist");

    // Keeps the order and duplicates. Tracks that are already in the library
    // are not modified.
    EXPECT_EQ((QStringList{"Title 1", "Known", "Title 3", "Title 3", "Hidden", "Title 1", "Title 6"}),
            playlistTitles());
    EXPECT_EQ((QStringList{"Hidden"}),
            strings("SELECT title FROM library WHERE mixxx_deleted = 1"));
    EXPECT_EQ((QStringList{"5"}), strings("SELECT count(*) FROM library"));
    EXPECT_EQ((QStringList{"5"}), strings("SELECT count(*) FROM track_locations"));
    // All of the external metadata has been saved
    EXPECT_EQ((QStringList{"Title 1", "Title 3", "Title 6"}),
            strings("SELECT title FROM library WHERE artist = 'Artist' AND album = 'Record' "
                    "AND year = '1999' AND genre = 'Genre' AND bpm = 123 ORDER BY id"));
    EXPECT_TRUE(GlobalTrackCacheLocker().isEmpty());
}

TEST_F(ExternalLibraryImportTest, GuessCoverArtWithExternalAlbum) {
    const QString location = newTrackWithoutCover("track.mp3");
    newTrackWithoutCover("other.mp3");
    // More than one image, i.e. only an image with a matching name is selected
    copyFile("cover_test.jpg", "Record.jpg");
    copyFile("cover_test.jpg", "unrelated.jpg");
    setExternalPlaylist({location});

    m_pFeature->triggerAction("Import as Playlist");

    EXPECT_EQ((QStringList{"Record.jpg"}), strings("SELECT coverart_location FROM library"));
}

TEST_F(ExternalLibraryImportTest, FailedTrackDoesNotAffectOthers) {
    const QStringList locations{newTrackWithCover("a.mp3"),
            newTrackWithCover("b.mp3"),
            newTrackWithCover("c.mp3")};
    setExternalPlaylist(locations);
    exec("CREATE TRIGGER ignore_update BEFORE UPDATE ON library WHEN new.title = 'Title 2' "
         "BEGIN SELECT RAISE(IGNORE); END");

    m_pFeature->triggerAction("Import as Playlist");

    const auto titles = playlistTitles();
    ASSERT_EQ(3, titles.size());
    EXPECT_EQ("Title 1", titles[0]);
    // Added, but without the external metadata
    EXPECT_NE("Title 2", titles[1]);
    EXPECT_NE("NULL", titles[1]);
    EXPECT_EQ("Title 3", titles[2]);
}

#ifdef __SQLITE3__
TEST_F(ExternalLibraryImportTest, NumberOfCommitsDoesNotDependOnNumberOfTracks) {
    QStringList locations;
    for (int i = 0; i < 20; ++i) {
        const QString name = QStringLiteral("%1.mp3").arg(i);
        locations.append(i % 2 ? newTrackWithCover(name) : newTrackWithoutCover(name));
    }
    setExternalPlaylist(locations);

    CommitHook hook(database());
    ASSERT_TRUE(m_pTrackCollectionManager->beginTrackBatch());
    for (const auto& location : std::as_const(locations)) {
        addTrack(location, "Title");
    }
    EXPECT_EQ(0, hook.commits);
    ASSERT_TRUE(m_pTrackCollectionManager->commitTrackBatch());
    EXPECT_EQ(1, hook.commits);
    EXPECT_EQ((QStringList{"20"}),
            strings("SELECT count(*) FROM library WHERE title = 'Title'"));
}

TEST_F(ExternalLibraryImportTest, RetryAfterFailedCommit) {
    const QString known = newTrackWithCover("known.mp3");
    addTrack(known, "Known");
    setExternalPlaylist({newTrackWithCover("a.mp3"),
            known,
            newTrackWithoutCover("b.mp3"),
            newTrackWithCover("c.mp3")});

    CommitHook hook(database());
    int numAdded = 0;
    QObject::connect(m_pTrackCollectionManager->internalCollection(),
            &TrackCollection::tracksAdded,
            m_pFeature.get(),
            [&] {
                // Reject the first commit after a track has been added
                if (numAdded++ == 0) {
                    hook.rejectNext = true;
                }
            });
    m_pFeature->triggerAction("Import as Playlist");
    EXPECT_FALSE(hook.rejectNext);
    // All 3 new tracks have been added again
    EXPECT_EQ(6, numAdded);

    EXPECT_EQ((QStringList{"Title 1", "Known", "Title 3", "Title 4"}), playlistTitles());
    EXPECT_EQ((QStringList{"4"}), strings("SELECT count(*) FROM library"));
    EXPECT_TRUE(GlobalTrackCacheLocker().isEmpty());
}

TEST_F(ExternalLibraryImportTest, FailedCommitResetsIdsOfReferencedTracks) {
    const QString location = newTrackWithCover("a.mp3");
    CommitHook hook(database());
    ASSERT_TRUE(m_pTrackCollectionManager->beginTrackBatch());
    const auto pTrack = m_pTrackCollectionManager->getOrAddTrack(TrackRef::fromFilePath(location));
    ASSERT_TRUE(pTrack);
    ASSERT_TRUE(pTrack->getId().isValid());
    hook.rejectNext = true;
    EXPECT_FALSE(m_pTrackCollectionManager->commitTrackBatch());
    EXPECT_FALSE(pTrack->getId().isValid());
    EXPECT_EQ((QStringList{"0"}), strings("SELECT count(*) FROM library"));
}
#endif // __SQLITE3__

TEST_F(ExternalLibraryImportTest, NoBatchWhileDatabaseIsLocked) {
    const auto timeout = strings("PRAGMA busy_timeout");
    {
        auto otherDatabase = QSqlDatabase::cloneDatabase(database(), "other");
        ASSERT_TRUE(otherDatabase.open());
        SqlTransaction otherTransaction(otherDatabase, SqlTransaction::Mode::Immediate);
        ASSERT_TRUE(otherTransaction);
        EXPECT_FALSE(m_pTrackCollectionManager->beginTrackBatch());
        EXPECT_EQ(timeout, strings("PRAGMA busy_timeout"));
        otherTransaction.rollback();
        otherDatabase.close();
    }
    QSqlDatabase::removeDatabase("other");
    ASSERT_TRUE(m_pTrackCollectionManager->beginTrackBatch());
    EXPECT_EQ(timeout, strings("PRAGMA busy_timeout"));
    EXPECT_TRUE(m_pTrackCollectionManager->commitTrackBatch());
}

TEST_F(ExternalLibraryImportTest, NestedTransactions) {
    exec("CREATE TEMP TABLE t (x INTEGER)");
    {
        SqlTransaction outer(database(), SqlTransaction::Mode::Immediate);
        ASSERT_TRUE(outer);
        {
            SqlTransaction inner(database(), SqlTransaction::Mode::Savepoint);
            exec("INSERT INTO t VALUES (1)");
            EXPECT_TRUE(inner.commit());
        }
        {
            SqlTransaction inner(database(), SqlTransaction::Mode::Savepoint);
            exec("INSERT INTO t VALUES (2)");
            // Rolled back implicitly
        }
        {
            SqlTransaction inner(database(), SqlTransaction::Mode::Savepoint);
            exec("INSERT INTO t VALUES (3)");
            EXPECT_TRUE(inner.commit());
        }
        EXPECT_TRUE(outer.commit());
    }
    EXPECT_EQ((QStringList{"1", "3"}), strings("SELECT x FROM t"));
}
