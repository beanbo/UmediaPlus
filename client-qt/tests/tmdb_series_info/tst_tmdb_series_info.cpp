#include <QtTest>
#include <QJsonArray>
#include <QJsonObject>

#include "Tmdb.h"

class TestTmdbSeriesInfo : public QObject
{
    Q_OBJECT
private slots:
    void stubDescription_data();
    void stubDescription();
    void trimOverview();
    void spoilerFreeTrailers();
    void trailerDeduplicationAndCap();
};

namespace {

QJsonObject vid(const char *key, const char *name, const char *type,
                const char *lang, bool official, const char *published,
                const char *site = "YouTube")
{
    return QJsonObject{
        {QStringLiteral("site"), QString::fromUtf8(site)},
        {QStringLiteral("key"), QString::fromUtf8(key)},
        {QStringLiteral("name"), QString::fromUtf8(name)},
        {QStringLiteral("type"), QString::fromUtf8(type)},
        {QStringLiteral("iso_639_1"), QString::fromUtf8(lang)},
        {QStringLiteral("official"), official},
        {QStringLiteral("published_at"), QString::fromUtf8(published)},
    };
}

} // namespace

void TestTmdbSeriesInfo::stubDescription_data()
{
    QTest::addColumn<QString>("desc");
    QTest::addColumn<bool>("expected");

    QTest::newRow("empty") << QString() << true;
    QTest::newRow("spaces") << QStringLiteral("   \n\t ") << true;
    QTest::newRow("imdb-chart") << QStringLiteral("Из чарта IMDb. Ориг.: The Sopranos.") << true;
    QTest::newRow("country-genres") << QStringLiteral("США, Япония · драма, приключения, военный, история") << true;
    QTest::newRow("real-ru") << QStringLiteral("Марк возглавляет команду офисных сотрудников, чьи воспоминания разделены между работой и личной жизнью.") << false;
    QTest::newRow("real-en") << QStringLiteral("Mark leads a team of office workers whose memories have been surgically divided.") << false;
    QTest::newRow("real-with-dot") << QStringLiteral("Действие разворачивается в подземном бункере · никто не знает, кто его построил и зачем. Люди живут по строгим правилам.") << false;
}

void TestTmdbSeriesInfo::stubDescription()
{
    QFETCH(QString, desc);
    QFETCH(bool, expected);
    QCOMPARE(Tmdb::isStubDescription(desc), expected);
}

void TestTmdbSeriesInfo::trimOverview()
{
    QCOMPARE(Tmdb::trimSpoilerFreeOverview(QStringLiteral("  Короткое   описание.\n  Без  спойлеров!  ")),
             QStringLiteral("Короткое описание. Без спойлеров!"));

    const QString longText =
        QStringLiteral("Первое предложение описывает завязку сериала в далёком городе, где герои только знакомятся друг с другом. ")
        + QStringLiteral("Второе предложение добавляет атмосферу и главный конфликт без раскрытия финала первого сезона. ")
        + QStringLiteral("Третье предложение уже слишком длинное и подробно расписывает дополнительные линии второстепенных персонажей, что не поместится в четыре строки на экране телевизора и будет выглядеть лишним. ")
        + QStringLiteral("Четвёртое предложение точно должно быть отброшено при аккуратной обрезке по границе предложения.");
    const QString trimmed = Tmdb::trimSpoilerFreeOverview(longText);
    QVERIFY(trimmed.size() <= 340);
    QVERIFY(trimmed.size() >= 100);
    QVERIFY(trimmed.endsWith(QLatin1Char('.')));
    QVERIFY(!trimmed.contains(QStringLiteral("Третье предложение")));
}

void TestTmdbSeriesInfo::spoilerFreeTrailers()
{
    QJsonArray videos;
    // Later-season / finale / recap trailers must be rejected even if RU + Official.
    videos.append(vid("AAAAAAAAAAA", "Сезон 2 — Официальный трейлер", "Trailer", "ru", true, "2024-01-01T00:00:00Z"));
    videos.append(vid("BBBBBBBBBBB", "Season 3 Official Trailer", "Trailer", "en", true, "2025-01-01T00:00:00Z"));
    videos.append(vid("CCCCCCCCCCC", "Final Season Trailer", "Trailer", "en", true, "2025-05-01T00:00:00Z"));
    videos.append(vid("DDDDDDDDDDD", "Финальный сезон трейлер", "Trailer", "ru", true, "2025-06-01T00:00:00Z"));
    videos.append(vid("EEEEEEEEEEE", "Season 1-4 Recap", "Trailer", "en", true, "2024-05-01T00:00:00Z"));
    videos.append(vid("FFFFFFFFFFF", "2-й сезон тизер", "Teaser", "ru", true, "2023-05-01T00:00:00Z"));
    // Non-YouTube, non-trailer, malformed keys must be ignored.
    videos.append(vid("GGGGGGGGGGG", "Official Trailer", "Trailer", "ru", true, "2022-01-01T00:00:00Z", "Vimeo"));
    videos.append(vid("HHHHHHHHHHH", "Official Clip", "Clip", "ru", true, "2022-01-01T00:00:00Z"));
    videos.append(vid("bad_key", "Official Trailer", "Trailer", "ru", true, "2022-01-01T00:00:00Z"));

    // Valid spoiler-free candidates (like Severance: RU official trailer + EN official trailer + EN teaser).
    videos.append(vid("n1KsUBx0Ix8", "Официальный русский трейлер (1 сезон)", "Trailer", "ru", true, "2022-01-18T00:00:00Z"));
    videos.append(vid("xEQP4VVuyrY", "Official Trailer", "Trailer", "en", true, "2022-01-18T12:00:00Z"));
    videos.append(vid("3CZlJ5RMUsc", "Official Teaser", "Teaser", "en", true, "2021-12-16T00:00:00Z"));

    const QVariantList ranked = Tmdb::pickSpoilerFreeTrailers(videos);
    QCOMPARE(ranked.size(), 3);
    QCOMPARE(ranked.at(0).toMap().value(QStringLiteral("key")).toString(), QStringLiteral("n1KsUBx0Ix8"));
    QCOMPARE(ranked.at(0).toMap().value(QStringLiteral("lang")).toString(), QStringLiteral("ru"));
    QCOMPARE(ranked.at(1).toMap().value(QStringLiteral("key")).toString(), QStringLiteral("xEQP4VVuyrY"));
    QCOMPARE(ranked.at(1).toMap().value(QStringLiteral("lang")).toString(), QStringLiteral("en"));
    QCOMPARE(ranked.at(2).toMap().value(QStringLiteral("key")).toString(), QStringLiteral("3CZlJ5RMUsc"));

    const QVariantMap top = Tmdb::pickSpoilerFreeTrailer(videos);
    QCOMPARE(top.value(QStringLiteral("key")).toString(), QStringLiteral("n1KsUBx0Ix8"));
}

void TestTmdbSeriesInfo::trailerDeduplicationAndCap()
{
    QJsonArray videos;
    // Duplicate key with different official flags: keep higher score, single entry.
    videos.append(vid("11111111111", "Trailer", "Trailer", "en", false, "2022-02-01T00:00:00Z"));
    videos.append(vid("11111111111", "Season 1 Official Trailer", "Trailer", "en", true, "2022-01-01T00:00:00Z"));
    videos.append(vid("22222222222", "Official Trailer", "Trailer", "en", true, "2022-01-02T00:00:00Z"));
    videos.append(vid("33333333333", "Official Trailer", "Trailer", "en", true, "2022-01-03T00:00:00Z"));
    videos.append(vid("44444444444", "Official Trailer", "Trailer", "en", true, "2022-01-04T00:00:00Z"));
    videos.append(vid("55555555555", "Official Trailer", "Trailer", "en", true, "2022-01-05T00:00:00Z"));
    videos.append(vid("66666666666", "Official Trailer", "Trailer", "en", true, "2022-01-06T00:00:00Z"));

    const QVariantList ranked = Tmdb::pickSpoilerFreeTrailers(videos, 5);
    QCOMPARE(ranked.size(), 5);
    QCOMPARE(ranked.at(0).toMap().value(QStringLiteral("key")).toString(), QStringLiteral("11111111111"));
    QCOMPARE(ranked.at(1).toMap().value(QStringLiteral("key")).toString(), QStringLiteral("22222222222"));
    QCOMPARE(ranked.at(4).toMap().value(QStringLiteral("key")).toString(), QStringLiteral("55555555555"));
}

QTEST_GUILESS_MAIN(TestTmdbSeriesInfo)
#include "tst_tmdb_series_info.moc"
