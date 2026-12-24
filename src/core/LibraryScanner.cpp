#include "core/LibraryScanner.h"

#include "core/AudioPrint.h"
#include "core/Matcher.h"
#include "core/TagReader.h"
#include "core/Util.h"

#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QFileInfo>
#include <QMultiHash>
#include <QSet>
#include <QThread>
#include <QThreadPool>

#include <algorithm>
#include <cmath>
#include <optional>

namespace LibraryScanner {

// Drops roots that do not exist or sit inside another root.
QStringList normaliseRoots(const QStringList &roots)
{
    QStringList out;
    for (const QString &r : roots) {
        const QDir d(r);
        if (r.isEmpty() || !d.exists())
            continue;
        const QString abs = d.absolutePath();
        if (!out.contains(abs, pathCase))
            out << abs;
    }
    QStringList top;
    for (const QString &a : out) {
        bool nested = false;
        for (const QString &b : out) {
            // A drive root ("C:/") already ends with the separator.
            const QString prefix = b.endsWith(QLatin1Char('/')) ? b : b + QLatin1Char('/');
            nested |= a != b && a.startsWith(prefix, pathCase);
        }
        if (!nested)
            top << a;
    }
    return top;
}

// Whether `path` lies under one of the (normalized) roots.
bool underAny(const QString &path, const QStringList &roots)
{
    for (const QString &r : roots) {
        const QString prefix = r.endsWith(QLatin1Char('/')) ? r : r + QLatin1Char('/');
        if (path.startsWith(prefix, pathCase))
            return true;
    }
    return false;
}

bool isBare(const QString &dir)
{
    const QDir d(dir);
    return !d.exists() || d.isEmpty(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
}

// Which of the folders named are away (AwayFolder), going by the files the
// walk has `seen` and the known tracks it did not come across, `left`.
// `known`: whether the database has any track at all.
QVector<AwayFolder> awayFolders(QStringList roots, const QSet<QString> &seen, const QVector<TrackInfo> &left, bool known,
                                const QStringList &saidGone, Database &db)
{
    // The outer folders first: one that is away speaks for those inside it.
    std::sort(roots.begin(), roots.end(), [](const QString &a, const QString &b) {
        return a.size() != b.size() ? a.size() < b.size() : a < b;
    });
    QVector<AwayFolder> out;
    QStringList away, there;
    std::optional<QSet<qint64>> untracked; // read when it is needed
    // A track that would be taken for gone, or that was (by an earlier
    // version, or while its folder went away under a scan) and whose video
    // is only waiting to be deleted for it.
    const auto matters = [&](const TrackInfo &t) {
        if (!t.absent)
            return true;
        if (!untracked)
            untracked = db.untrackedVideoIds();
        if (t.videoId > 0)
            return untracked->contains(t.videoId);
        if (t.state != QLatin1String("review"))
            return false;
        const QVector<VideoInfo> waits = db.candidacies(t);
        return std::any_of(waits.begin(), waits.end(), [&](const VideoInfo &v) { return untracked->contains(v.id); });
    };
    for (const QString &root : std::as_const(roots)) {
        const QStringList here{root};
        const auto within = [&root](const QStringList &dirs) { return dirs.contains(root, pathCase) || underAny(root, dirs); };
        if (within(saidGone) || within(away))
            continue;
        const bool music = std::any_of(seen.begin(), seen.end(), [&](const QString &f) { return underAny(f, here); });
        if (music && !isBare(root)) {
            there << root;
            continue;
        }
        AwayFolder a{root, !QDir(root).exists(), 0};
        a.tracks = int(std::count_if(left.begin(), left.end(), [&](const TrackInfo &t) { return underAny(t.path, here) && matters(t); }));
        // With no track to its name it still matters where the folder is
        // the library: missing, or a library read as empty that was not. (A
        // name mistyped, another drive under it.) Inside a folder that was
        // read well there is nothing more to it.
        if (a.tracks > 0 || (!underAny(root, there) && (a.missing || (seen.isEmpty() && known)))) {
            out << a;
            away << root;
        }
    }
    return out;
}

// Two files with the same bytes of audio and the same tags, wherever they are.
QString contentKey(const TrackInfo &t)
{
    return QStringList{QString::number(t.size), QString::number(qRound64(t.duration * 1000)), QString::number(t.discNo),
                       QString::number(t.trackNo), t.title, t.artist, t.album}.join(QChar(0x1f));
}

// The same tags on audio of the same length: a converted copy, when there is
// no fingerprint to compare.
bool sameTags(const TrackInfo &a, const TrackInfo &b)
{
    return a.title == b.title && a.artist == b.artist && a.album == b.album && a.trackNo == b.trackNo
        && a.discNo == b.discNo && std::abs(a.duration - b.duration) <= 2.0;
}

// How far a lookup has come; the further state wins when two files turn out
// to hold the same recording.
int progress(const QString &state)
{
    return state == QLatin1String("done") ? 3 : state == QLatin1String("pending") ? 2
         : state == QLatin1String("failed") ? 1 : 0;
}

// Fingerprints files on a few threads. An entry stays empty when its file
// cannot be decoded.
QVector<AudioPrint::Print> printsOf(const QStringList &files, const std::atomic<bool> *cancel)
{
    QVector<AudioPrint::Print> out(files.size());
    QThreadPool pool;
    pool.setMaxThreadCount(qBound(1, QThread::idealThreadCount() / 2, 4));
    for (int i = 0; i < files.size(); ++i) {
        pool.start([&out, &files, cancel, i] {
            if (!cancel || !cancel->load())
                AudioPrint::ofFile(files[i], &out[i], cancel, nullptr);
        });
    }
    pool.waitForDone();
    return out;
}

constexpr int kPrintBatch = 16; // files fingerprinted between two saves

// A known track whose file changed, moved or was retagged: `t` is the file
// as it is now, `old` the track as the database has it. The track keeps its
// video and import state (A10); new tags can turn a failed lookup into a hit,
// or a title into one the rules skip.
void carryOver(TrackInfo &t, const TrackInfo &old)
{
    t.id = old.id;
    t.recording = old.recording;
    t.videoId = old.videoId;
    t.attempts = old.attempts;
    t.lastAttempt = old.lastAttempt;
    t.state = old.state;
    t.message = old.message;
    t.absent = false;
    if (old.lookup == 2)
        t.lookup = 2; // named by a re-import: stays looked up (H9)
    // Its video was deleted while it was away: to be looked up again.
    if (old.absent && t.state == QLatin1String("done") && t.videoId <= 0) {
        t.state = QStringLiteral("pending");
        t.message.clear();
    }
    const bool retagged = t.title != old.title || t.artist != old.artist
        || t.albumArtist != old.albumArtist || t.album != old.album;
    if (t.state != QLatin1String("done") && retagged) {
        // New tags can turn a failed lookup into a hit.
        QString why;
        const bool nonMv = Matcher::isNonMvTrack(t, &why);
        t.state = nonMv ? QStringLiteral("skipped") : QStringLiteral("pending");
        t.message = nonMv ? why : QString();
    }
}

// A video carries the tags of the best file it belongs to, among `tracks`
// (every file of the video's that is in the music folders): the videos
// whose tags changed with that.
QVector<qint64> syncVideoTags(Database &db, const QList<TrackInfo> &tracks)
{
    QVector<qint64> changed;
    QHash<qint64, TrackInfo> best;
    for (const TrackInfo &t : tracks) {
        if (t.state != QLatin1String("done") || t.videoId <= 0)
            continue;
        const auto b = best.find(t.videoId);
        if (b == best.end())
            best.insert(t.videoId, t);
        else if (betterSource(t, *b))
            *b = t;
    }
    for (const TrackInfo &t : std::as_const(best)) {
        auto v = db.video(t.videoId);
        if (!v || (v->title == t.title && v->artist == t.artist && v->albumArtist == t.albumArtist && v->album == t.album
                   && v->genre == t.genre && v->year == t.year && v->trackNo == t.trackNo && v->tags == t.tags))
            continue;
        v->title = t.title;
        v->artist = t.artist;
        v->albumArtist = t.albumArtist;
        v->album = t.album;
        v->genre = t.genre;
        v->year = t.year;
        v->trackNo = t.trackNo;
        v->tags = t.tags;
        db.updateVideoTags(*v);
        changed << v->id;
    }
    return changed;
}

Result scan(const QStringList &libraryRoots, const QStringList &lookupRoots, Database &db, const std::atomic<bool> *cancel,
            const QStringList &saidGone)
{
    Result res;
    const QStringList roots = normaliseRoots(libraryRoots + lookupRoots);
    const QStringList lookupDirs = normaliseRoots(lookupRoots);
    QSet<QString> lookupAlbums;
    for (const Database::AlbumKey &a : db.lookupAlbums())
        lookupAlbums.insert(Database::albumKey(a.albumArtist, a.album));
    // A12: looked up (1) under a video folder or on an album asked for;
    // indexed by its tags alone (0) otherwise. A track a re-import named (2)
    // is looked up from then on, wherever it is (H9).
    const auto lookupOf = [&](const TrackInfo &t, int before) {
        if (before == 2)
            return 2;
        return underAny(t.path, lookupDirs) || lookupAlbums.contains(Database::albumKey(t.albumArtist, t.album)) ? 1 : 0;
    };
    const QHash<QString, TrackInfo> known = db.tracksByPath();
    const QStringList &exts = TagReader::audioExtensions();
    const auto cancelled = [cancel] { return cancel && cancel->load(); };
    QSet<QString> dirs;
    QSet<QString> seen;
    QVector<TrackInfo> fresh;
    QHash<qint64, TrackInfo> current; // tracks in the library, as the database has them now

    const auto note = [&](const TrackInfo &t, const QString &what, const QString &why, const QJsonObject &more = {}) {
        QJsonObject e{
            {QStringLiteral("event"), QStringLiteral("track")},
            {QStringLiteral("what"), what},
            {QStringLiteral("trackId"), t.id},
            {QStringLiteral("recording"), t.recording},
            {QStringLiteral("track"), t.title},
            {QStringLiteral("artist"), t.artist},
            {QStringLiteral("album"), t.album},
            {QStringLiteral("path"), t.path},
            {QStringLiteral("state"), t.state},
            {QStringLiteral("reason"), why},
        };
        for (auto it = more.begin(); it != more.end(); ++it)
            e.insert(it.key(), it.value());
        res.events << e;
    };
    const auto save = [&](TrackInfo &t) {
        if (!db.upsertTrack(t))
            return false;
        current.insert(t.id, t);
        return true;
    };

    // A known track whose file changed or moved: it keeps its video and
    // import state, the tags are refreshed.
    const auto refresh = [&](TrackInfo &t, const TrackInfo &old) {
        carryOver(t, old);
        if (save(t))
            ++res.changed;
    };

    for (const QString &root : roots) {
        const QDir rootDir(root);
        dirs.insert(rootDir.absolutePath());

        QDirIterator it(rootDir.absolutePath(), QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot,
                        QDirIterator::Subdirectories | QDirIterator::FollowSymlinks);
        while (it.hasNext()) {
            if (cancelled())
                return res;
            const QFileInfo fi = it.nextFileInfo();
            if (fi.isDir()) {
                dirs.insert(fi.absoluteFilePath());
                continue;
            }
            if (fi.fileName().startsWith(QLatin1Char('.')) || !exts.contains(fi.suffix().toLower()))
                continue;

            const QString path = fi.absoluteFilePath();
            const qint64 mtime = fi.lastModified().toSecsSinceEpoch();
            const qint64 size = fi.size();
            seen.insert(path);
            ++res.total;

            const auto old = known.constFind(path);
            if (old != known.constEnd() && old->mtime == mtime && old->size == size) {
                const int want = lookupOf(*old, old->lookup);
                if (old->absent) {
                    // Its folder is part of the library again: the track is
                    // back with its video and all that was found out.
                    TrackInfo t = *old;
                    t.lookup = want;
                    refresh(t, *old);
                    ++res.returned;
                    note(t, QStringLiteral("returned"), QStringLiteral("back in the music library: keeps its video and state"));
                    continue;
                }
                if (old->lookup != want) {
                    // Its folder was ticked or its album asked for (A13), or
                    // the other way round; what was found out stays either way.
                    TrackInfo t = *old;
                    t.lookup = want;
                    if (want > 0 && t.recording <= 0 && t.attempts == 0 && t.state == QLatin1String("pending")) {
                        // Looked at like a file just found (A2–A4).
                        QString why;
                        if (Matcher::isNonMvTrack(t, &why)) {
                            t.state = QStringLiteral("skipped");
                            t.message = why;
                        }
                    }
                    if (save(t)) {
                        ++res.changed;
                        note(t, want > 0 ? QStringLiteral("lookup") : QStringLiteral("indexed"),
                             want > 0 ? QStringLiteral("now in a video folder or on an album asked for: to be looked up")
                                  : QStringLiteral("in no video folder and on no album asked for anymore: indexed, not looked up"));
                        continue;
                    }
                }
                // Skipped for its title or its length by a rule that has
                // changed since (a "TV size" track): looked up after all
                // (A9). Talk between songs is skipped by its sound as well,
                // which the lookup settles. In judge mode no rule skips, so
                // every rule's skip is asked once (Q5); the judge's own
                // skips stand until the tags change (Q4).
                const bool judged = old->message.startsWith(QLatin1String("the judge"));
                if (want > 0 && old->state == QLatin1String("skipped") && !judged && !Matcher::isNonMvTrack(*old)
                    && (Matcher::judgeRunsLookups() || !Matcher::isTalkTitle(old->title))) {
                    TrackInfo t = *old;
                    t.state = QStringLiteral("pending");
                    t.message.clear();
                    if (save(t)) {
                        ++res.changed;
                        note(t, QStringLiteral("unskipped"), QStringLiteral("no longer skipped by today's rules: to be looked up"));
                        continue;
                    }
                }
                current.insert(old->id, *old);
                continue;
            }

            // A file modified within the last few seconds may still be copying
            // (or the next few: a share's clock is seldom quite this one's).
            // One dated further ahead would be "still copying" until then: it
            // is read like any other, and again when its size or time changes.
            // (By the time it is now: the walk may have begun a while ago.)
            if (std::abs(QDateTime::currentSecsSinceEpoch() - mtime) < 3) {
                res.unsettled = true;
                if (old != known.constEnd())
                    current.insert(old->id, *old);
                continue;
            }

            TrackInfo t;
            t.path = path;
            t.mtime = mtime;
            t.size = size;
            if (!TagReader::read(t)) {
                if (old != known.constEnd())
                    current.insert(old->id, *old);
                continue;
            }
            t.lookup = lookupOf(t, 0);

            if (old == known.constEnd())
                fresh << t; // new, or a known track at a new place: settled after the walk
            else
                refresh(t, *old);
        }

    }

    // ---- Known tracks whose file is gone -----------------------------------
    // A file that turned up while one of these went missing may be that track
    // at a new place: the library was reorganized, converted to another
    // format, or is on another device now.
    QVector<TrackInfo> gone;
    for (auto k = known.constBegin(); k != known.constEnd(); ++k) {
        if (!seen.contains(k.key()))
            gone << *k;
    }
    QSet<qint64> moved;
    const auto moveHere = [&](TrackInfo &t, const TrackInfo &old) {
        if (!db.moveTrack(old.id, t.path))
            return false;
        moved.insert(old.id);
        refresh(t, old);
        return true;
    };

    // The same file: nothing to decode.
    {
        QMultiHash<QString, int> byContent;
        for (int i = 0; i < gone.size(); ++i)
            byContent.insert(contentKey(gone[i]), i);
        QVector<TrackInfo> rest;
        for (TrackInfo &t : fresh) {
            const auto g = byContent.find(contentKey(t));
            if (g != byContent.end()) {
                const int i = *g;
                byContent.erase(g);
                if (moveHere(t, gone[i])) {
                    note(t, QStringLiteral("moved"), QStringLiteral("a known track at a new place (the same file): keeps its video and state"),
                         {{QStringLiteral("from"), gone[i].path}});
                    continue;
                }
            }
            rest << t;
        }
        fresh = rest;
    }

    // ---- Identify by sound ---------------------------------------------------
    // Needed for: files not seen before, tracks that have no fingerprint,
    // and tracks whose file changed size since theirs was taken.
    QHash<qint64, AudioPrint::Print> prints; // current fingerprints of tracks in the library
    QHash<qint64, AudioPrint::Print> stale;
    QHash<qint64, AudioPrint::Print> gonePrints;
    {
        const QHash<qint64, Database::StoredPrint> stored = db.fingerprints();
        for (auto s = stored.constBegin(); s != stored.constEnd(); ++s) {
            const AudioPrint::Print print = AudioPrint::unpack(s->packed);
            if (!current.contains(s.key()))
                gonePrints.insert(s.key(), print);
            else if (s->current)
                prints.insert(s.key(), print);
            else
                stale.insert(s.key(), print);
        }
    }

    struct Todo {
        TrackInfo t;
        bool isNew = false;
    };
    QVector<Todo> todo;
    for (TrackInfo &t : fresh) {
        if (t.lookup == 0) {
            // A12: for the music player; nothing is sought for it.
            if (save(t)) {
                ++res.added;
                note(t, QStringLiteral("indexed"), QStringLiteral("in no video folder and on no album asked for: indexed, not looked up"));
            }
            continue;
        }
        QString why;
        if (Matcher::isNonMvTrack(t, &why)) {
            // Never looked up, so there is nothing to carry over or share.
            t.state = QStringLiteral("skipped");
            t.message = why;
            if (save(t)) {
                ++res.added;
                note(t, QStringLiteral("skipped"), QStringLiteral("not looked up: its title marks it as a %1").arg(why));
            }
            continue;
        }
        todo.append({t, true});
    }
    for (auto c = current.constBegin(); c != current.constEnd(); ++c) {
        if (c->lookup > 0 && c->state != QLatin1String("skipped") && !prints.contains(c->id))
            todo.append({*c, false});
    }
    // New files first: they may be tracks that went missing, which has to be
    // settled before anything is taken for a recording not seen before.
    std::sort(todo.begin(), todo.end(), [](const Todo &a, const Todo &b) {
        return a.isNew != b.isNew ? a.isNew : a.t.path < b.t.path;
    });
    const int newCount = int(std::count_if(todo.begin(), todo.end(), [](const Todo &e) { return e.isNew; }));
    if (!todo.isEmpty())
        qInfo("[scan] identifying %d tracks by their sound", int(todo.size()));

    // A file of the recording a fingerprint belongs to, among the tracks in
    // the library.
    const auto findRecording = [&](const AudioPrint::Print &print, qint64 notTrack) -> std::optional<TrackInfo> {
        for (auto p = prints.constBegin(); p != prints.constEnd(); ++p) {
            if (p.key() == notTrack)
                continue;
            const auto member = current.constFind(p.key());
            if (member != current.constEnd() && member->recording > 0 && AudioPrint::sameRecording(print, *p))
                return *member;
        }
        return std::nullopt;
    };
    // After a change to a recording, what the database holds for its files.
    const auto reload = [&](qint64 recording) {
        for (TrackInfo &t : current) {
            if (t.recording == recording) {
                if (const auto now = db.track(t.id))
                    t = *now;
            }
        }
    };

    for (int from = 0, count = 0; from < todo.size(); from += count) {
        // While tracks are missing, all new files are looked at together.
        const bool matchGone = from < newCount && moved.size() < gone.size();
        count = matchGone ? newCount - from : qMin(kPrintBatch, int(todo.size()) - from);
        QStringList files;
        for (int i = 0; i < count; ++i)
            files << todo[from + i].t.path;
        const QVector<AudioPrint::Print> batch = printsOf(files, cancel);
        if (cancelled())
            return res;

        // A converted or re-encoded copy of a track that went missing takes
        // its place. Where several missing tracks sound the same (a single
        // and its album cut), the one with the same tags is meant; a missing
        // track without a fingerprint is known by its tags alone.
        QSet<int> placed;
        enum Pass { SoundAndTags, Sound, Tags };
        for (const Pass pass : {SoundAndTags, Sound, Tags}) {
            for (int i = 0; matchGone && i < count; ++i) {
                TrackInfo &t = todo[from + i].t;
                if (placed.contains(i) || (pass != Tags && batch[i].isEmpty()))
                    continue;
                for (const TrackInfo &g : std::as_const(gone)) {
                    if (moved.contains(g.id))
                        continue;
                    const auto gp = gonePrints.constFind(g.id);
                    const bool hasPrint = gp != gonePrints.constEnd() && !gp->isEmpty();
                    const bool same = pass == Tags ? !hasPrint && sameTags(t, g)
                        : hasPrint && (pass == Sound || sameTags(t, g)) && AudioPrint::sameRecording(batch[i], *gp);
                    if (same && moveHere(t, g)) {
                        placed.insert(i);
                        note(t, QStringLiteral("moved"),
                             QStringLiteral("a known track at a new place (%1): keeps its video and state")
                                 .arg(pass == Tags ? QStringLiteral("by its tags") : QStringLiteral("by its sound")),
                             {{QStringLiteral("from"), g.path}});
                        break;
                    }
                }
            }
        }

        for (int i = 0; i < count; ++i) {
            TrackInfo t = todo[from + i].t;
            const AudioPrint::Print &print = batch[i];
            if (todo[from + i].isNew && !placed.contains(i)) {
                if (!save(t))
                    continue;
                ++res.added;
            }
            if (print.isEmpty()) {
                // Cannot be decoded: stays a track of its own, and is not tried again.
                db.setFingerprint(t.id, QByteArrayLiteral("-"), t.size);
                prints.insert(t.id, print);
                continue;
            }

            bool isNew = todo[from + i].isNew && t.attempts == 0 && t.recording <= 0;
            const auto before = stale.constFind(t.id);
            if (before != stale.constEnd() && !AudioPrint::sameRecording(print, *before)) {
                // Different audio under the same name: a new track as far as
                // its video is concerned.
                t.recording = 0;
                t.state = QStringLiteral("pending");
                t.videoId = 0;
                t.attempts = 0;
                t.lastAttempt = 0;
                t.message.clear();
                save(t);
                isNew = true;
            }
            if (t.recording <= 0) {
                const std::optional<TrackInfo> member = findRecording(print, t.id);
                // Two files that each have a video of their own keep them.
                if (member && !(t.state == QLatin1String("done") && member->state == QLatin1String("done")
                                && t.videoId != member->videoId)) {
                    // A file new to the library takes what is known about its
                    // recording; otherwise whichever side has come further
                    // with its lookup passes that on to the other.
                    Database::Transaction atOnce(&db);
                    db.joinRecording(t.id, member->id, !isNew && progress(t.state) > progress(member->state));
                    if (!atOnce.commit())
                        continue; // (as below)
                    t.recording = member->recording;
                    current.insert(t.id, t);
                    reload(t.recording);
                    note(current.value(t.id), QStringLiteral("joined"),
                         QStringLiteral("the same recording as “%1” [%2]: shares its lookup and video").arg(member->title, member->album),
                         {{QStringLiteral("fingerprintDistance"), std::round(AudioPrint::distance(print, prints.value(member->id)) * 1000) / 1000},
                          {QStringLiteral("sameAs"), member->id}});
                } else {
                    t.recording = db.giveNewRecording(t.id);
                    if (t.recording <= 0)
                        continue; // not saved: without a fingerprint, the next scan identifies it
                    current.insert(t.id, t);
                    reload(t.recording);
                    if (todo[from + i].isNew && !placed.contains(i))
                        note(t, QStringLiteral("new"), QStringLiteral("a recording not seen before: queued for a lookup"));
                }
            }
            db.setFingerprint(t.id, AudioPrint::pack(print), t.size);
            prints.insert(t.id, print);
        }
    }

    // Tracks that left the library, or whose folder is no longer part of
    // it, are kept as absent: if the files come back, by the same path or
    // recognized at another, they take up their videos and results where
    // they left them. Their videos stay in the MV library meanwhile.
    // Not those of a folder that is away as a whole: they stay as they are.
    gone.removeIf([&](const TrackInfo &g) { return moved.contains(g.id); });
    QStringList named;
    for (const QString &r : libraryRoots + lookupRoots) {
        const QString abs = QDir(r).absolutePath();
        if (!r.isEmpty() && !named.contains(abs, pathCase))
            named << abs;
    }
    std::copy_if(named.begin(), named.end(), std::back_inserter(res.bare), isBare);
    std::copy_if(saidGone.begin(), saidGone.end(), std::back_inserter(res.back), [&seen](const QString &dir) {
        return std::any_of(seen.begin(), seen.end(), [here = QStringList{dir}](const QString &f) { return underAny(f, here); });
    });
    res.away = awayFolders(named, seen, gone, !known.isEmpty(), saidGone, db);
    QStringList away;
    for (const AwayFolder &a : std::as_const(res.away))
        away << a.path;
    for (const TrackInfo &g : std::as_const(gone)) {
        if (g.absent)
            continue;
        if (underAny(g.path, away)) {
            current.insert(g.id, g);
            continue;
        }
        db.setTrackAbsent(g.id, true);
        ++res.removed;
    }

    res.videosChanged = syncVideoTags(db, current.values());

    res.directories = QStringList(dirs.begin(), dirs.end());
    res.ok = true;
    return res;
}

Result refreshTracks(const QVector<qint64> &trackIds, Database &db)
{
    Result res;
    QSet<qint64> videos;
    for (qint64 id : trackIds) {
        const std::optional<TrackInfo> old = db.track(id);
        if (!old || old->absent)
            continue;
        const QFileInfo fi(old->path);
        TrackInfo t;
        t.path = old->path;
        t.mtime = fi.lastModified().toSecsSinceEpoch();
        t.size = fi.size();
        if (!fi.isFile() || !TagReader::read(t))
            continue;
        t.lookup = old->lookup; // whether it is looked up is the next scan's to settle (A12)
        carryOver(t, *old);
        if (!db.upsertTrack(t))
            continue;
        ++res.changed;
        if (t.state == QLatin1String("done") && t.videoId > 0)
            videos.insert(t.videoId);
    }
    // The video shows the tags of its best file, which may be another
    // file of the recording than the one written.
    QList<TrackInfo> holders;
    for (qint64 videoId : std::as_const(videos))
        holders << db.tracksForVideo(videoId);
    res.videosChanged = syncVideoTags(db, holders);
    res.ok = true;
    return res;
}

} // namespace LibraryScanner
