#include "library/playlisttablemodel.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <QSqlQuery>
#include <algorithm>
#include <memory>
#include <random>
#include <vector>

#include "library/basetrackcache.h"
#include "library/dao/trackschema.h"
#include "test/librarytest.h"

using ::testing::ElementsAre;
using ::testing::IsEmpty;

namespace {

constexpr int kNumTracks = 40;

struct Entry {
    int position;
    int track;

    bool operator==(const Entry& other) const {
        return position == other.position && track == other.track;
    }
    bool operator<(const Entry& other) const {
        return position < other.position;
    }
};

void PrintTo(const Entry& entry, std::ostream* os) {
    *os << entry.position << ':' << entry.track;
}

using Entries = std::vector<Entry>;

/// Straightforward reference implementations that apply one track after
/// the other.
void moveOne(Entries* pEntries, int oldPosition, int newPosition) {
    for (auto& entry : *pEntries) {
        if (entry.position == oldPosition) {
            entry.position = newPosition;
        } else if (entry.position > oldPosition && entry.position <= newPosition) {
            --entry.position;
        } else if (entry.position < oldPosition && entry.position >= newPosition) {
            ++entry.position;
        }
    }
    std::sort(pEntries->begin(), pEntries->end());
}

void moveOneByOne(Entries* pEntries, std::vector<int> rows, int destRow) {
    // Moving up: insert the last one first, in front of the destination
    // Moving down: insert the first one first, in front of the destination
    const int numRows = static_cast<int>(pEntries->size());
    const int count = static_cast<int>(rows.size());
    for (int i = 0; i < count; ++i) {
        if (destRow < rows.front()) {
            moveOne(pEntries,
                    pEntries->at(rows.back()).position,
                    pEntries->at(destRow).position);
            // The remaining rows before the moved one have been shifted
            rows.pop_back();
            for (auto& row : rows) {
                ++row;
            }
        } else {
            const int newPosition = destRow < numRows
                    ? pEntries->at(destRow).position - 1
                    : pEntries->back().position;
            moveOne(pEntries, pEntries->at(rows.front()).position, newPosition);
            rows.erase(rows.begin());
            for (auto& row : rows) {
                --row;
            }
        }
    }
}

void removeOneByOne(Entries* pEntries, const std::vector<int>& rows) {
    for (auto it = rows.crbegin(); it != rows.crend(); ++it) {
        pEntries->erase(pEntries->begin() + *it);
        for (std::size_t i = *it; i < pEntries->size(); ++i) {
            --pEntries->at(i).position;
        }
    }
}

void insertOneByOne(Entries* pEntries, const std::vector<int>& tracks, int position) {
    for (const int track : tracks) {
        for (auto& entry : *pEntries) {
            if (entry.position >= position) {
                ++entry.position;
            }
        }
        pEntries->push_back({position, track});
        std::sort(pEntries->begin(), pEntries->end());
        ++position;
    }
}

} // namespace

class PlaylistTableModelTest : public LibraryTest {
  protected:
    PlaylistTableModelTest() {
        QSqlQuery query(dbConnection());
        for (int i = 0; i < kNumTracks; ++i) {
            EXPECT_TRUE(query.exec(QStringLiteral("INSERT INTO library (mixxx_deleted) VALUES (0)")));
            m_trackIds.append(TrackId(query.lastInsertId()));
        }
        EXPECT_TRUE(query.exec(QStringLiteral(
                "CREATE TEMPORARY VIEW library_cache_view AS "
                "SELECT library.id, library.artist, library.coverart_digest "
                "FROM library")));
        internalCollection()->connectTrackSource(
                QSharedPointer<BaseTrackCache>::create(internalCollection(),
                        QStringLiteral("library_cache_view"),
                        LIBRARYTABLE_ID,
                        QStringList{LIBRARYTABLE_ID,
                                LIBRARYTABLE_ARTIST,
                                LIBRARYTABLE_COVERART_DIGEST},
                        QStringList{LIBRARYTABLE_ARTIST},
                        true));
        m_pModel = std::make_unique<PlaylistTableModel>(
                nullptr, trackCollectionManager(), "test");
    }
    ~PlaylistTableModelTest() override {
        m_pModel.reset();
        internalCollection()->disconnectTrackSource();
    }

    PlaylistDAO& dao() const {
        return internalCollection()->getPlaylistDAO();
    }

    /// Creates a playlist and shows it in the model
    int createPlaylist(const Entries& entries,
            PlaylistDAO::HiddenType type = PlaylistDAO::PLHT_NOT_HIDDEN) {
        const int playlistId = dao().createPlaylist(
                QStringLiteral("playlist%1").arg(++m_numPlaylists), type);
        fillPlaylist(playlistId, entries);
        return playlistId;
    }

    void fillPlaylist(int playlistId, const Entries& entries) {
        QList<TrackId> trackIds;
        for (const auto& entry : entries) {
            trackIds.append(m_trackIds.at(entry.track));
        }
        ASSERT_TRUE(dao().appendTracksToPlaylist(trackIds, playlistId));
        // Set the positions from the last to the first one, because gaps
        // move the tracks to higher positions.
        QSqlQuery query(dbConnection());
        for (int i = static_cast<int>(entries.size()); i > 0; --i) {
            ASSERT_TRUE(query.exec(QStringLiteral(
                    "UPDATE PlaylistTracks SET position=%1 "
                    "WHERE position=%2 AND playlist_id=%3")
                            .arg(QString::number(entries.at(i - 1).position),
                                    QString::number(i),
                                    QString::number(playlistId))));
        }
        m_pModel->selectPlaylist(playlistId);
        m_pModel->select();
    }

    Entries readPlaylist(int playlistId) const {
        Entries entries;
        QSqlQuery query(dbConnection());
        EXPECT_TRUE(query.exec(QStringLiteral(
                "SELECT position, track_id FROM PlaylistTracks "
                "WHERE playlist_id=%1 ORDER BY position")
                        .arg(playlistId)));
        while (query.next()) {
            entries.push_back({query.value(0).toInt(),
                    static_cast<int>(m_trackIds.indexOf(TrackId(query.value(1))))});
        }
        return entries;
    }

    QModelIndexList indices(const std::vector<int>& rows) const {
        QModelIndexList list;
        for (const int row : rows) {
            list.append(m_pModel->index(row, 0));
        }
        return list;
    }

    QList<TrackId> m_trackIds;
    std::unique_ptr<PlaylistTableModel> m_pModel;
    int m_numPlaylists{0};
    std::mt19937 m_random{42};

    int random(int min, int max) {
        return std::uniform_int_distribution<int>(min, max)(m_random);
    }

    Entries randomEntries(bool gaps) {
        Entries entries;
        int position = 0;
        // Few different tracks, to have many duplicates
        const int maxTrack = random(0, kNumTracks - 1);
        for (int i = random(2, 30); i > 0; --i) {
            position += gaps && random(0, 2) == 0 ? random(2, 4) : 1;
            entries.push_back({position, random(0, maxTrack)});
        }
        return entries;
    }

    std::vector<int> randomRows(int numRows) {
        std::vector<int> rows;
        for (int row = 0; row < numRows; ++row) {
            if (random(0, 2) == 0) {
                rows.push_back(row);
            }
        }
        if (rows.empty()) {
            rows.push_back(random(0, numRows - 1));
        }
        return rows;
    }
};

TEST_F(PlaylistTableModelTest, MoveNonContiguousSelection) {
    const Entries entries = {{1, 0}, {2, 1}, {3, 2}, {4, 3}, {5, 1}, {6, 5}};
    int moved = 0;
    int firstTrackChanged = 0;
    QObject::connect(&dao(), &PlaylistDAO::tracksMoved, [&moved](const QSet<int>&) {
        ++moved;
    });
    QObject::connect(m_pModel.get(),
            &PlaylistTableModel::firstTrackChanged,
            [&firstTrackChanged] {
                ++firstTrackChanged;
            });

    // To the top. The second track is in the playlist twice.
    int playlistId = createPlaylist(entries);
    m_pModel->moveTracks(indices({2, 4}), m_pModel->index(0, 0));
    EXPECT_THAT(readPlaylist(playlistId),
            ElementsAre(Entry{1, 2},
                    Entry{2, 1},
                    Entry{3, 0},
                    Entry{4, 1},
                    Entry{5, 3},
                    Entry{6, 5}));
    EXPECT_EQ(moved, 1);
    EXPECT_EQ(firstTrackChanged, 1);

    // Up
    playlistId = createPlaylist(entries);
    m_pModel->moveTracks(indices({3, 5}), m_pModel->index(1, 0));
    EXPECT_THAT(readPlaylist(playlistId),
            ElementsAre(Entry{1, 0},
                    Entry{2, 3},
                    Entry{3, 5},
                    Entry{4, 1},
                    Entry{5, 2},
                    Entry{6, 1}));
    EXPECT_EQ(moved, 2);
    EXPECT_EQ(firstTrackChanged, 1);

    // Down
    playlistId = createPlaylist(entries);
    m_pModel->moveTracks(indices({0, 2}), m_pModel->index(4, 0));
    EXPECT_THAT(readPlaylist(playlistId),
            ElementsAre(Entry{1, 1},
                    Entry{2, 3},
                    Entry{3, 0},
                    Entry{4, 2},
                    Entry{5, 1},
                    Entry{6, 5}));
    EXPECT_EQ(moved, 3);
    EXPECT_EQ(firstTrackChanged, 2);

    // To the bottom
    playlistId = createPlaylist(entries);
    m_pModel->moveTracks(indices({1, 3}), m_pModel->index(6, 0));
    EXPECT_THAT(readPlaylist(playlistId),
            ElementsAre(Entry{1, 0},
                    Entry{2, 2},
                    Entry{3, 1},
                    Entry{4, 5},
                    Entry{5, 1},
                    Entry{6, 3}));
    EXPECT_EQ(moved, 4);
    EXPECT_EQ(firstTrackChanged, 2);
}

TEST_F(PlaylistTableModelTest, MoveMatchesOneByOne) {
    for (int i = 0; i < 300; ++i) {
        Entries entries = randomEntries(i % 2 == 0);
        const int numRows = static_cast<int>(entries.size());
        const int playlistId = createPlaylist(entries);
        const auto rows = randomRows(numRows);
        // In front of or behind the selection
        int destRow = random(rows.back() + 1, numRows);
        if (rows.front() > 0 && random(0, 1) == 0) {
            destRow = random(0, rows.front() - 1);
        }

        m_pModel->moveTracks(indices(rows), m_pModel->index(destRow, 0));
        moveOneByOne(&entries, rows, destRow);
        ASSERT_EQ(readPlaylist(playlistId), entries) << "iteration " << i;
        ASSERT_EQ(m_pModel->rowCount(), numRows);
    }
}

TEST_F(PlaylistTableModelTest, RemoveMatchesOneByOne) {
    std::vector<Entry> removed;
    std::vector<int> contentChanged;
    int tracksRemoved = 0;
    QObject::connect(&dao(),
            &PlaylistDAO::trackRemoved,
            [&](int, TrackId trackId, int position) {
                removed.push_back({position, static_cast<int>(m_trackIds.indexOf(trackId))});
            });
    QObject::connect(&dao(),
            &PlaylistDAO::playlistContentChanged,
            [&](const QSet<int>& playlistIds) {
                contentChanged.insert(contentChanged.end(),
                        playlistIds.cbegin(),
                        playlistIds.cend());
            });
    QObject::connect(&dao(), &PlaylistDAO::tracksRemoved, [&](const QSet<int>&) {
        ++tracksRemoved;
    });

    for (int i = 0; i < 300; ++i) {
        Entries entries = randomEntries(i % 2 == 0);
        const int playlistId = createPlaylist(entries);
        const auto rows = randomRows(static_cast<int>(entries.size()));
        std::vector<Entry> expectedRemoved;
        for (auto it = rows.crbegin(); it != rows.crend(); ++it) {
            expectedRemoved.push_back(entries.at(*it));
        }

        removed.clear();
        contentChanged.clear();
        tracksRemoved = 0;
        // The order of the selection must not matter
        auto selection = rows;
        std::shuffle(selection.begin(), selection.end(), m_random);
        m_pModel->removeTracks(indices(selection));
        removeOneByOne(&entries, rows);

        ASSERT_EQ(readPlaylist(playlistId), entries) << "iteration " << i;
        ASSERT_EQ(removed, expectedRemoved) << "iteration " << i;
        ASSERT_THAT(contentChanged, ElementsAre(playlistId));
        ASSERT_EQ(tracksRemoved, 1);
        for (const auto& entry : expectedRemoved) {
            ASSERT_FALSE(dao().isTrackInPlaylist(m_trackIds.at(entry.track), playlistId));
        }
    }
}

TEST_F(PlaylistTableModelTest, InsertMatchesOneByOne) {
    std::vector<Entry> added;
    QObject::connect(&dao(),
            &PlaylistDAO::trackAdded,
            [&](int, TrackId trackId, int position) {
                added.push_back({position, static_cast<int>(m_trackIds.indexOf(trackId))});
            });

    for (int i = 0; i < 100; ++i) {
        Entries entries = randomEntries(i % 2 == 0);
        const int playlistId = createPlaylist(entries);
        std::vector<int> tracks;
        QList<TrackId> trackIds;
        for (int j = random(1, 10); j > 0; --j) {
            tracks.push_back(random(0, kNumTracks - 1));
            trackIds.append(m_trackIds.at(tracks.back()));
        }
        const int position = entries.at(random(0, static_cast<int>(entries.size()) - 1)).position;
        std::vector<Entry> expectedAdded;
        for (const int track : tracks) {
            expectedAdded.push_back(
                    {position + static_cast<int>(expectedAdded.size()), track});
        }

        added.clear();
        ASSERT_EQ(dao().insertTracksIntoPlaylist(trackIds, playlistId, position),
                trackIds.size());
        insertOneByOne(&entries, tracks, position);
        ASSERT_EQ(readPlaylist(playlistId), entries) << "iteration " << i;
        ASSERT_EQ(added, expectedAdded) << "iteration " << i;
    }
}

TEST_F(PlaylistTableModelTest, InsertSkipsInvalidTracks) {
    const int playlistId = createPlaylist({{1, 0}, {2, 1}});
    EXPECT_EQ(dao().insertTracksIntoPlaylist(
                      {m_trackIds.at(2), TrackId(), m_trackIds.at(3)}, playlistId, 2),
            2);
    EXPECT_THAT(readPlaylist(playlistId),
            ElementsAre(Entry{1, 0}, Entry{2, 2}, Entry{3, 3}, Entry{4, 1}));
}

TEST_F(PlaylistTableModelTest, LockedPlaylistIsNotModified) {
    const Entries entries = {{1, 0}, {2, 1}, {3, 2}};
    const int playlistId = createPlaylist(entries);
    ASSERT_TRUE(dao().setPlaylistLocked(playlistId, true));
    m_pModel->removeTracks(indices({0, 2}));
    EXPECT_EQ(readPlaylist(playlistId), entries);
}

TEST_F(PlaylistTableModelTest, OtherPlaylistsAreNotModified) {
    const Entries entries = {{1, 0}, {2, 1}, {3, 2}, {4, 3}};
    const int otherPlaylistId = createPlaylist(entries);
    createPlaylist(entries);
    m_pModel->moveTracks(indices({2, 3}), m_pModel->index(0, 0));
    m_pModel->shuffleTracks({}, QModelIndex());
    m_pModel->removeTracks(indices({0, 2}));
    EXPECT_EQ(readPlaylist(otherPlaylistId), entries);
}

TEST_F(PlaylistTableModelTest, RemoveFromAutoDjQueue) {
    const int autoDjId = dao().createPlaylist(
            QStringLiteral(AUTODJ_TABLE), PlaylistDAO::PLHT_AUTO_DJ);
    ASSERT_NE(autoDjId, kInvalidPlaylistId);
    fillPlaylist(autoDjId, {{1, 0}, {2, 1}, {3, 0}, {4, 2}});
    int firstTrackChanged = 0;
    QObject::connect(m_pModel.get(),
            &PlaylistTableModel::firstTrackChanged,
            [&firstTrackChanged] {
                ++firstTrackChanged;
            });
    m_pModel->removeTracks(indices({1, 3}));
    EXPECT_EQ(firstTrackChanged, 0);
    EXPECT_THAT(readPlaylist(autoDjId), ElementsAre(Entry{1, 0}, Entry{2, 0}));
    m_pModel->removeTracks(indices({0, 1}));
    EXPECT_EQ(firstTrackChanged, 1);
    EXPECT_THAT(readPlaylist(autoDjId), IsEmpty());
}

TEST_F(PlaylistTableModelTest, RemoveFromHistoryUpdatesPlayCounter) {
    // The first track has been played three times
    const int historyId = createPlaylist(
            {{1, 0}, {2, 1}, {3, 0}, {4, 2}, {5, 0}}, PlaylistDAO::PLHT_SET_LOG);
    QSqlQuery query(dbConnection());
    ASSERT_TRUE(query.exec(QStringLiteral("UPDATE library SET timesplayed=9")));

    m_pModel->removeTracks(indices({0, 1, 4}));
    EXPECT_THAT(readPlaylist(historyId), ElementsAre(Entry{1, 0}, Entry{2, 2}));

    const auto timesPlayed = [&](int track) {
        EXPECT_TRUE(query.exec(QStringLiteral("SELECT timesplayed FROM library WHERE id=%1")
                        .arg(m_trackIds.at(track).toString())));
        EXPECT_TRUE(query.next());
        return query.value(0).toInt();
    };
    EXPECT_EQ(timesPlayed(0), 1);
    EXPECT_EQ(timesPlayed(1), 0);
    // not removed
    EXPECT_EQ(timesPlayed(2), 9);
}

TEST_F(PlaylistTableModelTest, ShuffleSelectionOnly) {
    for (int i = 0; i < 100; ++i) {
        const Entries entries = randomEntries(i % 2 == 0);
        const int playlistId = createPlaylist(entries);
        auto rows = randomRows(static_cast<int>(entries.size()));
        if (rows.size() < 2) {
            // Would shuffle all tracks
            continue;
        }
        // Must stay in place, because it is already loaded in a deck
        const int excludedRow = rows.front();
        m_pModel->shuffleTracks(indices(rows), m_pModel->index(excludedRow, 0));
        rows.erase(rows.begin());

        const Entries shuffled = readPlaylist(playlistId);
        ASSERT_EQ(shuffled.size(), entries.size());
        std::vector<int> tracksBefore;
        std::vector<int> tracksAfter;
        for (std::size_t row = 0; row < entries.size(); ++row) {
            // Gaps are preserved
            ASSERT_EQ(shuffled[row].position, entries[row].position);
            if (std::find(rows.cbegin(), rows.cend(), static_cast<int>(row)) == rows.cend()) {
                ASSERT_EQ(shuffled[row].track, entries[row].track);
            } else {
                tracksBefore.push_back(entries[row].track);
                tracksAfter.push_back(shuffled[row].track);
            }
        }
        std::sort(tracksBefore.begin(), tracksBefore.end());
        std::sort(tracksAfter.begin(), tracksAfter.end());
        ASSERT_EQ(tracksAfter, tracksBefore);
    }
}

TEST_F(PlaylistTableModelTest, ShuffleKeepsDuplicatesApart) {
    // Every track is in the playlist only once, except the first one.
    Entries entries;
    for (int track = 0; track < kNumTracks; ++track) {
        entries.push_back({track + 1, track});
    }
    entries.push_back({kNumTracks + 1, 0});
    const int numTracks = static_cast<int>(entries.size());
    const int playlistId = createPlaylist(entries);

    // Without taking care of duplicates almost half of the shuffled
    // playlists would have both less than a quarter of the playlist apart.
    int numTooClose = 0;
    constexpr int kNumShuffles = 200;
    for (int i = 0; i < kNumShuffles; ++i) {
        m_pModel->shuffleTracks({}, QModelIndex());
        std::vector<int> positions;
        for (const auto& entry : readPlaylist(playlistId)) {
            if (entry.track == 0) {
                positions.push_back(entry.position);
            }
        }
        ASSERT_EQ(positions.size(), 2U);
        const int distance = positions.back() - positions.front();
        if (std::min(distance, numTracks - distance) <= numTracks / 4) {
            ++numTooClose;
        }
    }
    EXPECT_LT(numTooClose, kNumShuffles / 10);
}
