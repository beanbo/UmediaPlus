#include "GitHubUpdate.h"
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkReply>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <cstring>

namespace {
const QByteArray apk("signed test content");
const QString urlRoot("https://github.com/beanbo/UmediaPlus/releases/download/");

QJsonObject manifest(const QString &version = "1.10.0") {
    const QString tag = "android6-v" + version;
    const auto digest = QCryptographicHash::hash(apk,QCryptographicHash::Sha256).toHex();
    QJsonObject asset{{"name","UmediaPlus-Android6.apk"},{"state","uploaded"},{"size",apk.size()},
                      {"digest","sha256:" + QString::fromLatin1(digest)},{"browser_download_url",urlRoot + tag + "/UmediaPlus-Android6.apk"}};
    return {{"tag_name",tag},{"draft",false},{"prerelease",true},{"assets",QJsonArray{asset}}};
}

class Reply final : public QNetworkReply {
public:
    Reply(const QNetworkRequest &req, QByteArray body, int code, const QUrl &redirect, QObject *parent)
        : QNetworkReply(parent), m_body(std::move(body)) {
        setRequest(req); setUrl(req.url()); open(QIODevice::ReadOnly);
        QTimer::singleShot(0,this,[this,code,redirect] {
            setAttribute(QNetworkRequest::HttpStatusCodeAttribute,code);
            if (!redirect.isEmpty()) {
                emit redirected(redirect);
                if (isFinished()) return;
            }
            if (code != 200) setError(ContentAccessDenied,"fixture response");
            m_started = true;
            emit readyRead();
            if (!isFinished()) { setFinished(true); emit finished(); }
        });
    }
    void abort() override {
        if (isFinished()) return;
        setError(OperationCanceledError,"aborted"); setFinished(true); emit finished();
    }
    qint64 bytesAvailable() const override {
        return (m_started ? m_body.size() - m_pos : 0) + QNetworkReply::bytesAvailable();
    }
protected:
    qint64 readData(char *data, qint64 size) override {
        if (!m_started || m_pos >= m_body.size()) return -1;
        const auto count = qMin(size, qint64(m_body.size())-m_pos);
        std::memcpy(data,m_body.constData()+m_pos,size_t(count)); m_pos+=count; return count;
    }
private:
    QByteArray m_body;
    qint64 m_pos = 0;
    bool m_started = false;
};

class Network final : public QNetworkAccessManager {
public:
    QJsonObject release = manifest();
    QJsonArray otherReleases;
    QByteArray content = apk;
    int checks = 0, downloads = 0, metadataStatus = 200, downloadStatus = 200;
    QUrl redirect;
protected:
    QNetworkReply *createRequest(Operation, const QNetworkRequest &req,QIODevice *) override {
        if (req.url().host()=="api.github.com") {
            ++checks;
            QJsonArray feed = otherReleases;
            feed.append(release);
            return new Reply(req,QJsonDocument(feed).toJson(),metadataStatus,{},this);
        }
        ++downloads;return new Reply(req,content,downloadStatus,redirect,this);
    }
};
auto inspect = [](const QString &, const QString &) { return QString(); };
}

class Tests : public QObject {
    Q_OBJECT
private slots:
    void manualAndCachedChecks() {
        QTemporaryDir dir; Network net;
        GitHubUpdate u(net,"1.9.9",dir.path(),inspect);
        u.check(false); u.check(false);
        QTRY_VERIFY(u.hasUpdate()); QCOMPARE(net.checks,1); QCOMPARE(net.downloads,0);
        GitHubUpdate afterRestart(net,"1.9.9",dir.path(),inspect);
        QVERIFY(afterRestart.hasUpdate()); afterRestart.check(false); QCOMPARE(net.checks,1);
        GitHubUpdate upgraded(net,"1.10.0",dir.path(),inspect);
        QVERIFY(!upgraded.hasUpdate());
        net.release=manifest("1.8.9"); upgraded.activate();
        QTRY_COMPARE(net.checks,2); QTRY_VERIFY(!upgraded.actionLabel().contains("…"));
        QVERIFY(!upgraded.hasUpdate()); QCOMPARE(net.downloads,0);
    }
    void selectsLatestLegacyRelease() {
        QTemporaryDir dir;
        Network net;
        auto regular = manifest("9.0.0");
        regular["tag_name"] = "v9.0.0";
        auto draft = manifest("1.11.0");
        draft["draft"] = true;
        net.otherReleases = QJsonArray{regular, draft, manifest("1.9.9")};
        GitHubUpdate update(net, "1.9.0", dir.path(), inspect);
        update.check(true);
        QTRY_COMPARE(update.actionLabel(), "Скачать 1.10.0");
    }
    void inappropriateRelease_data() {
        QTest::addColumn<QString>("issue");
        for (auto issue : {"draft","standard-tag","version","missing-hash","foreign-url","no-apk"})
            QTest::newRow(issue) << QString::fromLatin1(issue);
    }
    void inappropriateRelease() {
        QFETCH(QString,issue);
        QTemporaryDir dir; Network net;
        auto asset=net.release["assets"].toArray().first().toObject();
        if (issue=="draft") net.release[issue]=true;
        if (issue=="standard-tag") net.release["tag_name"]="v1.10.0";
        if (issue=="version") net.release["tag_name"]="android6-v1.10.0-rc.1";
        if (issue=="missing-hash") asset.remove("digest");
        if (issue=="foreign-url") asset["browser_download_url"]="https://example.org/UmediaPlus-Android6.apk";
        if (issue=="no-apk") asset["name"]="sources.zip";
        net.release["assets"]=QJsonArray{asset};
        GitHubUpdate u(net,"1.9.9",dir.path(),inspect);
        u.check(true);
        QTRY_VERIFY(u.status().contains("нет проверяемого APK")); QVERIFY(!u.hasUpdate()); QCOMPARE(net.downloads,0);
    }
    void downloadedFileAndRetries() {
        QTemporaryDir dir; Network net;
        GitHubUpdate u(net,"1.9.9",dir.path(),inspect); QSignalSpy handoff(&u,&GitHubUpdate::installRequested);
        u.activate(); QTRY_VERIFY(u.hasUpdate());
        net.content="short"; u.activate();u.activate();
        QTRY_VERIFY(!u.busy()); QCOMPARE(net.downloads,1); QCOMPARE(handoff.size(),0);
        net.content=apk;u.activate();QTRY_VERIFY(!u.busy());
        QCOMPARE(handoff.size(),0); QCOMPARE(u.actionLabel(),"Установить 1.10.0");
        u.activate(); QTRY_COMPARE(handoff.size(),1);
        QCOMPARE(net.downloads,2);
        const auto path=handoff.first().at(0).toString();QFile file(path);QVERIFY(file.open(QIODevice::ReadOnly));
        QCOMPARE(file.readAll(),apk);file.close();
        u.activate();QTRY_COMPARE(handoff.size(),2); QCOMPARE(net.downloads,2);
        GitHubUpdate restarted(net,"1.9.9",dir.path(),inspect);
        QSignalSpy next(&restarted,&GitHubUpdate::installRequested);
        QVERIFY(file.open(QIODevice::WriteOnly)); file.write(QByteArray(apk.size(),'x'));file.close();
        restarted.activate();QTRY_VERIFY(!restarted.busy()); QCOMPARE(next.size(),0); QCOMPARE(net.downloads,3);
        restarted.activate();QTRY_COMPARE(next.size(),1);
        GitHubUpdate updated(net,"1.10.0",dir.path(),inspect);
        QVERIFY(!updated.hasUpdate()); QVERIFY(!QFile::exists(path));
    }
    void failedVerificationNeverInstalls() {
        QTemporaryDir dir;Network net;
        GitHubUpdate u(net,"1.0.0",dir.path(),[](const QString &,const QString &){return QStringLiteral("Неверная подпись");});
        QSignalSpy handoff(&u,&GitHubUpdate::installRequested);
        u.check(true);QTRY_VERIFY(u.hasUpdate());
        net.content=QByteArray(apk.size(),'!');
        u.activate();QTRY_VERIFY(!u.busy());QCOMPARE(handoff.size(),0);QVERIFY(u.status().contains("сумма"));
        net.content=apk;u.check(true);QTRY_VERIFY(u.hasUpdate());
        u.activate();QTRY_VERIFY(!u.busy());QCOMPARE(handoff.size(),0);QCOMPARE(u.status(),"Неверная подпись");
        QVERIFY(QDir(dir.path()).entryList({"*.apk"}).isEmpty());
    }
    void redirectAndWithdrawnRelease() {
        QTemporaryDir dir;Network net;
        GitHubUpdate u(net,"1.0.0",dir.path(),inspect);QSignalSpy handoff(&u,&GitHubUpdate::installRequested);
        u.check(true);QTRY_VERIFY(u.hasUpdate());
        net.redirect=QUrl("http://release-assets.githubusercontent.com/asset");
        u.activate();QTRY_VERIFY(!u.busy());QVERIFY(u.status().contains("адрес"));QCOMPARE(handoff.size(),0);
        net.redirect=QUrl();net.downloadStatus=404;
        u.activate();QTRY_VERIFY(!u.hasUpdate());QCOMPARE(handoff.size(),0);
        net.metadataStatus=429;u.activate();QTRY_VERIFY(u.status().contains("ограничил"));
    }
    void livePublicRelease() {
        const auto cache=qEnvironmentVariable("UMEDIA_TEST_RELEASE_CACHE");
        if (cache.isEmpty()) QSKIP("Set UMEDIA_TEST_RELEASE_CACHE for the live public GitHub download.");
        QNetworkAccessManager net;
        GitHubUpdate u(net,"0.0.0",cache,inspect);
        QSignalSpy handoff(&u,&GitHubUpdate::installRequested);
        u.check(true);
        QTRY_VERIFY_WITH_TIMEOUT(!u.actionLabel().contains("Проверяю обновления"),30000);
        QVERIFY2(u.hasUpdate(),qPrintable(u.status()));
        u.activate(); QTRY_VERIFY_WITH_TIMEOUT(!u.busy(),240000);
        if (handoff.isEmpty() && u.actionLabel().startsWith("Установить")) {
            u.activate(); QTRY_VERIFY_WITH_TIMEOUT(!u.busy(),30000);
        }
        QVERIFY2(handoff.size()==1,qPrintable(u.status()));
        QVERIFY(QFileInfo(handoff.first().first().toString()).size()>1000000);
    }
};

QTEST_GUILESS_MAIN(Tests)
#include "tst_github_update.moc"
