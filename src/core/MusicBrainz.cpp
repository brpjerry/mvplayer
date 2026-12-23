#include "core/MusicBrainz.h"

#include "core/AcoustID.h"
#include "core/Types.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMutex>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QThread>
#include <QTimer>
#include <QUrl>

#include <cmath>

namespace {

// MusicBrainz asks for one request a second and a User-Agent that says who.
QMutex g_pace;
QElapsedTimer g_last;

// B17: how long after an error the same request is made again, each time.
constexpr int kAgainAfterSecs[] = {2, 5};

bool stopped(const std::atomic<bool> *cancel)
{
    return cancel && *cancel;
}

// Until `ms` have passed, `reply` is finished or `cancel` is set.
void waitFor(int ms, const std::atomic<bool> *cancel, QNetworkReply *reply = nullptr)
{
    QEventLoop loop;
    QTimer::singleShot(ms, &loop, &QEventLoop::quit);
    if (reply)
        QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    QTimer look;
    QObject::connect(&look, &QTimer::timeout, &loop, [&] {
        if (stopped(cancel))
            loop.quit();
    });
    if (cancel)
        look.start(100);
    loop.exec();
}

struct Answer {
    QByteArray body;
    QString error;
    bool missing = false; // it has no such record
    bool again = false;   // an error that is worth asking again (B17)
};

// One request, in its turn.
Answer ask(const QUrl &url, const std::atomic<bool> *cancel)
{
    Answer a;
    {
        QMutexLocker lock(&g_pace);
        const qint64 since = g_last.isValid() ? g_last.elapsed() : 1100;
        if (since < 1100 && !stopped(cancel))
            QThread::msleep(1100 - since);
        g_last.restart();
    }
    if (stopped(cancel)) {
        a.error = QStringLiteral("cancelled");
        return a;
    }
    QNetworkAccessManager net;
    QNetworkRequest req(url);
    req.setHeader(QNetworkRequest::UserAgentHeader,
                  QStringLiteral("mvplayer/%1 (https://github.com/brpjerry/mvplayer)").arg(QCoreApplication::applicationVersion()));
    QNetworkReply *reply = net.get(req);
    waitFor(20000, cancel, reply);
    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (!reply->isFinished()) {
        a.error = stopped(cancel) ? QStringLiteral("cancelled") : QStringLiteral("timed out");
    } else if (reply->error() == QNetworkReply::NoError) {
        a.body = reply->readAll();
    } else if (status == 404) {
        a.missing = true;
    } else {
        a.error = reply->errorString();
        a.again = status / 100 == 5 || reply->error() == QNetworkReply::RemoteHostClosedError;
    }
    reply->abort();
    reply->deleteLater();
    return a;
}

QString firstValue(const TrackInfo &track, const char *tag)
{
    return track.tags.value(QLatin1String(tag)).toString().section(QStringLiteral("; "), 0, 0).trimmed();
}

// A recording of the track's length, as far as MusicBrainz knows its length.
bool lengthFits(const QJsonObject &recording, double trackSeconds)
{
    const double ms = recording.value(QLatin1String("length")).toDouble();
    return ms <= 0 || trackSeconds <= 0 || std::abs(ms / 1000.0 - trackSeconds) <= MusicBrainz::kLengthSlack;
}

QStringList audioRecordings(const QJsonArray &recordings, double trackSeconds, int minScore)
{
    QStringList out;
    for (const QJsonValue &v : recordings) {
        const QJsonObject r = v.toObject();
        if (minScore > 0 && r.value(QLatin1String("score")).toVariant().toInt() < minScore)
            continue;
        const QString id = r.value(QLatin1String("id")).toString();
        if (!id.isEmpty() && !r.value(QLatin1String("video")).toBool() && lengthFits(r, trackSeconds) && !out.contains(id))
            out << id;
    }
    return out;
}

QString youtubeId(const QString &url)
{
    static const QRegularExpression re(QStringLiteral("(?:youtube\\.com/watch\\?(?:.*&)?v=|youtu\\.be/|youtube\\.com/embed/)([A-Za-z0-9_-]{11})"));
    const QRegularExpressionMatch m = re.match(url);
    return m.hasMatch() ? m.captured(1) : QString();
}

} // namespace

namespace MusicBrainz {

bool enabled()
{
    return !qEnvironmentVariableIsSet("MVPLAYER_NO_MUSICBRAINZ");
}

QByteArray get(const QString &path, QUrlQuery query, QString *error, bool *missing, const std::atomic<bool> *cancel)
{
    // (Tests stand a server of their own in for it.)
    QUrl url(qEnvironmentVariable("MVPLAYER_MUSICBRAINZ_URL", QStringLiteral("https://musicbrainz.org/ws/2/")) + path);
    query.addQueryItem(QStringLiteral("fmt"), QStringLiteral("json"));
    url.setQuery(query);
    Answer a = ask(url, cancel);
    for (int secs : kAgainAfterSecs) {
        if (!a.again || stopped(cancel))
            break;
        // (Tests do not wait as long.)
        if (qEnvironmentVariableIsSet("MVPLAYER_MUSICBRAINZ_WAIT_SECS"))
            secs = qEnvironmentVariableIntValue("MVPLAYER_MUSICBRAINZ_WAIT_SECS");
        waitFor(secs * 1000, cancel);
        a = ask(url, cancel);
    }
    if (missing)
        *missing = a.missing;
    if (error && !a.error.isEmpty())
        *error = a.error;
    return a.body;
}

QString question(const TrackInfo &track, const QByteArray &packedPrint)
{
    return QStringList{firstValue(track, "MUSICBRAINZ_TRACKID"), firstValue(track, "ISRC"), track.title,
                       track.artist.isEmpty() ? track.albumArtist : track.artist, QString::number(qRound(track.duration)),
                       QString::fromLatin1(QCryptographicHash::hash(packedPrint, QCryptographicHash::Sha1).toHex().left(12))}
        .join(QLatin1Char('|'));
}

QStringList recordingsOf(const TrackInfo &track, const QByteArray &packedPrint, QStringList *ways, QString *error, QString *acoustidError,
                         const std::atomic<bool> *cancel)
{
    QStringList out;
    const auto found = [&](const QString &way, const QStringList &recordings) {
        for (const QString &id : recordings) {
            if (!out.contains(id))
                out << id;
        }
        if (!recordings.isEmpty())
            *ways << way;
    };
    // B7: as MusicBrainz Picard tags a file.
    static const QRegularExpression mbid(QStringLiteral("^[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}$"));
    const QString id = firstValue(track, "MUSICBRAINZ_TRACKID").toLower();
    if (mbid.match(id).hasMatch())
        found(QStringLiteral("id"), {id});
    // B15: by the file's sound. B16: without it where AcoustID cannot be asked.
    if (AcoustID::enabled() && !packedPrint.isEmpty())
        found(QStringLiteral("acoustid"), AcoustID::recordingsOf(packedPrint, track.duration, acoustidError));
    // B8: an ISRC that MusicBrainz knows.
    static const QRegularExpression isrcForm(QStringLiteral("^[A-Z]{2}[A-Z0-9]{3}[0-9]{7}$"));
    const QString isrc = firstValue(track, "ISRC").toUpper().remove(QLatin1Char('-')).remove(QLatin1Char(' '));
    if (isrcForm.match(isrc).hasMatch()) {
        bool missing = false;
        const QByteArray answer = get(QStringLiteral("isrc/") + isrc, {}, error, &missing, cancel);
        if (!error->isEmpty())
            return {};
        if (!missing)
            found(QStringLiteral("isrc"), audioRecordings(QJsonDocument::fromJson(answer).object().value(QLatin1String("recordings")).toArray(), track.duration, 0));
    }
    // B9: the sure matches of its title and artist, a phrase each.
    const auto phrase = [](QString s) { return s.remove(QLatin1Char('"')).remove(QLatin1Char('\\')).trimmed(); };
    const QString title = phrase(track.title);
    const QString artist = phrase((track.artist.isEmpty() ? track.albumArtist : track.artist).section(QStringLiteral("; "), 0, 0));
    if (!title.isEmpty() && !artist.isEmpty()) {
        QUrlQuery q;
        q.addQueryItem(QStringLiteral("query"), QStringLiteral("recording:\"%1\" AND (artist:\"%2\" OR artistname:\"%2\")").arg(title, artist));
        q.addQueryItem(QStringLiteral("limit"), QStringLiteral("10"));
        const QByteArray answer = get(QStringLiteral("recording"), q, error, nullptr, cancel);
        if (!error->isEmpty())
            return {};
        found(QStringLiteral("title"), audioRecordings(QJsonDocument::fromJson(answer).object().value(QLatin1String("recordings")).toArray(), track.duration, 100));
    }
    return out;
}

QStringList musicVideosOf(const QStringList &recordings, QString *error, const std::atomic<bool> *cancel)
{
    QStringList videos;
    for (const QString &recording : recordings) {
        QUrlQuery q;
        q.addQueryItem(QStringLiteral("inc"), QStringLiteral("recording-rels"));
        bool missing = false;
        const QByteArray detail = get(QStringLiteral("recording/") + recording, q, error, &missing, cancel);
        if (!error->isEmpty())
            return {};
        for (const QJsonValue &v : QJsonDocument::fromJson(detail).object().value(QLatin1String("relations")).toArray()) {
            const QJsonObject rel = v.toObject();
            const QJsonObject other = rel.value(QLatin1String("recording")).toObject();
            const QString id = other.value(QLatin1String("id")).toString();
            // From a video's side the same link leads back to the song.
            if (rel.value(QLatin1String("type")).toString() == QLatin1String("music video") && other.value(QLatin1String("video")).toBool()
                && !id.isEmpty() && !videos.contains(id))
                videos << id;
        }
    }
    QStringList uploads;
    for (const QString &video : std::as_const(videos)) {
        QUrlQuery q;
        q.addQueryItem(QStringLiteral("inc"), QStringLiteral("url-rels"));
        bool missing = false;
        const QByteArray detail = get(QStringLiteral("recording/") + video, q, error, &missing, cancel);
        if (!error->isEmpty())
            return {};
        for (const QJsonValue &v : QJsonDocument::fromJson(detail).object().value(QLatin1String("relations")).toArray()) {
            const QString yt = youtubeId(v.toObject().value(QLatin1String("url")).toObject().value(QLatin1String("resource")).toString());
            if (!yt.isEmpty() && !uploads.contains(yt))
                uploads << yt;
        }
    }
    return uploads;
}

} // namespace MusicBrainz
