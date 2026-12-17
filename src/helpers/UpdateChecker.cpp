#include "UpdateChecker.h"
#include "core/AppConstants.h"
#include "core/Logger.h"
#include "localization/Localization.h"
#include "platform/PlatformService.h"
#include "ui/ThemeManager.h"
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QMessageBox>
#include <QVersionNumber>
#include <QProgressDialog>
#include <QApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QProcess>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QUuid>
#include <memory>

static QNetworkAccessManager* netManager() {
    static auto* mgr = new QNetworkAccessManager;
    return mgr;
}

static QString platformAssetSuffix() {
#ifdef Q_OS_WIN
    return QStringLiteral(".exe");
#elif defined(Q_OS_MAC)
    return QStringLiteral(".dmg");
#else
    return QStringLiteral(".AppImage");
#endif
}

// The update payload is executed (Windows installer) or replaces the
// running binary (Linux), so where it comes from matters as much as its
// content. Only accept HTTPS URLs on GitHub's own hosts, even though the
// URL itself came from the GitHub API over HTTPS.
static bool isTrustedDownloadUrl(const QUrl& url) {
    if (url.scheme() != QStringLiteral("https"))
        return false;
    const auto host = url.host().toLower();
    return host == QStringLiteral("github.com")
        || host == QStringLiteral("api.github.com")
        || host.endsWith(QStringLiteral(".githubusercontent.com"));
}

// The remote tag ends up in a local file name. Accept only plain version
// strings so a crafted tag ("../../evil") can never traverse directories.
static bool isPlausibleVersion(const QString& version) {
    static const QRegularExpression re(
        QStringLiteral(R"(^\d+(\.\d+){0,3}([-+][0-9A-Za-z.-]+)?$)"));
    return re.match(version).hasMatch();
}

static void showDownloadFailed(QWidget* parent) {
    QMessageBox box(QMessageBox::Warning, L::get("update.availableTitle"),
        L::get("update.downloadFailed"), QMessageBox::Ok, parent);
    ThemeManager::applyToWidget(&box);
    box.exec();
}

static void installDownloaded(QWidget* parent, const QString& tmpPath, const QString& version) {
#ifdef Q_OS_WIN
    Q_UNUSED(version);
    if (QProcess::startDetached(tmpPath, {}))
        QApplication::quit();
    else
        showDownloadFailed(parent);
#elif defined(Q_OS_MAC)
    Q_UNUSED(version);
    if (!QProcess::startDetached(QStringLiteral("open"), {tmpPath}))
        showDownloadFailed(parent);
#else
    Q_UNUSED(version);
    const auto appPath = QApplication::applicationFilePath();
    const bool isAppImage = !qEnvironmentVariableIsEmpty("APPIMAGE");
    const auto targetPath = isAppImage ? QString::fromLocal8Bit(qgetenv("APPIMAGE")) : appPath;
    const auto backupPath = targetPath + QStringLiteral(".old");

    QFile::setPermissions(tmpPath, QFileDevice::ReadOwner | QFileDevice::WriteOwner
                                       | QFileDevice::ExeOwner
                                       | QFileDevice::ReadGroup | QFileDevice::ExeGroup
                                       | QFileDevice::ReadOther | QFileDevice::ExeOther);

    // Swap with rollback: every step is checked, and if the new binary
    // cannot be put in place the old one is restored. The previous code
    // ignored all rename() results and could leave no binary at all.
    QFile::remove(backupPath);
    if (!QFile::rename(targetPath, backupPath)) {
        Logger::log(QStringLiteral("Update install: cannot move current binary aside"));
        QFile::remove(tmpPath);
        showDownloadFailed(parent);
        return;
    }
    if (!QFile::rename(tmpPath, targetPath)) {
        Logger::log(QStringLiteral("Update install: cannot move new binary into place, rolling back"));
        QFile::rename(backupPath, targetPath);
        QFile::remove(tmpPath);
        showDownloadFailed(parent);
        return;
    }

    QMessageBox box(QMessageBox::Information, L::get("update.availableTitle"),
        L::get("update.restartRequired"), QMessageBox::Ok, parent);
    ThemeManager::applyToWidget(&box);
    box.exec();
    if (QProcess::startDetached(targetPath, QApplication::arguments().mid(1)))
        QApplication::quit();
#endif
}

static void downloadAndInstall(QWidget* parent, const QString& url, const QString& version,
                               const QString& expectedSha256) {
    if (!isTrustedDownloadUrl(QUrl(url)) || !isPlausibleVersion(version)) {
        Logger::log(QStringLiteral("Update download refused: untrusted URL or version"));
        showDownloadFailed(parent);
        return;
    }

    auto* progress = new QProgressDialog(
        L::get("update.downloading").replace(QStringLiteral("{0}"), version),
        L::get("dialog.cancel"),
        0, 100, parent
    );
    progress->setWindowTitle(L::get("update.availableTitle"));
    progress->setMinimumDuration(0);
    progress->setAutoClose(false);
    progress->setAutoReset(false);
    ThemeManager::applyToWidget(progress);
    progress->show();

    QNetworkRequest req{QUrl(url)};
    req.setRawHeader("User-Agent", "Pyxelze-Updater");
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    req.setTransferTimeout(60000);

    auto* reply = netManager()->get(req);

    // Stream to disk with an incremental hash and a size cap instead of
    // readAll()-ing an unbounded payload into RAM. The destination name is
    // unique (the old predictable temp path could be pre-planted/symlinked).
#if defined(Q_OS_LINUX)
    const auto targetDir = QFileInfo(
        qEnvironmentVariableIsEmpty("APPIMAGE")
            ? QApplication::applicationFilePath()
            : QString::fromLocal8Bit(qgetenv("APPIMAGE"))).absolutePath();
    const auto tmpPath = targetDir + QStringLiteral("/.pyxelze-update-")
        + QUuid::createUuid().toString(QUuid::Id128);
#else
    const auto tmpPath = QStandardPaths::writableLocation(QStandardPaths::TempLocation)
        + QStringLiteral("/Pyxelze-%1-%2%3")
              .arg(version, QUuid::createUuid().toString(QUuid::Id128), platformAssetSuffix());
#endif
    auto file = std::make_shared<QFile>(tmpPath);
    if (!file->open(QIODevice::WriteOnly)) {
        Logger::log(QStringLiteral("Update download: cannot open %1").arg(tmpPath));
        reply->abort();
        reply->deleteLater();
        progress->deleteLater();
        showDownloadFailed(parent);
        return;
    }
    file->setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner
                         | QFileDevice::ExeOwner);

    auto hash = std::make_shared<QCryptographicHash>(QCryptographicHash::Sha256);
    auto received = std::make_shared<qint64>(0);
    constexpr qint64 kMaxUpdateBytes = 1024LL * 1024 * 1024; // 1 GiB

    QObject::connect(reply, &QNetworkReply::readyRead, parent,
                     [reply, file, hash, received] {
        const auto chunk = reply->readAll();
        *received += chunk.size();
        if (*received > kMaxUpdateBytes) {
            Logger::log(QStringLiteral("Update download aborted: exceeds size cap"));
            reply->abort();
            return;
        }
        hash->addData(chunk);
        if (file->write(chunk) != chunk.size()) {
            Logger::log(QStringLiteral("Update download aborted: short write"));
            reply->abort();
        }
    });

    QObject::connect(reply, &QNetworkReply::downloadProgress, progress,
                     [progress](qint64 got, qint64 total) {
        if (total > 0)
            progress->setValue(static_cast<int>(
                (static_cast<double>(got) * 100.0) / static_cast<double>(total)));
    });

    QObject::connect(progress, &QProgressDialog::canceled, reply, &QNetworkReply::abort);

    QObject::connect(reply, &QNetworkReply::finished, parent,
                     [reply, progress, parent, version, expectedSha256, file, hash, received, tmpPath] {
        reply->deleteLater();
        progress->deleteLater();
        file->close();

        auto fail = [&](const QString& why) {
            Logger::log(QStringLiteral("Update download failed: %1").arg(why));
            QFile::remove(tmpPath);
            if (reply->error() != QNetworkReply::OperationCanceledError)
                showDownloadFailed(parent);
        };

        if (reply->error() != QNetworkReply::NoError) {
            fail(reply->errorString());
            return;
        }
        if (*received == 0) {
            fail(QStringLiteral("empty payload"));
            return;
        }
        // GitHub's API exposes a SHA-256 digest per release asset. When it
        // is present, verification is mandatory and fails closed; when it
        // is absent we still have HTTPS + host pinning above.
        if (!expectedSha256.isEmpty()) {
            const auto actual = QString::fromLatin1(hash->result().toHex());
            if (actual.compare(expectedSha256, Qt::CaseInsensitive) != 0) {
                fail(QStringLiteral("SHA-256 mismatch (expected %1, got %2)")
                         .arg(expectedSha256, actual));
                return;
            }
            Logger::log(QStringLiteral("Update download SHA-256 verified"));
        } else {
            Logger::log(QStringLiteral("Update download: no digest provided by GitHub API"));
        }

        installDownloaded(parent, tmpPath, version);
    });
}

void UpdateChecker::checkAsync(QWidget* parent, bool silent) {
    QNetworkRequest req(QUrl(QString::fromLatin1(AppConstants::GitHubApiUrl)));
    req.setRawHeader("User-Agent", "Pyxelze-Updater");
    req.setRawHeader("Accept", "application/vnd.github.v3+json");
    req.setTransferTimeout(30000);

    auto* reply = netManager()->get(req);
    QObject::connect(reply, &QNetworkReply::finished, parent, [reply, parent, silent]() {
        reply->deleteLater();
        if (reply->error() != QNetworkReply::NoError) {
            Logger::log(QStringLiteral("UpdateCheck failed: %1").arg(reply->errorString()));
            return;
        }

        auto doc = QJsonDocument::fromJson(reply->readAll());
        auto root = doc.object();
        auto tagName = root[QStringLiteral("tag_name")].toString();
        tagName.remove(QRegularExpression(QStringLiteral("^[vV]")));

        auto local = QVersionNumber::fromString(QString::fromLatin1(AppConstants::Version));
        auto remote = QVersionNumber::fromString(tagName);
        Logger::log(QStringLiteral("UpdateCheck: local=%1 remote=%2").arg(local.toString(), remote.toString()));

        if (!isPlausibleVersion(tagName) || remote <= local) {
            if (!silent && remote <= local) {
                QMessageBox box(QMessageBox::Information, L::get("dialog.update"), L::get("dialog.upToDate"), QMessageBox::Ok, parent);
                ThemeManager::applyToWidget(&box);
                box.exec();
            }
            return;
        }

        auto suffix = platformAssetSuffix();
        QString downloadUrl;
        QString expectedSha256;
        auto assets = root[QStringLiteral("assets")].toArray();
        for (const auto& a : assets) {
            auto asset = a.toObject();
            auto name = asset[QStringLiteral("name")].toString();
            if (name.endsWith(suffix, Qt::CaseInsensitive)) {
                downloadUrl = asset[QStringLiteral("browser_download_url")].toString();
                // "digest": "sha256:<hex>" when GitHub provides it.
                const auto digest = asset[QStringLiteral("digest")].toString();
                if (digest.startsWith(QStringLiteral("sha256:")))
                    expectedSha256 = digest.mid(7);
                break;
            }
        }

        if (downloadUrl.isEmpty()) {
            downloadUrl = root[QStringLiteral("html_url")].toString();
            auto msg = L::get("update.available").replace(QStringLiteral("{0}"), tagName);
            QMessageBox box(QMessageBox::Question, L::get("update.availableTitle"), msg, QMessageBox::Yes | QMessageBox::No, parent);
            ThemeManager::applyToWidget(&box);
            if (box.exec() == QMessageBox::Yes && isTrustedDownloadUrl(QUrl(downloadUrl)))
                PlatformService::openUrl(downloadUrl);
            return;
        }

        auto msg = L::get("update.available").replace(QStringLiteral("{0}"), tagName);
        QMessageBox box(QMessageBox::Question, L::get("update.availableTitle"), msg, QMessageBox::Yes | QMessageBox::No, parent);
        ThemeManager::applyToWidget(&box);
        if (box.exec() == QMessageBox::Yes)
            downloadAndInstall(parent, downloadUrl, tagName, expectedSha256);
    });
}
