#include "KidsMode.h"
#include <QUuid>
#include <QUrlQuery>

#include "GatewayAuth.h"
#include "VoiceKids.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QStringList>
#include <QTimer>
#include <QUrl>
#include <QtGlobal>

#include <limits>

#ifdef Q_OS_ANDROID
#include <QJniObject>
#include <QtCore/qnativeinterface.h>
#endif

namespace {

constexpr int kTimeoutMs = 5000;
// Settings.h's default for a profileName nobody ever set.
const char *const kDefaultAdult = "Зритель";

QNetworkRequest gatewayRequest(const QString &path)
{
    QNetworkRequest req(QUrl(umpGatewayBase() + path));
    applyGatewayAuth(req);
    req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    req.setTransferTimeout(kTimeoutMs);
    return req;
}

} // namespace

bool KidsMode::activeNow()
{
    return umpSetting(QStringLiteral("kidsMode"), false).toBool();
}

KidsMode::KidsMode(QObject *parent) : QObject(parent)
{
    m_nam = new QNetworkAccessManager(this);
    refresh();
    m_tick = new QTimer(this);
    m_tick->setInterval(30 * 1000);
    connect(m_tick, &QTimer::timeout, this, &KidsMode::tick);
    // Every minute: the gateway's count (another device may have ticked) and bedtime by this clock; and
    // this TV's mode for Home Assistant's switch, in or out of kids mode.
    m_status = new QTimer(this);
    m_status->setInterval(60 * 1000);
    connect(m_status, &QTimer::timeout, this, [this] {
        autoMinute();
        reportMode();
        if (active()) refreshTime();
        else recompute();
        // What the child may ask for: the catalog changes now and then; after a failure, soon.
        if (active() && QDateTime::currentMSecsSinceEpoch() - m_askableAt > (m_askable.isEmpty() ? 2 : 30) * 60 * 1000LL)
            loadAskable();
    });
    m_status->start();
    m_breakTick = new QTimer(this);
    m_breakTick->setInterval(5 * 1000);
    connect(m_breakTick, &QTimer::timeout, this, &KidsMode::recompute);
    connect(this, &KidsMode::activeChanged, this, [this] {
        tellGuard();
        reportMode();
        if (active()) { refreshTime(); loadAskable(); }
        else { setWatching(false); emit timeChanged(); }
        emit asksChanged();   // answer is kids mode's only
    });
    recompute();
    auto *delivery = new QTimer(this);
    delivery->setInterval(30000);
    connect(delivery, &QTimer::timeout, this, &KidsMode::flushIntervals);
    delivery->start();
    QTimer::singleShot(3000, this, [this] { flushIntervals(); reportMode(); if (active()) { refreshTime(); loadAskable(); } });
    // The remote's «Домой»: the guard learns the mode now (it outlives the app), and whether it is on is asked
    // again each time the app comes back — from the TV's settings, say.
    tellGuard();
    refreshGuard();
    // …and «Сам включается»: the app in front again after a while away is the TV turned on anew.
    connect(qGuiApp, &QGuiApplication::applicationStateChanged, this, [this](Qt::ApplicationState s) {
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        if (s == Qt::ApplicationActive) {
            refreshGuard();
            if (m_awaySince > 0) {
                const qint64 away = now - m_awaySince;
                m_awaySince = 0;
                autoWake(away);
            }
            stampSeen(now, false);
        } else if (m_awaySince == 0) {
            m_awaySince = now;
            stampSeen(now, true);
        }
    });
    // A clean quit in front (the desktop's own, Updater::restart there): the exact moment, on disk.
    connect(qGuiApp, &QCoreApplication::aboutToQuit, this, [this] {
        if (qGuiApp->applicationState() == Qt::ApplicationActive)
            stampSeen(QDateTime::currentMSecsSinceEpoch(), true);
    });
    // A start: away since the app was last seen in front. After the constructor, so that Main.qml hears the change.
    QTimer::singleShot(0, this, [this] {
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        const qint64 seen = m_s.value(QStringLiteral("kidsSeenAt"), 0).toLongLong();
        autoWake(seen > 0 && seen <= now ? now - seen : std::numeric_limits<qint64>::max());
        stampSeen(now, false);
    });
    // The lists as last seen (the videos are asked for again by the kids screen).
    const QJsonObject kept = QJsonDocument::fromJson(m_s.value(QStringLiteral("kidsMedia")).toByteArray()).object();
    m_channels = kept.value(QStringLiteral("channels")).toArray().toVariantList();
    m_songs = kept.value(QStringLiteral("songs")).toArray().toVariantList();
}

// ---- screen time ---------------------------------------------------------------------------------

namespace {
int minuteOf(const QString &hhmm, int fallback)
{
    const QStringList p = hhmm.split(QLatin1Char(':'));
    bool a = false, b = false;
    const int h = p.value(0).toInt(&a), m = p.value(1).toInt(&b);
    return (a && b && h >= 0 && h < 24 && m >= 0 && m < 60) ? h * 60 + m : fallback;
}
} // namespace

void KidsMode::rollDay()
{
    const QString today = QDate::currentDate().toString(Qt::ISODate);
    if (m_s.value(QStringLiteral("kidsTimeDate")).toString() == today)
        return;
    m_s.setValue(QStringLiteral("kidsTimeDate"), today);
    m_s.setValue(QStringLiteral("kidsTimeLocalSec"), 0);
    m_s.setValue(QStringLiteral("kidsBonusMin"), 0);
    m_gwWatchedSec = 0;
}

void KidsMode::recompute()
{
    rollDay();
    const QDateTime now = QDateTime::currentDateTime();
    const bool weekend = now.date().dayOfWeek() >= 6;   // Qt: 1 = Monday … 7 = Sunday
    const int baseMin = weekend ? m_s.value(QStringLiteral("kidsWeekendMin"), 90).toInt()
                                : m_s.value(QStringLiteral("kidsWeekdayMin"), 60).toInt();
    const int limitSec = (baseMin + m_s.value(QStringLiteral("kidsBonusMin"), 0).toInt()) * 60;
    // The gateway's count and this TV's own — the larger: the PC may have been off for a while, and the
    // gateway may have heard from another device.
    const int watched = qMax(m_gwWatchedSec, m_s.value(QStringLiteral("kidsTimeLocalSec"), 0).toInt());
    const int from = minuteOf(bedFrom(), 20 * 60), to = minuteOf(bedTo(), 7 * 60 + 30);
    const int mod = now.time().hour() * 60 + now.time().minute();
    const bool bed = from != to && (from < to ? (mod >= from && mod < to) : (mod >= from || mod < to));
    const int left = qMax(0, limitSec - watched);
    // A break after a row of episodes: until kidsBreakUntil, by this clock (the TV keeps it, not the gateway).
    const qint64 breakUntil = m_s.value(QStringLiteral("kidsBreakUntil"), 0).toLongLong();
    const qint64 nowMs = now.toMSecsSinceEpoch();
    const int breakLeft = breakUntil > nowMs ? int((breakUntil - nowMs + 999) / 1000) : 0;
    if (breakLeft > 0 && active()) { if (!m_breakTick->isActive()) m_breakTick->start(); }
    else m_breakTick->stop();
    const QString st = bed ? QStringLiteral("bed") : left <= 0 ? QStringLiteral("over")
                     : breakLeft > 0 ? QStringLiteral("break")
                     : left <= 300 ? QStringLiteral("warn") : QStringLiteral("ok");
    if (st == m_timeState && left == m_leftSec && watched == m_watchedSec && breakLeft == m_breakLeftSec)
        return;
    if (st != m_timeState && m_timeState == QLatin1String("break"))
        qInfo().noquote() << "KidsMode: the break is over";
    m_timeState = st;
    m_leftSec = left;
    m_watchedSec = watched;
    m_breakLeftSec = breakLeft;
    emit timeChanged();
}

bool KidsMode::blocked() const
{
    const QString st = timeState();
    return st == QLatin1String("bed") || st == QLatin1String("over") || st == QLatin1String("break");
}

void KidsMode::takeLimits(const QJsonObject &s)
{
    if (s.contains(QStringLiteral("weekdayMin"))) m_s.setValue(QStringLiteral("kidsWeekdayMin"), s.value(QStringLiteral("weekdayMin")).toInt());
    if (s.contains(QStringLiteral("weekendMin"))) m_s.setValue(QStringLiteral("kidsWeekendMin"), s.value(QStringLiteral("weekendMin")).toInt());
    if (s.contains(QStringLiteral("bedFrom"))) m_s.setValue(QStringLiteral("kidsBedFrom"), s.value(QStringLiteral("bedFrom")).toString());
    if (s.contains(QStringLiteral("bedTo"))) m_s.setValue(QStringLiteral("kidsBedTo"), s.value(QStringLiteral("bedTo")).toString());
    if (s.contains(QStringLiteral("inRow"))) m_s.setValue(QStringLiteral("kidsInRowMax"), s.value(QStringLiteral("inRow")).toInt());
    if (s.contains(QStringLiteral("breakMin"))) m_s.setValue(QStringLiteral("kidsBreakMin"), s.value(QStringLiteral("breakMin")).toInt());
    // The schedule. A new one is not its window opening: whoever set it is at the TV right now.
    const QString autoWas = autoText();
    if (s.value(QStringLiteral("auto")).isString()) m_s.setValue(QStringLiteral("kidsAuto"), s.value(QStringLiteral("auto")).toString());
    if (s.value(QStringLiteral("autoFrom")).isString()) m_s.setValue(QStringLiteral("kidsAutoFrom"), s.value(QStringLiteral("autoFrom")).toString());
    if (s.value(QStringLiteral("autoTo")).isString()) m_s.setValue(QStringLiteral("kidsAutoTo"), s.value(QStringLiteral("autoTo")).toString());
    if (autoText() != autoWas) {
        m_autoInside = inAutoWindow(QDateTime::currentDateTime());
        qInfo().noquote() << "KidsMode: turns itself on" << (autoText().isEmpty() ? QStringLiteral("never") : autoText());
        // …unless the TV has just been turned on and the schedule, set on another device meanwhile, came a moment late.
        if (m_wokeAt > 0 && QDateTime::currentMSecsSinceEpoch() - m_wokeAt < 60 * 1000)
            autoTry("the schedule came as the TV was turned on");
    }
}

// ---- «Сам включается» ------------------------------------------------------------------------------------

namespace {
// How long away counts as the TV turned on anew (UMP_KIDS_AWAY_S, seconds: a verification run cannot wait 10 minutes).
qint64 autoAwayMs()
{
    bool ok = false;
    const int s = qEnvironmentVariableIntValue("UMP_KIDS_AWAY_S", &ok);
    return (ok && s >= 0) ? qint64(s) * 1000 : qint64(10) * 60 * 1000;
}
} // namespace

bool KidsMode::autoHere() const
{
#ifdef Q_OS_ANDROID
    return true;
#else
    return qEnvironmentVariableIntValue("UMP_KIDS_AUTO") == 1;   // a verification run: the PC's own app never
#endif
}

bool KidsMode::inAutoWindow(const QDateTime &now) const
{
    const QString days = m_s.value(QStringLiteral("kidsAuto"), QStringLiteral("off")).toString();
    const int dow = now.date().dayOfWeek();   // 1 = Monday … 7 = Sunday
    if (!(days == QLatin1String("daily") || (days == QLatin1String("weekdays") && dow <= 5)
          || (days == QLatin1String("weekends") && dow >= 6)))
        return false;
    const int from = minuteOf(m_s.value(QStringLiteral("kidsAutoFrom"), QStringLiteral("15:00")).toString(), 15 * 60);
    const int to = minuteOf(m_s.value(QStringLiteral("kidsAutoTo"), QStringLiteral("19:00")).toString(), 19 * 60);
    const int mod = now.time().hour() * 60 + now.time().minute();
    return from < to && mod >= from && mod < to;
}

QString KidsMode::autoText() const
{
    const QString days = m_s.value(QStringLiteral("kidsAuto"), QStringLiteral("off")).toString();
    const char *d = days == QLatin1String("weekdays") ? "по будням" : days == QLatin1String("daily") ? "каждый день"
                  : days == QLatin1String("weekends") ? "по выходным" : nullptr;
    if (!d)
        return QString();
    return QStringLiteral("%1 %2–%3").arg(QString::fromUtf8(d),
                                         m_s.value(QStringLiteral("kidsAutoFrom"), QStringLiteral("15:00")).toString(),
                                         m_s.value(QStringLiteral("kidsAutoTo"), QStringLiteral("19:00")).toString());
}

void KidsMode::setInUse(bool on)
{
    if (on == m_inUse)
        return;
    m_inUse = on;
    emit inUseChanged();
}

void KidsMode::autoWake(qint64 awayMs)
{
    m_autoInside = inAutoWindow(QDateTime::currentDateTime());
    // A restart, or a short trip to another app: the same people at the TV.
    if (awayMs < autoAwayMs())
        return;
    m_wokeAt = QDateTime::currentMSecsSinceEpoch();
    autoTry("the TV is on again");
}

void KidsMode::stampSeen(qint64 now, bool sync)
{
    m_seenStampAt = now;
    m_s.setValue(QStringLiteral("kidsSeenAt"), now);
    if (sync)
        m_s.sync();
}

void KidsMode::autoMinute()
{
    const bool was = m_autoInside;
    m_autoInside = inAutoWindow(QDateTime::currentDateTime());
    // kidsSeenAt answers one question only, a start's «how long was the app away?» (autoWake): under
    // autoAwayMs a restart, past it the TV turned on anew. Leaving the front stamps it exactly and syncs; this
    // keeps it fresh for an app that ends IN front — a crash, «Перезапустить» (UmpActivity.restart exits the
    // process with no state change) — where nothing else would. It used to be every minute: a rewrite of the
    // whole settings file on the GUI thread, all day (perf audit P10). Every 5 minutes (half the threshold when
    // UMP_KIDS_AWAY_S makes it shorter) keeps the guarantee: a stamp at most 6 minutes old (5 + this minute's
    // tick) plus a restart's seconds stays under the 10, so a restart is still never taken for the TV turned on
    // anew. A clock set back (NTP after boot) restamps at once: a stamp in the future reads as away forever.
    if (qGuiApp->applicationState() == Qt::ApplicationActive) {
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        const qint64 every = qMin(qint64(5) * 60 * 1000, autoAwayMs() / 2);
        if (now - m_seenStampAt >= every || now < m_seenStampAt)
            stampSeen(now, false);
    }
    if (!m_autoInside || was || active() || !autoHere())
        return;
    // The window opened just now. Someone at the TV — a film, the remote a moment ago — keeps it; the mode comes
    // when the TV is turned on anew.
    if (m_inUse) {
        qInfo().noquote() << "KidsMode: the schedule's window opened while the TV is in use — left as it is";
        return;
    }
    autoTry("the schedule's window opened");
}

void KidsMode::autoTry(const char *why)
{
    if (!m_autoInside || active() || !autoHere() || !configured() || kidsName().isEmpty())
        return;
    qInfo().noquote() << QStringLiteral("KidsMode: on by the schedule (%1): %2").arg(autoText(), QLatin1String(why));
    enter();
    if (active())
        emit autoEntered(autoText());
}

// ---- the row of episodes and the break (mockup 7) --------------------------------------------------------

QString KidsMode::breakLeftText() const
{
    const int m = (breakLeftSec() + 59) / 60;
    if (m <= 1)
        return QStringLiteral("через минуту");
    const int m10 = m % 10, m100 = m % 100;
    const char *word = (m10 == 1 && m100 != 11) ? "минуту"
                     : (m10 >= 2 && m10 <= 4 && (m100 < 12 || m100 > 14)) ? "минуты" : "минут";
    return QStringLiteral("через %1 %2").arg(m).arg(QString::fromUtf8(word));
}

bool KidsMode::rowFull() const
{
    const int n = inRow();
    return n > 0 && m_s.value(QStringLiteral("kidsRowCount"), 0).toInt() >= n;
}

void KidsMode::clearRow()
{
    m_s.setValue(QStringLiteral("kidsRowCount"), 0);
    m_s.remove(QStringLiteral("kidsRowKey"));
}

void KidsMode::rollRow()
{
    // Nothing played in kids mode for as long as a break: that was the rest, the row starts again.
    if (m_tick->isActive())
        return;
    const qint64 at = m_s.value(QStringLiteral("kidsRowAt"), 0).toLongLong();
    if (QDateTime::currentMSecsSinceEpoch() - at < qint64(breakMin()) * 60 * 1000)
        return;
    if (m_s.value(QStringLiteral("kidsRowCount"), 0).toInt() == 0)
        return;
    clearRow();
    emit rowChanged();
}

QVariantMap KidsMode::blocksForTitle(const QString &id)
{
    return umpSetting(QStringLiteral("kidsEpisodeBlocks")).toMap().value(id).toMap();
}

bool KidsMode::episodeAllowed(const QString &id,int season,int episode) const
{
    const auto flags = blocksForTitle(id);
    return !flags.value(QString::number(season)+":"+QString::number(episode),false).toBool();
}

QString KidsMode::beginViewing(const QString &id,int season,int episode)
{
    if (!active()) return {};
    const auto previous=m_s.value("kidsCurrentViewing").toMap();
    const auto pid=m_s.value("kidsId").toString();
    if (!previous.isEmpty()) {
        if (previous.value("profile")==pid && previous.value("id")==id && previous.value("s")==season &&
            previous.value("e")==episode && !previous.value("started").toBool()) return previous.value("session").toString();
        viewingEvent(previous.value("session").toString(),QStringLiteral("closed"));
    }
    const auto session=QUuid::createUuid().toString(QUuid::WithoutBraces);
    m_s.setValue("kidsCurrentViewing",QVariantMap{{"id",id},{"s",season},{"e",episode},{"session",session},{"profile",pid}});
    m_s.sync();
    return session;
}

void KidsMode::viewingEvent(const QString &session,const QString &event)
{
    auto current=m_s.value("kidsCurrentViewing").toMap();
    if (session.isEmpty() || current.value("session")!=session || (event!="started" && event!="closed")) return;
    if (event=="started" && current.value("started").toBool()) return;
    auto pending=m_s.value("kidsViewingOutbox").toList();
    current["event"]=event; pending.append(current); m_s.setValue("kidsViewingOutbox",pending);
    if (event=="started") { current["started"]=true; m_s.setValue("kidsCurrentViewing",current); }
    else m_s.remove("kidsCurrentViewing");
    m_s.sync();
    flushViewingEvents();
}

void KidsMode::flushViewingEvents()
{
    auto pending=m_s.value("kidsViewingOutbox").toList();
    if (m_sendingViewing || pending.isEmpty() || umpGatewayBase().isEmpty() || umpGatewayDown()) return;
    const auto first=pending.front().toMap();
    auto req=gatewayRequest(QStringLiteral("/api/kids/playback/event"));
    auto u=req.url(); QUrlQuery q; q.addQueryItem("profile",first.value("profile").toString()); u.setQuery(q); req.setUrl(u);
    m_sendingViewing=true;
    auto *r=m_nam->post(req,QJsonDocument(QJsonObject::fromVariantMap(first)).toJson(QJsonDocument::Compact));
    connect(r,&QNetworkReply::finished,this,[this,r,first] {
        r->deleteLater(); m_sendingViewing=false;
        if (r->error()!=QNetworkReply::NoError || !QJsonDocument::fromJson(r->readAll()).object().value("ok").toBool()) return;
        auto left=m_s.value("kidsViewingOutbox").toList();
        if (!left.isEmpty() && left.front().toMap()==first) { left.removeFirst(); m_s.setValue("kidsViewingOutbox",left); m_s.sync(); }
        if (!left.isEmpty()) QTimer::singleShot(0,this,&KidsMode::flushViewingEvents);
    });
}

bool KidsMode::mayFinish(const QString &id,int season,int episode,const QString &session) const
{
    const auto g=m_s.value("kidsFinishEpisode").toMap();
    return !session.isEmpty() && g.value("session")==session && g.value("id")==id &&
           g.value("s")==season && g.value("e")==episode && g.value("date")==QDate::currentDate().toString(Qt::ISODate);
}

void KidsMode::setEpisodeRule(const QString &id,int season,int episode,const QString &action,const QString &pin,const QString &session)
{
    if (umpGatewayBase().isEmpty()) { emit episodeRuleDone(false,tr("Нужна связь с ПК")); return; }
    QJsonObject b{{"profile",m_s.value("kidsId").toString()},{"id",id},{"s",season},{"e",episode},
                  {"action",action},{"pin",pin},{"session",session}};
    auto *r=m_nam->post(gatewayRequest(QStringLiteral("/api/kids/playback/rule")),QJsonDocument(b).toJson(QJsonDocument::Compact));
    connect(r,&QNetworkReply::finished,this,[this,r] {
        r->deleteLater(); const auto out=QJsonDocument::fromJson(r->readAll()).object();
        if (r->error()!=QNetworkReply::NoError || !out.value("ok").toBool()) {
            emit episodeRuleDone(false,out.value("error").toString(tr("ПК не подтвердил решение"))); return;
        }
        const auto rules=out.value("rules").toObject();
        m_s.setValue("kidsEpisodeBlocks",rules.value("blocked").toObject().toVariantMap());
        emit episodeRulesChanged();
        m_s.setValue("kidsFinishEpisode",rules.value("finish").toObject().toVariantMap());
        emit rowChanged(); emit episodeRuleDone(true,QString());
    });
}

bool KidsMode::noteEpisode(const QString &key)
{
    if (!active() || key.isEmpty())
        return true;
    if (m_s.value(QStringLiteral("kidsBreakUntil"), 0).toLongLong() > QDateTime::currentMSecsSinceEpoch())
        return false;   // during a break nothing starts, and nothing joins the next row
    rollRow();
    if (key == m_s.value(QStringLiteral("kidsRowKey")).toString())
        return true;
    if (rowFull())
        return false;
    const int n = m_s.value(QStringLiteral("kidsRowCount"), 0).toInt() + 1;
    m_s.setValue(QStringLiteral("kidsRowCount"), n);
    m_s.setValue(QStringLiteral("kidsRowKey"), key);
    m_s.setValue(QStringLiteral("kidsRowAt"), QDateTime::currentMSecsSinceEpoch());
    m_s.sync();   // a TV app is killed rather than closed: the row must already be on disk
    qInfo().noquote() << QStringLiteral("KidsMode: episode %1 of %2 in a row").arg(n).arg(inRow());
    emit rowChanged();
    return true;
}

void KidsMode::startBreak()
{
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (!active() || m_s.value(QStringLiteral("kidsBreakUntil"), 0).toLongLong() > now)
        return;   // one break at a time: asking again does not make it longer
    m_s.setValue(QStringLiteral("kidsBreakUntil"), now + qint64(breakMin()) * 60 * 1000);
    m_s.setValue("kidsBreakPending", m_s.value("kidsBreakUntil"));
    m_s.setValue("kidsBreakStarted",now);
    sendBreak();
    clearRow();
    m_s.sync();
    qInfo().noquote() << QStringLiteral("KidsMode: a break of %1 min after %2 episodes in a row").arg(breakMin()).arg(inRow());
    emit rowChanged();
    recompute();
}

void KidsMode::endBreak(const QString &pin)
{
    if (!pin.isEmpty()) sendBreak(pin);
}

void KidsMode::sendBreak(const QString &pin)
{
    const qint64 pending = m_s.value("kidsBreakPending").toLongLong();
    const bool ending = !pin.isEmpty();
    if (m_sendingBreak || umpGatewayBase().isEmpty()) {
        if (ending) emit breakEnded(false, tr("Не удалось связаться с ПК. Попробуйте ещё раз."), 0);
        return;
    }
    if (!pending && !ending) return;
    if (pin.isEmpty() && pending <= QDateTime::currentMSecsSinceEpoch()) {
        m_s.remove("kidsBreakPending"); m_s.remove("kidsBreakStarted"); return;
    }
    const auto pid = m_s.value("kidsId").toString();
    QJsonObject body{{"untilMs",pending},{"startedMs",m_s.value("kidsBreakStarted",pending - qint64(breakMin())*60000).toLongLong()}};
    if (!pin.isEmpty()) { body["end"]=true; body["pin"]=pin; }
    auto req=gatewayRequest(QStringLiteral("/api/kids/break"));
    auto url=req.url(); QUrlQuery q; q.addQueryItem("profile",m_s.value("kidsId").toString()); url.setQuery(q); req.setUrl(url);
    m_sendingBreak = true;
    auto *r=m_nam->post(req,QJsonDocument(body).toJson(QJsonDocument::Compact));
    connect(r,&QNetworkReply::finished,this,[this,r,pending,ending,pid] {
        r->deleteLater(); m_sendingBreak = false;
        if (m_s.value("kidsId").toString() != pid) return;
        const auto body = r->readAll();
        const auto result = QJsonDocument::fromJson(body).object();
        if (r->error()!=QNetworkReply::NoError || !result.contains("breakUntilMs")) {
            if (ending) emit breakEnded(false, result.value("error").toString(tr("ПК не подтвердил отмену перерыва")),
                                        result.value("retryAfterSec").toInt());
            return;
        }
        if (m_s.value("kidsBreakPending").toLongLong()==pending) {
            m_s.remove("kidsBreakPending"); m_s.remove("kidsBreakStarted");
        }
        applyStatus(body);
        if (ending) emit breakEnded(result.value("breakUntilMs").toInteger() == 0, QString(), 0);
    });
}

void KidsMode::applyStatus(const QByteArray &body)
{
    const QJsonObject s = QJsonDocument::fromJson(body).object();
    if (s.isEmpty())
        return;
    const auto profile = m_s.value("kidsId").toString();
    if (!profile.isEmpty() && s.contains("profile") && s.value("profile").toString() != profile)
        return;
    // Limits are the profile's whatever the day; the counts only when the PC agrees about the date.
    takeLimits(s);
    if (s.contains("episodeBlocks")) {
        const auto blocks = s.value("episodeBlocks").toObject().toVariantMap();
        if (blocks != m_s.value("kidsEpisodeBlocks").toMap()) {
            m_s.setValue("kidsEpisodeBlocks",blocks);
            emit episodeRulesChanged();
        }
    }
    if (s.contains("finishEpisode")) m_s.setValue("kidsFinishEpisode",s.value("finishEpisode").toObject().toVariantMap());
    if (s.contains("breakUntilMs") && !m_s.contains("kidsBreakPending"))
        m_s.setValue("kidsBreakUntil", s.value("breakUntilMs").toInteger());
    rollDay();
    if (s.value(QStringLiteral("date")).toString() == QDate::currentDate().toString(Qt::ISODate)) {
        m_gwWatchedSec = s.value(QStringLiteral("watchedSec")).toInt();
        m_s.setValue(QStringLiteral("kidsBonusMin"), s.value(QStringLiteral("bonusMin")).toInt());
    }
    m_timeState.clear();   // force the notification: bedFrom/bedTo may have changed
    recompute();
    emit rowChanged();     // inRow may have changed
    takeAsks(s);
}

// ---- «Попросить у взрослых» -----------------------------------------------------------------------

void KidsMode::takeAsks(const QJsonObject &s)
{
    if (!s.contains(QStringLiteral("asks")))
        return;   // a gateway from before the asks
    const QVariantList asks = s.value(QStringLiteral("asks")).toArray().toVariantList();
    m_asksDate = s.value(QStringLiteral("date")).toString();
    // The first status this TV sees: the answers given before it are not news.
    if (m_s.value(QStringLiteral("kidsAskShownAt"), 0).toLongLong() == 0) {
        qint64 seen = 1;
        for (const QVariant &v : asks)
            seen = qMax(seen, v.toMap().value(QStringLiteral("answeredAt")).toLongLong());
        m_s.setValue(QStringLiteral("kidsAskShownAt"), seen);
    }
    if (asks == m_asks)
        return;
    // A title answered yes or no is no longer what it was among what the child may ask for.
    bool settled = false;
    for (const QVariant &v : asks) {
        const QVariantMap a = v.toMap();
        const QString st = a.value(QStringLiteral("state")).toString();
        if (st != QLatin1String("yes") && st != QLatin1String("once") && st != QLatin1String("no"))
            continue;
        bool before = false;
        for (const QVariant &o : std::as_const(m_asks))
            before = before || (o.toMap().value(QStringLiteral("id")) == a.value(QStringLiteral("id"))
                                && o.toMap().value(QStringLiteral("state")).toString() == st);
        settled = settled || !before;
    }
    m_asks = asks;
    emit asksChanged();
    if (const QVariantMap a = answer(); !a.isEmpty())
        qInfo().noquote() << "KidsMode: the grown-ups answered an ask:" << a.value(QStringLiteral("state")).toString();
    if (settled && active())
        loadAskable();
}

QVariantMap KidsMode::answer() const
{
    if (!active())
        return {};
    const qint64 shown = m_s.value(QStringLiteral("kidsAskShownAt"), 0).toLongLong();
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    QVariantMap first;
    for (const QVariant &v : m_asks) {
        const QVariantMap a = v.toMap();
        const QString st = a.value(QStringLiteral("state")).toString();
        const qint64 at = a.value(QStringLiteral("answeredAt")).toLongLong();
        if (st.isEmpty() || st == QLatin1String("open") || at <= shown)
            continue;
        // «Можно» is news for a day; «нет» and «не сегодня» only while the child may still be waiting.
        if (now - at > ((st == QLatin1String("yes") || st == QLatin1String("once")) ? 24 : 3) * 3600 * 1000LL)
            continue;
        if (first.isEmpty() || at < first.value(QStringLiteral("answeredAt")).toLongLong())
            first = a;
    }
    return first;
}

void KidsMode::askShown(const QString &askId)
{
    for (const QVariant &v : std::as_const(m_asks)) {
        const QVariantMap a = v.toMap();
        if (a.value(QStringLiteral("id")).toString() != askId)
            continue;
        const qint64 at = a.value(QStringLiteral("answeredAt")).toLongLong();
        if (at > m_s.value(QStringLiteral("kidsAskShownAt"), 0).toLongLong()) {
            m_s.setValue(QStringLiteral("kidsAskShownAt"), at);
            m_s.sync();
        }
        emit asksChanged();
        return;
    }
}

QString KidsMode::askState(const QString &titleId) const
{
    for (const QVariant &v : m_asks) {   // the newest first
        const QVariantMap a = v.toMap();
        if (a.value(QStringLiteral("title")).toString() != titleId)
            continue;
        const QString st = a.value(QStringLiteral("state")).toString();
        if (st == QLatin1String("later"))
            return a.value(QStringLiteral("answeredDate")).toString() == m_asksDate ? st : QString();
        return st;
    }
    return {};
}

void KidsMode::loadAskable()
{
    if (!active() || umpGatewayBase().isEmpty())
        return;
    m_askableAt = QDateTime::currentMSecsSinceEpoch();
    QNetworkReply *reply = m_nam->get(gatewayRequest(QStringLiteral("/api/kids/askable")));
    connect(reply, &QNetworkReply::finished, this, [this, reply] {
        reply->deleteLater();
        const QVariantList items = reply->error() == QNetworkReply::NoError
            ? QJsonDocument::fromJson(reply->readAll()).object().value(QStringLiteral("items")).toArray().toVariantList()
            : QVariantList();
        if (items == m_askable)
            return;
        qInfo().noquote() << "KidsMode:" << items.size() << "titles the child may ask for";
        m_askable = items;
        emit asksChanged();
    });
}

void KidsMode::ask(const QString &titleId)
{
    if (!active() || umpGatewayBase().isEmpty()) {
        emit askDone(QStringLiteral("failed"), {});
        return;
    }
    QNetworkReply *reply = m_nam->post(gatewayRequest(QStringLiteral("/api/kids/ask")),
                                       QJsonDocument(QJsonObject{{QStringLiteral("id"), titleId}}).toJson(QJsonDocument::Compact));
    connect(reply, &QNetworkReply::finished, this, [this, reply] {
        reply->deleteLater();
        const QJsonObject r = QJsonDocument::fromJson(reply->readAll()).object();
        const QString state = reply->error() == QNetworkReply::NoError ? r.value(QStringLiteral("state")).toString()
                                                                       : QStringLiteral("failed");
        qInfo().noquote() << "KidsMode: the child's ask:" << state;
        emit askDone(state, r.value(QStringLiteral("ask")).toObject().toVariantMap());
        refreshTime();   // the asks as the gateway has them now: a second «включи» hears «уже спросил»
        if (state == QLatin1String("allowed") || state == QLatin1String("denied"))
            loadAskable();
    });
}

void KidsMode::answerAsk(const QString &askId, const QString &decision, const QString &pin)
{
    if (m_busy)
        return;
    if (umpGatewayBase().isEmpty()) {
        emit answerDone(false, {}, QStringLiteral("Нужна связь с ПК"), 0);
        return;
    }
    setBusy(true);
    const QJsonObject body{{QStringLiteral("ask"), askId}, {QStringLiteral("decision"), decision}, {QStringLiteral("pin"), pin}};
    QNetworkReply *reply = m_nam->post(gatewayRequest(QStringLiteral("/api/kids/answer")),
                                       QJsonDocument(body).toJson(QJsonDocument::Compact));
    connect(reply, &QNetworkReply::finished, this, [this, reply] {
        reply->deleteLater();
        setBusy(false);
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QJsonObject r = QJsonDocument::fromJson(reply->readAll()).object();
        const QVariantMap a = r.value(QStringLiteral("ask")).toObject().toVariantMap();
        if (status == 200) {
            qInfo().noquote() << "KidsMode: an ask answered on the TV:" << a.value(QStringLiteral("state")).toString();
            emit answerDone(true, a, QString(), 0);
        } else if (status == 409) {
            emit answerDone(false, a, QStringLiteral("Уже ответили"), 0);
        } else if (status == 429) {
            emit answerDone(false, a, QStringLiteral("Слишком много попыток"), r.value(QStringLiteral("retryAfterSec")).toInt(60));
        } else if (status == 403) {
            emit answerDone(false, a, QStringLiteral("Неверный PIN"), 0);
        } else if (status == 404) {
            emit answerDone(false, a, QStringLiteral("Этой просьбы уже нет"), 0);
        } else {
            emit answerDone(false, a, umpReplyReachedGateway(reply) ? QStringLiteral("ПК не принял ответ")
                                                                    : QStringLiteral("Нет связи с ПК"), 0);
        }
    });
}

void KidsMode::setWatching(bool on)
{
    on = on && active();
    if (on == m_tick->isActive())
        return;
    m_s.setValue(QStringLiteral("kidsRowAt"), QDateTime::currentMSecsSinceEpoch());   // the rest counts from here
    if (on) {
        m_lastTickMs = QDateTime::currentMSecsSinceEpoch();
        m_tick->start();
    } else {
        tick();   // the part since the last tick
        m_tick->stop();
    }
}

void KidsMode::tick()
{
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    const int sec = int(qBound(qint64(0), (now - m_lastTickMs) / 1000, qint64(35)));
    m_lastTickMs = now;
    if (sec <= 0 || !active())
        return;
    rollDay();
    m_s.setValue(QStringLiteral("kidsRowAt"), now);
    m_s.setValue(QStringLiteral("kidsTimeLocalSec"), m_s.value(QStringLiteral("kidsTimeLocalSec"), 0).toInt() + sec);
    recompute();
    const auto pid = m_s.value("kidsId").toString();
    if (pid.isEmpty()) return;
    const auto suffix = QString::fromLatin1(QUrl::toPercentEncoding(pid));
    const auto key = QStringLiteral("kidsIntervals/") + suffix;
    auto store = QJsonDocument::fromJson(m_s.value(key).toByteArray()).object();
    auto pending = store.value("pending").toArray();
    qint64 seq = store.value("seq").toInteger();
    const auto end = now / 1000;
    for (qint64 begin = end - sec; begin < end;) {
        const auto day = QDateTime::fromSecsSinceEpoch(begin).date();
        const auto stop = std::min(end, day.addDays(1).startOfDay().toSecsSinceEpoch());
        if (stop <= begin) break;
        QJsonObject row = QJsonObject::fromVariantMap(m_what);
        row["seq"] = ++seq;
        row["date"] = day.toString(Qt::ISODate);
        row["startSec"] = begin; row["endSec"] = stop;
        pending.append(row);
        begin = stop;
    }
    store["seq"] = seq; store["pending"] = pending;
    m_s.setValue(key, QJsonDocument(store).toJson(QJsonDocument::Compact));
    m_s.sync();
    flushIntervals();
}

void KidsMode::flushIntervals()
{
    flushViewingEvents();
    const auto pid = m_s.value("kidsId").toString();
    if (pid.isEmpty() || m_sendingIntervals || umpGatewayBase().isEmpty() || umpGatewayDown()) return;
    const auto key = QStringLiteral("kidsIntervals/") + QString::fromLatin1(QUrl::toPercentEncoding(pid));
    const auto store = QJsonDocument::fromJson(m_s.value(key).toByteArray()).object();
    const auto pending = store.value("pending").toArray();
    if (pending.isEmpty()) return;
    auto device = m_s.value("kidsIntervalDevice").toString();
    if (device.isEmpty()) {
        device = QUuid::createUuid().toString(QUuid::WithoutBraces);
        m_s.setValue("kidsIntervalDevice", device); m_s.sync();
    }
    QJsonArray batch;
    for (qsizetype i = 0; i < std::min<qsizetype>(64, pending.size()); ++i) batch.append(pending.at(i));
    auto req = gatewayRequest(QStringLiteral("/api/kids/intervals"));
    auto url = req.url(); QUrlQuery query; query.addQueryItem("profile", pid); url.setQuery(query); req.setUrl(url);
    m_sendingIntervals = true;
    const auto body = QJsonDocument(QJsonObject{{"device",device},{"intervals",batch}}).toJson(QJsonDocument::Compact);
    auto *reply = m_nam->post(req, body);
    connect(reply, &QNetworkReply::finished, this, [this, key, pid, reply] {
        reply->deleteLater();
        m_sendingIntervals = false;
        if (reply->error() != QNetworkReply::NoError) return;
        const auto bytes = reply->readAll();
        const auto ack = QJsonDocument::fromJson(bytes).object().value("ack").toInteger();
        if (ack <= 0) return;
        auto store = QJsonDocument::fromJson(m_s.value(key).toByteArray()).object();
        QJsonArray left;
        for (const auto &row : store.value("pending").toArray())
            if (row.toObject().value("seq").toInteger() > ack) left.append(row);
        store["pending"] = left;
        m_s.setValue(key, QJsonDocument(store).toJson(QJsonDocument::Compact));
        m_s.sync();
        if (active() && m_s.value("kidsId").toString() == pid) applyStatus(bytes);
        if (!left.isEmpty()) QTimer::singleShot(0, this, &KidsMode::flushIntervals);
    });
}

void KidsMode::setWatchingWhat(const QVariantMap &what)
{
    if (what == m_what)
        return;
    if (m_tick->isActive())
        tick();   // the time so far goes to what played until now (the next episode, another song)
    m_what = what;
}

void KidsMode::loadReport(int days)
{
    if (umpGatewayBase().isEmpty() || !configured()) {
        emit reportLoaded({}, QStringLiteral("Нужна связь с ПК"));
        return;
    }
    // Asked by the kids profile's id: in the grown-ups' mode the request's own profile is not the kids one.
    QNetworkReply *reply = m_nam->get(gatewayRequest(QStringLiteral("/api/kids/report?days=%1&profile=").arg(qBound(1, days, 14))
                                                     + QString::fromLatin1(QUrl::toPercentEncoding(m_s.value(QStringLiteral("kidsId")).toString()))));
    connect(reply, &QNetworkReply::finished, this, [this, reply] {
        reply->deleteLater();
        const QJsonObject r = QJsonDocument::fromJson(reply->readAll()).object();
        if (reply->error() != QNetworkReply::NoError || !r.value(QStringLiteral("days")).isArray()) {
            // An older PC without the report answers 404 too: that one needs updating, not the network.
            emit reportLoaded({}, reply->error() == QNetworkReply::ContentNotFoundError ? QStringLiteral("ПК пока не ведёт отчёт — обновите шлюз")
                                  : umpReplyReachedGateway(reply) ? QStringLiteral("ПК не отдал отчёт")
                                                                  : QStringLiteral("Нет связи с ПК"));
            return;
        }
        emit reportLoaded(r.value(QStringLiteral("days")).toArray().toVariantList(), QString());
    });
}

void KidsMode::refreshTime()
{
    flushIntervals();
    sendBreak();
    recompute();
    if (!active() || umpGatewayBase().isEmpty())
        return;
    QNetworkReply *reply = m_nam->get(gatewayRequest(QStringLiteral("/api/kids/time")));
    connect(reply, &QNetworkReply::finished, this, [this, reply] {
        reply->deleteLater();
        if (reply->error() == QNetworkReply::NoError) applyStatus(reply->readAll());
    });
}

void KidsMode::reportMode()
{
    if (umpGatewayBase().isEmpty())
        return;
    const QJsonObject body{{QStringLiteral("active"), active()}, {QStringLiteral("profile"), m_s.value(QStringLiteral("kidsId")).toString()}};
    QNetworkReply *reply = m_nam->post(gatewayRequest(QStringLiteral("/api/kids/mode")), QJsonDocument(body).toJson(QJsonDocument::Compact));
    // The answer carries the kids profile's limits: the schedule, changed on another device, reaches this TV out of
    // kids mode too.
    connect(reply, &QNetworkReply::finished, this, [this, reply] {
        reply->deleteLater();
        if (reply->error() != QNetworkReply::NoError)
            return;
        const QJsonValue lim = QJsonDocument::fromJson(reply->readAll()).object().value(QStringLiteral("limits"));
        if (lim.isObject())
            takeLimits(lim.toObject());
    });
}

void KidsMode::extend(const QString &pin, int minutes)
{
    if (m_busy)
        return;
    if (umpGatewayBase().isEmpty()) {
        emit extendDone(false, QStringLiteral("Нужна связь с ПК"), 0);
        return;
    }
    setBusy(true);
    const QJsonObject body{{QStringLiteral("minutes"), minutes}, {QStringLiteral("pin"), pin}};
    QNetworkReply *reply = m_nam->post(gatewayRequest(QStringLiteral("/api/kids/extend")),
                                       QJsonDocument(body).toJson(QJsonDocument::Compact));
    connect(reply, &QNetworkReply::finished, this, [this, reply] {
        reply->deleteLater();
        setBusy(false);
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QByteArray body = reply->readAll();
        if (status == 200) {
            applyStatus(body);
            emit extendDone(true, QString(), 0);
        } else if (status == 429) {
            emit extendDone(false, QStringLiteral("Слишком много попыток"),
                            QJsonDocument::fromJson(body).object().value(QStringLiteral("retryAfterSec")).toInt(60));
        } else if (status == 403) {
            emit extendDone(false, QStringLiteral("Неверный PIN"), 0);
        } else {
            emit extendDone(false, umpReplyReachedGateway(reply) ? QStringLiteral("ПК не продлил время")
                                                                 : QStringLiteral("Нет связи с ПК"), 0);
        }
    });
}

// ---- the settings screen (mockup 7) -------------------------------------------------------------------

void KidsMode::loadSettings()
{
    if (umpGatewayBase().isEmpty() || !configured()) {
        emit settingsLoaded({}, QStringLiteral("Нужна связь с ПК"));
        return;
    }
    QNetworkReply *reply = m_nam->get(gatewayRequest(QStringLiteral("/api/profiles")));
    connect(reply, &QNetworkReply::finished, this, [this, reply] {
        reply->deleteLater();
        const QString id = m_s.value(QStringLiteral("kidsId")).toString();
        QJsonObject kids;
        for (const QJsonValue &v : QJsonDocument::fromJson(reply->readAll()).array())
            if (v.toObject().value(QStringLiteral("id")).toString() == id) kids = v.toObject();
        if (kids.isEmpty()) {
            emit settingsLoaded({}, reply->error() == QNetworkReply::NoError ? QStringLiteral("На ПК нет детского профиля")
                                    : umpReplyReachedGateway(reply) ? QStringLiteral("ПК не отдал профиль")
                                                                    : QStringLiteral("Нет связи с ПК"));
            return;
        }
        // The kids profile's day, asked by its id: in the grown-ups' mode the request's own profile is not the kids one.
        QNetworkReply *t = m_nam->get(gatewayRequest(QStringLiteral("/api/kids/time?profile=")
                                                     + QString::fromLatin1(QUrl::toPercentEncoding(id))));
        connect(t, &QNetworkReply::finished, this, [this, t, kids] {
            t->deleteLater();
            const QByteArray body = t->readAll();
            const QJsonObject st = QJsonDocument::fromJson(body).object();
            if (t->error() != QNetworkReply::NoError || st.isEmpty()) {
                emit settingsLoaded({}, umpReplyReachedGateway(t) ? QStringLiteral("ПК не отдал время") : QStringLiteral("Нет связи с ПК"));
                return;
            }
            applyStatus(body);   // the limits this TV keeps for when the PC is off
            storeVoices(kids.value(QStringLiteral("voiceAdults")).toArray());
            emit profileChanged();
            QVariantMap s = st.toVariantMap();
            s.insert(QStringLiteral("maxAge"), kids.value(QStringLiteral("maxAge")).toInt(0));
            s.insert(QStringLiteral("hasPin"), kids.value(QStringLiteral("hasPin")).toBool());
            s.insert(QStringLiteral("name"), kids.value(QStringLiteral("name")).toString());
            emit settingsLoaded(s, QString());
        });
    });
}

void KidsMode::saveSettings(const QString &pin, const QVariantMap &change)
{
    if (m_busy || !configured())
        return;
    if (umpGatewayBase().isEmpty()) {
        emit settingsSaved(false, change, QStringLiteral("Нужна связь с ПК"), 0);
        return;
    }
    setBusy(true);
    QJsonObject body = QJsonObject::fromVariantMap(change);
    body.insert(QStringLiteral("id"), m_s.value(QStringLiteral("kidsId")).toString());
    body.insert(QStringLiteral("name"), kidsName());
    body.insert(QStringLiteral("currentPin"), pin);
    QNetworkReply *reply = m_nam->post(gatewayRequest(QStringLiteral("/api/profiles")),
                                       QJsonDocument(body).toJson(QJsonDocument::Compact));
    connect(reply, &QNetworkReply::finished, this, [this, reply, pin, change] {
        reply->deleteLater();
        setBusy(false);
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QJsonObject r = QJsonDocument::fromJson(reply->readAll()).object();
        if (status == 200) {
            if (r.value(QStringLiteral("limits")).isObject()) {
                m_wokeAt = 0;   // a grown-up at the settings: a new schedule waits for the TV's next turning on
                takeLimits(r.value(QStringLiteral("limits")).toObject());
                m_timeState.clear();
                recompute();
                emit rowChanged();
            }
            // A new PIN is the one leaving checks against when the PC is off.
            const QString newPin = change.value(QStringLiteral("pin")).toString();
            m_s.setValue(QStringLiteral("kidsPinHash"), pinHash(newPin.isEmpty() ? pin : newPin));
            m_s.setValue(QStringLiteral("kidsHasPin"), true);
            m_s.sync();
            qInfo().noquote() << "KidsMode: settings saved —" << QStringList(change.keys()).join(QLatin1Char(','));
            emit settingsSaved(true, change, QString(), 0);
        } else if (status == 429) {
            emit settingsSaved(false, change, QStringLiteral("Слишком много попыток"), r.value(QStringLiteral("retryAfterSec")).toInt(60));
        } else if (status == 403) {
            emit settingsSaved(false, change, QStringLiteral("Неверный PIN"), 0);
        } else {
            emit settingsSaved(false, change, umpReplyReachedGateway(reply) ? QStringLiteral("ПК не сохранил")
                                                                            : QStringLiteral("Нет связи с ПК"), 0);
        }
    });
}

QString KidsMode::adultName() const
{
    const QString key = active() ? QStringLiteral("adultProfileName") : QStringLiteral("profileName");
    const QString n = m_s.value(key).toString();
    return n.isEmpty() ? QString::fromUtf8(kDefaultAdult) : n;
}

void KidsMode::setBusy(bool b)
{
    if (m_busy == b)
        return;
    m_busy = b;
    emit busyChanged();
}

QString KidsMode::pinHash(const QString &pin) const
{
    const QByteArray in = (m_s.value(QStringLiteral("kidsId")).toString() + QLatin1Char(':') + pin).toUtf8();
    return QString::fromLatin1(QCryptographicHash::hash(in, QCryptographicHash::Sha256).toHex());
}

void KidsMode::refresh()
{
    if (umpGatewayBase().isEmpty())
        return;
    QNetworkReply *reply = m_nam->get(gatewayRequest(QStringLiteral("/api/profiles")));
    connect(reply, &QNetworkReply::finished, this, [this, reply] {
        reply->deleteLater();
        if (reply->error() != QNetworkReply::NoError)
            return;
        const QJsonArray arr = QJsonDocument::fromJson(reply->readAll()).array();
        QJsonObject kids;
        for (const QJsonValue &v : arr)
            if (v.toObject().value(QStringLiteral("isKids")).toBool()) { kids = v.toObject(); break; }
        const QString id = kids.value(QStringLiteral("id")).toString();
        // No kids profile on the gateway: forget a stale one — but never in the middle of the mode,
        // where forgetting would only make leaving it impossible.
        if (id.isEmpty() && active())
            return;
        const bool changed = id != m_s.value(QStringLiteral("kidsId")).toString()
                          || kids.value(QStringLiteral("name")).toString() != kidsName();
        const QJsonArray voices = kids.value(QStringLiteral("voiceAdults")).toArray();
        const bool voicesChanged = voices != QJsonDocument::fromJson(m_s.value(QStringLiteral("kidsVoiceAdults")).toByteArray()).array();
        if (m_s.value("kidsId").toString() != id) {
            for (const char *key : {"kidsEpisodeBlocks","kidsFinishEpisode","kidsBreakUntil","kidsBreakPending","kidsBreakStarted"})
                m_s.remove(QLatin1String(key));
        }
        m_s.setValue(QStringLiteral("kidsId"), id);
        m_s.setValue(QStringLiteral("kidsName"), kids.value(QStringLiteral("name")).toString());
        m_s.setValue(QStringLiteral("kidsHasPin"), kids.value(QStringLiteral("hasPin")).toBool());
        storeVoices(voices);
        m_s.sync();
        if (changed || voicesChanged)
            emit profileChanged();
    });
}

// ---- YouTube channels and songs (stage 6) ----------------------------------------------------------

void KidsMode::loadMedia(bool videos)
{
    if (umpGatewayBase().isEmpty() || !configured())
        return;
    if (m_mediaLoading) {
        m_mediaVideosPending = m_mediaVideosPending || videos;
        return;
    }
    m_mediaLoading = true;
    emit mediaChanged();
    QNetworkRequest req = gatewayRequest(videos ? QStringLiteral("/api/kids/media?videos=1") : QStringLiteral("/api/kids/media"));
    req.setTransferTimeout(videos ? 30000 : kTimeoutMs);   // a cold cache asks YouTube for every channel
    QNetworkReply *reply = m_nam->get(req);
    connect(reply, &QNetworkReply::finished, this, [this, reply, videos] {
        reply->deleteLater();
        m_mediaLoading = false;
        if (reply->error() == QNetworkReply::NoError)
            applyMedia(reply->readAll(), videos);
        emit mediaChanged();
        if (m_mediaVideosPending) {
            m_mediaVideosPending = false;
            if (!videos) loadMedia(true);
        }
    });
}

void KidsMode::applyMedia(const QByteArray &body, bool videos)
{
    const QJsonObject r = QJsonDocument::fromJson(body).object();
    if (!r.contains(QStringLiteral("channels")))
        return;
    QJsonArray lite;
    QVariantList chans;
    for (const QJsonValue &v : r.value(QStringLiteral("channels")).toArray()) {
        QJsonObject c = v.toObject();
        const QString id = c.value(QStringLiteral("id")).toString();
        lite.append(QJsonObject{{QStringLiteral("id"), id}, {QStringLiteral("title"), c.value(QStringLiteral("title"))},
                                {QStringLiteral("thumb"), c.value(QStringLiteral("thumb"))}});
        if (!videos) {   // the lists alone: the videos already on the kids screen stay with their channel
            for (const QVariant &old : std::as_const(m_channels)) {
                const QVariantMap o = old.toMap();
                if (o.value(QStringLiteral("id")).toString() == id && o.contains(QStringLiteral("items")))
                    c.insert(QStringLiteral("items"), QJsonValue::fromVariant(o.value(QStringLiteral("items"))));
            }
        }
        chans << c.toVariantMap();
    }
    const QJsonArray songs = r.value(QStringLiteral("songs")).toArray();
    m_channels = chans;
    m_songs = songs.toVariantList();
    m_s.setValue(QStringLiteral("kidsMedia"), QJsonDocument(QJsonObject{{QStringLiteral("channels"), lite},
                                                                      {QStringLiteral("songs"), songs}}).toJson(QJsonDocument::Compact));
}

bool KidsMode::channelAllowed(const QString &id) const
{
    for (const QVariant &c : m_channels)
        if (c.toMap().value(QStringLiteral("id")).toString() == id) return true;
    return false;
}

bool KidsMode::songAllowed(const QString &ref) const
{
    for (const QVariant &s : m_songs)
        if (s.toMap().value(QStringLiteral("ref")).toString() == ref) return true;
    return false;
}

void KidsMode::setMedia(const QString &kind, bool on, const QVariantMap &item, const QString &pin)
{
    if (m_busy || !configured())
        return;
    if (umpGatewayBase().isEmpty()) {
        emit mediaDone(false, QStringLiteral("Нужна связь с ПК"), 0);
        return;
    }
    setBusy(true);
    const QJsonObject body{{QStringLiteral("kind"), kind}, {QStringLiteral("on"), on},
                           {QStringLiteral("item"), QJsonObject::fromVariantMap(item)}, {QStringLiteral("pin"), pin}};
    QNetworkReply *reply = m_nam->post(gatewayRequest(QStringLiteral("/api/kids/media")),
                                       QJsonDocument(body).toJson(QJsonDocument::Compact));
    connect(reply, &QNetworkReply::finished, this, [this, reply, pin] {
        reply->deleteLater();
        setBusy(false);
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QByteArray body = reply->readAll();
        if (status == 200) {
            applyMedia(body, false);
            m_s.setValue(QStringLiteral("kidsPinHash"), pinHash(pin));
            emit mediaChanged();
            emit mediaDone(true, QString(), 0);
        } else if (status == 429) {
            emit mediaDone(false, QStringLiteral("Слишком много попыток"),
                           QJsonDocument::fromJson(body).object().value(QStringLiteral("retryAfterSec")).toInt(60));
        } else if (status == 403) {
            emit mediaDone(false, QStringLiteral("Неверный PIN"), 0);
        } else if (status == 409) {
            emit mediaDone(false, QStringLiteral("Список полон — сначала уберите что-нибудь"), 0);
        } else {
            emit mediaDone(false, umpReplyReachedGateway(reply) ? QStringLiteral("ПК не сохранил")
                                                                : QStringLiteral("Нет связи с ПК"), 0);
        }
    });
}

// ---- «Что можно детям» (mockup 8) -------------------------------------------------------------------

void KidsMode::verifyPin(const QString &pin)
{
    if (m_busy || !configured())
        return;
    if (umpGatewayBase().isEmpty()) {
        emit pinVerified(false, QStringLiteral("Нужна связь с ПК"), 0);
        return;
    }
    setBusy(true);
    const QJsonObject body{{QStringLiteral("id"), m_s.value(QStringLiteral("kidsId")).toString()}, {QStringLiteral("pin"), pin}};
    QNetworkReply *reply = m_nam->post(gatewayRequest(QStringLiteral("/api/profiles/verify")),
                                       QJsonDocument(body).toJson(QJsonDocument::Compact));
    connect(reply, &QNetworkReply::finished, this, [this, reply, pin] {
        reply->deleteLater();
        setBusy(false);
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QJsonObject r = QJsonDocument::fromJson(reply->readAll()).object();
        if (status == 200 && r.value(QStringLiteral("ok")).toBool()) {
            m_s.setValue(QStringLiteral("kidsPinHash"), pinHash(pin));
            emit pinVerified(true, QString(), 0);
        } else if (status == 429) {
            emit pinVerified(false, QStringLiteral("Слишком много попыток"), r.value(QStringLiteral("retryAfterSec")).toInt(60));
        } else if (status == 200) {
            emit pinVerified(false, QStringLiteral("Неверный PIN"), 0);
        } else {
            emit pinVerified(false, umpReplyReachedGateway(reply) ? QStringLiteral("ПК не проверил PIN")
                                                                  : QStringLiteral("Нет связи с ПК"), 0);
        }
    });
}

void KidsMode::loadList()
{
    if (umpGatewayBase().isEmpty()) {
        emit listLoaded({}, 0, QStringLiteral("Нужна связь с ПК"));
        return;
    }
    QNetworkRequest req = gatewayRequest(QStringLiteral("/api/kids?all=1"));
    req.setTransferTimeout(15000);
    QNetworkReply *reply = m_nam->get(req);
    connect(reply, &QNetworkReply::finished, this, [this, reply] {
        reply->deleteLater();
        const QJsonObject r = QJsonDocument::fromJson(reply->readAll()).object();
        if (reply->error() != QNetworkReply::NoError || !r.contains(QStringLiteral("items"))) {
            emit listLoaded({}, 0, umpReplyReachedGateway(reply) ? QStringLiteral("ПК не отдал список")
                                                                  : QStringLiteral("Нет связи с ПК"));
            return;
        }
        emit listLoaded(r.value(QStringLiteral("items")).toArray().toVariantList(), r.value(QStringLiteral("cap")).toInt(), QString());
    });
}

void KidsMode::loadVerdict(const QString &id)
{
    if (umpGatewayBase().isEmpty() || !configured() || id.isEmpty()) {
        emit verdictLoaded(id, QString());
        return;
    }
    QNetworkReply *reply = m_nam->get(gatewayRequest(QStringLiteral("/api/kids/verdict?id=")
                                                     + QString::fromLatin1(QUrl::toPercentEncoding(id))));
    connect(reply, &QNetworkReply::finished, this, [this, reply, id] {
        reply->deleteLater();
        const QJsonObject r = QJsonDocument::fromJson(reply->readAll()).object();
        emit verdictLoaded(id, reply->error() == QNetworkReply::NoError ? r.value(QStringLiteral("verdict")).toString() : QString());
    });
}

void KidsMode::decide(const QString &id, const QString &decision, const QString &pin)
{
    if (umpGatewayBase().isEmpty()) {
        emit decided(id, false, QString(), QStringLiteral("Нужна связь с ПК"), 0);
        return;
    }
    const QJsonObject body{{QStringLiteral("id"), id}, {QStringLiteral("decision"), decision}, {QStringLiteral("pin"), pin}};
    QNetworkReply *reply = m_nam->post(gatewayRequest(QStringLiteral("/api/kids/decide")),
                                       QJsonDocument(body).toJson(QJsonDocument::Compact));
    connect(reply, &QNetworkReply::finished, this, [this, reply, id] {
        reply->deleteLater();
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QJsonObject r = QJsonDocument::fromJson(reply->readAll()).object();
        if (status == 200) {
            const bool saved = r.value(QStringLiteral("saved")).toBool(true);
            emit decided(id, true, r.value(QStringLiteral("verdict")).toString(),
                         saved ? QString() : QStringLiteral("ПК не записал решение на диск — оно до перезапуска"), 0);
        } else if (status == 429) {
            emit decided(id, false, QString(), QStringLiteral("Слишком много попыток"), r.value(QStringLiteral("retryAfterSec")).toInt(60));
        } else if (status == 403) {
            emit decided(id, false, QString(), QStringLiteral("Неверный PIN"), 0);
        } else {
            emit decided(id, false, QString(), umpReplyReachedGateway(reply) ? QStringLiteral("ПК не принял решение")
                                                                             : QStringLiteral("Нет связи с ПК"), 0);
        }
    });
}

// ---- the remote's «Домой» (stage 6, UmpGuard.java) ---------------------------------------------------

void KidsMode::tellGuard()
{
#ifdef Q_OS_ANDROID
    QJniObject::callStaticMethod<void>("org/umediaplus/UmpGuard", "setKidsMode", "(Landroid/content/Context;Z)V",
                                       QNativeInterface::QAndroidApplication::context(), jboolean(active()));
#endif
}

void KidsMode::refreshGuard()
{
    QString g;
#ifdef Q_OS_ANDROID
    g = QJniObject::callStaticMethod<jboolean>("org/umediaplus/UmpGuard", "enabled", "(Landroid/content/Context;)Z",
                                               QNativeInterface::QAndroidApplication::context())
            ? QStringLiteral("on") : QStringLiteral("off");
#endif
    if (g == m_guard)
        return;
    m_guard = g;
    qInfo().noquote() << "KidsMode: the «Домой» guard is" << (g.isEmpty() ? QStringLiteral("not here") : g);
    emit guardChanged();
}

bool KidsMode::openGuardSettings()
{
#ifdef Q_OS_ANDROID
    return QJniObject::callStaticMethod<jboolean>("org/umediaplus/UmpGuard", "openSettings", "(Landroid/content/Context;)Z",
                                                  QNativeInterface::QAndroidApplication::context());
#else
    return false;
#endif
}

// ---- by voice (stage 5) ----------------------------------------------------------------------------

void KidsMode::storeVoices(const QJsonArray &voices)
{
    m_s.setValue(QStringLiteral("kidsVoiceAdults"), QJsonDocument(voices).toJson(QJsonDocument::Compact));
}

QVariantList KidsMode::voiceAdults() const
{
    return QJsonDocument::fromJson(m_s.value(QStringLiteral("kidsVoiceAdults")).toByteArray()).array().toVariantList();
}

void KidsMode::setVoiceAdults(const QString &pin, const QVariantList &voices)
{
    if (m_busy || !configured())
        return;
    if (umpGatewayBase().isEmpty()) {
        emit voicesDone(false, QStringLiteral("Нужна связь с ПК"), 0);
        return;
    }
    setBusy(true);
    const QJsonObject body{{QStringLiteral("id"), m_s.value(QStringLiteral("kidsId")).toString()},
                           {QStringLiteral("name"), kidsName()}, {QStringLiteral("currentPin"), pin},
                           {QStringLiteral("voiceAdults"), QJsonArray::fromVariantList(voices)}};
    QNetworkReply *reply = m_nam->post(gatewayRequest(QStringLiteral("/api/profiles")),
                                       QJsonDocument(body).toJson(QJsonDocument::Compact));
    connect(reply, &QNetworkReply::finished, this, [this, reply, pin] {
        reply->deleteLater();
        setBusy(false);
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QJsonObject r = QJsonDocument::fromJson(reply->readAll()).object();
        if (status == 200) {
            storeVoices(r.value(QStringLiteral("voiceAdults")).toArray());   // as the gateway kept it
            m_s.setValue(QStringLiteral("kidsPinHash"), pinHash(pin));
            m_s.sync();
            emit profileChanged();
            emit voicesDone(true, QString(), 0);
        } else if (status == 429) {
            emit voicesDone(false, QStringLiteral("Слишком много попыток"), r.value(QStringLiteral("retryAfterSec")).toInt(60));
        } else if (status == 403) {
            emit voicesDone(false, QStringLiteral("Неверный PIN"), 0);
        } else {
            emit voicesDone(false, umpReplyReachedGateway(reply) ? QStringLiteral("ПК не сохранил голоса")
                                                                 : QStringLiteral("Нет связи с ПК"), 0);
        }
    });
}

QString KidsMode::exitByVoice(const QString &spkId, const QString &spkName, double p, bool ear)
{
    if (!active())
        return QStringLiteral("inactive");
    QStringList ids;
    for (const QVariant &v : voiceAdults()) ids << v.toMap().value(QStringLiteral("id")).toString();
    const VoiceKids::Exit e = VoiceKids::mayExit({spkId, spkName, p, ear}, ids);
    // Numbers and the profile's name only — never the words (Haiku's rule for the log).
    qInfo().noquote() << QStringLiteral("KidsMode: «выключи» by voice — %1 (speaker %2 p=%3, Ear %4, %5 listed)")
                             .arg(e == VoiceKids::Exit::Allowed ? QStringLiteral("allowed") : VoiceKids::exitCode(e),
                                  spkName.isEmpty() ? QStringLiteral("?") : spkName)
                             .arg(p, 0, 'f', 2).arg(ear ? QStringLiteral("deciding") : QStringLiteral("not deciding"))
                             .arg(ids.size());
    if (e != VoiceKids::Exit::Allowed)
        return VoiceKids::exitCode(e);
    leave();
    return QString();
}

QString KidsMode::voiceRefusal(const QString &code, const QString &spkName) const
{
    const VoiceKids::Exit e = code == QLatin1String("noear") ? VoiceKids::Exit::NoEar
                            : code == QLatin1String("notlisted") ? VoiceKids::Exit::NotListed
                                                                 : VoiceKids::Exit::Unknown;
    return VoiceKids::refusal(e, spkName);
}

int KidsMode::titleScore(const QString &query, const QString &title) const
{
    return VoiceKids::titleScore(query, title);
}

void KidsMode::setup(const QString &pin, const QVariantList &voices)
{
    if (m_busy || configured())
        return;
    if (umpGatewayBase().isEmpty()) {
        emit setupDone(false, QStringLiteral("Нужна связь с ПК"));
        return;
    }
    setBusy(true);
    // An explicit id: the gateway makes one from the name, and a Russian name slugs to "profile".
    const QJsonObject body{{QStringLiteral("id"), QStringLiteral("kids")},
                           {QStringLiteral("name"), QStringLiteral("Дети")}, {QStringLiteral("isKids"), true},
                           {QStringLiteral("maxAge"), 0}, {QStringLiteral("pin"), pin},
                           {QStringLiteral("voiceAdults"), QJsonArray::fromVariantList(voices)}};
    QNetworkReply *reply = m_nam->post(gatewayRequest(QStringLiteral("/api/profiles")),
                                       QJsonDocument(body).toJson(QJsonDocument::Compact));
    connect(reply, &QNetworkReply::finished, this, [this, reply, pin] {
        reply->deleteLater();
        setBusy(false);
        const QJsonObject p = QJsonDocument::fromJson(reply->readAll()).object();
        const QString id = p.value(QStringLiteral("id")).toString();
        if (reply->error() != QNetworkReply::NoError || id.isEmpty()) {
            emit setupDone(false, umpReplyReachedGateway(reply) ? QStringLiteral("ПК не принял профиль")
                                                                : QStringLiteral("ПК не ответил"));
            return;
        }
        m_s.setValue(QStringLiteral("kidsId"), id);
        m_s.setValue(QStringLiteral("kidsName"), p.value(QStringLiteral("name")).toString());
        m_s.setValue(QStringLiteral("kidsHasPin"), true);
        m_s.setValue(QStringLiteral("kidsPinHash"), pinHash(pin));
        storeVoices(p.value(QStringLiteral("voiceAdults")).toArray());
        m_s.sync();
        emit profileChanged();
        emit setupDone(true, QString());
        enter();
    });
}

void KidsMode::enter()
{
    if (active() || !configured() || kidsName().isEmpty())
        return;
    // The raw stored name, empty included: leaving restores exactly what was there.
    m_s.setValue(QStringLiteral("adultProfileName"), m_s.value(QStringLiteral("profileName")).toString());
    m_s.setValue(QStringLiteral("profileName"), kidsName());
    m_s.setValue(QStringLiteral("kidsMode"), true);
    if (qGuiApp->applicationState() == Qt::ApplicationActive)
        stampSeen(QDateTime::currentMSecsSinceEpoch(), false);   // free: the sync below writes the file anyway
    m_s.sync();
    qInfo().noquote() << "KidsMode: on, profile" << kidsName();
    emit activeChanged();
}

void KidsMode::leave()
{
    if (!active())
        return;
    const QString adult = m_s.value(QStringLiteral("adultProfileName")).toString();
    if (adult.isEmpty())
        m_s.remove(QStringLiteral("profileName"));
    else
        m_s.setValue(QStringLiteral("profileName"), adult);
    m_s.remove(QStringLiteral("adultProfileName"));
    m_s.setValue(QStringLiteral("kidsMode"), false);
    // A grown-up let the child out: the row and its break were today's rule for the child, not a debt for next time.
    clearRow();
    // The child keeps an active break when an adult briefly switches profiles.
    if (qGuiApp->applicationState() == Qt::ApplicationActive)
        stampSeen(QDateTime::currentMSecsSinceEpoch(), false);   // free: the sync below writes the file anyway
    m_s.sync();
    m_localFails = 0;
    qInfo().noquote() << "KidsMode: off";
    emit activeChanged();
    emit exited();
}

void KidsMode::exitTrusted() { leave(); }

int KidsMode::localWaitSec() const
{
    const qint64 left = m_localLockedUntil - QDateTime::currentMSecsSinceEpoch();
    return left > 0 ? int((left + 999) / 1000) : 0;
}

void KidsMode::localFail()
{
    if (++m_localFails < 3)
        return;
    m_localFails = 0;
    m_localLockedUntil = QDateTime::currentMSecsSinceEpoch() + 60 * 1000;
}

void KidsMode::tryExit(const QString &pin)
{
    if (!active() || m_busy)
        return;
    // The PC did not answer (or is not configured): the hash of the last PIN it accepted.
    auto checkHere = [this, pin] {
        const QString want = m_s.value(QStringLiteral("kidsPinHash")).toString();
        if (want.isEmpty()) {
            emit exitRefused(QStringLiteral("Нет связи с ПК — PIN не проверить"), 0);
            return;
        }
        if (const int w = localWaitSec(); w > 0) {
            emit exitRefused(QStringLiteral("Слишком много попыток"), w);
            return;
        }
        if (pinHash(pin) != want) {
            localFail();
            const int w = localWaitSec();
            emit exitRefused(w > 0 ? QStringLiteral("Слишком много попыток") : QStringLiteral("Неверный PIN"), w);
            return;
        }
        leave();
    };
    if (umpGatewayBase().isEmpty() || !configured()) {
        checkHere();
        return;
    }
    setBusy(true);
    const QJsonObject body{{QStringLiteral("id"), m_s.value(QStringLiteral("kidsId")).toString()},
                           {QStringLiteral("pin"), pin}};
    QNetworkReply *reply = m_nam->post(gatewayRequest(QStringLiteral("/api/profiles/verify")),
                                       QJsonDocument(body).toJson(QJsonDocument::Compact));
    connect(reply, &QNetworkReply::finished, this, [this, reply, pin, checkHere] {
        reply->deleteLater();
        setBusy(false);
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QJsonObject r = QJsonDocument::fromJson(reply->readAll()).object();
        // No answer, or a gateway that no longer knows the profile: the local check.
        if (!umpReplyReachedGateway(reply) || status == 404) {
            checkHere();
            return;
        }
        if (status == 429) {
            emit exitRefused(QStringLiteral("Слишком много попыток"), r.value(QStringLiteral("retryAfterSec")).toInt(60));
            return;
        }
        if (status != 200 || !r.value(QStringLiteral("ok")).toBool()) {
            emit exitRefused(QStringLiteral("Неверный PIN"), 0);
            return;
        }
        m_s.setValue(QStringLiteral("kidsPinHash"), pinHash(pin));   // what the PC accepted, for when it is off
        leave();
    });
}
