#include "ScreenAwake.h"

#include <QSet>
#include "DebugRelay.h"

#if defined(Q_OS_ANDROID)
#include <QCoreApplication>
#include <QJniObject>
#include <QVariant>
#elif defined(Q_OS_WIN)
// Declared by hand instead of dragging in <windows.h> here (its min/max macros poison Qt headers);
// the signature is token-identical to winbase.h's, so both declarations may coexist.
extern "C" __declspec(dllimport) unsigned long __stdcall SetThreadExecutionState(unsigned long flags);
#endif

namespace {

QSet<const void *> s_holds;
bool s_applied = false;

void apply()
{
    const bool on = !s_holds.isEmpty();
    if (on == s_applied) return;
    s_applied = on;
#if defined(Q_OS_ANDROID)
    // FLAG_KEEP_SCREEN_ON lives on the Activity's WINDOW, and window flags may only be touched from
    // the Android UI thread. Posts keep their order, so the last one wins.
    QNativeInterface::QAndroidApplication::runOnAndroidMainThread([on]() -> QVariant {
        QJniObject activity = QNativeInterface::QAndroidApplication::context();
        if (!activity.isValid()) return QVariant();
        QJniObject window = activity.callObjectMethod("getWindow", "()Landroid/view/Window;");
        if (!window.isValid()) return QVariant();
        const jint FLAG_KEEP_SCREEN_ON = 0x00000080;   // WindowManager.LayoutParams
        window.callMethod<void>(on ? "addFlags" : "clearFlags", "(I)V", FLAG_KEEP_SCREEN_ON);
        return QVariant();
    });
#elif defined(Q_OS_WIN)
    // ES_CONTINUOUS on its own is the release: it puts the idle timers back under system control.
    // Not spelled ES_*: in the libVLC 4 (D3D11) build <windows.h> IS pulled in, and winbase.h
    // defines those names as macros — a same-named local then failed to parse and broke that build.
    const unsigned long kEsContinuous = 0x80000000u, kEsSystemRequired = 0x1u, kEsDisplayRequired = 0x2u;
    SetThreadExecutionState(on ? (kEsContinuous | kEsSystemRequired | kEsDisplayRequired)
                               : kEsContinuous);
#endif
    UmpDebug::note(QStringLiteral("screen-awake %1 (holds %2)")
                       .arg(on ? QStringLiteral("on") : QStringLiteral("off"))
                       .arg(s_holds.size()));
}

} // namespace

namespace UmpScreenAwake {

void hold(const void *owner, bool on)
{
    if (!owner) return;
    if (on) s_holds.insert(owner);
    else s_holds.remove(owner);
    apply();
}

} // namespace UmpScreenAwake
