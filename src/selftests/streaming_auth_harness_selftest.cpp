#include "SelftestRegistry.h"
#include "oauth_mock_server.h"
#include "../StreamingAuthHarness.h"

#include <QByteArray>
#include <QString>
#include <QVector>

#include <iostream>

int runStreamingAuthHarnessSelftest()
{
    using namespace streaming::auth;

    int passed = 0;
    int failed = 0;
    auto gate = [&](const char *id, bool ok, const QString &detail) {
        if (ok) {
            ++passed;
            std::cout << "[PASS] " << id << ": " << detail.toStdString() << "\n";
        } else {
            ++failed;
            std::cout << "[FAIL] " << id << ": " << detail.toStdString() << "\n";
        }
    };

    const QString kValidToken = QStringLiteral("tok_live_secret_9876543210");
    const QString kWrongToken = QStringLiteral("tok_wrong_0000000000");
    const QString kValidStreamKey = QStringLiteral("live_123456789_abcdef0123456789");

    // ── G1: Secret redaction hygiene ────────────────────────────────────────
    {
        const QString rEmpty = redactSecret(QString());
        const QString rShort = redactSecret(QStringLiteral("abc123"));
        const QString rLong = redactSecret(kValidToken);
        const bool ok = (rEmpty == QStringLiteral("<empty>"))
            && (rShort == QStringLiteral("******"))
            && rLong.startsWith(QStringLiteral("tok_"))
            && !rLong.contains(QStringLiteral("9876543210"))
            && !rLong.contains(QStringLiteral("secret"));
        gate("G1", ok, QStringLiteral("redaction: empty=%1 short=%2 long=%3").arg(rEmpty, rShort, rLong));
    }

    // ── G2: Environment resolution & fail-closed missing credentials ────────
    {
        PlatformAuthConfig missingYt;
        missingYt.platform = Platform::YouTube;
        const AuthProbeResult resMissingYt = verifyPlatformAuth(missingYt, 1000);

        PlatformAuthConfig missingIg;
        missingIg.platform = Platform::Instagram;
        missingIg.accessToken = kValidToken;
        // Missing accountId must fail closed.
        const AuthProbeResult resMissingIg = verifyPlatformAuth(missingIg, 1000);

        const auto envConfigs = resolveAllFromEnvironment();
        const bool ok = (!resMissingYt.ok)
            && (!resMissingIg.ok)
            && (envConfigs.size() == 5)
            && (defaultApiBaseUrl(Platform::YouTube).startsWith(QStringLiteral("https://")))
            && (defaultApiBaseUrl(Platform::Vimeo).startsWith(QStringLiteral("https://")))
            && (defaultApiBaseUrl(Platform::Twitch).startsWith(QStringLiteral("https://")))
            && (defaultApiBaseUrl(Platform::X).startsWith(QStringLiteral("https://")))
            && (defaultApiBaseUrl(Platform::Instagram).startsWith(QStringLiteral("https://")));
        gate("G2", ok,
             QStringLiteral("env resolve=5, missingYtOk=%1, missingIgOk=%2")
                 .arg(resMissingYt.ok).arg(resMissingIg.ok));
    }

    selftests::OAuthMockServer server;
    if (!server.start(0)) {
        gate("SETUP", false, QStringLiteral("failed to start localhost OAuthMockServer"));
        return 1;
    }
    server.setExpectedAuthToken(kValidToken);
    const QString base = server.baseUrl();

    // ── G3: YouTube real HTTP Bearer preflight (200 valid, 401 invalid) ─────
    {
        PlatformAuthConfig good{Platform::YouTube, kValidToken, {}, {}, {}, {}, base, false};
        PlatformAuthConfig bad{Platform::YouTube, kWrongToken, {}, {}, {}, {}, base, false};
        const AuthProbeResult rGood = verifyPlatformAuth(good, 3000);
        const AuthProbeResult rBad = verifyPlatformAuth(bad, 3000);
        const bool ok = rGood.ok && rGood.httpStatus == 200
            && !rBad.ok && rBad.httpStatus == 401
            && !rGood.detail.contains(kValidToken)
            && !rBad.detail.contains(kWrongToken);
        gate("G3", ok,
             QStringLiteral("YouTube: good=%1(http=%2) bad=%3(http=%4)")
                 .arg(rGood.ok).arg(rGood.httpStatus).arg(rBad.ok).arg(rBad.httpStatus));
    }

    // ── G4: Vimeo real HTTP Bearer preflight (200 valid, 401 invalid) ───────
    {
        PlatformAuthConfig good{Platform::Vimeo, kValidToken, {}, {}, {}, {}, base, false};
        PlatformAuthConfig bad{Platform::Vimeo, kWrongToken, {}, {}, {}, {}, base, false};
        const AuthProbeResult rGood = verifyPlatformAuth(good, 3000);
        const AuthProbeResult rBad = verifyPlatformAuth(bad, 3000);
        const bool ok = rGood.ok && rGood.httpStatus == 200
            && !rBad.ok && rBad.httpStatus == 401;
        gate("G4", ok,
             QStringLiteral("Vimeo: good=%1(http=%2) bad=%3(http=%4)")
                 .arg(rGood.ok).arg(rGood.httpStatus).arg(rBad.ok).arg(rBad.httpStatus));
    }

    // ── G5: Twitch stream-key validation + injection reject + OAuth /validate ─
    {
        PlatformAuthConfig good{Platform::Twitch, kValidToken, {}, {}, kValidStreamKey, {}, base, false};
        PlatformAuthConfig badTok{Platform::Twitch, kWrongToken, {}, {}, kValidStreamKey, {}, base, false};
        PlatformAuthConfig badKey{Platform::Twitch, kValidToken, {}, {}, QStringLiteral("live_bad;rm -rf /"), {}, base, false};
        const AuthProbeResult rGood = verifyPlatformAuth(good, 3000);
        const AuthProbeResult rBadTok = verifyPlatformAuth(badTok, 3000);
        const AuthProbeResult rBadKey = verifyPlatformAuth(badKey, 3000);
        const bool ok = rGood.ok && rGood.httpStatus == 200
            && !rBadTok.ok && rBadTok.httpStatus == 401
            && !rBadKey.ok
            && !rGood.detail.contains(kValidStreamKey)
            && !rGood.detail.contains(kValidToken);
        gate("G5", ok,
             QStringLiteral("Twitch: good=%1(http=%2) badTok=%3(http=%4) badKeyRejected=%5")
                 .arg(rGood.ok).arg(rGood.httpStatus)
                 .arg(rBadTok.ok).arg(rBadTok.httpStatus)
                 .arg(!rBadKey.ok));
    }

    // ── G6: X real HTTP Bearer preflight (200 valid, 401 invalid) ───────────
    {
        PlatformAuthConfig good{Platform::X, kValidToken, {}, {}, {}, {}, base, false};
        PlatformAuthConfig bad{Platform::X, kWrongToken, {}, {}, {}, {}, base, false};
        const AuthProbeResult rGood = verifyPlatformAuth(good, 3000);
        const AuthProbeResult rBad = verifyPlatformAuth(bad, 3000);
        const bool ok = rGood.ok && rGood.httpStatus == 200
            && !rBad.ok && rBad.httpStatus == 401;
        gate("G6", ok,
             QStringLiteral("X: good=%1(http=%2) bad=%3(http=%4)")
                 .arg(rGood.ok).arg(rGood.httpStatus).arg(rBad.ok).arg(rBad.httpStatus));
    }

    // ── G7: Instagram Graph API access_token preflight (200 valid, 401 invalid) ─
    {
        PlatformAuthConfig good{Platform::Instagram, kValidToken, {}, {}, {}, QStringLiteral("17841400000000000"), base, false};
        PlatformAuthConfig bad{Platform::Instagram, kWrongToken, {}, {}, {}, QStringLiteral("17841400000000000"), base, false};
        const AuthProbeResult rGood = verifyPlatformAuth(good, 3000);
        const AuthProbeResult rBad = verifyPlatformAuth(bad, 3000);
        const bool ok = rGood.ok && rGood.httpStatus == 200
            && !rBad.ok && rBad.httpStatus == 401;
        gate("G7", ok,
             QStringLiteral("Instagram: good=%1(http=%2) bad=%3(http=%4)")
                 .arg(rGood.ok).arg(rGood.httpStatus).arg(rBad.ok).arg(rBad.httpStatus));
    }

    // ── G8: All-5-platform batch harness + zero plaintext secret leakage ────
    {
        const QVector<PlatformAuthConfig> all = {
            {Platform::YouTube,   kValidToken, {}, {}, {}, {}, base, false},
            {Platform::Vimeo,     kValidToken, {}, {}, {}, {}, base, false},
            {Platform::Twitch,    kValidToken, {}, {}, kValidStreamKey, {}, base, false},
            {Platform::X,         kValidToken, {}, {}, {}, {}, base, false},
            {Platform::Instagram, kValidToken, {}, {}, {}, QStringLiteral("17841400000000000"), base, false},
        };
        const QVector<AuthProbeResult> results = verifyAllPlatforms(all, 3000);
        int okCount = 0;
        bool leaked = false;
        for (const auto &r : results) {
            if (r.ok && r.httpStatus == 200)
                ++okCount;
            if (r.detail.contains(kValidToken) || r.detail.contains(kValidStreamKey))
                leaked = true;
        }
        const bool ok = (results.size() == 5)
            && (okCount == 5)
            && !leaked
            && (server.authProbeCount() >= 15)
            && (server.authRejectedCount() == 5);
        gate("G8", ok,
             QStringLiteral("all-5 batch: %1/5 PASS, leaked=%2, serverProbes=%3, rejected401=%4")
                 .arg(okCount).arg(leaked)
                 .arg(server.authProbeCount()).arg(server.authRejectedCount()));
    }

    server.stop();
    std::cout << "streaming-auth-harness summary: " << passed << " PASS, " << failed << " FAIL, 0 SKIP\n";
    return failed == 0 ? 0 : 1;
}
