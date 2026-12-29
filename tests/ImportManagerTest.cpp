#include "core/AudioAlign.h"
#include "core/Database.h"
#include "core/ImportManager.h"
#include "core/Judge.h"
#include "core/LibraryScanner.h"
#include "core/Subtitles.h"
#include "core/Util.h"

#include <QtTest>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPointer>
#include <QProcess>
#include <QSignalSpy>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QSqlRecord>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>

#include <csignal>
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
    QString says = QStringLiteral("accept"); // its verdict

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
                                              {"verdict", says}, {"chosen", 1}, {"confidence", 0.9}, {"reason", "it is"}};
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
// file of that name with "hold-" before it (with "cling-" as well, it does not
// end when told to either, only when killed), and is refused with "refuse-".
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
    bool cling(const QString &what) const { return hold(what) && touch(file(QStringLiteral("cling-") + what)); }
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
    // An upload with this song after `intro` seconds of something else.
    bool offerWithIntro(const QString &video, int pitch, int intro) const
    {
        return ffmpeg({QStringLiteral("-f"), QStringLiteral("lavfi"), QStringLiteral("-i"), QStringLiteral("aevalsrc=0.2*sin(2*PI*t*140)*sin(2*PI*t*3):s=48000:d=%1").arg(intro),
                       QStringLiteral("-f"), QStringLiteral("lavfi"), QStringLiteral("-i"), song(pitch), QStringLiteral("-filter_complex"), QStringLiteral("[0:a][1:a]concat=n=2:v=0:a=1"),
                       QStringLiteral("-c:a"), QStringLiteral("libopus"), file(video + QStringLiteral(".opus"))})
            && ffmpeg({QStringLiteral("-f"), QStringLiteral("lavfi"), QStringLiteral("-i"), QStringLiteral("testsrc2=s=160x90:r=10:d=%1").arg(40 + intro),
                       QStringLiteral("-c:v"), QStringLiteral("libx264"), file(video + QStringLiteral(".mkv"))});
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
        if (dir.exists(QStringLiteral("cling-") + what))
            std::signal(SIGTERM, SIG_IGN);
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
        // One in a folder of its own with everything that can be known of a
        // video and kept beside it. (What is in the files is not looked at.)
        qint64 giveWholeVideo(const QString &path, const QString &ytId)
        {
            const TrackInfo t = db->tracksByPath().value(path);
            const QString base = mv + QStringLiteral("/Thé %1/%1 ☆ [%2]").arg(t.title, ytId);
            VideoInfo v;
            v.ytId = ytId;
            v.ytTitle = QStringLiteral("Upload ") + ytId;
            v.ytChannel = QStringLiteral("A channel");
            v.ytChannelId = QStringLiteral("UC") + ytId;
            v.ytChannelHandle = QStringLiteral("@channel");
            v.ytChannelSubs = 7;
            v.ytChannelVerified = true;
            v.ytDate = QStringLiteral("2020-02-02");
            v.ytDescription = QStringLiteral("About ") + ytId;
            v.path = base + QStringLiteral(".mkv");
            v.thumb = base + QStringLiteral(".jpg");
            v.title = t.title;
            v.artist = v.albumArtist = QStringLiteral("The ") + t.title;
            v.album = QStringLiteral("Album");
            v.genre = QStringLiteral("Pop");
            v.year = 2020;
            v.trackNo = 3;
            v.tags = {{QStringLiteral("MOOD"), QStringLiteral("fine")}};
            v.duration = 40;
            v.width = 160;
            v.height = 90;
            v.fps = 25;
            v.vcodec = QStringLiteral("h264");
            v.audioSource = QStringLiteral("library");
            v.audioDetail = QStringLiteral("FLAC");
            v.ytAbr = 130;
            v.ytStream = 1;
            v.reviewStart = 7;
            v.reviewEnd = 39;
            v.spans = {{7, 40, 7}};
            v.vouched = true;
            v.addedAt = 1700000000;
            if (t.id <= 0 || !QDir().mkpath(QFileInfo(v.path).absolutePath()))
                return 0;
            for (const char *kind : {".mkv", ".jpg", ".en.srt", ".ja.ass"}) {
                QFile file(base + QLatin1String(kind));
                if (!file.open(QIODevice::WriteOnly) || file.write(ytId.toUtf8() + kind) <= 0)
                    return 0;
            }
            const qint64 id = db->insertVideo(v);
            db->setTrackResult(t.id, QStringLiteral("done"), id, QStringLiteral("found"));
            return id;
        }
        // Everything a table of the database holds, a line for each row.
        QStringList rows(const QString &table) const
        {
            QStringList out;
            {
                QSqlDatabase look = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), QStringLiteral("look"));
                look.setDatabaseName(QDir(ImportManager::dataDir(mv)).filePath(QStringLiteral("library.db")));
                look.open();
                QSqlQuery q(QStringLiteral("SELECT * FROM %1 ORDER BY id").arg(table), look);
                while (q.next()) {
                    QStringList row;
                    for (int i = 0; i < q.record().count(); ++i)
                        row << q.record().fieldName(i) + (q.isNull(i) ? QStringLiteral(" is null") : QLatin1Char('=') + q.value(i).toString());
                    out << row.join(QStringLiteral(", "));
                }
            }
            QSqlDatabase::removeDatabase(QStringLiteral("look"));
            return out;
        }
        // Statements run as another program would, on a connection of their own.
        bool sql(const QStringList &statements) const
        {
            bool ok = true;
            {
                QSqlDatabase other = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), QStringLiteral("other"));
                other.setDatabaseName(db->file());
                ok = other.open();
                for (const QString &s : statements) {
                    QSqlQuery q(other);
                    if (!q.exec(s)) {
                        qWarning() << s << q.lastError().text();
                        ok = false;
                    }
                }
            }
            QSqlDatabase::removeDatabase(QStringLiteral("other"));
            return ok;
        }
        // The library cannot save a change anymore, as on a full disk: its
        // first write fails ("first"), its last ("last"), or all of them
        // succeed and saving them does not ("saving"). Or, for changes made
        // on this thread, another program has it ("locked"; it is not waited
        // for as long as usual). And then it can again.
        bool breakSaving(const QString &how) const
        {
            if (how == QLatin1String("locked")) {
                for (const QString &name : QSqlDatabase::connectionNames()) {
                    if (const QSqlDatabase ours = QSqlDatabase::database(name, false); ours.databaseName() == db->file())
                        QSqlQuery(ours).exec(QStringLiteral("PRAGMA busy_timeout = 50"));
                }
                QSqlDatabase locker = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), QStringLiteral("locker"));
                locker.setDatabaseName(db->file());
                return locker.open() && QSqlQuery(locker).exec(QStringLiteral("BEGIN IMMEDIATE"));
            }
            QStringList out;
            const QString fail = how == QLatin1String("saving") ? QStringLiteral("INSERT INTO unsaved VALUES (1)")
                                                               : QStringLiteral("SELECT RAISE(ABORT, 'database or disk is full')");
            if (how == QLatin1String("saving")) {
                out << QStringLiteral("CREATE TABLE nowhere (id INTEGER PRIMARY KEY)")
                    << QStringLiteral("CREATE TABLE unsaved (id INTEGER REFERENCES nowhere(id) DEFERRABLE INITIALLY DEFERRED)");
            }
            for (const char *table : {"videos", "tracks", "candidates", "rejected_videos"}) {
                if (how == QLatin1String("last") && qstrcmp(table, "candidates") != 0)
                    continue;
                for (const char *what : {"INSERT", "UPDATE", "DELETE"})
                    out << QStringLiteral("CREATE TRIGGER broken_%1_%2 BEFORE %2 ON %1 BEGIN %3; END").arg(QLatin1String(table), QLatin1String(what), fail);
            }
            return sql(out);
        }
        bool mendSaving() const
        {
            if (QSqlDatabase::contains(QStringLiteral("locker"))) {
                QSqlDatabase::removeDatabase(QStringLiteral("locker"));
                return true;
            }
            QStringList out;
            for (const char *table : {"videos", "tracks", "candidates", "rejected_videos"}) {
                for (const char *what : {"INSERT", "UPDATE", "DELETE"})
                    out << QStringLiteral("DROP TRIGGER IF EXISTS broken_%1_%2").arg(QLatin1String(table), QLatin1String(what));
            }
            return sql(out << QStringLiteral("DROP TABLE IF EXISTS unsaved") << QStringLiteral("DROP TABLE IF EXISTS nowhere"));
        }
        // Everything the library knows, and every file there is of a video.
        struct Whole {
            QStringList rows;
            QMap<QString, QByteArray> files;
            bool operator==(const Whole &) const = default;
        };
        Whole whole() const
        {
            return {rows(QStringLiteral("videos")) + rows(QStringLiteral("tracks")) + rows(QStringLiteral("(SELECT rowid AS id, * FROM candidates)"))
                        + rows(QStringLiteral("(SELECT rowid AS id, * FROM rejected_videos)")),
                    files()};
        }
        // How often the import log has an event.
        qsizetype logged(const QString &event) const
        {
            QFile log(ImportManager::dataDir(mv) + QStringLiteral("/import-log.jsonl"));
            return log.open(QIODevice::ReadOnly) ? log.readAll().count(QStringLiteral("\"event\":\"%1\"").arg(event).toUtf8()) : 0;
        }
        // What is in the MV folder, by its path there, without the app's own.
        QMap<QString, QByteArray> files() const
        {
            QMap<QString, QByteArray> out;
            QDirIterator it(mv, QDir::Files, QDirIterator::Subdirectories);
            while (it.hasNext()) {
                QFile file(it.next());
                const QString name = QDir(mv).relativeFilePath(file.fileName());
                if (!name.startsWith(QLatin1Char('.')) && file.open(QIODevice::ReadOnly))
                    out.insert(name, file.readAll());
            }
            return out;
        }
        QString asideFolder() const { return ImportManager::dataDir(mv) + QStringLiteral("/undo"); }
        qsizetype asideFiles() const { return QDir(asideFolder()).entryList(QDir::Files).size(); }
        // Takes the last step back, and waits until that is done.
        bool undo()
        {
            if (!importer->undoAvailable())
                return false;
            importer->undoVerdict();
            return QTest::qWaitFor([this] { return !importer->settling(); }, 30000);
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
    // Deletion and Undo take the generated record with its SRT and
    // leave unrelated JSON beside the video.
    void generatedSidecars()
    {
        QTemporaryDir dir;
        const QString base = dir.filePath(QStringLiteral("Test [video]"));
        const QString generated = base + QStringLiteral(".pt-BR-x-astra");
        const QString srt = generated + QStringLiteral(".srt"), record = generated + QStringLiteral(".json");
        for (const auto &path : {srt, record, base + QStringLiteral(".json"), base + QStringLiteral(".pt-BR.json")})
            QVERIFY(QFile(path).open(QIODevice::WriteOnly));
        const auto files = Subtitles::sidecars(base + QStringLiteral(".mkv"));
        QCOMPARE(files.size(), 2);
        QVERIFY(files.contains(srt) && files.contains(record));
    }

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

    // Bugs caught: 1, False positives: 0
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
    // Beta has the video of a song that Alpha is as well, and Alpha, the
    // closer fit to it, is looked up. Where the user gave the video to Beta,
    // it stays there and Alpha has none, unless Alpha is clearly the better
    // fit: by its audio, its length and its version (D4.8), and goes on to
    // the next upload. Where an import gave it to Beta, Alpha takes it by
    // however little (D4.6).
    void givenVideoStaysWithItsTrack_data()
    {
        QTest::addColumn<QString>("how");   // Beta came to have it
        QTest::addColumn<bool>("clearly");  // Beta is the song with another over it, not only a few seconds longer
        QTest::addColumn<bool>("recording"); // Alpha is the video's, not the song with another in its place for two seconds in five
        QTest::addColumn<int>("seconds");   // Alpha's, of a video of 40
        QTest::addColumn<QString>("title"); // the upload's
        QTest::addColumn<bool>("more");     // there is another upload of Alpha's song
        QTest::addColumn<bool>("stays");
        const QString plain = QStringLiteral("Ann - Alpha"), piano = QStringLiteral("Ann - Alpha (Piano Ver.)");
        QTest::newRow("chosen with Replace") << QStringLiteral("replace") << false << true << 40 << plain << false << true;
        QTest::newRow("chosen, and there is another") << QStringLiteral("replace") << false << true << 40 << plain << true << true;
        QTest::newRow("accepted in review") << QStringLiteral("accept") << false << true << 40 << plain << false << true;
        QTest::newRow("found by an import") << QStringLiteral("import") << false << true << 40 << plain << false << false;
        QTest::newRow("chosen, and clearly closer") << QStringLiteral("replace") << true << true << 40 << plain << false << false;
        QTest::newRow("chosen, and not the recording") << QStringLiteral("replace") << true << false << 40 << plain << false << true;
        QTest::newRow("chosen, and of another length") << QStringLiteral("replace") << true << true << 44 << plain << false << true;
        QTest::newRow("chosen, and another version") << QStringLiteral("replace") << true << true << 40 << piano << false << true;
    }
    void givenVideoStaysWithItsTrack()
    {
        QFETCH(QString, how);
        QFETCH(bool, clearly);
        QFETCH(bool, recording);
        QFETCH(int, seconds);
        QFETCH(QString, title);
        QFETCH(bool, more);
        QFETCH(bool, stays);
        qputenv("MVPLAYER_NO_MUSICBRAINZ", "1");
        qputenv("MVPLAYER_MIN_TRACK_SECS", "20");
        const auto unset = qScopeGuard([] { qunsetenv("MVPLAYER_NO_MUSICBRAINZ"); qunsetenv("MVPLAYER_MIN_TRACK_SECS"); });
        Library lib;
        const FakeSite site(lib.tmp.filePath(QStringLiteral("site")));
        QVector<FakeSite::Upload> uploads{{QStringLiteral("shared"), QStringLiteral("Ann - Alpha"), QStringLiteral("Ann"), true}};
        if (more) {
            QVERIFY(site.offer({QStringLiteral("next")}, 392));
            uploads << FakeSite::Upload{QStringLiteral("next"), QStringLiteral("Ann - Alpha"), QStringLiteral("Ann"), true};
        }
        QVERIFY(site.list(uploads));
        const QString alpha = lib.music + QStringLiteral("/alpha.flac"), beta = lib.music + QStringLiteral("/beta.flac");
        // The song, and then another for as long as it takes; or that one, `loud` times as loud, for `over` seconds in `every`, with the song under it or not.
        const auto write = [](const QString &path, const QString &track, int secs, int over = 0, int every = 1, int loud = 0, bool under = true) {
            const QString filter = over ? QStringLiteral("[0]volume='if(lt(mod(t\\,%1)\\,%2)\\,%4\\,1)':eval=frame[s];[1]volume='if(lt(mod(t\\,%1)\\,%2)\\,%3\\,0)':eval=frame[g];"
                                                             "[s][g]amix=inputs=2:normalize=0:duration=first,volume=0.25").arg(every).arg(over).arg(loud).arg(under ? 1 : 0)
                                        : QStringLiteral("[0][1]concat=n=2:v=0:a=1,atrim=0:%1").arg(secs);
            if (!ffmpeg({QStringLiteral("-f"), QStringLiteral("lavfi"), QStringLiteral("-i"), song(392), QStringLiteral("-f"), QStringLiteral("lavfi"), QStringLiteral("-i"), song(560),
                         QStringLiteral("-filter_complex"), filter, QStringLiteral("-metadata"), QStringLiteral("title=") + track, QStringLiteral("-metadata"), QStringLiteral("artist=Ann"), path}))
                return false;
            QFile f(path);
            return f.open(QIODevice::ReadWrite) && f.setFileTime(QDateTime::currentDateTime().addSecs(-3600), QFileDevice::FileModificationTime);
        };
        QVERIFY(recording ? write(alpha, QStringLiteral("Alpha"), seconds) : write(alpha, QStringLiteral("Alpha"), seconds, 2, 5, 1, false));
        QVERIFY(clearly ? write(beta, QStringLiteral("Beta"), 40, 1, 4, 6) : write(beta, QStringLiteral("Beta"), 48));
        ImportSettings settings = lib.settings();
        settings.skipStillImages = false;
        lib.importer->setSettings(settings);
        QVERIFY(lib.settle());

        const bool replace = how == QLatin1String("replace");
        const qint64 shared = lib.giveMusicVideo(replace ? alpha : beta, QStringLiteral("shared"), 392, false);
        QVERIFY(shared > 0 && lib.sql({QStringLiteral("UPDATE videos SET yt_title = '%1'").arg(title)}));
        if (replace) {
            const qint64 old = lib.giveMusicVideo(beta, QStringLiteral("old"), 523, false);
            QVERIFY(old > 0 && lib.replace(old, QStringLiteral("shared")));
        } else if (how == QLatin1String("accept")) {
            QVERIFY(lib.putUnderReview(shared, beta, 0));
            lib.importer->approveVideo(shared);
            QVERIFY(QTest::qWaitFor([&] { return !lib.importer->settling(); }, 30000));
        }
        QVERIFY(lib.videoOf(beta) && lib.videoOf(beta)->id == shared && !lib.videoOf(alpha));
        QCOMPARE(lib.videoOf(beta)->given, how != QLatin1String("import"));

        QSignalSpy idle(lib.importer.get(), &ImportManager::idle);
        QCOMPARE(lib.importer->reimport({lib.db->tracksByPath().value(alpha).id}), 1);
        QVERIFY(idle.wait(60000));
        const std::optional<VideoInfo> its = lib.videoOf(stays ? beta : alpha);
        QVERIFY(its && its->id == shared && its->given == stays);
        QCOMPARE(lib.videoOf(stays ? alpha : beta).value_or(VideoInfo()).ytId, more ? QStringLiteral("next") : QString());
        QCOMPARE(lib.logged(QStringLiteral("takeover")), stays ? 0 : 1);
        if (stays && !more) // (it is not tried again before the usual two weeks are over)
            QCOMPARE(lib.db->tracksByPath().value(alpha).state, QStringLiteral("not_found"));
    }

    // Bugs caught: 0, False positives: 0
    // The dialog's search (J1) listens to eight uploads: those that name the
    // song before the artist's other songs, which all score higher for being
    // on the artist's own channel; and by score where none names it.
    void replaceSearchListensToTheSongFirst_data()
    {
        QTest::addColumn<QString>("title");     // the track's
        QTest::addColumn<QString>("others");    // what the artist's other songs are called, with a number
        QTest::addColumn<QString>("reuploads"); // the title both re-uploads have
        QTest::addColumn<QStringList>("heard");
        QTest::addColumn<QStringList>("offered");
        QTest::newRow("re-uploads name the song") << QStringLiteral("Beta") << QStringLiteral("Other") << QStringLiteral("Ann - Beta")
            << QStringList{QStringLiteral("again"), QStringLiteral("lyrics"), QStringLiteral("song9"), QStringLiteral("song1"),
                           QStringLiteral("song2"), QStringLiteral("song3"), QStringLiteral("song4"), QStringLiteral("song5")}
            << QStringList{QStringLiteral("again"), QStringLiteral("lyrics")};
        // (Not named by what has its title inside a longer word.)
        QTest::newRow("a short title") << QStringLiteral("One") << QStringLiteral("Someone") << QStringLiteral("Ann - One")
            << QStringList{QStringLiteral("again"), QStringLiteral("lyrics"), QStringLiteral("song9"), QStringLiteral("song1"),
                           QStringLiteral("song2"), QStringLiteral("song3"), QStringLiteral("song4"), QStringLiteral("song5")}
            << QStringList{QStringLiteral("again"), QStringLiteral("lyrics")};
        QTest::newRow("no upload names it") << QStringLiteral("Beta") << QStringLiteral("Other") << QStringLiteral("Ann - B side")
            << QStringList{QStringLiteral("song9"), QStringLiteral("song1"), QStringLiteral("song2"), QStringLiteral("song3"),
                           QStringLiteral("song4"), QStringLiteral("song5"), QStringLiteral("song6"), QStringLiteral("song7")}
            << QStringList{};
    }
    void replaceSearchListensToTheSongFirst()
    {
        QFETCH(QString, title);
        QFETCH(QString, others);
        QFETCH(QString, reuploads);
        qputenv("MVPLAYER_NO_MUSICBRAINZ", "1");
        const auto unset = qScopeGuard([] { qunsetenv("MVPLAYER_NO_MUSICBRAINZ"); });
        Library lib;
        const FakeSite site(lib.tmp.filePath(QStringLiteral("site")));
        const QString beta = lib.music + QStringLiteral("/beta.flac");
        QVERIFY(writeFlac(beta, 392, title, QStringLiteral("Ann"), QStringLiteral("Two")));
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
            uploads << FakeSite::Upload{QStringLiteral("song%1").arg(i), QStringLiteral("Ann - %1 %2").arg(others).arg(i) + (i == 9 ? QStringLiteral(" MV") : QString()), QStringLiteral("Ann"), true};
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
        QVERIFY(site.offerWithIntro(QStringLiteral("intro"), 392, 20));

        QVERIFY(lib.replace(old, QStringLiteral("intro")));
        const std::optional<VideoInfo> v = lib.videoOf(beta);
        QVERIFY(v && v->ytId == QLatin1String("intro") && v->vouched && v->given && !lib.db->video(old));
        QCOMPARE(v->audioSource, QStringLiteral("library"));
        QVERIFY(qAbs(v->reviewStart - 20) < 0.5);
        QVERIFY(qAbs(videoTimeOfTrack(v->spans, v->reviewStart, 10) - 30) < 0.1);
    }

    // Bugs caught: 0, False positives: 0
    // The same of a video that plays YouTube's audio, however it became the
    // track's: 10 seconds into the song is 16 seconds into the video. Nothing
    // marks a part of it as the library's audio.
    void songIsFoundInAVideoWithYoutubesAudio_data()
    {
        QTest::addColumn<QString>("how");
        for (const char *how : {"imported", "imported again", "accepted in review", "accepted, from an older card", "accepted, as another mix", "chosen with Replace", "chosen, and in the library"})
            QTest::newRow(how) << QString::fromLatin1(how);
    }
    void songIsFoundInAVideoWithYoutubesAudio()
    {
        QFETCH(QString, how);
        qputenv("MVPLAYER_NO_MUSICBRAINZ", "1");
        qputenv("MVPLAYER_MIN_TRACK_SECS", "20");
        const auto unset = qScopeGuard([] { qunsetenv("MVPLAYER_NO_MUSICBRAINZ"); qunsetenv("MVPLAYER_MIN_TRACK_SECS"); });
        Library lib;
        const FakeSite site(lib.tmp.filePath(QStringLiteral("site")));
        const QString upload = QStringLiteral("intro");
        const bool review = how.startsWith(QLatin1String("accepted")), library = how == QLatin1String("chosen, and in the library");
        // (On a fan's channel it is not taken outright.)
        QVERIFY(site.offerWithIntro(upload, 392, 6));
        QVERIFY(site.list({{upload, QStringLiteral("Ann - Beta (Official Music Video)"), review ? QStringLiteral("Fans") : QStringLiteral("Ann"), !review}}));
        const QString alpha = lib.music + QStringLiteral("/alpha.flac"), beta = lib.music + QStringLiteral("/beta.flac");
        QVERIFY(writeFlac(alpha, 262, QStringLiteral("Alpha"), QStringLiteral("Ann"), QString()));
        QVERIFY(writeFlac(beta, 392, QStringLiteral("Beta"), QStringLiteral("Ann"), QString()));
        // (Two seconds in five are another's: too little for the recording, and waveform and loudness agree on the place.)
        if (how == QLatin1String("accepted, as another mix")) {
            QVERIFY(ffmpeg({QStringLiteral("-f"), QStringLiteral("lavfi"), QStringLiteral("-i"), song(392), QStringLiteral("-f"), QStringLiteral("lavfi"), QStringLiteral("-i"), song(560), QStringLiteral("-filter_complex"),
                            QStringLiteral("[0]volume='if(lt(mod(t\\,5)\\,2)\\,0\\,1)':eval=frame[s];[1]volume='if(lt(mod(t\\,5)\\,2)\\,1\\,0)':eval=frame[g];[s][g]amix=inputs=2:normalize=0:duration=first"),
                            QStringLiteral("-metadata"), QStringLiteral("title=Beta"), QStringLiteral("-metadata"), QStringLiteral("artist=Ann"), beta}));
        }
        ImportSettings settings = lib.settings();
        settings.replaceAudio = settings.skipStillImages = false;
        lib.importer->setSettings(settings);
        QVERIFY(lib.settle());
        lib.db->setRecording(lib.db->tracksByPath().value(beta).id, lib.db->newRecording()); // (or the scan gives it one midway through)

        // In the library from before it was kept where the song is.
        if (library || how == QLatin1String("imported again")) {
            const qint64 id = lib.giveMusicVideo(library ? alpha : beta, upload, 392, false);
            QVERIFY(id > 0 && ffmpeg({QStringLiteral("-i"), site.file(upload + QStringLiteral(".mkv")), QStringLiteral("-i"), site.file(upload + QStringLiteral(".opus")),
                                      QStringLiteral("-c"), QStringLiteral("copy"), lib.db->video(id)->path}));
            QVERIFY(lib.sql({QStringLiteral("UPDATE videos SET duration = 46")}));
        }
        if (how.startsWith(QLatin1String("chosen"))) {
            const qint64 old = lib.giveMusicVideo(beta, QStringLiteral("old"), 523, false);
            QVERIFY(old > 0 && lib.replace(old, upload));
        } else {
            QSignalSpy idle(lib.importer.get(), &ImportManager::idle);
            QCOMPARE(lib.importer->reimport({lib.db->tracksByPath().value(beta).id}), 1);
            QVERIFY(idle.wait(60000));
            if (how == QLatin1String("accepted, from an older card")) {
                QVERIFY(lib.sql({QStringLiteral("UPDATE candidates SET spans = NULL"), QStringLiteral("UPDATE videos SET spans = NULL")}));
                QCOMPARE(lib.importer->reimport({lib.db->tracksByPath().value(beta).id}), 1);
                QVERIFY(idle.wait(60000));
            }
        }
        if (review) {
            const std::optional<VideoInfo> card = lib.db->videoByYtId(upload);
            QVERIFY(card && card->review && !lib.videoOf(beta));
            lib.importer->approveVideo(card->id);
            QVERIFY(QTest::qWaitFor([&] { return !lib.importer->settling(); }, 30000));
        }

        const std::optional<VideoInfo> v = lib.videoOf(beta);
        QVERIFY(v && v->ytId == upload && !v->review);
        QCOMPARE(v->audioSource, QStringLiteral("youtube"));
        const double at = videoTimeOfTrack(v->spans, v->reviewStart, 10);
        QVERIFY2(qAbs(at - 16) < 0.1, qPrintable(QStringLiteral("the video would open at %1 s").arg(at)));
        QCOMPARE(v->reviewStart, 0.0);
        QCOMPARE(v->reviewEnd, 0.0);
        QCOMPARE(probed(v->path, QStringLiteral("stream=codec_name:stream_tags=MVPLAYER_SEGMENTS"), QStringLiteral("a")), QStringLiteral("opus"));
    }

    // Bugs caught: 0, False positives: 0
    // A track waits for a verdict on a card and is looked up again, and the
    // verdict comes while the lookup is busy with another upload: listens to
    // it, before or after it looked at the card, or downloads it to be the
    // track's video. An accepted video stays, and nothing is left of what the
    // lookup found. Taken back (G10), the card waits as before, and the track
    // is looked up again at once.
    void verdictDuringALookup_data()
    {
        QTest::addColumn<bool>("accept");
        QTest::addColumn<bool>("cardFirst"); // the lookup is past the card when the verdict comes
        QTest::addColumn<bool>("otherFits"); // the other upload is the track's outright
        QTest::addColumn<QString>("busy");
        QTest::addColumn<bool>("found"); // the search returns the card's upload
        const QString listen = QStringLiteral("other.listen"), download = QStringLiteral("other.video");
        QTest::newRow("accepted after the lookup saw the card, nothing else fits") << true << true << false << listen << true;
        QTest::newRow("accepted before the lookup sees the card, nothing else fits") << true << false << false << listen << true;
        QTest::newRow("accepted, and the other upload fits") << true << true << true << listen << true;
        QTest::newRow("accepted during the other one's download") << true << true << true << download << true;
        QTest::newRow("accepted, and the search does not find it") << true << true << false << listen << false;
        QTest::newRow("turned down before the lookup sees the card") << false << false << false << listen << true;
    }
    void verdictDuringALookup()
    {
        QFETCH(bool, accept);
        QFETCH(bool, cardFirst);
        QFETCH(bool, otherFits);
        QFETCH(QString, busy);
        QFETCH(bool, found);
        qputenv("MVPLAYER_NO_MUSICBRAINZ", "1");
        qputenv("MVPLAYER_MIN_TRACK_SECS", "20");
        const auto unset = qScopeGuard([] { qunsetenv("MVPLAYER_NO_MUSICBRAINZ"); qunsetenv("MVPLAYER_MIN_TRACK_SECS"); });
        Library lib;
        const FakeSite site(lib.tmp.filePath(QStringLiteral("site")));
        const QString card = QStringLiteral("card"), other = QStringLiteral("other");
        QVERIFY(site.offer({card}, 392) && site.offer({other}, otherFits ? 392 : 523));
        // A fan's upload is never taken outright; the better title is looked at first.
        const QString good = QStringLiteral("Ann - Beta (Official Music Video)"), plain = QStringLiteral("Ann - Beta");
        QVector<FakeSite::Upload> results{{other, cardFirst ? plain : good, otherFits ? QStringLiteral("Ann") : QStringLiteral("Fans"), otherFits}};
        if (found)
            results.prepend({card, cardFirst ? good : plain, QStringLiteral("Fans"), false});
        QVERIFY(site.list(results));
        const QString beta = lib.music + QStringLiteral("/beta.flac");
        QVERIFY(writeFlac(beta, 392, QStringLiteral("Beta"), QStringLiteral("Ann"), QString()));
        ImportSettings settings = lib.settings();
        settings.replaceAudio = settings.skipStillImages = false;
        settings.allowUnofficial = true;
        lib.importer->setSettings(settings);
        lib.importer->setKeepsUndo(true);
        QVERIFY(lib.settle());
        lib.db->setRecording(lib.db->tracksByPath().value(beta).id, lib.db->newRecording()); // (or the scan gives it one midway through)
        const qint64 id = lib.giveMusicVideo(beta, card, 392, false);
        QVERIFY(id > 0 && lib.putUnderReview(id, beta, 0));

        QVERIFY(site.hold(busy));
        QSignalSpy idle(lib.importer.get(), &ImportManager::idle);
        QCOMPARE(lib.importer->reimportVideo(id), 1);
        QTRY_VERIFY_WITH_TIMEOUT(site.asked(busy), 30000);
        if (accept)
            lib.importer->approveVideo(id);
        else
            lib.importer->rejectVideo(id);
        QVERIFY(QTest::qWaitFor([&] { return !lib.importer->settling(); }, 30000));
        QVERIFY(site.release(busy));
        QVERIFY(idle.wait(60000));

        const TrackInfo t = lib.db->tracksByPath().value(beta);
        QVERIFY(!lib.db->videoByYtId(other));
        QVERIFY(!QFile::exists(ImportManager::dataDir(lib.mv) + QStringLiteral("/tmp/job-%1").arg(t.id)));
        if (!accept) {
            QCOMPARE(t.state, QStringLiteral("not_found"));
            QVERIFY(!lib.db->videoByYtId(card) && lib.files().isEmpty());
            return;
        }
        const std::optional<VideoInfo> v = lib.videoOf(beta);
        QVERIFY2(v && v->id == id, "the accepted video is not the track's anymore");
        QVERIFY(t.state == QLatin1String("done") && !t.reimport && v->given && !v->review);
        QCOMPARE(lib.files().keys(), QStringList{QDir(lib.mv).relativeFilePath(v->path)});

        if (otherFits)
            return;
        QCOMPARE(lib.logged(QStringLiteral("lookup")), 1);
        QVERIFY(lib.undo());
        QTRY_COMPARE_WITH_TIMEOUT(lib.logged(QStringLiteral("lookup")), 2, 30000);
        QVERIFY(lib.db->video(id) && lib.db->video(id)->review && !lib.videoOf(beta));
        QCOMPARE(lib.db->candidacies(t).size(), 1);
        // (As the re-import it was: the card is looked at again, whatever the search returns, H8.)
        QFile log(ImportManager::dataDir(lib.mv) + QStringLiteral("/import-log.jsonl"));
        QVERIFY(log.open(QIODevice::ReadOnly));
        QByteArray last;
        for (const QByteArray &line : log.readAll().split('\n')) {
            if (line.contains("\"event\":\"lookup\""))
                last = line;
        }
        QVERIFY2(last.contains("\"id\":\"card\""), last.constData());
    }

    // Bugs caught: 0, False positives: 0
    // A video replaced by hand while its track is looked up again: the chosen
    // one stays, whether the lookup finds nothing, another video or that the
    // old one is still right, and nothing is left of the others. Also where
    // the chosen one was in the library already, so that the one the lookup
    // brings in gets the number the old one had.
    void replaceDuringALookup_data()
    {
        QTest::addColumn<bool>("otherFits");
        QTest::addColumn<QString>("busy");
        QTest::addColumn<bool>("inLibrary");
        QTest::newRow("nothing else fits") << false << QStringLiteral("other.listen") << false;
        QTest::newRow("another fits") << true << QStringLiteral("other.listen") << false;
        QTest::newRow("another is being downloaded") << true << QStringLiteral("other.video") << false;
        QTest::newRow("another is being downloaded, the chosen one is there") << true << QStringLiteral("other.video") << true;
    }
    void replaceDuringALookup()
    {
        QFETCH(bool, otherFits);
        QFETCH(QString, busy);
        QFETCH(bool, inLibrary);
        qputenv("MVPLAYER_NO_MUSICBRAINZ", "1");
        qputenv("MVPLAYER_MIN_TRACK_SECS", "20");
        const auto unset = qScopeGuard([] { qunsetenv("MVPLAYER_NO_MUSICBRAINZ"); qunsetenv("MVPLAYER_MIN_TRACK_SECS"); });
        Library lib;
        const FakeSite site(lib.tmp.filePath(QStringLiteral("site")));
        const QString other = QStringLiteral("other"), chosen = QStringLiteral("chosen");
        QVERIFY(site.offer({chosen, QStringLiteral("old")}, 392) && site.offer({other}, otherFits ? 392 : 523));
        QVERIFY(site.list({{other, QStringLiteral("Ann - Beta (Official Music Video)"), QStringLiteral("Ann"), true}}));
        const QString beta = lib.music + QStringLiteral("/beta.flac");
        QVERIFY(writeFlac(beta, 392, QStringLiteral("Beta"), QStringLiteral("Ann"), QString()));
        ImportSettings settings = lib.settings();
        settings.skipStillImages = false;
        lib.importer->setSettings(settings);
        QVERIFY(lib.settle());
        lib.db->setRecording(lib.db->tracksByPath().value(beta).id, lib.db->newRecording()); // (or the scan gives it one midway through)
        QVERIFY(!inLibrary || lib.giveMusicVideo(beta, chosen, 392, false) > 0);
        const qint64 old = lib.giveMusicVideo(beta, QStringLiteral("old"), 392, false);
        QVERIFY(old > 0);

        QVERIFY(site.hold(busy));
        QSignalSpy idle(lib.importer.get(), &ImportManager::idle);
        QCOMPARE(lib.importer->reimportVideo(old), 1);
        QTRY_VERIFY_WITH_TIMEOUT(site.asked(busy), 30000);
        QVERIFY(lib.importer->replaceWith(old, chosen));
        QTRY_VERIFY_WITH_TIMEOUT(!lib.importer->replacing(), 60000);
        QVERIFY(site.release(busy));
        QVERIFY(idle.wait(60000));

        const std::optional<VideoInfo> v = lib.videoOf(beta);
        QVERIFY2(v && v->ytId == chosen, "the chosen video is not the track's anymore");
        QVERIFY(v->given && !v->review);
        QCOMPARE(lib.db->tracksByPath().value(beta).state, QStringLiteral("done"));
        QCOMPARE(lib.db->allVideos().size(), 1);
        QStringList videos;
        for (const QString &file : lib.files().keys()) {
            if (file.endsWith(QLatin1String(".mkv")))
                videos << file;
        }
        QCOMPARE(videos, QStringList{QDir(lib.mv).relativeFilePath(v->path)});
    }

    // Bugs caught: 0, False positives: 0
    // A re-import finds another video for a track, and its result cannot be
    // saved: the track has the video it had, with its file, nothing is left
    // of the other one, and the track is looked up again when saving works.
    void lookupThatIsNotSaved_data()
    {
        QTest::addColumn<QString>("broken");
        QTest::newRow("the result") << QStringLiteral("BEFORE UPDATE OF state ON tracks WHEN NEW.state = 'done'");
        QTest::newRow("what follows it") << QStringLiteral("BEFORE UPDATE OF reimport ON tracks WHEN NEW.reimport = 0");
    }
    void lookupThatIsNotSaved()
    {
        QFETCH(QString, broken);
        qputenv("MVPLAYER_NO_MUSICBRAINZ", "1");
        qputenv("MVPLAYER_MIN_TRACK_SECS", "20");
        const auto unset = qScopeGuard([] { qunsetenv("MVPLAYER_NO_MUSICBRAINZ"); qunsetenv("MVPLAYER_MIN_TRACK_SECS"); });
        Library lib;
        const FakeSite site(lib.tmp.filePath(QStringLiteral("site")));
        const QString other = QStringLiteral("other");
        QVERIFY(site.offer({other}, 392));
        QVERIFY(site.list({{other, QStringLiteral("Ann - Beta (Official Music Video)"), QStringLiteral("Ann"), true}}));
        const QString beta = lib.music + QStringLiteral("/beta.flac");
        QVERIFY(writeFlac(beta, 392, QStringLiteral("Beta"), QStringLiteral("Ann"), QString()));
        ImportSettings settings = lib.settings();
        settings.skipStillImages = false;
        lib.importer->setSettings(settings);
        QVERIFY(lib.settle());
        lib.db->setRecording(lib.db->tracksByPath().value(beta).id, lib.db->newRecording());
        const qint64 old = lib.giveMusicVideo(beta, QStringLiteral("old"), 523, false); // (another song: it is to go)
        QVERIFY(old > 0);

        QVERIFY(lib.sql({QStringLiteral("CREATE TRIGGER broken %1 BEGIN SELECT RAISE(ABORT, 'database or disk is full'); END").arg(broken)}));
        QSignalSpy idle(lib.importer.get(), &ImportManager::idle);
        QCOMPARE(lib.importer->reimportVideo(old), 1);
        QVERIFY(idle.wait(60000));
        const auto videoFiles = [&] { return lib.files().keys().filter(QStringLiteral(".mkv")); };
        QVERIFY(lib.videoOf(beta) && lib.videoOf(beta)->id == old && lib.hasFile(old));
        QCOMPARE(lib.db->allVideos().size(), 1);
        QCOMPARE(videoFiles().size(), 1);

        QVERIFY(lib.sql({QStringLiteral("DROP TRIGGER broken")}));
        QVERIFY(lib.settle());
        QVERIFY(lib.videoOf(beta) && lib.videoOf(beta)->ytId == other);
        QCOMPARE(videoFiles().size(), 1);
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

    // Bugs caught: 0, False positives: 0
    // A card with two candidates is accepted for one of them while the judge
    // is asked about it for the other, or for that one: whatever the judge
    // says of it then, the video stays where the user gave it.
    void verdictWhileTheJudgeIsAsked_data()
    {
        QTest::addColumn<QString>("says");
        QTest::addColumn<bool>("same"); // accepted for the track that is looked up
        QTest::newRow("turned down, for the other one") << QStringLiteral("reject all") << false;
        QTest::newRow("turned down, for the same one") << QStringLiteral("reject all") << true;
        QTest::newRow("taken for the other one") << QStringLiteral("accept") << false;
    }
    void verdictWhileTheJudgeIsAsked()
    {
        QFETCH(QString, says);
        QFETCH(bool, same);
        FakeJudge judge;
        judge.picks = {QStringLiteral("card")};
        judge.says = says;
        qputenv("MVPLAYER_CLAUDE_API", QStringLiteral("http://127.0.0.1:%1").arg(judge.serverPort()).toUtf8());
        qputenv("MVPLAYER_NO_MUSICBRAINZ", "1");
        qputenv("MVPLAYER_MIN_TRACK_SECS", "20");
        const auto unset = qScopeGuard([] { qunsetenv("MVPLAYER_CLAUDE_API"); qunsetenv("MVPLAYER_NO_MUSICBRAINZ"); qunsetenv("MVPLAYER_MIN_TRACK_SECS"); });
        Library lib;
        const FakeSite site(lib.tmp.filePath(QStringLiteral("site")));
        QFile key(lib.tmp.filePath(QStringLiteral("key")));
        QVERIFY(key.open(QIODevice::WriteOnly) && key.write("sk-ant-test-00000000000000000000\n") > 0);
        key.close();
        QVERIFY(site.offer({QStringLiteral("card")}, 392));
        const QString alpha = lib.music + QStringLiteral("/alpha.flac"), beta = lib.music + QStringLiteral("/beta.flac");
        QVERIFY(writeFlac(alpha, 392, QStringLiteral("Alpha"), QStringLiteral("Ann"), QString()));
        QVERIFY(writeFlac(beta, 330, QStringLiteral("Beta"), QStringLiteral("Ann"), QString()));
        ImportSettings settings = lib.settings();
        settings.judgeMode = QStringLiteral("judge");
        settings.judgeKeyFile = key.fileName();
        lib.importer->setSettings(settings);
        QVERIFY(lib.settle());
        for (const QString &path : {alpha, beta})
            lib.db->setRecording(lib.db->tracksByPath().value(path).id, lib.db->newRecording()); // (or the scan gives it one midway through)
        const qint64 id = lib.giveMusicVideo(alpha, QStringLiteral("card"), 392, false);
        QVERIFY(id > 0 && lib.putUnderReview(id, alpha, 0) && lib.putUnderReview(id, beta, 0));

        QSignalSpy idle(lib.importer.get(), &ImportManager::idle);
        connect(lib.importer.get(), &ImportManager::jobChanged, this, [&](const JobStatus &s) {
            if (s.stage == QLatin1String("Looking at the picture"))
                judge.hold = true; // the verdict, asked for next
        });
        const qint64 looked = lib.db->tracksByPath().value(alpha).id;
        QCOMPARE(lib.importer->reimport({looked}), 1);
        QTRY_VERIFY_WITH_TIMEOUT(!judge.images.isEmpty() && judge.images.last() > 0, 60000);
        lib.importer->approveVideo(id, same ? looked : lib.db->tracksByPath().value(beta).id);
        QVERIFY(QTest::qWaitFor([&] { return !lib.importer->settling(); }, 30000));
        judge.answer();
        QVERIFY(idle.wait(60000));

        const std::optional<VideoInfo> v = lib.videoOf(same ? alpha : beta);
        QVERIFY2(v && v->id == id, "the accepted video is not the track's anymore");
        QVERIFY(v->given && !v->review && lib.hasFile(id));
        QVERIFY(!lib.videoOf(same ? beta : alpha));
    }

    // Bugs caught: 0, False positives: 0
    // A card with the song's audio in its file is looked at again, and the
    // judge is not sure of it: it stays, with what the judge said, and the
    // audio is not put in once more. It plays that audio, or YouTube's where
    // the library's is not wanted anymore.
    void cardTheJudgeIsUnsureOf_data()
    {
        QTest::addColumn<bool>("replaceAudio");
        QTest::newRow("the library's audio") << true;
        QTest::newRow("YouTube's audio") << false;
    }
    void cardTheJudgeIsUnsureOf()
    {
        QFETCH(bool, replaceAudio);
        FakeJudge judge;
        judge.picks = {QStringLiteral("card")};
        judge.says = QStringLiteral("unsure");
        qputenv("MVPLAYER_CLAUDE_API", QStringLiteral("http://127.0.0.1:%1").arg(judge.serverPort()).toUtf8());
        qputenv("MVPLAYER_NO_MUSICBRAINZ", "1");
        qputenv("MVPLAYER_MIN_TRACK_SECS", "20");
        const auto unset = qScopeGuard([] { qunsetenv("MVPLAYER_CLAUDE_API"); qunsetenv("MVPLAYER_NO_MUSICBRAINZ"); qunsetenv("MVPLAYER_MIN_TRACK_SECS"); });
        Library lib;
        const FakeSite site(lib.tmp.filePath(QStringLiteral("site")));
        QFile key(lib.tmp.filePath(QStringLiteral("key")));
        QVERIFY(key.open(QIODevice::WriteOnly) && key.write("sk-ant-test-00000000000000000000\n") > 0);
        key.close();
        QVERIFY(site.offer({QStringLiteral("card")}, 392));
        const QString alpha = lib.music + QStringLiteral("/alpha.flac");
        QVERIFY(writeFlac(alpha, 392, QStringLiteral("Alpha"), QStringLiteral("Ann"), QString()));
        ImportSettings settings = lib.settings();
        settings.judgeMode = QStringLiteral("judge");
        settings.judgeKeyFile = key.fileName();
        lib.importer->setSettings(settings);
        QVERIFY(lib.settle());
        const qint64 track = lib.db->tracksByPath().value(alpha).id;
        lib.db->setRecording(track, lib.db->newRecording()); // (as above)
        const qint64 id = lib.giveMusicVideo(alpha, QStringLiteral("card"), 392, true);
        QVERIFY(id > 0 && lib.putUnderReview(id, alpha, 1));
        settings.replaceAudio = replaceAudio;
        lib.importer->setSettings(settings);
        const auto audio = [&] { return probed(lib.db->video(id)->path, QStringLiteral("stream=codec_name"), QStringLiteral("a")); };
        QCOMPARE(audio(), QStringLiteral("flac opus"));

        QSignalSpy idle(lib.importer.get(), &ImportManager::idle);
        QCOMPARE(lib.importer->reimport({track}), 1);
        QVERIFY(idle.wait(60000));
        QVERIFY(!judge.images.isEmpty() && judge.images.last() > 0);
        QVERIFY(lib.db->video(id) && lib.db->video(id)->review);
        QCOMPARE(lib.db->advice(id).size(), 1);
        QCOMPARE(lib.db->candidateRows(id).size(), 1);
        QCOMPARE(lib.db->candidateRows(id).first().stream, replaceAudio ? 1 : 0);
        QCOMPARE(audio(), QStringLiteral("flac opus"));
    }

    // Bugs caught: 0, False positives: 0
    // An orphan deleted in the app and taken back (G11) is as it was: its
    // row, its files with what is kept beside them, and what is remembered
    // of its tracks, which have it again when their files are back.
    void orphanTakenBack()
    {
        Library lib;
        const QString one = lib.music + QStringLiteral("/A/one.wav"), copy = lib.music + QStringLiteral("/B/copy.wav"), two = lib.music + QStringLiteral("/A/two.wav");
        QVERIFY(writeSong(one) && writeSong(copy) && writeSong(two));
        lib.importer->setSettings(lib.settings());
        lib.importer->setKeepsUndo(true);
        QVERIFY(lib.settle());
        const TrackInfo t = lib.db->tracksByPath().value(one), t2 = lib.db->tracksByPath().value(copy);
        lib.db->setRecording(t.id, 5);
        lib.db->setRecording(t2.id, 5);
        lib.db->setFingerprint(t.id, QByteArrayLiteral("a print"), t.size);
        lib.db->rejectVideoFor(lib.db->tracksByPath().value(one), QStringLiteral("no"));
        const qint64 orphan = lib.giveWholeVideo(one, QStringLiteral("one")), other = lib.giveWholeVideo(two, QStringLiteral("two"));
        QVERIFY(orphan > 0 && other > 0);
        QVERIFY(QFile::remove(one) && QFile::remove(copy));
        QVERIFY(lib.settle());
        QCOMPARE(lib.importer->untrackedIds(), QSet<qint64>{orphan});
        const QStringList videos = lib.rows(QStringLiteral("videos")), tracks = lib.rows(QStringLiteral("tracks"));
        const QMap<QString, QByteArray> files = lib.files();
        QCOMPARE(files.size(), 8);

        QVERIFY(!lib.importer->undoAvailable());
        for (int again = 0; again < 2; ++again) {
            QVERIFY(lib.importer->deleteUntracked(orphan));
            QCOMPARE(lib.rows(QStringLiteral("videos")), videos.mid(1));
            QCOMPARE(lib.rows(QStringLiteral("tracks")).size(), 1);
            QCOMPARE(lib.files().size(), 4);
            QVERIFY(!QFile::exists(lib.mv + QStringLiteral("/Thé one")));
            QCOMPARE(lib.asideFiles(), 4);
            QVERIFY(lib.importer->undoLabel().contains(QStringLiteral("“one”")));

            QSignalSpy added(lib.importer.get(), &ImportManager::videoAdded);
            QVERIFY(lib.undo());
            QCOMPARE(added.size(), 1);
            QCOMPARE(added.first().first().toLongLong(), orphan);
            QCOMPARE(lib.rows(QStringLiteral("videos")), videos);
            QCOMPARE(lib.rows(QStringLiteral("tracks")), tracks);
            QCOMPARE(lib.files(), files);
            QVERIFY(!lib.importer->undoAvailable() && !QFile::exists(lib.asideFolder()));
            QCOMPARE(lib.importer->untrackedIds(), QSet<qint64>{orphan});
        }

        QVERIFY(writeSong(one) && writeSong(copy));
        QVERIFY(lib.settle());
        QVERIFY(lib.videoOf(one) && lib.videoOf(one)->id == orphan && lib.videoOf(copy) && lib.videoOf(copy)->id == orphan);
        QVERIFY(lib.importer->untrackedIds().isEmpty());
    }

    // Bugs caught: 1, False positives: 0
    // One step: whatever the user does next that ends it, the files set
    // aside go for good, and only the next step can be taken back. Nothing
    // is set aside where nobody can take it back.
    void orphanPastTakingBack_data()
    {
        QTest::addColumn<QString>("next");
        QTest::addColumn<int>("aside"); // files set aside after it
        QTest::newRow("another orphan is deleted") << QStringLiteral("orphan") << 4;
        QTest::newRow("a video under review is turned down") << QStringLiteral("reject") << 4;
        QTest::newRow("a video under review is accepted") << QStringLiteral("accept") << 1;
        QTest::newRow("all orphans are deleted") << QStringLiteral("all") << 0;
        QTest::newRow("the app closes") << QStringLiteral("close") << 0;
        QTest::newRow("the headless importer") << QStringLiteral("headless") << 0;
        // It ends nothing, for it deletes nothing.
        QTest::newRow("another orphan is kept") << QStringLiteral("keep") << 4;
    }
    void orphanPastTakingBack()
    {
        QFETCH(QString, next);
        QFETCH(int, aside);
        Library lib;
        const QString one = lib.music + QStringLiteral("/A/one.wav"), two = lib.music + QStringLiteral("/A/two.wav"), three = lib.music + QStringLiteral("/A/three.wav");
        QVERIFY(writeSong(one) && writeSong(two) && writeSong(three));
        lib.importer->setSettings(lib.settings());
        lib.importer->setKeepsUndo(next != QLatin1String("headless"));
        QVERIFY(lib.settle());
        const qint64 v1 = lib.giveWholeVideo(one, QStringLiteral("one")), v2 = lib.giveWholeVideo(two, QStringLiteral("two")), v3 = lib.giveWholeVideo(three, QStringLiteral("three"));
        QVERIFY(v1 > 0 && v2 > 0 && v3 > 0 && lib.putUnderReview(v3, three, 0));
        QVERIFY(QFile::remove(one) && QFile::remove(two));
        QVERIFY(lib.settle());
        QCOMPARE(lib.importer->untrackedIds(), QSet<qint64>({v1, v2}));

        QVERIFY(lib.importer->deleteUntracked(v1));
        QCOMPARE(lib.importer->undoAvailable(), next != QLatin1String("headless"));
        qint64 taken = 0;
        if (next == QLatin1String("orphan")) {
            QVERIFY(lib.importer->deleteUntracked(v2));
            taken = v2;
        } else if (next == QLatin1String("reject") || next == QLatin1String("accept")) {
            // (The file is no video to take an audio out of: it is asked for
            // with none, so that it is accepted as it is.)
            if (next == QLatin1String("reject"))
                lib.importer->rejectVideo(v3);
            else {
                lib.db->clearCandidates(v3);
                lib.importer->approveVideo(v3);
            }
            QTRY_VERIFY(!lib.importer->settling());
            taken = v3;
        } else if (next == QLatin1String("all")) {
            QCOMPARE(lib.importer->deleteUntracked(), 1);
        } else if (next == QLatin1String("close")) {
            lib.importer->stop();
        } else if (next == QLatin1String("keep")) {
            lib.importer->keepUntracked(v2);
            taken = v1;
        }
        QCOMPARE(lib.asideFiles(), aside);
        QCOMPARE(lib.importer->undoAvailable(), taken > 0);
        QCOMPARE(QFile::exists(lib.asideFolder()), taken > 0);
        QVERIFY(!QFile::exists(lib.mv + QStringLiteral("/Thé one")));
        if (taken <= 0)
            return;

        QVERIFY(lib.undo());
        QCOMPARE(bool(lib.db->video(v1)), taken == v1);
        QCOMPARE(lib.db->video(v3)->review, true);
        QCOMPARE(lib.files().size(), taken == v1 ? 12 : 8);
        QVERIFY(!lib.importer->undoAvailable() && !QFile::exists(lib.asideFolder()));
    }

    // Bugs caught: 0, False positives: 0
    // Between ✗ and Undo the library moves on. The track comes back: the
    // video is an orphan all the same, and the file is one track.
    void orphanTakenBackAfterItsTrackIsBack()
    {
        Library lib;
        const QString one = lib.music + QStringLiteral("/A/one.wav");
        QVERIFY(writeSong(one) && writeSong(lib.music + QStringLiteral("/A/another.wav")));
        lib.importer->setSettings(lib.settings());
        lib.importer->setKeepsUndo(true);
        QVERIFY(lib.settle());
        const qint64 orphan = lib.giveWholeVideo(one, QStringLiteral("one"));
        const QMap<QString, QByteArray> files = lib.files();
        QVERIFY(orphan > 0 && QFile::remove(one));
        QVERIFY(lib.settle());
        QVERIFY(lib.importer->deleteUntracked(orphan));
        QVERIFY(writeSong(one));
        QVERIFY(lib.settle());
        QVERIFY(!lib.absent(one) && !lib.videoOf(one));
        const QStringList tracks = lib.rows(QStringLiteral("tracks"));

        QVERIFY(lib.undo());
        QCOMPARE(lib.importer->untrackedIds(), QSet<qint64>{orphan});
        QCOMPARE(lib.files(), files);
        QCOMPARE(lib.rows(QStringLiteral("tracks")), tracks);
        // A scan changes nothing about that, and it can be deleted again.
        QVERIFY(lib.settle());
        QCOMPARE(lib.rows(QStringLiteral("tracks")), tracks);
        QVERIFY(lib.importer->deleteUntracked(orphan));
        QVERIFY(lib.files().isEmpty() && lib.rows(QStringLiteral("videos")).isEmpty());
        QCOMPARE(lib.rows(QStringLiteral("tracks")), tracks);
    }

    // Bugs caught: 0, False positives: 0
    // The numbers of the video, its track and the track's recording have
    // gone to others by the time it is taken back: those stay as they are.
    void orphanTakenBackAfterItsNumbersWereGivenOut()
    {
        Library lib;
        const QString one = lib.music + QStringLiteral("/A/one.wav"), two = lib.music + QStringLiteral("/A/two.wav");
        QVERIFY(writeSong(lib.music + QStringLiteral("/A/another.wav")));
        lib.importer->setSettings(lib.settings());
        lib.importer->setKeepsUndo(true);
        QVERIFY(lib.settle());
        QVERIFY(writeSong(one)); // (after the other: the number it has is the next to be given out again)
        QVERIFY(lib.settle());
        const TrackInfo was = lib.db->tracksByPath().value(one);
        lib.db->setRecording(was.id, lib.db->newRecording());
        lib.db->rejectVideoFor(lib.db->tracksByPath().value(one), QStringLiteral("no"));
        const qint64 orphan = lib.giveWholeVideo(one, QStringLiteral("one"));
        QVERIFY(orphan > 0 && QFile::remove(one));
        QVERIFY(lib.settle());
        QVERIFY(lib.importer->deleteUntracked(orphan));

        QVERIFY(writeSong(two));
        QVERIFY(lib.settle());
        TrackInfo stranger = lib.db->tracksByPath().value(two);
        lib.db->setRecording(stranger.id, lib.db->newRecording());
        lib.db->rejectVideoFor(lib.db->tracksByPath().value(two), QStringLiteral("other"));
        QVERIFY(!lib.db->videoRejectedFor(lib.db->tracksByPath().value(two), QStringLiteral("no")));
        const qint64 video = lib.giveWholeVideo(two, QStringLiteral("two"));
        stranger = lib.db->tracksByPath().value(two);
        QVERIFY(video == orphan && stranger.id == was.id && stranger.recording == 1);
        const QStringList videos = lib.rows(QStringLiteral("videos")), tracks = lib.rows(QStringLiteral("tracks"));

        QVERIFY(lib.undo());
        QCOMPARE(lib.rows(QStringLiteral("videos")).mid(0, videos.size()), videos);
        QCOMPARE(lib.rows(QStringLiteral("tracks")).mid(0, tracks.size()), tracks);
        QCOMPARE(lib.files().size(), 8);
        const std::optional<VideoInfo> back = lib.db->videoByYtId(QStringLiteral("one"));
        QVERIFY(back && back->id != video);
        QCOMPARE(lib.importer->untrackedIds(), QSet<qint64>{back->id});
        const TrackInfo gone = lib.db->tracksByPath().value(one);
        QVERIFY(gone.absent && gone.id != stranger.id && gone.recording != stranger.recording && gone.videoId == back->id);
        QVERIFY(lib.db->videoRejectedFor(gone, QStringLiteral("no")) && !lib.db->videoRejectedFor(gone, QStringLiteral("other")));
        QVERIFY(!lib.db->videoRejectedFor(stranger, QStringLiteral("no")) && lib.db->videoRejectedFor(stranger, QStringLiteral("other")));
        QVERIFY(writeSong(one));
        QVERIFY(lib.settle());
        QVERIFY(lib.videoOf(one) && lib.videoOf(one)->id == back->id && lib.videoOf(two)->id == video);
    }

    // Bugs caught: 0, False positives: 0
    // A track is given the upload again while the orphan can still be taken
    // back: downloaded again where Undo comes too late, and taken from the
    // orphans where it does not. Either way there is one video of it.
    void orphanWhoseUploadIsWantedAgain_data()
    {
        QTest::addColumn<bool>("late");
        QTest::newRow("Undo while it is brought in") << true;
        QTest::newRow("Undo before it is looked for") << false;
    }
    void orphanWhoseUploadIsWantedAgain()
    {
        QFETCH(bool, late);
        qputenv("MVPLAYER_NO_MUSICBRAINZ", "1");
        qputenv("MVPLAYER_MIN_TRACK_SECS", "20");
        const auto unset = qScopeGuard([] { qunsetenv("MVPLAYER_NO_MUSICBRAINZ"); qunsetenv("MVPLAYER_MIN_TRACK_SECS"); });
        Library lib;
        const FakeSite site(lib.tmp.filePath(QStringLiteral("site")));
        const QString look = lib.music + QStringLiteral("/look"), gone = lib.music + QStringLiteral("/other/gone.flac"), five = look + QStringLiteral("/five.flac");
        QVERIFY(writeFlac(gone, 262, QStringLiteral("Five"), QStringLiteral("Dee"), QStringLiteral("Live")));
        QVERIFY(writeSong(lib.music + QStringLiteral("/other/stays.wav")));
        ImportSettings settings = lib.settings();
        settings.musicDirs = {look};
        settings.skipStillImages = false;
        QVERIFY(QDir().mkpath(look));
        lib.importer->setSettings(settings);
        lib.importer->setKeepsUndo(true);
        QVERIFY(lib.settle());
        const qint64 orphan = lib.giveMusicVideo(gone, QStringLiteral("up"), 262, false);
        QVERIFY(orphan > 0 && QFile::remove(gone));
        QVERIFY(lib.settle());
        QCOMPARE(lib.importer->untrackedIds(), QSet<qint64>{orphan});
        QVERIFY(site.offer({QStringLiteral("up")}, 262));
        QVERIFY(lib.importer->deleteUntracked(orphan));

        if (!late)
            QVERIFY(lib.undo());
        // Another file of the song, under other tags: not the track that left.
        QVERIFY(site.hold(QStringLiteral("up.video")));
        QVERIFY(writeFlac(five, 262, QStringLiteral("Five"), QStringLiteral("Dee"), QStringLiteral("Single")));
        QSignalSpy idle(lib.importer.get(), &ImportManager::idle);
        lib.importer->rescan();
        if (late) {
            QTRY_VERIFY_WITH_TIMEOUT(site.asked(QStringLiteral("up.video")), 30000);
            lib.importer->undoVerdict();
            QTest::qWait(300); // (it waits for the import, which holds the upload)
            QVERIFY(lib.importer->settling() && lib.rows(QStringLiteral("videos")).isEmpty());
        }
        QVERIFY(site.release(QStringLiteral("up.video")));
        QVERIFY(idle.wait(60000));
        QTRY_VERIFY(!lib.importer->settling());

        QCOMPARE(site.asked(QStringLiteral("up.video")), late);
        QCOMPARE(lib.rows(QStringLiteral("videos")).size(), 1);
        const std::optional<VideoInfo> v = lib.videoOf(five);
        QVERIFY(v && v->ytId == QLatin1String("up"));
        QVERIFY(lib.importer->untrackedIds().isEmpty());
        QStringList videos;
        for (const QString &name : lib.files().keys()) {
            if (name.endsWith(QLatin1String(".mkv")))
                videos << name;
        }
        QCOMPARE(videos, QStringList{QDir(lib.mv).relativeFilePath(v->path)});
        QVERIFY(!lib.importer->undoAvailable() && !QFile::exists(lib.asideFolder()));
    }

    // Bugs caught: 0, False positives: 0
    // An orphan is deleted at once, also while a verdict given before it is
    // still being carried out: it is the last step, and the one taken back.
    void orphanDeletedDuringAVerdict_data()
    {
        QTest::addColumn<bool>("early");
        QTest::newRow("Undo once the verdict is through") << false;
        QTest::newRow("Undo before that") << true;
    }
    void orphanDeletedDuringAVerdict()
    {
        QFETCH(bool, early);
        Library lib;
        const QString one = lib.music + QStringLiteral("/A/one.wav"), two = lib.music + QStringLiteral("/A/two.wav");
        QVERIFY(writeSong(one) && writeSong(two));
        lib.importer->setSettings(lib.settings());
        lib.importer->setKeepsUndo(true);
        QVERIFY(lib.settle());
        const qint64 orphan = lib.giveWholeVideo(one, QStringLiteral("one")), judged = lib.giveRealVideo(two, QStringLiteral("two"), true);
        QVERIFY(orphan > 0 && judged > 0 && QFile::remove(one));
        QVERIFY(lib.settle());

        lib.importer->approveVideo(judged); // (its file is written anew, which takes a moment)
        QVERIFY(lib.importer->deleteUntracked(orphan));
        QVERIFY(!lib.db->video(orphan) && lib.db->video(judged)->review);
        if (!early) {
            QTRY_VERIFY_WITH_TIMEOUT(!lib.importer->settling(), 30000);
            QVERIFY(!lib.db->video(judged)->review);
            QCOMPARE(lib.asideFiles(), 4);
        }
        QVERIFY(lib.importer->undoLabel().contains(QStringLiteral("“one”")));
        QVERIFY(lib.undo());
        QVERIFY(!lib.importer->undoAvailable()); // (nor the verdict, which was given before)
        QVERIFY(lib.db->video(orphan) && lib.hasFile(orphan) && !lib.db->video(judged)->review);
        QVERIFY(!QFile::exists(lib.asideFolder()));
    }

    // Bugs caught: 0, False positives: 0
    // A video turned down, whose upload another track has got since: that one
    // keeps it, and the track it was turned down for is left as it is by now.
    // But it may be offered the upload again.
    void rejectionTakenBackAfterAnotherTrackGotTheUpload()
    {
        Library lib;
        const QString one = lib.music + QStringLiteral("/A/one.wav"), two = lib.music + QStringLiteral("/A/two.wav");
        QVERIFY(writeSong(one) && writeSong(two));
        lib.importer->setSettings(lib.settings());
        lib.importer->setKeepsUndo(true);
        QVERIFY(lib.settle());
        const qint64 judged = lib.giveWholeVideo(one, QStringLiteral("up"));
        QVERIFY(judged > 0 && lib.putUnderReview(judged, one, 0));
        lib.importer->rejectVideo(judged);
        QTRY_VERIFY(!lib.importer->settling());
        QVERIFY(!lib.db->video(judged) && lib.db->videoRejectedFor(lib.db->tracksByPath().value(one), QStringLiteral("up")));

        QVERIFY(lib.giveWholeVideo(two, QStringLiteral("up")) > 0);
        const QStringList videos = lib.rows(QStringLiteral("videos")), tracks = lib.rows(QStringLiteral("tracks"));
        const QMap<QString, QByteArray> files = lib.files();
        QVERIFY(lib.undo());
        QCOMPARE(lib.rows(QStringLiteral("videos")), videos);
        QCOMPARE(lib.rows(QStringLiteral("tracks")), tracks);
        QCOMPARE(lib.files(), files);
        QVERIFY(!lib.db->videoRejectedFor(lib.db->tracksByPath().value(one), QStringLiteral("up")));
        QVERIFY(!lib.importer->undoAvailable() && !QFile::exists(lib.asideFolder()));
    }

    // Bugs caught: 0, False positives: 0
    // Deleting all orphans at once is a step as well: a verdict given before
    // it can no longer be taken back. (Where there are none, it is no step.)
    void deletingAllOrphansEndsAVerdict()
    {
        Library lib;
        const QString one = lib.music + QStringLiteral("/A/one.wav"), two = lib.music + QStringLiteral("/A/two.wav");
        QVERIFY(writeSong(one) && writeSong(two));
        lib.importer->setSettings(lib.settings());
        lib.importer->setKeepsUndo(true);
        QVERIFY(lib.settle());
        const qint64 orphan = lib.giveWholeVideo(one, QStringLiteral("one")), judged = lib.giveWholeVideo(two, QStringLiteral("two"));
        QVERIFY(orphan > 0 && judged > 0 && lib.putUnderReview(judged, two, 0));
        lib.importer->rejectVideo(judged);
        QTRY_VERIFY(!lib.importer->settling());
        QCOMPARE(lib.importer->deleteUntracked(), 0);
        QVERIFY(lib.importer->undoAvailable());

        QVERIFY(QFile::remove(one));
        QVERIFY(lib.settle());
        QCOMPARE(lib.importer->deleteUntracked(), 1);
        QVERIFY(!lib.importer->undoAvailable() && !QFile::exists(lib.asideFolder()) && lib.files().isEmpty());
    }

    // Bugs caught: 0, False positives: 0
    // Undo waits while something else works on the upload. The app closing
    // meanwhile does not lose the video.
    void orphanTakenBackAsTheAppCloses()
    {
        Library lib;
        const FakeSite site(lib.tmp.filePath(QStringLiteral("site")));
        QVERIFY(site.ready());
        const QString one = lib.music + QStringLiteral("/A/one.wav");
        QVERIFY(writeSong(one) && writeSong(lib.music + QStringLiteral("/A/another.wav")));
        QFile cookies(lib.tmp.filePath(QStringLiteral("cookies.txt")));
        QVERIFY(cookies.open(QIODevice::WriteOnly) && cookies.write("# Netscape HTTP Cookie File\n.youtube.com\tTRUE\t/\tTRUE\t0\tSID\ttest\n") > 0);
        cookies.close();
        ImportSettings settings = lib.settings();
        settings.cookiesFile = cookies.fileName();
        lib.importer->setSettings(settings);
        lib.importer->setKeepsUndo(true);
        QVERIFY(lib.settle());
        const qint64 orphan = lib.giveWholeVideo(one, QStringLiteral("one"));
        const QMap<QString, QByteArray> files = lib.files();
        QVERIFY(orphan > 0 && QFile::remove(one));
        QVERIFY(lib.settle());

        QVERIFY(site.cling(QStringLiteral("one.audio")));
        lib.importer->checkQuality();
        QTRY_VERIFY_WITH_TIMEOUT(site.asked(QStringLiteral("one.audio")), 30000);
        QVERIFY(lib.importer->deleteUntracked(orphan));
        lib.importer->undoVerdict();
        QTest::qWait(300);
        QVERIFY(lib.importer->settling() && !lib.db->video(orphan));
        lib.importer->stop();
        QVERIFY(lib.db->video(orphan).has_value());
        QCOMPARE(lib.files(), files);
        QVERIFY(!QFile::exists(lib.asideFolder()));
    }

    // Bugs caught: 0, False positives: 0
    // A file that cannot be moved is not lost: the video stays where ✗
    // cannot set it aside, and Undo stays where it cannot put it back.
    void orphanWhoseFilesCannotBeMoved()
    {
        Library lib;
        const QString one = lib.music + QStringLiteral("/A/one.wav");
        QVERIFY(writeSong(one) && writeSong(lib.music + QStringLiteral("/A/another.wav")));
        lib.importer->setSettings(lib.settings());
        lib.importer->setKeepsUndo(true);
        QVERIFY(lib.settle());
        const qint64 orphan = lib.giveWholeVideo(one, QStringLiteral("one"));
        QVERIFY(orphan > 0 && QFile::remove(one));
        QVERIFY(lib.settle());
        const QStringList videos = lib.rows(QStringLiteral("videos")), tracks = lib.rows(QStringLiteral("tracks"));
        const QMap<QString, QByteArray> files = lib.files();

        // (A file where a folder would have to be.)
        QFile inTheWay(lib.asideFolder());
        QVERIFY(inTheWay.open(QIODevice::WriteOnly));
        inTheWay.close();
        const auto refused = [&] {
            return !lib.importer->deleteUntracked(orphan) && !lib.importer->undoAvailable() && lib.rows(QStringLiteral("videos")) == videos
                && lib.rows(QStringLiteral("tracks")) == tracks && lib.files() == files;
        };
        QVERIFY(refused());
        QVERIFY(inTheWay.remove());
        // (Folders where its second file would go, whichever step it is.)
        for (int step = 1; step < 9; ++step)
            QVERIFY(QDir().mkpath(lib.asideFolder() + QStringLiteral("/%1-1").arg(step)));
        QVERIFY(refused());
        QCOMPARE(lib.asideFiles(), 0);
        QVERIFY(QDir(lib.asideFolder()).removeRecursively());
        // (A folder where its picture was is not taken for that.)
        {
            const QString picture = lib.db->video(orphan)->thumb;
            QVERIFY(QFile::rename(picture, lib.tmp.filePath(QStringLiteral("picture"))) && QDir().mkpath(picture + QStringLiteral("/kept")));
            QVERIFY(!lib.importer->deleteUntracked(orphan) && !lib.importer->undoAvailable() && lib.db->video(orphan));
            QVERIFY(QDir(picture).exists(QStringLiteral("kept")) && QDir().rmdir(picture + QStringLiteral("/kept")) && QDir().rmdir(picture));
            QVERIFY(QFile::rename(lib.tmp.filePath(QStringLiteral("picture")), picture));
        }

        // The first of them, and the last: none is put back without the rest.
        const QString folder = QFileInfo(lib.db->video(orphan)->path).absolutePath(), thumb = lib.db->video(orphan)->thumb;
        QVERIFY(lib.importer->deleteUntracked(orphan) && !QFile::exists(folder));
        inTheWay.setFileName(folder);
        QVERIFY(inTheWay.open(QIODevice::WriteOnly));
        inTheWay.close();
        QVERIFY(lib.undo());
        QVERIFY(!lib.db->video(orphan) && lib.importer->undoAvailable());
        QCOMPARE(lib.asideFiles(), 4);
        QVERIFY(inTheWay.remove() && QDir().mkpath(thumb));
        QVERIFY(lib.undo());
        QVERIFY(!lib.db->video(orphan) && lib.importer->undoAvailable() && lib.files().isEmpty());
        QCOMPARE(lib.asideFiles(), 4);
        QVERIFY(QDir().rmdir(thumb));
        // (Nor over a file that has come to its place.)
        inTheWay.setFileName(thumb);
        QVERIFY(QDir().mkpath(folder) && inTheWay.open(QIODevice::WriteOnly));
        inTheWay.close();
        QVERIFY(lib.undo());
        QVERIFY(!lib.db->video(orphan) && lib.importer->undoAvailable() && QFile::exists(thumb));
        QCOMPARE(lib.files().size(), 1);
        QVERIFY(inTheWay.remove());
        QVERIFY(lib.undo());
        QCOMPARE(lib.rows(QStringLiteral("videos")), videos);
        QCOMPARE(lib.rows(QStringLiteral("tracks")), tracks);
        QCOMPARE(lib.files(), files);
        QVERIFY(!lib.importer->undoAvailable());
    }

    static void unsavedKinds()
    {
        QTest::addColumn<QString>("how");
        QTest::newRow("its first write fails") << QStringLiteral("first");
        QTest::newRow("its writes cannot be saved") << QStringLiteral("saving");
    }

    // Bugs caught: 0, False positives: 0
    // ✗ on an orphan while the library cannot be written: the video stays,
    // with its files, and nothing says that it was deleted. The same where
    // nothing is set aside, and for all orphans at once. It works afterward.
    void orphanWhoseDeletionIsNotSaved_data()
    {
        unsavedKinds();
        QTest::newRow("another program has the library") << QStringLiteral("locked");
    }
    void orphanWhoseDeletionIsNotSaved()
    {
        QFETCH(QString, how);
        Library lib;
        const QString one = lib.music + QStringLiteral("/A/one.wav");
        QVERIFY(writeSong(one) && writeSong(lib.music + QStringLiteral("/A/another.wav")));
        lib.importer->setSettings(lib.settings());
        QVERIFY(lib.settle());
        const qint64 orphan = lib.giveWholeVideo(one, QStringLiteral("one"));
        QVERIFY(orphan > 0 && QFile::remove(one));
        QVERIFY(lib.settle());
        const Library::Whole before = lib.whole();
        QSignalSpy removed(lib.importer.get(), &ImportManager::videoRemoved);

        QVERIFY(lib.breakSaving(how));
        for (const bool keepsUndo : {true, false}) {
            lib.importer->setKeepsUndo(keepsUndo);
            QVERIFY(!lib.importer->deleteUntracked(orphan));
            QVERIFY(lib.whole() == before);
            QVERIFY(!lib.importer->undoAvailable() && lib.asideFiles() == 0);
        }
        QCOMPARE(lib.importer->deleteUntracked(), 0);
        QVERIFY(lib.whole() == before);
        QCOMPARE(removed.size(), 0);
        QCOMPARE(lib.logged(QStringLiteral("untracked-deleted")), 0);
        QVERIFY(!lib.db->saveError().isEmpty());

        QVERIFY(lib.mendSaving());
        lib.importer->setKeepsUndo(true);
        QVERIFY(lib.importer->deleteUntracked(orphan));
        QVERIFY(lib.db->saveError().isEmpty());
        QVERIFY(!lib.db->video(orphan) && lib.files().isEmpty());
        QCOMPARE(removed.size(), 1);
        QVERIFY(lib.undo());
        QVERIFY(lib.whole() == before);
    }

    // Bugs caught: 0, False positives: 0
    // Undo of a deletion while the library cannot be written: the video is
    // not half back, its files are still set aside, and Undo can be tried
    // again, which then puts it all back.
    void undoThatIsNotSaved_data() { unsavedKinds(); }
    void undoThatIsNotSaved()
    {
        QFETCH(QString, how);
        Library lib;
        const QString one = lib.music + QStringLiteral("/A/one.wav");
        QVERIFY(writeSong(one) && writeSong(lib.music + QStringLiteral("/A/another.wav")));
        lib.importer->setSettings(lib.settings());
        lib.importer->setKeepsUndo(true);
        QVERIFY(lib.settle());
        const qint64 orphan = lib.giveWholeVideo(one, QStringLiteral("one"));
        QVERIFY(orphan > 0 && QFile::remove(one));
        QVERIFY(lib.settle());
        const Library::Whole before = lib.whole();
        QVERIFY(lib.importer->deleteUntracked(orphan));
        const Library::Whole deleted = lib.whole();
        const QString label = lib.importer->undoLabel();

        QVERIFY(lib.breakSaving(how));
        QSignalSpy added(lib.importer.get(), &ImportManager::videoAdded);
        for (int again = 0; again < 2; ++again) {
            QVERIFY(lib.undo());
            QVERIFY(lib.whole() == deleted);
            QVERIFY(!QFile::exists(lib.mv + QStringLiteral("/Thé one")));
            QCOMPARE(lib.asideFiles(), 4);
            QCOMPARE(lib.importer->undoLabel(), label);
        }
        QCOMPARE(added.size(), 0);
        QCOMPARE(lib.logged(QStringLiteral("undo")), 0);
        QVERIFY(!lib.db->saveError().isEmpty());

        QVERIFY(lib.mendSaving());
        QVERIFY(lib.undo());
        QVERIFY(lib.whole() == before);
        QCOMPARE(added.size(), 1);
        QVERIFY(!lib.importer->undoAvailable() && !QFile::exists(lib.asideFolder()));
    }

    // Bugs caught: 0, False positives: 0
    // A verdict while the library cannot be written, whichever of its writes
    // is the one that fails: the video waits for review as before, with the
    // file it had, and there is nothing to take back. Given again, it counts;
    // and an Undo that is not saved leaves it standing until the next try.
    // (Accepting this one writes its file anew: the track's audio goes.)
    void verdictThatIsNotSaved_data()
    {
        QTest::addColumn<bool>("accept");
        QTest::addColumn<bool>("keepsUndo");
        QTest::addColumn<QString>("how");
        for (const bool accept : {true, false}) {
            for (const bool keepsUndo : {true, false}) {
                for (const char *how : {"first", "last", "saving"})
                    QTest::addRow("%s, %s, %s", accept ? "accept" : "reject", keepsUndo ? "in the app" : "headless", how) << accept << keepsUndo << QString::fromLatin1(how);
            }
        }
    }
    void verdictThatIsNotSaved()
    {
        QFETCH(bool, accept);
        QFETCH(bool, keepsUndo);
        QFETCH(QString, how);
        Library lib;
        const QString alpha = lib.music + QStringLiteral("/alpha.flac");
        QVERIFY(writeFlac(alpha, 262, QStringLiteral("Alpha"), QStringLiteral("Ann"), QStringLiteral("One")));
        ImportSettings settings = lib.settings();
        settings.replaceAudio = false;
        lib.importer->setSettings(settings);
        lib.importer->setKeepsUndo(keepsUndo);
        QVERIFY(lib.settle());
        const qint64 judged = lib.giveMusicVideo(alpha, QStringLiteral("judged"), 262, true);
        QVERIFY(judged > 0 && lib.putUnderReview(judged, alpha, 0));
        const Library::Whole before = lib.whole();
        const auto judge = [&] {
            accept ? lib.importer->approveVideo(judged) : lib.importer->rejectVideo(judged);
            return QTest::qWaitFor([&] { return !lib.importer->settling(); }, 30000);
        };

        QVERIFY(lib.breakSaving(how));
        QSignalSpy removed(lib.importer.get(), &ImportManager::videoRemoved);
        QVERIFY(judge());
        QCOMPARE(lib.whole().rows, before.rows);
        QVERIFY(lib.files() == before.files);
        QCOMPARE(removed.size(), 0);
        QVERIFY(!lib.importer->undoAvailable() && !QFile::exists(lib.asideFolder()));
        QCOMPARE(lib.logged(QStringLiteral("verdict")), 0);
        QVERIFY(!lib.db->saveError().isEmpty());

        QVERIFY(lib.mendSaving());
        QVERIFY(judge());
        const Library::Whole after = lib.whole();
        const std::optional<VideoInfo> v = lib.db->video(judged);
        QVERIFY(accept ? v && !v->review && v->ytStream == 0 && lib.videoOf(alpha) : !v && after.files.isEmpty());
        QVERIFY(after.files != before.files);
        QCOMPARE(lib.logged(QStringLiteral("verdict")), 1);
        QVERIFY(lib.db->saveError().isEmpty());
        QCOMPARE(lib.importer->undoAvailable(), keepsUndo);
        QCOMPARE(QFile::exists(lib.asideFolder()), keepsUndo);
        if (!keepsUndo)
            return;

        QVERIFY(lib.breakSaving(how));
        QVERIFY(lib.undo());
        QCOMPARE(lib.whole().rows, after.rows);
        QVERIFY(lib.files() == after.files);
        QVERIFY(lib.importer->undoAvailable() && lib.asideFiles() == 1);
        QVERIFY(lib.mendSaving());
        QVERIFY(lib.undo());
        QVERIFY(lib.files() == before.files);
        QVERIFY(lib.db->video(judged) && lib.db->video(judged)->review && lib.db->candidacies(lib.db->tracksByPath().value(alpha)).size() == 1);
        QVERIFY(!lib.importer->undoAvailable() && !QFile::exists(lib.asideFolder()));
    }

    // Bugs caught: 0, False positives: 0
    // A video is accepted for another track than the one its file was made
    // for: the file has that track's tags too, also where its streams are
    // right as they are. Accepted once more for the track it is tagged as, it
    // is not written again.
    void acceptedVideoIsTaggedAsItsTrack_data()
    {
        QTest::addColumn<bool>("own"); // the file has the accepted track's audio
        QTest::newRow("YouTube's audio alone") << false;
        QTest::newRow("the track's audio") << true;
    }
    void acceptedVideoIsTaggedAsItsTrack()
    {
        QFETCH(bool, own);
        Library lib;
        const QString alpha = lib.music + QStringLiteral("/alpha.flac"), beta = lib.music + QStringLiteral("/beta.flac");
        QVERIFY(writeFlac(alpha, 262, QStringLiteral("Alpha"), QStringLiteral("Ann"), QStringLiteral("One")));
        QVERIFY(writeFlac(beta, 392, QStringLiteral("Beta"), QStringLiteral("Bob"), QString())); // (it has no album)
        ImportSettings settings = lib.settings();
        settings.replaceAudio = own;
        lib.importer->setSettings(settings);
        QVERIFY(lib.settle());
        const qint64 card = lib.giveMusicVideo(beta, QStringLiteral("card"), 392, own);
        QVERIFY(card > 0);
        const QString file = lib.db->video(card)->path, made = lib.tmp.filePath(QStringLiteral("made.mkv"));
        const auto retag = [&](const QStringList &tags) {
            QStringList args{QStringLiteral("-i"), file, QStringLiteral("-map"), QStringLiteral("0"), QStringLiteral("-c"), QStringLiteral("copy")};
            for (const QString &tag : tags)
                args << QStringLiteral("-metadata") << tag;
            return ffmpeg(args << made) && QFile::remove(file) && QFile::rename(made, file);
        };
        QVERIFY(retag({QStringLiteral("title=Alpha"), QStringLiteral("artist=Ann"), QStringLiteral("album=One")}));
        QVERIFY(lib.putUnderReview(card, alpha, 0) && lib.putUnderReview(card, beta, own ? 1 : 0));
        const auto accept = [&] {
            lib.importer->approveVideo(card, lib.db->tracksByPath().value(beta).id);
            return QTest::qWaitFor([&] { return !lib.importer->settling(); }, 30000) && lib.videoOf(beta) && !lib.videoOf(beta)->review;
        };
        const QString tags = QStringLiteral("format_tags=title,artist,album"), streams = own ? QStringLiteral("flac opus") : QStringLiteral("opus");
        QCOMPARE(probed(file, tags), QStringLiteral("Alpha,Ann,One"));

        QVERIFY(accept());
        QCOMPARE(probed(file, tags), QStringLiteral("Beta,Bob"));
        QCOMPARE(probed(file, QStringLiteral("stream=codec_name"), QStringLiteral("a")), streams);

        const QByteArray whole = lib.files().value(QDir(lib.mv).relativeFilePath(file)); // (written again it would differ: its id is made up anew)
        QVERIFY(!whole.isEmpty() && lib.putUnderReview(card, beta, own ? 1 : 0));
        QVERIFY(accept());
        QVERIFY(lib.files().value(QDir(lib.mv).relativeFilePath(file)) == whole);

        // One wrong tag is enough: an album the track is not on.
        QVERIFY(retag({QStringLiteral("album=One")}) && lib.putUnderReview(card, beta, own ? 1 : 0));
        QVERIFY(accept());
        QCOMPARE(probed(file, tags), QStringLiteral("Beta,Bob"));
    }

    // Bugs caught: 0, False positives: 0
    // A video two tracks have, from before a video had one: the closer fit
    // keeps it, and the file is tagged as that track's, whoever's it was
    // made as and though it plays YouTube's audio before and after. A file
    // that cannot be written stays as it is, and the video is settled all
    // the same.
    void sharedVideoIsTaggedAsItsKeeper_data()
    {
        QTest::addColumn<bool>("writable");
        QTest::newRow("tagged") << true;
        QTest::newRow("cannot be written") << false;
    }
    void sharedVideoIsTaggedAsItsKeeper()
    {
        QFETCH(bool, writable);
        qputenv("MVPLAYER_NO_MUSICBRAINZ", "1");
        qputenv("MVPLAYER_MIN_TRACK_SECS", "20");
        const auto unset = qScopeGuard([] { qunsetenv("MVPLAYER_NO_MUSICBRAINZ"); qunsetenv("MVPLAYER_MIN_TRACK_SECS"); });
        Library lib;
        const FakeSite site(lib.tmp.filePath(QStringLiteral("site")));
        QVERIFY(site.list({{QStringLiteral("topic"), QStringLiteral("Beta"), QStringLiteral("Ann - Topic")}})); // (nothing usable)
        const QString alpha = lib.music + QStringLiteral("/alpha.flac"), beta = lib.music + QStringLiteral("/beta.flac");
        QVERIFY(writeFlac(alpha, 262, QStringLiteral("Alpha"), QStringLiteral("Ann"), QStringLiteral("One")));
        QVERIFY(writeFlac(beta, 392, QStringLiteral("Beta"), QStringLiteral("Ann"), QStringLiteral("Two")));
        ImportSettings settings = lib.settings();
        settings.replaceAudio = false;
        settings.skipStillImages = false;
        lib.importer->setSettings(settings);
        QVERIFY(lib.settle());
        const qint64 shared = lib.giveMusicVideo(alpha, QStringLiteral("shared"), 392, false);
        QVERIFY(shared > 0);
        VideoInfo v = *lib.db->video(shared);
        v.vouched = true; // (the re-import has nothing against it)
        lib.db->updateVideoMedia(v);
        const qint64 betaId = lib.db->tracksByPath().value(beta).id;
        QVERIFY(lib.db->giveNewRecording(betaId) > 0); // (known already: the scan beside the re-import would tell it at any moment)
        lib.db->setTrackResult(betaId, QStringLiteral("done"), shared, QString());
        QVERIFY(writable || QDir().mkpath(v.path + QStringLiteral(".part.mkv"))); // (in the way of the new file)
        QSignalSpy idle(lib.importer.get(), &ImportManager::idle);
        QCOMPARE(lib.importer->reimport({betaId}), 1);
        QVERIFY(idle.wait(60000));

        QVERIFY(lib.videoOf(beta) && lib.videoOf(beta)->id == shared && !lib.videoOf(alpha));
        QCOMPARE(lib.logged(QStringLiteral("shared-settled")), 1);
        QCOMPARE(probed(v.path, QStringLiteral("format_tags=title,album")), writable ? QStringLiteral("Beta,Two") : QStringLiteral("Alpha"));
    }

    // Bugs caught: 0, False positives: 0
    // Replace… with an upload under review whose candidates cannot be let
    // go: the track keeps the video it had, and the upload waits for review
    // as before, with the file it had. The next try goes through, with nobody
    // left waiting for that upload.
    void replaceThatIsNotSaved()
    {
        Library lib;
        const FakeSite site(lib.tmp.filePath(QStringLiteral("site")));
        const QString alpha = lib.music + QStringLiteral("/alpha.flac"), beta = lib.music + QStringLiteral("/beta.flac");
        QVERIFY(writeFlac(alpha, 262, QStringLiteral("Alpha"), QStringLiteral("Ann"), QStringLiteral("One")));
        QVERIFY(writeFlac(beta, 392, QStringLiteral("Beta"), QStringLiteral("Ann"), QStringLiteral("Two")));
        lib.importer->setSettings(lib.settings());
        QVERIFY(lib.settle());
        const qint64 first = lib.giveMusicVideo(beta, QStringLiteral("first"), 523, false);
        const qint64 other = lib.giveMusicVideo(alpha, QStringLiteral("other"), 262, true);
        QVERIFY(first > 0 && other > 0 && lib.putUnderReview(other, alpha, 1));

        const Library::Whole before = lib.whole();

        QVERIFY(lib.breakSaving(QStringLiteral("last")));
        QVERIFY(lib.replace(first, QStringLiteral("other")));
        QCOMPARE(lib.whole().rows, before.rows);
        QVERIFY(lib.files() == before.files && !QFile::exists(lib.asideFolder()));
        QCOMPARE(lib.logged(QStringLiteral("replace")), 0);

        QVERIFY(lib.mendSaving());
        QVERIFY(lib.replace(first, QStringLiteral("other")));
        QVERIFY(lib.videoOf(beta) && lib.videoOf(beta)->id == other && lib.hasFile(other) && !lib.db->video(first));
        QCOMPARE(lib.logged(QStringLiteral("replace")), 1);
        QCOMPARE(lib.db->tracksByPath().value(alpha).state, QStringLiteral("not_found"));
        QCOMPARE(lib.db->candidateCount(other), 0);
        QVERIFY(!QFile::exists(lib.asideFolder()));
    }

    // Bugs caught: 0, False positives: 0
    // A video is accepted, and that its track is no candidate of another one
    // anymore is not saved: the next scan sees to that, and the other goes.
    // The verdict taken back after that does not bring it up without its file.
    void withdrawalThatIsNotSaved()
    {
        Library lib;
        const QString alpha = lib.music + QStringLiteral("/alpha.flac");
        QVERIFY(writeFlac(alpha, 262, QStringLiteral("Alpha"), QStringLiteral("Ann"), QStringLiteral("One")));
        lib.importer->setSettings(lib.settings());
        lib.importer->setKeepsUndo(true);
        QVERIFY(lib.settle());
        const qint64 judged = lib.giveMusicVideo(alpha, QStringLiteral("judged"), 262, true);
        QVERIFY(judged > 0 && lib.putUnderReview(judged, alpha, 1));
        const qint64 other = lib.giveMusicVideo(alpha, QStringLiteral("other"), 262, true);
        lib.putUnderReview(other, alpha, 1);
        const auto candidacies = [&] { return lib.db->candidacies(lib.db->tracksByPath().value(alpha)).size(); };
        QCOMPARE(candidacies(), 2);

        QVERIFY(lib.sql({QStringLiteral("CREATE TRIGGER broken_candidates_DELETE BEFORE DELETE ON candidates WHEN OLD.video_id = %1"
                                        " BEGIN SELECT RAISE(ABORT, 'database or disk is full'); END").arg(other)}));
        lib.importer->approveVideo(judged);
        QVERIFY(QTest::qWaitFor([&] { return !lib.importer->settling(); }, 30000));
        QVERIFY(lib.videoOf(alpha) && lib.videoOf(alpha)->id == judged && lib.hasFile(other));
        QCOMPARE(candidacies(), 1);

        QVERIFY(lib.mendSaving());
        QVERIFY(lib.settle());
        QVERIFY(!lib.db->video(other) && lib.importer->undoAvailable());
        QVERIFY(lib.undo());
        QVERIFY(lib.db->video(judged) && lib.db->video(judged)->review && lib.hasFile(judged));
        QVERIFY(!lib.db->video(other));
        QCOMPARE(candidacies(), 1);
    }

    // Bugs caught: 0, False positives: 0
    // A song new to the library whose number as a recording is not saved is
    // identified again by the next scan, not left without one for good.
    void newSongWhoseRecordingIsNotSaved()
    {
        qputenv("MVPLAYER_MIN_TRACK_SECS", "20");
        const auto unset = qScopeGuard([] { qunsetenv("MVPLAYER_MIN_TRACK_SECS"); });
        Library lib;
        const QString alpha = lib.music + QStringLiteral("/alpha.flac");
        QVERIFY(writeFlac(alpha, 262, QStringLiteral("Alpha"), QStringLiteral("Ann"), QStringLiteral("One")));
        const auto scan = [&] { return LibraryScanner::scan({lib.music}, {lib.music}, *lib.db, nullptr, {}); };
        QVERIFY(lib.sql({QStringLiteral("CREATE TRIGGER broken BEFORE UPDATE OF recording ON tracks WHEN NEW.recording > 0"
                                        " BEGIN SELECT RAISE(ABORT, 'database or disk is full'); END")}));
        QVERIFY(scan().events.isEmpty()); // (nor is it said to be queued)
        QVERIFY(lib.db->tracksByPath().contains(alpha));
        QCOMPARE(lib.db->tracksByPath().value(alpha).recording, 0);
        QVERIFY(lib.sql({QStringLiteral("DROP TRIGGER broken")}));
        scan();
        QVERIFY(lib.db->tracksByPath().value(alpha).recording > 0);
    }

    // Bugs caught: 0, False positives: 0
    // A song outside the video folders is looked up at once when a re-import
    // names it (H9), and has no number as a recording until the scan that
    // comes with it gives it one. It is the card's candidate once, whichever
    // was first, and still once when it is imported again.
    void songNumberedDuringItsLookup()
    {
        qputenv("MVPLAYER_NO_MUSICBRAINZ", "1");
        qputenv("MVPLAYER_MIN_TRACK_SECS", "20");
        const auto unset = qScopeGuard([] { qunsetenv("MVPLAYER_NO_MUSICBRAINZ"); qunsetenv("MVPLAYER_MIN_TRACK_SECS"); });
        Library lib;
        const FakeSite site(lib.tmp.filePath(QStringLiteral("site")));
        QVERIFY(site.offer({QStringLiteral("card")}, 392));
        QVERIFY(site.list({{QStringLiteral("card"), QStringLiteral("Ann - Beta (Official Music Video)"), QStringLiteral("Fans"), false}}));
        const QString beta = lib.music + QStringLiteral("/beta.flac");
        QVERIFY(writeFlac(beta, 392, QStringLiteral("Beta"), QStringLiteral("Ann"), QString()));
        ImportSettings settings = lib.settings();
        settings.replaceAudio = settings.skipStillImages = false;
        lib.importer->setSettings(settings);
        QVERIFY(lib.settle());
        const qint64 track = lib.db->tracksByPath().value(beta).id;
        QCOMPARE(lib.db->track(track)->recording, 0);

        QVERIFY(site.hold(QStringLiteral("card.listen")));
        QSignalSpy idle(lib.importer.get(), &ImportManager::idle);
        lib.db->setTrackReimport(track); // (or the import starts the scan at once, and it may be first)
        QCOMPARE(lib.importer->reimport({track}), 1);
        QTRY_VERIFY_WITH_TIMEOUT(site.asked(QStringLiteral("card.listen")), 30000);
        QCOMPARE(lib.db->track(track)->recording, 0);
        lib.importer->rescan();
        QTRY_VERIFY_WITH_TIMEOUT(lib.db->track(track)->recording > 0, 30000);
        QVERIFY(site.release(QStringLiteral("card.listen")));
        QVERIFY(idle.wait(60000));
        const auto cards = [&] { return lib.db->videosUnderReview(); };
        QCOMPARE(cards().size(), 1);
        QCOMPARE(lib.db->candidates(cards().first().id).size(), 1);
        QCOMPARE(lib.db->track(track)->state, QStringLiteral("review"));

        // The next import has nothing to look up, and importing it again
        // finds the card it has.
        QVERIFY(lib.settle());
        QCOMPARE(lib.logged(QStringLiteral("lookup")), 1);
        QCOMPARE(lib.importer->reimport({track}), 1);
        QVERIFY(idle.wait(60000));
        QCOMPARE(lib.logged(QStringLiteral("lookup")), 2);
        QCOMPARE(cards().size(), 1);
        QCOMPARE(lib.db->candidateCount(cards().first().id), 1);
    }

    // Bugs caught: 0, False positives: 0
    // Another file of a song that has a card is looked up as well, and the
    // scan finds that it is the same recording meanwhile. The card has the
    // song as its candidate already: once, with its audio in the file once.
    // Where the card was accepted before, both files have the video, and where
    // it is turned down while the lookup goes on, it does not come back.
    void fileJoinsItsRecordingDuringItsLookup_data()
    {
        QTest::addColumn<bool>("accepted");
        QTest::addColumn<bool>("turnedDown");
        QTest::newRow("the song has a card") << false << false;
        QTest::newRow("the song has a video") << true << false;
        QTest::newRow("the song's card is turned down") << false << true;
    }
    void fileJoinsItsRecordingDuringItsLookup()
    {
        QFETCH(bool, accepted);
        QFETCH(bool, turnedDown);
        qputenv("MVPLAYER_NO_MUSICBRAINZ", "1");
        qputenv("MVPLAYER_MIN_TRACK_SECS", "20");
        const auto unset = qScopeGuard([] { qunsetenv("MVPLAYER_NO_MUSICBRAINZ"); qunsetenv("MVPLAYER_MIN_TRACK_SECS"); });
        Library lib;
        const FakeSite site(lib.tmp.filePath(QStringLiteral("site")));
        QVERIFY(site.offer({QStringLiteral("card")}, 392) && site.offer({QStringLiteral("other")}, 523));
        const FakeSite::Upload card{QStringLiteral("card"), QStringLiteral("Ann - Beta"), QStringLiteral("Fans"), false};
        QVERIFY(site.list({card}));
        const QString first = lib.music + QStringLiteral("/first.flac"), second = lib.music + QStringLiteral("/second.flac");
        QVERIFY(writeFlac(first, 392, QStringLiteral("Beta"), QStringLiteral("Ann"), QStringLiteral("One")));
        ImportSettings settings = lib.settings();
        settings.skipStillImages = false;
        settings.allowUnofficial = true;
        lib.importer->setSettings(settings);
        QVERIFY(lib.settle());
        const auto track = [&](const QString &path) { return lib.db->tracksByPath().value(path); };
        QSignalSpy idle(lib.importer.get(), &ImportManager::idle);
        QCOMPARE(lib.importer->reimport({track(first).id}), 1);
        QVERIFY(idle.wait(60000));
        QVERIFY(lib.settle());
        QVERIFY(track(first).recording > 0);
        QCOMPARE(lib.db->videosUnderReview().size(), 1);
        const VideoInfo before = lib.db->videosUnderReview().first();
        const auto audio = [&] { return probed(before.path, QStringLiteral("stream=codec_name"), QStringLiteral("a")); };
        const QString streams = audio();
        QCOMPARE(lib.db->candidateRows(before.id).size(), 1);
        QCOMPARE(lib.db->candidateRows(before.id).first().stream, 1);
        if (accepted) {
            lib.importer->approveVideo(before.id);
            QVERIFY(QTest::qWaitFor([&] { return !lib.importer->settling(); }, 30000));
            QVERIFY(lib.videoOf(first) && lib.videoOf(first)->given);
        }

        QVERIFY(writeFlac(second, 392, QStringLiteral("Beta"), QStringLiteral("Ann"), QStringLiteral("Two")));
        QVERIFY(lib.settle());
        QCOMPARE(track(second).recording, 0);
        QVERIFY(QDir(ImportManager::dataDir(lib.mv) + QStringLiteral("/cache")).removeRecursively()); // (what was found is remembered for a day)
        QVERIFY(site.list({{QStringLiteral("other"), QStringLiteral("Ann - Beta (Official Music Video)"), QStringLiteral("Fans"), false}, card}));
        QVERIFY(site.hold(QStringLiteral("other.listen")));
        lib.db->setTrackReimport(track(second).id); // (as above)
        QCOMPARE(lib.importer->reimport({track(second).id}), 1);
        QTRY_VERIFY_WITH_TIMEOUT(site.asked(QStringLiteral("other.listen")), 30000);
        QCOMPARE(track(second).recording, 0);
        idle.clear();
        lib.importer->rescan();
        QTRY_COMPARE_WITH_TIMEOUT(track(second).recording, track(first).recording, 30000);
        if (turnedDown) {
            lib.importer->rejectVideo(before.id);
            QVERIFY(QTest::qWaitFor([&] { return !lib.importer->settling(); }, 30000));
        }
        QVERIFY(site.release(QStringLiteral("other.listen")));
        QVERIFY(idle.wait(60000));
        if (turnedDown) {
            QVERIFY(lib.db->allVideos().isEmpty() && lib.files().isEmpty());
            return;
        }
        if (accepted) {
            for (const QString &path : {first, second})
                QVERIFY2(lib.videoOf(path) && lib.videoOf(path)->id == before.id && lib.videoOf(path)->given, qPrintable(path));
            QVERIFY(lib.hasFile(before.id) && !lib.db->video(before.id)->review);
            return;
        }
        QCOMPARE(lib.db->candidateRows(before.id).size(), 1);
        QCOMPARE(lib.db->candidateRows(before.id).first().stream, 1);
        QCOMPARE(audio(), streams);
    }

    // Bugs caught: 0, False positives: 0
    // A library in which a track is a card's candidate twice, by the number
    // of its recording and by what it went by before it had one: opening it
    // leaves the one by the recording. A card that has only the other has it
    // by the recording from then on, and so do answers of the judge that
    // were left behind. Nothing else in the library changes, no file does,
    // and the next opening finds nothing to do. All of it is done, or none.
    void candidatesThatAreListedTwice()
    {
        qputenv("MVPLAYER_MIN_TRACK_SECS", "20");
        const auto unset = qScopeGuard([] { qunsetenv("MVPLAYER_MIN_TRACK_SECS"); });
        Library lib;
        const QString alpha = lib.music + QStringLiteral("/alpha.flac"), beta = lib.music + QStringLiteral("/beta.flac");
        QVERIFY(writeFlac(alpha, 262, QStringLiteral("Alpha"), QStringLiteral("Ann"), QStringLiteral("One")));
        QVERIFY(writeFlac(beta, 392, QStringLiteral("Beta"), QStringLiteral("Ann"), QStringLiteral("Two")));
        lib.importer->setSettings(lib.settings());
        QVERIFY(lib.settle());
        QVERIFY(lib.sql({QStringLiteral("UPDATE tracks SET recording = CASE title WHEN 'Alpha' THEN 7 ELSE 0 END")})); // (Beta has no number yet)
        const TrackInfo a = lib.db->tracksByPath().value(alpha), b = lib.db->tracksByPath().value(beta);
        QCOMPARE(a.recording, 7);
        QCOMPARE(b.recording, 0);
        const qint64 twice = lib.giveMusicVideo(alpha, QStringLiteral("twice"), 262, true);
        QVERIFY(twice > 0 && lib.putUnderReview(twice, alpha, 1));
        lib.db->addCandidate(twice, b, 0, 0.4, QString());
        const qint64 before = lib.giveMusicVideo(alpha, QStringLiteral("before"), 262, false);
        QVERIFY(before > 0);
        lib.db->setVideoReview(before, true);
        lib.db->setTrackResult(a.id, QStringLiteral("review"), 0, QString());
        const auto old = [&](qint64 video, const char *fit) {
            return QStringLiteral("INSERT INTO candidates (video_id, track_key, stream, fit, audio_detail) VALUES (%1, %2, 0, %3, '')")
                .arg(video).arg(-a.id).arg(QLatin1String(fit));
        };
        const Library::Whole clean = lib.whole();
        QVERIFY(lib.sql({old(twice, "0.8"), old(before, "0.7"),
                         QStringLiteral("INSERT INTO judge_advice (video_id, track_key, mode, model, keep, probability) VALUES (%1, %2, 'judge', 'one', 1, 0.6)")
                             .arg(twice).arg(-a.id)}));
        QCOMPARE(lib.db->candidates(twice).size(), 3);

        // Where the last of it cannot be saved, none of it is.
        const Library::Whole listed = lib.whole();
        QVERIFY(lib.sql({QStringLiteral("CREATE TRIGGER broken BEFORE UPDATE ON judge_advice BEGIN SELECT RAISE(ABORT, 'database or disk is full'); END")}));
        QVERIFY(lib.db->init(nullptr));
        QVERIFY(lib.whole() == listed);
        QVERIFY(lib.sql({QStringLiteral("DROP TRIGGER broken")}));

        QVERIFY(lib.db->init(nullptr));
        const auto keys = [&](qint64 video) {
            QVector<qint64> out;
            for (const Database::CandidateRow &r : lib.db->candidateRows(video))
                out << r.trackKey;
            return out;
        };
        QCOMPARE(keys(twice), (QVector<qint64>{a.recording, -b.id}));
        QCOMPARE(lib.db->candidateRows(twice).first().stream, 1); // (its audio is in the file)
        QCOMPARE(keys(before), QVector<qint64>{a.recording});
        QCOMPARE(lib.db->candidateRows(before).first().fit, 0.7);
        QCOMPARE(lib.db->advice(twice).size(), 1);
        QCOMPARE(lib.db->advice(twice).first().trackKey, a.recording);
        const Library::Whole opened = lib.whole();
        QCOMPARE(opened.files, clean.files);
        QCOMPARE(opened.rows.size(), clean.rows.size() + 1);
        for (const QString &row : clean.rows)
            QVERIFY2(opened.rows.contains(row), qPrintable(row));

        QVERIFY(lib.db->init(nullptr));
        QVERIFY(lib.whole() == opened);

        // (An answer whose candidate went by the recording already.)
        QVERIFY(lib.sql({QStringLiteral("UPDATE judge_advice SET track_key = %1").arg(-a.id)}));
        QVERIFY(lib.db->init(nullptr));
        QCOMPARE(lib.db->advice(twice).first().trackKey, a.recording);
        QVERIFY(lib.whole() == opened);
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
