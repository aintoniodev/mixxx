#pragma once

#include "library/dao/dao.h"
#include "track/cue.h"
#include "track/trackid.h"

#define CUE_TABLE "cues"

class Cue;

class CueDAO : public DAO {
  public:
    ~CueDAO() override = default;

    QList<CuePointer> getCuesForTrack(TrackId trackId) const;

    void saveTrackCues(TrackId trackId, const QList<CuePointer>& cueList) const;

    /// The state of a modified cue before it has been saved.
    struct UnsavedCue {
        CuePointer pCue;
        DbId id;
    };
    static QList<UnsavedCue> getUnsavedCues(const QList<CuePointer>& cueList);
    /// Mark the cues as unsaved again after the transaction that
    /// included saveTrackCues() has been rolled back.
    static void restoreUnsavedCues(const QList<UnsavedCue>& unsavedCues);

    bool deleteCuesForTrack(TrackId trackId) const;
    bool deleteCuesForTracks(const QList<TrackId>& trackIds) const;

  private:
    bool saveCue(TrackId trackId, Cue* pCue) const;
};
