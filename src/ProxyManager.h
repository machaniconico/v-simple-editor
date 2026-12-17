#pragma once

#include "ProxyTranscoder.h"

#include <atomic>

#include <QObject>
#include <QString>
#include <QSize>
#include <QHash>
#include <QStringList>
#include <QThread>

enum class ProxyStatus {
    None,
    Generating,
    Ready,
    Error,
    Stale
};

struct ProxyEntry {
    QString originalPath;
    QString proxyPath;
    QSize originalSize;
    QSize proxySize;
    ProxyStatus status = ProxyStatus::None;
    QString configFingerprint;   // empty for legacy entries (pre-2026-04-25 indices)
    qint64 sourceMtimeMs = 0;    // 0 for legacy
};

// Thread-safety contract:
//   - Static helpers (proxyDir, setProxyStorageDir, normalizePath,
//     ffmpegHasEncoder, ffmpegHasDecoder,
//     probeSourceCodec) protect their own state
//     and are safe to call from any thread.
//   - All non-static methods (generateProxy, getProxyPath, hasProxy,
//     deleteProxy, isEntryStale, …) and the m_* members they touch
//     (m_entries, m_queue, m_activeJobs, …) are MAIN-THREAD ONLY. The
//     in-process transcoder runs on a worker QThread and must marshal
//     all entry updates and signals back through queued invocations.
//     Workers receive immutable snapshots and individual cancellation tokens.
class ProxyManager : public QObject
{
    Q_OBJECT

public:
    static ProxyManager &instance();

    void setConfig(const ProxyConfig &config);
    ProxyConfig config() const { return m_config; }

    void setPlaybackActive(bool active);
    bool isPlaybackActive() const { return m_playbackActive; }
    void setMaxConcurrentJobsForTest(int maxJobs);
    int maxConcurrentJobsForTest() const { return m_maxConcurrentJobsForTest; }
    int effectiveThreadBudget() const;
    int peakConcurrentJobsForTest() const { return m_peakConcurrentJobs; }
    void resetMetricsForTest();
    void cancelJob(const QString &originalPath);

    void generateProxy(const QString &originalFilePath);
    void generateAllProxies(const QStringList &filePaths);

    QString getProxyPath(const QString &originalPath) const;
    QString getProxyPath(const QString &originalPath, bool forceProxy) const;
    bool hasProxy(const QString &originalPath) const;
    bool isGenerating(const QString &originalPath) const;

    bool isProxyMode() const { return m_proxyMode; }
    void setProxyMode(bool enabled);

    void deleteProxy(const QString &originalPath);
    void deleteAllProxies();

    static QString proxyDir();
    // Update the user-configurable proxy storage directory and bump the
    // internal revision so the next proxyDir() call recomputes instead of
    // serving its cached value. All call sites that change
    // QSettings("proxyStorageDir") MUST go through here — a direct
    // setValue() leaves the cache stale.
    static void setProxyStorageDir(const QString &dir);
    qint64 diskUsage() const;

    // Manual encoder override. Kept for settings compatibility. The
    // in-process proxy path ignores disabled GPU choices and lets
    // libavcore's H.264 fallback chain resolve the active encoder. Empty
    // string = Auto. Otherwise one of
    //   "h264_nvenc" / "h264_qsv" / "h264_amf" / "libx264"
    // Persisted via QSettings("VSimpleEditor", "Preferences") under
    // "proxyEncoderOverride".
    QString encoderOverride() const { return m_encoderOverride; }
    void setEncoderOverride(const QString &name);

    // Quality preset (US-2). Persisted via QSettings under
    // "proxyQualityPreset" as int (0/1/2).
    QualityPreset qualityPreset() const { return m_qualityPreset; }
    void setQualityPreset(QualityPreset preset);

    // Legacy-named helper for settings UI compatibility. Probes the linked
    // libavcodec registry through libavcore::Probe; no subprocess is spawned.
    static bool ffmpegHasEncoder(const QString &encoderName);

    // Read the source's first video stream codec name via libavcore::Probe.
    // Returns an empty QString on any probe failure. Thread-safe (static
    // helper, protects its own state). Exposed publicly so the auto-proxy
    // policy (multitrack playback) can classify clips by codec. Synchronous —
    // callers must cache results to avoid repeated probes on the UI thread.
    static QString probeSourceCodec(const QString &path);

    // Read-only access to the entry registry for the management dialog.
    const QHash<QString, ProxyEntry> &entries() const { return m_entries; }

    // True iff entry was generated under a different (encoder, preset, size)
    // tuple OR the source file has been modified since the proxy was made.
    // Entries predating rational frame rates also need regeneration.
    bool isEntryStale(const ProxyEntry &entry) const;

    // Human-readable reason joined by " / " when both apply, or empty if not
    // stale. Used by the management dialog tooltip.
    QString staleReason(const QString &originalPath) const;

signals:
    void proxyGenerated(const QString &originalPath, const QString &proxyPath);
    void progressChanged(int percent);
    void allProxiesReady();

    // Per-clip progress signals consumed by ProxyProgressDialog.
    // proxyStarted: emitted right before in-process transcode begins.
    // proxyProgress: percent is estimated from decoded video timestamps
    //   against the source duration (best-effort; -1 if duration is unknown).
    // proxyFinished: ok=true on success, false on error or user cancel.
    // proxyCancelled: distinct from proxyFinished(ok=false) so the UI can
    //   distinguish user-initiated abort from a real failure.
    void proxyStarted(const QString &clipName);
    void proxyProgress(const QString &clipName, int percent);
    void proxyFinished(const QString &clipName, bool ok);
    void proxyCancelled(const QString &clipName);

public slots:
    // Request cancellation of the in-flight in-process transcode and clear
    // the queue. Safe to call when no generation is active (no-op).
    void cancelGeneration();

private:
    ProxyManager();
    ~ProxyManager();

    QString hashPath(const QString &path) const;
    QString proxyFilePath(const QString &originalPath) const;
    void loadIndex();
    void saveIndex();

    // Canonicalize originalPath so the same source file always lands under
    // the same m_entries key regardless of how the user typed it. On
    // Windows the OS treats `C:\foo.mp4` and `c:/foo.mp4` as the same
    // file but Qt's QString comparison doesn't, which used to leak
    // duplicate entries (and duplicate proxy files) for one source.
    // Returns the canonical absolute path when the file exists; falls
    // back to a clean+lowercased path so even pre-existing-file lookups
    // converge. Empty input returns empty.
    static QString normalizePath(const QString &path);

    // Encoder that the next proxy job would use given the current settings.
    // Mirrors the in-process H.264 fallback chain so isEntryStale can predict
    // the fingerprint without re-running it.
    QString currentEffectiveEncoder() const;
    bool enqueueProxy(const QString &path);
    void processNextInQueue();

    // Legacy-named helper for settings UI compatibility (mirror of
    // ffmpegHasEncoder for the decoder side). Probes the linked libavcodec
    // registry through libavcore::Probe; no subprocess is spawned.
    static bool ffmpegHasDecoder(const QString &decoderName);

    // Append a single line to ~/.veditor/proxies/encoder_log.txt for
    // diagnostic visibility into which encoder was picked and which clips
    // ran through it. Failures are silently ignored — proxy generation
    // never blocks on the diagnostic side-channel.
    static void appendEncoderLog(const QString &line);

    struct PlaybackGate;
    void updatePlaybackGates();
    struct ActiveJob {
        QThread *thread = nullptr;
        std::shared_ptr<std::atomic_bool> cancelToken;
        ProxyTranscodeJob snapshot;
        int decodeThreads = 1;
        qint64 sourceMtimeMs = 0;
        std::shared_ptr<ProxyTranscodeResult> result;
        std::shared_ptr<PlaybackGate> gate;
        bool pendingRequeue = false;
        void cancel() const;
    };
    void restoreEntry(const QString &key, ProxyStatus fallback);
    void finishJob(const QString &key, const std::shared_ptr<std::atomic_bool> &token);
    void launchJob(const QString &key, int decodeThreads);
    QHash<QString, ActiveJob> m_activeJobs;
    bool m_playbackActive = false;
    int m_maxConcurrentJobsForTest = 0;
    int m_peakConcurrentJobs = 0;

    ProxyConfig m_config;
    bool m_proxyMode = true;
    QHash<QString, ProxyEntry> m_entries;   // originalPath -> entry
    // Keep the last committed record visible to saveIndex during regeneration.
    QHash<QString, ProxyEntry> m_previousEntries;
    QStringList m_queue;
    int m_totalQueued = 0;
    int m_completed = 0;

    QString m_encoderOverride;
    QualityPreset m_qualityPreset = QualityPreset::Medium;

    // Stable, human-readable identifier for the (encoder, preset, size) tuple
    // a proxy was generated under. Mismatch against the current effective
    // config means the proxy is stale and should be regenerated.
    static QString computeConfigFingerprint(const ProxyConfig &cfg,
                                            const QString &encoder,
                                            QualityPreset preset);
};
