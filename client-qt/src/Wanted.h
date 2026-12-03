#pragma once
#include <QObject>
#include <QSet>
#include <QString>
#include <QVariantList>
#include <QVariantMap>
#include <QtQml/qqmlregistration.h>

class QNetworkAccessManager;
class QTimer;

// «Желаемое» — the titles no source carries, kept on the GATEWAY (server/Wanted.h) because it is one list
// for the whole house: the TV adds a title from its page, the PC picks a release and downloads it onto
// the HDD. (Not to be confused with Watchlist, «Мой список» — this device's bookmarks in QSettings.)
//
// Everything is asynchronous. The list is read on demand (refresh) and, while a screen that shows
// progress is open (`watching`), every two seconds. add/remove update the list on screen at once and
// then confirm with the gateway; a failure puts it back and says why through actionDone.
class Wanted : public QObject
{
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON
    // [{id, title, origTitle, year, type, poster, imdbId, state, release, error, progress, bytes, total,
    //   speedBps, stalledMs, files, filesDone, source}] — state: wanted | starting | downloading | done | error
    Q_PROPERTY(QVariantList items READ items NOTIFY changed)
    Q_PROPERTY(int count READ count NOTIFY changed)
    // How many are being fetched right now (starting/downloading) — the badge on «Моё».
    Q_PROPERTY(int activeCount READ activeCount NOTIFY changed)
    Q_PROPERTY(bool loaded READ loaded NOTIFY changed)            // the gateway answered at least once
    Q_PROPERTY(bool reachable READ reachable NOTIFY changed)      // …and the last ask got an answer
    Q_PROPERTY(bool hddConfigured READ hddConfigured NOTIFY changed)
    Q_PROPERTY(QString hddState READ hddState NOTIFY changed)
    Q_PROPERTY(QString hddStatusText READ hddStatusText NOTIFY changed)
    Q_PROPERTY(QString hddDir READ hddDir NOTIFY changed)
    Q_PROPERTY(double hddFreeAfterQueue MEMBER m_freeAfter NOTIFY changed)
    Q_PROPERTY(double hddReservedBytes MEMBER m_reserved NOTIFY changed)
    Q_PROPERTY(double hddFreeBytes READ hddFreeBytes NOTIFY changed)
    // A screen showing download progress is open: poll every 2 s (otherwise only on demand).
    Q_PROPERTY(bool watching READ watching WRITE setWatching NOTIFY watchingChanged)
public:
    explicit Wanted(QObject *parent = nullptr);

    QVariantList items() const { return m_items; }
    int count() const { return m_items.size(); }
    int activeCount() const;
    bool loaded() const { return m_loaded; }
    bool reachable() const { return m_reachable; }
    bool hddConfigured() const { return m_hddConfigured; }
    QString hddState() const { return m_hddState; }
    QString hddStatusText() const;
    Q_INVOKABLE void checkDisk();
    QString hddDir() const { return m_hddDir; }
    double hddFreeBytes() const { return m_hddFree; }
    bool watching() const { return m_watching; }
    void setWatching(bool on);

    Q_INVOKABLE bool has(const QString &id) const { return !id.isEmpty() && m_ids.contains(id); }
    Q_INVOKABLE QVariantMap item(const QString &id) const;   // {} when the title is not on the list
    Q_INVOKABLE void refresh();
    // `title` is a catalog title map (Catalog.title(id)) — id required; the gateway prefers its own
    // catalog's data for the same id anyway.
    Q_INVOKABLE void add(const QVariantMap &title);
    Q_INVOKABLE void remove(const QString &id);
    Q_INVOKABLE void toggle(const QVariantMap &title);
    // The releases of a listed title on the owner's indexers → releasesReady (Jackett: 10-30 s).
    Q_INVOKABLE void requestReleases(const QString &id);
    Q_INVOKABLE void download(const QString &id, const QString &link, const QString &release);
    Q_INVOKABLE void jobAction(const QString &id,const QString &action,const QString &jobId);
    Q_INVOKABLE void cancel(const QString &id);

signals:
    void changed();
    void watchingChanged();
    // status: ok | partial | stale | empty | indexer_down | not_configured | error
    void releasesReady(const QString &id, const QString &status, const QVariantList &items);
    // add/remove/download/cancel answered; message = the gateway's reason when !ok
    void actionDone(const QString &id, bool ok, const QString &message);
    // A listed title turned playable in the gateway's catalog — its download reached the HDD, or the
    // umedia film matcher found it on umedia after all: time to pull the catalog again.
    void libraryUpdated();

private:
    void post(const QString &path, const QVariantMap &body, const QString &id, bool refreshAfter);
    void adopt(const QVariantMap &reply);
    QString base() const;

    QNetworkAccessManager *m_nam = nullptr;
    QTimer *m_poll = nullptr;
    QVariantList m_items;
    QSet<QString> m_ids;
    QSet<QString> m_withSource;   // ids the gateway's catalog already plays from a source (see adopt)
    bool m_loaded = false;
    bool m_reachable = false;
    bool m_hddConfigured = false;
    QString m_hddDir;
    double m_hddFree = -1, m_freeAfter = -1, m_reserved = 0;
    QString m_scanMessage;
    QString m_hddState;
    qint64 m_lastDiskSuccess = 0;
    bool m_retryDisk = false;
    bool m_watching = false;
    bool m_inFlight = false;      // a GET /api/wanted is out: polls don't pile up behind a slow gateway
};
