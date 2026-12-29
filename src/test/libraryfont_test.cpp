#include <gtest/gtest.h>

#include <QApplication>
#include <QHeaderView>
#include <QSignalSpy>

#include "control/controlindicatortimer.h"
#include "effects/effectsmanager.h"
#include "engine/enginemixer.h"
#include "library/coverartcache.h"
#include "library/library.h"
#include "library/trackcollectionmanager.h"
#include "mixer/playerinfo.h"
#include "mixer/playermanager.h"
#include "preferences/dialog/dlgpreflibrary.h"
#include "recording/recordingmanager.h"
#include "soundio/soundmanager.h"
#include "test/mixxxdbtest.h"
#include "test/soundsourceproviderregistration.h"
#include "track/track.h"
#include "widget/wlibrary.h"
#include "widget/wlibrarytableview.h"

namespace {

void deleteTrack(Track* pTrack) {
    // Delete track objects directly in unit tests with
    // no main event loop
    delete pTrack;
};

} // namespace

class LibraryFontTest : public MixxxDbTest, SoundSourceProviderRegistration {
  protected:
    LibraryFontTest()
            : MixxxDbTest(true) {
    }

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
        m_pPlayerManager->addConfiguredDecks();
        PlayerInfo::create();
        m_pEffectsManager->setup();

        const auto dbConnection = mixxx::DbConnectionPooled(dbConnectionPooler());
        ASSERT_TRUE(MixxxDb::initDatabaseSchema(dbConnection));
        m_pTrackCollectionManager = std::make_unique<TrackCollectionManager>(
                nullptr,
                m_pConfig,
                dbConnectionPooler(),
                deleteTrack);
        m_pRecordingManager = std::make_shared<RecordingManager>(m_pConfig, m_pEngine.get());
        m_pLibrary = std::make_shared<Library>(
                nullptr,
                m_pConfig,
                dbConnectionPooler(),
                m_pTrackCollectionManager.get(),
                m_pPlayerManager.get(),
                m_pRecordingManager.get());
        createLibraryWidget();
        m_pDlgPrefLibrary = std::make_unique<DlgPrefLibrary>(nullptr, m_pConfig, m_pLibrary);
    }

    ~LibraryFontTest() override {
        m_pDlgPrefLibrary.reset();
        m_pLibraryWidget.reset();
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

    /// Like loading a skin
    void createLibraryWidget() {
        m_pLibraryWidget.reset();
        m_pLibraryWidget = std::make_unique<WLibrary>(nullptr);
        m_pLibrary->bindLibraryWidget(m_pLibraryWidget.get(), nullptr);
    }

    static QFont largeFont() {
        QFont font = QApplication::font();
        font.setPointSizeF(font.pointSizeF() * 2);
        return font;
    }

    /// Checks what the tables really use, not only what the library stores
    void expectAllTablesHave(const QFont& font, int rowHeight) {
        const auto tables = m_pLibraryWidget->findChildren<WLibraryTableView*>();
        // Tracks, Auto DJ, Recording, Analyze, Missing, Hidden
        EXPECT_GE(tables.size(), 6);
        for (const auto* pTable : tables) {
            EXPECT_EQ(pTable->font().family(), font.family());
            EXPECT_DOUBLE_EQ(pTable->font().pointSizeF(), font.pointSizeF());
            EXPECT_EQ(pTable->verticalHeader()->minimumSectionSize(),
                    QFontMetrics(font).height());
            EXPECT_EQ(pTable->verticalHeader()->defaultSectionSize(), rowHeight);
        }
    }

    std::shared_ptr<EffectsManager> m_pEffectsManager;
    std::shared_ptr<mixxx::ControlIndicatorTimer> m_pControlIndicatorTimer;
    std::shared_ptr<EngineMixer> m_pEngine;
    std::shared_ptr<SoundManager> m_pSoundManager;
    std::shared_ptr<PlayerManager> m_pPlayerManager;
    std::unique_ptr<TrackCollectionManager> m_pTrackCollectionManager;
    std::shared_ptr<RecordingManager> m_pRecordingManager;
    std::shared_ptr<Library> m_pLibrary;
    std::unique_ptr<WLibrary> m_pLibraryWidget;
    std::unique_ptr<DlgPrefLibrary> m_pDlgPrefLibrary;
};

TEST_F(LibraryFontTest, OpenAndClosePreferencesKeepsFont) {
    const QFont font = m_pLibrary->getTrackTableFont();
    const int rowHeight = m_pLibrary->getTrackTableRowHeight();
    expectAllTablesHave(font, rowHeight);

    QSignalSpy spy(m_pLibrary.get(), &Library::setTrackTableFont);
    m_pDlgPrefLibrary->slotUpdate();
    m_pDlgPrefLibrary->slotCancel();
    m_pDlgPrefLibrary->slotHide();
    EXPECT_EQ(spy.count(), 0);
    expectAllTablesHave(font, rowHeight);
}

TEST_F(LibraryFontTest, CancelRestoresFontAndRowHeight) {
    const QFont font = m_pLibrary->getTrackTableFont();
    const int rowHeight = m_pLibrary->getTrackTableRowHeight();

    m_pLibrary->setFont(largeFont());
    EXPECT_GT(m_pLibrary->getTrackTableRowHeight(), rowHeight);
    expectAllTablesHave(largeFont(), m_pLibrary->getTrackTableRowHeight());

    m_pDlgPrefLibrary->slotCancel();
    expectAllTablesHave(font, rowHeight);

    // Only the row height changed
    m_pLibrary->setRowHeight(rowHeight * 3);
    expectAllTablesHave(font, rowHeight * 3);
    m_pDlgPrefLibrary->slotCancel();
    expectAllTablesHave(font, rowHeight);
}

TEST_F(LibraryFontTest, ApplyAndResetToDefaults) {
    m_pLibrary->setFont(largeFont());
    const int rowHeight = m_pLibrary->getTrackTableRowHeight();
    m_pDlgPrefLibrary->slotUpdate();
    m_pDlgPrefLibrary->slotApply();
    m_pDlgPrefLibrary->slotHide();
    expectAllTablesHave(largeFont(), rowHeight);

    m_pDlgPrefLibrary->slotResetToDefaults();
    expectAllTablesHave(QApplication::font(), m_pLibrary->getTrackTableRowHeight());
}

TEST_F(LibraryFontTest, NewTablesGetCurrentFont) {
    m_pLibrary->setFont(largeFont());
    const int rowHeight = m_pLibrary->getTrackTableRowHeight();
    createLibraryWidget();
    expectAllTablesHave(largeFont(), rowHeight);
    // Applying the same font again must not be needed
    m_pLibrary->setFont(largeFont());
    expectAllTablesHave(largeFont(), rowHeight);
}
