#pragma once

#include <QString>

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>

enum class QualityPreset {
    High = 0,
    Medium = 1,
    Low = 2
};

struct ProxyConfig {
    int proxyWidth = 640;
    int proxyHeight = 360;
    int quality = 23;          // CRF value
    QString format = "mp4";
    bool enabled = true;
};

struct ProxyTranscodeJob {
    QString originalPath;
    QString proxyPath;
    ProxyConfig config;
    QualityPreset preset = QualityPreset::Medium;
    qint64 durationUs = 0; // Fallback when the video stream has no duration.
    std::function<void(int)> progressCallback; // Invoked on the calling thread.
    std::function<bool()> shouldCancel;
};

struct ProxyTranscodeOptions {
    std::shared_ptr<std::atomic_bool> cancelToken;
    int decodeThreads = 0; // 0 = auto
    bool singlePassAudio = true;
    bool atomicCommit = true;
};

struct ProxyTranscodeResult {
    bool success = false;
    bool cancelled = false;
    QString error;
    QString activeEncoderName;
    int framesEncoded = 0;
    QString sourceCodec;
    std::int64_t videoBitrateBits = 0;
    int audioReopenCount = 0;
    bool audioReencoded = false;
    bool usedAtomicCommit = false;
};

namespace ProxyTranscoder {
ProxyTranscodeResult transcode(const ProxyTranscodeJob &job);
ProxyTranscodeResult transcode(const ProxyTranscodeJob &job, const ProxyTranscodeOptions &options);
// Both files must reside on the same volume. Also used by the proxy index.
bool atomicReplace(const QString &source, const QString &destination);
}

QString inProcessH264FallbackEncoderName();
std::int64_t proxyVideoBitrateBits(const ProxyConfig &config, QualityPreset preset, double fps);
ProxyTranscodeResult runProxyTranscode(const ProxyTranscodeJob &job,
                                       std::atomic_bool &cancelRequested);
