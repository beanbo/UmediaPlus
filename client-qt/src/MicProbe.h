#pragma once
// Microphone probe for the "TV that listens without Alice" experiment: can this app hear the room
// through the TV's microphones at all? Driven from the PC through the remote queue —
//   POST /api/remote {action:"micprobe", arg:{seconds:4, clips:true}}            survey every source
//   POST /api/remote {action:"micwatch", arg:{source:6, seconds:300, rise:12}}   always-on listening
//   POST /api/remote {action:"micstop"}
// — and reporting into tv_debug.log on the gateway (lines "MIC ..."; audio as "MIC CLIP" base64).
// The recording itself is org.umediaplus.UmpMicProbe (Java, its own thread); this class only asks
// for the RECORD_AUDIO permission (the TV shows the system dialog once) and starts it.
// Off Android everything is a no-op.
#include <QObject>
#include <QVariant>
#include <functional>
#include <QtQml/qqmlregistration.h>

class MicProbe : public QObject
{
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON
public:
    explicit MicProbe(QObject *parent = nullptr) : QObject(parent) {}

    Q_INVOKABLE void survey(const QVariant &arg);
    Q_INVOKABLE void watch(const QVariant &arg);
    Q_INVOKABLE void stop();

private:
    void withPermission(const std::function<void()> &go);
};
