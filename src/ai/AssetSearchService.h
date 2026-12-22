#pragma once
#include <QJsonObject>
#include <QMap>
#include <QStringList>
#include <QUrl>
#include <QVector>

namespace asset_search {
struct ProviderSettings {
    bool enabled = false;
    QString apiKey, baseUrl;
};
struct AssetSearchSettings {
    QStringList allowedLocalDirs;
    bool enableLocalSearch = true;
    bool enableExternalSearch = false;
    bool allowPaidProviders = false;
    bool allowAutoDownload = false;
    QMap<QString, ProviderSettings> providers;
    static AssetSearchSettings load();
    void save() const;
    QJsonObject toSafeJson() const;
};
struct LocalAssetHit {
    QString filePath, fileName, folderName, mediaType, modifiedIso;
    qint64 fileSizeBytes = 0;
    double durationSec = 0.0;
    int width = 0, height = 0;
};
struct ExternalAssetHit {
    QString id, provider, tier, mediaType, title, author, license, sourceUrl, previewUrl, downloadUrl;
    bool attributionRequired = false;
    double durationSec = 0.0;
    int width = 0, height = 0;
};
QString localMediaType(const QString &path);
QString allowedCanonicalPath(const QString &candidatePath, const QStringList &roots);
bool isPathWithinAllowedRoots(const QString &candidatePath, const QStringList &roots);
bool isSafeDownloadUrl(const QUrl &url, bool allowLoopbackForTest = false, QString *reason = nullptr);
QString sanitizeAssetFilename(const QString &title, const QString &fallbackExt);
QVector<LocalAssetHit> searchLocalDirectories(const QStringList &roots, const QString &query,
    const QString &mediaType, int maxResults, bool *truncated = nullptr);

QVector<ExternalAssetHit> parseOpenverseResponse(const QJsonObject &response);
QVector<ExternalAssetHit> parseWikimediaResponse(const QJsonObject &response);
QVector<ExternalAssetHit> parsePexelsResponse(const QJsonObject &response);
QVector<ExternalAssetHit> parsePixabayResponse(const QJsonObject &response);
QVector<ExternalAssetHit> parseFreesoundResponse(const QJsonObject &response);
QVector<ExternalAssetHit> parseShutterstockResponse(const QJsonObject &response);
QVector<ExternalAssetHit> parseCustomPaidResponse(const QJsonObject &response);
QVector<ExternalAssetHit> searchExternalProviders(const AssetSearchSettings &settings,
    const QString &query, const QString &mediaType, const QString &tier,
    const QString &providerFilter, int maxResults, QStringList *skippedProviders,
    QStringList *warnings, QString *err, const QMap<QString, QString> &baseUrlOverrides = {},
    int requestTimeoutMs = 20000);
struct DownloadTimeouts {
    int inactivityMs = 20000;
    int totalMs = 300000;
};
struct DownloadResult {
    bool ok = false;
    bool needsApproval = false;
    QString savedPath, creditsJsonPath, creditsTextPath, error;
};
DownloadResult downloadExternalAsset(const AssetSearchSettings &settings, const ExternalAssetHit &hit,
    const QString &targetBaseDir, bool approvedByUser, bool allowLoopbackForTest = false,
    DownloadTimeouts timeouts = {});
bool appendAssetCredit(const QString &assetsDir, const ExternalAssetHit &hit,
    const QString &savedFileName, QString *jsonPathOut, QString *txtPathOut, QString *err);
} // namespace asset_search
