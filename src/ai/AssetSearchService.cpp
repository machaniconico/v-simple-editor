#include "AssetSearchService.h"

#include <QBuffer>
#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QEventLoop>
#include <QHostInfo>
#include <QImageReader>
#include <QJsonArray>
#include <QJsonDocument>
#include <QNetworkAccessManager>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QSettings>
#include <QtEndian>
#include <QTimer>
#include <QUrlQuery>
#include <QUuid>

#include <algorithm>
#include <memory>

namespace asset_search {
static const QStringList providersList{"openverse", "wikimedia", "pexels", "pixabay",
                                        "freesound", "shutterstock", "custom_paid"};
static bool paid(const QString &id) { return id == "shutterstock" || id == "custom_paid"; }
static bool keyless(const QString &id) { return id == "openverse" || id == "wikimedia"; }

AssetSearchSettings AssetSearchSettings::load()
{
    QSettings prefs("VSimpleEditor", "Preferences");
    prefs.beginGroup("assetSearch");
    AssetSearchSettings s;
    s.allowedLocalDirs = prefs.value("allowedLocalDirs").toStringList();
    s.enableLocalSearch = prefs.value("enableLocalSearch", true).toBool();
    s.enableExternalSearch = prefs.value("enableExternalSearch", false).toBool();
    s.allowPaidProviders = prefs.value("allowPaidProviders", false).toBool();
    s.allowAutoDownload = prefs.value("allowAutoDownload", false).toBool();
    for (const auto &id : providersList) {
        prefs.beginGroup("providers/" + id);
        s.providers[id] = {prefs.value("enabled", keyless(id)).toBool(),
                           prefs.value("apiKey").toString(), prefs.value("baseUrl").toString()};
        prefs.endGroup();
    }
    return s;
}

void AssetSearchSettings::save() const
{
    QSettings prefs("VSimpleEditor", "Preferences");
    prefs.beginGroup("assetSearch");
    prefs.setValue("allowedLocalDirs", allowedLocalDirs);
    prefs.setValue("enableLocalSearch", enableLocalSearch);
    prefs.setValue("enableExternalSearch", enableExternalSearch);
    prefs.setValue("allowPaidProviders", allowPaidProviders);
    prefs.setValue("allowAutoDownload", allowAutoDownload);
    for (const auto &id : providersList) {
        const auto p = providers.value(id);
        prefs.beginGroup("providers/" + id);
        prefs.setValue("enabled", p.enabled);
        prefs.setValue("apiKey", p.apiKey);
        prefs.setValue("baseUrl", p.baseUrl);
        prefs.endGroup();
    }
}

QJsonObject AssetSearchSettings::toSafeJson() const
{
    QJsonObject list;
    for (const auto &id : providersList) {
        const auto p = providers.value(id);
        list[id] = QJsonObject{{"enabled", p.enabled}, {"configured", keyless(id) ||
            (!p.apiKey.isEmpty() && (id != "custom_paid" || !p.baseUrl.isEmpty()))}};
    }
    return {{"enableLocalSearch", enableLocalSearch}, {"enableExternalSearch", enableExternalSearch},
            {"allowPaidProviders", allowPaidProviders}, {"allowAutoDownload", allowAutoDownload},
            {"allowedLocalDirs", QJsonArray::fromStringList(allowedLocalDirs)}, {"providers", list}};
}

static QString canonical(const QString &path)
{
    const QString native = QDir::fromNativeSeparators(path);
    if (!QDir::isAbsolutePath(native) || native.split('/').contains("..") ||
        native.startsWith("//") || native.startsWith(':')) return {};
    return QFileInfo(native).canonicalFilePath();
}

QString allowedCanonicalPath(const QString &path, const QStringList &roots)
{
    const auto file = canonical(path);
    if (file.isEmpty()) return {};
    for (const auto &root : roots) {
        auto base = canonical(root);
        if (base.isEmpty()) continue;
        if (file == base) return file;
        if (!base.endsWith('/')) base += '/';
        if (file.startsWith(base)) return file;
    }
    return {};
}

bool isPathWithinAllowedRoots(const QString &path, const QStringList &roots)
{
    return !allowedCanonicalPath(path, roots).isEmpty();
}

static QString mediaKind(const QString &ext)
{
    static const QStringList images{"jpg","jpeg","png","webp","gif","bmp","tif","tiff","avif","exr","tga"};
    static const QStringList video{"mp4","mov","mkv","webm","avi","m4v","mpg","mpeg","mxf","ogv"};
    static const QStringList audio{"wav","mp3","ogg","flac","aac","m4a","opus","aiff","mid","midi"};
    if (images.contains(ext)) return "image";
    if (video.contains(ext)) return "video";
    if (audio.contains(ext)) return "audio";
    return {};
}

QString localMediaType(const QString &path)
{
    return mediaKind(QFileInfo(path).suffix().toLower());
}

QString sanitizeAssetFilename(const QString &title, const QString &fallbackExt)
{
    QString stem = title.left(96);
    stem.replace(QRegularExpression("[^A-Za-z0-9_-]+"), "_");
    QString ext = fallbackExt.toLower();
    if (ext.startsWith('.')) ext.remove(0, 1);
    return "asset_" + stem + "." + (mediaKind(ext).isEmpty() ? QString("jpg") : ext);
}

QVector<LocalAssetHit> searchLocalDirectories(const QStringList &roots, const QString &query,
    const QString &mediaType, int maxResults, bool *truncated)
{
    if (truncated) *truncated = false;
    QVector<LocalAssetHit> hits;
    QSet<QString> seen;
    int budget = 50000;
    static const QRegularExpression whitespace(QStringLiteral("\\s+"),
                                               QRegularExpression::UseUnicodePropertiesOption);
    auto tokens = query.trimmed().split(whitespace, Qt::SkipEmptyParts);
    for (auto &token : tokens)
        token = QDir::fromNativeSeparators(token);
    const auto add = [&](const QFileInfo &fi, const QString &root, const QDir *directory) {
        const auto kind = mediaKind(fi.suffix().toLower());
        if (kind.isEmpty() || (!mediaType.isEmpty() && mediaType != "any" && mediaType != "all" && kind != mediaType)
            || !fi.isFile()) return true;
        if (!tokens.isEmpty()) {
            const auto matchTarget = directory
                ? directory->dirName() + QLatin1Char('/') + directory->relativeFilePath(fi.absoluteFilePath())
                : fi.fileName();
            if (!std::all_of(tokens.cbegin(), tokens.cend(), [&](const QString &token) {
                    return matchTarget.contains(token, Qt::CaseInsensitive);
                }))
                return true;
        }
        const auto file = allowedCanonicalPath(fi.absoluteFilePath(), {root});
        if (file.isEmpty() || seen.contains(file)) return true;
        if (hits.size() >= maxResults) return false;
        seen.insert(file);
        LocalAssetHit hit{file, fi.fileName(), fi.dir().dirName(), kind,
                          fi.lastModified().toUTC().toString(Qt::ISODate), fi.size()};
        if (kind == "image") {
            const auto size = QImageReader(file).size();
            if (size.isValid()) { hit.width = size.width(); hit.height = size.height(); }
        }
        hits.append(hit);
        return true;
    };
    for (const auto &path : roots) {
        const auto root = canonical(path);
        if (root.isEmpty()) continue;
        const QFileInfo rootInfo(root);
        if (rootInfo.isFile()) {
            if (add(rootInfo, root, nullptr)) continue;
        } else {
            const QDir directory(root);
            QDirIterator it(root, QDir::Files | QDir::NoSymLinks, QDirIterator::Subdirectories);
            while (it.hasNext()) {
                it.next();
                if (--budget < 0 || !add(it.fileInfo(), root, &directory)) {
                    if (truncated) *truncated = true;
                    return hits;
                }
            }
            continue;
        }
        if (truncated) *truncated = true;
        break;
    }
    return hits;
}

static ExternalAssetHit baseHit(const QJsonObject &item, const QString &provider, const QString &type)
{
    ExternalAssetHit h;
    h.provider = provider;
    h.tier = paid(provider) ? "paid" : "free";
    h.mediaType = type;
    h.id = item["id"].toVariant().toString();
    h.title = item["title"].toString();
    h.width = item["width"].toInt();
    h.height = item["height"].toInt();
    h.durationSec = item["duration"].toDouble();
    return h;
}

QVector<ExternalAssetHit> parseOpenverseResponse(const QJsonObject &response)
{
    QVector<ExternalAssetHit> hits;
    for (auto value : response["results"].toArray()) {
        const auto item = value.toObject();
        auto h = baseHit(item, "openverse", item.contains("duration") ? "audio" : "image");
        h.durationSec /= 1000;
        h.author = item["creator"].toString();
        h.license = (item["license"].toString() + " " + item["license_version"].toString()).trimmed();
        h.attributionRequired = item["license"].toString().startsWith("by", Qt::CaseInsensitive);
        h.sourceUrl = item["foreign_landing_url"].toString();
        h.previewUrl = item["thumbnail"].toString();
        h.downloadUrl = item["url"].toString();
        if (!h.downloadUrl.isEmpty()) hits.append(h);
    }
    return hits;
}

QVector<ExternalAssetHit> parseWikimediaResponse(const QJsonObject &response)
{
    QVector<ExternalAssetHit> hits;
    const auto pages = response["query"]["pages"];
    auto list = pages.toArray();
    for (auto page : pages.toObject()) list.append(page);
    for (QJsonValue page : list) {
        const auto info = page["imageinfo"].toArray();
        if (info.isEmpty()) continue;
        const auto item = info.first().toObject();
        const auto mime = item["mime"].toString().section(';', 0, 0).trimmed().toLower();
        const auto url = item["url"].toString();
        const auto title = page["title"].toString();
        static const QStringList rasterTypes{"image/png", "image/jpeg", "image/webp",
            "image/gif", "image/bmp", "image/tiff"};
        QString kind;
        if (!item.contains("mime") || rasterTypes.contains(mime)) {
            kind = "image";
        } else if (mime == "application/ogg") {
            const bool video = item["mediatype"].toString().compare("VIDEO", Qt::CaseInsensitive) == 0
                || QUrl(url).path().endsWith(".ogv", Qt::CaseInsensitive)
                || title.endsWith(".ogv", Qt::CaseInsensitive);
            kind = video ? "video" : "audio";
        } else if ((mime.startsWith("audio/") || mime.startsWith("video/"))
            && mime.size() > 6 && !mime.endsWith("+xml") && !mime.endsWith("+json")) {
            kind = mime.section('/', 0, 0);
        } else {
            continue;
        }
        auto h = baseHit(item, "wikimedia", kind);
        h.id = page["pageid"].toVariant().toString();
        h.title = title;
        h.author = item["extmetadata"]["Artist"]["value"].toString().remove(QRegularExpression("<[^>]*>"));
        h.license = item["extmetadata"]["LicenseShortName"]["value"].toString();
        h.attributionRequired = item["extmetadata"]["AttributionRequired"]["value"].toString() != "false";
        h.sourceUrl = item["descriptionurl"].toString();
        h.downloadUrl = url;
        h.previewUrl = item["thumburl"].toString(h.downloadUrl);
        if (!h.downloadUrl.isEmpty()) hits.append(h);
    }
    return hits;
}

QVector<ExternalAssetHit> parsePexelsResponse(const QJsonObject &response)
{
    QVector<ExternalAssetHit> hits;
    auto entries = response["photos"].toArray();
    for (auto video : response["videos"].toArray()) entries.append(video);
    for (auto value : entries) {
        const auto item = value.toObject();
        const bool video = item.contains("video_files");
        auto h = baseHit(item, "pexels", video ? "video" : "image");
        h.title = item["alt"].toString(h.id);
        h.author = video ? item["user"]["name"].toString() : item["photographer"].toString();
        h.license = "Pexels License";
        h.sourceUrl = item["url"].toString();
        h.previewUrl = video ? item["image"].toString() : item["src"]["medium"].toString();
        h.downloadUrl = item["src"]["original"].toString();
        for (QJsonValue file : item["video_files"].toArray()) {
            if (file["file_type"].toString("video/mp4") != "video/mp4") continue;
            h.downloadUrl = file["link"].toString();
            if (file["width"].toInt() == 1280) break;
        }
        if (!h.downloadUrl.isEmpty()) hits.append(h);
    }
    return hits;
}

QVector<ExternalAssetHit> parsePixabayResponse(const QJsonObject &response)
{
    QVector<ExternalAssetHit> hits;
    for (auto value : response["hits"].toArray()) {
        const auto item = value.toObject();
        const bool video = item.contains("videos");
        auto h = baseHit(item, "pixabay", video ? "video" : "image");
        h.title = item["tags"].toString();
        h.author = item["user"].toString();
        h.license = "Pixabay Content License";
        h.sourceUrl = item["pageURL"].toString();
        const auto medium = item["videos"]["medium"];
        h.width = video ? medium["width"].toInt() : item["imageWidth"].toInt();
        h.height = video ? medium["height"].toInt() : item["imageHeight"].toInt();
        h.previewUrl = video ? item["videos"]["tiny"]["url"].toString() : item["previewURL"].toString();
        h.downloadUrl = video ? medium["url"].toString() : item["largeImageURL"].toString(item["webformatURL"].toString());
        if (!h.downloadUrl.isEmpty()) hits.append(h);
    }
    return hits;
}

QVector<ExternalAssetHit> parseFreesoundResponse(const QJsonObject &response)
{
    QVector<ExternalAssetHit> hits;
    for (auto value : response["results"].toArray()) {
        const auto item = value.toObject();
        auto h = baseHit(item, "freesound", "audio");
        h.title = item["name"].toString();
        h.author = item["username"].toString();
        h.license = item["license"].toString();
        h.attributionRequired = !h.license.contains("/zero/");
        h.sourceUrl = item["url"].toString();
        h.previewUrl = item["previews"]["preview-hq-mp3"].toString(item["previews"]["preview-lq-mp3"].toString());
        // Original files require OAuth. Only expose the public preview rendition.
        h.downloadUrl = h.previewUrl;
        if (!h.downloadUrl.isEmpty()) hits.append(h);
    }
    return hits;
}

QVector<ExternalAssetHit> parseShutterstockResponse(const QJsonObject &response)
{
    QVector<ExternalAssetHit> hits;
    for (auto value : response["data"].toArray()) {
        const auto item = value.toObject();
        auto h = baseHit(item, "shutterstock", item["media_type"].toString("image"));
        h.title = item["description"].toString();
        h.author = item["contributor"]["id"].toVariant().toString();
        h.license = "Shutterstock (license required)";
        h.sourceUrl = item["url"].toString();
        h.previewUrl = item["assets"]["preview"]["url"].toString(item["assets"]["preview_mp4"]["url"].toString());
        h.downloadUrl = item["download_url"].toString();
        if (!h.id.isEmpty()) hits.append(h);
    }
    return hits;
}

QVector<ExternalAssetHit> parseCustomPaidResponse(const QJsonObject &response)
{
    QVector<ExternalAssetHit> hits;
    for (auto value : response["results"].toArray()) {
        const auto item = value.toObject();
        auto h = baseHit(item, "custom_paid", item["mediaType"].toString("image"));
        h.author = item["author"].toString();
        h.license = item["license"].toString();
        h.sourceUrl = item["sourceUrl"].toString();
        h.previewUrl = item["previewUrl"].toString();
        h.downloadUrl = item["downloadUrl"].toString();
        h.attributionRequired = item["attributionRequired"].toBool(true);
        h.durationSec = item["durationSec"].toDouble(h.durationSec);
        if (!h.downloadUrl.isEmpty()) hits.append(h);
    }
    return hits;
}

static bool publicAddress(const QHostAddress &ip, bool test)
{
    if (ip.isLoopback()) return test;
    bool ipv4 = false;
    const auto v4 = ip.toIPv4Address(&ipv4);
    if (ipv4) {
        const QHostAddress address(v4);
        static const QList<QPair<QHostAddress,int>> blocked{
            QHostAddress::parseSubnet("0.0.0.0/8"), QHostAddress::parseSubnet("10.0.0.0/8"),
            QHostAddress::parseSubnet("100.64.0.0/10"), QHostAddress::parseSubnet("127.0.0.0/8"),
            QHostAddress::parseSubnet("169.254.0.0/16"), QHostAddress::parseSubnet("172.16.0.0/12"),
            QHostAddress::parseSubnet("192.0.0.0/24"), QHostAddress::parseSubnet("192.168.0.0/16"),
            QHostAddress::parseSubnet("198.18.0.0/15"), QHostAddress::parseSubnet("224.0.0.0/3")};
        for (const auto &range : blocked)
            if (address.isInSubnet(range)) return false;
        return true;
    }
    return ip.isInSubnet(QHostAddress::parseSubnet("2000::/3"))
        && !ip.isInSubnet(QHostAddress::parseSubnet("2002::/16"))
        && !ip.isInSubnet(QHostAddress::parseSubnet("2001::/32"));
}

bool isSafeDownloadUrl(const QUrl &url, bool test, QString *reason)
{
    auto host = url.host().toLower();
    while (host.endsWith('.')) host.chop(1);
    const QHostAddress ip(host);
    const bool safe = url.isValid() && !host.isEmpty() && url.userInfo().isEmpty()
        && (url.scheme() == "https" || (test && ip.isLoopback() && url.scheme() == "http"))
        && (ip.isNull() ? host.contains('.') && !host.endsWith(".local") && !host.endsWith(".localhost")
                        : publicAddress(ip, test));
    if (!safe && reason) *reason = "Unsafe asset URL";
    return safe;
}

// Validate every DNS answer, then connect to the checked address without a second lookup.
// Keep the original hostname for TLS verification/SNI and HTTP virtual hosting.
static QByteArray fetch(QUrl url, QByteArray authorization, qsizetype limit, bool test, QString *err,
    int totalMs, int inactivityMs = 0, QByteArray *contentType = nullptr)
{
    QNetworkAccessManager manager;
    manager.setProxy(QNetworkProxy::NoProxy);
    QTimer deadline;
    deadline.setTimerType(Qt::PreciseTimer);
    deadline.setSingleShot(true);
    deadline.start(totalMs);
    QTimer inactivity;
    inactivity.setTimerType(Qt::PreciseTimer);
    inactivity.setSingleShot(true);
    inactivity.setInterval(inactivityMs);
    if (inactivityMs > 0) inactivity.start();
    *err = "Asset request failed";
    for (int hop = 0; hop <= 5; ++hop) {
        if (!isSafeDownloadUrl(url, test, err)) return {};
        QEventLoop loop;
        QObject::connect(&deadline, &QTimer::timeout, &loop, [&] {
            *err = "Asset request timed out (total deadline)";
            loop.quit();
        });
        QObject::connect(&inactivity, &QTimer::timeout, &loop, [&] {
            *err = "Asset download timed out (inactivity)";
            loop.quit();
        });
        const auto timedOut = [&] { return !deadline.isActive() || (inactivityMs > 0 && !inactivity.isActive()); };
        QHostAddress ip(url.host());
        if (ip.isNull()) {
            QList<QHostAddress> addresses;
            const int lookupId = QHostInfo::lookupHost(url.host(), &loop, [&](const QHostInfo &info) {
                addresses = info.addresses();
                loop.quit();
            });
            loop.exec();
            if (timedOut()) {
                QHostInfo::abortHostLookup(lookupId);
                return {};
            }
            if (addresses.isEmpty()) return {};
            ip = addresses.first();
            for (const auto &address : addresses) {
                if (!publicAddress(address, false)) {
                    *err = "Unsafe asset URL (DNS resolved to a restricted address)";
                    return {};
                }
                if (address.protocol() == QAbstractSocket::IPv4Protocol) ip = address;
            }
        }
        QUrl pinned = url;
        pinned.setHost(ip.toString());
        QNetworkRequest req(pinned);
        req.setPeerVerifyName(url.host());
        req.setAttribute(QNetworkRequest::Http2AllowedAttribute, false);
        req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
        req.setRawHeader("Host", url.authority(QUrl::FullyEncoded).toLatin1());
        req.setRawHeader("User-Agent", "VSimpleEditor/1.0 (asset search)");
        req.setRawHeader("Accept-Encoding", "identity");
        if (!authorization.isEmpty()) req.setRawHeader("Authorization", authorization);
        std::unique_ptr<QNetworkReply> reply(manager.get(req));
        reply->setReadBufferSize(256 * 1024);
        QByteArray bytes;
        bool overflow = false;
        const auto drain = [&] {
            if (reply->bytesAvailable() > limit - bytes.size()
                || reply->header(QNetworkRequest::ContentLengthHeader).toLongLong() > limit) {
                overflow = true;
                loop.quit();
            } else if (reply->bytesAvailable()) bytes += reply->readAll();
        };
        const auto activity = [&] {
            if (inactivity.isActive()) inactivity.start();
        };
        QObject::connect(reply.get(), &QIODevice::readyRead, &loop, [&] {
            activity();
            drain();
        });
        QObject::connect(reply.get(), &QNetworkReply::downloadProgress, &loop, activity);
        QObject::connect(reply.get(), &QNetworkReply::finished, &loop, &QEventLoop::quit);
        if (!reply->isFinished()) loop.exec();
        if (timedOut() || overflow || reply->error() != QNetworkReply::NoError) return {};
        drain();
        if (overflow) return {};
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (status >= 300 && status < 400 && reply->hasRawHeader("Location")) {
            url = url.resolved(QUrl::fromEncoded(reply->rawHeader("Location")));
            authorization.clear();
            continue;
        }
        if (status != 200 || bytes.isEmpty()) return {};
        if (contentType) *contentType = reply->rawHeader("Content-Type");
        err->clear();
        return bytes;
    }
    return {};
}

static void setSearchQuery(QUrl &url, const QUrlQuery &params)
{
    auto encoded = QUrlQuery(url).query(QUrl::FullyEncoded);
    if (!encoded.isEmpty()) encoded += '&';
    // Providers use form-style query decoding, where a literal '+' means space.
    auto searchParams = params.query(QUrl::FullyEncoded);
    encoded += searchParams.replace(QLatin1Char('+'), QStringLiteral("%2B"));
    url.setQuery(encoded, QUrl::StrictMode);
}

static bool containsSecret(const AssetSearchSettings &s, const QString &value)
{
    for (const auto &p : s.providers)
        if (!p.apiKey.isEmpty() && (value.contains(p.apiKey) ||
            QUrl::fromPercentEncoding(value.toUtf8()).contains(p.apiKey))) return true;
    return false;
}

QVector<ExternalAssetHit> searchExternalProviders(const AssetSearchSettings &s,
    const QString &query, const QString &mediaType, const QString &tier,
    const QString &filter, int maxResults, QStringList *skipped, QStringList *warnings,
    QString *err, const QMap<QString, QString> &overrides, int requestTimeoutMs)
{
    if (err) err->clear();
    const auto type = mediaType == "all" || mediaType == "any" ? QString() : mediaType;
    if (!s.enableExternalSearch || query.trimmed().isEmpty() || maxResults <= 0
        || (!filter.isEmpty() && !providersList.contains(filter))
        || !QStringList{"", "all", "free", "paid"}.contains(tier)
        || !QStringList{"", "image", "video", "audio"}.contains(type)) {
        if (err) *err = "External search disabled or invalid filters";
        return {};
    }
    QList<QVector<ExternalAssetHit>> groups;
    const auto count = QString::number(qBound(1, maxResults, 50));
    const auto encode = [](const QString &value) { return QString::fromLatin1(QUrl::toPercentEncoding(value)); };
    const auto keyword = encode(query);
    const auto effectiveTier = tier.isEmpty() ? (paid(filter) ? QString("paid") : QString("free")) : tier;
    for (const auto &id : providersList) {
        if (!filter.isEmpty() && id != filter) continue;
        if ((effectiveTier == "paid" && !paid(id)) || (effectiveTier == "free" && paid(id))) {
            if (!filter.isEmpty() && !tier.isEmpty()) {
                if (skipped) skipped->append(id);
                if (warnings) warnings->append(id + ": provider does not match requested tier " + tier);
            }
            continue;
        }
        if (paid(id) && !s.allowPaidProviders) {
            if (skipped) skipped->append(id);
            if (warnings) warnings->append(id + ": paid providers are disabled");
            continue;
        }
        const auto p = s.providers.value(id);
        if (!p.enabled || (!keyless(id) && p.apiKey.isEmpty())
            || p.apiKey.contains('\r') || p.apiKey.contains('\n')
            || (id == "openverse" && type == "video")
            || (id == "freesound" && !type.isEmpty() && type != "audio")
            || (type == "audio" && (id == "pexels" || id == "pixabay" || id == "shutterstock"))) {
            if (skipped) skipped->append(id);
            continue;
        }
        QString endpoint;
        QByteArray auth;
        QUrlQuery params;
        const bool video = type == "video";
        auto parser = &parseOpenverseResponse;
        if (id == "wikimedia") {
            endpoint = "https://commons.wikimedia.org/w/api.php";
            params.setQuery("action=query&generator=search&gsrnamespace=6&prop=imageinfo&iiprop=url|size|mime|mediatype|extmetadata&iiurlwidth=320&format=json");
            const auto fileType = type == "image" ? QString("bitmap|drawing") : type;
            params.addQueryItem("gsrsearch", keyword + (fileType.isEmpty() ? QString() : encode(" filetype:" + fileType)));
            params.addQueryItem("gsrlimit", count);
            parser = parseWikimediaResponse;
        } else if (id == "openverse") {
            endpoint = type == "audio" ? "https://api.openverse.org/v1/audio/" : "https://api.openverse.org/v1/images/";
            params.addQueryItem("q", keyword);
            params.addQueryItem("page_size", count);
        } else if (id == "freesound") {
            endpoint = "https://freesound.org/apiv2/search/text/";
            params.addQueryItem("query", keyword);
            params.addQueryItem("fields", "id,name,url,username,license,duration,previews");
            params.addQueryItem("page_size", count);
            auth = "Token " + p.apiKey.toUtf8();
            parser = parseFreesoundResponse;
        } else {
            params.addQueryItem("per_page", id == "pixabay" && maxResults < 3 ? QString("3") : count);
            if (id == "pexels") {
                endpoint = video ? "https://api.pexels.com/videos/search" : "https://api.pexels.com/v1/search";
                params.addQueryItem("query", keyword);
                auth = p.apiKey.toUtf8();
                parser = parsePexelsResponse;
            } else if (id == "pixabay") {
                endpoint = video ? "https://pixabay.com/api/videos/" : "https://pixabay.com/api/";
                params.addQueryItem("q", keyword);
                params.addQueryItem("key", encode(p.apiKey));
                parser = parsePixabayResponse;
            } else {
                auth = "Bearer " + p.apiKey.toUtf8();
                if (id == "shutterstock") {
                    endpoint = video ? "https://api.shutterstock.com/v2/videos/search" : "https://api.shutterstock.com/v2/images/search";
                    params.addQueryItem("query", keyword);
                    parser = parseShutterstockResponse;
                } else {
                    endpoint = p.baseUrl;
                    params.addQueryItem("q", keyword);
                    params.addQueryItem("mediaType", type);
                    parser = parseCustomPaidResponse;
                }
            }
        }
        const bool test = overrides.contains(id);
        QUrl url(overrides.value(id, endpoint));
        setSearchQuery(url, params);
        QString error;
        const auto raw = fetch(url, auth, 5 * 1024 * 1024, test, &error, requestTimeoutMs);
        const auto doc = QJsonDocument::fromJson(raw);
        if (!doc.isObject() || containsSecret(s, QString::fromUtf8(doc.toJson(QJsonDocument::Compact)))) {
            if (warnings) warnings->append(error.isEmpty() ? id + " search failed" : id + " search failed: " + error);
            continue;
        }
        QVector<ExternalAssetHit> group;
        for (auto hit : parser(doc.object())) {
            if (hit.mediaType != "image" && hit.mediaType != "audio" && hit.mediaType != "video") continue;
            if (!type.isEmpty() && hit.mediaType != type) continue;
            if (!isSafeDownloadUrl(QUrl(hit.downloadUrl), test)) hit.downloadUrl.clear();
            if (!isSafeDownloadUrl(QUrl(hit.previewUrl), test)) hit.previewUrl.clear();
            group.append(hit);
        }
        if (!group.isEmpty()) groups.append(group);
    }
    // Keep a full first page from one service from hiding every other provider.
    QVector<ExternalAssetHit> hits;
    for (int index = 0; ; ++index) {
        const auto before = hits.size();
        for (const auto &group : groups) {
            if (index < group.size()) hits.append(group.at(index));
            if (hits.size() >= qMin(maxResults, 100)) return hits;
        }
        if (hits.size() == before) return hits;
    }
}

bool appendAssetCredit(const QString &dir, const ExternalAssetHit &h, const QString &name,
    QString *jsonOut, QString *txtOut, QString *err)
{
    if (dir.isEmpty() || !QFileInfo(dir).isDir()) {
        if (err) *err = "Invalid credits directory";
        return false;
    }
    const QString json = QDir(dir).filePath("credits.json");
    const QString txt = QDir(dir).filePath("credits.txt");
    if (err) *err = "Cannot update credits";
    if (QFileInfo(json).isSymLink() || QFileInfo(txt).isSymLink()) return false;
    QJsonArray credits;
    QFile previous(json);
    if (previous.exists()) {
        if (!previous.open(QIODevice::ReadOnly)) return false;
        const auto doc = QJsonDocument::fromJson(previous.readAll());
        if (!doc.isArray()) return false;
        credits = doc.array();
        previous.close();
    }
    credits.append(QJsonObject{{"file", name}, {"provider", h.provider}, {"title", h.title},
        {"author", h.author}, {"license", h.license}, {"sourceUrl", h.sourceUrl},
        {"attributionRequired", h.attributionRequired}});
    QByteArray lines;
    for (const QJsonValue entry : credits) {
        QStringList fields;
        for (const auto key : {"file", "provider", "title", "author", "license", "sourceUrl"})
            fields << entry[key].toString().simplified();
        lines += fields.join(" | ").toUtf8() + '\n';
    }
    QSaveFile data(json), text(txt);
    const auto bytes = QJsonDocument(credits).toJson();
    if (!data.open(QIODevice::WriteOnly) || !text.open(QIODevice::WriteOnly)
        || data.write(bytes) != bytes.size() || text.write(lines) != lines.size()
        || !text.commit() || !data.commit()) return false;
    if (jsonOut) *jsonOut = json;
    if (txtOut) *txtOut = txt;
    if (err) err->clear();
    return true;
}

static bool acceptsContentType(QByteArray mime, const QString &kind)
{
    mime = mime.split(';').first().trimmed().toLower();
    if (mime.isEmpty() || mime == "application/octet-stream" || mime == "binary/octet-stream")
        return true; // The body still has to pass format validation.
    if (mime.endsWith("+xml") || mime.endsWith("+json")) return false;
    if (mime.startsWith(kind.toLatin1() + '/')) return true;
    return (kind == "audio" || kind == "video") && (mime == "application/ogg" || mime == "application/mp4");
}

static QString verifiedExtension(const QByteArray &bytes, const QString &kind, const QString &urlExt)
{
    if (kind == "image") {
        QBuffer data;
        data.setData(bytes);
        data.open(QIODevice::ReadOnly);
        QImageReader reader(&data);
        reader.setDecideFormatFromContent(true);
        const auto format = QString::fromLatin1(reader.format());
        if (mediaKind(format) != "image" || !reader.size().isValid() || reader.read().isNull()) return {};
        return format;
    }
    if ((kind != "audio" && kind != "video") || bytes.size() < 12) return {};
    auto prefix = bytes.left(128).trimmed();
    if (prefix.startsWith("\xef\xbb\xbf")) prefix = prefix.mid(3).trimmed();
    if (prefix.startsWith('<') || prefix.startsWith('{') || prefix.startsWith('[')) return {};
    const auto signature = QByteArrayView(bytes).first(12);
    const auto box = signature.sliced(4, 4);
    const auto subtype = signature.sliced(8, 4);
    if (box == "ftyp") {
        const auto boxSize = qFromBigEndian<quint32>(bytes.constData());
        if (boxSize < 16 || boxSize > bytes.size()) return {};
        if (kind == "audio") return "m4a";
        return urlExt == "mov" || urlExt == "m4v" ? urlExt : QString("mp4");
    }
    if (signature.startsWith("OggS"))
        return kind == "video" ? QString("ogv") : urlExt == "opus" ? urlExt : QString("ogg");
    if (kind == "video") {
        if (signature.startsWith("\x1a\x45\xdf\xa3")) return urlExt == "webm" ? urlExt : QString("mkv");
        if (signature.startsWith("RIFF") && subtype == "AVI ") return "avi";
        if (signature.startsWith(QByteArrayView("\x00\x00\x01\xba", 4))) return "mpg";
        if (signature.startsWith("\x06\x0e\x2b\x34\x02\x05\x01\x01")) return "mxf";
        return {};
    }
    if (signature.startsWith("RIFF") && subtype == "WAVE") return "wav";
    if (signature.startsWith("FORM") && (subtype == "AIFF" || subtype == "AIFC")) return "aiff";
    if (signature.startsWith("fLaC")) return "flac";
    if (signature.startsWith("MThd")) return "mid";
    const auto sync = static_cast<unsigned char>(signature[1]);
    if (static_cast<unsigned char>(signature[0]) == 0xff) {
        if ((sync & 0xf6) == 0xf0) return "aac";
        if ((sync & 0xe6) == 0xe2) return "mp3";
    }
    if (signature.startsWith("ID3")) return "mp3";
    return {};
}

DownloadResult downloadExternalAsset(const AssetSearchSettings &s, const ExternalAssetHit &h,
    const QString &base, bool approved, bool test, DownloadTimeouts timeouts)
{
    DownloadResult r;
    if (!s.enableExternalSearch || !providersList.contains(h.provider) || !s.providers.value(h.provider).enabled
        || (!s.allowPaidProviders && (paid(h.provider) || h.tier == "paid"))
        || (!h.tier.isEmpty() && h.tier != (paid(h.provider) ? "paid" : "free"))) {
        r.error = "Provider disabled or tier mismatch";
        return r;
    }
    const QUrl url(h.downloadUrl);
    if (!isSafeDownloadUrl(url, test, &r.error)) return r;
    if (!approved && !s.allowAutoDownload) {
        r.needsApproval = true;
        r.error = "User approval required";
        return r;
    }
    if (containsSecret(s, h.downloadUrl) || containsSecret(s, h.title) || containsSecret(s, h.sourceUrl)
        || containsSecret(s, h.author) || containsSecret(s, h.license)) {
        r.error = "Invalid asset metadata";
        return r;
    }
    const auto parent = canonical(base);
    if (parent.isEmpty() || !QFileInfo(parent).isDir()) {
        r.error = "Save the project before downloading";
        return r;
    }
    QByteArray mime;
    const auto bytes = fetch(url, {}, 200 * 1024 * 1024, test, &r.error,
        timeouts.totalMs, timeouts.inactivityMs, &mime);
    if (bytes.isEmpty()) return r;
    if (!acceptsContentType(mime, h.mediaType)) {
        r.error = "Unexpected asset Content-Type";
        return r;
    }
    const auto ext = verifiedExtension(bytes, h.mediaType, QFileInfo(url.path()).suffix().toLower());
    if (ext.isEmpty()) {
        r.error = "Invalid asset content";
        return r;
    }
    const auto dir = QDir(parent).filePath("_downloaded_assets");
    r.error = "Cannot save asset";
    if (QFileInfo(dir).isSymLink() || QFileInfo(dir).isJunction() || !QDir(parent).mkpath("_downloaded_assets")
        || canonical(dir) != dir) return r;
    const auto name = sanitizeAssetFilename(h.title.left(55) + "_" + QUuid::createUuid().toString(QUuid::Id128), ext);
    QSaveFile file(QDir(dir).filePath(name));
    if (QFileInfo::exists(file.fileName()) || !file.open(QIODevice::WriteOnly)
        || file.write(bytes) != bytes.size() || !file.commit()) return r;
    if (!appendAssetCredit(dir, h, name, &r.creditsJsonPath, &r.creditsTextPath, &r.error)) {
        QFile::remove(file.fileName());
        return r;
    }
    r.savedPath = file.fileName();
    r.ok = true;
    return r;
}
} // namespace asset_search
