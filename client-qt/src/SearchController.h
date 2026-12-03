#pragma once
// `Search` in QML: the search overlay's whole pipeline, typed text in → results model out.
//
// What it replaces, and why it is C++: the old overlay derived its list from chained JS bindings —
// every key press scanned the catalog (Catalog.search), converted it to a JS array, merged the live
// answer in JS and handed the GridView a fresh array, which reset the view and rebuilt every poster
// delegate. On the TV that was the lag after each letter. Here a key press is setQuery(): normalize
// the text, bump a generation, restart two timers — nothing else (O(1), no scan, no model change,
// no JS array). Results follow a moment later, after the idle timers:
//   local pass  (60 ms desktop / 120 ms TV) — the precomputed index (SearchCore::Index), plus the
//                live answer the cache already holds for this query or a prefix of it, merged and
//                handed to SearchModel::apply(), which diffs instead of resetting;
//   live pass   (300 ms / 700 ms) — /api/imdb/lookup, only for queries of 3+ letters that the cache
//                cannot answer; the reply lands in a 64-entry LRU and re-runs the local pass.
// Submit (Enter, «Искать», voice, chips) skips the idle wait.
//
// Created ONLY by the QML engine (create() below; there is no default constructor, so Qt cannot
// `new` a second one behind it) and it asks the engine for THE Catalog singleton QML uses — a second
// Catalog would be a second catalog map, the "double singleton" trap direct mode fell into.
#include <QObject>
#include <QElapsedTimer>
#include <QHash>
#include <QPointer>
#include <QSet>
#include <QString>
#include <QTimer>
#include <QVariantList>
#include <QVariantMap>
#include <QtQml/qqmlregistration.h>
#include <type_traits>

#include "Catalog.h"
#include "SearchCore.h"
#include "SearchModel.h"

class QJSEngine;
class QNetworkAccessManager;
class QNetworkReply;
class QQmlEngine;

class SearchController : public QObject
{
    Q_OBJECT
    QML_NAMED_ELEMENT(Search)
    QML_SINGLETON
    // The results (SearchModel). Roles: itemId, title, year, genre, poster, imdb, available, type,
    // source, g0, g1, posterKey. Never reset after its first population.
    Q_PROPERTY(QAbstractItemModel *results READ results CONSTANT)
    Q_PROPERTY(int count READ count NOTIFY countChanged)
    // The raw text last passed to setQuery().
    Q_PROPERTY(QString query READ query NOTIFY queryChanged)
    Q_PROPERTY(bool playableOnly READ playableOnly WRITE setPlayableOnly NOTIFY filtersChanged)
    Q_PROPERTY(int minutes READ minutes NOTIFY filtersChanged)
    Q_PROPERTY(QString correction READ correction NOTIFY correctionChanged)
    // From setQuery() until the list for that query is final — an idle timer still running, or a
    // live request outstanding that the list is waiting for. Drives «Ищем…»; while it is true,
    // «ничего не найдено» must not be shown. Always false in credits mode.
    Q_PROPERTY(bool pending READ pending NOTIFY pendingChanged)
    // The list contains gateway (IMDb index) hits.
    Q_PROPERTY(bool live READ live NOTIFY liveChanged)
    // "IMDb" when live, "локально" otherwise, "роли" in credits mode.
    Q_PROPERTY(QString label READ label NOTIFY labelChanged)
    Q_PROPERTY(bool creditsMode READ creditsMode NOTIFY creditsModeChanged)
    Q_PROPERTY(QString creditsTitle READ creditsTitle NOTIFY creditsTitleChanged)
    // resolveCredit() in flight (further calls are ignored until it answers).
    Q_PROPERTY(bool resolving READ resolving NOTIFY resolvingChanged)
    // The model shows the browse sample (the query is empty).
    Q_PROPERTY(bool browsing READ browsing NOTIFY browsingChanged)
    // UMP_SEARCH_TRACE=1 (env or ump_launch.env): timing lines for every pass (see trace()).
    Q_PROPERTY(bool trace READ trace CONSTANT)

public:
    // NO default constructor, on purpose (see UmediaDirect::create): Qt only calls create() for a
    // type it cannot default-construct.
    SearchController(Catalog *catalog, QObject *parent);
    ~SearchController() override;
    static SearchController *create(QQmlEngine *engine, QJSEngine *);

    QAbstractItemModel *results() const { return m_model; }
    int count() const { return m_model->count(); }
    QString query() const { return m_query; }
    bool pending() const { return m_queryPending && !m_creditsMode; }
    bool live() const { return m_live; }
    QString label() const;
    bool creditsMode() const { return m_creditsMode; }
    QString creditsTitle() const { return m_creditsTitle; }
    bool resolving() const { return m_resolving; }
    bool browsing() const { return m_browsing; }
    bool trace() const { return m_trace; }

    // The key-press path. Normalizes, and returns at once when the normalized query did not change;
    // otherwise bumps the generation, sets `pending` and (re)starts the idle timers. Never scans,
    // never touches the model — even "" (the browse sample) goes through the timer.
    bool playableOnly() const { return m_playableOnly; }
    int minutes() const { return m_minutes; }
    QString correction() const { return m_correction; }
    void setPlayableOnly(bool on);
    Q_INVOKABLE void setTimeBudget(int minutes, const QVariantMap &remaining);
    Q_INVOKABLE void setQuery(const QString &text);
    // Enter / «Искать» / voice / chips: local now, live now (no idle wait). An exact cache hit sends
    // nothing; a prefix answer that narrows to this query is shown at once and a confirming request
    // still goes out. answered(gen) follows once the list for this submit is final.
    Q_INVOKABLE void submit();
    // Empty query, out of credits mode, the browse sample (queued), pending = false.
    Q_INVOKABLE void reset();
    // The whole title map of a result row (what opening it needs); {} out of range.
    Q_INVOKABLE QVariantMap get(int row) const;
    Q_INVOKABLE int indexOfId(const QString &id) const;
    // A person's filmography (Tmdb.personCreditsReady maps) in place of the results.
    Q_INVOKABLE void showCredits(const QString &personName, const QVariantList &credits);
    // Back to the current query's results — the list is kept, nothing is re-requested.
    Q_INVOKABLE void clearCredits();
    // Open a credit: find the real title behind it, asynchronously — the catalog first, then the
    // gateway's lookup (same normalized title or original title, year ±1, same type), preferring a
    // playable match. Answers with creditResolved(id): the match's id, or the credit itself
    // registered into the catalog when nothing matched (2.5 s budget). Ignored while resolving.
    Q_INVOKABLE void resolveCredit(int row);
    // A cover arrived for posterKey `key` (Tmdb.posterReady routed back): every row with that key
    // gets it (dataChanged only), and every later list with that key too.
    Q_INVOKABLE void setPoster(const QString &key, const QString &url);
    // A result's cover failed to load (SearchCard's Image went to Error; `url` = what the row shows).
    // What Home's ArtRect/Poster.qml do per card, done once here for every card with that cover: the
    // first failure is retried 1.5 s later under a cache-busting parameter (a CDN hiccup); a second
    // one marks the URL dead for this run, and its rows switch to a TMDB cover — one that arrived
    // already, else posterWanted asks for it — or stay on the placeholder. The gateway proxies
    // umedia's covers and umedia bans that proxy from time to time: every playable hit's cover then
    // fails, and without this the whole list stayed on flat gradients for the session.
    Q_INVOKABLE void coverFailed(const QString &key, const QString &url);
    // A trace line from QML ("search-open …", "search-key …"), written like this class's own —
    // to the debug relay when it is on, else to the log. No-op unless `trace`.
    Q_INVOKABLE void log(const QString &line) const { traceLine(line); }

signals:
    void countChanged();
    void queryChanged();
    void filtersChanged();
    void correctionChanged();
    void pendingChanged();
    void liveChanged();
    void labelChanged();
    void creditsModeChanged();
    void creditsTitleChanged();
    void resolvingChanged();
    void browsingChanged();
    // The list for the last submit() is final (queued; `gen` = the query generation it answers).
    void answered(int gen);
    // resolveCredit() found the title to open (already known to Catalog.title()).
    void creditResolved(const QString &id);
    // A row without a cover among the first 24, ~300 ms after the list settled; once per key per
    // run. QML forwards it to Tmdb.fetchPoster(key, title, year, imdbId, isTv).
    void posterWanted(const QString &key, const QString &title, int year, const QString &imdbId, bool isTv);

private:
    // What the live side can contribute to the list for a query.
    struct LivePick {
        enum Kind { None, Exact, NarrowAuthoritative, NarrowPreview };
        Kind kind = None;
        QList<SearchCore::Item> hits;
        QString from;           // the cached query it came from
        bool capped = false;
    };

    bool liveEligible(const QString &nq) const;       // ≥3 letters and not a genre name
    LivePick pickLive(const QString &nq);
    void runLocal();                                  // the local pass (see the file comment)
    void maybeRequestLive(bool force);                // the live pass; force = submit
    void searchUnet(const QString &query);
    void finishLive(const QByteArray &body, bool ok, const QString &nq, int gen, qint64 sentMs);
    void sendLive(const QString &nq, const QUrl &url);
    void onLiveReply(QNetworkReply *reply, const QString &nq, int gen, qint64 sentMs);
    bool hasInflightPrefix(const QString &nq) const;
    void decorate(QList<SearchCore::Item> &list);     // remembered covers + direct-mode URLs
    QString shownCover(const QString &url, bool direct);   // direct rewrite, dead → "", retry suffix
    QString withRetry(const QString &base, int n);
    void redecorate();                                // direct mode flipped: re-derive every cover
    void emitWantedPosters();
    void finishQuery();                               // the list for m_nq is final
    void fireAnswered();
    void leaveCredits();
    void cancelResolve();
    void finishResolve(int resolveGen, const QString &id, const QVariantMap &registerMe);
    void setQueryPending(bool on);
    void setLive(bool on);
    void setBrowsing(bool on);
    void setResolving(bool on);
    void updateLabel();
    void notePendingChange(bool before);
    void traceLine(const QString &line) const;
    QNetworkAccessManager *nam();
    qint64 nowMs() const { return m_clock.elapsed(); }

    QPointer<Catalog> m_catalog;
    SearchModel *m_model = nullptr;                   // child of this
    QNetworkAccessManager *m_nam = nullptr;           // child of this, created on first use
    QTimer m_localTimer, m_liveTimer, m_posterTimer;
    QElapsedTimer m_clock;

    bool m_playableOnly = false;
    int m_minutes = 0;
    QString m_correction;
    QVariantMap m_remaining;
    QString m_query;                                  // raw
    QString m_nq;                                     // normalized (SearchCore::normForSearch)
    int  m_gen = 0;                                   // bumped whenever m_nq changes (and on reset)
    bool m_started = false;
    bool m_queryDirty = false;                        // m_nq changed since the last local pass
    bool m_queryPending = false;
    qint64 m_queryAtMs = 0;                           // when m_nq last changed (trace)
    QString m_failedNq;                               // the live request for this nq failed
    bool m_awaitAnswer = false;                       // a submit() waits for its answered()
    int  m_answerGen = -1;

    // Both kept UNdecorated (covers as the catalog/lookup/TMDB gave them), so a direct-mode flip can
    // re-derive every cover from the original — a decorated direct URL has no way back.
    QList<SearchCore::Item> m_resultsList;            // the current query's list (kept in credits mode)
    QList<SearchCore::Item> m_creditsList;            // the filmography shown in credits mode
    bool m_resultsLive = false;
    QString m_labelShown;

    bool m_live = false;
    bool m_creditsMode = false;
    QString m_creditsTitle;
    bool m_resolving = false;
    int  m_resolveGen = 0;
    bool m_browsing = false;
    const bool m_trace;

    SearchCore::LiveCache m_cache{64};
    struct InFlight { int gen; qint64 sentMs; };
    QHash<QString, InFlight> m_inflight;              // normalized query -> its outstanding request

    QHash<QString, QString> m_posterMemo;             // posterKey -> cover that arrived this run
    QSet<QString> m_posterAsked;                      // keys posterWanted was emitted for
    QHash<QString, QString> m_directPosterMemo;       // original -> direct-mode URL
    bool m_directMemoFor = false;
    QHash<QString, int> m_coverTries;                 // shown cover URL -> retries issued (coverFailed)
    QHash<QString, QString> m_retryBase;              // retry URL ("…_r=N") -> the shown URL it retries
    QSet<QString> m_deadCovers;                       // shown cover URLs that failed after their retry
};

static_assert(!std::is_default_constructible_v<SearchController>,
              "SearchController must not be default-constructible: Qt would bypass create()");
