#pragma once

#include "core/Database.h"

#include <QJsonObject>

#include <atomic>

namespace LibraryScanner {

// A music folder that is away: missing, or without any music although it had
// some. A drive that is not mounted looks like either (its mount point is an
// empty folder), and so does a folder that was emptied on purpose. Only the
// user can tell which: until then its tracks are not taken for gone.
struct AwayFolder {
    QString path;
    bool missing = false; // not there at all; otherwise there, without music
    int tracks = 0;       // how many tracks are kept for it
    bool operator==(const AwayFolder &) const = default;
};

struct Result {
    QVector<AwayFolder> away;      // the folders the user has to be asked about
    QStringList bare;              // every folder named that was missing or empty, asked about or not
    QStringList back;              // the folders said to be gone that have music
    QVector<qint64> videosChanged; // videos whose tags were refreshed from their track
    QStringList directories;       // every directory seen, for change watching
    int total = 0;
    int added = 0;
    int changed = 0;
    int removed = 0;               // left the music library (kept, as absent)
    int returned = 0;              // absent tracks whose file is back
    bool unsettled = false;        // some files were still being written; scan again soon
    bool ok = false;
    // For the import log: one entry per file that is new to the library,
    // with what was made of it (queued, skipped by its title, another file of
    // a known recording, a known track at a new place).
    QVector<QJsonObject> events;
};

// Brings the tracks table in line with the music library: every audio file
// under `libraryRoots`, and under `lookupRoots` (the video folders, inside
// them as a rule). Tracks outside every root are kept as absent (their
// videos stay). The scan only ever reads the library; what is written to it
// (the tag editor, TagWriter) it takes in like any change to a file.
//
// The tracks of a root that is away (AwayFolder) stay as they are, unless it
// is one of `saidGone`, or inside one: those the user said are gone.
//
// A file under a lookup root, or on an album asked for
// (Database::lookupAlbums), is looked up (TrackInfo::lookup): identified by
// its sound (AudioPrint), so that a file that was moved, renamed, retagged or
// converted keeps its video and import state, and files that hold the same
// recording share one lookup and one video. Any other file is indexed by its
// tags alone, for the music player (docs/import-rules.html, A12).
Result scan(const QStringList &libraryRoots, const QStringList &lookupRoots, Database &db, const std::atomic<bool> *cancel,
            const QStringList &saidGone = {});

// Whether a folder is missing, or has nothing in it at all.
bool isBare(const QString &dir);

// The files of these tracks were just written (their tags edited): their
// rows take the files' tags as a scan would, at once rather than after
// the few seconds a scan gives a file that is still being written. The
// track keeps its video and import state, the video shows the new tags, and
// a track without a video that has a new title, artist or album is looked
// up again (A10). Only `changed` and `videosChanged` of the result are
// filled.
Result refreshTracks(const QVector<qint64> &trackIds, Database &db);

} // namespace LibraryScanner
