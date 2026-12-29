#include "library/trackprocessing.h"

#include <QThread>

#include "library/trackcollectionmanager.h"
#include "moc_trackprocessing.cpp"
#include "util/logger.h"
#include "util/performancetimer.h"

namespace mixxx {

namespace {

const Logger kLogger("ModalTrackBatchProcessor");

// Limits how long modified tracks are kept in memory before saving them
constexpr auto kMaxPendingDuration = Duration::fromMillis(1000);

/// Collects modified tracks and saves them together.
///
/// The database transaction is started and finished within flush(). It must
/// not be active while the progress dialog processes events, because other
/// code that uses the same database connection might be invoked.
class PendingTracks final {
  public:
    explicit PendingTracks(const TrackCollectionManager* pTrackCollectionManager)
            : m_pTrackCollectionManager(pTrackCollectionManager) {
    }
    PendingTracks(const PendingTracks&) = delete;
    PendingTracks& operator=(const PendingTracks&) = delete;
    ~PendingTracks() {
        flush();
    }

    void add(TrackPointer&& pTrack, bool saveExplicitly) {
        if (m_released.isEmpty() && m_saved.isEmpty()) {
            m_timer.start();
        }
        (saveExplicitly ? m_saved : m_released).append(std::move(pTrack));
    }

    void flushIfNeeded() {
        const auto count = m_released.size() + m_saved.size();
        if (count >= TrackCollectionManager::kMaxTracksPerTransaction ||
                (count > 0 && m_timer.elapsed() >= kMaxPendingDuration)) {
            flush();
        }
    }

  private:
    void flush() {
        m_pTrackCollectionManager->saveTracks(m_saved);
        m_saved.clear();
        m_pTrackCollectionManager->releaseTracks(std::move(m_released));
        m_released.clear();
    }

    const TrackCollectionManager* const m_pTrackCollectionManager;
    QList<TrackPointer> m_saved;
    QList<TrackPointer> m_released;
    PerformanceTimer m_timer;
};

} // anonymous namespace

int ModalTrackBatchProcessor::processTracks(
        const QString& progressLabelText,
        TrackCollectionManager* pTrackCollectionManager,
        TrackPointerIterator* pTrackPointerIterator) {
    DEBUG_ASSERT(pTrackCollectionManager);
    DEBUG_ASSERT(pTrackPointerIterator);
    DEBUG_ASSERT(QThread::currentThread() ==
            pTrackCollectionManager->thread());
    int finishedTrackCount = 0;
    // The total count is initialized with the remaining count
    // before starting the iteration. If this value is unknown
    // we use 0 as the default until an estimation is available
    // (see update below).
    int estimatedTotalCount =
            pTrackPointerIterator->estimateItemsRemaining().value_or(0);
    m_bAborted = false;
    TaskMonitor taskMonitor(
            progressLabelText,
            m_minimumProgressDuration,
            this);
    taskMonitor.registerTask(this);
    // Saves the remaining tracks when leaving this function
    PendingTracks pendingTracks(pTrackCollectionManager);
    while (auto nextTrackPointer = pTrackPointerIterator->nextItem()) {
        auto pTrack = std::move(*nextTrackPointer);
        VERIFY_OR_DEBUG_ASSERT(pTrack) {
            kLogger.warning()
                    << progressLabelText
                    << "failed to load next track for processing";
            continue;
        }
        if (m_bAborted) {
            kLogger.info()
                    << "Aborting"
                    << progressLabelText
                    << "after processing"
                    << finishedTrackCount
                    << "of"
                    << estimatedTotalCount
                    << "track(s)";
            return finishedTrackCount;
        }
        switch (doProcessNextTrack(pTrack)) {
        case ProcessNextTrackResult::AbortProcessing:
            kLogger.info()
                    << progressLabelText
                    << "aborted while processing"
                    << finishedTrackCount + 1
                    << "of"
                    << estimatedTotalCount
                    << "track(s)";
            return finishedTrackCount;
        case ProcessNextTrackResult::ContinueProcessing:
            if (pTrackCollectionManager->canSaveInTransaction(pTrack)) {
                pendingTracks.add(std::move(pTrack), false);
            }
            break;
        case ProcessNextTrackResult::SaveTrackAndContinueProcessing:
            if (pTrackCollectionManager->canSaveInTransaction(pTrack)) {
                pendingTracks.add(std::move(pTrack), true);
            } else {
                pTrackCollectionManager->saveTrack(pTrack);
            }
            break;
        }
        // Drop the reference before processing any events, unless pending
        pTrack.reset();
        pendingTracks.flushIfNeeded();
        ++finishedTrackCount;
        if (finishedTrackCount > estimatedTotalCount) {
            // Update the total count which cannot be less than the
            // number of already finished items plus the estimated number
            // of remaining items.
            auto estimatedRemainingCount =
                    pTrackPointerIterator->estimateItemsRemaining().value_or(0);
            estimatedTotalCount = finishedTrackCount + estimatedRemainingCount;
        }
        DEBUG_ASSERT(finishedTrackCount <= estimatedTotalCount);
        taskMonitor.reportTaskProgress(
                this,
                kPercentageOfCompletionMin +
                        (kPercentageOfCompletionMax -
                                kPercentageOfCompletionMin) *
                                finishedTrackCount /
                                static_cast<PercentageOfCompletion>(
                                        estimatedTotalCount));
    }
    return finishedTrackCount;
}

ModalTrackBatchOperationProcessor::ModalTrackBatchOperationProcessor(
        const TrackPointerOperation* pTrackPointerOperation,
        Mode mode,
        Duration progressGracePeriod,
        QObject* parent)
        : ModalTrackBatchProcessor(progressGracePeriod, parent),
          m_pTrackPointerOperation(pTrackPointerOperation),
          m_mode(mode) {
    DEBUG_ASSERT(m_pTrackPointerOperation);
}

ModalTrackBatchProcessor::ProcessNextTrackResult
ModalTrackBatchOperationProcessor::doProcessNextTrack(
        const TrackPointer& pTrack) {
    m_pTrackPointerOperation->apply(pTrack);
    switch (m_mode) {
    case Mode::Apply:
        return ProcessNextTrackResult::ContinueProcessing;
    case Mode::ApplyAndSave:
        return ProcessNextTrackResult::SaveTrackAndContinueProcessing;
    }
    DEBUG_ASSERT(!"unreachable");
    return ProcessNextTrackResult::AbortProcessing;
}

} // namespace mixxx
