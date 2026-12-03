#include "KidsMode.h"
#include "QtHttpClient.h"
#include "sources/UmediaAdapter.h"
#include <QThreadPool>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPointer>
#include "SearchController.h"

#include "DebugRelay.h"     // UmpDebug::note — the trace lines
#include "GatewayAuth.h"    // applyGatewayAuth, the breaker
#include "UmediaDirect.h"   // direct-mode cover URLs

#include <QDebug>
#include <QJSEngine>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QQmlEngine>
#include <algorithm>
#include <cstdlib>
#include <utility>

using SearchCore::Item;

namespace {
// Idle before each pass. The TV's on-screen keyboard types a letter every second or so: 700 ms of
// quiet there means the user stopped, not that they are between two letters (the old 450 ms fired a
// lookup AND a person search for every letter from the second on — L2). A desktop keyboard is fast.
#ifdef Q_OS_ANDROID
constexpr int kLocalIdleMs = 120;
constexpr int kLiveIdleMs = 700;
#else
constexpr int kLocalIdleMs = 60;
constexpr int kLiveIdleMs = 300;
#endif
// Two letters match hundreds of IMDb series mid-word — the heaviest answer and the least useful one
// (L9). Shorter queries are answered by the local catalog alone.
constexpr int kLiveMinCodePoints = 3;
// A lookup on the LAN answers in tens of milliseconds; past this the PC is gone, and the list must
// stop waiting for it (B29). Also the budget of resolveCredit().
constexpr int kLiveTimeoutMs = 2500;
constexpr int kPosterSettleMs = 300;
constexpr int kPosterWindow = 24;
// A cover that failed is retried this many times (after kCoverRetryMs, cache-busted) before it is
// given up for the run — ArtRect's recipe for a transient CDN error, with one retry instead of two:
// the common failure here (umedia banning the gateway's proxy) is not transient.
constexpr int kCoverRetries = 1;
constexpr int kCoverRetryMs = 1500;

bool traceFromEnv()
{
    const QString v = qEnvironmentVariable("UMP_SEARCH_TRACE");
    return !v.isEmpty() && v != QLatin1String("0");
}

QString quoted(const QString &s) { return QLatin1Char('"') + s + QLatin1Char('"'); }
QString msText(qint64 ns) { return QString::number(double(ns) / 1e6, 'f', 2) + QStringLiteral("ms"); }

// The credit → catalog/lookup match rule of resolveCredit(): the same normalized title (or original
// title), the year within ±1 when both are known, the same type when both are known.
struct CreditMatch {
    QString nt;
    int year = 0;
    QString type;
    bool operator()(const Item &e) const
    {
        if (nt.isEmpty() || (e.nTitle != nt && e.nOrig != nt))
            return false;
        if (year > 0 && e.year > 0 && std::abs(year - e.year) > 1)
            return false;
        if (!type.isEmpty() && !e.type.isEmpty() && type != e.type)
            return false;
        return true;
    }
};
} // namespace

SearchController::SearchController(Catalog *catalog, QObject *parent)
    : QObject(parent), m_catalog(catalog), m_model(new SearchModel(this)), m_trace(traceFromEnv())
{
    m_clock.start();
    m_localTimer.setSingleShot(true);
    m_liveTimer.setSingleShot(true);
    m_posterTimer.setSingleShot(true);
    m_posterTimer.setInterval(kPosterSettleMs);
    connect(&m_localTimer, &QTimer::timeout, this, &SearchController::runLocal);
    connect(&m_liveTimer, &QTimer::timeout, this, [this] { maybeRequestLive(false); });
    connect(&m_posterTimer, &QTimer::timeout, this, &SearchController::emitWantedPosters);
    connect(m_model, &SearchModel::countChanged, this, &SearchController::countChanged);
    // Direct mode flips every gateway-proxied cover between dead and alive: re-derive what is shown.
    connect(UmediaDirect::instance(), &UmediaDirect::activeChanged, this, &SearchController::redecorate);
    m_labelShown = label();
    // Nothing is searched here: the overlay exists from startup, and the model stays empty until
    // search is first opened (B30) — reset() / setQuery() fill it.
}

SearchController::~SearchController() = default;

SearchController *SearchController::create(QQmlEngine *engine, QJSEngine *)
{
    // THE Catalog QML uses — the engine creates it on demand if nothing asked for it yet. Never one
    // of our own: a second Catalog would hold a second titles map, and a hit merged into ours could
    // not be opened by the title page bound to the other.
    Catalog *catalog = engine ? engine->singletonInstance<Catalog *>("App", "Catalog") : nullptr;
    if (!catalog)
        qWarning() << "Search: the Catalog singleton is not available — search stays empty";
    return new SearchController(catalog, nullptr);   // owned by the engine, like every singleton
}

QString SearchController::label() const
{
    if (m_creditsMode)
        return QStringLiteral("роли");
    return m_live ? QStringLiteral("IMDb") : QStringLiteral("локально");
}

// ---- the key-press path -----------------------------------------------------------------------

void SearchController::setQuery(const QString &text)
{
    if (text != m_query) {
        m_query = text;
        emit queryChanged();
    }
    const QString nq = SearchCore::normForSearch(text);
    if (m_started && nq == m_nq)
        return;   // a case change, an extra space: the same search — nothing to redo
    m_started = true;
    m_nq = nq;
    ++m_gen;
    m_queryDirty = true;
    m_awaitAnswer = false;   // a submit for the previous text has nothing left to answer
    m_failedNq.clear();
    m_queryAtMs = nowMs();
    setQueryPending(true);
    // "" too goes through the timer (0 ms): the browse sample is cheap, but not inside a key handler.
    m_localTimer.start(nq.isEmpty() ? 0 : kLocalIdleMs);
    if (liveEligible(nq))
        m_liveTimer.start(kLiveIdleMs);
    else
        m_liveTimer.stop();
}

void SearchController::submit()
{
    m_started = true;
    m_localTimer.stop();
    m_liveTimer.stop();
    m_awaitAnswer = true;
    m_answerGen = m_gen;
    if (m_failedNq == m_nq)
        m_failedNq.clear();   // a deliberate submit retries a lookup that failed
    // "Show me the results" — also out of a person's filmography.
    m_queryDirty = true;
    setQueryPending(true);
    runLocal();
    // Live now: sends nothing on an exact cache hit, confirms an authoritative narrowing (already
    // shown and answered above), asks outright otherwise.
    if (liveEligible(m_nq))
        maybeRequestLive(true);
}

void SearchController::reset()
{
    m_started = true;
    m_liveTimer.stop();
    m_awaitAnswer = false;
    cancelResolve();
    if (!m_query.isEmpty()) {
        m_query.clear();
        emit queryChanged();
    }
    m_nq.clear();
    ++m_gen;
    m_queryDirty = true;
    m_failedNq.clear();
    m_queryAtMs = nowMs();
    leaveCredits();
    setQueryPending(false);
    m_localTimer.start(0);   // the browse sample, on the next turn of the event loop
}

// ---- local pass -------------------------------------------------------------------------------

bool SearchController::liveEligible(const QString &nq) const
{
    return !nq.isEmpty() && !SearchCore::isGenreQuery(nq) && SearchCore::codePoints(nq) >= kLiveMinCodePoints;
}

SearchController::LivePick SearchController::pickLive(const QString &nq)
{
    LivePick p;
    if (!liveEligible(nq))
        return p;
    const qint64 now = nowMs();
    if (const SearchCore::LiveAnswer *a = m_cache.exact(nq, now)) {
        p.kind = LivePick::Exact;
        p.hits = a->hits;
        p.from = nq;
        p.capped = a->capped;
        return p;
    }
    // An answer for a prefix, filtered with the gateway's own predicate. Complete (<120 hits) and no
    // playable hit dropped → it IS the answer for nq, no request needed. Capped, or a playable hit
    // dropped (the gateway may hand that umedia ref to a title the prefix answer never held — see
    // SearchCore::narrowIsAuthoritative) → a preview while the request runs. Either way nothing else
    // is shown: a live list whose query is not a prefix of this one (a chip or voice replaced the
    // text) is simply not picked, so it leaves the screen at this pass (B11).
    const SearchCore::LiveCache::Prefix pre = m_cache.bestPrefix(nq, now);
    if (pre.answer) {
        p.hits = SearchCore::narrow(pre.answer->hits, nq);
        p.kind = (!pre.answer->capped && SearchCore::narrowIsAuthoritative(pre.answer->hits, p.hits))
                     ? LivePick::NarrowAuthoritative : LivePick::NarrowPreview;
        p.from = pre.key;
        p.capped = pre.answer->capped;
    }
    return p;
}

void SearchController::setPlayableOnly(bool on)
{
    if (on == m_playableOnly) return;
    m_playableOnly = on; emit filtersChanged(); runLocal();
}

void SearchController::setTimeBudget(int minutes, const QVariantMap &remaining)
{
    m_minutes = qBound(0, minutes, 1440);
    m_remaining = remaining;
    emit filtersChanged(); runLocal();
}

static QString russianLayout(const QString &typed)
{
    const QString latin = QStringLiteral("qwertyuiop[]asdfghjkl;'zxcvbnm,.`");
    const QString rus = QStringLiteral("йцукенгшщзхъфывапролджэячсмитьбюё");
    QString out;
    bool translated = false;
    for (QChar ch : typed.toLower()) {
        const auto i = latin.indexOf(ch);
        if (i >= 0) { out += rus.at(i); translated = true; }
        else if (ch.isLetter()) return {};
        else out += ch;
    }
    return translated ? out : QString();
}

void SearchController::runLocal()
{
    m_localTimer.stop();
    if (!m_catalog) {
        finishQuery();
        return;
    }
    QElapsedTimer t;
    t.start();
    bool rebuilt = false;
    const std::shared_ptr<const SearchCore::Index> idx = m_catalog->searchIndex(&rebuilt);
    const qint64 buildNs = rebuilt ? t.nsecsElapsed() : 0;
    const QString nq = m_nq;
    QList<Item> list = nq.isEmpty() && (m_playableOnly || m_minutes) ? idx->entries() : idx->match(nq);
    LivePick lp = pickLive(nq);
    if (!lp.hits.isEmpty()) SearchCore::filterLiveYear(lp.hits, nq);
    if (!lp.hits.isEmpty())
        list = SearchCore::merge(list, lp.hits);
    if (!nq.isEmpty() && nq.size() >= 3)
        for (const auto &v : m_catalog->matchingEpisodes(nq)) {
            const auto card = v.toMap();
            list.append(SearchCore::itemFromMap(card.value("id").toString(), card));
        }
    if (m_playableOnly || m_minutes) {
        list.removeIf([this](const Item &t) {
            if (!t.available) return true;
            if (!m_minutes) return false;
            const auto parent = t.full.value("episodeParent", t.id).toString();
            const auto minutes = t.full.contains("episodeParent") ? t.full.value("runtimeMin").toInt() :
                m_remaining.value(parent, t.full.value(t.type == "series" ? "episodeMinutes" : "runtimeMin")).toInt();
            return minutes <= 0 || minutes > m_minutes;
        });
    }
    QString corrected;
    if (!m_query.trimmed().isEmpty() && list.isEmpty()) {
        const auto alternative = russianLayout(m_query);
        if (!alternative.isEmpty() && !idx->match(SearchCore::normForSearch(alternative)).isEmpty()) corrected = alternative;
    }
    if (m_correction != corrected) { m_correction = corrected; emit correctionChanged(); }
    const qint64 matchNs = t.nsecsElapsed() - buildNs;
    m_resultsList = list;   // undecorated (see the member)
    decorate(list);
    m_resultsLive = !lp.hits.isEmpty();

    // In a person's filmography the list is only kept (clearCredits() brings it back); a NEW query
    // leaves the filmography.
    const bool apply = !m_creditsMode || m_queryDirty;
    m_queryDirty = false;
    SearchModel::ApplyStats st;
    qint64 applyNs = -1;
    if (apply) {
        leaveCredits();
        QElapsedTimer ta;
        ta.start();
        st = m_model->apply(list);
        applyNs = ta.nsecsElapsed();
        m_posterTimer.start();
        setBrowsing(nq.isEmpty());
        setLive(m_resultsLive);
        updateLabel();
    }

    // Final = nothing more will change this list without a new query: no live side for it, the
    // live side already answered (exactly, or by authoritative narrowing), or its request failed.
    bool final = true;
    if (liveEligible(nq)) {
        if (lp.kind == LivePick::Exact || lp.kind == LivePick::NarrowAuthoritative || m_failedNq == nq)
            final = true;
        else
            final = m_catalog->lookupUrl(nq).isEmpty();   // no usable gateway: local is all there is
    }

    if (m_trace) {
        static const char *const kinds[] = {"none", "cache", "narrow", "preview"};
        QString line = QStringLiteral("search-local nq=%1 n=%2 match=%3 apply=%4 rem/ins/chg=%5/%6/%7 live=%8")
                           .arg(quoted(nq)).arg(list.size()).arg(msText(matchNs))
                           .arg(apply ? msText(applyNs) : QStringLiteral("held(credits)"))
                           .arg(st.removed).arg(st.inserted).arg(st.changed)
                           .arg(QLatin1String(kinds[lp.kind]));
        if (lp.kind == LivePick::NarrowAuthoritative || lp.kind == LivePick::NarrowPreview)
            line += QStringLiteral("<%1").arg(quoted(lp.from));
        line += QStringLiteral(" final=%1 since-query=%2ms").arg(final ? 1 : 0).arg(nowMs() - m_queryAtMs);
        if (rebuilt)
            line += QStringLiteral(" index-rebuild=%1(%2)").arg(msText(buildNs)).arg(idx->size());
        traceLine(line);
    }
    if (final)
        finishQuery();
}

void SearchController::decorate(QList<Item> &list)
{
    // Direct mode: every cover the gateway proxies ("…:8770/api/img?u=…") is dead, and ArtRect —
    // which unwraps them for Home — is not in the search card. Same rewrite, memoized per run.
    const bool direct = UmediaDirect::instance()->active();
    for (Item &it : list) {
        QString p = shownCover(it.poster, direct);
        if (p.isEmpty()) {
            // No cover of its own, or it failed for good: a TMDB cover that arrived earlier.
            const auto f = m_posterMemo.constFind(it.posterKey);
            if (f != m_posterMemo.constEnd())
                p = shownCover(*f, direct);
        }
        it.poster = p;
    }
}

QString SearchController::shownCover(const QString &url, bool direct)
{
    if (url.isEmpty())
        return url;
    if (direct != m_directMemoFor) {
        m_directPosterMemo.clear();
        m_directMemoFor = direct;
    }
    QString p = url;
    if (direct) {
        auto f = m_directPosterMemo.constFind(url);
        if (f == m_directPosterMemo.constEnd())
            f = m_directPosterMemo.insert(url, UmediaDirect::directPoster(url));
        p = *f;
    }
    if (m_deadCovers.contains(p))
        return QString();
    const int tries = m_coverTries.value(p);
    return tries > 0 ? withRetry(p, tries) : p;
}

QString SearchController::withRetry(const QString &base, int n)
{
    // The CDNs and the gateway's /api/img ignore an unknown parameter; the image cache and the
    // pixmap cache see a new URL, so the retry is a real request, not the cached failure.
    const QString u = base + (base.contains(QLatin1Char('?')) ? QLatin1Char('&') : QLatin1Char('?'))
                      + QStringLiteral("_r=") + QString::number(n);
    m_retryBase.insert(u, base);
    return u;
}

void SearchController::redecorate()
{
    if (m_model->count() == 0)
        return;
    QList<Item> list = m_creditsMode ? m_creditsList : m_resultsList;
    decorate(list);
    // Same rows: dataChanged for the covers that changed, nothing else.
    const SearchModel::ApplyStats st = m_model->apply(list);
    if (m_trace)
        traceLine(QStringLiteral("search-covers direct=%1 rem/ins/chg=%2/%3/%4")
                      .arg(UmediaDirect::instance()->active() ? 1 : 0).arg(st.removed).arg(st.inserted).arg(st.changed));
}

void SearchController::finishQuery()
{
    m_liveTimer.stop();
    setQueryPending(false);
    if (m_awaitAnswer)
        fireAnswered();
}

void SearchController::fireAnswered()
{
    m_awaitAnswer = false;
    const int g = m_answerGen;
    // Queued: the overlay sets up its "jump to the first result" guard right after calling submit(),
    // and an answer delivered from inside that call would arrive before it.
    QMetaObject::invokeMethod(this, [this, g] {
        if (g == m_gen) emit answered(g);
    }, Qt::QueuedConnection);
}

// ---- live pass --------------------------------------------------------------------------------

bool SearchController::hasInflightPrefix(const QString &nq) const
{
    const qint64 now = nowMs();
    for (auto it = m_inflight.cbegin(); it != m_inflight.cend(); ++it)
        if (it.key() != nq && nq.startsWith(it.key()) && now - it->sentMs < kLiveTimeoutMs + 500)
            return true;
    return false;
}

QNetworkAccessManager *SearchController::nam()
{
    if (!m_nam)
        m_nam = new QNetworkAccessManager(this);
    return m_nam;
}

void SearchController::maybeRequestLive(bool force)
{
    m_liveTimer.stop();
    const QString nq = m_nq;
    if (!m_catalog || !liveEligible(nq))
        return;
    if (!force && m_failedNq == nq)
        return;
    const LivePick lp = pickLive(nq);
    if (lp.kind == LivePick::Exact || (lp.kind == LivePick::NarrowAuthoritative && !force)) {
        // Answered from the cache — typing «отчаянные» after «отч» costs no request at all (L8).
        if (m_trace)
            traceLine(QStringLiteral("search-live nq=%1 %2 n=%3%4")
                          .arg(quoted(nq), lp.kind == LivePick::Exact ? QStringLiteral("cache") : QStringLiteral("narrow"))
                          .arg(lp.hits.size())
                          .arg(lp.kind == LivePick::Exact ? QString() : QStringLiteral(" from=") + quoted(lp.from)));
        if (m_queryPending)
            runLocal();
        return;
    }
    if (m_inflight.contains(nq)) {
        if (m_trace) traceLine(QStringLiteral("search-live nq=%1 wait (in flight)").arg(quoted(nq)));
        return;   // its reply re-runs the local pass
    }
    if (!force && hasInflightPrefix(nq)) {
        // A prefix is on its way; if it comes back complete it answers this query too. If it comes
        // back capped, narrows away a playable hit, or fails, onLiveReply asks for this one.
        if (m_trace) traceLine(QStringLiteral("search-live nq=%1 wait (prefix in flight)").arg(quoted(nq)));
        return;
    }
    if (umpDirectActive() && !KidsMode::activeNow()) { searchUnet(nq); return; }
    const QUrl url = m_catalog->lookupUrl(nq);
    if (url.isEmpty()) {
        if (m_trace) traceLine(QStringLiteral("search-live nq=%1 off (no usable gateway)").arg(quoted(nq)));
        finishQuery();
        return;
    }
    sendLive(nq, url);
    if (m_trace)
        traceLine(QStringLiteral("search-live nq=%1 req gen=%2%3%4")
                      .arg(quoted(nq)).arg(m_gen)
                      .arg(force ? QStringLiteral(" submit") : QString())
                      .arg(lp.kind == LivePick::None ? QString()
                                                     : QStringLiteral(" (shown: ") + (lp.kind == LivePick::NarrowPreview
                                                                                        ? QStringLiteral("preview")
                                                                                        : QStringLiteral("narrow"))
                                                           + QStringLiteral(" from ") + quoted(lp.from) + QLatin1Char(')')));
}

void SearchController::searchUnet(const QString &query)
{
    const int gen = m_gen;
    const auto sent = nowMs();
    m_inflight.insert(query, {gen, sent});
    const QPointer<SearchController> self(this);
    QThreadPool::globalInstance()->start([self, query, gen, sent] {
        ump::QtHttpClient http;
        ump::UmediaAdapter provider(http, "UmediaPlus/" UMP_VERSION_NAME " (Android TV)");
        const auto result = provider.search(query.toStdString(), {});
        QJsonArray rows;
        if (result) for (const auto &hit : *result) {
            const QString ref = QString::fromStdString(hit.sourceRef);
            if (UmediaDirect::refFor({}, {}, ref).isEmpty()) continue;
            const bool series = !ump::umedia::seriesListingRef(hit.sourceRef).empty();
            if (!series && !hit.isPlayable) continue;
            rows.append(QJsonObject{{"ref",ref},{"title",QString::fromStdString(hit.rawTitle)},
                {"playable",true},{"browsable",series},{"year",hit.year.value_or(0)},
                {"poster",QString::fromStdString(hit.posterUrl.value_or(""))},
                {"imdbId",QString::fromStdString(hit.imdbId.value_or(""))}});
            if (rows.size() >= 80) break;
        }
        if (!self) return;
        QMetaObject::invokeMethod(self,[self,query,gen,sent,ok=bool(result),body=QJsonDocument(rows).toJson()] {
            if (self && !KidsMode::activeNow()) self->finishLive(body,ok,query,gen,sent);
        },Qt::QueuedConnection);
    });
}

void SearchController::sendLive(const QString &nq, const QUrl &url)
{
    QNetworkRequest req(url);
    applyGatewayAuth(req);
    req.setTransferTimeout(kLiveTimeoutMs);
    // Never aborted, only dropped when superseded: an aborted reply looks like a dead gateway to the
    // breaker, and one request per pause in typing is cheap.
    QNetworkReply *reply = nam()->get(req);
    const int gen = m_gen;
    const qint64 sent = nowMs();
    m_inflight.insert(nq, {gen, sent});
    connect(reply, &QNetworkReply::finished, this, [this, reply, nq, gen, sent] { onLiveReply(reply, nq, gen, sent); });
}

void SearchController::onLiveReply(QNetworkReply *reply, const QString &nq, int gen, qint64 sentMs)
{
    reply->deleteLater();
    if (gen == m_gen) umpGatewayReport(umpReplyReachedGateway(reply));
    finishLive(reply->readAll(), reply->error() == QNetworkReply::NoError, nq, gen, sentMs);
}

void SearchController::finishLive(const QByteArray &body, bool ok, const QString &nq, int gen, qint64 sentMs)
{
    m_inflight.remove(nq);
    const qint64 rtt = nowMs() - sentMs;
    const bool newest = gen == m_gen;
    // Still useful when what is typed now extends what was asked: the answer — or its narrowing —
    // is the live part of the current list. Anything else is dropped unread: parsing and merging an
    // answer nobody will see, while the user is typing, was the L10 half of the lag.
    const bool useful = !m_nq.isEmpty() && m_nq.startsWith(nq);
    if (!newest && !useful) {
        if (m_trace) traceLine(QStringLiteral("search-reply nq=%1 dropped (superseded) rtt=%2ms").arg(quoted(nq)).arg(rtt));
        return;
    }
    // Only the newest generation speaks to the breaker. A request the user has typed past says
    // nothing about the gateway anyone is waiting for — and while typing through an outage every
    // letter's timeout counted, so three letters flipped the whole app into direct mode (B29).
    if (!ok) {
        if (m_trace)
            traceLine(QStringLiteral("search-reply nq=%1 error=%2 rtt=%3ms").arg(quoted(nq)).arg(int(!ok)).arg(rtt));
        if (m_nq == nq) {
            m_failedNq = nq;   // the list goes final without it (local + whatever preview it had)
            runLocal();
        } else if (m_queryPending && !m_liveTimer.isActive() && !m_inflight.contains(m_nq)) {
            maybeRequestLive(m_awaitAnswer);   // we were waiting on this prefix: ask for ours now
        }
        return;
    }
    int raw = 0;
    const QVariantList hits = m_catalog ? m_catalog->mergeLookupHits(body, &raw) : QVariantList();
    SearchCore::LiveAnswer a;
    a.capped = raw >= SearchCore::kLiveCap;
    a.atMs = nowMs();
    a.hits.reserve(hits.size());
    for (const QVariant &v : hits) {
        const QVariantMap m = v.toMap();
        Item it = SearchCore::itemFromMap(m.value(QStringLiteral("id")).toString(), m);
        SearchCore::prepareLive(it);
        a.hits.append(std::move(it));
    }
    const qsizetype n = a.hits.size();
    const bool capped = a.capped;
    m_cache.put(nq, std::move(a));
    if (m_trace)
        traceLine(QStringLiteral("search-reply nq=%1 n=%2 capped=%3 rtt=%4ms%5")
                      .arg(quoted(nq)).arg(n).arg(capped ? 1 : 0).arg(rtt)
                      .arg(newest ? QString() : QStringLiteral(" (for a prefix of ") + quoted(m_nq) + QLatin1Char(')')));
    if (useful)
        runLocal();
    // Waited on this one as a prefix and it cannot answer for the current query (capped, or a
    // playable hit narrowed away): ask now.
    if (m_queryPending && !m_liveTimer.isActive() && !m_inflight.contains(m_nq))
        maybeRequestLive(m_awaitAnswer);
}

// ---- rows: get / credits / posters -----------------------------------------------------------

QVariantMap SearchController::get(int row) const
{
    return m_model->get(row);
}

int SearchController::indexOfId(const QString &id) const
{
    return m_model->indexOfId(id);
}

void SearchController::showCredits(const QString &personName, const QVariantList &credits)
{
    cancelResolve();
    QList<Item> list;
    list.reserve(credits.size());
    for (const QVariant &v : credits) {
        const QVariantMap m = v.toMap();
        const QString id = m.value(QStringLiteral("id")).toString();
        if (!id.isEmpty())
            list.append(SearchCore::itemFromMap(id, m));
    }
    m_creditsList = list;   // undecorated (see the member)
    decorate(list);
    const bool before = pending();
    if (!m_creditsMode) {
        m_creditsMode = true;
        emit creditsModeChanged();
    }
    if (m_creditsTitle != personName) {
        m_creditsTitle = personName;
        emit creditsTitleChanged();
    }
    notePendingChange(before);
    const SearchModel::ApplyStats st = m_model->apply(list);
    m_posterTimer.start();
    setBrowsing(false);
    setLive(false);
    updateLabel();
    if (m_trace)
        traceLine(QStringLiteral("search-credits name=%1 n=%2 rem/ins/chg=%3/%4/%5")
                      .arg(quoted(personName)).arg(list.size()).arg(st.removed).arg(st.inserted).arg(st.changed));
}

void SearchController::clearCredits()
{
    if (!m_creditsMode)
        return;
    cancelResolve();
    leaveCredits();
    QList<Item> list = m_resultsList;
    decorate(list);   // covers that arrived meanwhile
    m_model->apply(list);
    m_posterTimer.start();
    setBrowsing(m_nq.isEmpty());
    setLive(m_resultsLive);
    updateLabel();
}

void SearchController::leaveCredits()
{
    if (!m_creditsMode)
        return;
    cancelResolve();
    const bool before = pending();
    m_creditsMode = false;
    emit creditsModeChanged();
    if (!m_creditsTitle.isEmpty()) {
        m_creditsTitle.clear();
        emit creditsTitleChanged();
    }
    notePendingChange(before);
    updateLabel();
}

void SearchController::resolveCredit(int row)
{
    if (m_resolving || !m_creditsMode || !m_catalog)
        return;
    const QVariantMap credit = m_model->get(row);
    const QString creditId = credit.value(QStringLiteral("id")).toString();
    if (creditId.isEmpty())
        return;
    CreditMatch match;
    match.nt = SearchCore::normForSearch(credit.value(QStringLiteral("title")).toString());
    match.year = credit.value(QStringLiteral("year")).toInt();
    match.type = credit.value(QStringLiteral("type")).toString();
    setResolving(true);
    const int rg = ++m_resolveGen;

    // 1. The catalog: a playable card of the same title is the best answer there is — TMDB credits
    //    carry no tconst, and the gateway's index holds series only, so a movie is found here or not
    //    at all.
    QString localId;
    bool localPlayable = false;
    const std::shared_ptr<const SearchCore::Index> idx = m_catalog->searchIndex();
    for (const Item &e : idx->entries()) {
        if (!match(e) || (!localId.isEmpty() && (localPlayable || !e.available)))
            continue;
        localId = e.id;
        localPlayable = e.available;
    }
    if (localPlayable) {
        if (m_trace) traceLine(QStringLiteral("search-resolve %1 -> catalog %2").arg(quoted(creditId), quoted(localId)));
        finishResolve(rg, localId, {});
        return;
    }

    // 2. The gateway's lookup, by the normalized title. Asynchronous: the blocking call this replaces
    //    froze the GUI for up to 4 s on the TV, ran twice on a double OK and took hits[0] whatever it
    //    was — a sequel, a spin-off, an unplayable card (B7).
    const QUrl url = match.nt.isEmpty() ? QUrl() : m_catalog->lookupUrl(match.nt);
    if (url.isEmpty()) {
        finishResolve(rg, localId, localId.isEmpty() ? credit : QVariantMap());
        return;
    }
    QNetworkRequest req(url);
    applyGatewayAuth(req);
    req.setTransferTimeout(kLiveTimeoutMs);   // then: the credit itself, registered
    QNetworkReply *reply = nam()->get(req);
    connect(reply, &QNetworkReply::finished, this, [this, reply, rg, match, credit, creditId, localId] {
        reply->deleteLater();
        if (rg != m_resolveGen)
            return;   // cancelled (Back, another person): dropped, like a superseded search
        umpGatewayReport(umpReplyReachedGateway(reply));
        QString found;
        bool foundPlayable = false;
        if (reply->error() == QNetworkReply::NoError && m_catalog) {
            const QVariantList hits = m_catalog->mergeLookupHits(reply->readAll());
            for (const QVariant &v : hits) {
                const QVariantMap m = v.toMap();
                const Item it = SearchCore::itemFromMap(m.value(QStringLiteral("id")).toString(), m);
                if (!match(it) || (!found.isEmpty() && !it.available))
                    continue;
                found = it.id;
                foundPlayable = it.available;
                if (foundPlayable) break;
            }
        }
        // Nothing playable: a catalog card of that title (real metadata) beats a discovery hit.
        if (!foundPlayable && !localId.isEmpty())
            found = localId;
        if (m_trace)
            traceLine(QStringLiteral("search-resolve %1 -> %2").arg(quoted(creditId),
                                                                     found.isEmpty() ? QStringLiteral("registered") : quoted(found)));
        finishResolve(rg, found, found.isEmpty() ? credit : QVariantMap());
    });
}

void SearchController::finishResolve(int resolveGen, const QString &id, const QVariantMap &registerMe)
{
    // Always on the next turn of the event loop: an answer from inside resolveCredit() would re-enter
    // the QML handler that is still running it.
    QMetaObject::invokeMethod(this, [this, resolveGen, id, registerMe] {
        if (resolveGen != m_resolveGen)
            return;
        QString target = id;
        if (target.isEmpty() && !registerMe.isEmpty() && m_catalog) {
            m_catalog->registerTitle(registerMe);   // so the title page is not blank for it
            target = registerMe.value(QStringLiteral("id")).toString();
        }
        setResolving(false);
        if (!target.isEmpty())
            emit creditResolved(target);
    }, Qt::QueuedConnection);
}

void SearchController::cancelResolve()
{
    ++m_resolveGen;
    setResolving(false);
}

void SearchController::setPoster(const QString &key, const QString &url)
{
    // Only covers this class asked for: every Tmdb.posterReady is routed here (Home's too), and a
    // row that has a cover of its own keeps it.
    if (key.isEmpty() || url.isEmpty() || !m_posterAsked.contains(key))
        return;
    m_posterMemo.insert(key, url);
    const QString shown = shownCover(url, UmediaDirect::instance()->active());
    if (!shown.isEmpty())
        m_model->setPoster(key, shown);
}

void SearchController::coverFailed(const QString &key, const QString &url)
{
    // Only the failure of a cover a row shows NOW: a pooled card can still report the load it was
    // doing for the title it showed before.
    if (key.isEmpty() || url.isEmpty() || !m_model->showsPoster(key, url))
        return;
    const QString base = m_retryBase.value(url, url);
    if (m_deadCovers.contains(base))
        return;
    const int tries = m_coverTries.value(base);
    if (tries < kCoverRetries) {
        // Every card with this cover reports it; the first report schedules the one retry.
        QTimer::singleShot(kCoverRetryMs, this, [this, key, url, base, tries] {
            if (m_deadCovers.contains(base) || m_coverTries.value(base) != tries)
                return;   // another report got here first
            m_coverTries.insert(base, tries + 1);
            m_model->replacePoster(key, url, withRetry(base, tries + 1));
        });
        return;
    }
    m_coverTries.remove(base);
    m_deadCovers.insert(base);

    // Given up for the run. Its rows: a TMDB cover that arrived earlier (unless that is what died),
    // else the placeholder — and TMDB is asked, exactly what Home's Poster.qml does on this failure.
    const bool direct = UmediaDirect::instance()->active();
    const QString memo = m_posterMemo.value(key);
    const QString alt = memo.isEmpty() ? QString() : shownCover(memo, direct);
    QString title, imdbId, id, type;
    int year = 0;
    for (const Item &it : m_model->items()) {
        if (it.posterKey != key) continue;
        title = it.title; imdbId = it.imdbId; id = it.id; type = it.type; year = it.year;
        break;
    }
    m_model->replacePoster(key, url, alt);
    if (m_trace)
        traceLine(QStringLiteral("search-cover dead key=%1 alt=%2").arg(quoted(key), alt.isEmpty() ? QStringLiteral("-") : QStringLiteral("memo")));
    if (!alt.isEmpty() || title.isEmpty() || m_posterAsked.contains(key))
        return;
    m_posterAsked.insert(key);
    emit posterWanted(key, id.startsWith(QLatin1String("torr_")) ? SearchCore::cleanTorrentTitle(title) : title,
                      year, imdbId, type == QLatin1String("series"));
}

void SearchController::emitWantedPosters()
{
    struct Want { QString key, title, imdbId; int year; bool tv; };
    QList<Want> wants;
    const QList<Item> &items = m_model->items();
    const int n = std::min(kPosterWindow, int(items.size()));
    for (int r = 0; r < n; ++r) {
        const Item &it = items.at(r);
        if (!it.poster.isEmpty() || it.posterKey.isEmpty() || it.title.isEmpty() || m_posterAsked.contains(it.posterKey))
            continue;
        m_posterAsked.insert(it.posterKey);
        // A TorrServer release name would never match on TMDB; its film title might.
        const QString t = it.id.startsWith(QLatin1String("torr_")) ? SearchCore::cleanTorrentTitle(it.title) : it.title;
        wants.append({it.posterKey, t, it.imdbId, it.year, it.type == QLatin1String("series")});
    }
    // Collected first, emitted after: a cached cover comes straight back through setPoster(), which
    // changes the rows being walked.
    for (const Want &w : std::as_const(wants))
        emit posterWanted(w.key, w.title, w.year, w.imdbId, w.tv);
    if (m_trace && !wants.isEmpty())
        traceLine(QStringLiteral("search-posters wanted=%1").arg(wants.size()));
}

// ---- property plumbing ----------------------------------------------------------------------

void SearchController::notePendingChange(bool before)
{
    if (pending() != before)
        emit pendingChanged();
}

void SearchController::setQueryPending(bool on)
{
    const bool before = pending();
    m_queryPending = on;
    notePendingChange(before);
}

void SearchController::setLive(bool on)
{
    if (m_live == on)
        return;
    m_live = on;
    emit liveChanged();
    updateLabel();
}

void SearchController::setBrowsing(bool on)
{
    if (m_browsing == on)
        return;
    m_browsing = on;
    emit browsingChanged();
}

void SearchController::setResolving(bool on)
{
    if (m_resolving == on)
        return;
    m_resolving = on;
    emit resolvingChanged();
}

void SearchController::updateLabel()
{
    const QString l = label();
    if (l == m_labelShown)
        return;
    m_labelShown = l;
    emit labelChanged();
}

void SearchController::traceLine(const QString &line) const
{
    if (!m_trace)
        return;
    // To the debug relay (tv_debug.log on the PC) when it is on, like the other telemetry lines;
    // otherwise to the log (stderr on the desktop, logcat on the TV).
    if (UmpDebug::state().enabled)
        UmpDebug::note(line);
    else
        qInfo().noquote() << line;
}
