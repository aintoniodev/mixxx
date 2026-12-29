#include <gtest/gtest.h>

#include <QNetworkProxy>
#include <QThreadPool>

#include "library/coverartcache.h"
#include "library/dlgtagfetcher.h"
#include "musicbrainz/tagfetcher.h"
#include "test/mixxxtest.h"
#include "track/track.h"

namespace {

mixxx::musicbrainz::TrackRelease trackRelease(const QString& title) {
    mixxx::musicbrainz::TrackRelease release;
    release.title = title;
    release.albumReleaseId = QUuid::createUuid();
    return release;
}

} // anonymous namespace

// The slots of the dialog are invoked without running the event loop,
// i.e. the lookup that loadTrack() starts never gets beyond fingerprinting.
class DlgTagFetcherTest : public MixxxTest {
  protected:
    DlgTagFetcherTest() {
        // Cover art requests must not leave the machine
        QNetworkProxy::setApplicationProxy(
                QNetworkProxy(QNetworkProxy::HttpProxy, QStringLiteral("127.0.0.1"), 1));
        CoverArtCache::createInstance();
        m_pTrack = Track::newTemporary();
        m_pDialog = std::make_unique<DlgTagFetcher>(config());
        m_pDialog->loadTrack(m_pTrack);
    }

    ~DlgTagFetcherTest() override {
        m_pDialog.reset();
        QThreadPool::globalInstance()->waitForDone();
        CoverArtCache::destroy();
        QNetworkProxy::setApplicationProxy(QNetworkProxy(QNetworkProxy::DefaultProxy));
    }

    void fetchReleases(const QList<mixxx::musicbrainz::TrackRelease>& releases) {
        ASSERT_TRUE(QMetaObject::invokeMethod(m_pDialog.get(),
                "fetchTagReleases",
                Q_ARG(TrackPointer, m_pTrack),
                Q_ARG(QList<mixxx::musicbrainz::TrackRelease>, releases)));
    }

    void invoke(const char* slot) {
        ASSERT_TRUE(QMetaObject::invokeMethod(m_pDialog.get(), slot));
    }

    void finish(const QList<mixxx::musicbrainz::TrackRelease>& releases) {
        ASSERT_TRUE(QMetaObject::invokeMethod(m_pDialog.get(),
                "fetchTagFinished",
                Q_ARG(TrackPointer, m_pTrack),
                Q_ARG(QList<mixxx::musicbrainz::TrackRelease>, releases),
                Q_ARG(QString, QStringLiteral("nothing found"))));
    }

    void fail() {
        ASSERT_TRUE(QMetaObject::invokeMethod(m_pDialog.get(),
                "slotNetworkResult",
                Q_ARG(int, 503),
                Q_ARG(QString, QStringLiteral("MusicBrainz")),
                Q_ARG(QString, QStringLiteral("rate limit")),
                Q_ARG(int, 0)));
    }

    // Titles of all rows, including dividers and the original tags
    QStringList rows() const {
        QStringList titles;
        for (int i = 0; i < m_pDialog->tags->topLevelItemCount(); ++i) {
            titles << m_pDialog->tags->topLevelItem(i)->text(0);
        }
        return titles;
    }

    void select(const QString& title) {
        const auto items = m_pDialog->tags->findItems(title, Qt::MatchExactly);
        ASSERT_EQ(1, items.size());
        m_pDialog->tags->setCurrentItem(items.first());
    }

    TrackPointer m_pTrack;
    std::unique_ptr<DlgTagFetcher> m_pDialog;
};

TEST_F(DlgTagFetcherTest, AppendsReleasesWithoutTouchingTheSelection) {
    fetchReleases({trackRelease(QStringLiteral("A")), trackRelease(QStringLiteral("B"))});
    EXPECT_EQ(nullptr, m_pDialog->tags->currentItem());
    EXPECT_FALSE(m_pDialog->btnApply->isEnabled());

    select(QStringLiteral("B"));
    // Selecting a row looks up the cover art, but must not end the lookup
    EXPECT_TRUE(m_pDialog->findChild<TagFetcher*>()->isFetching());
    const auto* pSelected = m_pDialog->tags->currentItem();

    fetchReleases({trackRelease(QStringLiteral("B")), trackRelease(QStringLiteral("C"))});

    ASSERT_EQ(6, rows().size());
    EXPECT_EQ((QStringList{QStringLiteral("A"), QStringLiteral("B"), QStringLiteral("C")}),
            rows().mid(3));
    EXPECT_EQ(pSelected, m_pDialog->tags->currentItem());
    EXPECT_TRUE(m_pDialog->btnApply->isEnabled());

    invoke("apply");
    EXPECT_EQ(QStringLiteral("B"), m_pTrack->getTitle());
}

TEST_F(DlgTagFetcherTest, KeepsReleasesAfterErrorAndDoesNotRepeatThemOnRetry) {
    const auto releaseA = trackRelease(QStringLiteral("A"));
    fetchReleases({releaseA});
    select(QStringLiteral("A"));
    // A real error only arrives after the lookup has ended
    m_pDialog->findChild<TagFetcher*>()->cancel();
    fail();
    const QStringList rowsBeforeRetry = rows();
    EXPECT_EQ(QStringLiteral("A"), rowsBeforeRetry.last());
    EXPECT_TRUE(m_pDialog->btnRetry->isEnabled());
    EXPECT_TRUE(m_pDialog->btnApply->isEnabled());

    invoke("retry");
    fetchReleases({releaseA, trackRelease(QStringLiteral("B"))});

    EXPECT_EQ(QStringList(rowsBeforeRetry) << QStringLiteral("B"), rows());
    EXPECT_EQ(QStringLiteral("A"), m_pDialog->tags->currentItem()->text(0));
    invoke("apply");
    EXPECT_EQ(QStringLiteral("A"), m_pTrack->getTitle());
}

TEST_F(DlgTagFetcherTest, StartsOverForAnotherTrack) {
    fetchReleases({trackRelease(QStringLiteral("A"))});
    select(QStringLiteral("A"));

    m_pTrack = Track::newTemporary();
    m_pDialog->loadTrack(m_pTrack);
    EXPECT_EQ(2, rows().size());
    EXPECT_FALSE(m_pDialog->btnApply->isEnabled());

    // Known releases of the previous track are listed again
    fetchReleases({trackRelease(QStringLiteral("A"))});
    EXPECT_EQ(QStringLiteral("A"), rows().last());
    EXPECT_EQ(4, rows().size());
}

TEST_F(DlgTagFetcherTest, FinishingKeepsTheRowsAndTheSelection) {
    const auto releaseA = trackRelease(QStringLiteral("A"));
    const auto releaseB = trackRelease(QStringLiteral("B"));
    fetchReleases({releaseB});
    fetchReleases({releaseA});
    select(QStringLiteral("A"));
    const QStringList rowsBefore = rows();

    // All releases are reported again, but in a different order
    finish({releaseA, releaseB});

    EXPECT_EQ(rowsBefore, rows());
    EXPECT_EQ(QStringLiteral("A"), m_pDialog->tags->currentItem()->text(0));
    EXPECT_TRUE(m_pDialog->btnApply->isEnabled());
    EXPECT_FALSE(m_pDialog->btnRetry->isEnabled());
    EXPECT_TRUE(m_pDialog->loadingProgressBar->isHidden());
    invoke("apply");
    EXPECT_EQ(QStringLiteral("A"), m_pTrack->getTitle());
}

TEST_F(DlgTagFetcherTest, ShowsWhyThereAreNoResults) {
    finish({});
    EXPECT_EQ(2, rows().size());
    EXPECT_FALSE(m_pDialog->loadingProgressBar->isHidden());
    EXPECT_EQ(QStringLiteral("nothing found"), m_pDialog->loadingProgressBar->format());
}

TEST_F(DlgTagFetcherTest, CoverArtMessageOfAnotherRowIsNotShownAgain) {
    const QList<mixxx::musicbrainz::TrackRelease> releases = {
            trackRelease(QStringLiteral("A")), trackRelease(QStringLiteral("B"))};
    fetchReleases(releases);
    select(QStringLiteral("A"));
    invoke("slotCoverArtLinkNotFound");
    const QString notFoundMessage = m_pDialog->statusMessage->text();
    EXPECT_FALSE(notFoundMessage.isEmpty());
    // The lookup still owns the progress bar
    EXPECT_FALSE(m_pDialog->loadingProgressBar->isHidden());

    select(QStringLiteral("B"));
    finish(releases);
    EXPECT_NE(notFoundMessage, m_pDialog->statusMessage->text());
}

TEST_F(DlgTagFetcherTest, UnloadingTheTrackEndsTheLookup) {
    fetchReleases({trackRelease(QStringLiteral("A"))});
    m_pDialog->loadTrack(TrackPointer());
    EXPECT_FALSE(m_pDialog->findChild<TagFetcher*>()->isFetching());
    EXPECT_TRUE(rows().isEmpty());
    EXPECT_FALSE(m_pDialog->btnRetry->isEnabled());
    EXPECT_FALSE(m_pDialog->btnApply->isEnabled());
}
