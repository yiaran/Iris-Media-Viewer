#include "core/UpdateChecker.h"

#include "core/AppConfig.h"
#include "core/AppVersion.h"

#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QSaveFile>
#include <QUrl>

namespace iris {

namespace {
constexpr int kCheckTimeoutMs = 8000;
constexpr int kDownloadTimeoutMs = 30000;

int scoreAssetCandidate(const QString& nameLower) {
    if (nameLower.endsWith(QStringLiteral(".zip"))) {
        if (nameLower.contains(QStringLiteral("portable")) || nameLower.contains(QStringLiteral("win"))) {
            return 100;
        }
        return 85;
    }
    if (nameLower.endsWith(QStringLiteral(".7z"))) return 70;
    if (nameLower.endsWith(QStringLiteral(".exe"))) return 60;
    return 10;
}

} // namespace

UpdateChecker::UpdateChecker(QObject* parent)
    : QObject(parent) {
    qRegisterMetaType<iris::ReleaseInfo>("iris::ReleaseInfo");
}

UpdateChecker::~UpdateChecker() {
    cancelCheck();
    cancelDownload();
}

QNetworkAccessManager* UpdateChecker::ensureNam() {
    if (!m_nam) {
        m_nam = new QNetworkAccessManager(this);
    }
    return m_nam;
}

QString UpdateChecker::effectiveRepoSlug() {
    const QString configured = AppConfig::instance().updateRepoSlug().trimmed();
    if (!configured.isEmpty()) {
        return configured;
    }
    return appinfo::defaultGithubRepoSlug();
}

bool UpdateChecker::parseLatestReleaseJson(const QByteArray& jsonData,
                                           ReleaseInfo& out,
                                           QString* errorOut) {
    QJsonParseError parseErr{};
    const QJsonDocument doc = QJsonDocument::fromJson(jsonData, &parseErr);
    if (parseErr.error != QJsonParseError::NoError || !doc.isObject()) {
        if (errorOut) {
            *errorOut = QStringLiteral("无法解析 GitHub Release 响应数据。");
        }
        return false;
    }

    const QJsonObject obj = doc.object();
    const QString tag = obj.value(QStringLiteral("tag_name")).toString().trimmed();
    if (tag.isEmpty()) {
        if (errorOut) {
            *errorOut = QStringLiteral("远端 Release 缺少有效的版本号（tag_name）。");
        }
        return false;
    }

    out = ReleaseInfo{};
    out.tagName = tag;
    out.version = appinfo::normalizeVersionTag(tag);
    out.title = obj.value(QStringLiteral("name")).toString().trimmed();
    if (out.title.isEmpty()) {
        out.title = tag;
    }
    out.releaseNotes = obj.value(QStringLiteral("body")).toString().trimmed();
    out.htmlUrl = obj.value(QStringLiteral("html_url")).toString().trimmed();

    const QString pubIso = obj.value(QStringLiteral("published_at")).toString().trimmed();
    const QDateTime dt = QDateTime::fromString(pubIso, Qt::ISODate);
    out.publishedAt = dt.isValid()
        ? dt.toLocalTime().toString(QStringLiteral("yyyy-MM-dd HH:mm"))
        : pubIso;

    // Pick the best Windows portable archive asset if attached to the release
    int bestScore = -1;
    const QJsonArray assets = obj.value(QStringLiteral("assets")).toArray();
    for (const QJsonValue& val : assets) {
        const QJsonObject a = val.toObject();
        const QString name = a.value(QStringLiteral("name")).toString().trimmed();
        const QString dlUrl = a.value(QStringLiteral("browser_download_url")).toString().trimmed();
        if (name.isEmpty() || dlUrl.isEmpty()) {
            continue;
        }
        const int score = scoreAssetCandidate(name.toLower());
        if (score > bestScore) {
            bestScore = score;
            out.assetName = name;
            out.assetDownloadUrl = dlUrl;
            out.assetSizeBytes = static_cast<qint64>(a.value(QStringLiteral("size")).toDouble());
        }
    }
    return true;
}

void UpdateChecker::checkLatestRelease(const QString& repoSlugOverride, bool silentMode) {
    cancelCheck();

    const QString slug = repoSlugOverride.trimmed().isEmpty() ? effectiveRepoSlug() : repoSlugOverride.trimmed();
    if (!appinfo::isRepoSlugConfigured(slug)) {
        emit checkFailed(
            QStringLiteral("尚未配置 GitHub 仓库地址。请先在「设置 → 关于与更新」填写「用户名/仓库名」（如 yourname/Iris-Media-Viewer）。"),
            silentMode);
        return;
    }

    const QUrl apiUrl(QStringLiteral("https://api.github.com/repos/%1/releases/latest").arg(slug));
    QNetworkRequest req(apiUrl);
    req.setRawHeader("Accept", "application/vnd.github+json");
    req.setRawHeader("User-Agent", QByteArray("Iris/") + appinfo::kAppVersion);
    req.setTransferTimeout(kCheckTimeoutMs);
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);

    QNetworkReply* reply = ensureNam()->get(req);
    m_checkReply = reply;

    connect(reply, &QNetworkReply::finished, this, [this, reply, silentMode]() {
        if (m_checkReply == reply) {
            m_checkReply.clear();
        }
        reply->deleteLater();

        const int httpStatus = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (reply->error() != QNetworkReply::NoError) {
            if (reply->error() == QNetworkReply::OperationCanceledError) {
                return;
            }
            QString msg;
            if (httpStatus == 404) {
                msg = QStringLiteral("未找到该仓库或尚未发布任何 GitHub Release（HTTP 404）。");
            } else if (httpStatus == 403) {
                msg = QStringLiteral("GitHub API 请求频率受限（HTTP 403），请稍后再试。");
            } else {
                msg = QStringLiteral("检查更新失败：%1").arg(reply->errorString());
            }
            emit checkFailed(msg, silentMode);
            return;
        }

        ReleaseInfo info;
        QString parseErr;
        if (!parseLatestReleaseJson(reply->readAll(), info, &parseErr)) {
            emit checkFailed(parseErr, silentMode);
            return;
        }

        // Persist last check timestamp
        auto& cfg = AppConfig::instance();
        cfg.setLastUpdateCheckEpochSec(QDateTime::currentSecsSinceEpoch());
        cfg.save();

        const QString localVer = appinfo::currentVersion();
        if (appinfo::compareSemVer(info.version, localVer) > 0) {
            emit updateAvailable(info, silentMode);
        } else {
            emit upToDate(localVer, info.version, silentMode);
        }
    });
}

void UpdateChecker::cancelCheck() {
    if (m_checkReply) {
        m_checkReply->abort();
        m_checkReply.clear();
    }
}

bool UpdateChecker::isDownloading() const {
    return !m_downloadReply.isNull();
}

void UpdateChecker::downloadAsset(const QString& url, const QString& targetFilePath) {
    cancelDownload();

    if (url.isEmpty() || targetFilePath.isEmpty()) {
        emit downloadFinished(false, QString(), QStringLiteral("无效的下载地址或保存路径。"));
        return;
    }

    m_saveFile = new QSaveFile(targetFilePath, this);
    if (!m_saveFile->open(QIODevice::WriteOnly)) {
        const QString err = m_saveFile->errorString();
        m_saveFile->deleteLater();
        m_saveFile = nullptr;
        emit downloadFinished(false, QString(), QStringLiteral("无法创建保存文件：%1").arg(err));
        return;
    }

    m_downloadTargetPath = targetFilePath;
    m_downloadCanceled = false;

    QNetworkRequest req{QUrl(url)};
    req.setRawHeader("User-Agent", QByteArray("Iris/") + appinfo::kAppVersion);
    req.setTransferTimeout(kDownloadTimeoutMs);
    // Essential for GitHub release assets (302 redirect -> objects.githubusercontent.com)
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);

    QNetworkReply* reply = ensureNam()->get(req);
    m_downloadReply = reply;

    connect(reply, &QNetworkReply::readyRead, this, [this, reply]() {
        if (m_saveFile && m_saveFile->isOpen()) {
            m_saveFile->write(reply->readAll());
        }
    });
    connect(reply, &QNetworkReply::downloadProgress, this, &UpdateChecker::downloadProgress);
    connect(reply, &QNetworkReply::finished, this, [this, reply]() {
        if (m_downloadReply == reply) {
            m_downloadReply.clear();
        }

        const bool canceled = m_downloadCanceled;
        const QNetworkReply::NetworkError netErr = reply->error();
        const QString netErrStr = reply->errorString();

        bool ok = false;
        QString finalErr;
        if (m_saveFile) {
            if (!canceled && netErr == QNetworkReply::NoError) {
                const QByteArray tail = reply->readAll();
                if (!tail.isEmpty()) {
                    m_saveFile->write(tail);
                }
                ok = m_saveFile->commit();
                if (!ok) {
                    finalErr = QStringLiteral("写入目标文件失败：%1").arg(m_saveFile->errorString());
                }
            } else {
                m_saveFile->cancelWriting();
                finalErr = canceled ? QStringLiteral("已取消下载。")
                                    : QStringLiteral("下载失败：%1").arg(netErrStr);
            }
            m_saveFile->deleteLater();
            m_saveFile = nullptr;
        }

        reply->deleteLater();
        emit downloadFinished(ok, ok ? m_downloadTargetPath : QString(), finalErr);
    });
}

void UpdateChecker::cancelDownload() {
    m_downloadCanceled = true;
    if (m_downloadReply) {
        m_downloadReply->abort();
        m_downloadReply.clear();
    }
    if (m_saveFile) {
        m_saveFile->cancelWriting();
        m_saveFile->deleteLater();
        m_saveFile = nullptr;
    }
}

} // namespace iris
