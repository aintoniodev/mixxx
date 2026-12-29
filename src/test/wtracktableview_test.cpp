#include "widget/wtracktableview.h"

#include <gtest/gtest.h>

#include <QGuiApplication>
#include <QHeaderView>
#include <QItemSelectionModel>
#include <QScrollBar>
#include <QSet>
#include <QSignalSpy>
#include <QSqlQuery>
#include <QTest>
#include <algorithm>
#include <memory>

#include "control/controlindicatortimer.h"
#include "control/controlobject.h"
#include "database/mixxxdb.h"
#include "effects/effectsmanager.h"
#include "engine/enginemixer.h"
#include "library/coverartcache.h"
#include "library/library.h"
#include "library/librarytablemodel.h"
#include "library/playlisttablemodel.h"
#include "library/trackcollection.h"
#include "library/trackcollectionmanager.h"
#include "mixer/playerinfo.h"
#include "mixer/playermanager.h"
#include "recording/recordingmanager.h"
#include "soundio/soundmanager.h"
#include "test/mixxxdbtest.h"
#include "test/soundsourceproviderregistration.h"
#include "track/track.h"
#include "util/time.h"

namespace {

constexpr int kNumTracks = 60;

void deleteTrack(Track* pTrack) {
    // Delete track objects directly in unit tests with
    // no main event loop
    delete pTrack;
};

} // namespace

/// Tests restoring the selection in a real view on top of real track models.
/// The library contains the tracks 1..kNumTracks. Sorting by title orders them
/// by id, sorting by artist shuffles them.
class WTrackTableViewTest : public MixxxDbTest, SoundSourceProviderRegistration {
  protected:
    WTrackTableViewTest()
            : MixxxDbTest(true),
              m_guiTick(ConfigKey("[App]", "gui_tick_50ms_period_s")) {
    }

    void SetUp() override {
        // Library depends on all of these, see also PlayerManagerTest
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
        m_pEngine->registerNonEngineChannelSoundIO(m_pSoundManager.get());
        CoverArtCache::createInstance();
        m_pPlayerManager = std::make_shared<PlayerManager>(m_pConfig,
                m_pSoundManager.get(),
                m_pEffectsManager.get(),
                m_pEngine.get());
        m_pPlayerManager->addConfiguredDecks();
        PlayerInfo::create();
        m_pEffectsManager->setup();

        ASSERT_TRUE(MixxxDb::initDatabaseSchema(
                mixxx::DbConnectionPooled(dbConnectionPooler())));
        m_pTrackCollectionManager = std::make_unique<TrackCollectionManager>(
                nullptr,
                m_pConfig,
                dbConnectionPooler(),
                deleteTrack);
        addTracks();
        m_pRecordingManager = std::make_shared<RecordingManager>(m_pConfig, m_pEngine.get());
        m_pLibrary = std::make_shared<Library>(
                nullptr,
                m_pConfig,
                dbConnectionPooler(),
                m_pTrackCollectionManager.get(),
                m_pPlayerManager.get(),
                m_pRecordingManager.get());

        m_pView = std::make_unique<WTrackTableView>(
                nullptr, m_pConfig, m_pLibrary.get(), 1.0);
        m_pView->resize(800, 300);
    }

    ~WTrackTableViewTest() override {
        // The view saves the header state in the model
        m_pView.reset();
        m_pModel.reset();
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

    virtual void addTracks() {
        QSqlQuery query(m_pTrackCollectionManager->internalCollection()->database());
        for (int i = 1; i <= kNumTracks; ++i) {
            ASSERT_TRUE(query.exec(QStringLiteral(
                    "INSERT INTO track_locations (id,location,filename,directory,"
                    "filesize,fs_deleted,needs_verification) "
                    "VALUES (%1,'/none/%1.mp3','%1.mp3','/none',1,0,0)")
                            .arg(i)));
            ASSERT_TRUE(query.exec(QStringLiteral(
                    "INSERT INTO library (id,location,title,artist,mixxx_deleted) "
                    "VALUES (%1,%1,'%2 %3','%4',0)")
                            .arg(i)
                            .arg(i, 5, 10, QChar('0'))
                            .arg(i % 3 == 0 ? "third" : "other")
                            .arg((i * 37) % 61, 5, 10, QChar('0'))));
        }
    }

    void loadLibrary() {
        auto pModel = std::make_unique<LibraryTableModel>(
                nullptr, m_pTrackCollectionManager.get(), "mixxx.test.library");
        pModel->select();
        load(std::move(pModel));
    }

    void loadPlaylist(const QList<TrackId>& trackIds) {
        PlaylistDAO& playlistDao =
                m_pTrackCollectionManager->internalCollection()->getPlaylistDAO();
        const int playlistId = playlistDao.createPlaylist("test");
        ASSERT_TRUE(playlistDao.appendTracksToPlaylist(trackIds, playlistId));
        auto pModel = std::make_unique<PlaylistTableModel>(
                nullptr, m_pTrackCollectionManager.get(), "mixxx.test.playlist");
        pModel->selectPlaylist(playlistId);
        pModel->select();
        load(std::move(pModel));
    }

    void load(std::unique_ptr<BaseSqlTableModel> pModel) {
        m_pView->loadTrackModel(pModel.get());
        m_pModel = std::move(pModel);
        m_pView->show();
        sort("title", Qt::AscendingOrder);
    }

    void sort(const QString& column, Qt::SortOrder order) {
        m_pView->horizontalHeader()->setSortIndicator(m_pModel->fieldIndex(column), order);
    }

    QItemSelectionModel* selection() const {
        return m_pView->selectionModel();
    }

    /// Selects the rows like a user who Ctrl+clicks them
    void selectRows(const QList<int>& rows) {
        selection()->clear();
        for (int row : rows) {
            selection()->setCurrentIndex(
                    m_pModel->index(row, m_pModel->fieldIndex(QStringLiteral("title"))),
                    QItemSelectionModel::Select | QItemSelectionModel::Rows);
        }
    }

    QSet<int> selectedRows() const {
        QSet<int> rows;
        for (int row = 0; row < m_pModel->rowCount(); ++row) {
            if (selection()->isRowSelected(row, QModelIndex())) {
                rows.insert(row);
            }
        }
        EXPECT_EQ(rows.size(), selection()->selectedRows().size());
        return rows;
    }

    QSet<int> rowsOf(const QList<TrackId>& trackIds) const {
        QSet<int> rows;
        for (const auto& trackId : trackIds) {
            const auto trackRows = m_pModel->getTrackRows(trackId);
            for (int row : trackRows) {
                rows.insert(row);
            }
        }
        return rows;
    }

    QSet<int> selectedPositions() const {
        const auto positions = m_pModel->getSelectedPositions(selection()->selectedRows());
        return QSet<int>(positions.begin(), positions.end());
    }

    void shiftClick(int row) {
        const QModelIndex index =
                m_pModel->index(row, m_pModel->fieldIndex(QStringLiteral("title")));
        m_pView->scrollTo(index);
        QTest::mouseClick(m_pView->viewport(),
                Qt::LeftButton,
                Qt::ShiftModifier,
                m_pView->visualRect(index).center());
        releaseShift();
    }

    /// QTableView::selectRow() extends the selection while Shift is pressed
    void releaseShift() {
        QTest::keyRelease(m_pView.get(), Qt::Key_Shift);
        ASSERT_EQ(Qt::NoModifier, QGuiApplication::keyboardModifiers());
    }

    void expectRowVisible(int row) const {
        const QRect rect = m_pView->visualRect(m_pModel->index(row, m_pView->columnAt(0)));
        EXPECT_TRUE(m_pView->viewport()->rect().intersects(rect)) << "row " << row;
    }

    static QSet<int> range(int first, int last) {
        QSet<int> rows;
        for (int row = first; row <= last; ++row) {
            rows.insert(row);
        }
        return rows;
    }

    static QList<TrackId> ids(const QList<int>& values) {
        QList<TrackId> trackIds;
        for (int value : values) {
            trackIds.append(TrackId(QVariant(value)));
        }
        return trackIds;
    }

    ControlObject m_guiTick;
    std::shared_ptr<EffectsManager> m_pEffectsManager;
    std::shared_ptr<mixxx::ControlIndicatorTimer> m_pControlIndicatorTimer;
    std::shared_ptr<EngineMixer> m_pEngine;
    std::shared_ptr<SoundManager> m_pSoundManager;
    std::shared_ptr<PlayerManager> m_pPlayerManager;
    std::unique_ptr<TrackCollectionManager> m_pTrackCollectionManager;
    std::shared_ptr<RecordingManager> m_pRecordingManager;
    std::shared_ptr<Library> m_pLibrary;
    std::unique_ptr<BaseSqlTableModel> m_pModel;
    std::unique_ptr<WTrackTableView> m_pView;
};

TEST_F(WTrackTableViewTest, SortKeepsSelectedTracks) {
    loadLibrary();
    ASSERT_EQ(kNumTracks, m_pModel->rowCount());
    const int titleColumn = m_pModel->fieldIndex(QStringLiteral("title"));

    const QList<QList<int>> selections = {
            {7},
            {0, 1, 2, 3, 4},
            {4, 3, 2, 1, 0},
            {59, 3, 17, 18, 40, 2},
            range(0, kNumTracks - 1).values()};
    for (const auto& rows : selections) {
        sort("title", Qt::AscendingOrder);
        selectRows(rows);
        const QList<TrackId> trackIds = m_pView->getSelectedTrackIds();
        ASSERT_EQ(rows.size(), trackIds.size());

        for (const auto& [column, order] :
                {std::pair{"artist", Qt::AscendingOrder},
                        std::pair{"artist", Qt::DescendingOrder},
                        std::pair{"title", Qt::DescendingOrder},
                        std::pair{"title", Qt::AscendingOrder}}) {
            sort(column, order);
            const QSet<int> expected = rowsOf(trackIds);
            EXPECT_EQ(expected, selectedRows());
            // The first selected row is focused, in the same column as before
            const int firstRow = *std::min_element(expected.begin(), expected.end());
            EXPECT_EQ(m_pModel->index(firstRow, titleColumn), m_pView->currentIndex());
            expectRowVisible(firstRow);
        }
    }
}

TEST_F(WTrackTableViewTest, SortEmptySelectionAndEmptyModel) {
    loadLibrary();
    selection()->clear();
    sort("artist", Qt::AscendingOrder);
    EXPECT_TRUE(selectedRows().isEmpty());
    EXPECT_FALSE(m_pView->currentIndex().isValid());

    selectRows({1, 2, 3});
    m_pView->onSearch("matches nothing");
    ASSERT_EQ(0, m_pModel->rowCount());
    EXPECT_FALSE(selection()->hasSelection());
    sort("title", Qt::DescendingOrder);
    EXPECT_FALSE(selection()->hasSelection());
    EXPECT_FALSE(m_pView->currentIndex().isValid());
}

// Shift+click and Shift+Up/Down replace the rows of the most recent select()
// call. All other rows that have been restored must remain selected.
TEST_F(WTrackTableViewTest, ShiftClickAfterSortExtendsSelection) {
    loadLibrary();
    selectRows({10, 11, 12, 20, 21, 30});
    sort("title", Qt::DescendingOrder);
    // 29, 38, 39, 47, 48, 49
    const QSet<int> restored = selectedRows();
    ASSERT_EQ(QSet<int>({29, 38, 39, 47, 48, 49}), restored);
    ASSERT_EQ(29, m_pView->currentIndex().row());

    shiftClick(32);
    EXPECT_EQ((range(29, 32) + QSet<int>{38, 39, 47, 48}), selectedRows());
    EXPECT_EQ(32, m_pView->currentIndex().row());
}

TEST_F(WTrackTableViewTest, SetSelectedTracksEqualsSelectingOneByOne) {
    loadLibrary();
    sort("artist", Qt::AscendingOrder);
    const QList<QList<int>> selections = {
            {5},
            {1, 2, 3, 4, 5, 6},
            {6, 5, 4, 3, 2, 1},
            {40, 7, 7, 23, 60, 1, 7},
            {38, 10, 43, 53, 10}, // rows 2, 3, 4, 8, 3
            {12, 999, 13, 1000},  // not in the model
            {999},
            {}};
    for (const auto& values : selections) {
        const QList<TrackId> trackIds = ids(values);
        selectRows({15, 16});
        for (const auto& trackId : trackIds) {
            m_pView->setSelectedTracks({trackId});
        }
        const QSet<int> expected = selectedRows();
        const QList<TrackId> expectedTrackIds = m_pView->getSelectedTrackIds();
        EXPECT_EQ((rowsOf(trackIds) + QSet<int>{15, 16}), expected);
        const QModelIndex expectedIndex = m_pView->currentIndex();
        shiftClick(18);
        const QSet<int> expectedExtended = selectedRows();

        selectRows({15, 16});
        m_pView->setSelectedTracks(trackIds);
        EXPECT_EQ(expected, selectedRows());
        // The order matters, e.g. when adding the tracks to Auto DJ
        EXPECT_EQ(expectedTrackIds, m_pView->getSelectedTrackIds());
        EXPECT_EQ(expectedIndex, m_pView->currentIndex());
        shiftClick(18);
        EXPECT_EQ(expectedExtended, selectedRows());
    }
}

TEST_F(WTrackTableViewTest, SearchKeepsRemainingTracks) {
    loadLibrary();
    // Row n is track n + 1, every third track matches
    selectRows({0, 1, 2, 3, 4, 5, 30, 32});
    m_pView->onSearch("third");
    ASSERT_EQ(kNumTracks / 3, m_pModel->rowCount());
    EXPECT_EQ(rowsOf(ids({3, 6, 33})), selectedRows());

    m_pView->onSearch("");
    ASSERT_EQ(kNumTracks, m_pModel->rowCount());
    EXPECT_EQ(rowsOf(ids({3, 6, 33})), selectedRows());
}

TEST_F(WTrackTableViewTest, SortPlaylistKeepsSelectedPositions) {
    // Contains tracks more than once
    loadPlaylist(ids({9, 5, 5, 1, 7, 5, 3, 9, 2, 5}));
    ASSERT_EQ(10, m_pModel->rowCount());
    sort("position", Qt::AscendingOrder);

    // Only one occurrence of 5 and of 9, plus others
    selectRows({5, 7, 3, 4});
    const QSet<int> positions = selectedPositions();
    ASSERT_EQ(QSet<int>({4, 5, 6, 8}), positions);
    for (const auto order : {Qt::DescendingOrder, Qt::AscendingOrder}) {
        for (const auto& column : {"title", "position"}) {
            sort(column, order);
            EXPECT_EQ(positions, selectedPositions());
            EXPECT_TRUE(selection()->isSelected(m_pView->currentIndex()));
        }
    }

    // Moves the selection to the top and selects it there
    m_pView->moveRows({3, 4, 5, 7}, 0);
    EXPECT_EQ(range(0, 3), selectedRows());
    sort("position", Qt::DescendingOrder);
    EXPECT_EQ(range(6, 9), selectedRows());
}

// The selected tracks are added to Auto DJ or dropped on a deck in the order
// that is returned by the view.
TEST_F(WTrackTableViewTest, SortPlaylistKeepsOrderOfSelectedTracks) {
    loadPlaylist(ids({1, 2, 3, 4, 5, 6, 7, 8}));
    sort("position", Qt::AscendingOrder);
    selectRows({1, 2, 3, 6});
    ASSERT_EQ(ids({2, 3, 4, 7}), m_pView->getSelectedTrackIds());
    sort("position", Qt::DescendingOrder);
    EXPECT_EQ(ids({2, 3, 4, 7}), m_pView->getSelectedTrackIds());
}

TEST_F(WTrackTableViewTest, SortReportsSelection) {
    loadLibrary();
    m_pLibrary->setEditMetadataSelectedClick(true);
    mixxx::Time::setTestMode(true);
    mixxx::Time::setTestElapsedTime(mixxx::Duration::fromSeconds(10));

    QSignalSpy spy(m_pView.get(), &WTrackTableView::trackSelected);
    const auto tick = [this](int seconds) {
        mixxx::Time::setTestElapsedTime(mixxx::Duration::fromSeconds(seconds));
        m_guiTick.set(seconds);
    };

    // Multiple tracks: no track is reported and clicking doesn't edit
    selectRows({3, 4, 5});
    sort("artist", Qt::AscendingOrder);
    tick(20);
    ASSERT_EQ(1, spy.size());
    EXPECT_FALSE(spy.takeFirst().at(0).value<TrackPointer>());
    EXPECT_FALSE(m_pView->editTriggers().testFlag(QAbstractItemView::SelectedClicked));

    // A single track is reported
    m_pView->selectRow(8);
    const TrackId trackId = m_pView->getCurrentTrackId();
    sort("artist", Qt::DescendingOrder);
    tick(30);
    ASSERT_EQ(1, spy.size());
    const auto pTrack = spy.takeFirst().at(0).value<TrackPointer>();
    ASSERT_TRUE(pTrack);
    EXPECT_EQ(trackId, pTrack->getId());
    EXPECT_TRUE(m_pView->editTriggers().testFlag(QAbstractItemView::SelectedClicked));
    mixxx::Time::setTestMode(false);
}
