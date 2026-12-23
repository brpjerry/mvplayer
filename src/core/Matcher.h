#pragma once

#include "core/Types.h"

#include <QVector>

// One YouTube search result, plus how well its metadata fits a track.
struct YtCandidate {
    QString id;
    QString title;
    QString channel;
    QString channelId;     // UC…
    double duration = 0;
    qint64 views = 0;
    bool verified = false;
    int rank = 0;          // position in the search results

    double score = 0;
    bool trusted = false;  // looks like an official upload
    // The channel is the artist's own by its name (Matcher::isOwnChannel).
    bool ownChannel = false;
    QString rejectReason;  // non-empty: never consider this result
};

namespace Matcher {

// Tracks that by their title cannot have a music video of their own
// (instrumentals, karaoke versions, ...). With the judge running the lookups
// (docs/import-rules-judge.html, Q2) these rules do not apply: the judge
// says what there is nothing to look for, and every track counts as one to
// look up.
bool isNonMvTrack(const TrackInfo &track, QString *why = nullptr);
void setJudgeRunsLookups(bool on);
bool judgeRunsLookups();

// Titles that stand for talk between songs rather than a song: "MC",
// "MC06", "MC5 at <venue>", "Talk 2", "Interview", or such a word as a tag
// at the end ("... (MC)"). The word has to be the whole title: "Talk to Me"
// and "MC Hammer Medley" are songs.
bool isTalkTitle(const QString &title);

// Whether an upload names one of the track's artists, in its title or as its
// channel. Where the sound alone does not settle whose performance a video
// is, an upload that names none of them is not taken for the track's.
bool namesArtist(const TrackInfo &track, const QString &videoTitle, const QString &channel);

// Whether an upload's title carries the track's title, word for word and
// outside brackets. The same song under two titles (the original and its
// English version) has an upload for each, and the title is what tells them
// apart.
bool namesTitle(const TrackInfo &track, const QString &videoTitle);

// Whether the track's title is in an upload's title as whole words ("One" is
// not in "Someone"), or anywhere for a script written without spaces: what a
// whole title scores for (rank), whose "- Topic" channel names the artist
// (C2), and what Replace… listens to first (J1). Looser than namesTitle:
// brackets count, and so does a part of a longer run of such a script.
bool hasTitle(const TrackInfo &track, const QString &videoTitle);

// Whether a channel is the artist's own: the artist's name and nothing else
// but "official", "channel" and the like. "Artist Latino" and "We love
// Artist" are somebody else's.
bool isOwnChannel(const TrackInfo &track, const QString &channel);

// The names a track is credited to: album artist and artists.
QStringList artistNames(const TrackInfo &track);

QStringList searchQueries(const TrackInfo &track);

// False when one of the two is marked as a version the other is not: a live
// take, a remix, a cover, ... (the track by its title or album).
// `artistChannel`: the upload is on the artist's own channel, where a
// synthesised voice credited in the title is not another version.
bool sameVersion(const TrackInfo &track, const QString &videoTitle, bool artistChannel = false);

// Why an upload of this length is not examined for the track, or nothing:
// under half of it (the ninety seconds used as a show's opening, against the
// whole song), or over twice its length or four minutes longer.
QString lengthMismatch(const TrackInfo &track, double seconds);

// Scores every candidate against the track and sorts best-first.
// `knownChannel`: whether a candidate's channel is the artist's own by
// other means than its name (MusicBrainz, the user's approvals).
void rank(const TrackInfo &track, QVector<YtCandidate> &candidates,
          const std::function<bool(const YtCandidate &)> &knownChannel = {});

} // namespace Matcher
