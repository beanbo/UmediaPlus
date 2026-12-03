#pragma once
// Third implementation of the core IHttpClient port, this one backed by Qt's QNetworkAccessManager.
// The port exists precisely so an adapter can be driven by any transport (docs/12): the gateway
// injects the cpp-httplib client, the unit tests inject a fixture-serving fake, and the TV client
// injects THIS one to talk to umedia.click directly when the gateway is unreachable. Reusing the
// port means client and server run the SAME UmediaAdapter/UmediaXml code — no second parser to
// drift out of sync (the audit already flagged adapter↔server duplication as a live fragility).
//
// THREADING: get()/post() are synchronous — they spin a nested QEventLoop, exactly like the
// gateway-facing calls in Streams.h/Catalog.cpp do. That is only acceptable OFF the GUI thread:
// Android's ANR watchdog fires past ~5 s of undispatched input, and a umedia walk takes 1-3 s.
// Construct this on the worker thread (UmediaDirect does) and never call it from the GUI thread.
#include <QByteArray>
#include <QEventLoop>
#include <QNetworkAccessManager>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QString>
#include <QTimer>
#include <QUrl>

#include <string>

#include "ports/IHttpClient.h"

namespace ump {

class QtHttpClient : public IHttpClient {
public:
    QtHttpClient()
    {
        // Android uses the device's network configuration; the standalone desktop transport keeps its existing policy.
#if !defined(Q_OS_ANDROID)
        m_nam.setProxy(QNetworkProxy(QNetworkProxy::NoProxy));
#endif
        // Mirrors HttplibHttpClient::configure — a whole request (connect + read) may take this long.
        m_nam.setTransferTimeout(kTimeoutMs);
    }

    Result<HttpResponse> get(const std::string &url, const HttpHeaders &headers = {}) override
    {
        return run("GET", url, headers, {}, {});
    }

    Result<HttpResponse> mediaHead(const std::string &url, HttpHeaders headers)
    {
        constexpr qint64 limit = 768 * 1024;
        headers["Range"] = "bytes=0-" + std::to_string(limit - 1);
        return run("GET", url, headers, {}, {}, limit, 3000);
    }

    Result<HttpResponse> post(const std::string &url, const std::string &body,
                              const std::string &contentType = "application/json",
                              const HttpHeaders &headers = {}) override
    {
        return run("POST", url, headers, body, contentType);
    }

private:
    static constexpr int kTimeoutMs = 20000;

    Result<HttpResponse> run(const char *method, const std::string &url, const HttpHeaders &headers,
                             const std::string &body, const std::string &contentType,
                             qint64 limit = 0, int budgetMs = kTimeoutMs + 2000)
    {
        QUrl qurl = QUrl::fromEncoded(QByteArray::fromStdString(url));
#if defined(UMP_BUILD_UI_CHECKS) && !defined(Q_OS_ANDROID)
        // The private TV-client fixture has its own loopback origin, separate from the gateway fixture.
        const int port = qEnvironmentVariableIntValue("UMP_TEST_TV_LISTING_PORT");
        if (port > 0 && port <= 65535 && qurl.host() == QStringLiteral("umedia.click")) {
            qurl.setScheme(QStringLiteral("http")); qurl.setHost(QStringLiteral("127.0.0.1")); qurl.setPort(port);
        }
#endif
        if (!qurl.isValid())
            return SourceError::Network;

        QNetworkRequest req(qurl);
        // httplib's client follows redirects; umedia's CDN links do redirect, so match that or the
        // adapter would treat a 302 as an unparseable body.
        req.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                         QVariant::fromValue(QNetworkRequest::NoLessSafeRedirectPolicy));
        for (const auto &[k, v] : headers)
            req.setRawHeader(QByteArray::fromStdString(k), QByteArray::fromStdString(v));
        if (!contentType.empty())
            req.setHeader(QNetworkRequest::ContentTypeHeader, QString::fromStdString(contentType));

        QNetworkReply *reply = (QByteArray(method) == "POST")
                                   ? m_nam.post(req, QByteArray::fromStdString(body))
                                   : m_nam.get(req);

        // setTransferTimeout already bounds this; the timer is the belt-and-braces stop that also
        // covers a reply that never emits finished() (observed with half-open TCP on flaky Wi-Fi —
        // the same failure mode the audit flagged in RemoteRelay::poll).
        QEventLoop loop;
        QTimer guard;
        guard.setSingleShot(true);
        QObject::connect(&guard, &QTimer::timeout, &loop, &QEventLoop::quit);
        QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
        if (limit) {
            reply->setReadBufferSize(limit);
            QObject::connect(reply, &QIODevice::readyRead, &loop, [&] {
                if (reply->bytesAvailable() >= limit) loop.quit();
            });
        }
        guard.start(budgetMs);
        if (!reply->isFinished() && (!limit || reply->bytesAvailable() < limit)) loop.exec();

        if (!reply->isFinished() && (!limit || reply->bytesAvailable() <= 0)) {
            reply->abort();
            reply->deleteLater();
            return SourceError::Network;
        }

        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        // No HTTP status at all = transport failure (DNS, refused, timeout). A non-2xx WITH a status
        // is handed back verbatim, exactly like HttplibHttpClient::wrap: mapping 404/429/503 onto a
        // SourceError is the adapter's job, and UmediaAdapter is written against that contract.
        if (status <= 0) {
            reply->deleteLater();
            return SourceError::Network;
        }

        HttpResponse out;
        out.status = status;
        out.body = (limit ? reply->read(limit) : reply->readAll()).toStdString();
        const auto pairs = reply->rawHeaderPairs();
        for (const auto &[k, v] : pairs)
            out.headers[k.toStdString()] = v.toStdString();
        if (!reply->isFinished()) reply->abort();
        reply->deleteLater();
        return out;
    }

    QNetworkAccessManager m_nam;
};

} // namespace ump
