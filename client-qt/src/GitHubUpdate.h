#pragma once

#include <QNetworkAccessManager>
#include <QObject>
#include <QUrl>
#include <functional>
#include <optional>

class GitHubUpdate : public QObject {
    Q_OBJECT
public:
    using InspectApk = std::function<QString(const QString &path, const QString &version)>;
    enum class ApkVariant { Universal, Armv7 };
    GitHubUpdate(QNetworkAccessManager &network, QString installedVersion, QString directory,
                 InspectApk inspect, ApkVariant preferredVariant = ApkVariant::Universal, QObject *parent = nullptr);

    bool hasUpdate() const { return m_offer.has_value(); }
    bool busy() const { return m_stage == Stage::Download || m_stage == Stage::Verify; }
    QString actionLabel() const;
    QString status() const { return m_status; }
    void check(bool manual);
    void activate();
    void installationMessage(const QString &message);

signals:
    void changed();
    void notice(const QString &message);
    // Sent only after a user action, a successful digest check and inspection of the Android archive.
    void installRequested(const QString &file, const QUrl &origin);

private:
    struct Release {
        QString version;
        QUrl url;
        QByteArray digest;
        qint64 size;
    };
    enum class Stage { Idle, Check, Download, Verify };
    std::optional<Release> parse(const QByteArray &body) const;
    static bool acceptsRedirect(const QUrl &url);
    QString fileFor(const Release &release) const;
    QString metadataFile() const;
    void adopt(const Release &release);
    void forgetOffer();
    void download();
    void verify(bool fromCache);
    void finish(const QString &message, bool notifyViewer = false);

    QNetworkAccessManager &m_network;
    const QString m_installed;
    const QString m_directory;
    const InspectApk m_inspect;
    const ApkVariant m_preferredVariant;
    std::optional<Release> m_offer;
    Stage m_stage = Stage::Idle;
    bool m_cachedFile = false;
    int m_percent = 0;
    qint64 m_lastCheck = 0;
    qint64 m_lastAttempt = 0;
    QString m_status;
};
