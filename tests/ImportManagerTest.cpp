#include "core/Database.h"
#include "core/ImportManager.h"
#include "core/Judge.h"
#include "core/Util.h"

#include <QtTest>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QSignalSpy>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>

#include <memory>

// Stands in for the Claude API: every question gets the same verdict, and
// the pictures that came with it are counted.
class FakeJudge : public QTcpServer
{
public:
    QVector<int> images; // of each question, in the order they came
    bool hold = false;   // questions are taken, and not answered

    FakeJudge()
    {
        if (!listen(QHostAddress::LocalHost))
            qFatal("the test's server: %s", qPrintable(errorString()));
        connect(this, &QTcpServer::newConnection, this, [this] {
            while (QTcpSocket *socket = nextPendingConnection()) {
                connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
                connect(socket, &QTcpSocket::readyRead, socket, [this, socket, bytes = QByteArray()]() mutable {
                    bytes += socket->readAll();
                    const qsizetype head = bytes.indexOf("\r\n\r\n");
                    if (head < 0)
                        return;
                    qsizetype size = 0;
                    for (const QByteArray &line : bytes.left(head).split('\n')) {
                        if (line.toLower().startsWith("content-length:"))
                            size = line.mid(15).trimmed().toLongLong();
                    }
                    if (bytes.size() < head + 4 + size)
                        return;
                    const QJsonObject asked = QJsonDocument::fromJson(bytes.mid(head + 4, size)).object();
                    bytes.clear();
                    int n = 0;
                    for (const QJsonValue &block : asked.value(QLatin1String("messages")).toArray().first().toObject().value(QLatin1String("content")).toArray())
                        n += block.toObject().value(QLatin1String("type")).toString() == QLatin1String("image");
                    images << n;
                    if (hold)
                        return;
                    const QJsonObject verdict{{"options", QJsonArray{QJsonObject{{"index", 1}, {"kind", "official music video"}, {"official_mv", true}, {"confidence", 0.9}}}},
                                              {"verdict", "accept"}, {"chosen", 1}, {"confidence", 0.9}, {"reason", "it is"}};
                    const QJsonObject message{{"content", QJsonArray{QJsonObject{{"type", "text"}, {"text", QString::fromUtf8(QJsonDocument(verdict).toJson())}}}},
                                              {"stop_reason", "end_turn"}, {"usage", QJsonObject{}}};
                    const QByteArray body = QJsonDocument(message).toJson();
                    socket->write("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nConnection: close\r\nContent-Length: " + QByteArray::number(body.size()) + "\r\n\r\n" + body);
                    socket->disconnectFromHost();
                });
            }
        });
    }
};

// The importer on libraries made up in a temporary folder. Nothing here asks
// YouTube or a real judge: no track is looked up, or a stand-in answers.
class ImportManagerTest : public QObject
{
    Q_OBJECT

    // A music folder, an MV folder and their database.
    struct Library {
        QTemporaryDir tmp;
        QString music = tmp.path() + QStringLiteral("/music");
        QString mv = tmp.path() + QStringLiteral("/mv");
        std::unique_ptr<Database> db;
        std::unique_ptr<ImportManager> importer;

        Library()
        {
            QDir().mkpath(music);
            QDir().mkpath(ImportManager::dataDir(mv));
            db = std::make_unique<Database>(QDir(ImportManager::dataDir(mv)).filePath(QStringLiteral("library.db")), mv);
            if (!db->init(nullptr))
                qFatal("cannot open the test's database");
            importer = std::make_unique<ImportManager>(db.get());
        }
        // The app closed, and opened again at the next settle(). (Windows
        // does not let a folder go that a running importer watches.)
        void close()
        {
            const ImportSettings s = importer->settings();
            importer = std::make_unique<ImportManager>(db.get());
            importer->setSettings(s);
            m_started = false;
        }

        // The folder is read for the player; no track of it is looked up.
        ImportSettings settings() const
        {
            ImportSettings s;
            s.libraryDirs = {music};
            s.mvDir = mv;
            return s;
        }
        // Reads the folders and waits until nothing is left to do.
        bool settle()
        {
            QSignalSpy idle(importer.get(), &ImportManager::idle);
            if (m_started)
                importer->rescan();
            else
                importer->start();
            m_started = true;
            return idle.wait(30000);
        }
        // The track of a file has a video of its own, with a file.
        qint64 giveVideo(const QString &path, const QString &ytId)
        {
            const TrackInfo t = db->tracksByPath().value(path);
            VideoInfo v;
            v.ytId = ytId;
            v.title = t.title;
            v.path = mv + QStringLiteral("/%1 [%2].mkv").arg(t.title, ytId);
            QFile file(v.path);
            if (t.id <= 0 || !file.open(QIODevice::WriteOnly) || file.write("video") != 5)
                return 0;
            const qint64 id = db->insertVideo(v);
            db->setTrackResult(t.id, QStringLiteral("done"), id, QString());
            return id;
        }
        bool hasFile(qint64 videoId) const
        {
            const std::optional<VideoInfo> v = db->video(videoId);
            return v && QFile::exists(v->path);
        }
        // What the judge's questions left in the scratch folder.
        QStringList adviceFolders() const { return QDir(ImportManager::dataDir(mv) + QStringLiteral("/tmp")).entryList({QStringLiteral("advice-*")}, QDir::Dirs); }
        bool absent(const QString &path) const { return db->tracksByPath().value(path).absent; }

    private:
        bool m_started = false;
    };

    // A second of quiet noise as a WAV file, last changed an hour ago (a
    // file changed just now is left for a later scan) or `secs` from now.
    // Titled by its name.
    static bool writeSong(const QString &path, qint64 secs = -3600)
    {
        QDir().mkpath(QFileInfo(path).absolutePath());
        constexpr quint32 rate = 8000;
        QByteArray pcm;
        for (quint32 i = 0; i < rate; ++i) {
            const qint16 s = qint16((i * 7919u) % 200);
            pcm.append(char(s & 0xff)).append(char(s >> 8));
        }
        const auto le = [](quint32 v, int bytes) {
            QByteArray b;
            for (int i = 0; i < bytes; ++i)
                b.append(char((v >> (8 * i)) & 0xff));
            return b;
        };
        QFile f(path);
        if (!f.open(QIODevice::WriteOnly))
            return false;
        f.write("RIFF" + le(36 + quint32(pcm.size()), 4) + "WAVEfmt " + le(16, 4) + le(1, 2) + le(1, 2) + le(rate, 4) + le(rate * 2, 4)
                + le(2, 2) + le(16, 2) + "data" + le(quint32(pcm.size()), 4) + pcm);
        f.flush();
        return f.setFileTime(QDateTime::currentDateTime().addSecs(secs), QFileDevice::FileModificationTime);
    }

private slots:
    // Bugs caught: 0, False positives: 0
    // A drive that is not mounted: its folder is missing, or an empty mount
    // point. Neither says that its tracks are gone, and no video goes.
    void folderAwayKeepsTracksAndVideos()
    {
        Library lib;
        const QString one = lib.music + QStringLiteral("/A/one.wav"), two = lib.music + QStringLiteral("/A/two.wav");
        QVERIFY(writeSong(one) && writeSong(two));
        lib.importer->setSettings(lib.settings());
        QVERIFY(lib.settle());
        const qint64 v1 = lib.giveVideo(one, QStringLiteral("one")), v2 = lib.giveVideo(two, QStringLiteral("two"));
        QVERIFY(v1 > 0 && v2 > 0);

        const QString away = lib.music + QStringLiteral("-away");
        lib.close();
        QVERIFY(QDir().rename(lib.music, away));
        for (const bool mountPoint : {false, true}) {
            if (mountPoint)
                QVERIFY(QDir().mkpath(lib.music));
            QVERIFY(lib.settle());
            QVERIFY2(!lib.absent(one) && !lib.absent(two), mountPoint ? "empty" : "missing");
            QVERIFY(lib.importer->untrackedIds().isEmpty());
            QString why;
            QCOMPARE(lib.importer->deleteUntracked(&why), 0);
            QVERIFY2(why.contains(lib.music), qPrintable(why));
            QVERIFY(lib.hasFile(v1) && lib.hasFile(v2));
            const QVector<LibraryScanner::AwayFolder> folders = lib.importer->awayFolders();
            QCOMPARE(folders.size(), 1);
            QCOMPARE(folders.first().path, lib.music);
            QCOMPARE(folders.first().missing, !mountPoint);
            QCOMPARE(folders.first().tracks, 2);
        }

        // Back again, it is a library like any other: a track whose file is
        // deleted, or whose album is, leaves its video untracked.
        lib.close();
        QVERIFY(QDir().rmdir(lib.music) && QDir().rename(away, lib.music));
        QVERIFY(QFile::remove(one));
        QVERIFY(lib.settle());
        QVERIFY(lib.importer->awayFolders().isEmpty());
        QCOMPARE(lib.importer->untrackedIds(), QSet<qint64>{v1});
        QString why;
        QVERIFY(lib.importer->deleteUntracked(v1, &why) && why.isEmpty());
        QVERIFY(!lib.db->video(v1) && lib.hasFile(v2));
    }

    // Bugs caught: 0, False positives: 0
    // Gone for good, by the user's word: its tracks leave the library, and
    // their videos can be deleted. The word holds until the folder is back.
    void folderSaidToBeGone()
    {
        Library lib;
        const QString one = lib.music + QStringLiteral("/A/one.wav");
        QVERIFY(writeSong(one));
        lib.importer->setSettings(lib.settings());
        QVERIFY(lib.settle());
        const qint64 video = lib.giveVideo(one, QStringLiteral("one"));
        QVERIFY(video > 0);
        const QString away = lib.music + QStringLiteral("-away");
        const auto sayGone = [&lib] {
            QSignalSpy idle(lib.importer.get(), &ImportManager::idle);
            lib.importer->takeForGone(lib.music + QLatin1Char('/'));
            return idle.wait(30000);
        };

        lib.close();
        QVERIFY(QDir().rename(lib.music, away));
        QVERIFY(lib.settle());
        QCOMPARE(lib.importer->awayFolders().size(), 1);
        QVERIFY(sayGone());
        QVERIFY(lib.absent(one) && lib.importer->awayFolders().isEmpty());
        QCOMPARE(lib.importer->untrackedIds(), QSet<qint64>{video});

        QVERIFY(QDir().rename(away, lib.music));
        QVERIFY(lib.settle());
        QVERIFY(!lib.absent(one) && lib.importer->untrackedIds().isEmpty());
        QVERIFY(QFile::remove(one)); // (its folder stays: one with no music in it)
        QVERIFY(lib.settle());
        QVERIFY(!lib.absent(one));
        QCOMPARE(lib.importer->deleteUntracked(), 0);
        QVERIFY(lib.hasFile(video));

        QVERIFY(sayGone());
        QCOMPARE(lib.importer->deleteUntracked(), 1);
        QVERIFY(!lib.db->video(video));
    }

    // Bugs caught: 0, False positives: 0
    // Nothing is deleted by a scan that is out of date or that an earlier
    // version made: tracks taken for gone with their folder away, a folder
    // that went away since the last scan, a folder that never had a track.
    void nothingIsDeletedWhileAFolderIsAway()
    {
        Library lib;
        const QString one = lib.music + QStringLiteral("/A/one.wav"), two = lib.music + QStringLiteral("/A/two.wav");
        QVERIFY(writeSong(one) && writeSong(two));
        ImportSettings settings = lib.settings();
        lib.importer->setSettings(settings);
        QVERIFY(lib.settle());
        const qint64 v1 = lib.giveVideo(one, QStringLiteral("one"));
        QVERIFY(v1 > 0 && QFile::remove(one));
        QVERIFY(lib.settle());
        QCOMPARE(lib.importer->untrackedIds().size(), 1);

        // The library is elsewhere now, by a name that does not exist: not
        // read yet, and read.
        settings.libraryDirs = {lib.music + QStringLiteral("-typo")};
        settings.musicDirs = settings.libraryDirs;
        lib.importer->setSettings(settings);
        QString why;
        QCOMPARE(lib.importer->deleteUntracked(v1, &why), false);
        QCOMPARE(why.count(lib.music), 1); // named once, though it is both
        QCOMPARE(lib.importer->deleteUntracked(), 0);
        QVERIFY(lib.settle());
        QCOMPARE(lib.importer->deleteUntracked(v1), false);
        QCOMPARE(lib.importer->deleteUntracked(), 0);
        QVERIFY(lib.absent(one) && lib.absent(two));

        settings.libraryDirs = {lib.music};
        settings.musicDirs.clear();
        lib.importer->setSettings(settings);
        lib.close();
        QVERIFY(QDir(lib.music).removeRecursively() && QDir().mkpath(lib.music));
        QVERIFY(lib.settle());
        QCOMPARE(lib.importer->deleteUntracked(), 0);
        QVERIFY(lib.hasFile(v1));
    }

    // Bugs caught: 0, False positives: 0
    // A track an earlier version took for gone with its folder away, whose
    // video only waits for a verdict: that video is not deleted either.
    void videoUnderReviewOfAFolderAway()
    {
        Library lib;
        const QString one = lib.music + QStringLiteral("/A/one.wav");
        QVERIFY(writeSong(one));
        lib.importer->setSettings(lib.settings());
        QVERIFY(lib.settle());
        const TrackInfo t = lib.db->tracksByPath().value(one);
        VideoInfo v;
        v.ytId = v.title = QStringLiteral("one");
        v.path = lib.mv + QStringLiteral("/one [one].mkv");
        v.review = true;
        const qint64 video = lib.db->insertVideo(v);
        lib.db->addCandidate(video, t, 0, 1, QString());
        lib.db->setTrackResult(t.id, QStringLiteral("review"), 0, QString());
        lib.db->setTrackAbsent(t.id, true);
        lib.close();
        QVERIFY(QDir(lib.music).removeRecursively());
        QVERIFY(lib.settle());
        QCOMPARE(lib.importer->untrackedIds(), QSet<qint64>{video});
        QCOMPARE(lib.importer->awayFolders().size(), 1);
        QCOMPARE(lib.importer->awayFolders().first().tracks, 1);
        QCOMPARE(lib.importer->deleteUntracked(), 0);
        QVERIFY(lib.db->video(video).has_value());
    }

    // Bugs caught: 0, False positives: 0
    // A video folder inside the library is one the user named: missing, it
    // is asked about too. Any other folder in the library is not.
    void videoFolderInsideTheLibrary()
    {
        Library lib;
        const QString named = lib.music + QStringLiteral("/A"), other = lib.music + QStringLiteral("/B");
        QVERIFY(writeSong(named + QStringLiteral("/one.wav")) && writeSong(other + QStringLiteral("/two.wav")) && writeSong(lib.music + QStringLiteral("/C/three.wav")));
        LibraryScanner::Result r = LibraryScanner::scan({lib.music}, {}, *lib.db, nullptr);
        QCOMPARE(r.added, 3);
        QVERIFY(QDir(named).removeRecursively() && QDir(other).removeRecursively());
        r = LibraryScanner::scan({lib.music}, {named}, *lib.db, nullptr);
        QCOMPARE(r.away.size(), 1);
        QCOMPARE(r.away.first().path, named);
        QCOMPARE(r.removed, 1);
        QVERIFY(!lib.absent(named + QStringLiteral("/one.wav")) && lib.absent(other + QStringLiteral("/two.wav")));
        // With no track left to it, there is nothing to ask.
        r = LibraryScanner::scan({lib.music}, {named}, *lib.db, nullptr, {named});
        QVERIFY(r.away.isEmpty() && lib.absent(named + QStringLiteral("/one.wav")));
        r = LibraryScanner::scan({lib.music}, {named}, *lib.db, nullptr);
        QVERIFY(r.away.isEmpty());
    }

    // Bugs caught: 0, False positives: 0
    // A file dated in the future is one like any other, and the importer
    // comes to rest with it; one changed this moment may still be copied,
    // and waits for a later scan.
    void fileTimeInTheFuture()
    {
        Library lib;
        const QString ahead = lib.music + QStringLiteral("/A/ahead.wav"), copying = lib.music + QStringLiteral("/A/copying.wav");
        QVERIFY(writeSong(ahead, 86400));
        lib.importer->setSettings(lib.settings());
        QVERIFY(lib.settle());
        QVERIFY(lib.db->tracksByPath().contains(ahead));

        QVERIFY(writeSong(copying, 0));
        LibraryScanner::Result r = LibraryScanner::scan({lib.music}, {}, *lib.db, nullptr);
        QVERIFY(r.unsettled && !lib.db->tracksByPath().contains(copying));
        // Changed again, still in the future: taken in at once as well.
        QVERIFY(writeSong(ahead, 90000) && writeSong(copying));
        r = LibraryScanner::scan({lib.music}, {}, *lib.db, nullptr);
        QVERIFY(!r.unsettled && lib.db->tracksByPath().contains(copying));
        QCOMPARE(r.changed, 1);
    }

    // Bugs caught: 0, False positives: 0
    // Questions about one video asked side by side each carry all of its
    // frames, and leave nothing behind: done, or stopped halfway.
    void questionsAboutOneVideoAtOnce()
    {
        FakeJudge judge;
        qputenv("MVPLAYER_CLAUDE_API", QStringLiteral("http://127.0.0.1:%1").arg(judge.serverPort()).toUtf8());
        const auto unset = qScopeGuard([] { qunsetenv("MVPLAYER_CLAUDE_API"); });
        Library lib;
        QFile key(lib.tmp.filePath(QStringLiteral("key")));
        QVERIFY(key.open(QIODevice::WriteOnly) && key.write("sk-ant-test-00000000000000000000\n") > 0);
        key.close();
        QStringList songs;
        for (int i = 0; i < 12; ++i) {
            songs << lib.music + QStringLiteral("/A/song %1.wav").arg(i);
            QVERIFY(writeSong(songs.last()));
        }
        ImportSettings settings = lib.settings();
        settings.judgeMode = QStringLiteral("advice");
        settings.judgeKeyFile = key.fileName();
        settings.judgeThreads = 8;
        lib.importer->setSettings(settings);
        QVERIFY(lib.settle());

        VideoInfo v;
        v.ytId = QStringLiteral("one");
        v.ytTitle = v.title = QStringLiteral("One");
        v.path = lib.mv + QStringLiteral("/One [one].mkv");
        v.duration = 10;
        v.review = true;
        QCOMPARE(QProcess::execute(toolPath(QStringLiteral("ffmpeg")),
                                   {QStringLiteral("-v"), QStringLiteral("error"), QStringLiteral("-f"), QStringLiteral("lavfi"), QStringLiteral("-i"),
                                    QStringLiteral("testsrc2=s=160x90:r=10:d=10"), QStringLiteral("-c:v"), QStringLiteral("libx264"), v.path}), 0);
        const qint64 video = lib.db->insertVideo(v);
        const QHash<QString, TrackInfo> tracks = lib.db->tracksByPath();
        for (const QString &song : std::as_const(songs))
            lib.importer->askJudge(video, tracks.value(song).id, false);
        QTRY_COMPARE_WITH_TIMEOUT(lib.db->advice(video).size(), songs.size(), 60000);
        QCOMPARE(judge.images, QVector<int>(songs.size(), 5));
        QTRY_VERIFY(lib.adviceFolders().isEmpty());

        // Asked again (none of the answers is kept), and the app closes with
        // as many questions under way as are asked at once.
        QVERIFY(QDir(ImportManager::cacheDir(lib.mv)).removeRecursively());
        judge.hold = true;
        for (const QString &song : std::as_const(songs))
            lib.importer->askJudge(video, tracks.value(song).id, true);
        QTRY_COMPARE_WITH_TIMEOUT(judge.images.size(), songs.size() + settings.judgeThreads, 60000);
        QCOMPARE(lib.adviceFolders().size(), settings.judgeThreads);
        lib.importer->stop();
        QVERIFY(lib.adviceFolders().isEmpty());
    }

    // Bugs caught: 0, False positives: 0
    // A frame that cannot be read is an error, not a question with fewer
    // pictures than were taken.
    void frameThatCannotBeRead()
    {
        QTemporaryDir dir;
        Judge::Upload u;
        u.picture.valid = true;
        u.picture.frames = {dir.filePath(QStringLiteral("0.jpg")), dir.filePath(QStringLiteral("1.jpg"))};
        QFile first(u.picture.frames.first());
        QVERIFY(first.open(QIODevice::WriteOnly) && first.write("a picture") > 0);
        first.close();
        QString error;
        QVERIFY(Judge::verdictContent(TrackInfo(), {}, {u}, &error).isEmpty());
        QVERIFY(!error.isEmpty());
    }
};

QTEST_GUILESS_MAIN(ImportManagerTest)
#include "ImportManagerTest.moc"
