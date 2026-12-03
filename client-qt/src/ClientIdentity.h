#pragma once
#include "config.h"
#include "ump_build_identity.h"
#include <QNetworkRequest>
#include <QSettings>
#include <QUuid>

namespace UmpClient {
inline QByteArray device() {
    static const QByteArray id = [] {
        QSettings settings;
        auto value = settings.value("remote/deviceId").toByteArray();
        if (value.isEmpty()) {
            value = QUuid::createUuid().toByteArray(QUuid::WithoutBraces);
            settings.setValue("remote/deviceId", value);
        }
        return value;
    }();
    return id;
}
inline void identify(QNetworkRequest &req) {
    req.setRawHeader("X-UMP-Device", device());
    req.setRawHeader("X-UMP-Viewer", QUrl::toPercentEncoding(QSettings().value("profileName", QStringLiteral("Зритель")).toString()));
#ifdef Q_OS_ANDROID
    req.setRawHeader("X-UMP-Platform", "tv");
#else
    req.setRawHeader("X-UMP-Platform", "pc");
#endif
    req.setRawHeader("X-UMP-Build", UMP_BUILD_ID);
    req.setRawHeader("X-UMP-Built-At", UMP_BUILT_AT);
    req.setRawHeader("X-UMP-Version", QByteArray::number(UMP_VERSION_CODE));
}
}
