#include "core/Matcher.h"

#include <QtTest>

// What an upload's title and channel say about a track (docs/import-rules.html, C).
class MatcherTest : public QObject
{
    Q_OBJECT

    static TrackInfo track(const QString &title, const QString &artist)
    {
        TrackInfo t;
        t.title = title;
        t.artist = artist;
        return t;
    }

    static YtCandidate upload(const QString &title, const QString &channel)
    {
        YtCandidate c;
        c.id = title + channel;
        c.title = title;
        c.channel = channel;
        return c;
    }

private slots:
    // Bugs caught: 0, False positives: 0
    // The track's title counts in an upload's title as whole words, however it
    // is written there; one in a script without spaces counts anywhere.
    void titleAsWholeWords_data()
    {
        QTest::addColumn<QString>("title");
        QTest::addColumn<QString>("upload");
        QTest::addColumn<bool>("there");
        const auto row = [](const char *title, const char *upload, bool there) {
            QTest::addRow("%s in %s", title, upload) << QString::fromUtf8(title) << QString::fromUtf8(upload) << there;
        };
        row("One", "Ann - Someone", false);
        row("One", "Ann - Ones", false);
        row("One", "One!", true);
        row("One", "ONE (Official Video)", true);
        row("One", "Ann「One」MV", true);
        row("One", "東京One", true);
        row("One", "Someone and One", true);
        row("Paper Rain", "Ann - Paper  Rain [MV]", true);
        row("Paper Rain", "Ann - paper-rain", true);
        row("Paper Rain", "Ann - Paper Rainbow", false);
        row("Paper Rain", "Ann - Newspaper Rain", false);
        row("Paper Rain", "Ann - Rain, Paper", false);
        row("雨", "大雨の日", true);
        row("雨の日", "Ann「大雨の日」MV", true);
        row("雨の日", "Ann - 雨", false);
        row("東京One", "新東京One", true);
        row("비", "Ann - 비가 와", true);
        row("ฝน", "Ann - สายฝนพรำ", true);
        // (A title of signs only has no words to find.)
        row("!!!", "Ann - !!!", false);
    }
    void titleAsWholeWords()
    {
        QFETCH(QString, title);
        QFETCH(QString, upload);
        QTEST(Matcher::hasTitle(track(title, QStringLiteral("Ann")), upload), "there");
    }

    // Bugs caught: 0, False positives: 0
    // The score: an upload that names the song is 40 ahead of one that has the
    // title only inside a longer word, which scores as one without it.
    void scoreForTheTitle()
    {
        const TrackInfo one = track(QStringLiteral("One"), QStringLiteral("Ann"));
        const auto score = [&one](const QString &title) {
            QVector<YtCandidate> list{upload(title, QStringLiteral("Somebody"))};
            Matcher::rank(one, list);
            return list.first().score;
        };
        QCOMPARE(score(QStringLiteral("Ann - Someone")), score(QStringLiteral("Ann - Other")));
        QCOMPARE(score(QStringLiteral("Ann - One")), score(QStringLiteral("Ann - Someone")) + 40);
    }

    // Bugs caught: 0, False positives: 0
    // The channel of a "- Topic" upload is one more name of the artist (C2)
    // where the upload is the track's song, not where its title only has the
    // track's inside a longer word.
    void artistByTheTopicChannel_data()
    {
        QTest::addColumn<QString>("topicTitle");
        QTest::addColumn<bool>("known");
        QTest::newRow("the song") << QStringLiteral("One") << true;
        QTest::newRow("another song") << QStringLiteral("Someone") << false;
    }
    void artistByTheTopicChannel()
    {
        QFETCH(QString, topicTitle);
        QVector<YtCandidate> list{upload(topicTitle, QStringLiteral("アン - Topic")), upload(QStringLiteral("One"), QStringLiteral("アン"))};
        Matcher::rank(track(QStringLiteral("One"), QStringLiteral("Ann")), list);
        QCOMPARE(list.first().channel, QStringLiteral("アン"));
        QTEST(list.first().ownChannel, "known");
    }
};

QTEST_GUILESS_MAIN(MatcherTest)
#include "MatcherTest.moc"
