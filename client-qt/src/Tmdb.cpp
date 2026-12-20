#include "GatewayAuth.h"
#include "Tmdb.h"

#include "config.h"   // UMP_TMDB_RELAY_DEFAULT

#include <QNetworkAccessManager>
#include <QNetworkRequest>
#include <QNetworkReply>
#include <QNetworkDiskCache>
#include <QStandardPaths>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QRegularExpression>
#include <QUrl>
#include <QUrlQuery>
#include <QDate>
#include <algorithm>
#include <cstdlib>

namespace {
QString chopSlashes(QString s)
{
    s = s.trimmed();
    while (s.endsWith(QLatin1Char('/'))) s.chop(1);
    return s;
}

// Title key for matching a search hit against the name we asked with: lowercase, ё→е, letters and
// digits only. «Бункер / Укрытие» and «Укрытие» are then compared part by part by the caller.
QString matchKey(const QString &s)
{
    QString out;
    out.reserve(s.size());
    for (QChar c : s.toLower()) {
        if (c == QChar(u'ё')) c = QChar(u'е');
        if (c.isLetterOrNumber()) out.append(c);
    }
    return out;
}
} // namespace

QString Tmdb::relayBase()
{
    // Read once: the value cannot change during a run, and this sits on the per-image path of the
    // direct-mode poster rewrite.
    static const QString base = [] {
        QString r = qEnvironmentVariable("UMP_TMDB_RELAY");
        if (!qEnvironmentVariableIsSet("UMP_TMDB_RELAY"))
            r = QString::fromUtf8(UMP_TMDB_RELAY_DEFAULT);
        r = chopSlashes(r);
        const QString low = r.toLower();
        if (low == QLatin1String("off") || low == QLatin1String("0") || low == QLatin1String("none"))
            return QString();
        return r;
    }();
    return base;
}

QString Tmdb::reachableImageUrl(const QString &url)
{
    if (url.isEmpty())
        return url;
    const QUrl u(url);
    const QString host = u.host().toLower();
    if (host != QLatin1String("image.tmdb.org") && host != QLatin1String("imagetmdb.com"))
        return url;
    // Both hosts share the /t/p/<size>/<file> layout — the mirror is a byte-for-byte proxy of the
    // official one, which is why the gateway's episode map (imagetmdb.com) and this class
    // (image.tmdb.org) can be treated as one source here.
    const QString path = u.path(QUrl::FullyEncoded);
    if (!path.startsWith(QLatin1String("/t/p/")))
        return url;
    const QString relay = relayBase();
    if (!relay.isEmpty())
        return relay + QStringLiteral("/img") + path;
    return QStringLiteral("https://image.tmdb.org") + path;
}

bool Tmdb::isRelayUrl(const QString &url)
{
    const QString relay = relayBase();
    return !relay.isEmpty() && url.startsWith(relay + QLatin1Char('/'), Qt::CaseInsensitive);
}

bool Tmdb::isPlaceholderEpisodeName(const QString &name)
{
    const QString n = name.trimmed();
    if (n.isEmpty())
        return true;
    // «Серия 3» (the client's own placeholder), «Эпизод 3» / «Episode 3» (TMDB's stand-in when a
    // translation is missing — the gateway's overlay treats it as empty too).
    static const QRegularExpression bare(QStringLiteral("^(серия|эпизод|episode)\\s*\\d+$"),
                                         QRegularExpression::CaseInsensitiveOption);
    // umedia's channel title, which is the file name: «Сверхъестественное s09e01 LostFilm».
    static const QRegularExpression sxe(QStringLiteral("(^|[^\\p{L}\\p{N}])s\\d{1,2}\\s*e\\d{1,3}([^\\p{L}\\p{N}]|$)"),
                                        QRegularExpression::CaseInsensitiveOption);
    return bare.match(n).hasMatch() || sxe.match(n).hasMatch();
}

bool Tmdb::isStubDescription(const QString &desc)
{
    const QString s = desc.trimmed();
    if (s.isEmpty())
        return true;
    if (s.startsWith(QStringLiteral("Из чарта IMDb"), Qt::CaseInsensitive))
        return true;
    // Metadata-only stubs like «США, Япония · драма, приключения, военный, история» carry no plot
    // and duplicate the genre/year row directly above.
    const bool hasMiddleDot = s.contains(QStringLiteral(" · "));
    const bool hasSentenceStop = s.contains(QLatin1Char('.'))
        || s.contains(QLatin1Char('!')) || s.contains(QLatin1Char('?'));
    if (hasMiddleDot && !hasSentenceStop)
        return true;
    return false;
}

QString Tmdb::trimSpoilerFreeOverview(const QString &raw)
{
    QString s = raw.simplified();
    if (s.size() <= 340)
        return s;
    static const QRegularExpression stopRe(QStringLiteral(R"([.!?…](?=\s|$))"));
    int bestCut = -1;
    auto it = stopRe.globalMatch(s);
    while (it.hasNext()) {
        const auto m = it.next();
        const int end = m.capturedEnd();
        if (end >= 100 && end <= 340)
            bestCut = end;
        else if (end > 340)
            break;
    }
    if (bestCut > 0)
        return s.left(bestCut).trimmed();
    return s;
}

QVariantList Tmdb::pickSpoilerFreeTrailers(const QJsonArray &videos, int maxCount)
{
    static const QRegularExpression ytIdRe(QStringLiteral("^[A-Za-z0-9_-]{11}$"));
    // Reject Season 2+, final season, series finale, and recap/spoiler videos so a viewer checking
    // out an unwatched show never gets later-season spoilers.
    static const QRegularExpression spoilerRe(
        QStringLiteral(R"((?:^|[^\p{L}\p{N}])(?:(?:season|сезон|s)\s*0?(?:[2-9]|[1-9]\d)|(?:[2-9]|[1-9]\d)\s*(?:-?й\s*)?(?:сезон|season)|final\s+season|series\s+finale|финальн\w*\s+сезон|финал\w*\s+сериал|recap|previously\s+on|пересказ|разбор|спойлер|spoiler|ending\s+explained)(?:$|[^\p{L}\p{N}]))"),
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);
    static const QRegularExpression season1Re(
        QStringLiteral(R"((?:^|[^\p{L}\p{N}])(?:(?:season|сезон|s)\s*0?1|1\s*(?:-?й\s*)?(?:сезон|season)|first\s+season)(?:$|[^\p{L}\p{N}]))"),
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);
    static const QRegularExpression fullSeriesRe(
        QStringLiteral(R"((?:full\s+series|весь\s+сериал|fan\s*made|фан[\s-]*трейлер))"),
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);
    static const QRegularExpression promoRe(
        QStringLiteral(R"((?:^|[^\p{L}\p{N}])(?:clip|sneak\s+peek|promo|фрагмент|отрывок)(?:$|[^\p{L}\p{N}]))"),
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);

    struct Candidate {
        int score = 0;
        QString published;
        QString key;
        QString title;
        QString lang;
    };
    QHash<QString, Candidate> byKey;

    for (const QJsonValue &val : videos) {
        const QJsonObject v = val.toObject();
        if (v.value(QStringLiteral("site")).toString().compare(QStringLiteral("YouTube"), Qt::CaseInsensitive) != 0)
            continue;
        const QString type = v.value(QStringLiteral("type")).toString();
        const bool isTrailer = type.compare(QStringLiteral("Trailer"), Qt::CaseInsensitive) == 0;
        const bool isTeaser = type.compare(QStringLiteral("Teaser"), Qt::CaseInsensitive) == 0;
        if (!isTrailer && !isTeaser)
            continue;
        const QString key = v.value(QStringLiteral("key")).toString().trimmed();
        if (!ytIdRe.match(key).hasMatch())
            continue;
        const QString name = v.value(QStringLiteral("name")).toString().trimmed();
        if (spoilerRe.match(name).hasMatch())
            continue;

        const QString lang = v.value(QStringLiteral("iso_639_1")).toString().toLower();
        int score = isTrailer ? 100 : 50;
        if (lang == QLatin1String("ru")) score += 40;
        else if (lang == QLatin1String("en")) score += 20;
        if (v.value(QStringLiteral("official")).toBool()) score += 15;
        if (season1Re.match(name).hasMatch()) score += 10;
        if (fullSeriesRe.match(name).hasMatch()) score -= 25;
        if (promoRe.match(name).hasMatch()) score -= 30;

        const QString pub = v.value(QStringLiteral("published_at")).toString();
        auto it = byKey.find(key);
        if (it == byKey.end()
            || score > it->score
            || (score == it->score && !pub.isEmpty() && (it->published.isEmpty() || pub < it->published))) {
            byKey.insert(key, Candidate{score, pub, key, name, lang});
        }
    }

    QList<Candidate> ranked = byKey.values();
    std::sort(ranked.begin(), ranked.end(), [](const Candidate &a, const Candidate &b) {
        if (a.score != b.score)
            return a.score > b.score;
        if (!a.published.isEmpty() && !b.published.isEmpty() && a.published != b.published)
            return a.published < b.published;
        if (a.published.isEmpty() != b.published.isEmpty())
            return !a.published.isEmpty();
        return a.key < b.key;
    });

    QVariantList out;
    const int limit = maxCount > 0 ? std::min<int>(maxCount, ranked.size()) : ranked.size();
    out.reserve(limit);
    for (int i = 0; i < limit; ++i) {
        const Candidate &c = ranked.at(i);
        out.append(QVariantMap{
            {QStringLiteral("key"), c.key},
            {QStringLiteral("title"), c.title},
            {QStringLiteral("lang"), c.lang},
        });
    }
    return out;
}

QVariantMap Tmdb::pickSpoilerFreeTrailer(const QJsonArray &videos)
{
    const QVariantList ranked = pickSpoilerFreeTrailers(videos, 1);
    return ranked.isEmpty() ? QVariantMap() : ranked.first().toMap();
}

Tmdb::Tmdb(QObject *parent)
    : QObject(parent), m_nam(new QNetworkAccessManager(this))
{
    // Persist the TMDB JSON lookups (id resolutions, season/still lists) on disk so cold starts don't
    // re-hit the API — UMP_CACHE_DIR points this at the second disk. The images themselves are cached
    // by the QML engine's NAM (see client-qt/main.cpp). Together: everything from TMDB is cached.
    auto *cache = new QNetworkDiskCache(this);
    QString cdir = qEnvironmentVariable("UMP_CACHE_DIR");
    if (cdir.isEmpty()) cdir = QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
    cache->setCacheDirectory(cdir + QStringLiteral("/tmdb-api"));
    cache->setMaximumCacheSize(256LL * 1024 * 1024);
    m_nam->setCache(cache);

    m_key = qEnvironmentVariable("UMP_TMDB_KEY");
    const QString relay = relayBase();
    // An explicit base always wins (a deliberate override); otherwise the relay; otherwise official.
    m_api = chopSlashes(qEnvironmentVariable("UMP_TMDB_BASE"));
    if (m_api.isEmpty())
        m_api = relay.isEmpty() ? QStringLiteral("https://api.themoviedb.org/3") : relay + QStringLiteral("/tmdb/3");
    m_img = chopSlashes(qEnvironmentVariable("UMP_TMDB_IMG"));
    if (m_img.isEmpty())
        m_img = relay.isEmpty() ? QStringLiteral("https://image.tmdb.org/t/p") : relay + QStringLiteral("/img/t/p");
    m_viaRelay = !relay.isEmpty() && m_api.startsWith(relay);
    m_sendKey = !m_viaRelay && !m_key.isEmpty();
    // NB: TMDB is reached DIRECTLY (Qt's default system proxy = direct here). It must
    // NOT be forced through the OpenVPN proxy — that proxy 500s the TMDB CONNECT. The
    // only thing that blocks TMDB on this machine is AdGuard's DNS filter resolving
    // api.themoviedb.org / image.tmdb.org to 127.0.0.1; allow-list them in AdGuard.
    // The relay sidesteps all of that: it is a plain-HTTP host on the home VPS.
}

bool Tmdb::enabled() const
{
    return !m_key.isEmpty() || m_viaRelay ||
        (!umpGatewayBase().isEmpty() && umpSetting("publicTmdb",false).toBool());
}

QString Tmdb::apiUrl(const QString &path, const QList<QPair<QString, QString>> &params) const
{
    QStringList parts;
    if (m_sendKey)
        parts << QStringLiteral("api_key=") + m_key;
    for (const auto &p : params)
        parts << p.first + QLatin1Char('=') + QString::fromLatin1(QUrl::toPercentEncoding(p.second));
    const QString api = (!umpGatewayBase().isEmpty() && umpSetting("publicTmdb",false).toBool())
        ? umpGatewayBase() + "/api/public/tmdb" : m_api;
    return parts.isEmpty() ? api + path : api + path + QLatin1Char('?') + parts.join(QLatin1Char('&'));
}

void Tmdb::getJson(const QString &url, std::function<void(const QJsonObject &, bool ok)> cb,
                   QNetworkRequest::Priority priority)
{
    QNetworkRequest req((QUrl(url)));
    if (!umpGatewayBase().isEmpty() && url.startsWith(umpGatewayBase() + "/api/public/tmdb/")) applyGatewayAuth(req);
    req.setRawHeader("Accept", "application/json");
    // Qt's HTTP connection keeps per-priority queues: a person search the user is waiting on must
    // not sit behind a screenful of cover backfills to the same host (L7).
    req.setPriority(priority);
    req.setAttribute(QNetworkRequest::Http2AllowedAttribute, false);
    req.setAttribute(QNetworkRequest::CacheLoadControlAttribute, QNetworkRequest::PreferCache);
    // Bounded: a relay or TMDB that accepts the connection and then says nothing must not leave a
    // stills request (and every caller queued behind it) waiting for the platform's default timeout.
    req.setTransferTimeout(15000);
    QNetworkReply *reply = m_nam->get(req);
    QObject::connect(reply, &QNetworkReply::finished, this, [reply, cb]() {
        const QJsonDocument doc = QJsonDocument::fromJson(reply->readAll());
        const QJsonObject obj = doc.object();
        const bool notFound = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() == 404
            && obj.value(QStringLiteral("status_code")).toInt() == 34;
        // A proxy's empty or HTML 404 must not be cached as a definitive TMDB answer.
        const bool ok = doc.isObject() && (reply->error() == QNetworkReply::NoError || notFound);
        reply->deleteLater();
        cb(ok ? obj : QJsonObject(), ok);
    });
}

// Pull poster_path out of a /search (results[]) or /find (tv_results[]/movie_results[]) body.
static QString posterPathFrom(const QJsonObject &o, bool isTv)
{
    auto first = [&](const char *key) -> QJsonObject {
        const QJsonArray a = o.value(QLatin1String(key)).toArray();
        return a.isEmpty() ? QJsonObject() : a.first().toObject();
    };
    QJsonObject hit;
    if (o.contains(QStringLiteral("results")))
        hit = first("results");
    else {
        hit = first(isTv ? "tv_results" : "movie_results");
        if (hit.isEmpty()) hit = first(isTv ? "movie_results" : "tv_results");
    }
    return hit.value(QStringLiteral("poster_path")).toString();
}

void Tmdb::fetchPoster(const QString &key, const QString &title, int year,
                       const QString &imdbId, bool isTv)
{
    if (!enabled())
        return;
    if (m_posterCache.contains(key)) {
        // Known: hand it out. In flight or known-empty (both stored as ""): say nothing — every
        // listener ignores an empty url anyway, and the old synchronous "" was a broadcast to every
        // cover on screen for nothing (L11). The in-flight request answers them all when it lands.
        const QString known = m_posterCache.value(key);
        if (!known.isEmpty())
            emit posterReady(key, known);
        return;
    }
    if (title.isEmpty() && imdbId.isEmpty())
        return;
    // Mark in-flight (empty) so rapid re-binds don't fire duplicate requests.
    m_posterCache.insert(key, QString());

    QString url;
    if (!imdbId.isEmpty()) {
        url = apiUrl(QStringLiteral("/find/") + QString::fromLatin1(QUrl::toPercentEncoding(imdbId)),
                     {{QStringLiteral("external_source"), QStringLiteral("imdb_id")},
                      {QStringLiteral("language"), QStringLiteral("ru-RU")}});
    } else {
        QList<QPair<QString, QString>> q{{QStringLiteral("query"), title},
                                         {QStringLiteral("language"), QStringLiteral("ru-RU")}};
        if (year > 0)
            q.append({isTv ? QStringLiteral("first_air_date_year") : QStringLiteral("primary_release_year"),
                      QString::number(year)});
        url = apiUrl(QStringLiteral("/search/") + (isTv ? QStringLiteral("tv") : QStringLiteral("movie")), q);
    }
    getJson(url, [this, key, isTv](const QJsonObject &o, bool ok) {
        if (!ok) {
            // The request never landed (TMDB unreachable without the VPN, a timeout, a rate-limit).
            // Drop the in-flight marker instead of caching the failure: keeping it would make
            // fetchPoster() return the empty "no poster" value forever, so one bad moment blanked
            // that cover for the whole session and only an app restart brought it back.
            m_posterCache.remove(key);
            emit posterReady(key, QString());        // caller falls back to its gradient for now
            return;
        }
        const QString p = posterPathFrom(o, isTv);
        const QString full = p.isEmpty() ? QString() : (m_img + QStringLiteral("/w500") + p);
        m_posterCache.insert(key, full);             // a real answer (even "none") is worth remembering
        emit posterReady(key, full);
    }, QNetworkRequest::LowPriority);
}

void Tmdb::resolveTvId(const QString &title, int year, const QString &imdbId,
                       std::function<void(int id, bool ok)> cb)
{
    const QString idKey = !imdbId.isEmpty() ? (QStringLiteral("imdb:") + imdbId)
                                            : (QStringLiteral("q:") + title + QLatin1Char('|') + QString::number(year));
    if (m_idCache.contains(idKey)) { cb(m_idCache.value(idKey), true); return; }

    // Only a real answer is cached; a failed request reports ok=false to THIS caller and leaves the
    // cache empty, so the next caller retries rather than inheriting a transient "not on TMDB".
    auto store = [this, idKey, cb](int id, bool ok) { if (ok) m_idCache.insert(idKey, id); cb(id, ok); };

    if (!imdbId.isEmpty()) {
        // The tconst is exact — the gateway returns it for umedia refs it could match, and
        // ProgressStore keeps it with the history — so it always beats a title search.
        const QString url = apiUrl(QStringLiteral("/find/") + QString::fromLatin1(QUrl::toPercentEncoding(imdbId)),
                                   {{QStringLiteral("external_source"), QStringLiteral("imdb_id")}});
        getJson(url, [store](const QJsonObject &o, bool ok) {
            const QJsonArray tv = o.value(QStringLiteral("tv_results")).toArray();
            store(tv.isEmpty() ? 0 : tv.first().toObject().value(QStringLiteral("id")).toInt(), ok);
        });
        return;
    }
    if (title.trimmed().isEmpty()) { cb(0, true); return; }   // nothing to ask with — a settled "no"
    // umedia names a show «Бункер / Укрытие» (both Russian release titles); TMDB knows it as one of
    // them. Ask with the full name first (TMDB's alternative titles often catch it), then with each
    // part on its own.
    QStringList names{title.trimmed()};
    for (const QString &part : title.split(QLatin1Char('/'), Qt::SkipEmptyParts)) {
        const QString p = part.trimmed();
        if (!p.isEmpty() && !names.contains(p)) names << p;
    }
    searchTvId(names, 0, names, year, store);
}

void Tmdb::searchTvId(const QStringList &queries, int idx, const QStringList &names, int year,
                      std::function<void(int id, bool ok)> cb)
{
    if (idx >= queries.size()) { cb(0, true); return; }   // every query answered, none matched
    // No first_air_date_year filter: umedia's year is routinely one off TMDB's first-air year, and the
    // filter turns that into zero results. The year is used for ranking below instead.
    const QString url = apiUrl(QStringLiteral("/search/tv"), {{QStringLiteral("query"), queries.at(idx)},
                                                              {QStringLiteral("language"), QStringLiteral("ru-RU")}});
    getJson(url, [this, queries, idx, names, year, cb](const QJsonObject &o, bool ok) {
        if (!ok) { cb(0, false); return; }
        QSet<QString> keys;
        for (const QString &n : names) keys.insert(matchKey(n));
        // Best hit: an exact name match (Russian or original) outranks a year match, which outranks
        // TMDB's own popularity order. «Похищенная» 2025 has three 2025 namesakes on TMDB — only
        // the exact-name one is the show (verified 23.09.2026: 229213 «Похищенная невеста» is first).
        int bestId = 0, bestScore = -1;
        const QJsonArray results = o.value(QStringLiteral("results")).toArray();
        for (const QJsonValue &v : results) {
            const QJsonObject r = v.toObject();
            int score = 0;
            if (keys.contains(matchKey(r.value(QStringLiteral("name")).toString()))
                || keys.contains(matchKey(r.value(QStringLiteral("original_name")).toString())))
                score += 2;
            const int ry = r.value(QStringLiteral("first_air_date")).toString().left(4).toInt();
            if (year > 0 && ry > 0) {
                if (std::abs(ry - year) <= 1) score += 1;
                else score -= 3;   // a namesake from another decade is a different show
            }
            if (score > bestScore) { bestScore = score; bestId = r.value(QStringLiteral("id")).toInt(); }
        }
        // Accept an exact name or an agreeing year; with no year of our own to disagree with, TMDB's
        // top hit. A hit that only contradicts us is not taken — the next query may do better.
        if (bestId > 0 && (bestScore >= 1 || (year <= 0 && bestScore >= 0))) { cb(bestId, true); return; }
        searchTvId(queries, idx + 1, names, year, cb);
    });
}

void Tmdb::fetchSeasonStills(const QString &titleId, const QString &title, int year,
                             const QString &imdbId, int season)
{
    if (!enabled())
        return;
    // Scope the cache key by imdbId (identity), not just the opaque titleId, so two shows can never
    // share a stills slot. Every emit echoes imdbId so the consumer can reject a cross-title delivery.
    const QString cacheKey = imdbId + QLatin1Char('|') + titleId + QLatin1Char('|') + QString::number(season);
    if (m_stillsCache.contains(cacheKey)) {
        // Delivered on the next turn of the event loop, never from inside this call: callers ask
        // while BUILDING the list the answer patches (HomeScreen.buildContinue, a binding), and a
        // synchronous emit patched the old list, which the caller then overwrote with the new one —
        // the cached frames and names were lost on every rebuild.
        const QVariantMap c = m_stillsCache.value(cacheKey);
        QMetaObject::invokeMethod(this, [this, titleId, imdbId, season, c] {
            emit seasonStillsReady(titleId, imdbId, season, c.value(QStringLiteral("stills")).toMap(),
                                   c.value(QStringLiteral("names")).toMap());
        }, Qt::QueuedConnection);
        return;
    }
    // A request for this exact key is already running: queue this caller so it ALSO gets the delivery
    // (Component.onCompleted + onTidChanged, or fast A->B->A nav, all resolve to the same S1 key).
    if (m_stillsWaiters.contains(cacheKey)) {
        m_stillsWaiters[cacheKey].append({ titleId, imdbId, season });
        return;
    }
    m_stillsWaiters.insert(cacheKey, { { titleId, imdbId, season } });
    // Deliver to every queued caller. Cached only when the answer is real (`ok`): a failed lookup must
    // leave the slot empty so re-opening the title retries, instead of pinning this season to
    // still-less for the session (its episodes then fall back to the show poster).
    auto settle = [this, cacheKey](const QVariantMap &stills, const QVariantMap &names, bool ok) {
        if (ok) m_stillsCache.insert(cacheKey, QVariantMap{{QStringLiteral("stills"), stills},
                                                           {QStringLiteral("names"), names}});
        const auto reqs = m_stillsWaiters.take(cacheKey);
        for (const StillsReq &r : reqs) emit seasonStillsReady(r.titleId, r.imdbId, r.season, stills, names);
    };
    resolveTvId(title, year, imdbId, [this, season, settle](int tvId, bool ok) {
        if (tvId <= 0) { settle(QVariantMap(), QVariantMap(), ok); return; }
        // language=ru-RU: the same request that carries the stills also carries the Russian episode
        // names, which is what turns «Сверхъестественное s09e01 LostFilm» into «Я думаю, я смогу».
        const QString path = QStringLiteral("/tv/") + QString::number(tvId) + QStringLiteral("/season/")
            + QString::number(season);
        getJson(apiUrl(path, {{QStringLiteral("language"), QStringLiteral("ru-RU")}}),
                [this, path, settle](const QJsonObject &o, bool ok) {
            QVariantMap stills, names;
            QSet<QString> episodeNumbers;
            const auto episodes = o.value(QStringLiteral("episodes"));
            for (const QJsonValue &v : episodes.toArray()) {
                const QJsonObject e = v.toObject();
                const int n = e.value(QStringLiteral("episode_number")).toInt(-1);
                if (n < 0) continue;
                const QString number = QString::number(n);
                episodeNumbers.insert(number);
                const QString sp = e.value(QStringLiteral("still_path")).toString();
                if (!sp.isEmpty())
                    stills.insert(number, m_img + QStringLiteral("/w300") + sp);
                const QString nm = e.value(QStringLiteral("name")).toString().trimmed();
                if (!isPlaceholderEpisodeName(nm))
                    names.insert(number, nm);
            }
            if (episodeNumbers.size() == names.size()) {
                settle(stills, names, ok && (episodes.isArray() || o.value(QStringLiteral("status_code")).toInt() == 34));
                return;
            }
            getJson(apiUrl(path, {{QStringLiteral("language"), QStringLiteral("en-US")}}),
                    [settle, stills, names, episodeNumbers](const QJsonObject &fallback, bool fallbackOk) mutable {
                const auto episodes = fallback.value(QStringLiteral("episodes"));
                for (const QJsonValue &v : episodes.toArray()) {
                    const QJsonObject e = v.toObject();
                    const QString number = QString::number(e.value(QStringLiteral("episode_number")).toInt(-1));
                    if (!episodeNumbers.contains(number) || names.contains(number)) continue;
                    const QString name = e.value(QStringLiteral("name")).toString().trimmed();
                    if (!isPlaceholderEpisodeName(name)) names.insert(number, name);
                }
                settle(stills, names, fallbackOk && (episodes.isArray() || fallback.value(QStringLiteral("status_code")).toInt() == 34));
            });
        });
    });
}

// #3: latest-season info + a landscape (16:9) backdrop for the Home "new season" hero.
void Tmdb::fetchLatestSeason(const QString &key, const QString &title, int year, const QString &imdbId)
{
    if (!enabled()) return;
    if (m_latestSeasonCache.contains(key)) { emit latestSeasonReady(key, m_latestSeasonCache.value(key)); return; }
    resolveTvId(title, year, imdbId, [this, key](int tvId, bool ok) {
        if (tvId <= 0) {
            const QVariantMap none;
            if (ok) m_latestSeasonCache.insert(key, none);   // !ok → retry on the next Home build
            emit latestSeasonReady(key, none);
            return;
        }
        getJson(apiUrl(QStringLiteral("/tv/") + QString::number(tvId)),
                [this, key, tvId](const QJsonObject &o, bool ok) {
            if (!ok) { emit latestSeasonReady(key, QVariantMap()); return; }   // uncached: retry later
            int bestNum = -1; QString bestDate;
            for (const QJsonValue &v : o.value(QStringLiteral("seasons")).toArray()) {
                const QJsonObject s = v.toObject();
                const int n = s.value(QStringLiteral("season_number")).toInt(-1);   // skip specials (0)
                const QString d = s.value(QStringLiteral("air_date")).toString();
                if (n > 0 && !d.isEmpty() && n > bestNum) { bestNum = n; bestDate = d; }
            }
            QVariantMap info;
            info.insert(QStringLiteral("seasonNumber"), bestNum);
            info.insert(QStringLiteral("airDate"), bestDate);
            bool isRecent = false;
            if (!bestDate.isEmpty()) {
                const QDate d = QDate::fromString(bestDate, QStringLiteral("yyyy-MM-dd"));
                if (d.isValid()) { const qint64 days = d.daysTo(QDate::currentDate()); isRecent = (days >= -31 && days <= 31); }
            }
            info.insert(QStringLiteral("isRecent"), isRecent);
            // Landscape backdrop only (never a portrait poster for the wide hero); "" → caller keeps poster.
            getJson(apiUrl(QStringLiteral("/tv/") + QString::number(tvId) + QStringLiteral("/images")),
                    [this, key, info](const QJsonObject &img, bool ok) mutable {
                QString land;
                for (const QJsonValue &v : img.value(QStringLiteral("backdrops")).toArray()) {
                    const QJsonObject b = v.toObject();
                    if (b.value(QStringLiteral("aspect_ratio")).toDouble() >= 1.5) {
                        land = m_img + QStringLiteral("/w780") + b.value(QStringLiteral("file_path")).toString();
                        break;
                    }
                }
                info.insert(QStringLiteral("landscapeUrl"), land);
                if (ok) m_latestSeasonCache.insert(key, info);   // !ok → the hero keeps its poster, and retries
                emit latestSeasonReady(key, info);
            });
        });
    });
}

void Tmdb::fetchSeriesInfo(const QString &key, const QString &title, int year, const QString &imdbId)
{
    if (!enabled() || key.isEmpty())
        return;
    const QString cacheKey = !imdbId.isEmpty()
        ? (QStringLiteral("imdb:") + imdbId)
        : (QStringLiteral("q:") + title.trimmed().toLower() + QLatin1Char('|') + QString::number(year));
    if (m_seriesInfoCache.contains(cacheKey)) {
        const QVariantMap cached = m_seriesInfoCache.value(cacheKey);
        QMetaObject::invokeMethod(this, [this, key, cached] {
            emit seriesInfoReady(key, cached);
        }, Qt::QueuedConnection);
        return;
    }
    if (m_seriesInfoWaiters.contains(cacheKey)) {
        if (!m_seriesInfoWaiters[cacheKey].contains(key))
            m_seriesInfoWaiters[cacheKey].append(key);
        return;
    }
    m_seriesInfoWaiters.insert(cacheKey, {key});

    auto settle = [this, cacheKey](const QVariantMap &info, bool ok) {
        if (ok) m_seriesInfoCache.insert(cacheKey, info);
        const QStringList waiters = m_seriesInfoWaiters.take(cacheKey);
        for (const QString &wk : waiters)
            emit seriesInfoReady(wk, info);
    };

    resolveTvId(title, year, imdbId, [this, settle](int tvId, bool ok) {
        if (tvId <= 0) {
            settle(QVariantMap(), ok);
            return;
        }
        const QString basePath = QStringLiteral("/tv/") + QString::number(tvId);
        getJson(apiUrl(basePath, {{QStringLiteral("language"), QStringLiteral("ru-RU")},
                                  {QStringLiteral("append_to_response"), QStringLiteral("videos")},
                                  {QStringLiteral("include_video_language"), QStringLiteral("ru,en,null")}}),
                [this, basePath, settle](const QJsonObject &o, bool ok) {
            if (!ok) {
                settle(QVariantMap(), false);
                return;
            }
            const QString overviewRu = trimSpoilerFreeOverview(o.value(QStringLiteral("overview")).toString());
            const QJsonArray tvVideos = o.value(QStringLiteral("videos")).toObject().value(QStringLiteral("results")).toArray();
            const QVariantList tvTrailers = pickSpoilerFreeTrailers(tvVideos);

            auto finishWithTrailers = [this, basePath, settle, tvVideos, tvTrailers](const QString &overview, bool ovOk) {
                auto emitFinal = [settle](const QString &ov, const QVariantList &trList, bool allOk) {
                    QVariantMap info;
                    if (!ov.isEmpty()) info.insert(QStringLiteral("overview"), ov);
                    if (!trList.isEmpty()) {
                        const QVariantMap first = trList.first().toMap();
                        info.insert(QStringLiteral("trailerKey"), first.value(QStringLiteral("key")).toString());
                        info.insert(QStringLiteral("trailerTitle"), first.value(QStringLiteral("title")).toString());
                        info.insert(QStringLiteral("trailerLang"), first.value(QStringLiteral("lang")).toString());
                        info.insert(QStringLiteral("trailers"), trList);
                    }
                    settle(info, allOk);
                };
                if (tvTrailers.size() >= 2) {
                    emitFinal(overview, tvTrailers, ovOk);
                    return;
                }
                // Some series put their introductory trailer only under Season 1, or have only one
                // show-level entry that may be removed on YouTube — pull Season 1 videos as backup too.
                getJson(apiUrl(basePath + QStringLiteral("/season/1/videos"),
                               {{QStringLiteral("include_video_language"), QStringLiteral("ru,en,null")}}),
                        [emitFinal, overview, ovOk, tvVideos, tvTrailers](const QJsonObject &s1v, bool s1Ok) {
                    if (!s1Ok) {
                        emitFinal(overview, tvTrailers, false);
                        return;
                    }
                    QJsonArray merged = tvVideos;
                    const QJsonArray s1Arr = s1v.value(QStringLiteral("results")).toArray();
                    for (const QJsonValue &v : s1Arr)
                        merged.append(v);
                    emitFinal(overview, pickSpoilerFreeTrailers(merged), ovOk);
                }, QNetworkRequest::HighPriority);
            };

            if (!overviewRu.isEmpty()) {
                finishWithTrailers(overviewRu, true);
                return;
            }
            getJson(apiUrl(basePath, {{QStringLiteral("language"), QStringLiteral("en-US")}}),
                    [finishWithTrailers](const QJsonObject &en, bool enOk) {
                const QString overviewEn = enOk
                    ? trimSpoilerFreeOverview(en.value(QStringLiteral("overview")).toString())
                    : QString();
                finishWithTrailers(overviewEn, enOk);
            }, QNetworkRequest::HighPriority);
        }, QNetworkRequest::HighPriority);
    });
}

// #9: person (actor/director) search — top matches by popularity.
void Tmdb::searchPerson(const QString &key, const QString &query)
{
    if (!enabled()) return;
    // Case- and padding-insensitive: the chip «Брат» and the keyboard's «брат» are one search.
    const QString ck = key.trimmed().toLower();
    if (m_personsCache.contains(ck)) {
        const QVariantList cached = m_personsCache.value(ck);
        QMetaObject::invokeMethod(this, [this, key, cached] { emit personsReady(key, cached); },
                                  Qt::QueuedConnection);
        return;
    }
    const QString url = apiUrl(QStringLiteral("/search/person"), {{QStringLiteral("query"), query}});
    getJson(url, [this, key, ck](const QJsonObject &o, bool ok) {
        if (!ok) { emit personsReady(key, QVariantList()); return; }   // uncached: the next search retries
        QVariantList persons;
        for (const QJsonValue &v : o.value(QStringLiteral("results")).toArray()) {
            const QJsonObject p = v.toObject();
            QVariantMap m;
            m.insert(QStringLiteral("id"), p.value(QStringLiteral("id")).toInt());
            m.insert(QStringLiteral("name"), p.value(QStringLiteral("name")).toString());
            const QString dept = p.value(QStringLiteral("known_for_department")).toString();
            m.insert(QStringLiteral("role"), dept == QLatin1String("Directing") ? QStringLiteral("Режиссёр")
                                           : dept == QLatin1String("Writing")   ? QStringLiteral("Сценарист")
                                           : dept == QLatin1String("Sound")     ? QStringLiteral("Композитор")
                                           : QStringLiteral("Актёр"));
            const QString pp = p.value(QStringLiteral("profile_path")).toString();
            m.insert(QStringLiteral("profile"), pp.isEmpty() ? QString() : (m_img + QStringLiteral("/w185") + pp));
            m.insert(QStringLiteral("popularity"), p.value(QStringLiteral("popularity")).toDouble());
            persons.append(m);
            if (persons.size() >= 10) break;                 // TMDB already returns these popularity-sorted
        }
        m_personsCache.insert(ck, persons);
        emit personsReady(key, persons);
    }, QNetworkRequest::HighPriority);
}

// #9: a person's filmography as Poster-shaped credit cards (dedup by media+id, popularity-sorted, capped).
void Tmdb::fetchPersonCredits(const QString &key, int personId)
{
    if (!enabled()) return;
    if (m_creditsCache.contains(personId)) {
        const QVariantList cached = m_creditsCache.value(personId);
        QMetaObject::invokeMethod(this, [this, key, cached] { emit personCreditsReady(key, cached, true); },
                                  Qt::QueuedConnection);
        return;
    }
    const QString url = apiUrl(QStringLiteral("/person/") + QString::number(personId) + QStringLiteral("/combined_credits"),
                               {{QStringLiteral("language"), QStringLiteral("ru-RU")}});
    getJson(url, [this, key, personId](const QJsonObject &o, bool ok) {
        // Uncached, and said so: the overlay shows «не удалось загрузить роли» instead of an empty
        // filmography, and reopening the person retries.
        if (!ok) { emit personCreditsReady(key, QVariantList(), false); return; }
        QHash<QString, QVariantMap> byId;                    // "tv_<id>"/"movie_<id>" -> card (dedup)
        auto add = [&](const QJsonArray &arr) {
            for (const QJsonValue &v : arr) {
                const QJsonObject c = v.toObject();
                const QString mt = c.value(QStringLiteral("media_type")).toString();
                if (mt != QLatin1String("tv") && mt != QLatin1String("movie")) continue;
                const bool isTv = (mt == QLatin1String("tv"));
                const int tmdbId = c.value(QStringLiteral("id")).toInt();
                const QString ck = mt + QLatin1Char('_') + QString::number(tmdbId);
                if (byId.contains(ck)) continue;
                const QString title = isTv ? c.value(QStringLiteral("name")).toString()
                                           : c.value(QStringLiteral("title")).toString();
                if (title.isEmpty()) continue;
                const QString date = isTv ? c.value(QStringLiteral("first_air_date")).toString()
                                          : c.value(QStringLiteral("release_date")).toString();
                const QString pp = c.value(QStringLiteral("poster_path")).toString();
                QVariantMap m;
                m.insert(QStringLiteral("id"), QStringLiteral("tmdb_") + ck);
                m.insert(QStringLiteral("title"), title);
                m.insert(QStringLiteral("type"), isTv ? QStringLiteral("series") : QStringLiteral("movie"));
                m.insert(QStringLiteral("year"), date.left(4).toInt());
                m.insert(QStringLiteral("imdb"), c.value(QStringLiteral("vote_average")).toDouble());
                m.insert(QStringLiteral("poster"), pp.isEmpty() ? QString() : (m_img + QStringLiteral("/w500") + pp));
                m.insert(QStringLiteral("available"), false);   // discovery until resolved to a playable source
                m.insert(QStringLiteral("imdbId"), QString());
                m.insert(QStringLiteral("_pop"), c.value(QStringLiteral("popularity")).toDouble());
                byId.insert(ck, m);
            }
        };
        add(o.value(QStringLiteral("cast")).toArray());
        add(o.value(QStringLiteral("crew")).toArray());
        QVariantList credits;
        for (const QVariantMap &m : byId) credits.append(m);
        std::sort(credits.begin(), credits.end(), [](const QVariant &a, const QVariant &b) {
            return a.toMap().value(QStringLiteral("_pop")).toDouble() > b.toMap().value(QStringLiteral("_pop")).toDouble();
        });
        if (credits.size() > 30) credits = credits.mid(0, 30);
        m_creditsCache.insert(personId, credits);
        emit personCreditsReady(key, credits, true);
    }, QNetworkRequest::HighPriority);
}

// Movie parts have TMDB ids, whereas playback and progress use a catalog id or imdb_tt….
// Never bind a search result by popularity alone: history and voice can carry a bare source URL.
void Tmdb::fetchMovieCollection(const QString &key, const QString &title, int year, const QString &imdbId)
{
    if (!enabled()) return;
    static const QRegularExpression tconst(QStringLiteral("^tt[0-9]{7,10}$"));
    const QString tc = tconst.match(imdbId).hasMatch() ? imdbId : QString();
    const QString name = matchKey(title);
    if (tc.isEmpty() && (name.isEmpty() || year <= 0)) return;
    const QString identity = tc.isEmpty() ? name + "|" + QString::number(year) : tc;
    if (m_movieIds.contains(identity)) {
        loadMovieCollection(key, m_movieIds.value(identity), tc);
        return;
    }
    const QString url = tc.isEmpty()
        ? apiUrl("/search/movie", {{"query", title}, {"year", QString::number(year)}, {"language", "ru-RU"}})
        : apiUrl("/find/" + tc, {{"external_source", "imdb_id"}, {"language", "ru-RU"}});
    getJson(url, [this, key, tc, identity, name, year](const QJsonObject &obj, bool ok) {
        QSet<int> hits;
        for (const auto &v : obj.value(tc.isEmpty() ? "results" : "movie_results").toArray()) {
            const auto part = v.toObject();
            if (tc.isEmpty() && (part.value("release_date").toString().left(4).toInt() != year
                || (matchKey(part.value("title").toString()) != name
                    && matchKey(part.value("original_title").toString()) != name))) continue;
            const int id = part.value("id").toInt();
            if (id > 0) hits.insert(id);
        }
        if (!ok || hits.size() != 1) { emit movieCollectionReady(key, {}); return; }
        const int movieId = *hits.cbegin();
        m_movieIds.insert(identity, movieId);
        loadMovieCollection(key, movieId, tc);
    });
}

void Tmdb::loadMovieCollection(const QString &key, int movieId, const QString &expectedImdb)
{
    if (m_movieCollections.contains(movieId)) {
        emit movieCollectionReady(key, m_movieCollections.value(movieId));
        return;
    }
    getJson(apiUrl("/movie/" + QString::number(movieId), {{"language", "ru-RU"}}),
            [this, key, movieId, expectedImdb](const QJsonObject &film, bool ok) {
        const QString tc = film.value("imdb_id").toString();
        if (!ok || film.value("id").toInt() != movieId || (!expectedImdb.isEmpty() && expectedImdb != tc)) {
            emit movieCollectionReady(key, {});
            return;
        }
        if (!tc.isEmpty()) { m_movieImdb.insert(movieId, tc); m_movieIds.insert(tc, movieId); }
        const auto group = film.value("belongs_to_collection");
        const int groupId = group.toObject().value("id").toInt();
        if (groupId <= 0) {
            if (group.isNull()) m_movieCollections.insert(movieId, {});
            emit movieCollectionReady(key, {});
            return;
        }
        getJson(apiUrl("/collection/" + QString::number(groupId), {{"language", "ru-RU"}}),
                [this, key, groupId, movieId](const QJsonObject &obj, bool success) {
            if (!success || obj.value("id").toInt() != groupId) { emit movieCollectionReady(key, {}); return; }
            QVariantList parts;
            QSet<int> seen;
            const auto today = QDate::currentDate();
            for (const auto &p : obj.value("parts").toArray()) {
                const auto part = p.toObject();
                const int id = part.value("id").toInt();
                const QString date = part.value("release_date").toString();
                const auto premiere = QDate::fromString(date, Qt::ISODate);
                const QString orig = part.value("original_title").toString();
                QString name = part.value("title").toString().trimmed();
                if (name.isEmpty()) name = orig;
                if (id <= 0 || seen.contains(id) || name.isEmpty() || !premiere.isValid() || premiere > today
                    || part.value("media_type").toString("movie") != "movie" || part.value("adult").toBool()
                    || part.value("video").toBool()) continue;
                seen.insert(id);
                const QString path = part.value("poster_path").toString();
                // Store only public image URLs. The image loader routes them through the relay when needed.
                const QString poster = path.startsWith('/') ? "https://image.tmdb.org/t/p/w342" + path : QString();
                parts.append(QVariantMap{{"movieId", id}, {"title", name}, {"origTitle", orig},
                    {"year", premiere.year()}, {"date", date}, {"poster", poster},
                    {"desc", part.value("overview").toString()}, {"type", "movie"}});
            }
            if (parts.size() < 2 || !seen.contains(movieId)) { emit movieCollectionReady(key, {}); return; }
            std::stable_sort(parts.begin(), parts.end(), [](const QVariant &a, const QVariant &b) {
                return a.toMap().value("date").toString() < b.toMap().value("date").toString();
            });
            QString name = obj.value("name").toString();
            name.remove(QRegularExpression(QStringLiteral(R"(\s*\((Коллекция|Collection)\)$)"),
                                           QRegularExpression::CaseInsensitiveOption));
            for (qsizetype i = 0; i < parts.size(); ++i) {
                const int id = parts[i].toMap().value("movieId").toInt();
                m_movieCollections.insert(id, {{"name", name}, {"parts", parts}, {"index", int(i)}});
            }
            emit movieCollectionReady(key, m_movieCollections.value(movieId));
        });
    });
}

void Tmdb::fetchMovieIdentity(const QString &key, int movieId)
{
    if (m_movieImdb.contains(movieId)) {
        emit movieIdentityReady(key, movieId, m_movieImdb.value(movieId));
        return;
    }
    getJson(apiUrl("/movie/" + QString::number(movieId), {{"language", "ru-RU"}}),
            [this, key, movieId](const QJsonObject &film, bool ok) {
        const QString tc = film.value("imdb_id").toString();
        static const QRegularExpression tconst(QStringLiteral("^tt[0-9]{7,10}$"));
        if (!ok || film.value("id").toInt() != movieId || !tconst.match(tc).hasMatch()) {
            emit movieIdentityReady(key, movieId, {});
            return;
        }
        m_movieImdb.insert(movieId, tc);
        m_movieIds.insert(tc, movieId);
        emit movieIdentityReady(key, movieId, tc);
    }, QNetworkRequest::HighPriority);
}
