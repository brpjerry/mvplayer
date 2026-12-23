#include "core/AudioAlign.h"
#include "core/Database.h"
#include "core/ImportManager.h"
#include "core/Judge.h"
#include "core/Util.h"

#include <QtTest>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPointer>
#include <QProcess>
#include <QSignalSpy>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>

#include <cstdio>
#include <functional>
#include <memory>
#include <utility>

// Stands in for the Claude API: every question gets the same answer (what to
// search for, what to pick, the verdict), and the pictures that came with it
// are counted.
class FakeJudge : public QTcpServer
{
public:
    QVector<int> images; // of each question, in the order they came
    bool hold = false;   // questions are taken, and not answered before answer()
    QStringList picks;   // of the uploads found

    void answer()
    {
        hold = false;
        for (const auto &reply : std::exchange(m_held, {}))
            reply();
    }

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
                    QJsonArray picked;
                    for (const QString &id : std::as_const(picks))
                        picked << QJsonObject{{"id", id}, {"why", "it looks right"}};
                    const QJsonObject verdict{{"lookup", true}, {"queries", QJsonArray{"the song"}}, {"picks", picked}, {"options", QJsonArray{QJsonObject{{"index", 1}, {"kind", "official music video"}, {"official_mv", true}, {"confidence", 0.9}}}},
                                              {"verdict", "accept"}, {"chosen", 1}, {"confidence", 0.9}, {"reason", "it is"}};
                    const QJsonObject message{{"content", QJsonArray{QJsonObject{{"type", "text"}, {"text", QString::fromUtf8(QJsonDocument(verdict).toJson())}}}},
                                              {"stop_reason", "end_turn"}, {"usage", QJsonObject{}}};
                    const QByteArray body = QJsonDocument(message).toJson();
                    const auto reply = [body, socket = QPointer<QTcpSocket>(socket)] {
                        if (!socket)
                            return;
                        socket->write("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nConnection: close\r\nContent-Length: " + QByteArray::number(body.size()) + "\r\n\r\n" + body);
                        socket->disconnectFromHost();
                    };
                    if (hold)
                        m_held << reply;
                    else
                        reply();
                });
            }
        });
    }

private:
    QVector<std::function<void()>> m_held;
};

bool ffmpeg(const QStringList &args)
{
    return QProcess::execute(toolPath(QStringLiteral("ffmpeg")), QStringList{QStringLiteral("-v"), QStringLiteral("error"), QStringLiteral("-y")} + args) == 0;
}

// 40 seconds of music, another song for every `pitch`: a source for ffmpeg.
QString song(int pitch)
{
    return QStringLiteral("aevalsrc=0.3*sin(2*PI*t*(%1+%2*mod(floor(t/1.5)\\,7)))+0.2*sin(2*PI*t*(%1*1.5+%2*mod(floor(t/2)\\,5))):s=48000:d=40").arg(pitch).arg(pitch / 7);
}

// Stands in for yt-dlp: this program again, started with MVPLAYER_TEST_SITE
// naming a folder. A search finds what search.json there lists. An upload is
// <video>.opus and <video>.mkv; without the first, its audio is site.opus.
// The account's audio and subtitles are offered for every video. What it is
// asked for is noted there ("<video>.<listen|preview|video|offer|audio|subs>",
// the second time with "-again" after it), is not answered while there is a
// file of that name with "hold-" before it, and is refused with "refuse-".
class FakeSite
{
public:
    explicit FakeSite(const QString &dir) : m_dir(dir)
    {
        QDir().mkpath(dir);
        qputenv("MVPLAYER_YTDLP", QCoreApplication::applicationFilePath().toUtf8());
        qputenv("MVPLAYER_TEST_SITE", dir.toUtf8());
    }
    ~FakeSite()
    {
        qunsetenv("MVPLAYER_YTDLP");
        qunsetenv("MVPLAYER_TEST_SITE");
    }
    bool ready() const
    {
        return ffmpeg({QStringLiteral("-f"), QStringLiteral("lavfi"), QStringLiteral("-i"), QStringLiteral("sine=f=440:d=4"),
                       QStringLiteral("-c:a"), QStringLiteral("libopus"), file(QStringLiteral("site.opus"))});
    }
    bool hold(const QString &what) const { return touch(file(QStringLiteral("hold-") + what)); }
    bool refuse(const QString &what) const { return touch(file(QStringLiteral("refuse-") + what)); }
    struct Upload {
        QString id, title, channel;
        bool verified = false;
    };
    // What a search finds: these uploads, in this order.
    bool list(const QVector<Upload> &uploads) const
    {
        QJsonArray entries;
        for (const Upload &u : uploads)
            entries << QJsonObject{{"id", u.id}, {"ie_key", "Youtube"}, {"title", u.title}, {"channel", u.channel}, {"duration", 40},
                                   {"view_count", 1000}, {"channel_is_verified", u.verified}};
        QFile found(file(QStringLiteral("search.json")));
        return found.open(QIODevice::WriteOnly) && found.write(QJsonDocument(QJsonObject{{"entries", entries}}).toJson()) > 0;
    }
    // The same of one song by one artist: each has this song and a picture.
    bool offer(const QStringList &videos, int pitch) const
    {
        QVector<Upload> uploads;
        for (const QString &video : videos) {
            uploads << Upload{video, QStringLiteral("Dee - Five"), QStringLiteral("Dee"), true};
            if (!ffmpeg({QStringLiteral("-f"), QStringLiteral("lavfi"), QStringLiteral("-i"), song(pitch), QStringLiteral("-c:a"), QStringLiteral("libopus"), file(video + QStringLiteral(".opus"))})
                || !ffmpeg({QStringLiteral("-f"), QStringLiteral("lavfi"), QStringLiteral("-i"), QStringLiteral("testsrc2=s=160x90:r=10:d=40"),
                            QStringLiteral("-c:v"), QStringLiteral("libx264"), file(video + QStringLiteral(".mkv"))}))
                return false;
        }
        return list(uploads);
    }
    bool release(const QString &what) const { return QFile::remove(file(QStringLiteral("hold-") + what)); }
    bool asked(const QString &what) const { return QFile::exists(file(what)); }

    static int run(const QStringList &args)
    {
        const QDir dir(qEnvironmentVariable("MVPLAYER_TEST_SITE"));
        if (!args.filter(QStringLiteral("ytsearch")).isEmpty()) {
            QFile found(dir.filePath(QStringLiteral("search.json")));
            std::puts(found.open(QIODevice::ReadOnly) ? found.readAll().constData() : R"({"entries": []})");
            return 0;
        }
        const QString video = args.last().section(QStringLiteral("watch?v="), 1);
        const QString name = QFileInfo(args.value(args.indexOf(QStringLiteral("-o")) + 1)).fileName();
        const QString what = video + (args.contains(QStringLiteral("-J")) ? QStringLiteral(".offer") : args.contains(QStringLiteral("--write-subs")) ? QStringLiteral(".subs")
                                      : name.startsWith(QLatin1String("audio.")) ? QStringLiteral(".listen") : name.startsWith(QLatin1String("preview.")) ? QStringLiteral(".preview") : name.startsWith(QLatin1String("video.")) ? QStringLiteral(".video")
                                                                                                                                                      : QStringLiteral(".audio"));
        touch(dir.filePath(dir.exists(what) ? what + QStringLiteral("-again") : what));
        if (dir.exists(QStringLiteral("refuse-") + what)) {
            std::fputs("ERROR: HTTP Error 429: Too Many Requests\n", stderr);
            return 1;
        }
        for (int i = 0; i < 1500 && dir.exists(QStringLiteral("hold-") + what); ++i)
            QThread::msleep(20);
        const QDir out = QFileInfo(args.value(args.indexOf(QStringLiteral("-o")) + 1)).absoluteDir();
        if (what.endsWith(QLatin1String(".offer"))) {
            std::puts(R"({"formats": [{"format_id": "774", "vcodec": "none", "acodec": "opus", "abr": 250}]})");
            return 0;
        }
        if (what.endsWith(QLatin1String(".audio"))) {
            QFile info(out.filePath(QStringLiteral("premium.info.json")));
            return QFile::copy(dir.filePath(QStringLiteral("site.opus")), out.filePath(QStringLiteral("premium.opus")))
                && info.open(QIODevice::WriteOnly) && info.write(R"({"abr": 250, "acodec": "opus"})") > 0 ? 0 : 1;
        }
        if (what.endsWith(QLatin1String(".listen"))) {
            QFile info(out.filePath(QStringLiteral("audio.info.json")));
            const QString own = dir.filePath(video + QStringLiteral(".opus"));
            return QFile::copy(QFile::exists(own) ? own : dir.filePath(QStringLiteral("site.opus")), out.filePath(QStringLiteral("audio.opus")))
                && info.open(QIODevice::WriteOnly)
                && info.write(QStringLiteral(R"({"abr": 96, "acodec": "opus", "title": "%1", "channel": "Somebody"})").arg(video).toUtf8()) > 0 ? 0 : 1;
        }
        if (what.endsWith(QLatin1String(".video")) || what.endsWith(QLatin1String(".preview")))
            return QFile::copy(dir.filePath(video + QStringLiteral(".mkv")), out.filePath(what.section(QLatin1Char('.'), -1) + QStringLiteral(".mkv"))) ? 0 : 1;
        QFile subs(out.filePath(QStringLiteral("subs.en.srv3")));
        return subs.open(QIODevice::WriteOnly)
            && subs.write(R"(<?xml version="1.0" encoding="utf-8" ?><timedtext format="3"><body><p t="1000" d="2000">Hello</p></body></timedtext>)") > 0 ? 0 : 1;
    }

private:
    static bool touch(const QString &path) { return QFile(path).open(QIODevice::WriteOnly); }
    QString m_dir;

public:
    QString file(const QString &name) const { return QDir(m_dir).filePath(name); }
};

// Such a song as a FLAC file, last changed an hour ago.
bool writeFlac(const QString &path, int pitch, const QString &title, const QString &artist, const QString &album)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    if (!ffmpeg({QStringLiteral("-f"), QStringLiteral("lavfi"), QStringLiteral("-i"), song(pitch), QStringLiteral("-metadata"), QStringLiteral("title=") + title,
                 QStringLiteral("-metadata"), QStringLiteral("artist=") + artist, QStringLiteral("-metadata"), QStringLiteral("album=") + album, path}))
        return false;
    QFile f(path);
    return f.open(QIODevice::ReadWrite) && f.setFileTime(QDateTime::currentDateTime().addSecs(-3600), QFileDevice::FileModificationTime);
}

// How much of a video's audio stream is demonstrably this file's (0..1).
double sameAs(const QString &video, int stream, const QString &song)
{
    std::vector<int16_t> theirs, ours;
    QString error;
    if (!AudioAlign::decodeMono(video, &theirs, nullptr, &error, stream) || !AudioAlign::decodeMono(song, &ours, nullptr, &error))
        return -1;
    const AudioAlign::Result r = AudioAlign::align(ours, theirs);
    return r.goodSec / r.trackSec;
}

// What ffprobe says of a file.
QString probed(const QString &file, const QString &entries, const QString &streams = {})
{
    QProcess p;
    QStringList args{QStringLiteral("-v"), QStringLiteral("error"), QStringLiteral("-show_entries"), entries, QStringLiteral("-of"), QStringLiteral("csv=p=0"), file};
    if (!streams.isEmpty())
        args = QStringList{QStringLiteral("-select_streams"), streams} + args;
    p.start(toolPath(QStringLiteral("ffprobe")), args);
    p.waitForFinished();
    return QString::fromUtf8(p.readAllStandardOutput()).split(QLatin1Char('\n'), Qt::SkipEmptyParts).join(QLatin1Char(' ')).remove(QLatin1Char('\r'));
}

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
        // One with a picture and YouTube's audio in it, accepted or waiting
        // for review with the track as its candidate.
        qint64 giveRealVideo(const QString &path, const QString &ytId, bool review = false)
        {
            const TrackInfo t = db->tracksByPath().value(path);
            VideoInfo v;
            v.ytId = ytId;
            v.title = v.ytTitle = t.title;
            v.path = mv + QStringLiteral("/%1/%1 [%2].mkv").arg(t.title, ytId);
            v.duration = 4;
            v.width = 160;
            v.height = 90;
            v.audioSource = QStringLiteral("youtube");
            v.review = review;
            QDir().mkpath(QFileInfo(v.path).absolutePath());
            if (t.id <= 0 || !ffmpeg({QStringLiteral("-f"), QStringLiteral("lavfi"), QStringLiteral("-i"), QStringLiteral("testsrc2=s=160x90:r=10:d=4"),
                                      QStringLiteral("-f"), QStringLiteral("lavfi"), QStringLiteral("-i"), QStringLiteral("sine=f=330:d=4"),
                                      QStringLiteral("-c:v"), QStringLiteral("libx264"), QStringLiteral("-c:a"), QStringLiteral("libopus"), v.path}))
                return 0;
            const qint64 id = db->insertVideo(v);
            if (review)
                db->addCandidate(id, t, 0, 1, QString());
            db->setTrackResult(t.id, review ? QStringLiteral("review") : QStringLiteral("done"), review ? 0 : id, QString());
            return id;
        }
        // The video of a track of the library, with the audio of `pitch` as
        // YouTube's and, `own`, the track's own before it.
        qint64 giveMusicVideo(const QString &path, const QString &ytId, int pitch, bool own)
        {
            const TrackInfo t = db->tracksByPath().value(path);
            VideoInfo v;
            v.ytId = ytId;
            v.ytTitle = QStringLiteral("Upload ") + ytId;
            v.title = t.title;
            v.artist = t.artist;
            v.album = t.album;
            v.path = mv + QStringLiteral("/%1 [%2].mkv").arg(t.title, ytId);
            v.duration = 40;
            v.width = 160;
            v.height = 90;
            v.ytAbr = 96;
            v.audioSource = own ? QStringLiteral("library") : QStringLiteral("youtube");
            v.ytStream = own ? 1 : 0;
            if (own) {
                v.reviewStart = 7;
                v.spans = {{7, 40, 7}};
            }
            QStringList args{QStringLiteral("-f"), QStringLiteral("lavfi"), QStringLiteral("-i"), QStringLiteral("testsrc2=s=160x90:r=10:d=40"),
                             QStringLiteral("-f"), QStringLiteral("lavfi"), QStringLiteral("-i"), song(pitch), QStringLiteral("-i"), path, QStringLiteral("-map"), QStringLiteral("0:v")};
            if (own)
                args << QStringLiteral("-map") << QStringLiteral("2:a") << QStringLiteral("-c:a:0") << QStringLiteral("flac");
            args << QStringLiteral("-map") << QStringLiteral("1:a") << (own ? QStringLiteral("-c:a:1") : QStringLiteral("-c:a:0")) << QStringLiteral("libopus")
                 << QStringLiteral("-c:v") << QStringLiteral("libx264") << QStringLiteral("-metadata") << QStringLiteral("title=") + t.title << v.path;
            if (t.id <= 0 || !ffmpeg(args))
                return 0;
            const qint64 id = db->insertVideo(v);
            db->setTrackResult(t.id, QStringLiteral("done"), id, QString());
            return id;
        }
        // That video taken back for review, with the track as its candidate:
        // `stream` of its audio is the track's (from 1), or none (0).
        bool putUnderReview(qint64 videoId, const QString &path, int stream)
        {
            const TrackInfo t = db->tracksByPath().value(path);
            db->setVideoReview(videoId, true);
            db->addCandidate(videoId, t, stream, 0.9, QString());
            db->setTrackResult(t.id, QStringLiteral("review"), 0, QString());
            return db->candidacies(t).size() == 1;
        }
        std::optional<VideoInfo> videoOf(const QString &path) const { return db->video(db->tracksByPath().value(path).videoId); }
        bool replace(qint64 videoId, const QString &ytId)
        {
            QSignalSpy idle(importer.get(), &ImportManager::idle);
            return importer->replaceWith(videoId, ytId) && idle.wait(60000);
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
        QVERIFY(ffmpeg({QStringLiteral("-f"), QStringLiteral("lavfi"), QStringLiteral("-i"), QStringLiteral("testsrc2=s=160x90:r=10:d=10"),
                        QStringLiteral("-c:v"), QStringLiteral("libx264"), v.path}));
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

    // Bugs caught: 0, False positives: 0
    // The quality check and the fetch of subtitles take hours on a large
    // library. A video that goes back to review meanwhile stays there, and
    // one that is deleted does not come back, in whole or in part.
    void videosThatChangeDuringAPass()
    {
        Library lib;
        const FakeSite site(lib.tmp.filePath(QStringLiteral("site")));
        QVERIFY(site.ready());
        const auto file = [&lib](const char *name) { return lib.music + QStringLiteral("/A/%1.wav").arg(QLatin1String(name)); };
        for (const char *name : {"plain", "back", "gone", "later", "unsubbed"})
            QVERIFY(writeSong(file(name)));
        QFile cookies(lib.tmp.filePath(QStringLiteral("cookies.txt")));
        QVERIFY(cookies.open(QIODevice::WriteOnly) && cookies.write("# Netscape HTTP Cookie File\n.youtube.com\tTRUE\t/\tTRUE\t0\tSID\ttest\n") > 0);
        cookies.close();
        ImportSettings settings = lib.settings();
        settings.cookiesFile = cookies.fileName();
        settings.replaceAudio = false;
        settings.subtitleLangs = {QStringLiteral("en")};
        lib.importer->setSettings(settings);
        lib.importer->setKeepsUndo(true);
        QVERIFY(lib.settle());
        const qint64 plain = lib.giveRealVideo(file("plain"), QStringLiteral("plain"));
        const qint64 back = lib.giveRealVideo(file("back"), QStringLiteral("back"), true);
        const qint64 gone = lib.giveRealVideo(file("gone"), QStringLiteral("gone"));
        const qint64 later = lib.giveRealVideo(file("later"), QStringLiteral("later"));
        const qint64 unsubbed = lib.giveRealVideo(file("unsubbed"), QStringLiteral("unsubbed"));
        QVERIFY(plain > 0 && back > 0 && gone > 0 && later > 0 && unsubbed > 0);
        const QString goneFolder = lib.mv + QStringLiteral("/gone"), laterFolder = lib.mv + QStringLiteral("/later"), unsubbedFolder = lib.mv + QStringLiteral("/unsubbed");

        lib.importer->approveVideo(back, 0);
        QTRY_VERIFY_WITH_TIMEOUT(lib.importer->undoAvailable(), 30000);
        QVERIFY(!lib.db->video(back)->review);
        // The songs of three videos leave the library: they are untracked.
        QVERIFY(QFile::remove(file("gone")) && QFile::remove(file("later")) && QFile::remove(file("unsubbed")));
        QVERIFY(lib.settle());
        QCOMPARE(lib.importer->untrackedIds(), QSet<qint64>({gone, later, unsubbed}));

        // One goes back to review while the check asks about it; two are
        // deleted, one while its new audio downloads, one before its turn.
        QVERIFY(site.hold(QStringLiteral("back.offer")) && site.hold(QStringLiteral("gone.audio")));
        QSignalSpy idle(lib.importer.get(), &ImportManager::idle);
        lib.importer->checkQuality();
        QTRY_VERIFY_WITH_TIMEOUT(site.asked(QStringLiteral("back.offer")), 30000);
        lib.importer->undoVerdict();
        QTRY_VERIFY_WITH_TIMEOUT(lib.db->video(back)->review, 30000);
        QVERIFY(site.release(QStringLiteral("back.offer")));
        QTRY_VERIFY_WITH_TIMEOUT(site.asked(QStringLiteral("gone.audio")), 30000);
        QVERIFY(lib.importer->deleteUntracked(gone) && lib.importer->deleteUntracked(later));
        QVERIFY(site.release(QStringLiteral("gone.audio")));
        QVERIFY(idle.wait(30000));

        QCOMPARE(lib.db->video(plain)->ytAbr, 250.);
        QVERIFY(lib.db->video(back)->review && !lib.db->video(back)->vouched);
        QVERIFY(!site.asked(QStringLiteral("back.audio")));
        QCOMPARE(lib.importer->qualityTotal(), 4); // not the one deleted before its turn
        QCOMPARE(lib.importer->qualityChecked(), 4);
        QVERIFY(!lib.db->video(gone) && !QFile::exists(goneFolder));
        QVERIFY(!lib.db->video(later) && !QFile::exists(laterFolder) && !site.asked(QStringLiteral("later.offer")));

        // The same with a video whose subtitles are being fetched, in a folder
        // that stays: the artist has another one.
        QFile other(unsubbedFolder + QStringLiteral("/other.mkv"));
        QVERIFY(other.open(QIODevice::WriteOnly));
        other.close();
        QVERIFY(site.hold(QStringLiteral("unsubbed.subs")));
        lib.importer->fetchSubtitles();
        QTRY_VERIFY_WITH_TIMEOUT(site.asked(QStringLiteral("unsubbed.subs")), 30000);
        QVERIFY(lib.importer->deleteUntracked(unsubbed));
        QVERIFY(site.release(QStringLiteral("unsubbed.subs")));
        QVERIFY(idle.wait(30000));
        QVERIFY(QFile::exists(lib.mv + QStringLiteral("/plain/plain [plain].en.srt")));
        QVERIFY(!lib.db->video(unsubbed));
        QCOMPARE(QDir(unsubbedFolder).entryList(QDir::Files), QStringList{QStringLiteral("other.mkv")});
    }

    // Bugs caught: 0, False positives: 0
    // Replace… with an upload that is another track's video (J3): it is this
    // track's from then on, with its audio where that fits, YouTube's where
    // it does not, its tags and its timing. The choice counts as accepted.
    void replaceWithAnotherTracksVideo()
    {
        Library lib;
        const FakeSite site(lib.tmp.filePath(QStringLiteral("site")));
        const QString alpha = lib.music + QStringLiteral("/alpha.flac"), beta = lib.music + QStringLiteral("/beta.flac"), gamma = lib.music + QStringLiteral("/gamma.flac");
        QVERIFY(writeFlac(alpha, 262, QStringLiteral("Alpha"), QStringLiteral("Ann"), QString()));
        QVERIFY(writeFlac(beta, 392, QStringLiteral("Beta"), QStringLiteral("Ann"), QStringLiteral("Two")));
        QVERIFY(writeFlac(gamma, 330, QStringLiteral("Gamma"), QStringLiteral("Ann"), QStringLiteral("Three")));
        lib.importer->setSettings(lib.settings());
        QVERIFY(lib.settle());
        // Alpha has the video of Beta's song.
        const qint64 shared = lib.giveMusicVideo(alpha, QStringLiteral("shared"), 392, true);
        const qint64 betas = lib.giveMusicVideo(beta, QStringLiteral("betas"), 523, false), gammas = lib.giveMusicVideo(gamma, QStringLiteral("gammas"), 587, false);
        QVERIFY(shared > 0 && betas > 0 && gammas > 0);
        const QString betasFile = lib.db->video(betas)->path;
        const TrackInfo betaTrack = lib.db->tracksByPath().value(beta);
        lib.db->rejectVideoFor(betaTrack, QStringLiteral("shared")); // turned down once, and wanted after all

        QVERIFY(lib.replace(betas, QStringLiteral("shared")));
        std::optional<VideoInfo> v = lib.videoOf(beta);
        QVERIFY(v && v->id == shared && v->vouched && !v->review);
        QVERIFY(!lib.videoOf(alpha) && !lib.db->video(betas) && !QFile::exists(betasFile));
        QVERIFY(!lib.db->videoRejectedFor(betaTrack, QStringLiteral("shared")));
        QCOMPARE(v->title + v->album, QStringLiteral("BetaTwo"));
        QCOMPARE(probed(v->path, QStringLiteral("format_tags=title")), QStringLiteral("Beta"));
        QCOMPARE(v->audioSource, QStringLiteral("library"));
        QCOMPARE(probed(v->path, QStringLiteral("stream=codec_name"), QStringLiteral("a")), QStringLiteral("flac opus"));
        QVERIFY2(sameAs(v->path, 0, beta) > 0.9, "the file does not play Beta");
        QVERIFY(qAbs(videoTimeOfTrack(v->spans, v->reviewStart, 20) - 20) < 0.1);

        // Not Gamma's song, taken all the same: it keeps its own audio.
        QVERIFY(lib.replace(gammas, QStringLiteral("shared")));
        v = lib.videoOf(gamma);
        QVERIFY(v && v->id == shared && v->vouched && !lib.videoOf(beta));
        QCOMPARE(v->title, QStringLiteral("Gamma"));
        QCOMPARE(probed(v->path, QStringLiteral("format_tags=title,album")), QStringLiteral("Gamma,Three"));
        QCOMPARE(v->audioSource, QStringLiteral("youtube"));
        QCOMPARE(probed(v->path, QStringLiteral("stream=codec_name"), QStringLiteral("a")), QStringLiteral("opus"));
        QVERIFY(v->spans.isEmpty() && v->reviewStart == 0);

        // Nor Alpha's, from a video that had YouTube's audio alone already.
        const qint64 alphas = lib.giveMusicVideo(alpha, QStringLiteral("alphas"), 587, false);
        QVERIFY(alphas > 0 && lib.replace(alphas, QStringLiteral("shared")));
        v = lib.videoOf(alpha);
        QVERIFY(v && v->id == shared && !lib.videoOf(gamma));
        QCOMPARE(probed(v->path, QStringLiteral("format_tags=title,album")), QStringLiteral("Alpha")); // (it has no album)
        QCOMPARE(probed(v->path, QStringLiteral("stream=codec_name"), QStringLiteral("a")), QStringLiteral("opus"));
        QVERIFY(!site.asked(QStringLiteral("shared.video"))); // it was there
    }

    // Bugs caught: 0, False positives: 0
    // The dialog's search (J1) listens to eight uploads: those that name the
    // song before the artist's other songs, which all score higher for being
    // on the artist's own channel; and by score where none names it.
    void replaceSearchListensToTheSongFirst_data()
    {
        QTest::addColumn<QString>("reuploads"); // the title both re-uploads have
        QTest::addColumn<QStringList>("heard");
        QTest::addColumn<QStringList>("offered");
        QTest::newRow("re-uploads name the song") << QStringLiteral("Ann - Beta")
            << QStringList{QStringLiteral("again"), QStringLiteral("lyrics"), QStringLiteral("song9"), QStringLiteral("song1"),
                           QStringLiteral("song2"), QStringLiteral("song3"), QStringLiteral("song4"), QStringLiteral("song5")}
            << QStringList{QStringLiteral("again"), QStringLiteral("lyrics")};
        QTest::newRow("no upload names it") << QStringLiteral("Ann - B side")
            << QStringList{QStringLiteral("song9"), QStringLiteral("song1"), QStringLiteral("song2"), QStringLiteral("song3"),
                           QStringLiteral("song4"), QStringLiteral("song5"), QStringLiteral("song6"), QStringLiteral("song7")}
            << QStringList{};
    }
    void replaceSearchListensToTheSongFirst()
    {
        QFETCH(QString, reuploads);
        qputenv("MVPLAYER_NO_MUSICBRAINZ", "1");
        const auto unset = qScopeGuard([] { qunsetenv("MVPLAYER_NO_MUSICBRAINZ"); });
        Library lib;
        const FakeSite site(lib.tmp.filePath(QStringLiteral("site")));
        const QString beta = lib.music + QStringLiteral("/beta.flac");
        QVERIFY(writeFlac(beta, 392, QStringLiteral("Beta"), QStringLiteral("Ann"), QStringLiteral("Two")));
        ImportSettings settings = lib.settings();
        settings.skipStillImages = false;
        lib.importer->setSettings(settings);
        QVERIFY(lib.settle());
        const qint64 old = lib.giveMusicVideo(beta, QStringLiteral("old"), 523, false);
        QVERIFY(old > 0);

        // In YouTube's order: a re-upload with the lyrics, nine other songs
        // on the artist's channel, the last a music video, and a re-upload
        // without a word against it.
        QVector<FakeSite::Upload> uploads{{QStringLiteral("lyrics"), reuploads + QStringLiteral(" (lyrics)"), QStringLiteral("Somebody"), false}};
        for (int i = 1; i <= 9; ++i)
            uploads << FakeSite::Upload{QStringLiteral("song%1").arg(i), QStringLiteral("Ann - Other %1").arg(i) + (i == 9 ? QStringLiteral(" MV") : QString()), QStringLiteral("Ann"), true};
        uploads << FakeSite::Upload{QStringLiteral("again"), reuploads, QStringLiteral("Somebody else"), false};
        QVERIFY(site.ready() && site.list(uploads));
        for (const QString &video : {QStringLiteral("lyrics"), QStringLiteral("again")})
            QVERIFY(ffmpeg({QStringLiteral("-f"), QStringLiteral("lavfi"), QStringLiteral("-i"), song(392), QStringLiteral("-c:a"), QStringLiteral("libopus"), site.file(video + QStringLiteral(".opus"))}));

        QStringList heard, offered;
        bool answered = false;
        const QObject here; // (told in this thread)
        connect(lib.importer.get(), &ImportManager::replaceStageChanged, &here, [&](qint64, const QString &stage) {
            for (const FakeSite::Upload &u : std::as_const(uploads)) {
                if (stage == QStringLiteral("Checking audio: ") + u.title)
                    heard << u.id;
            }
        });
        connect(lib.importer.get(), &ImportManager::replaceOptions, &here, [&](qint64, const QVariantList &options, const QString &) {
            for (const QVariant &o : options)
                offered << o.toMap().value(QStringLiteral("id")).toString();
            answered = true;
        });
        QVERIFY(lib.importer->replaceSearch(old));
        QTRY_VERIFY_WITH_TIMEOUT(answered, 60000);
        QTEST(heard, "heard");
        QTEST(offered, "offered");
    }

    // Bugs caught: 0, False positives: 0
    // Replace… with an upload that has 20 seconds before the song: where the
    // song sits in the video is known, so that switching from the song to
    // its video goes on at the same moment.
    void replaceWithAnUploadThatHasAnIntro()
    {
        Library lib;
        const FakeSite site(lib.tmp.filePath(QStringLiteral("site")));
        const QString beta = lib.music + QStringLiteral("/beta.flac");
        QVERIFY(writeFlac(beta, 392, QStringLiteral("Beta"), QStringLiteral("Ann"), QStringLiteral("Two")));
        lib.importer->setSettings(lib.settings());
        QVERIFY(lib.settle());
        const qint64 old = lib.giveMusicVideo(beta, QStringLiteral("old"), 523, false);
        QVERIFY(old > 0);
        QVERIFY(ffmpeg({QStringLiteral("-f"), QStringLiteral("lavfi"), QStringLiteral("-i"), QStringLiteral("aevalsrc=0.2*sin(2*PI*t*140)*sin(2*PI*t*3):s=48000:d=20"),
                        QStringLiteral("-f"), QStringLiteral("lavfi"), QStringLiteral("-i"), song(392), QStringLiteral("-filter_complex"), QStringLiteral("[0:a][1:a]concat=n=2:v=0:a=1"),
                        QStringLiteral("-c:a"), QStringLiteral("libopus"), site.file(QStringLiteral("intro.opus"))}));
        QVERIFY(ffmpeg({QStringLiteral("-f"), QStringLiteral("lavfi"), QStringLiteral("-i"), QStringLiteral("testsrc2=s=160x90:r=10:d=60"),
                        QStringLiteral("-c:v"), QStringLiteral("libx264"), site.file(QStringLiteral("intro.mkv"))}));

        QVERIFY(lib.replace(old, QStringLiteral("intro")));
        const std::optional<VideoInfo> v = lib.videoOf(beta);
        QVERIFY(v && v->ytId == QLatin1String("intro") && v->vouched && !lib.db->video(old));
        QCOMPARE(v->audioSource, QStringLiteral("library"));
        QVERIFY(qAbs(v->reviewStart - 20) < 0.5);
        QVERIFY(qAbs(videoTimeOfTrack(v->spans, v->reviewStart, 10) - 30) < 0.1);
    }

    // Bugs caught: 0, False positives: 0
    // The upload is chosen for one track while an import brings it in for
    // another of the same name: one of them waits for the other, and there is
    // one video of it, with a file that plays.
    void replaceWhileTheUploadIsImported()
    {
        qputenv("MVPLAYER_NO_MUSICBRAINZ", "1");
        qputenv("MVPLAYER_MIN_TRACK_SECS", "20");
        const auto unset = qScopeGuard([] { qunsetenv("MVPLAYER_NO_MUSICBRAINZ"); qunsetenv("MVPLAYER_MIN_TRACK_SECS"); });
        Library lib;
        const FakeSite site(lib.tmp.filePath(QStringLiteral("site")));
        const QString looked = lib.music + QStringLiteral("/look/five.flac"), other = lib.music + QStringLiteral("/other/five.flac");
        QVERIFY(writeFlac(other, 330, QStringLiteral("Five"), QStringLiteral("Dee"), QStringLiteral("Live")));
        ImportSettings settings = lib.settings();
        settings.musicDirs = {lib.music + QStringLiteral("/look")};
        settings.skipStillImages = false;
        QVERIFY(QDir().mkpath(settings.musicDirs.first()));
        lib.importer->setSettings(settings);
        QVERIFY(lib.settle());
        const qint64 old = lib.giveMusicVideo(other, QStringLiteral("old"), 523, false);
        QVERIFY(old > 0);
        QVERIFY(site.offer({QStringLiteral("up")}, 262));

        QVERIFY(site.hold(QStringLiteral("up.video")));
        QVERIFY(writeFlac(looked, 262, QStringLiteral("Five"), QStringLiteral("Dee"), QStringLiteral("Single")));
        QSignalSpy idle(lib.importer.get(), &ImportManager::idle);
        lib.importer->rescan();
        QTRY_VERIFY_WITH_TIMEOUT(site.asked(QStringLiteral("up.video")), 30000);
        bool started = false;
        const QObject here; // (told in this thread)
        connect(lib.importer.get(), &ImportManager::replaceStageChanged, &here, [&] { started = true; });
        QVERIFY(lib.importer->replaceWith(old, QStringLiteral("up")));
        QTRY_VERIFY_WITH_TIMEOUT(started, 30000);
        QVERIFY(site.release(QStringLiteral("up.video")));
        QVERIFY(idle.wait(60000));

        QVERIFY(!site.asked(QStringLiteral("up.video-again")));
        const std::optional<VideoInfo> v = lib.db->videoByYtId(QStringLiteral("up"));
        QVERIFY(v.has_value());
        QVERIFY(QFile::exists(v->path));
        QCOMPARE(probed(v->path, QStringLiteral("stream=codec_name"), QStringLiteral("v")), QStringLiteral("h264"));
        QCOMPARE(lib.db->tracksForVideo(v->id).size(), 1);
        QVERIFY(!lib.db->video(old));
    }

    // Bugs caught: 0, False positives: 0
    // Replace… with an upload that waits for review: it plays the track's
    // audio only where that fits, and no other track is its candidate after.
    void replaceWithAnUploadUnderReview()
    {
        Library lib;
        const FakeSite site(lib.tmp.filePath(QStringLiteral("site")));
        const QString alpha = lib.music + QStringLiteral("/alpha.flac"), beta = lib.music + QStringLiteral("/beta.flac"), gamma = lib.music + QStringLiteral("/gamma.flac");
        QVERIFY(writeFlac(alpha, 262, QStringLiteral("Alpha"), QStringLiteral("Ann"), QStringLiteral("One")));
        QVERIFY(writeFlac(beta, 392, QStringLiteral("Beta"), QStringLiteral("Ann"), QStringLiteral("Two")));
        QVERIFY(writeFlac(gamma, 330, QStringLiteral("Gamma"), QStringLiteral("Ann"), QStringLiteral("Three")));
        lib.importer->setSettings(lib.settings());
        QVERIFY(lib.settle());
        const qint64 first = lib.giveMusicVideo(beta, QStringLiteral("first"), 523, false);
        const qint64 unlike = lib.giveMusicVideo(alpha, QStringLiteral("unlike"), 262, true);
        QVERIFY(first > 0 && unlike > 0 && lib.putUnderReview(unlike, alpha, 1));

        // Alpha's song, taken for Beta: it plays its own audio.
        QVERIFY(lib.replace(first, QStringLiteral("unlike")));
        std::optional<VideoInfo> v = lib.videoOf(beta);
        QVERIFY(v && v->id == unlike && v->vouched && !v->review && !lib.db->video(first));
        QCOMPARE(v->audioSource, QStringLiteral("youtube"));
        QCOMPARE(probed(v->path, QStringLiteral("stream=codec_name"), QStringLiteral("a")), QStringLiteral("opus"));
        TrackInfo other = lib.db->tracksByPath().value(alpha);
        QVERIFY(lib.db->candidacies(other).isEmpty());
        QCOMPARE(other.state, QStringLiteral("not_found"));

        // Beta's song: Beta's audio.
        const qint64 like = lib.giveMusicVideo(alpha, QStringLiteral("like"), 392, false);
        QVERIFY(like > 0 && lib.putUnderReview(like, alpha, 0));
        QVERIFY(lib.replace(unlike, QStringLiteral("like")));
        v = lib.videoOf(beta);
        QVERIFY(v && v->id == like && !v->review && !lib.db->video(unlike));
        QCOMPARE(v->audioSource, QStringLiteral("library"));
        QVERIFY2(sameAs(v->path, 0, beta) > 0.9, "the file does not play Beta");

        // One that has Beta's audio already; and while it is accepted, Gamma
        // takes over the video Beta had: that is Gamma's then, and stays.
        const qint64 heard = lib.giveMusicVideo(beta, QStringLiteral("heard"), 392, true);
        QVERIFY(heard > 0 && lib.putUnderReview(heard, beta, 2));
        v = lib.db->video(heard);
        const QString card = lib.tmp.filePath(QStringLiteral("card.mkv")); // (Gamma's audio is in it too, before Beta's)
        QVERIFY(ffmpeg({QStringLiteral("-i"), v->path, QStringLiteral("-i"), gamma, QStringLiteral("-map"), QStringLiteral("0:v"), QStringLiteral("-map"), QStringLiteral("1:a"),
                        QStringLiteral("-map"), QStringLiteral("0:a"), QStringLiteral("-c"), QStringLiteral("copy"),
                        QStringLiteral("-metadata:s:a:1"), QStringLiteral("MVPLAYER_SEGMENTS=7-40"), card}));
        QVERIFY(QFile::remove(v->path) && QFile::rename(card, v->path));
        v->ytStream = 2;
        lib.db->updateVideoMedia(*v);
        lib.db->setTrackResult(lib.db->tracksByPath().value(beta).id, QStringLiteral("done"), like, QString());
        connect(lib.importer.get(), &ImportManager::videoChanged, this, [&](qint64 id) {
            if (id == heard)
                lib.db->setTrackResult(lib.db->tracksByPath().value(gamma).id, QStringLiteral("done"), like, QString());
        }, Qt::DirectConnection);
        QVERIFY(lib.replace(like, QStringLiteral("heard")));
        v = lib.videoOf(beta);
        QVERIFY(v && v->id == heard && !v->review);
        QCOMPARE(v->audioSource, QStringLiteral("library"));
        QCOMPARE(probed(v->path, QStringLiteral("stream=codec_name:stream_tags=MVPLAYER_SEGMENTS"), QStringLiteral("a")), QStringLiteral("flac,7-40 opus"));
        QVERIFY2(sameAs(v->path, 0, beta) > 0.9, "the file does not play Beta");
        v = lib.videoOf(gamma);
        QVERIFY(v && v->id == like && lib.hasFile(like));
    }

    // Bugs caught: 0, False positives: 0
    // A Replace… that cannot be finished takes nothing from anyone: where the
    // song cannot be read, and where the chosen upload is deleted meanwhile.
    void replaceThatFails()
    {
        Library lib;
        const FakeSite site(lib.tmp.filePath(QStringLiteral("site")));
        const QString alpha = lib.music + QStringLiteral("/alpha.flac"), beta = lib.music + QStringLiteral("/beta.flac");
        QVERIFY(writeFlac(alpha, 392, QStringLiteral("Alpha"), QStringLiteral("Ann"), QStringLiteral("One")));
        QVERIFY(writeFlac(beta, 392, QStringLiteral("Beta"), QStringLiteral("Ann"), QStringLiteral("Two")));
        lib.importer->setSettings(lib.settings());
        QVERIFY(lib.settle());
        const qint64 shared = lib.giveMusicVideo(alpha, QStringLiteral("shared"), 392, true), betas = lib.giveMusicVideo(beta, QStringLiteral("betas"), 523, false);
        QVERIFY(shared > 0 && betas > 0);
        const QString sharedFile = lib.db->video(shared)->path;

        const QMetaObject::Connection deleting = connect(lib.importer.get(), &ImportManager::replaceStageChanged, this, [&](qint64, const QString &stage) {
            if (stage.startsWith(QLatin1String("Muxing")))
                lib.db->removeVideo(shared);
        }, Qt::DirectConnection);
        QVERIFY(lib.replace(betas, QStringLiteral("shared")));
        QVERIFY(disconnect(deleting));
        QVERIFY(!lib.db->video(shared) && !QFile::exists(sharedFile));
        QVERIFY(lib.videoOf(beta) && lib.videoOf(beta)->id == betas && lib.hasFile(betas));

        const qint64 again = lib.giveMusicVideo(alpha, QStringLiteral("shared"), 392, true);
        QVERIFY(again > 0);
        QFile flac(beta);
        QVERIFY(flac.open(QIODevice::WriteOnly) && flac.write("not a song") > 0);
        flac.close();
        QVERIFY(lib.replace(betas, QStringLiteral("shared")));
        QVERIFY(lib.videoOf(alpha) && lib.videoOf(alpha)->id == again && lib.hasFile(again));
        QVERIFY(lib.videoOf(beta) && lib.videoOf(beta)->id == betas && lib.hasFile(betas));
        QCOMPARE(probed(sharedFile, QStringLiteral("stream=codec_name"), QStringLiteral("a")), QStringLiteral("flac opus"));
    }

    // Bugs caught: 0, False positives: 0
    // Replace… with an upload that the judge looks at for another track of
    // the same name. A lookup that YouTube stopped halfway does not keep the
    // upload to itself; and a verdict that comes when the upload is another
    // track's by then leaves its file as it is.
    void replaceWhileTheJudgeIsAsked_data()
    {
        QTest::addColumn<bool>("stopped");
        QTest::newRow("the lookup was stopped") << true;
        QTest::newRow("the verdict comes later") << false;
    }
    void replaceWhileTheJudgeIsAsked()
    {
        QFETCH(bool, stopped);
        FakeJudge judge;
        judge.picks = {QStringLiteral("up"), QStringLiteral("next")};
        qputenv("MVPLAYER_CLAUDE_API", QStringLiteral("http://127.0.0.1:%1").arg(judge.serverPort()).toUtf8());
        qputenv("MVPLAYER_NO_MUSICBRAINZ", "1");
        qputenv("MVPLAYER_MIN_TRACK_SECS", "20");
        const auto unset = qScopeGuard([] { qunsetenv("MVPLAYER_CLAUDE_API"); qunsetenv("MVPLAYER_NO_MUSICBRAINZ"); qunsetenv("MVPLAYER_MIN_TRACK_SECS"); });
        Library lib;
        const FakeSite site(lib.tmp.filePath(QStringLiteral("site")));
        QFile key(lib.tmp.filePath(QStringLiteral("key")));
        QVERIFY(key.open(QIODevice::WriteOnly) && key.write("sk-ant-test-00000000000000000000\n") > 0);
        key.close();
        const QString looked = lib.music + QStringLiteral("/look/five.flac"), other = lib.music + QStringLiteral("/other/five.flac");
        QVERIFY(writeFlac(other, 330, QStringLiteral("Five"), QStringLiteral("Dee"), QStringLiteral("Live")));
        ImportSettings settings = lib.settings();
        settings.musicDirs = {lib.music + QStringLiteral("/look")};
        settings.judgeMode = QStringLiteral("judge");
        settings.judgeKeyFile = key.fileName();
        QVERIFY(QDir().mkpath(settings.musicDirs.first()));
        lib.importer->setSettings(settings);
        QVERIFY(lib.settle());
        const qint64 old = lib.giveMusicVideo(other, QStringLiteral("old"), 523, false);
        QVERIFY(old > 0);
        QVERIFY(site.offer({QStringLiteral("up"), QStringLiteral("next")}, 262));
        QVERIFY(!stopped || site.refuse(QStringLiteral("next.listen")));

        QVERIFY(site.hold(QStringLiteral("up.listen")));
        QVERIFY(writeFlac(looked, 262, QStringLiteral("Five"), QStringLiteral("Dee"), QStringLiteral("Single")));
        QSignalSpy idle(lib.importer.get(), &ImportManager::idle);
        lib.importer->rescan();
        QTRY_VERIFY_WITH_TIMEOUT(site.asked(QStringLiteral("up.listen")), 30000);
        const qsizetype questions = judge.images.size();
        judge.hold = true; // the verdict
        QVERIFY(site.release(QStringLiteral("up.listen")));
        if (stopped)
            QTRY_VERIFY_WITH_TIMEOUT(lib.importer->paused(), 60000);
        else
            QTRY_VERIFY_WITH_TIMEOUT(judge.images.size() > questions, 60000);

        QVERIFY(lib.importer->replaceWith(old, QStringLiteral("up")));
        QTRY_VERIFY_WITH_TIMEOUT(!lib.importer->replacing(), 60000);
        judge.answer();
        if (!stopped)
            QVERIFY(idle.wait(60000));
        const std::optional<VideoInfo> v = lib.videoOf(other);
        QVERIFY(v && v->ytId == QLatin1String("up") && !lib.db->video(old));
        QCOMPARE(v->audioSource, QStringLiteral("youtube"));
        QCOMPARE(probed(v->path, QStringLiteral("stream=codec_name"), QStringLiteral("a")), QStringLiteral("opus"));
    }
};

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    if (qEnvironmentVariableIsSet("MVPLAYER_TEST_SITE"))
        return FakeSite::run(app.arguments());
    ImportManagerTest test;
    return QTest::qExec(&test, argc, argv);
}
#include "ImportManagerTest.moc"
