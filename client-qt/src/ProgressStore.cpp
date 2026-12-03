#include "ProgressStore.h"
#include "../../core/WatchCompletion.h"
#include <QLocale>

#include "config.h"   // UMP_DEFAULT_SERVER_IP / UMP_DEFAULT_USE_GATEWAY

#include <QStandardPaths>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>
#include <QJsonDocument>
#include <QJsonArray>
#include <QSettings>
#include <QUrl>
#include <QUrlQuery>
#include <QNetworkAccessManager>
#include <QNetworkRequest>
#include <QNetworkReply>
#include "GatewayAuth.h"
#include "UmediaDirect.h"
#include <QTimer>
#include <QDebug>
#include <QSet>
#include <QGuiApplication>
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdlib>   // std::abs
#include <mutex>
#include <thread>
#include <utility>   // std::as_const

// The history file's writer (04.11.2026). persist() used to serialize the whole history and commit a QSaveFile
// (write, rename) on the GUI thread at every pause/stop/track change: 3.2 ms for 331 entries on the PC, many times
// that on the TV's CPU and flash. Now the GUI thread hands over a copy of the map (QJsonObject is implicitly
// shared: O(1), the next change detaches it) and this one thread writes it. In order, and the newest snapshot wins: one waiting
// while another is written is replaced, never queued behind it, so the file always ends up as the last state
// handed over. A plain std::thread, not a QThread: Qt for Android stops the event dispatchers of its threads when
// the app goes to the background, and this one must keep writing then. The bytes are the old ones —
// QJsonDocument::toJson(Compact) through QSaveFile.
class ProgressWriter
{
public:
    ProgressWriter() : m_thread([this] { run(); }) {}
    ~ProgressWriter()   // writes what is still waiting, then ends
    {
        {
            std::lock_guard<std::mutex> lk(m_mx);
            m_stop = true;
        }
        m_cv.notify_all();
        m_thread.join();
    }
    void submit(const QString &path, const QJsonObject &data)
    {
        {
            std::lock_guard<std::mutex> lk(m_mx);
            m_path = path;
            m_next = data;
            m_hasNext = true;
            ++m_submitted;
        }
        m_cv.notify_all();
    }
    // Until everything handed over so far is on disk (or timeoutMs passed; < 0 = no limit).
    bool flush(int timeoutMs = -1)
    {
        std::unique_lock<std::mutex> lk(m_mx);
        const quint64 want = m_submitted;
        const auto done = [&] { return m_written >= want; };
        if (timeoutMs < 0) {
            m_cv.wait(lk, done);
            return true;
        }
        return m_cv.wait_for(lk, std::chrono::milliseconds(timeoutMs), done);
    }

private:
    void run()
    {
        std::unique_lock<std::mutex> lk(m_mx);
        for (;;) {
            m_cv.wait(lk, [this] { return m_hasNext || m_stop; });
            if (!m_hasNext)
                return;
            QJsonObject data = std::move(m_next);
            m_next = QJsonObject();
            const QString path = m_path;
            const quint64 gen = m_submitted;
            m_hasNext = false;
            lk.unlock();
            write(path, data);
            data = QJsonObject();
            lk.lock();
            m_written = gen;
            m_cv.notify_all();
        }
    }
    static void write(const QString &path, const QJsonObject &data)
    {
        // QSaveFile, not QFile: it writes to a temporary file and only renames it into place on commit(),
        // so an interrupted write leaves the PREVIOUS history intact instead of a truncated JSON that
        // parses to an empty object. Plain WriteOnly truncates the live file first — on a TV that is
        // pulled from the wall rather than shut down, that is the whole watch history, silently.
        QSaveFile f(path);
        if (!f.open(QIODevice::WriteOnly)) {
            qWarning().noquote() << "ProgressStore: cannot open for writing" << path;
            return;
        }
        f.write(QJsonDocument(data).toJson(QJsonDocument::Compact));
        if (!f.commit())
            qWarning().noquote() << "ProgressStore: failed to persist" << path;
    }

    std::mutex m_mx;
    std::condition_variable m_cv;
    QString m_path;
    QJsonObject m_next;
    bool m_hasNext = false;
    bool m_stop = false;
    quint64 m_submitted = 0;
    quint64 m_written = 0;
    std::thread m_thread;   // last: started once everything above exists
};

namespace {
// Fields only this device knows (the gateway neither stores nor echoes them): carried over from the
// local entry whenever the gateway's copy of that entry is the one kept.
const char *const kClientOnly[] = {"subId", "audioDelayMs"};
// Display/identity metadata either side may hold. Merged field by field — whoever lacks it borrows
// it from the other — whichever copy of the play state wins.
const char *const kMeta[] = {"title", "poster", "year", "type", "imdbId", "creditsMs", "ep", "still"};
// The grown-up nobody named (Settings.h, KidsMode's kDefaultAdult), and the placeholder it was until 1.29.0.
const char *const kDefaultName = "Зритель";
const char *const kOldDefaultName = "Гость";
} // namespace

ProgressStore::ProgressStore(QObject *parent) : QObject(parent)
{
    resolveGateway();

    QFile f(filePath());
    if (f.open(QIODevice::ReadOnly))
        m_data = QJsonDocument::fromJson(f.readAll()).object();
    f.close();   // before any persist: Windows refuses to replace a file that is still open for reading
    reindex();
    for (const auto &[k, r] : m_rows)
        m_seq = std::max(m_seq, r.seq);
    loadHidden();
    renameDefaultProfile();

    // Leaving the foreground is the last moment the process is sure to have: Android may end it from the
    // background without running a single destructor. Whatever waits for the disk (a debounced bookkeeping write,
    // the quiet ticks of a film still open) is written now. Off Android this fires on every focus change: then
    // there is usually nothing waiting, and it costs nothing.
    if (auto *app = qobject_cast<QGuiApplication *>(QCoreApplication::instance())) {
        connect(app, &QGuiApplication::applicationStateChanged, this, [this](Qt::ApplicationState st) {
            if (st != Qt::ApplicationActive)
                flushToDisk();
        });
    }

    m_retry = new QTimer(this);
    m_retry->setSingleShot(true);
    // Until one seed has merged the gateway's history, a retry re-seeds (which delivers what is
    // pending once it lands): a failed seed at startup — the gateway busy rebuilding its catalog past
    // the 8 s budget, or refusing a token the TV does not have yet — otherwise stayed unsynced for
    // the whole session unless something happened to save a position.
    connect(m_retry, &QTimer::timeout, this, [this] {
        if (m_seeded)
            flushPending();
        else
            seedFromGateway();
    });
    m_persistTimer = new QTimer(this);
    m_persistTimer->setSingleShot(true);
    m_persistTimer->setInterval(3000);
    connect(m_persistTimer, &QTimer::timeout, this, [this] { if (!m_dirty) persist(); });

    if (!m_gw) {
        m_synced = true;
        return;
    }
    // The gateway coming back after direct mode is exactly when a device has history the gateway has
    // not seen (and vice versa): sync both ways right then, not at the next launch.
    connect(UmediaDirect::instance(), &UmediaDirect::activeChanged, this, [this] {
        if (!UmediaDirect::instance()->active())
            sync();
    });
    // Asynchronous. This used to be a nested event loop in the constructor — up to 2 s of frozen
    // first frame on every launch (whats-missing #16), to fetch data the local file mostly already
    // holds. The shelves render from the local history at once; changed() redraws them when the merge
    // lands a moment later.
    seedFromGateway();
}

ProgressStore::~ProgressStore()
{
    flushToDisk();
    m_writer.reset();   // joins the writer thread
}

// Pending = the debounced bookkeeping write (acks, learned tconsts, credits marks) or quiet playback ticks. Both
// waited for a later trigger, and both were simply lost when the process ended first (it never flushed at exit).
// Synchronous: on destruction and on leaving the foreground nothing must be left in flight. Bounded, so a stuck
// flash write cannot hold the app on its way out.
void ProgressStore::flushToDisk()
{
    if (m_dirty || (m_persistTimer && m_persistTimer->isActive())) {
        if (m_persistTimer)
            m_persistTimer->stop();
        persist();
        m_dirty = false;
    }
    if (m_writer)
        m_writer->flush(3000);
}

void ProgressStore::resolveGateway()
{
    QSettings s;
    bool use = (qgetenv("UMP_GATEWAY") == "1") || s.value("useGateway", UMP_DEFAULT_USE_GATEWAY != 0).toBool();
    QString ip = qEnvironmentVariable("UMP_SERVER_IP");
    if (ip.isEmpty())
        ip = s.value("serverIp", UMP_DEFAULT_SERVER_IP).toString();
    m_gw = use && !ip.isEmpty();
    if (m_gw) {
        m_gwBase = umpGatewayOrigin(ip);
        m_clockOffset = s.value(QStringLiteral("historyClock/") + QUrl::toPercentEncoding(m_gwBase)).toLongLong();
    }
}

qint64 ProgressStore::stampOf(const QJsonObject &o)
{
    // `updatedMs` is the name this client writes and asks the gateway to keep. The aliases are read
    // only so a gateway that chose another spelling for the same wall-clock stamp still merges right.
    for (const char *k : {"updatedMs", "updatedAtMs", "updatedAt"}) {
        const QJsonValue v = o.value(QLatin1String(k));
        if (v.isDouble() && v.toDouble() > 0)
            return static_cast<qint64>(v.toDouble());
    }
    return 0;
}

// Recency of two history rows. By the wall-clock stamp when they differ — a dated row is newer than
// an undated one, because every save since the stamp exists is dated (the gateway orders its rows the
// same way) — and by seq only between rows the stamp cannot separate. seq alone was wrong once rows
// were seeded from the gateway: a row taken from it carries the GATEWAY's arrival counter, unrelated
// to this device's, so a late-delivered older record for another dub could win the resume.
bool ProgressStore::newerThan(const QJsonObject &a, const QJsonObject &b)
{
    const qint64 sa = stampOf(a), sb = stampOf(b);
    if (sa != sb)
        return sa > sb;
    return a.value("seq").toInt() > b.value("seq").toInt();
}

QString ProgressStore::deliveryStatus(const QString &profile) const
{
    int pending = 0;
    qint64 latest = 0;
    for (auto it = m_data.constBegin(); it != m_data.constEnd(); ++it) {
        const auto row = it.value().toObject();
        if (row.value("profile").toString() != profile) continue;
        pending += row.value("pending").toBool() ? 1 : 0;
        latest = std::max(latest, row.value("ackAt").toInteger());
    }
    QString text = latest ? tr("На ПК в %1").arg(QLocale().toString(QDateTime::fromMSecsSinceEpoch(latest), QLocale::ShortFormat))
                          : tr("Сохранено на этом устройстве");
    if (pending) text += tr(" · ждут отправки: %1").arg(pending);
    return text;
}

void ProgressStore::setSynced()
{
    if (m_synced)
        return;
    m_synced = true;
    emit syncedChanged();
}

void ProgressStore::sync()
{
    seedFromGateway();
}

void ProgressStore::seedFromGateway()
{
    if (!m_gw || m_seeding)
        return;
    if (umpGatewayDown()) {
        // Nothing to wait for: the breaker already says the gateway is gone. Direct mode's probe
        // brings us back here (activeChanged) when it answers again; the retry covers a breaker that
        // opened without direct mode (directMode pinned "off").
        setSynced();
        if (!m_seeded)
            scheduleRetry();
        return;
    }
    m_seeding = true;
    if (!m_nam)
        m_nam = new QNetworkAccessManager(this);
    // Ask for THIS viewer's history, and for enough of it to be a sync rather than a snapshot of the
    // «Продолжить» row. Without ?profile= the gateway returns the newest entries across ALL viewers,
    // which the local profile filter then thins out to a handful; without ?limit= it returns 12.
    QUrl seedUrl(m_gwBase + "/api/progress");
    {
        QUrlQuery q;
        const QString prof = QSettings().value(QStringLiteral("profileName"), QString()).toString();
        if (!prof.isEmpty()) q.addQueryItem(QStringLiteral("profile"), prof);
        q.addQueryItem(QStringLiteral("limit"), QStringLiteral("1000"));
        seedUrl.setQuery(q);
    }
    QNetworkRequest sreq{seedUrl};
    applyGatewayAuth(sreq);
    sreq.setTransferTimeout(8000);
    QElapsedTimer trip;
    trip.start();
    QNetworkReply *reply = m_nam->get(sreq);
    connect(reply, &QNetworkReply::finished, this, [this, reply, trip] {
        reply->deleteLater();
        m_seeding = false;
        umpGatewayReport(umpReplyReachedGateway(reply));
        const QJsonDocument doc = reply->error() == QNetworkReply::NoError
                                      ? QJsonDocument::fromJson(reply->readAll()) : QJsonDocument();
        if (doc.isArray()) {
            calibrateClock(reply->rawHeader("X-UMP-Clock-Ms").toLongLong(), trip.elapsed());
            applySeed(doc.array());
            m_seeded = true;
            // Synced BEFORE changed(): the screens rebuilding on changed() decide by `synced` whether
            // anything is still worth asking TMDB for.
            const bool first = !m_synced;
            m_synced = true;
            emit changed();
            emit entryChanged(QString());   // any title may have changed
            if (first) emit syncedChanged();
            schedulePersist();   // keep the merged view (tconsts, episode names) for a later offline launch
            flushPending();
            postRename();
        } else {
            const int http = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            qWarning().noquote() << "ProgressStore: gateway unavailable, using local"
                                 << (http > 0 ? QStringLiteral("(HTTP %1)").arg(http) : QString());
            setSynced();
            // Try again (the retry re-seeds while m_seeded is false). An auth refusal waits longer:
            // it only clears when someone sets the token, and it must not become a 30-second poll.
            if (!m_seeded)
                scheduleRetry(isAuthRefusal(http) ? kAuthRetryMs : kRetryMs);
        }
    });
}

qint64 ProgressStore::watchTime() const
{
    return m_clockElapsed.isValid() ? m_clockBase + m_clockElapsed.elapsed()
                                    : QDateTime::currentMSecsSinceEpoch() + m_clockOffset;
}

void ProgressStore::calibrateClock(qint64 serverMs, qint64 roundTripMs)
{
    if (serverMs < 1577836800000LL || roundTripMs > 8000) return;
    m_clockBase = serverMs + roundTripMs / 2;
    m_clockElapsed.start();
    m_clockOffset = m_clockBase - QDateTime::currentMSecsSinceEpoch();
    QSettings().setValue(QStringLiteral("historyClock/") + QUrl::toPercentEncoding(m_gwBase), m_clockOffset);
    bool updated = false;
    for (auto it = m_data.begin(); it != m_data.end(); ++it) {
        auto row = it.value().toObject();
        if (!row.value("pending").toBool() || row.value("clockCalibrated").toBool() || m_inflight.contains(it.key())) continue;
        const qint64 local = row.value("localWatchMs").toInteger(stampOf(row));
        if (local <= 0) continue;
        row["updatedMs"] = std::min(m_clockBase, local + m_clockOffset);
        row["clockCalibrated"] = true;
        it.value() = row;
        updated = true;
    }
    if (updated) reindex();
}

void ProgressStore::applySeed(const QJsonArray &arr)
{
    int fromGateway = 0, keptLocal = 0;
    for (const QJsonValue &v : arr) {
        QJsonObject g = v.toObject();
        // A row the gateway still files under the placeholder this device left is the new name's: the
        // gateway's rename may not have happened yet, and an older APK elsewhere may still save under it.
        if (!m_renameFrom.isEmpty() && g.value("profile").toString() == m_renameFrom)
            g["profile"] = QString::fromUtf8(kDefaultName);
        const QString key = keyOf(g.value("id").toString(), g.value("s").toInt(), g.value("e").toInt(),
                                  g.value("dub").toString(), g.value("profile").toString());
        QJsonObject local = m_data.value(key).toObject();
        const qint64 gs = stampOf(g), ls = stampOf(local);
        const bool localPending = local.value("pending").toBool();
        // NEWEST WINS. When both copies are dated, the later one — in either direction. When the
        // gateway's is not (a gateway predating the stamp), the local copy wins only while it is
        // unacknowledged: an acknowledged local version is one the gateway already had, so a
        // different gateway copy can only have come from another device afterwards.
        bool keepLocal = false;
        if (!local.isEmpty())
            keepLocal = (gs > 0 && ls > 0) ? (ls > gs) : localPending;
        // Metadata either copy may borrow from the other — except a credits mark, which is a point on
        // one file's timeline (noteCredits) and only carries over between copies of the same length.
        const bool sameFile = std::abs(g.value("durationMs").toInt() - local.value("durationMs").toInt())
                              <= kSameFileMs;
        const auto borrows = [sameFile](const char *mk) { return sameFile || qstrcmp(mk, "creditsMs") != 0; };
        if (keepLocal) {
            for (const char *mk : kMeta)
                if (!local.contains(mk) && g.contains(mk) && borrows(mk)) local[mk] = g.value(mk);
            // The gateway holds an older copy than ours: ours must reach it (again), so queue it.
            local["pending"] = true;
            m_data[key] = local;
            m_seq = std::max(m_seq, local.value("seq").toInt());
            ++keptLocal;
            continue;
        }
        if (g.value("prefsVersion").toInt() != 1) {
            for (const char *mk : kClientOnly)
                if (!g.contains(mk) && local.contains(mk)) g[mk] = local.value(mk);
            if (local.contains("prefsVersion")) {
                g["prefsVersion"] = local["prefsVersion"];
                g["contentDelayMs"] = local["contentDelayMs"];
            }
        }
        if (local.contains("ackAt")) g["ackAt"] = local["ackAt"];
        // Display metadata is client-only too for older gateways (they store/echo only the play
        // state) — without this carry-over every seed erased it and out-of-catalog cards died.
        for (const char *mk : kMeta)
            if (!g.contains(mk) && local.contains(mk) && borrows(mk)) g[mk] = local.value(mk);
        g.remove("pending");        // the gateway's copy is by definition delivered
        m_data[key] = g;
        m_seq = std::max(m_seq, g.value("seq").toInt());
        ++fromGateway;
    }
    reindex();
    // MERGE, never replace. The gateway is the meeting point for the entries it KNOWS about — not
    // a mandate to delete the ones it did not send. It answers a bounded list, so a plain assignment
    // truncated the device's own history to that bound on every single launch, and anything watched
    // only on this TV (or older than the cut) was gone for good.
    qInfo().noquote() << "ProgressStore: seeded from gateway" << m_gwBase << "(" << fromGateway
                      << "taken," << keptLocal << "newer here," << m_data.size() << "total)";
}

// Every device that never set a name used the placeholder «Гость» — the TV, with its whole history; the
// owner is Зритель (01.11.2026). A device with a name of its own (the PC's «Зритель») has nothing to move. At
// every start, whatever is still filed under the placeholder here moves: the rows (the newer copy wins where
// the new name has the same one) and the per-show dub choices (Settings::setShowAudio). No "done" flag: a
// first write that failed (Windows refuses the rename while a scanner holds the file) is simply done again.
// The gateway's rows follow in postRename.
void ProgressStore::renameDefaultProfile()
{
    QSettings s;
    const QString from = QString::fromUtf8(kOldDefaultName), to = QString::fromUtf8(kDefaultName);
    // The grown-up's name as stored: in kids mode it waits in adultProfileName (KidsMode::enter).
    const QString key = s.value(QStringLiteral("kidsMode"), false).toBool() ? QStringLiteral("adultProfileName")
                                                                            : QStringLiteral("profileName");
    const QString own = s.value(key).toString();
    if (!own.isEmpty() && own != from)
        return;
    if (own == from)
        s.setValue(key, to);   // set to the placeholder itself: the owner's name in its place
    m_renameFrom = from;
    int moved = 0;
    QJsonObject next;
    for (auto it = m_data.constBegin(); it != m_data.constEnd(); ++it) {
        QJsonObject o = it.value().toObject();
        QString k = it.key();
        if (o.value("profile").toString() == from) {
            o["profile"] = to;
            k = keyOf(o.value("id").toString(), o.value("s").toInt(), o.value("e").toInt(),
                      o.value("dub").toString(), to);
            ++moved;
        }
        const QJsonObject have = next.value(k).toObject();
        if (have.isEmpty() || newerThan(o, have))
            next[k] = o;
    }
    if (moved > 0) {
        m_data = next;
        reindex();
        persist();
    }
    s.beginGroup(QStringLiteral("showAudio/") + from);
    QHash<QString, QVariant> dubs;
    for (const QString &k : s.allKeys())
        dubs.insert(k, s.value(k));
    s.endGroup();
    for (auto it = dubs.constBegin(); it != dubs.constEnd(); ++it) {
        const QString nk = QStringLiteral("showAudio/") + to + QLatin1Char('/') + it.key();
        if (!s.contains(nk))
            s.setValue(nk, it.value());
    }
    if (moved == 0 && dubs.isEmpty())
        return;
    s.remove(QStringLiteral("showAudio/") + from);
    s.sync();
    qInfo().noquote() << "ProgressStore: the placeholder profile is the owner's now -" << moved << "rows moved,"
                      << dubs.size() << "dub choices";
}

void ProgressStore::postRename()
{
    if (!m_gw || m_renameFrom.isEmpty()
        || QSettings().value(QStringLiteral("profileRenamedGw")).toString() == m_renameFrom)
        return;
    if (!m_nam)
        m_nam = new QNetworkAccessManager(this);
    QNetworkRequest req(QUrl(m_gwBase + "/api/progress/rename"));
    req.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
    applyGatewayAuth(req);
    req.setTransferTimeout(10000);
    const QJsonObject body{{QStringLiteral("from"), m_renameFrom}, {QStringLiteral("to"), QString::fromUtf8(kDefaultName)}};
    QNetworkReply *reply = m_nam->post(req, QJsonDocument(body).toJson(QJsonDocument::Compact));
    connect(reply, &QNetworkReply::finished, this, [this, reply] {
        reply->deleteLater();
        const int http = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (reply->error() != QNetworkReply::NoError) {
            // A gateway without the route (404), a TV in kids mode (403), the PC away: again after the next seed.
            qInfo().noquote() << "ProgressStore: the gateway has not renamed the placeholder profile yet (HTTP"
                              << http << ")";
            return;
        }
        const QJsonObject r = QJsonDocument::fromJson(reply->readAll()).object();
        QSettings().setValue(QStringLiteral("profileRenamedGw"), m_renameFrom);
        qInfo().noquote() << "ProgressStore: the gateway renamed the placeholder profile -"
                          << r.value(QStringLiteral("moved")).toInt() << "rows moved";
    });
}

void ProgressStore::postToGateway(const QString &key)
{
    if (!m_gw) return;
    if (!m_seeded) { seedFromGateway(); return; }
    // One request per entry at a time, so an older version can never overtake a newer one on the
    // wire (several connections per host: two posts of the same key could land in either order).
    if (m_inflight.contains(key)) {
        m_repost.insert(key);
        return;
    }
    QJsonObject body = m_data.value(key).toObject();
    if (body.isEmpty())
        return;
    body.remove("pending");
    body.remove("ackAt");
    body.remove("clockCalibrated");
    body.remove("localWatchMs");
    const qint64 stamp = stampOf(body);
    // The stamp goes out as a JSON INTEGER (server/ProgressSync.h reads `updatedMs` as a number of ms).
    // A double-typed QJsonValue is written in the shortest round-trip form, which is exact but may be
    // exponent notation — legal JSON, yet one more thing for every reader of the wire to get right.
    if (stamp > 0)
        body["updatedMs"] = QJsonValue(stamp);
    // `sentMs` is what makes the gateway TRUST `updatedMs` (server/ProgressSync.h): APKs before the
    // protocol post their stored rows whole, echoing the stamp a GET gave them, so a stamp without this
    // marker is dated by arrival instead. `body` is a copy: the marker never reaches m_data or the disk.
    body["sentMs"] = QJsonValue(QDateTime::currentMSecsSinceEpoch());
    if (!m_nam)
        m_nam = new QNetworkAccessManager(this);
    QNetworkRequest req(QUrl(m_gwBase + "/api/progress"));
    req.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
    applyGatewayAuth(req);
    req.setTransferTimeout(10000);
    QNetworkReply *reply = m_nam->post(req, QJsonDocument(body).toJson(QJsonDocument::Compact));
    m_inflight.insert(key, stamp);
    connect(reply, &QNetworkReply::finished, this, [this, reply, key, stamp] {
        reply->deleteLater();
        m_inflight.remove(key);
        const int http = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const bool delivered = reply->error() == QNetworkReply::NoError;
        // A 4xx other than timeout/rate-limit will never succeed as it is: drop it from the queue
        // rather than retry it forever (the entry itself stays in the local history).
        // Except an AUTH refusal (401/403): that is about the device, not the record — the PC got a
        // UMP_TOKEN before the TV was given it — and it clears the moment the token is set. Dropping
        // those lost every episode watched in between for good; they stay pending and are retried,
        // slowly (below).
        const bool authRefused = !delivered && isAuthRefusal(http);
        const bool rejected = !delivered && !authRefused && http >= 400 && http < 500 && http != 408
                              && http != 429;
        if (rejected)
            qWarning().noquote() << "ProgressStore: gateway rejected" << key << "HTTP" << http;
        if (delivered || rejected) {
            // The gateway's verdict (server/ProgressSync.h): 200 {"ok", "applied", "updatedMs"}.
            //   applied:true  — stored; `updatedMs` is the stamp it KEPT, which differs from ours when
            //                   our clock was not trusted (before 2020, or ahead of the gateway's) and it
            //                   used its arrival time instead;
            //   applied:false — it holds a NEWER copy of this record (another device, or a later save
            //                   that overtook this one): ours was delivered and lost. Re-posting would
            //                   lose again, forever; the newer copy has to come HERE instead.
            // A gateway that predates the protocol answers {"ok":true} only: that is "applied".
            const QJsonObject ans = delivered ? QJsonDocument::fromJson(reply->readAll()).object()
                                              : QJsonObject();
            const bool lost = ans.value("applied").isBool() && !ans.value("applied").toBool();
            const qint64 held = stampOf(ans);
            QJsonObject cur = m_data.value(key).toObject();
            // Only the version that was sent is acknowledged — a newer save meanwhile stays pending.
            if (cur.value("pending").toBool() && stampOf(cur) == stamp) {
                cur.remove("pending");
                if (delivered && !lost) cur["ackAt"] = QDateTime::currentMSecsSinceEpoch();
                // Take the gateway's stamp for the version it stored, so both copies of the record
                // carry the same date and the next seed sees them as equal — otherwise a device with a
                // fast clock would find its own acknowledged row "newer" than the gateway's at every
                // launch and re-deliver it. (Not for a lost post: our row keeps its own date until the
                // re-seed replaces it with the newer one.)
                if (!lost && held > 0 && held != stamp)
                    cur["updatedMs"] = QJsonValue(held);
                putEntry(key, cur);
                if (!m_dirty)
                    schedulePersist();
            }
            if (lost) {
                qInfo().noquote() << "ProgressStore: gateway holds a newer" << key << "(" << held
                                  << "vs ours" << stamp << ") - taking it on the next sync";
                resyncSoon();
            }
            if (m_repost.remove(key))
                postToGateway(key);
        } else {
            m_repost.remove(key);   // it is still pending: the retry delivers the newest version
            scheduleRetry(authRefused ? kAuthRetryMs : kRetryMs);
        }
    });
}

// Several posts can lose in one flush (a device back from a week offline): one re-seed answers them
// all. Rate-limited to one a minute, because a device whose clock runs behind another's (the gateway
// caps only clocks that run AHEAD of its own) loses EVERY save of a shared episode for as long as that
// gap lasts — each 5-second tick would otherwise pull the whole history again.
void ProgressStore::resyncSoon()
{
    if (!m_resync) {
        m_resync = new QTimer(this);
        m_resync->setSingleShot(true);
        connect(m_resync, &QTimer::timeout, this, [this] {
            m_lastResyncMs = QDateTime::currentMSecsSinceEpoch();
            seedFromGateway();
        });
    }
    if (m_resync->isActive())
        return;
    const qint64 since = QDateTime::currentMSecsSinceEpoch() - m_lastResyncMs;
    m_resync->start(since >= 60000 ? 1500 : int(60000 - since));
}

void ProgressStore::flushPending()
{
    if (!m_gw)
        return;
    if (umpGatewayDown()) {   // the breaker says it is gone: do not queue doomed requests
        scheduleRetry();
        return;
    }
    for (auto it = m_data.constBegin(); it != m_data.constEnd(); ++it)
        if (it.value().toObject().value("pending").toBool())
            postToGateway(it.key());
}

void ProgressStore::scheduleRetry(int ms)
{
    if (m_gw && !m_retry->isActive())
        m_retry->start(ms);
}

void ProgressStore::schedulePersist()
{
    m_persistTimer->start();
}

QString ProgressStore::keyOf(const QString &id, int s, int e, const QString &dub, const QString &profile)
{
    QString k = id + ":" + QString::number(s) + ":" + QString::number(e);
    if (!dub.isEmpty())
        k += ":" + dub;
    if (!profile.isEmpty())   // "p:" tag mirrors the server's keyOf so keys round-trip identically
        k += ":p:" + profile;
    return k;
}

QString ProgressStore::filePath() const
{
    // UMP_PROGRESS_FILE: a verification run of the desktop client points this at a scratch copy, so
    // it cannot touch the real history (the file is shared with the user's own desktop client).
    const QString over = qEnvironmentVariable("UMP_PROGRESS_FILE");
    if (!over.isEmpty()) {
        QDir().mkpath(QFileInfo(over).absolutePath());
        return over;
    }
    const QString dir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    QDir().mkpath(dir);
    return dir + "/progress.json";
}

// ---- «Убрать из «Продолжить»» --------------------------------------------------------------------------------
QString ProgressStore::hiddenPath() const
{
    return QFileInfo(filePath()).absolutePath() + QStringLiteral("/continue_hidden.json");
}

void ProgressStore::loadHidden()
{
    QFile f(hiddenPath());
    if (!f.open(QIODevice::ReadOnly))
        return;
    const QJsonObject o = QJsonDocument::fromJson(f.readAll()).object();
    for (auto it = o.constBegin(); it != o.constEnd(); ++it)
        if (it.value().isDouble())
            m_hidden.insert(it.key(), static_cast<qint64>(it.value().toDouble()));
}

// A few hundred bytes, written on the rare hide: straight through QSaveFile, not the history's writer thread.
void ProgressStore::saveHidden() const
{
    QJsonObject o;
    for (auto it = m_hidden.constBegin(); it != m_hidden.constEnd(); ++it)
        o.insert(it.key(), double(it.value()));
    QSaveFile f(hiddenPath());
    if (!f.open(QIODevice::WriteOnly))
        return;
    f.write(QJsonDocument(o).toJson(QJsonDocument::Compact));
    f.commit();
}

QVariantMap ProgressStore::hiddenForProfile(const QString &profile) const
{
    const auto prefix = profile + QChar(1);
    QVariantMap out;
    for (auto it = m_hidden.constBegin(); it != m_hidden.constEnd(); ++it)
        if (it.key().startsWith(prefix)) out.insert(it.key().mid(prefix.size()), it.value());
    return out;
}

void ProgressStore::mergeHidden(const QString &profile, const QVariantMap &marks)
{
    bool modified = false;
    for (auto it = marks.constBegin(); it != marks.constEnd(); ++it) {
        const auto key = profile + QChar(1) + it.key();
        const auto stamp = it.value().toLongLong();
        if (stamp > m_hidden.value(key)) { m_hidden.insert(key, stamp); modified = true; }
    }
    if (modified) { saveHidden(); emit changed(); emit entryChanged(QString()); }
}

void ProgressStore::hideFromContinue(const QString &id, const QString &profile)
{
    if (id.isEmpty())
        return;
    // As of now — and of the title's newest row, should a clock have run ahead: only a save made after this moment
    // (a newer stamp) brings the title back. A row re-stamped by the gateway's merge keeps the stamp it was saved with.
    qint64 at = watchTime();
    for (const Row *r : m_byId.value(id))
        if (profileMatches(*r, profile))
            at = std::max(at, r->stamp);
    m_hidden.insert(profile + QChar(1) + id, at);
    // Bounded: the oldest go first (a title hidden a year ago and never watched since stays out of the row anyway
    // — it has dropped out of the 60 rows the row is built from long before).
    while (m_hidden.size() > 400) {
        auto oldest = m_hidden.begin();
        for (auto it = m_hidden.begin(); it != m_hidden.end(); ++it)
            if (it.value() < oldest.value())
                oldest = it;
        m_hidden.erase(oldest);
    }
    saveHidden();
    qInfo().noquote() << "ProgressStore: hidden from «Продолжить»:" << id;
    emit changed();
    emit entryChanged(id);
}

bool ProgressStore::isHiddenFromContinue(const QVariantMap &row, const QString &profile) const
{
    if (m_hidden.isEmpty())
        return false;
    const auto it = m_hidden.constFind(profile + QChar(1) + row.value(QStringLiteral("id")).toString());
    if (it == m_hidden.constEnd())
        return false;
    qint64 stamp = 0;
    for (const char *k : {"updatedMs", "updatedAtMs", "updatedAt"}) {   // stampOf()'s names
        const double v = row.value(QLatin1String(k)).toDouble();
        if (v > 0) { stamp = static_cast<qint64>(v); break; }
    }
    return stamp <= it.value();
}

// Hands the current history to the writer thread (ProgressWriter, top of this file): the serialization and the
// QSaveFile commit no longer run here.
void ProgressStore::persist()
{
    if (!m_writer)
        m_writer = std::make_unique<ProgressWriter>();
    m_writer->submit(filePath(), m_data);
}

// ---- the parsed mirror of m_data ----------------------------------------------------------------------------
// Every field is read exactly as the old per-call walk read it (toString/toInt on whatever the value is), so a
// row with a missing or odd field matches, sorts and ties as it did — including a value that is not an object.

const QVariantMap &ProgressStore::mapOf(const Row &r)
{
    if (!r.hasMap) {
        r.map = r.obj.toVariantMap();
        r.hasMap = true;
    }
    return r.map;
}

void ProgressStore::reindex()
{
    m_rows.clear();
    m_byId.clear();
    m_idRev.clear();
    ++m_era;   // every revisionFor() changes: any row may differ now
    for (auto it = m_data.constBegin(); it != m_data.constEnd(); ++it) {
        const QString key = it.key();
        Row &r = m_rows[key];
        r.key = key;
        r.obj = it.value().toObject();
        const QJsonValue id = r.obj.value("id");
        r.id = id.toString();
        r.idIsString = id.isString();
        r.profile = r.obj.value("profile").toString();
        r.s = r.obj.value("s").toInt();
        r.e = r.obj.value("e").toInt();
        r.seq = r.obj.value("seq").toInt();
        r.stamp = stampOf(r.obj);
    }
    // In key order (m_rows'), so a title's list is too.
    for (const auto &[k, r] : m_rows)
        m_byId[r.id].append(&r);
    m_orderValid = false;
}

void ProgressStore::putEntry(const QString &key, const QJsonObject &o)
{
    m_data[key] = o;
    auto [it, fresh] = m_rows.try_emplace(key);
    Row &r = it->second;
    const QJsonValue idv = o.value("id");
    const QString id = idv.toString();
    if (!fresh && r.id != id) {   // the key now holds another title's row: off the old title's list
        QList<const Row *> &old = m_byId[r.id];
        old.removeOne(&r);
        if (old.isEmpty())
            m_byId.remove(r.id);
        m_idRev[r.id] = ++m_rev;
    }
    QList<const Row *> &list = m_byId[id];
    if (fresh || r.id != id) {
        const auto at = std::lower_bound(list.begin(), list.end(), key,
                                         [](const Row *a, const QString &k) { return KeyLess()(a->key, k); });
        list.insert(at, &r);
    }
    r.key = key;
    r.obj = o;
    r.id = id;
    r.idIsString = idv.isString();
    r.profile = o.value("profile").toString();
    r.s = o.value("s").toInt();
    r.e = o.value("e").toInt();
    r.seq = o.value("seq").toInt();
    r.stamp = stampOf(o);
    r.map = QVariantMap();
    r.hasMap = false;
    m_idRev[id] = ++m_rev;
    m_orderValid = false;
}

// recent()'s working list for a viewer: every row newest first (the old stable sort over the key-ordered walk,
// so equal rows keep key order), other viewers' rows out, then one row per (id, s, e) — the first, i.e. newest.
// Cached until the next change.
const QList<const ProgressStore::Row *> &ProgressStore::distinct(const QString &profile) const
{
    if (!m_orderValid) {
        m_order.clear();
        m_order.reserve(int(m_rows.size()));
        for (const auto &[k, r] : m_rows)
            m_order.append(&r);
        std::stable_sort(m_order.begin(), m_order.end(),
                         [](const Row *a, const Row *b) { return rowNewer(*a, *b); });
        m_distinct.clear();
        m_orderValid = true;
    }
    auto hit = m_distinct.constFind(profile);
    if (hit != m_distinct.constEnd())
        return *hit;
    QList<const Row *> out;
    QSet<QString> seen;   // "id:s:e" — the old dedupe key (s and e are numbers, so it cannot collide)
    for (const Row *r : std::as_const(m_order)) {
        if (!profileMatches(*r, profile))
            continue;
        const QString ep = r->id + ':' + QString::number(r->s) + ':' + QString::number(r->e);
        if (seen.contains(ep))
            continue;
        seen.insert(ep);
        out.append(r);
    }
    return *m_distinct.insert(profile, out);
}

void ProgressStore::save(const QString &id, int season, int episode, int positionMs, int durationMs,
                         const QString &dub, const QString &profile, const QString &subId, int audioDelayMs,
                         const QString &title, const QString &poster, int year, const QString &type,
                         bool quiet, const QString &imdbId, int contentDelayMs)
{
    if (id.isEmpty() || durationMs <= 0)
        return;
    const QString key = keyOf(id, season, episode, dub, profile);
    // MERGE over whatever this entry already holds instead of replacing it. The display metadata
    // below is only known to the caller when the catalog knows the title, and a plain replace erased
    // it whenever it didn't: a series opened from search (a umedia ref that lives outside the
    // catalog — «Сверхъестественное») vanished from «Продолжить просмотр» the moment the player was
    // closed, because the row can only render such an entry from its stored title/poster and the
    // closing save wrote them away. Relaunching reseeded them from the gateway, which is exactly why
    // it "came back only after a full restart".
    QJsonObject e = m_data.value(key).toObject();
    e["id"] = id;
    e["s"] = season;
    e["e"] = episode;
    e["dub"] = dub;
    if (!profile.isEmpty()) e["profile"] = profile;
    // A/V prefs are authoritative on every save (empty/0 means "off", not "unknown"), so they are
    // cleared rather than carried over — otherwise turning subtitles off or zeroing the audio delay
    // could never be persisted.
    if (contentDelayMs >= -10000 && contentDelayMs <= 10000) {
        e["prefsVersion"] = 1;
        e["contentDelayMs"] = contentDelayMs;
    }
    if (!subId.isEmpty())   e["subId"] = subId;          // remembered subtitle track (by lang/name)
    else                    e.remove("subId");
    if (audioDelayMs != 0)  e["audioDelayMs"] = audioDelayMs;
    else                    e.remove("audioDelayMs");
    // Display metadata is best-effort: empty means "the caller doesn't know", so keep what we had.
    if (!title.isEmpty())   e["title"] = title;          // display metadata for out-of-catalog ids
    if (!poster.isEmpty())  e["poster"] = poster;        // (see the header comment on save)
    if (year != 0)          e["year"] = year;
    if (!type.isEmpty())    e["type"] = type;
    // The tconst: the caller's if it has one, else whatever this show's other entries learned (the
    // gateway's seed, the series reply) — a brand-new episode entry must not start out anonymous.
    if (!imdbId.isEmpty()) {
        e["imdbId"] = imdbId;
    } else if (e.value("imdbId").toString().isEmpty()) {
        for (const Row *r : m_byId.value(id)) {   // this title's rows, in the key order the old walk had
            if (!r->obj.value("imdbId").toString().isEmpty()) {
                e["imdbId"] = r->obj.value("imdbId");
                break;
            }
        }
    }
    // A credits mark is a point on ONE file's timeline (noteCredits). The same key saved from a file
    // of another length (umedia swapped the release, another engine measured it differently) must not
    // keep it: it would call this file watched at a moment that means nothing here.
    if (e.contains("creditsMs")) {
        const int was = e.value("durationMs").toInt();
        if (was > 0 && std::abs(was - durationMs) > kSameFileMs)
            e.remove("creditsMs");
    }
    e["positionMs"] = positionMs;
    e["durationMs"] = durationMs;
    e["progress"] = double(positionMs) / double(durationMs);
    e["seq"] = ++m_seq;
    // The wall clock of THIS version — what the newest-wins merge compares, here and on the gateway.
    // (seq is a per-store counter: the gateway's and this device's are unrelated numbers.)
    e["updatedMs"] = watchTime();
    if (m_gw) {
        e["localWatchMs"] = QDateTime::currentMSecsSinceEpoch();
        e["clockCalibrated"] = m_clockElapsed.isValid();
        e["pending"] = true;    // until the gateway acknowledges this version
    }
    putEntry(key, e);
    if (quiet) {
        m_dirty = true;         // flushed by the next non-quiet save (pause/stop/end/next/destroy)
    } else {
        persist();              // on the writer thread
        m_dirty = false;
        emit changed();
        emit entryChanged(id);
    }
    // Sync to the PC-gateway (no-op without one). While the breaker says it is gone, do not even try:
    // the entry stays pending and is delivered by the retry / the gateway's return.
    if (!m_gw)
        return;
    if (umpGatewayDown())
        scheduleRetry();
    else
        postToGateway(key);
}

QVariantMap ProgressStore::get(const QString &id, int season, int episode, const QString &dub,
                               const QString &profile) const
{
    const auto it = m_rows.find(keyOf(id, season, episode, dub, profile));
    return it == m_rows.end() ? QVariantMap() : mapOf(it->second);
}

// The newest of this episode's rows (any dub) the viewer may see. Ties keep the first in key order, and an
// empty row never stays the pick — the old walk's `best.isEmpty() || newerThan(o, best)`.
QVariantMap ProgressStore::latestForEpisode(const QString &id, int season, int episode,
                                            const QString &profile) const
{
    const Row *best = nullptr;
    for (const Row *r : m_byId.value(id)) {
        if (r->s != season || r->e != episode || !profileMatches(*r, profile))
            continue;
        if (!best || best->obj.isEmpty() || rowNewer(*r, *best))
            best = r;
    }
    return best ? mapOf(*best) : QVariantMap();
}

QVariantList ProgressStore::recent(int limit, const QString &profile) const
{
    // Same profile rule latestForEpisode uses: a non-empty profile hides OTHER viewers' history,
    // while entries written before profiles existed carry no profile field and still count, so
    // old history is not silently dropped. Without this the «Продолжить» row mixed viewers.
    // COLLAPSE dub variants BEFORE applying the limit. History is keyed per soundtrack, so one
    // episode watched with «umedia», «Track 1» and «Track 2» is three entries — and the caller then
    // deduplicates, ending up with a third of the cards it asked for. Newest-first order means the
    // first entry seen for an (id, s, e) is the one to keep. (Both done once per change: distinct().)
    QVariantList out;
    if (limit <= 0)
        return out;
    const QList<const Row *> &rows = distinct(profile);
    const int n = std::min<qsizetype>(limit, rows.size());
    out.reserve(n);
    for (int i = 0; i < n; ++i)
        out.append(mapOf(*rows[i]));
    return out;
}

QVariantList ProgressStore::recentFor(const QString &id, int limit, const QString &profile) const
{
    QVariantList out;
    if (limit <= 0)
        return out;
    const QList<const Row *> &rows = distinct(profile);
    const int n = std::min<qsizetype>(limit, rows.size());
    for (int i = 0; i < n; ++i)
        if (rows[i]->idIsString && rows[i]->id == id)   // as the pages' `r.id === tid`
            out.append(mapOf(*rows[i]));
    return out;
}

QVariantList ProgressStore::recentPerTitle(int limit, const QString &profile) const
{
    QVariantList out;
    if (limit <= 0)
        return out;
    const QList<const Row *> &rows = distinct(profile);
    const int n = std::min<qsizetype>(limit, rows.size());
    QSet<QString> seen;
    for (int i = 0; i < n; ++i) {
        if (seen.contains(rows[i]->id))
            continue;
        seen.insert(rows[i]->id);
        out.append(mapOf(*rows[i]));
    }
    return out;
}

QVariantMap ProgressStore::episodeStates(const QString &id, int season, const QString &profile) const
{
    // latestForEpisode for every episode of the season at once: the newest visible row per episode number.
    QHash<int, const Row *> best;
    QList<int> order;
    for (const Row *r : m_byId.value(id)) {
        if (r->s != season || !profileMatches(*r, profile))
            continue;
        auto it = best.find(r->e);
        if (it == best.end()) {
            best.insert(r->e, r);
            order.append(r->e);
        } else if ((*it)->obj.isEmpty() || rowNewer(*r, **it)) {
            *it = r;
        }
    }
    QVariantMap out;
    for (int e : std::as_const(order)) {
        const QVariantMap &m = mapOf(*best.value(e));
        QVariantMap st;
        const auto p = m.constFind(QStringLiteral("progress"));
        if (p != m.constEnd())
            st.insert(QStringLiteral("progress"), *p);
        st.insert(QStringLiteral("watched"), isWatched(m));
        out.insert(QString::number(e), st);
    }
    return out;
}

QString ProgressStore::revisionFor(const QString &id, int window, const QString &profile) const
{
    // The era (a sync or a rename re-reads everything), this title's own change counter, and which of its rows
    // sit inside the window — another title's save moves the window, and a row of this one can drop out of it.
    QString sig = QString::number(m_era) + QLatin1Char('.') + QString::number(m_idRev.value(id)) + QLatin1Char('@')
                  + profile;
    const QList<const Row *> &rows = distinct(profile);
    const int n = std::min<qsizetype>(std::max(window, 0), rows.size());
    for (int i = 0; i < n; ++i)
        if (rows[i]->idIsString && rows[i]->id == id) {
            sig += QLatin1Char('|');
            sig += rows[i]->key;
        }
    return sig;
}

bool ProgressStore::watchedAt(double positionMs, double durationMs, double creditsMs)
{
    return ump::watchedAt(positionMs, durationMs, creditsMs);
}

bool ProgressStore::isWatched(const QVariantMap &entry)
{
    const double dur = entry.value(QStringLiteral("durationMs")).toDouble();
    if (dur <= 0)   // legacy entry with no runtime: the ratio is all there is
        return entry.value(QStringLiteral("progress")).toDouble() >= 0.9;
    const QVariant cr = entry.value(QStringLiteral("creditsMs"));
    return watchedAt(entry.value(QStringLiteral("positionMs")).toDouble(), dur,
                     cr.isValid() ? cr.toDouble() : -1.0);
}

void ProgressStore::rememberImdbId(const QString &id, const QString &imdbId)
{
    if (id.isEmpty() || imdbId.isEmpty())
        return;
    bool touched = false;
    const QList<const Row *> rows = m_byId.value(id);   // a copy: putEntry() below keeps the list as it is anyway
    for (const Row *r : rows) {
        if (!r->obj.value("imdbId").toString().isEmpty())
            continue;
        QJsonObject o = r->obj;
        o["imdbId"] = imdbId;
        putEntry(r->key, o);
        touched = true;
    }
    if (touched && !m_dirty)
        schedulePersist();
}

void ProgressStore::noteCredits(const QString &id, int season, int episode, int creditsMs,
                                int durationMs)
{
    if (id.isEmpty() || creditsMs <= 0 || durationMs <= 0)
        return;
    bool touched = false;
    const QList<const Row *> rows = m_byId.value(id);
    for (const Row *r : rows) {
        if (r->s != season || r->e != episode || r->obj.value("creditsMs").toInt() == creditsMs)
            continue;
        // Same file only (see the header). An entry with no runtime gains nothing from the mark
        // either: isWatched() judges it by its progress ratio.
        const int entryDur = r->obj.value("durationMs").toInt();
        if (entryDur <= 0 || std::abs(entryDur - durationMs) > kSameFileMs)
            continue;
        QJsonObject o = r->obj;
        o["creditsMs"] = creditsMs;
        putEntry(r->key, o);
        touched = true;
    }
    if (touched && !m_dirty)
        schedulePersist();
}
