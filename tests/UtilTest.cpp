#include "core/Util.h"

#include <QtTest>

// The small helpers in Util.h that say something to the user.
class UtilTest : public QObject
{
    Q_OBJECT

private slots:
    // Bugs caught: 0, False positives: 0
    // The date in the music-file popup reads the way the desktop's locale
    // writes one: "2/11/25" and "11/2/25" are the same day, so the month is a
    // name, and the order is the locale's.
    void shortDates_data()
    {
        QTest::addColumn<QString>("locale");
        QTest::addColumn<QString>("text");
        QTest::newRow("month first") << "en_US" << "Feb 11, 2025";
        QTest::newRow("day first") << "en_GB" << "11 Feb 2025";
        QTest::newRow("year first") << "ja_JP" << QStringLiteral("2025年2月11日");
        // (Its long format has the day first, its short one the year.)
        QTest::newRow("year first, month by name") << "sv_SE" << "2025 feb. 11";
    }
    void shortDates()
    {
        QFETCH(QString, locale);
        QFETCH(QString, text);
        QCOMPARE(shortDate(QDate(2025, 2, 11), QLocale(locale)), text);
    }

    // Bugs caught: 0, False positives: 0
    // An upload whose date is not known has none on screen.
    void noDate() { QCOMPARE(shortDate(QDate(), QLocale(QStringLiteral("en_US"))), QString()); }
};

QTEST_GUILESS_MAIN(UtilTest)
#include "UtilTest.moc"
