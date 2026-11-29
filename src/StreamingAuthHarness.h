#pragma once

#include <QString>
#include <QVector>
#include <QtGlobal>

namespace streaming::auth {

enum class Platform {
    YouTube,
    Vimeo,
    Twitch,
    X,
    Instagram
};

struct PlatformAuthConfig {
    Platform platform = Platform::YouTube;
    QString accessToken;    // Bearer / OAuth / Graph API token
    QString refreshToken;   // Optional OAuth refresh token
    QString clientId;       // Optional OAuth client id
    QString streamKey;      // Twitch RTMP stream key
    QString accountId;      // Instagram igUserId etc.
    QString apiBaseUrl;     // Empty -> official production endpoint; override for mock/proxy
    bool liveMode = false;  // True when VEDITOR_STREAMING_LIVE_AUTH=1 and credentials present
};

struct AuthProbeResult {
    Platform platform = Platform::YouTube;
    bool ok = false;
    bool liveVerified = false;
    int httpStatus = 0;
    QString mode;           // "live" | "mock" | "dry-run"
    QString detail;         // Always secret-redacted
    qint64 elapsedMs = 0;
};

// Human-readable platform identifier ("youtube", "vimeo", "twitch", "x", "instagram").
QString platformName(Platform p);

// Default official API base URL for non-destructive read-only auth preflight.
QString defaultApiBaseUrl(Platform p);

// Redact any secret token / stream key so plaintext credentials can never leak to logs.
QString redactSecret(const QString &secret);

// Validate Twitch RTMP stream key syntax (non-empty, printable ASCII, no whitespace/shell chars).
bool isValidTwitchStreamKey(const QString &streamKey);

// Resolve credentials and liveMode from environment variables for a platform.
PlatformAuthConfig resolveFromEnvironment(Platform p);

// Resolve all five platforms (YouTube, Vimeo, Twitch, X, Instagram) from environment.
QVector<PlatformAuthConfig> resolveAllFromEnvironment();

// Execute a non-destructive read-only authentication preflight probe for one platform.
// - YouTube:   GET <base>/youtube/v3/channels?part=id&mine=true  (Authorization: Bearer <token>)
// - Vimeo:     GET <base>/me                                     (Authorization: Bearer <token>)
// - Twitch:    validates streamKey + ffmpeg command, plus GET <base>/oauth2/validate
//              (Authorization: OAuth <token>) when accessToken is provided
// - X:         GET <base>/2/users/me                             (Authorization: Bearer <token>)
// - Instagram: GET <base>/v19.0/<accountId>?fields=id,username&access_token=<token>
AuthProbeResult verifyPlatformAuth(const PlatformAuthConfig &cfg, int timeoutMs = 8000);

// Execute verifyPlatformAuth across all provided platform configs.
QVector<AuthProbeResult> verifyAllPlatforms(const QVector<PlatformAuthConfig> &configs,
                                            int timeoutMs = 8000);

} // namespace streaming::auth
