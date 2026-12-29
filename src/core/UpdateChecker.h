#pragma once

#include <QByteArray>
#include <QMetaType>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QtTypes>

class QNetworkAccessManager;
class QNetworkReply;
class QSaveFile;

namespace iris {

struct UpdateAsset {
    QString url;
    QByteArray sha256;
    qint64 bytes = 0;
    bool valid() const { return !url.isEmpty() && sha256.size() == 32 && bytes > 0; }
};

struct ReleaseInfo {
    QString tagName;
    QString version;
    QString title;
    QString releaseNotes;
    QString htmlUrl;
    QString publishedAt;
    QString assetName;
    QString assetDownloadUrl;
    qint64 assetSizeBytes = 0;
    UpdateAsset full;
    UpdateAsset patch;
};

class UpdateChecker : public QObject {
    Q_OBJECT

public:
    explicit UpdateChecker(QObject* parent = nullptr);
    ~UpdateChecker() override;

    // Resolve active repo slug: user config override -> compile-time default
    static QString effectiveRepoSlug();

    // Pure offline JSON parser for GitHub /releases/latest response (also directly unit-tested)
    static bool parseLatestReleaseJson(const QByteArray& jsonData,
                                       ReleaseInfo& out,
                                       QString* errorOut = nullptr);

    void checkLatestRelease(const QString& repoSlugOverride = QString(), bool silentMode = false);
    void cancelCheck();

    // Streamed direct download of a Release asset (supports GitHub 302 redirects)
    void downloadAsset(const QString& url, const QString& targetFilePath, qint64 expectedBytes = 0);
    void cancelDownload();
    bool isDownloading() const;

signals:
    void updateAvailable(const iris::ReleaseInfo& info, bool silentMode);
    void upToDate(const QString& currentVersion, const QString& latestVersion, bool silentMode);
    void checkFailed(const QString& message, bool silentMode);

    void downloadProgress(qint64 bytesReceived, qint64 bytesTotal);
    void downloadFinished(bool ok, const QString& savedPath, const QString& errorMessage, bool canceled);

private:
    QNetworkAccessManager* ensureNam();

    QNetworkAccessManager* m_nam = nullptr;
    QPointer<QNetworkReply> m_checkReply;
    QPointer<QNetworkReply> m_downloadReply;
    QSaveFile* m_saveFile = nullptr;
    QString m_downloadTargetPath;
    bool m_downloadCanceled = false;
    QString m_downloadError;
    qint64 m_expectedBytes = 0;
    void drainDownload(QNetworkReply* reply);
};

} // namespace iris

Q_DECLARE_METATYPE(iris::ReleaseInfo)
