#pragma once
// What picture this client can decode, for the gateway to pick a YouTube video's format by (docs/25 «4K»).
// YouTube serves H.264 only up to 1080p; 1440p and 2160p exist in VP9 and AV1 alone. Which of those the TV
// decodes in HARDWARE (a software VP9/AV1 decoder cannot keep up with 4K on this box) is asked of Android's
// MediaCodecList once per process: for each codec, the largest of 2160/1440/1080/720 lines it decodes at 30
// and at 60 frames a second. Sent with every /api/streams request as
//     vcaps=avc1.<h30>.<h60>,vp9.<h30>.<h60>,av01.<h30>.<h60>        e.g. avc1.1080.1080,vp9.2160.2160,av01.0.0
// (0 = no hardware decoder). A PC (libVLC decodes all three itself) says 2160 everywhere, AV1 at 60 aside.
// The answer is logged once to the debug relay («video caps: …»), so tv_debug.log shows what the TV has.
#include <QString>
#include <QStringList>
#include <QThreadPool>

#include "DebugRelay.h"

#if defined(Q_OS_ANDROID)
#include <QCoreApplication>
#include <QJniEnvironment>
#include <QJniObject>
#endif

// Asked once per process. The MediaCodecList walk is a binder round trip per codec: 161 ms on the emulator, on
// the GUI thread of the first play (Streams::resolveAsync, the sampler's stacks 03.11.2026), several times that on
// the TV. umpVideoCapsPrewarm() starts it on a pool thread at startup; a play that comes first waits for that
// one answer (a function-local static: the second caller blocks until the first has it), as it computed it before.
inline QString umpVideoCaps()
{
    static const QString caps = [] {
        struct Codec { const char *mime; const char *name; int h30 = 0; int h60 = 0; QStringList by; };
        Codec codecs[] = {{"video/avc", "avc1"}, {"video/x-vnd.on2.vp9", "vp9"}, {"video/av01", "av01"}};
#if defined(Q_OS_ANDROID)
        QJniEnvironment env;
        QJniObject list("android/media/MediaCodecList", "(I)V", jint(0));   // REGULAR_CODECS
        QJniObject infos = list.isValid()
            ? list.callObjectMethod("getCodecInfos", "()[Landroid/media/MediaCodecInfo;") : QJniObject();
        env.checkAndClearExceptions();
        const auto infoArr = static_cast<jobjectArray>(infos.object());
        const jsize n = infoArr ? env->GetArrayLength(infoArr) : 0;
        const bool sdk29 = QNativeInterface::QAndroidApplication::sdkVersion() >= 29;
        for (jsize i = 0; i < n; ++i) {
            QJniObject info = QJniObject::fromLocalRef(env->GetObjectArrayElement(infoArr, i));
            if (!info.isValid() || info.callMethod<jboolean>("isEncoder")) continue;
            const QString name = info.callObjectMethod("getName", "()Ljava/lang/String;").toString();
            const QString low = name.toLower();
            // The same rule as UmpExoPlayer.isHardware: the platform says so from Android 10, the name before.
            bool hw = !(low.startsWith(QLatin1String("c2.android.")) || low.startsWith(QLatin1String("omx.google."))
                        || low.contains(QLatin1String("ffmpeg")));
            if (sdk29) hw = info.callMethod<jboolean>("isHardwareAccelerated");
            env.checkAndClearExceptions();
            if (!hw) continue;
            QJniObject types = info.callObjectMethod("getSupportedTypes", "()[Ljava/lang/String;");
            const auto typeArr = static_cast<jobjectArray>(types.object());
            const jsize tn = typeArr ? env->GetArrayLength(typeArr) : 0;
            QStringList mimes;
            for (jsize t = 0; t < tn; ++t)
                mimes << QJniObject::fromLocalRef(env->GetObjectArrayElement(typeArr, t)).toString().toLower();
            for (Codec &c : codecs) {
                if (!mimes.contains(QLatin1String(c.mime))) continue;
                QJniObject cc = info.callObjectMethod("getCapabilitiesForType",
                                                      "(Ljava/lang/String;)Landroid/media/MediaCodecInfo$CodecCapabilities;",
                                                      QJniObject::fromString(QLatin1String(c.mime)).object<jstring>());
                QJniObject vc = cc.isValid()
                    ? cc.callObjectMethod("getVideoCapabilities", "()Landroid/media/MediaCodecInfo$VideoCapabilities;")
                    : QJniObject();
                if (env.checkAndClearExceptions() || !vc.isValid()) continue;
                const int sizes[][2] = {{3840, 2160}, {2560, 1440}, {1920, 1080}, {1280, 720}};
                for (const auto &wh : sizes) {
                    const int w = wh[0], h = wh[1];
                    if (c.h30 < h && vc.callMethod<jboolean>("areSizeAndRateSupported", "(IID)Z", jint(w), jint(h), jdouble(30.0))) c.h30 = h;
                    if (c.h60 < h && vc.callMethod<jboolean>("areSizeAndRateSupported", "(IID)Z", jint(w), jint(h), jdouble(60.0))) c.h60 = h;
                    env.checkAndClearExceptions();
                }
                c.by << name;
            }
        }
#else
        // libVLC on a PC: its own decoders (dav1d for AV1 — 4K60 AV1 in software is too much for some).
        codecs[0].h30 = codecs[0].h60 = 2160;
        codecs[1].h30 = codecs[1].h60 = 2160;
        codecs[2].h30 = 2160; codecs[2].h60 = 1080;
#endif
        QStringList parts, said;
        for (const Codec &c : codecs) {
            parts << QStringLiteral("%1.%2.%3").arg(QLatin1String(c.name)).arg(c.h30).arg(c.h60);
            said << QStringLiteral("%1 %2p30/%3p60%4").arg(QLatin1String(c.name)).arg(c.h30).arg(c.h60)
                        .arg(c.by.isEmpty() ? QString() : QStringLiteral(" (") + c.by.join(QStringLiteral(", ")) + QLatin1Char(')'));
        }
        UmpDebug::note(QStringLiteral("video caps: ") + said.join(QStringLiteral("; ")));
        return parts.join(QLatin1Char(','));
    }();
    return caps;
}

// Called once the UI is up (VlcVideoItem::prewarmAndroidSurface): the answer is in by the first play.
inline void umpVideoCapsPrewarm()
{
    QThreadPool::globalInstance()->start([] { umpVideoCaps(); });
}
