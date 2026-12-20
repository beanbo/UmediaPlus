#pragma once
#include <QDateTime>
#include <QObject>
#include <QSettings>
#include <QString>
#include <QtQml/qqmlregistration.h>
#include "config.h"   // UMP_DEFAULT_SERVER_IP / UMP_DEFAULT_USE_GATEWAY

// Persistent user settings (QSettings-backed). Exposed to QML as a singleton.
class Settings : public QObject
{
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON
    Q_PROPERTY(bool largeText READ largeText WRITE setLargeText NOTIFY changed)
    Q_PROPERTY(bool reduceMotion READ reduceMotion WRITE setReduceMotion NOTIFY changed)
    Q_PROPERTY(bool familyViewing READ familyViewing WRITE setFamilyViewing NOTIFY changed)
    Q_PROPERTY(bool albumRadio READ albumRadio WRITE setAlbumRadio NOTIFY changed)
    Q_PROPERTY(qint64 episodeSleepUntil READ episodeSleepUntil NOTIFY changed)
    Q_PROPERTY(bool hideEpisodeSpoilers READ hideEpisodeSpoilers WRITE setHideEpisodeSpoilers NOTIFY changed)
    Q_PROPERTY(QString subtitlePreset READ subtitlePreset WRITE setSubtitlePreset NOTIFY changed)
    Q_PROPERTY(int subtitleBottom READ subtitleBottom WRITE setSubtitleBottom NOTIFY changed)
    Q_PROPERTY(QString defaultSource READ defaultSource WRITE setDefaultSource NOTIFY changed)
    Q_PROPERTY(QStringList observedDubs READ observedDubs NOTIFY changed)
    Q_PROPERTY(QString defaultDub    READ defaultDub    WRITE setDefaultDub    NOTIFY changed)
    Q_PROPERTY(QString quality       READ quality       WRITE setQuality       NOTIFY changed)
    Q_PROPERTY(bool    autoNext      READ autoNext      WRITE setAutoNext      NOTIFY changed)
    Q_PROPERTY(bool    skipIntro     READ skipIntro     WRITE setSkipIntro     NOTIFY changed)
    Q_PROPERTY(int     showSkipIntroRev READ showSkipIntroRev NOTIFY changed)
    Q_PROPERTY(bool    uiSound       READ uiSound       WRITE setUiSound       NOTIFY changed)
    Q_PROPERTY(int     syncMs        READ syncMs        WRITE setSyncMs        NOTIFY changed)
    Q_PROPERTY(QString serverIp      READ serverIp      WRITE setServerIp      NOTIFY changed)
    Q_PROPERTY(bool    useGateway    READ useGateway    WRITE setUseGateway    NOTIFY changed)
    // RTX Video Super Resolution (NVIDIA, Windows-only GPU path; ignored otherwise).
    Q_PROPERTY(bool    videoEnhance  READ videoEnhance  WRITE setVideoEnhance  NOTIFY changed)
    // Active viewer profile (display name shown on the Settings card / used by "Сменить профиль").
    Q_PROPERTY(QString profileName   READ profileName   WRITE setProfileName   NOTIFY changed)
    // #41: hide finished movies from the catalog (the gateway filters them when this is on; read by
    // Catalog::loadFromGateway, which appends ?hideWatched=1). Takes effect on the next catalog load.
    Q_PROPERTY(bool    hideWatched   READ hideWatched   WRITE setHideWatched   NOTIFY changed)
    // Android: hardware decoding onto the TV's video plane (the translucent window + SurfaceView
    // layer every Android engine renders into). Default ON on Android since the video plane became
    // the production path (tv_debug.log: 186 "decoder: hardware" sessions, 0 software) and the Media3
    // engine only has an output there — a reinstall used to silently drop the TV back to the slow
    // texture path with every plane fix switched off. Desktop default unchanged (OFF, and unused).
    // The WINDOW side of it (translucency) is decided once at startup (main.cpp), so turning it on
    // needs an app restart; the per-playback side follows the value at the next play().
    Q_PROPERTY(bool    hwDecode      READ hwDecode      WRITE setHwDecode      NOTIFY changed)
    // On-screen diagnostics overlay (fps / decoder / stage). Off by default; the telemetry itself
    // keeps running quietly so a problem can still be diagnosed from the gateway log.
    Q_PROPERTY(bool    debugHud      READ debugHud      WRITE setDebugHud      NOTIFY changed)
    // Android: send AC3/E-AC3/DTS to the TV or receiver as a bitstream instead of decoding and
    // downmixing them to stereo ourselves (libVLC's --spdif). OFF by default and deliberately so:
    // when the far end cannot decode the format there is no fallback and no error — just silence.
    // Applies to the next playback start.
    Q_PROPERTY(bool    audioPassthrough READ audioPassthrough WRITE setAudioPassthrough NOTIFY changed)
    // «Ровная громкость»: quiet scenes louder, loud scenes quieter, every film near the same level, so one
    // volume suits them all (asked for 06.11.2026 after «Я, робот»). ON by default. The player binds its
    // VlcVideoItem.audioNormalize to it, and its extras panel toggles THIS (it used to be a per-film
    // switch that reset with every open, so it was never on). ExoPlayer: live; libVLC: next player.
    Q_PROPERTY(bool    audioLevel    READ audioLevel    WRITE setAudioLevel    NOTIFY changed)
    // DIRECT MODE override. "auto" (default) = follow the gateway circuit breaker; "on" = always
    // talk to umedia.click straight from the TV; "off" = never, keep waiting for the gateway.
    // A plain bool would not express "auto", and the manual settings exist so a flaky network can be
    // pinned to one behaviour instead of flapping between the two mid-evening.
    Q_PROPERTY(QString directMode    READ directMode    WRITE setDirectMode    NOTIFY changed)
    // Android TV playback engine: "auto" (default) = Media3/ExoPlayer when the video plane is on,
    // libVLC otherwise and as the automatic fallback when ExoPlayer cannot open a file; "exo" / "vlc"
    // pin one. Env UMP_ENGINE (also via ump_launch.env) overrides it. The effective choice is
    // EngineChoice.h (player and gateway request alike); the desktop always plays through libVLC.
    Q_PROPERTY(QString playerEngine  READ playerEngine  WRITE setPlayerEngine  NOTIFY changed)
public:
    explicit Settings(QObject *parent = nullptr) : QObject(parent) {}

    // The ONE place the hwDecode default lives. Read by main.cpp (window translucency, the
    // platformVideoPlane context property) and VlcVideoItem (prewarm, every play()) without a
    // Settings instance — each of those used to spell its own `false` default, and four copies of a
    // default is how one of them ends up disagreeing with the others.
    static bool hwDecodeDefault()
    {
#ifdef Q_OS_ANDROID
        return true;
#else
        return false;
#endif
    }
    static bool hwDecodeEnabled() { return QSettings().value("hwDecode", hwDecodeDefault()).toBool(); }

    bool largeText() const { return m_s.value("largeText", false).toBool(); }
    bool reduceMotion() const { return m_s.value("reduceMotion", false).toBool(); }
    bool familyViewing() const { return m_s.value("familyViewing", false).toBool(); }
    void setFamilyViewing(bool v) { put("familyViewing", v, familyViewing()); }
    bool albumRadio() const { return m_s.value("albumRadio", true).toBool(); }
    void setLargeText(bool v) { put("largeText", v, largeText()); }
    void setReduceMotion(bool v) { put("reduceMotion", v, reduceMotion()); }
    void setAlbumRadio(bool v) { put("albumRadio", v, albumRadio()); }

    QString defaultSource() const { return m_s.value("defaultSource", "Umedia").toString(); }
    QString defaultDub()    const { return m_s.value("defaultDub", "LostFilm").toString(); }
    QString quality()       const { return m_s.value("quality", "Авто").toString(); }
    bool    autoNext()      const { return m_s.value("autoNext", true).toBool(); }
    bool    skipIntro()     const { return m_s.value("skipIntro", true).toBool(); }
    bool    uiSound()       const { return m_s.value("uiSound", false).toBool(); }
    int     syncMs()        const { return m_s.value("syncMs", 0).toInt(); }
    QString serverIp()      const { return m_s.value("serverIp", UMP_DEFAULT_SERVER_IP).toString(); }
    bool    useGateway()    const { return m_s.value("useGateway", UMP_DEFAULT_USE_GATEWAY != 0).toBool(); }
    bool    videoEnhance()  const { return m_s.value("videoEnhance", false).toBool(); }
    // The grown-up nobody named is the owner. Until 1.29.0 it was the placeholder «Гость», and the TV's whole
    // history was filed under it — ProgressStore::renameDefaultProfile moves it once.
    QString profileName()   const { return m_s.value("profileName", "Зритель").toString(); }
    bool    hideWatched()   const { return m_s.value("hideWatched", false).toBool(); }
    bool    hwDecode()      const { return m_s.value("hwDecode", hwDecodeDefault()).toBool(); }
    bool    debugHud()      const { return m_s.value("debugHud", false).toBool(); }
    bool    audioPassthrough() const { return m_s.value("audioPassthrough", false).toBool(); }
    bool    audioLevel()    const { return m_s.value("audioLevel", true).toBool(); }
    QString directMode()    const { return m_s.value("directMode", "auto").toString(); }
    QString playerEngine()  const { return m_s.value("playerEngine", "auto").toString(); }

    void setDefaultSource(const QString &v) { put("defaultSource", v, defaultSource()); }
    void setDefaultDub(const QString &v)    { put("defaultDub", v, defaultDub()); }
    void setQuality(const QString &v)       { put("quality", v, quality()); }
    void setAutoNext(bool v)                { put("autoNext", v, autoNext()); }
    void setSkipIntro(bool v)               { put("skipIntro", v, skipIntro()); }
    void setUiSound(bool v)                 { put("uiSound", v, uiSound()); }
    void setSyncMs(int v)                   { put("syncMs", v, syncMs()); }
    void setServerIp(const QString &v)      { put("serverIp", v, serverIp()); }
    void setUseGateway(bool v)              { put("useGateway", v, useGateway()); }
    void setVideoEnhance(bool v)            { put("videoEnhance", v, videoEnhance()); }
    void setProfileName(const QString &v)   { put("profileName", v.trimmed().isEmpty() ? profileName() : v.trimmed(), profileName()); }
    void setHideWatched(bool v)             { put("hideWatched", v, hideWatched()); }
    void setHwDecode(bool v)                { put("hwDecode", v, hwDecode()); }
    void setDebugHud(bool v)                { put("debugHud", v, debugHud()); }
    void setAudioPassthrough(bool v)        { put("audioPassthrough", v, audioPassthrough()); }
    void setAudioLevel(bool v)              { put("audioLevel", v, audioLevel()); }
    void setDirectMode(const QString &v)    { const QString n = (v == "on" || v == "off") ? v : QStringLiteral("auto");
                                              put("directMode", n, directMode()); }
    void setPlayerEngine(const QString &v)  { const QString n = (v == "exo" || v == "vlc") ? v : QStringLiteral("auto");
                                              put("playerEngine", n, playerEngine()); }

    // #17 per-show A/V default: remember the audio track (by human label) the user picked for a show, so
    // the NEXT episode of that show auto-selects the same dub. Keyed by the show/title id, profile-scoped.
    Q_INVOKABLE void setEpisodeSleep(bool on) {
        const auto now=QDateTime::currentDateTime();
        auto morning=QDateTime(now.date(),QTime(6,0));
        if (morning<=now) morning=morning.addDays(1);
        const auto until=on ? morning.toMSecsSinceEpoch() : qint64(0);
        if (until!=episodeSleepUntil()) { m_s.setValue("episodeSleepUntil/"+profileName(),until); emit changed(); }
    }
    qint64 episodeSleepUntil() const { return m_s.value("episodeSleepUntil/"+profileName(),0).toLongLong(); }
    bool hideEpisodeSpoilers() const { return m_s.value("hideEpisodeSpoilers",false).toBool(); }
    void setHideEpisodeSpoilers(bool v) { put("hideEpisodeSpoilers",v,hideEpisodeSpoilers()); }
    QString subtitlePreset() const { return m_s.value("subtitlePreset","outline").toString(); }
    void setSubtitlePreset(const QString &v) { put("subtitlePreset",v=="box"?v:QStringLiteral("outline"),subtitlePreset()); }
    int subtitleBottom() const { return m_s.value("subtitleBottom",5).toInt(); }
    void setSubtitleBottom(int v) { put("subtitleBottom",qBound(2,v,22),subtitleBottom()); }
    Q_INVOKABLE void setShowSource(const QString &id,const QString &source) {
        if (!id.isEmpty()) { m_s.setValue("showSource/"+profileName()+"/"+id,source.isEmpty()?QStringLiteral("@auto"):source); emit changed(); }
    }
    Q_INVOKABLE QString sourceFor(const QString &id,const QVariantList &offers,const QString &explicitSource) const {
        if (!explicitSource.isEmpty()) {
            if (offers.isEmpty()) return explicitSource;
            for (const auto &offer:offers) if (offer.toMap().value("source").toString()==explicitSource) return explicitSource;
        }
        const QString saved=m_s.value("showSource/"+profileName()+"/"+id).toString();
        if (saved=="@auto") return {};
        for (auto wanted : {saved,defaultSource()}) {
            wanted=wanted.trimmed().toLower();
            if (wanted=="hdd" || wanted=="на hdd") wanted="local";
            for (const auto &v:offers) {
                auto source=v.toMap().value("source").toString();
                if (source.toLower()==wanted) return source;
            }
        }
        return {};
    }
    QStringList observedDubs() const { return m_s.value("observedDubs").toStringList(); }
    Q_INVOKABLE void rememberAudioTracks(const QVariantList &tracks) {
        auto names=observedDubs();
        const auto initial=names;
        for (const auto &v:tracks) {
            const auto name=v.toMap().value("name").toString().trimmed();
            if (names.size()<48 && !name.isEmpty() && name.size()<=100 && !names.contains(name,Qt::CaseInsensitive)) names.append(name);
        }
        if (names!=initial) { m_s.setValue("observedDubs",names); emit changed(); }
    }
    Q_INVOKABLE QString audioFor(const QString &id,const QVariantList &tracks) const {
        for (auto wanted : {showAudio(id),defaultDub()}) {
            wanted=wanted.trimmed();
            if (wanted.isEmpty()) continue;
            for (const auto &v:tracks) {
                const auto t=v.toMap();
                if (t.value("name").toString().compare(wanted,Qt::CaseInsensitive)==0) return t.value("id").toString();
            }
            for (const auto &v:tracks) {
                const auto t=v.toMap();
                if (t.value("name").toString().contains(wanted,Qt::CaseInsensitive)) return t.value("id").toString();
            }
        }
        return {};
    }
    Q_INVOKABLE void setShowAudio(const QString &showId, const QString &trackName) {
        if (showId.isEmpty()) return;
        m_s.setValue("showAudio/" + profileName() + "/" + showId, trackName);
        m_s.sync();
    }
    Q_INVOKABLE QString showAudio(const QString &showId) const {
        if (showId.isEmpty()) return {};
        return m_s.value("showAudio/" + profileName() + "/" + showId, "").toString();
    }
    // Per-series auto-skip override: turns automatic intro/leader skipping on or off for one show
    // without touching the global `skipIntro` setting or any other series.
    int showSkipIntroRev() const { return m_showSkipIntroRev; }
    Q_INVOKABLE bool hasShowSkipIntro(const QString &showId) const {
        return !showId.isEmpty() && m_s.contains("showSkipIntro/" + showId);
    }
    Q_INVOKABLE bool skipIntroFor(const QString &showId) const {
        if (!showId.isEmpty() && m_s.contains("showSkipIntro/" + showId))
            return m_s.value("showSkipIntro/" + showId).toBool();
        return skipIntro();
    }
    Q_INVOKABLE void setShowSkipIntro(const QString &showId, bool on) {
        if (showId.isEmpty()) return;
        m_s.setValue("showSkipIntro/" + showId, on);
        m_s.sync();
        ++m_showSkipIntroRev;
        emit changed();
    }
    Q_INVOKABLE void clearShowSkipIntro(const QString &showId) {
        if (showId.isEmpty() || !m_s.contains("showSkipIntro/" + showId)) return;
        m_s.remove("showSkipIntro/" + showId);
        m_s.sync();
        ++m_showSkipIntroRev;
        emit changed();
    }
    // Something else wrote a key this object exposes (KidsMode swaps profileName): re-notify QML.
    Q_INVOKABLE void reread() { emit changed(); }

signals:
    void changed();

private:
    template <class T>
    void put(const char *key, const T &v, const T &cur) {
        if (v == cur) return;
        m_s.setValue(key, v);
        m_s.sync();   // flush so a fresh QSettings elsewhere (e.g. VlcVideoItem reading videoEnhance
                      // on reload) sees the new value immediately, not a stale cached one
        emit changed();
    }
    mutable QSettings m_s;
    int m_showSkipIntroRev = 0;
};
