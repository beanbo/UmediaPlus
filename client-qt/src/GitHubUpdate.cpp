#include "GitHubUpdate.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDebug>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkReply>
#include <QRegularExpression>
#include <QSaveFile>
#include <QThread>
#include <QVersionNumber>
#include <memory>

namespace {
constexpr qint64 metadataLimit = 1024 * 1024;
constexpr int blockSize = 256 * 1024;
const QString latestApi = QStringLiteral("https://api.github.com/repos/beanbo/UmediaPlus/releases/latest");
const QString assetRoot = QStringLiteral("https://github.com/beanbo/UmediaPlus/releases/download/");

bool recent(qint64 timestamp, qint64 now, int seconds)
{
    return timestamp > 0 && timestamp <= now && now - timestamp < seconds;
}

struct Download {
    explicit Download(const QString &path) : file(path) {}
    QSaveFile file;
    QCryptographicHash sha{QCryptographicHash::Sha256};
    qint64 received = 0;
    QString error;
    bool wrongSize = false;
};
} // namespace

GitHubUpdate::GitHubUpdate(QNetworkAccessManager &network, QString installedVersion, QString directory,
                           InspectApk inspect, ApkVariant preferredVariant, QObject *parent)
    : QObject(parent), m_network(network), m_installed(std::move(installedVersion)),
      m_directory(std::move(directory)), m_inspect(std::move(inspect)), m_preferredVariant(preferredVariant)
{
    QFile cache(metadataFile());
    if (cache.open(QIODevice::ReadOnly) && cache.size() <= metadataLimit) {
        if (auto release = parse(cache.readAll())) {
            adopt(*release);
            m_lastCheck = QFileInfo(cache).lastModified().toSecsSinceEpoch();
        }
    }
}

std::optional<GitHubUpdate::Release> GitHubUpdate::parse(const QByteArray &body) const
{
    const auto json = QJsonDocument::fromJson(body).object();
    const QString tag = json.value("tag_name").toString();
    static const QRegularExpression stable(QStringLiteral(R"(^v(0|[1-9][0-9]{0,8})\.(0|[1-9][0-9]{0,8})\.(0|[1-9][0-9]{0,8})$)"));
    static const QRegularExpression sha256(QStringLiteral("^sha256:([a-fA-F0-9]{64})$"));
    if (!stable.match(tag).hasMatch() || json.value("draft").toBool(true) || json.value("prerelease").toBool(true))
        return {};
    const auto assets = json.value("assets").toArray();
    const auto findApk = [&](const QString &name) -> std::optional<Release> {
        const QString expected = assetRoot + tag + '/' + name;
        for (const auto &item : assets) {
            const auto asset = item.toObject();
            if (asset.value("name") != name || asset.value("state") != "uploaded") continue;
            const auto hash = sha256.match(asset.value("digest").toString());
            const qint64 size = asset.value("size").toInteger();
            if (!hash.hasMatch() || size <= 0 || asset.value("browser_download_url").toString() != expected) return {};
            return Release{tag.mid(1), QUrl(expected), QByteArray::fromHex(hash.captured(1).toLatin1()), size};
        }
        return {};
    };
    if (m_preferredVariant == ApkVariant::Armv7) {
        if (auto compact = findApk(QStringLiteral("UmediaPlus-TV-armv7.apk"))) return compact;
    }
    return findApk(QStringLiteral("UmediaPlus-TV.apk"));
}

bool GitHubUpdate::acceptsRedirect(const QUrl &url)
{
    return url.scheme() == "https" && url.userInfo().isEmpty() && url.port(443) == 443
        && (url.host() == "github.com" || url.host() == "release-assets.githubusercontent.com"
            || url.host() == "objects.githubusercontent.com" || url.host() == "github-releases.githubusercontent.com");
}

QString GitHubUpdate::metadataFile() const { return QDir(m_directory).filePath("latest.json"); }

QString GitHubUpdate::fileFor(const Release &release) const
{
    return QDir(m_directory).filePath(QString::fromLatin1(release.digest.toHex()) + ".apk");
}

void GitHubUpdate::adopt(const Release &release)
{
    const auto remote = QVersionNumber::fromString(release.version);
    const bool newer = remote > QVersionNumber::fromString(m_installed);
    const QString keep = newer ? QFileInfo(fileFor(release)).fileName() : QString();
    QDir downloads(m_directory);
    static const QRegularExpression cachedApk(QStringLiteral("^[a-f0-9]{64}\\.apk$"));
    // Older clients may have cached the universal file for the same release.
    for (const QString &file : downloads.entryList({"*.apk"}, QDir::Files | QDir::NoSymLinks)) {
        if (file != keep && cachedApk.match(file).hasMatch()) downloads.remove(file);
    }
    if (!newer) {
        m_offer.reset();
        m_cachedFile = false;
        m_status = tr("Установлена версия %1. Обновлений нет.").arg(m_installed);
        return;
    }
    m_offer = release;
    const QFileInfo file(fileFor(release));
    m_cachedFile = file.isFile() && file.size() == release.size;
    m_status = m_cachedFile ? tr("APK уже скачан. Можно установить обновление.")
                            : tr("Доступна версия %1 · %2 МиБ").arg(release.version).arg((release.size + 1048575) / 1048576);
}

void GitHubUpdate::forgetOffer()
{
    if (m_offer) QFile::remove(fileFor(*m_offer));
    m_offer.reset();
    m_cachedFile = false;
    m_lastCheck = 0;
    QFile::remove(metadataFile());
}

QString GitHubUpdate::actionLabel() const
{
    switch (m_stage) {
    case Stage::Check: return tr("Проверяю обновления…");
    case Stage::Download: return tr("Загрузка · %1%").arg(m_percent);
    case Stage::Verify: return tr("Проверяю APK…");
    case Stage::Idle: break;
    }
    if (!m_offer) return tr("Проверить обновление");
    return (m_cachedFile ? tr("Установить %1") : tr("Скачать %1")).arg(m_offer->version);
}

void GitHubUpdate::finish(const QString &message, bool notifyViewer)
{
    m_stage = Stage::Idle;
    m_status = message;
    qInfo().noquote() << "Umedia+ update:" << message;
    emit changed();
    if (notifyViewer) emit notice(message);
}

void GitHubUpdate::installationMessage(const QString &message)
{
    if (m_stage == Stage::Idle && m_offer) finish(message, true);
}

void GitHubUpdate::check(bool manual)
{
    if (m_stage != Stage::Idle) return;
    const qint64 now = QDateTime::currentSecsSinceEpoch();
    if (!manual && (recent(m_lastCheck, now, 6 * 3600) || recent(m_lastAttempt, now, 15 * 60))) return;
    m_lastAttempt = now;
    m_stage = Stage::Check;
    emit changed();

    QNetworkRequest req(latestApi);
    req.setRawHeader("Accept", "application/vnd.github+json");
    req.setRawHeader("User-Agent", "UmediaPlus/" + m_installed.toUtf8());
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    req.setTransferTimeout(15000);
    auto *reply = m_network.get(req);
    auto body = std::make_shared<QByteArray>();
    const auto read = [reply, body] {
        if (body->size() > metadataLimit) return;
        body->append(reply->read(metadataLimit + 1 - body->size()));
        if (body->size() > metadataLimit && reply->isRunning()) reply->abort();
    };
    connect(reply, &QIODevice::readyRead, this, read);
    connect(reply, &QNetworkReply::finished, this, [this, reply, body, read, manual] {
        reply->deleteLater();
        if (reply->isOpen()) read();
        const int code = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (code == 403 || code == 429) { finish(tr("GitHub ограничил запросы. Повторите проверку позже."), manual); return; }
        if (code == 404 || code == 410) {
            forgetOffer(); finish(tr("Публичный релиз пока недоступен."), manual); return;
        }
        if (reply->error() != QNetworkReply::NoError || code != 200) {
            finish(tr("GitHub не ответил. Проверьте интернет и повторите."), manual); return;
        }
        const auto release = body->size() <= metadataLimit ? parse(*body) : std::nullopt;
        if (!release) { forgetOffer(); finish(tr("У релиза нет проверяемого APK."), manual); return; }
        adopt(*release);
        m_lastCheck = QDateTime::currentSecsSinceEpoch();
        if (QDir().mkpath(m_directory)) {
            QSaveFile cache(metadataFile());
            if (cache.open(QIODevice::WriteOnly) && cache.write(*body) == body->size()) cache.commit();
        }
        finish(m_status);
    });
}

void GitHubUpdate::activate()
{
    if (m_stage != Stage::Idle) return;
    if (!m_offer) { check(true); return; }
    if (m_cachedFile) { verify(true); return; }
    download();
}

void GitHubUpdate::download()
{
    const Release release = *m_offer;
    auto sink = std::make_shared<Download>(fileFor(release));
    if (!QDir().mkpath(m_directory) || !sink->file.open(QIODevice::WriteOnly)) {
        finish(tr("Не удалось сохранить обновление. Проверьте свободное место."), true); return;
    }
    m_percent = 0;
    m_stage = Stage::Download;
    m_status = tr("Скачиваем %1 с GitHub").arg(release.version);
    emit changed();
    QNetworkRequest req(release.url);
    req.setRawHeader("User-Agent", "UmediaPlus/" + m_installed.toUtf8());
    req.setRawHeader("Accept-Encoding", "identity");
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::UserVerifiedRedirectPolicy);
    req.setMaximumRedirectsAllowed(5);
    req.setTransferTimeout(45000);
    auto *reply = m_network.get(req);
    reply->setReadBufferSize(2 * blockSize);
    connect(reply, &QNetworkReply::redirected, this, [reply, sink](const QUrl &url) {
        if (acceptsRedirect(url)) { emit reply->redirectAllowed(); return; }
        sink->error = tr("GitHub вернул неподходящий адрес загрузки.");
        reply->abort();
    });
    const auto drain = [this, sink, reply, release] {
        if (!sink->error.isEmpty() || !reply->isOpen()) return;
        if (reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() != 200) { reply->readAll(); return; }
        while (reply->bytesAvailable()) {
            const QByteArray data = reply->read(blockSize);
            if (data.isEmpty()) break;
            if (data.size() > release.size - sink->received) {
                sink->wrongSize = true;
                sink->error = tr("Размер APK отличается от релиза. Проверьте обновления ещё раз.");
            } else if (sink->file.write(data) != data.size()) {
                sink->error = tr("Не удалось записать APK. Проверьте свободное место.");
            }
            if (!sink->error.isEmpty()) {
                if (reply->isRunning()) reply->abort();
                return;
            }
            sink->sha.addData(data);
            sink->received += data.size();
        }
        const int percent = int(100.0 * sink->received / release.size);
        if (percent != m_percent) { m_percent = percent; emit changed(); }
    };
    connect(reply, &QIODevice::readyRead, this, drain);
    connect(reply, &QNetworkReply::finished, this, [this, reply, release, sink, drain] {
        reply->deleteLater();
        drain();
        const int code = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (!sink->error.isEmpty()) {
            if (sink->wrongSize) forgetOffer();
            finish(sink->error, true);
            return;
        }
        if (code == 404 || code == 410) {
            forgetOffer();
            finish(tr("APK снят с публикации. Проверьте обновления ещё раз."), true);
            return;
        }
        if (reply->error() != QNetworkReply::NoError || code != 200 || sink->received != release.size) {
            finish(tr("Загрузка прервалась. Нажмите ещё раз, чтобы повторить."), true); return;
        }
        if (sink->sha.result() != release.digest) {
            forgetOffer();
            finish(tr("Контрольная сумма APK не совпала. Проверьте релиз ещё раз."), true);
            return;
        }
        if (!sink->file.commit()) {
            finish(tr("Не удалось сохранить APK. Проверьте свободное место."), true);
            return;
        }
        verify(false);
    });
}

void GitHubUpdate::verify(bool fromCache)
{
    m_stage = Stage::Verify;
    emit changed();
    const Release release = *m_offer;
    const QString path = fileFor(release);
    struct Result { bool cacheDamaged = false; QString issue; };
    auto result = std::make_shared<Result>();
    auto *worker = QThread::create([result, release, path, fromCache, inspect = m_inspect] {
        if (fromCache) {
            QFile file(path);
            QCryptographicHash sha(QCryptographicHash::Sha256);
            result->cacheDamaged = !file.open(QIODevice::ReadOnly) || file.size() != release.size
                || !sha.addData(&file) || sha.result() != release.digest;
            if (result->cacheDamaged) return;
        }
        result->issue = inspect(path, release.version);
    });
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    connect(worker, &QThread::finished, this, [this, result, path, release, fromCache] {
        if (result->cacheDamaged) { m_cachedFile = false; QFile::remove(path); download(); return; }
        if (!result->issue.isEmpty()) { forgetOffer(); finish(result->issue, true); return; }
        m_cachedFile = true;
        finish(tr("APK проверен. Нажмите «Установить», когда будете готовы."), !fromCache);
        if (fromCache) emit installRequested(path, release.url);
    });
    worker->start();
}
