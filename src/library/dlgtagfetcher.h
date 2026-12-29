#pragma once

#include <QDialog>
#include <QList>
#include <QSet>
#include <future>

#include "library/export/coverartcopyworker.h"
#include "library/ui_dlgtagfetcher.h"
#include "musicbrainz/tagfetcher.h"
#include "track/track_decl.h"
#include "track/trackrecord.h"
#include "util/parented_ptr.h"
#include "widget/wcoverartlabel.h"

class QTreeWidget;
class TrackModel;

/// A dialog box to fetch track metadata from MusicBrainz.
/// Use TrackPointer to load a track into the dialog or
/// QModelIndex along with TrackModel to enable previous and next buttons
/// to switch tracks within the context of the TrackModel.
class DlgTagFetcher : public QDialog, public Ui::DlgTagFetcher {
    Q_OBJECT

  public:
    // TODO: Remove dependency on TrackModel
    explicit DlgTagFetcher(
            UserSettingsPointer pConfig, const TrackModel* pTrackModel = nullptr);
    ~DlgTagFetcher() override = default;

    void init();

  public slots:
    void loadTrack(const TrackPointer& pTrack);
    void loadTrack(const QModelIndex& index);

  signals:
    void next();
    void previous();

  private slots:
    void fetchTagReleases(
            TrackPointer pTrack,
            const QList<mixxx::musicbrainz::TrackRelease>& trackReleases);
    void fetchTagFinished(
            TrackPointer pTrack,
            const QList<mixxx::musicbrainz::TrackRelease>& guessedTrackReleases,
            const QString& whyEmptyMessage);
    void tagSelected();
    void showProgressOfConstantTask(const QString&);
    void setPercentOfEachRecordings(int totalRecordingsFound);
    void showProgressOfRecordingTask();
    void slotNetworkResult(int httpStatus, const QString& app, const QString& message, int code);
    // Called when apply is pressed.
    void slotTrackChanged(TrackId trackId);
    void apply();
    void applyTags();
    void applyCover();
    void retry();
    void quit();
    void reject() override;
    void slotNext();
    void slotPrev();
    void slotCoverFound(
            const QObject* pRequester,
            const CoverInfo& coverInfo,
            const QPixmap& pixmap);
    void slotStartFetchCoverArt(const QUuid& albumReleaseId,
            const QList<QString>& allUrls);
    void slotLoadFetchedCoverArt(const QUuid& albumReleaseId,
            const QByteArray& data);
    void slotCoverArtLinkNotFound();
    void slotWorkerStarted();
    void slotWorkerAskOverwrite(const QString& coverArtAbsolutePath,
            std::promise<CoverArtCopyWorker::OverwriteAnswer>* pPromise);
    void slotWorkerCoverArtCopyFailed(const QString& errorMessage);
    void slotWorkerCoverArtUpdated(const CoverInfoRelative& coverInfo);
    void slotWorkerFinished();

  private:
    // Called on population or changed via buttons Next&Prev.
    void loadTrackInternal(const TrackPointer& pTrack);
    void getCoverArt(const QUuid& albumReleaseId, const QString& url);
    void loadCurrentTrackCover();

    /// Appends rows for releases that are not listed yet. Existing
    /// rows and the current selection remain untouched.
    void addSuggestedTags(
            const QList<mixxx::musicbrainz::TrackRelease>& trackReleases);

    void saveCheckBoxState();

    void loadPixmapToLabel(const QPixmap& pPixmap);

    UserSettingsPointer m_pConfig;

    const TrackModel* const m_pTrackModel;

    TagFetcher m_tagFetcher;

    bool m_isCoverArtCopyWorkerRunning;

    TrackPointer m_pTrack;

    QModelIndex m_currentTrackIndex;

    int m_percentForOneRecording;

    parented_ptr<WCoverArtLabel> m_pWCurrentCoverArtLabel;
    parented_ptr<WCoverArtLabel> m_pWFetchedCoverArtLabel;

    mixxx::TrackRecord m_trackRecord;

    struct Data {
        Data()
                : m_selectedTag(-1) {
        }
        int m_selectedTag;
        QList<mixxx::musicbrainz::TrackRelease> m_tags;
        // Column values of all suggested rows, for deduplication
        QSet<QStringList> m_shownTags;
        // Why the list of suggested tags is incomplete
        QString m_lookupError;
    };
    Data m_data;

    QByteArray m_fetchedCoverArtByteArrays;

    QMap<QString, QPixmap> m_coverCache;

    QScopedPointer<CoverArtCopyWorker> m_pWorker;
};
