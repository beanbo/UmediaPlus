#pragma once
#include <QObject>
#include <QElapsedTimer>
#include <QVariant>
#include <QVariantMap>
#include <QVariantList>
#include <QJsonObject>
#include <QJsonArray>
#include <QHash>
#include <QSet>
#include <QString>
#include <QtQml/qqmlregistration.h>
#include <algorithm>
#include <map>
#include <memory>

class QNetworkAccessManager;
class QTimer;
class ProgressWriter;

// Watch-progress persistence, keyed on canonicalId:season:episode (NOT on stream
// URL — see docs/05-architecture.md). JSON file under AppDataLocation; when a
// PC-gateway is configured, progress also syncs there.
//
// SYNC MODEL (whats-missing #8). The gateway is the meeting point between devices, not an authority
// that may overwrite whatever it likes:
//   - every save stamps the entry with `updatedMs` (wall clock) and marks it `pending` until the
//     gateway has acknowledged THAT version — the pending entries ARE the retry queue, persisted with
//     the history, so a session watched with the PC off is delivered when the PC comes back;
//   - seeding from the gateway is a merge where the NEWER copy of an entry wins, in either direction:
//     a gateway record never overwrites a newer local one (the 30th-minute position from a direct-mode
//     evening survives the next launch), and a stale local copy never overwrites a newer gateway one.
//     A gateway that does not date its records (older build) still loses to an unacknowledged local
//     write, which is exactly the case that used to roll history back.
//
// COST ON THE GUI THREAD (04.11.2026, perf wave 3). Every reader used to walk the whole JSON object — m_data.keys()
// plus a QJsonObject::value() binary search per field per entry — and recent() sorted all of it again on each
// call: opening a title page on the TV (latestForEpisode twice per episode, recent() three times) stalled the GUI
// thread 938 ms with ~330 entries. Now m_data stays the stored truth (the file, the keys, the sync — unchanged)
// and a mirror of parsed rows sits beside it: per-title lists, the newest-first order and each viewer's
// distinct-episode list, rebuilt lazily after a change. Every result is the one the old walk gave, entry for
// entry and in the same order (tests/progress_store replays the old code against it). The disk write of a save
// runs on a writer thread (single, in order, the newest snapshot wins), flushed on destruction and when the app
// leaves the foreground.
class ProgressStore : public QObject
{
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON
    // True once the first sync with the gateway has finished (either way), or at once without a
    // gateway. Screens that would fetch episode metadata themselves wait for it: the gateway's answer
    // usually carries that metadata already, and asking TMDB in the meantime duplicates its work.
    Q_PROPERTY(bool synced READ synced NOTIFY syncedChanged)
public:
    explicit ProgressStore(QObject *parent = nullptr);
    ~ProgressStore() override;

    bool synced() const { return m_synced; }
    Q_INVOKABLE QString deliveryStatus(const QString &profile) const;

    // profile (I7): isolates resume per viewer (Settings.profileName); empty = global, back-compat.
    // subId/audioDelayMs (I11): per-title A/V prefs re-applied on resume (subId keyed by language/name).
    // title/poster/year/type: display metadata captured at play time, so the "continue watching" row
    // can render an entry whose id is NOT in the catalog (a umedia series opened from search lives
    // only in the session's merged titles — on the next launch Catalog.title(id) knows nothing about
    // it, and without this the entry silently vanished from the row).
    // `quiet` = a periodic tick during playback: keeps the entry in memory + syncs it to the gateway,
    // but skips the disk write and the changed() signal. Those two were the per-5-second hitch on the
    // TV — rewriting the whole JSON on slow flash, then re-evaluating the (still alive) Home shelves.
    // A real transition (pause/stop/end/next/destroy) passes quiet=false and flushes everything.
    // imdbId: the show's tconst when the caller knows it. Kept with the history so the continue row,
    // the gateway's episode overlay and direct mode's TMDB lookups can identify a show opened by a
    // bare umedia ref. Empty = unknown: the entry keeps (or inherits from the same show's other
    // entries) whatever tconst it already had.
    Q_INVOKABLE void save(const QString &id, int season, int episode, int positionMs, int durationMs,
                          const QString &dub = "", const QString &profile = "",
                          const QString &subId = "", int audioDelayMs = 0,
                          const QString &title = "", const QString &poster = "",
                          int year = 0, const QString &type = "", bool quiet = false,
                          const QString &imdbId = "", int contentDelayMs = -10001);
    Q_INVOKABLE QVariantMap get(const QString &id, int season, int episode, const QString &dub = "",
                                const QString &profile = "") const;
    // Most-recent entry for an episode across ANY dub (for watched/current state, and for resuming:
    // the position is a property of the EPISODE, not of the soundtrack it was watched with).
    // A non-empty profile keeps other profiles' viewing out of it; entries saved before profiles
    // existed carry no profile field and still count, so old history isn't silently dropped.
    Q_INVOKABLE QVariantMap latestForEpisode(const QString &id, int season, int episode,
                                             const QString &profile = QString()) const;
    // profile: hides other viewers' history (empty = no filtering, back-compat). Dub variants of
    // the same episode are collapsed BEFORE `limit` applies, so the caller gets `limit` distinct
    // episodes rather than `limit` rows that dedupe down to a handful.
    Q_INVOKABLE QVariantList recent(int limit = 12, const QString &profile = QString()) const;
    Q_INVOKABLE bool isEmpty() const { return m_data.isEmpty(); }

    // Targeted reads for the pages (04.11.2026): the same answers the pages used to dig out of recent(N) in JS,
    // without shipping hundreds of entries into the QML engine to keep a handful.
    // recentFor: the entries of ONE title among recent(limit, profile), in that order — `limit` still counts the
    // distinct episodes of EVERY title, exactly as recent() does (a page that walked recent(50) for its id).
    Q_INVOKABLE QVariantList recentFor(const QString &id, int limit = 12, const QString &profile = QString()) const;
    // recentPerTitle: recent(limit, profile) keeping only the first (newest) entry of each title — one per card.
    Q_INVOKABLE QVariantList recentPerTitle(int limit = 12, const QString &profile = QString()) const;
    // episodeStates: a season's ticks in one call — { "<episode>": { progress, watched } } for each episode of
    // (id, season) with history, from latestForEpisode(id, season, episode, profile): `watched` = isWatched() of
    // that entry; `progress` is left out when the entry has none, as in latestForEpisode's map.
    Q_INVOKABLE QVariantMap episodeStates(const QString &id, int season, const QString &profile = QString()) const;
    // revisionFor: moves whenever something a page of this title reads here may have changed — any entry of the
    // title, or which of its entries are inside recent(window, profile). A page compares it on changed() and
    // skips its rebuild when it stayed put (another title's save while the page is on screen).
    Q_INVOKABLE QString revisionFor(const QString &id, int window = 50, const QString &profile = QString()) const;

    // THE "effectively watched" rule — one place, used by the continue row, the title page's
    // «Продолжить» button and its watched ticks (and meant for the player's resume decision too).
    // An episode counts as watched once at least half of it is behind you AND either
    //   - what is left is within max(3 min, 5 % of the runtime): that is where the credits live — the
    //     old fixed 2 minutes let «Продолжить» resume a Бункер episode 2½ min before its end, i.e.
    //     inside its credits, where the auto-next card fired at once and chained into the next episode
    //     (tv_debug.log d31: s2e7 → s2e8 without the viewer choosing it); or
    //   - the position is past a KNOWN credits start (creditsMs > 0).
    Q_INVOKABLE static bool watchedAt(double positionMs, double durationMs, double creditsMs = -1);
    // The same rule over a history entry ({positionMs, durationMs, progress, creditsMs?}); an entry
    // with no duration falls back to progress >= 0.9.
    Q_INVOKABLE static bool isWatched(const QVariantMap &entry);

    // Attach a tconst learned elsewhere (the gateway's series reply, the catalog) to every entry of
    // this show that has none yet. Persisted with the next write.
    Q_INVOKABLE void rememberImdbId(const QString &id, const QString &imdbId);
    // Remember where this episode's credits begin, so the watched rule can use it. `durationMs` is the
    // length of the file the mark was measured on: only entries of THAT file (same length within
    // 2.5 s — the player's own "exact" test) take it. Another release of the episode (a torrent with a
    // recap, 5 min longer) has its credits elsewhere, and this absolute mark would declare it watched
    // minutes before its story ends. Persisted with the next write.
    Q_INVOKABLE void noteCredits(const QString &id, int season, int episode, int creditsMs,
                                 int durationMs);
    // Pull the gateway's history again and deliver everything still pending. Called on its own when
    // the gateway comes back after direct mode; safe to call any time.
    Q_INVOKABLE void sync();

    // «Убрать из «Продолжить просмотр»» (06.11.2026, the menu a long OK opens on a continue card): the title leaves the
    // row until it is watched again — a save newer than the moment it was hidden brings it back by itself. Its history
    // stays as it was (positions, the title page's watched ticks, resume). Per viewer, on this device, in
    // continue_hidden.json beside the history file; not synced (the gateway keeps positions only).
    Q_INVOKABLE QVariantMap hiddenForProfile(const QString &profile) const;
    Q_INVOKABLE void mergeHidden(const QString &profile, const QVariantMap &marks);
    Q_INVOKABLE void hideFromContinue(const QString &id, const QString &profile);
    // `row` = a recent()/recentPerTitle() map (its id and updatedMs): is that title hidden as of this row?
    Q_INVOKABLE bool isHiddenFromContinue(const QVariantMap &row, const QString &profile) const;

signals:
    void changed();
    // Alongside changed(): the title whose entry the save touched, or "" when any part of the history may have
    // changed (a sync with the gateway). For listeners that only care about some titles.
    void entryChanged(const QString &id);
    void syncedChanged();

private:
    friend struct ProgressStoreTestAccess;   // tests/progress_store: seeds and the raw map without a gateway

    // One entry of m_data, parsed once: what every reader compared field by field on each call.
    struct Row {
        QString key;
        QJsonObject obj;            // the entry as stored (empty for a value that is not an object)
        QString id, profile;
        bool idIsString = false;    // the JS pages' `r.id === tid` holds only for a string id
        int s = 0, e = 0, seq = 0;
        qint64 stamp = 0;           // stampOf(obj)
        mutable QVariantMap map;    // obj.toVariantMap(), built on first use
        mutable bool hasMap = false;
    };
    static bool rowNewer(const Row &a, const Row &b)   // newerThan() over the parsed fields
    {
        return a.stamp != b.stamp ? a.stamp > b.stamp : a.seq > b.seq;
    }
    // QJsonObject's key order, which the old walk followed: by code point. QString's operator< compares UTF-16
    // units and would put a character beyond U+FFFF (a surrogate pair) before U+E000..U+FFFF.
    struct KeyLess {
        bool operator()(QStringView a, QStringView b) const
        {
            const auto cp = [](char16_t c) { return c >= 0xE000 ? c - 0x800 : (c >= 0xD800 ? c + 0x2000 : int(c)); };
            const qsizetype n = std::min(a.size(), b.size());
            for (qsizetype i = 0; i < n; ++i)
                if (a[i] != b[i])
                    return cp(a[i].unicode()) < cp(b[i].unicode());
            return a.size() < b.size();
        }
    };
    static const QVariantMap &mapOf(const Row &r);
    static bool profileMatches(const Row &r, const QString &profile)
    {
        return profile.isEmpty() || r.profile.isEmpty() || r.profile == profile;
    }
    void putEntry(const QString &key, const QJsonObject &o);   // m_data[key] = o, and the mirror with it
    void reindex();                                            // the mirror again, after a bulk change of m_data
    const QList<const Row *> &distinct(const QString &profile) const;   // recent()'s list before the limit
    void flushToDisk();          // write what is pending now and wait for it (destruction, leaving the foreground)

    static QString keyOf(const QString &id, int s, int e, const QString &dub = "", const QString &profile = "");
    static qint64 stampOf(const QJsonObject &o);
    static bool newerThan(const QJsonObject &a, const QJsonObject &b);   // recency order of two rows
    QString filePath() const;
    QString hiddenPath() const;      // continue_hidden.json, next to filePath()
    void loadHidden();
    void saveHidden() const;
    void persist();
    void schedulePersist();          // debounced persist for bookkeeping changes (acks, learned tconsts)
    void resolveGateway();
    void seedFromGateway();          // async; merges newest-wins, then delivers what is pending
    void applySeed(const QJsonArray &arr);
    void calibrateClock(qint64 serverMs, qint64 roundTripMs);
    qint64 watchTime() const;
    void postToGateway(const QString &key);
    void flushPending();
    // The placeholder name «Гость» (Settings.h until 1.29.0) is the owner's, «Зритель»: rows filed under it
    // here move once at startup; the gateway's copies move by POST /api/progress/rename, sent after each seed
    // until it answers.
    void renameDefaultProfile();
    void postRename();
    // Redelivery / re-seed cadence. An auth refusal (the gateway wants a token this device does not
    // send yet) is retried too — it clears once the token is set — but slowly.
    static constexpr int kRetryMs = 30000;
    static constexpr int kAuthRetryMs = 120000;
    static bool isAuthRefusal(int http) { return http == 401 || http == 403; }
    // Two runtimes this close belong to the same file (PlayerScreen.qml creditsExact, Credits.h).
    static constexpr int kSameFileMs = 2500;
    void scheduleRetry(int ms = kRetryMs);
    void setSynced();
    void resyncSoon();               // the gateway holds newer copies: pull them (rate-limited)

    QJsonObject m_data;
    QHash<QString, qint64> m_hidden;     // profile + '\x01' + id -> hidden from «Продолжить» as of this stamp
    // The parsed mirror of m_data (see the class comment). std::map: QJsonObject's key order (KeyLess) — the old
    // walk's order, which decides ties between equally new rows — and stable addresses for the Row pointers below.
    std::map<QString, Row, KeyLess> m_rows;
    QHash<QString, QList<const Row *>> m_byId;   // title id -> its rows, in key order
    QHash<QString, quint64> m_idRev;             // title id -> bumped on every change to one of its rows
    quint64 m_rev = 0;                           // the counter behind m_idRev; reindex() starts a new era
    quint64 m_era = 0;
    mutable bool m_orderValid = false;
    mutable QList<const Row *> m_order;                      // every row, newest first (ties: key order)
    mutable QHash<QString, QList<const Row *>> m_distinct;  // profile -> m_order filtered, one row per episode
    std::unique_ptr<ProgressWriter> m_writer;
    bool m_dirty = false;   // in-memory changes not yet written (quiet saves)
    int m_seq = 0;
    QNetworkAccessManager *m_nam = nullptr;
    bool m_gw = false;
    QString m_gwBase;
    qint64 m_clockOffset = 0;
    qint64 m_clockBase = 0;
    QElapsedTimer m_clockElapsed;
    bool m_synced = false;
    bool m_seeding = false;
    bool m_seeded = false;               // a seed has merged the gateway's history this session
    QHash<QString, qint64> m_inflight;   // key -> updatedMs of the version being posted
    QSet<QString> m_repost;              // saved again while a post was in flight: post once it lands
    QTimer *m_retry = nullptr;           // redelivery of pending entries after a failed post
    QTimer *m_persistTimer = nullptr;
    QTimer *m_resync = nullptr;          // coalesces "applied:false" answers into one re-seed
    qint64 m_lastResyncMs = 0;
    QString m_renameFrom;                // the placeholder this device's rows left ("" = it has a name of its own)
};
