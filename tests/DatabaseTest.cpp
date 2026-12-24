#include "core/Database.h"

#include <QtTest>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QTemporaryDir>

#include <memory>

// The library database as the music player reads it: albums gathered from
// the tracks, an album's files in order, the albums asked for, and what a
// re-import does to a track that was not looked up (H9).
class DatabaseTest : public QObject
{
    Q_OBJECT

    QTemporaryDir m_tmp;
    std::unique_ptr<Database> m_db;
    QHash<QString, qint64> m_ids; // path -> id

    void add(const QString &rel, const QString &title, const QString &artist, const QString &albumArtist, const QString &album,
             int year, int disc, int trackNo, int lookup, double duration, qint64 mtime, const QString &genre = QString())
    {
        TrackInfo t;
        t.path = m_tmp.path() + QLatin1Char('/') + rel;
        t.mtime = mtime;
        t.size = 1000;
        t.title = title;
        t.artist = artist;
        t.albumArtist = albumArtist;
        t.album = album;
        t.genre = genre;
        t.year = year;
        t.discNo = disc;
        t.trackNo = trackNo;
        t.duration = duration;
        t.codec = QStringLiteral("flac");
        t.lossless = true;
        t.lookup = lookup;
        QVERIFY(m_db->upsertTrack(t));
        m_ids.insert(rel, t.id);
    }

private slots:
    void initTestCase()
    {
        QVERIFY(m_tmp.isValid());
        m_db = std::make_unique<Database>(m_tmp.path() + QStringLiteral("/library.db"), m_tmp.path());
        QString error;
        QVERIFY2(m_db->init(&error), qPrintable(error));
        add(QStringLiteral("A/Abbey/02.flac"), QStringLiteral("Something"), QStringLiteral("A"), QStringLiteral("A"), QStringLiteral("Abbey"), 1969, 1, 2, 1, 180, 200, QStringLiteral("Rock"));
        add(QStringLiteral("A/Abbey/01.flac"), QStringLiteral("Come Together"), QStringLiteral("A"), QStringLiteral("A"), QStringLiteral("Abbey"), 1969, 1, 1, 1, 260, 100, QStringLiteral("Rock"));
        add(QStringLiteral("A/Help/01.flac"), QStringLiteral("Help!"), QStringLiteral("A"), QStringLiteral("A"), QStringLiteral("Help"), 1965, 0, 1, 0, 140, 300);
        add(QStringLiteral("B/X/01.flac"), QStringLiteral("Untitled"), QStringLiteral("B; C"), QStringLiteral("B"), QString(), 0, 0, 0, 0, 90, 400, QStringLiteral("Pop; Rock"));
    }

    void summaries()
    {
        const QVector<Database::AlbumSummary> s = m_db->albumSummaries();
        QCOMPARE(s.size(), 3);
        QCOMPARE(s.at(0).album, QStringLiteral("Abbey"));
        QCOMPARE(s.at(0).tracks, 2);
        QCOMPARE(s.at(0).lookedUp, 2);
        QCOMPARE(s.at(0).videos, 0);
        QCOMPARE(s.at(0).year, 1969);
        QCOMPARE(s.at(0).duration, 440.0);
        QCOMPARE(s.at(0).newest, qint64(200));
        QVERIFY(s.at(0).firstPath.endsWith(QStringLiteral("A/Abbey/01.flac"))); // disc and track order, not path order
        QCOMPARE(s.at(0).artists, QStringLiteral("A"));
        QCOMPARE(s.at(0).genres, QStringLiteral("Rock"));
        QCOMPARE(s.at(1).album, QStringLiteral("Help"));
        QCOMPARE(s.at(1).lookedUp, 0);
        QCOMPARE(s.at(2).albumArtist, QStringLiteral("B"));
        QCOMPARE(s.at(2).album, QString());
        QCOMPARE(s.at(2).year, 0);
        QCOMPARE(s.at(2).artists, QStringLiteral("B; C"));
        QCOMPARE(s.at(2).genres, QStringLiteral("Pop; Rock"));
        QCOMPARE(m_db->libraryTrackCount(), 4);
    }

    void albumTracks()
    {
        const QVector<TrackInfo> tracks = m_db->tracksOfAlbum(QStringLiteral("A"), QStringLiteral("Abbey"));
        QCOMPARE(tracks.size(), 2);
        QCOMPARE(tracks.at(0).title, QStringLiteral("Come Together"));
        QCOMPARE(tracks.at(1).title, QStringLiteral("Something"));
        QCOMPARE(m_db->trackIdsOfAlbum(QStringLiteral("A"), QStringLiteral("Abbey")),
                 (QVector<qint64>{m_ids.value(QStringLiteral("A/Abbey/01.flac")), m_ids.value(QStringLiteral("A/Abbey/02.flac"))}));
        QCOMPARE(m_db->tracksOfAlbum(QStringLiteral("A"), QStringLiteral("Nope")).size(), 0);
        // An album without a title (NULL in the table) is the one whose title is empty.
        QCOMPARE(m_db->tracksOfAlbum(QStringLiteral("B"), QString()).size(), 1);
        QCOMPARE(m_db->trackIdsOfAlbum(QStringLiteral("B"), QStringLiteral("")).size(), 1);
    }

    void lookupAlbums()
    {
        QCOMPARE(m_db->lookupAlbums().size(), 0);
        m_db->addLookupAlbum(QStringLiteral("B"), QString());
        m_db->addLookupAlbum(QStringLiteral("B"), QString()); // once
        m_db->addLookupAlbum(QStringLiteral("A"), QStringLiteral("Help"));
        const QVector<Database::AlbumKey> keys = m_db->lookupAlbums();
        QCOMPARE(keys.size(), 2);
        QCOMPARE(keys.at(0).albumArtist, QStringLiteral("A"));
        QCOMPARE(keys.at(1).albumArtist, QStringLiteral("B"));
        m_db->removeLookupAlbum(QStringLiteral("B"), QString());
        QCOMPARE(m_db->lookupAlbums().size(), 1);
        QCOMPARE(Database::albumKey(QStringLiteral("A"), QStringLiteral("Help")), QStringLiteral("A") + QChar(0x1f) + QStringLiteral("Help"));
        // The files indexed but not looked up.
        const QStringList paths = m_db->pathsNotLookedUp();
        QCOMPARE(paths.size(), 2);
        QVERIFY(paths.at(0).endsWith(QStringLiteral("A/Help/01.flac")));
    }

    void reimportBringsIn()
    {
        // Only the tracks that are looked up are counted.
        QHash<QString, int> counts = m_db->trackStateCounts();
        QCOMPARE(counts.value(QStringLiteral("pending")), 2);
        // A re-import names a track outside the video folders: looked up
        // from now on (2), which a scan does not take back.
        m_db->setTrackReimport(m_ids.value(QStringLiteral("A/Help/01.flac")));
        std::optional<TrackInfo> help = m_db->track(m_ids.value(QStringLiteral("A/Help/01.flac")));
        QVERIFY(help.has_value());
        QCOMPARE(help->lookup, 2);
        QVERIFY(help->reimport);
        QCOMPARE(help->state, QStringLiteral("pending"));
        // One in a video folder stays as it is (1).
        m_db->setTrackReimport(m_ids.value(QStringLiteral("A/Abbey/01.flac")));
        QCOMPARE(m_db->track(m_ids.value(QStringLiteral("A/Abbey/01.flac")))->lookup, 1);
        counts = m_db->trackStateCounts();
        QCOMPARE(counts.value(QStringLiteral("pending")), 3);
        QCOMPARE(m_db->pathsNotLookedUp().size(), 1);
        QCOMPARE(m_db->tracksInState({QStringLiteral("pending")}).size(), 3);
    }

    // Where a track sits in its video is kept with the video and with each
    // candidate of one under review, and maps a moment of the track onto
    // the video: the track that plays from its file goes on as its video.
    void audioSpans()
    {
        const QVector<AudioSpan> spans = {{2.5, 60.0, 2.5}, {75.0, 120.25, 7.25}};
        QCOMPARE(audioSpansText(spans), QStringLiteral("2.500-60.000@2.500,75.000-120.250@7.250"));
        QCOMPARE(audioSpansFromText(audioSpansText(spans)).size(), 2);
        QCOMPARE(audioSpansFromText(QStringLiteral("0.000-30.000@-4.000")).first().lag, -4.0);
        QVERIFY(audioSpansFromText(QStringLiteral("junk,1-2")).isEmpty());

        VideoInfo v;
        v.ytId = QStringLiteral("spans1");
        v.path = QStringLiteral("A/One [spans1].mkv");
        v.title = QStringLiteral("One");
        v.audioSource = QStringLiteral("library");
        v.reviewStart = 2.5;
        v.reviewEnd = 120.25;
        v.spans = spans;
        const qint64 id = m_db->insertVideo(v);
        QVERIFY(id > 0);
        std::optional<VideoInfo> back = m_db->video(id);
        QVERIFY(back.has_value());
        QCOMPARE(audioSpansText(back->spans), audioSpansText(spans));
        // Changed with the audio, and gone with it.
        back->spans = {{0.0, 50.0, -1.0}};
        m_db->updateVideoMedia(*back);
        QCOMPARE(m_db->video(id)->spans.size(), 1);
        QCOMPARE(m_db->video(id)->spans.first().lag, -1.0);
        back->spans.clear();
        m_db->updateVideoMedia(*back);
        QVERIFY(m_db->video(id)->spans.isEmpty());
        // What is in the file, written from an older look at the video, leaves
        // the verdict given since alone.
        VideoInfo judged = *back;
        judged.vouched = true;
        m_db->updateVideoMedia(judged);
        back->height = 1080;
        m_db->updateVideoStreams(*back);
        QCOMPARE(m_db->video(id)->height, 1080);
        QVERIFY(m_db->video(id)->vouched);

        // A candidate's, for its own stream of the file.
        const std::optional<TrackInfo> track = m_db->track(m_ids.value(QStringLiteral("A/Abbey/01.flac")));
        QVERIFY(track.has_value());
        m_db->addCandidate(id, *track, 1, 0.5, QStringLiteral("FLAC 16/44"), spans);
        const QVector<Database::Candidate> cands = m_db->candidates(id);
        QCOMPARE(cands.size(), 1);
        QCOMPARE(audioSpansText(cands.first().spans), audioSpansText(spans));
        QCOMPARE(m_db->candidateRows(id).first().spans.size(), 2);

        // Track time onto video time: inside a span, by its lag; in a part
        // of the song the video leaves out, the edge of the nearest span;
        // past the end of what the video has, its last moment of the song.
        QCOMPARE(videoTimeOfTrack(spans, 0, 0.0), 2.5);
        QCOMPARE(videoTimeOfTrack(spans, 0, 30.0), 32.5);
        QCOMPARE(videoTimeOfTrack(spans, 0, 100.0), 107.25);
        QCOMPARE(videoTimeOfTrack(spans, 0, 60.0), 60.0);     // the gap begins: the song is cut at 57.5s of the track
        QCOMPARE(videoTimeOfTrack(spans, 0, 67.0), 75.0);     // nearer the span after the cut
        QCOMPARE(videoTimeOfTrack(spans, 0, 200.0), 120.25);
        // Without spans: the track starts where the video's library audio does, or at 0.
        QCOMPARE(videoTimeOfTrack({}, 2.5, 30.0), 32.5);
        QCOMPARE(videoTimeOfTrack({}, 0, 30.0), 30.0);
        QCOMPARE(videoTimeOfTrack({{0.0, 50.0, -4.0}}, 0, 1.0), 0.0); // the video opens 4s into the song
    }

    // Bugs caught: 0, False positives: 0
    // A library from before it was kept which videos the user gave to their
    // tracks: the accepted ones count as given, and nothing else does. What
    // is given or not from then on is not looked at again.
    void acceptedVideosFromBeforeAreGiven()
    {
        const auto add = [this](const QString &ytId, bool vouched) {
            VideoInfo v;
            v.ytId = ytId;
            v.path = QStringLiteral("A/%1.mkv").arg(ytId);
            v.vouched = vouched;
            return m_db->insertVideo(v);
        };
        const qint64 accepted = add(QStringLiteral("accepted"), true), found = add(QStringLiteral("found"), false);
        QVERIFY(accepted > 0 && found > 0);
        {
            QSqlDatabase other = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), QStringLiteral("before"));
            other.setDatabaseName(m_db->file());
            QVERIFY(other.open() && QSqlQuery(other).exec(QStringLiteral("ALTER TABLE videos DROP COLUMN given")));
            // (The first opening fails halfway, as on a full disk; the next does it all.)
            QVERIFY(QSqlQuery(other).exec(QStringLiteral("CREATE TRIGGER fault BEFORE UPDATE ON videos BEGIN SELECT RAISE(ABORT, 'no'); END")));
            QVERIFY(!m_db->init(nullptr));
            QVERIFY(QSqlQuery(other).exec(QStringLiteral("DROP TRIGGER fault")));
        }
        QSqlDatabase::removeDatabase(QStringLiteral("before"));

        QString error;
        QVERIFY2(m_db->init(&error), qPrintable(error));
        QVERIFY(m_db->video(accepted)->given && !m_db->video(found)->given);

        VideoInfo taken = *m_db->video(accepted); // (by another track)
        taken.given = false;
        m_db->updateVideoMedia(taken);
        QVERIFY2(m_db->init(&error), qPrintable(error));
        QVERIFY(m_db->video(accepted)->vouched && !m_db->video(accepted)->given);
    }

    // Bugs caught: 0, False positives: 0
    // A track read before a scan numbered its recording, as a lookup holds
    // it: what is written for it, and asked about it, goes by the number the
    // library has for it now.
    void trackNumberedSinceItWasRead()
    {
        VideoInfo v;
        v.ytId = QStringLiteral("numbered");
        v.path = QStringLiteral("A/numbered.mkv");
        v.review = true;
        const qint64 card = m_db->insertVideo(v);
        const std::optional<TrackInfo> read = m_db->track(m_ids.value(QStringLiteral("A/Abbey/02.flac")));
        QVERIFY(card > 0 && read && read->recording <= 0);
        const auto keys = [&] {
            QVector<qint64> out;
            for (const Database::CandidateRow &r : m_db->candidateRows(card))
                out << r.trackKey;
            return out;
        };
        m_db->addCandidate(card, *read, 0, 0.5, QString());
        const QVector<Database::CandidateRow> kept = m_db->candidateRows(card); // (as Undo keeps them)
        Database::Advice advice;
        advice.videoId = card;
        advice.trackKey = Database::trackKey(*read);
        advice.mode = advice.model = QStringLiteral("judge");
        m_db->setAdvice(advice);
        QCOMPARE(keys(), QVector<qint64>{-read->id});

        const qint64 recording = m_db->giveNewRecording(read->id);
        QVERIFY(recording > 0);
        QCOMPARE(keys(), QVector<qint64>{recording});
        QCOMPARE(m_db->advice(card).size(), 1);
        QCOMPARE(m_db->advice(card).first().trackKey, recording); // (what the judge said of it goes with it)
        m_db->restoreCandidates(card, kept + m_db->candidateRows(card)); // (by both keys)
        QCOMPARE(keys(), QVector<qint64>{recording});
        advice.note = QStringLiteral("asked again");
        m_db->setAdvice(advice);
        QCOMPARE(m_db->advice(card).size(), 1);
        QCOMPARE(m_db->advice(card).first().note, advice.note);
        m_db->addCandidate(card, *read, 0, 0.9, QString());
        QCOMPARE(keys(), QVector<qint64>{recording});
        QCOMPARE(m_db->candidateRows(card).first().fit, 0.9);
        m_db->setYoutubeSpans(card, *read, {{1, 30, 0}});
        QCOMPARE(m_db->candidateRows(card).first().spans.size(), 1);
        QCOMPARE(m_db->candidacies(*read).size(), 1);
        m_db->removeCandidate(card, *read);
        QVERIFY(keys().isEmpty() && m_db->candidacies(*read).isEmpty());

        m_db->setVideoReview(card, false);
        m_db->setTrackResult(read->id, QStringLiteral("done"), card, QString());
        QVERIFY(m_db->unlinkOthers(card, *read).isEmpty());
        QCOMPARE(m_db->track(read->id)->videoId, card);
    }

    // Bugs caught: 0, False positives: 0
    // Several writes as one: where one of them fails, or their saving, or
    // another program has the library, none of them is there afterward, those
    // that came after the failure included. The next change is saved again,
    // and the library is left to others.
    void changeThatIsNotSaved_data()
    {
        QTest::addColumn<QStringList>("fault");
        QTest::addColumn<bool>("locked");
        const QString onBad = QStringLiteral("CREATE TRIGGER fault BEFORE INSERT ON rejected_videos WHEN NEW.yt_id = 'bad' BEGIN %1; END");
        QTest::newRow("a write fails") << QStringList{onBad.arg(QStringLiteral("SELECT RAISE(ABORT, 'no')"))} << false;
        // (As it may on a full disk: what comes next would be on its own.)
        QTest::newRow("a write fails and ends the transaction") << QStringList{onBad.arg(QStringLiteral("SELECT RAISE(ROLLBACK, 'no')"))} << false;
        QTest::newRow("they cannot be saved")
            << QStringList{QStringLiteral("CREATE TABLE nowhere (id INTEGER PRIMARY KEY)"),
                           QStringLiteral("CREATE TABLE unsaved (id INTEGER REFERENCES nowhere(id) DEFERRABLE INITIALLY DEFERRED)"),
                           onBad.arg(QStringLiteral("INSERT INTO unsaved VALUES (1)"))} << false;
        QTest::newRow("the library is locked") << QStringList() << true;
    }
    void changeThatIsNotSaved()
    {
        QFETCH(QStringList, fault);
        QFETCH(bool, locked);
        TrackInfo track;
        track.id = 1000;
        const auto has = [&](const char *ytId) { return m_db->videoRejectedFor(track, QString::fromLatin1(ytId)); };
        const auto change = [&](const QStringList &ytIds) {
            Database::Transaction atOnce(m_db.get());
            for (const QString &ytId : ytIds)
                m_db->rejectVideoFor(track, ytId);
            return atOnce.commit();
        };
        // (Not the quarter of a minute it waits for its turn.)
        QVERIFY(!has("before"));
        for (const QString &name : QSqlDatabase::connectionNames()) {
            const QSqlDatabase ours = QSqlDatabase::database(name, false);
            if (ours.databaseName() == m_db->file())
                QVERIFY(QSqlQuery(ours).exec(QStringLiteral("PRAGMA busy_timeout = 50")));
        }
        {
            QSqlDatabase other = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), QStringLiteral("other"));
            other.setDatabaseName(m_db->file());
            other.setConnectOptions(QStringLiteral("QSQLITE_BUSY_TIMEOUT=50"));
            QVERIFY(other.open());
            QSqlQuery q(other);
            for (const QString &sql : std::as_const(fault))
                QVERIFY(q.exec(sql));
            QVERIFY(!locked || q.exec(QStringLiteral("BEGIN IMMEDIATE")));

            QVERIFY(!change({QStringLiteral("one"), QStringLiteral("bad"), QStringLiteral("two")}));
            QVERIFY(!has("one") && !has("bad") && !has("two"));
            QVERIFY(!m_db->saveError().isEmpty());
            QCOMPARE(m_db->giveNewRecording(m_ids.value(QStringLiteral("A/Help/01.flac"))) > 0, !locked);
            QCOMPARE(m_db->saveError().isEmpty(), !locked);

            QVERIFY(!locked || q.exec(QStringLiteral("ROLLBACK")));
            QVERIFY(change({QStringLiteral("one"), QStringLiteral("two")}));
            QVERIFY(has("one") && has("two") && m_db->saveError().isEmpty());
            {
                Database::Transaction givenUp(m_db.get());
                m_db->rejectVideoFor(track, QStringLiteral("three"));
            }
            QVERIFY(!has("three") && m_db->saveError().isEmpty());
            QVERIFY(!m_db->firstSaveError().isEmpty());
            QVERIFY(q.exec(QStringLiteral("DELETE FROM rejected_videos")));
            QVERIFY(q.exec(QStringLiteral("DROP TRIGGER IF EXISTS fault")));
            QVERIFY(q.exec(QStringLiteral("DROP TABLE IF EXISTS unsaved")) && q.exec(QStringLiteral("DROP TABLE IF EXISTS nowhere")));
        }
        QSqlDatabase::removeDatabase(QStringLiteral("other"));
    }
};

QTEST_GUILESS_MAIN(DatabaseTest)
#include "DatabaseTest.moc"
