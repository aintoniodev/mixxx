#include "library/rekordbox/rekordboxfeature.h"

#include <gtest/gtest.h>

#include <QDir>
#include <QElapsedTimer>
#include <QSqlQuery>
#include <QTemporaryDir>
#include <memory>
#include <vector>

#include "control/controlindicatortimer.h"
#include "database/mixxxdb.h"
#include "effects/effectsmanager.h"
#include "engine/enginemixer.h"
#include "library/coverartcache.h"
#include "library/library.h"
#include "library/trackcollectionmanager.h"
#include "library/treeitem.h"
#include "library/treeitemmodel.h"
#include "mixer/playerinfo.h"
#include "mixer/playermanager.h"
#include "recording/recordingmanager.h"
#include "soundio/soundmanager.h"
#include "test/mixxxdbtest.h"
#include "test/soundsourceproviderregistration.h"
#include "track/track.h"

namespace {

// Only an upper bound that keeps a broken test from running forever
constexpr qint64 kTimeoutMillis = 60000;

void deleteTrack(Track* pTrack) {
    // Delete track objects directly in unit tests with
    // no main event loop
    delete pTrack;
};

// We can't inherit from LibraryTest because that creates a key_notation control object that is also
// created by the Library object itself. The duplicated CO creation causes a debug assert.
class RekordboxFeatureTest : public MixxxDbTest, SoundSourceProviderRegistration {
  protected:
    void SetUp() override {
        auto pChannelHandleFactory = std::make_shared<ChannelHandleFactory>();
        m_pEffectsManager = std::make_shared<EffectsManager>(m_pConfig, pChannelHandleFactory);
        m_pEngine = std::make_shared<EngineMixer>(
                m_pConfig,
                "[Master]",
                m_pEffectsManager.get(),
                pChannelHandleFactory,
                true);
        m_pSoundManager = std::make_shared<SoundManager>(m_pConfig, m_pEngine.get());
        m_pControlIndicatorTimer = std::make_shared<mixxx::ControlIndicatorTimer>(nullptr);
        CoverArtCache::createInstance();
        m_pPlayerManager = std::make_shared<PlayerManager>(m_pConfig,
                m_pSoundManager.get(),
                m_pEffectsManager.get(),
                m_pEngine.get());
        PlayerInfo::create();

        ASSERT_TRUE(MixxxDb::initDatabaseSchema(dbConnection()));
        m_pTrackCollectionManager = std::make_unique<TrackCollectionManager>(
                nullptr,
                m_pConfig,
                dbConnectionPooler(),
                deleteTrack);
        m_pRecordingManager = std::make_shared<RecordingManager>(m_pConfig, m_pEngine.get());
        // The feature is created by the tests
        m_pConfig->setValue(ConfigKey("[Library]", "ShowRekordboxLibrary"), false);
        m_pLibrary = std::make_shared<Library>(
                nullptr,
                m_pConfig,
                dbConnectionPooler(),
                m_pTrackCollectionManager.get(),
                m_pPlayerManager.get(),
                m_pRecordingManager.get());
    }

    ~RekordboxFeatureTest() override {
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

    void createFeature() {
        m_pFeature = std::make_unique<RekordboxFeature>(m_pLibrary.get(), m_pConfig);
    }

    // The export contains 5 tracks and these playlists:
    // "Playlist 1": the tracks 5, 4, 3, 2, 1
    // "Playlist 2": the tracks 2, 2 and 6, which does not exist
    void copyExportTo(const QString& devicePath) {
        const QString exportDir = QDir(devicePath).filePath("PIONEER/rekordbox");
        ASSERT_TRUE(QDir().mkpath(exportDir));
        ASSERT_TRUE(QFile::copy(
                getTestDir().filePath("rekordbox/export.pdb"),
                QDir(exportDir).filePath("export.pdb")));
    }

    void importDevice(const QString& label, const QString& devicePath) {
        TreeItemModel* pSidebar = m_pFeature->sidebarModel();
        std::vector<std::unique_ptr<TreeItem>> items;
        items.push_back(std::make_unique<TreeItem>(label,
                QVariant(QList<QString>{devicePath, "::isRecordboxDevice::"})));
        pSidebar->insertTreeItemRows(std::move(items), 0);

        bool finished = false;
        const auto connection = QObject::connect(m_pFeature.get(),
                &LibraryFeature::showTrackModel,
                m_pFeature.get(),
                [&] { finished = true; });
        m_pFeature->activateChild(pSidebar->index(0, 0));
        QElapsedTimer timer;
        timer.start();
        while (!finished && timer.elapsed() < kTimeoutMillis) {
            application()->processEvents(QEventLoop::AllEvents, 10);
        }
        QObject::disconnect(connection);
        ASSERT_TRUE(finished);
    }

    /// Returns "position:device/Rekordbox id" for each track of a playlist
    QStringList playlistTracks(const QString& playlist) {
        QSqlQuery query(dbConnection());
        query.prepare(
                "SELECT t.position, l.device, l.rb_id "
                "FROM rekordbox_playlists p "
                "JOIN rekordbox_playlist_tracks t ON t.playlist_id=p.id "
                "LEFT JOIN rekordbox_library l ON l.id=t.track_id "
                "WHERE p.name=:name ORDER BY t.id");
        query.bindValue(":name", playlist);
        EXPECT_TRUE(query.exec());
        QStringList tracks;
        while (query.next()) {
            tracks.append(query.value(0).toString() + ':' +
                    query.value(1).toString() + '/' + query.value(2).toString());
        }
        return tracks;
    }

    void expectTrackLookupUsesIndex() {
        QSqlQuery query(dbConnection());
        ASSERT_TRUE(query.exec(
                "EXPLAIN QUERY PLAN SELECT id FROM rekordbox_library "
                "WHERE rb_id=1 AND device='A'"));
        ASSERT_TRUE(query.next());
        const QString plan = query.value("detail").toString();
        EXPECT_TRUE(plan.startsWith("SEARCH")) << qPrintable(plan);
    }

    std::shared_ptr<EffectsManager> m_pEffectsManager;
    std::shared_ptr<mixxx::ControlIndicatorTimer> m_pControlIndicatorTimer;
    std::shared_ptr<EngineMixer> m_pEngine;
    std::shared_ptr<SoundManager> m_pSoundManager;
    std::shared_ptr<PlayerManager> m_pPlayerManager;
    std::unique_ptr<TrackCollectionManager> m_pTrackCollectionManager;
    std::shared_ptr<RecordingManager> m_pRecordingManager;
    std::shared_ptr<Library> m_pLibrary;
    std::unique_ptr<RekordboxFeature> m_pFeature;
};

TEST_F(RekordboxFeatureTest, devicesWithTheSameTrackIds) {
    createFeature();
    QTemporaryDir deviceA;
    QTemporaryDir deviceB;
    copyExportTo(deviceA.path());
    copyExportTo(deviceB.path());
    importDevice("A", deviceA.path());
    importDevice("B", deviceB.path());

    for (const auto& [label, path] : {
                 std::pair{QStringLiteral("A"), deviceA.path()},
                 std::pair{QStringLiteral("B"), deviceB.path()}}) {
        const auto track = [&](int position, int rbId) {
            return QStringLiteral("%1:%2/%3").arg(position).arg(label).arg(rbId);
        };
        EXPECT_EQ(QStringList({track(0, 1), track(1, 2), track(2, 3), track(3, 4), track(4, 5)}),
                playlistTracks(path));
        EXPECT_EQ(QStringList({track(1, 5), track(2, 4), track(3, 3), track(4, 2), track(5, 1)}),
                playlistTracks(path + "-->Playlist 1"));
        EXPECT_EQ(QStringList({track(1, 2), track(2, 2), QStringLiteral("3:/")}),
                playlistTracks(path + "-->Playlist 2"));
    }
    expectTrackLookupUsesIndex();
}

TEST_F(RekordboxFeatureTest, replacesLeftoverTables) {
    // Tables of a previous session that has not been closed properly
    QSqlQuery query(dbConnection());
    ASSERT_TRUE(query.exec(
            "CREATE TABLE rekordbox_library ("
            "id INTEGER PRIMARY KEY AUTOINCREMENT, rb_id INTEGER, device TEXT)"));
    ASSERT_TRUE(query.exec("INSERT INTO rekordbox_library (rb_id, device) VALUES (1, 'A')"));
    query.finish();

    createFeature();
    expectTrackLookupUsesIndex();

    ASSERT_TRUE(query.exec("SELECT COUNT(*) FROM rekordbox_library"));
    ASSERT_TRUE(query.next());
    EXPECT_EQ(0, query.value(0).toInt());
}

} // namespace
