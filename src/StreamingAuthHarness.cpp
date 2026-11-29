#include "StreamingAuthHarness.h"
#include "TwitchStreamConfig.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QTimer>
#include <QUrl>
#include <QUrlQuery>

namespace streaming::auth {

namespace {

bool envFlagEnabled(const char *name)
{
    const QByteArray raw = qgetenv(name).trimmed().toLower();
    return raw == "1" || raw == "true" || raw == "yes" || raw == "on";
}

QString envString(const char *name)
{
    return QString::fromUtf8(qgetenv(name)).trimmed();
}

QString stripTrailingSlash(QString url)
{
    while (url.endsWith(QLatin1Char('/')))
        url.chop(1);
    return url;
}

struct HttpProbeOutcome {
    bool networkError = false;
    bool timedOut = false;
    int httpStatus = 0;
    QByteArray body;
    QString errorString;
};

HttpProbeOutcome performGetProbe(const QUrl &url,
                                 const QByteArray &authHeaderValue,
                                 int timeoutMs)
{
    HttpProbeOutcome out;
    QNetworkAccessManager nam;
    QNetworkRequest req(url);
    req.setRawHeader("Accept", "application/json");
    req.setRawHeader("User-Agent", "v-simple-editor-auth-harness/1.0");
    if (!authHeaderValue.isEmpty())
        req.setRawHeader("Authorization", authHeaderValue);

    QNetworkReply *reply = nam.get(req);
    QEventLoop loop;
    QTimer timer;
    timer.setSingleShot(true);
    QObject::connect(&timer, &QTimer::timeout, &loop, [&]() {
        out.timedOut = true;
        if (reply && reply->isRunning())
            reply->abort();
        loop.quit();
    });
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    timer.start(qMax(100, timeoutMs));
    loop.exec();

    if (reply) {
        const QVariant statusVar = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute);
        if (statusVar.isValid())
            out.httpStatus = statusVar.toInt();
        out.body = reply->readAll();
        if (reply->error() != QNetworkReply::NoError && out.httpStatus == 0) {
            out.networkError = true;
            out.errorString = reply->errorString();
        }
        reply->deleteLater();
    }
    return out;
}

} // namespace

QString platformName(Platform p)
{
    switch (p) {
    case Platform::YouTube:   return QStringLiteral("youtube");
    case Platform::Vimeo:     return QStringLiteral("vimeo");
    case Platform::Twitch:    return QStringLiteral("twitch");
    case Platform::X:         return QStringLiteral("x");
    case Platform::Instagram: return QStringLiteral("instagram");
    }
    return QStringLiteral("unknown");
}

QString defaultApiBaseUrl(Platform p)
{
    switch (p) {
    case Platform::YouTube:   return QStringLiteral("https://www.googleapis.com");
    case Platform::Vimeo:     return QStringLiteral("https://api.vimeo.com");
    case Platform::Twitch:    return QStringLiteral("https://id.twitch.tv");
    case Platform::X:         return QStringLiteral("https://api.twitter.com");
    case Platform::Instagram: return QStringLiteral("https://graph.facebook.com");
    }
    return QString();
}

QString redactSecret(const QString &secret)
{
    if (secret.isEmpty())
        return QStringLiteral("<empty>");
    if (secret.size() <= 6)
        return QStringLiteral("******");
    return secret.left(4) + QStringLiteral("...[redacted]");
}

bool isValidTwitchStreamKey(const QString &streamKey)
{
    if (streamKey.size() < 8 || streamKey.size() > 256)
        return false;
    for (const QChar ch : streamKey) {
        const ushort code = ch.unicode();
        if (code <= 0x20 || code >= 0x7F)
            return false;
        if (ch == QLatin1Char('\'') || ch == QLatin1Char('"')
            || ch == QLatin1Char(';') || ch == QLatin1Char('&')
            || ch == QLatin1Char('|') || ch == QLatin1Char('`')
            || ch == QLatin1Char('$') || ch == QLatin1Char('\\')) {
            return false;
        }
    }
    return true;
}

PlatformAuthConfig resolveFromEnvironment(Platform p)
{
    PlatformAuthConfig cfg;
    cfg.platform = p;
    const bool live = envFlagEnabled("VEDITOR_STREAMING_LIVE_AUTH");
    switch (p) {
    case Platform::YouTube:
        cfg.accessToken = envString("VEDITOR_YT_ACCESS_TOKEN");
        cfg.refreshToken = envString("VEDITOR_YT_REFRESH_TOKEN");
        cfg.clientId = envString("VEDITOR_YT_CLIENT_ID");
        cfg.apiBaseUrl = envString("VEDITOR_YT_API_BASE");
        cfg.liveMode = live && !cfg.accessToken.isEmpty();
        break;
    case Platform::Vimeo:
        cfg.accessToken = envString("VEDITOR_VIMEO_ACCESS_TOKEN");
        cfg.clientId = envString("VEDITOR_VIMEO_CLIENT_ID");
        cfg.apiBaseUrl = envString("VEDITOR_VIMEO_API_BASE");
        cfg.liveMode = live && !cfg.accessToken.isEmpty();
        break;
    case Platform::Twitch:
        cfg.streamKey = envString("VEDITOR_TWITCH_STREAM_KEY");
        cfg.accessToken = envString("VEDITOR_TWITCH_ACCESS_TOKEN");
        cfg.clientId = envString("VEDITOR_TWITCH_CLIENT_ID");
        cfg.apiBaseUrl = envString("VEDITOR_TWITCH_API_BASE");
        cfg.liveMode = live && (!cfg.streamKey.isEmpty() || !cfg.accessToken.isEmpty());
        break;
    case Platform::X:
        cfg.accessToken = envString("VEDITOR_X_BEARER_TOKEN");
        cfg.apiBaseUrl = envString("VEDITOR_X_API_BASE");
        cfg.liveMode = live && !cfg.accessToken.isEmpty();
        break;
    case Platform::Instagram:
        cfg.accessToken = envString("VEDITOR_IG_ACCESS_TOKEN");
        cfg.accountId = envString("VEDITOR_IG_USER_ID");
        cfg.apiBaseUrl = envString("VEDITOR_IG_API_BASE");
        cfg.liveMode = live && !cfg.accessToken.isEmpty() && !cfg.accountId.isEmpty();
        break;
    }
    return cfg;
}

QVector<PlatformAuthConfig> resolveAllFromEnvironment()
{
    return {
        resolveFromEnvironment(Platform::YouTube),
        resolveFromEnvironment(Platform::Vimeo),
        resolveFromEnvironment(Platform::Twitch),
        resolveFromEnvironment(Platform::X),
        resolveFromEnvironment(Platform::Instagram),
    };
}

AuthProbeResult verifyPlatformAuth(const PlatformAuthConfig &cfg, int timeoutMs)
{
    QElapsedTimer timer;
    timer.start();

    AuthProbeResult res;
    res.platform = cfg.platform;
    const QString base = stripTrailingSlash(
        cfg.apiBaseUrl.isEmpty() ? defaultApiBaseUrl(cfg.platform) : cfg.apiBaseUrl);
    const bool isLocalMock = base.startsWith(QStringLiteral("http://127.0.0.1"))
        || base.startsWith(QStringLiteral("http://localhost"));
    res.mode = isLocalMock
        ? QStringLiteral("mock")
        : (cfg.liveMode ? QStringLiteral("live") : QStringLiteral("dry-run"));

    if (cfg.platform == Platform::Twitch) {
        if (!isValidTwitchStreamKey(cfg.streamKey)) {
            res.ok = false;
            res.detail = QStringLiteral("twitch: invalid or missing stream key (%1)")
                             .arg(redactSecret(cfg.streamKey));
            res.elapsedMs = timer.elapsed();
            return res;
        }
        twitch::stream::StreamConfig sc;
        sc.streamKey = cfg.streamKey;
        const QStringList cmd = twitch::stream::buildFfmpegCommand(sc, QStringLiteral("input.mp4"));
        const bool cmdOk = !cmd.isEmpty()
            && cmd.last().startsWith(QStringLiteral("rtmp://"))
            && cmd.last().endsWith(cfg.streamKey);
        if (!cmdOk) {
            res.ok = false;
            res.detail = QStringLiteral("twitch: failed to build valid RTMP ingest command");
            res.elapsedMs = timer.elapsed();
            return res;
        }
        if (cfg.accessToken.isEmpty()) {
            // Stream-key-only validation (no OAuth token supplied).
            res.ok = true;
            res.liveVerified = false;
            res.detail = QStringLiteral("twitch: stream key valid (%1), RTMP command verified (no OAuth token)")
                             .arg(redactSecret(cfg.streamKey));
            res.elapsedMs = timer.elapsed();
            return res;
        }
        const QUrl url(base + QStringLiteral("/oauth2/validate"));
        const HttpProbeOutcome http = performGetProbe(
            url, QByteArray("OAuth ") + cfg.accessToken.toUtf8(), timeoutMs);
        res.httpStatus = http.httpStatus;
        res.elapsedMs = timer.elapsed();
        if (http.timedOut || http.networkError || http.httpStatus != 200) {
            res.ok = false;
            res.detail = QStringLiteral("twitch: OAuth validate failed (http=%1, key=%2, token=%3)")
                             .arg(http.httpStatus)
                             .arg(redactSecret(cfg.streamKey))
                             .arg(redactSecret(cfg.accessToken));
            return res;
        }
        const QJsonDocument doc = QJsonDocument::fromJson(http.body);
        res.ok = doc.isObject();
        res.liveVerified = res.ok && !isLocalMock;
        res.detail = QStringLiteral("twitch: OAuth validated http=200 (key=%1, token=%2)")
                         .arg(redactSecret(cfg.streamKey))
                         .arg(redactSecret(cfg.accessToken));
        return res;
    }

    // Token-based REST platforms: YouTube, Vimeo, X, Instagram
    if (cfg.accessToken.isEmpty()) {
        res.ok = false;
        res.detail = QStringLiteral("%1: missing access token")
                         .arg(platformName(cfg.platform));
        res.elapsedMs = timer.elapsed();
        return res;
    }

    QUrl url;
    QByteArray authHeader;
    switch (cfg.platform) {
    case Platform::YouTube: {
        url = QUrl(base + QStringLiteral("/youtube/v3/channels?part=id&mine=true"));
        authHeader = QByteArray("Bearer ") + cfg.accessToken.toUtf8();
        break;
    }
    case Platform::Vimeo: {
        url = QUrl(base + QStringLiteral("/me"));
        authHeader = QByteArray("Bearer ") + cfg.accessToken.toUtf8();
        break;
    }
    case Platform::X: {
        url = QUrl(base + QStringLiteral("/2/users/me"));
        authHeader = QByteArray("Bearer ") + cfg.accessToken.toUtf8();
        break;
    }
    case Platform::Instagram: {
        if (cfg.accountId.isEmpty()) {
            res.ok = false;
            res.detail = QStringLiteral("instagram: missing igUserId (accountId)");
            res.elapsedMs = timer.elapsed();
            return res;
        }
        url = QUrl(base + QStringLiteral("/v19.0/") + cfg.accountId);
        QUrlQuery q;
        q.addQueryItem(QStringLiteral("fields"), QStringLiteral("id,username"));
        q.addQueryItem(QStringLiteral("access_token"), cfg.accessToken);
        url.setQuery(q);
        break;
    }
    case Platform::Twitch:
        break;
    }

    const HttpProbeOutcome http = performGetProbe(url, authHeader, timeoutMs);
    res.httpStatus = http.httpStatus;
    res.elapsedMs = timer.elapsed();
    if (http.timedOut || http.networkError || http.httpStatus != 200) {
        res.ok = false;
        res.detail = QStringLiteral("%1: auth probe failed (http=%2, timedOut=%3, token=%4)")
                         .arg(platformName(cfg.platform))
                         .arg(http.httpStatus)
                         .arg(http.timedOut ? 1 : 0)
                         .arg(redactSecret(cfg.accessToken));
        return res;
    }

    const QJsonDocument doc = QJsonDocument::fromJson(http.body);
    res.ok = doc.isObject();
    res.liveVerified = res.ok && !isLocalMock;
    res.detail = QStringLiteral("%1: auth probe ok http=200 (mode=%2, token=%3)")
                     .arg(platformName(cfg.platform))
                     .arg(res.mode)
                     .arg(redactSecret(cfg.accessToken));
    return res;
}

QVector<AuthProbeResult> verifyAllPlatforms(const QVector<PlatformAuthConfig> &configs,
                                            int timeoutMs)
{
    QVector<AuthProbeResult> results;
    results.reserve(configs.size());
    for (const auto &cfg : configs) {
        results.append(verifyPlatformAuth(cfg, timeoutMs));
    }
    return results;
}

} // namespace streaming::auth
