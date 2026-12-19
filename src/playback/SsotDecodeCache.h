#pragma once

#include <QHash>
#include <QImage>
#include <QMutex>
#include <QString>
#include <QtGlobal>

#include <atomic>
#include <cstdint>
#include <list>
#include <memory>
#include <unordered_map>
#include <vector>

namespace playback {

// Wave 38 (A7 SSOT Decode Acceleration):
// Two-layer decode accelerator for tlrender::renderFrameAt / decodeClipSourceFrame:
//   Layer 1 — Decoded-frame LRU cache (byte-budgeted, default 128 MiB) with
//             exact-match and mathematically bit-exact PTS interval matching,
//             keyed by file fingerprint, conversion options, and frame timing.
//   Layer 2 — Persistent FFmpeg decoder session pool (LRU, thread-safe checkout/
//             checkin) that reuses AVFormatContext / AVCodecContext / SwsContext /
//             64-byte-aligned scratch buffer across frames, skips av_seek_frame on
//             sequential forward advances and hold frames, and buffers decoded GOP
//             AVFrames for reverse playback (usePreviousSourceFrame=true).
//
// Bit-exactness guarantee: every frame returned matches the legacy one-shot
// open+seek+decode+sws path byte-for-byte. Set VEDITOR_SSOT_DECODE_CACHE=0 or
// call setEnabled(false) to bypass both layers.
class SsotDecodeCache {
public:
    struct Stats {
        quint64 cacheHits = 0;
        quint64 cacheMisses = 0;
        quint64 sessionOpens = 0;
        quint64 sessionReuses = 0;
        quint64 seeksPerformed = 0;
        quint64 seeksAvoided = 0;
        quint64 cachedBytes = 0;
        int cachedFrames = 0;
        int pooledSessions = 0;
    };

    static constexpr qint64 kDefaultMemoryBudgetBytes = 128LL * 1024LL * 1024LL;
    static constexpr int kDefaultMaxPooledSessions = 12;
    static constexpr double kForwardNoSeekMaxGapSec = 2.0;

    static SsotDecodeCache &instance();

    SsotDecodeCache();
    ~SsotDecodeCache();

    SsotDecodeCache(const SsotDecodeCache &) = delete;
    SsotDecodeCache &operator=(const SsotDecodeCache &) = delete;

    // Decode a clip's native frame at `sourceSec`. Prefer RGBA64 for sources
    // above 8 bits per component when requested. Otherwise return RGBA8888.
    QImage decodeFrame(const QString &filePath,
                       double sourceSec,
                       bool usePreviousSourceFrame = false,
                       double sourceInSec = 0.0,
                       bool strictFlushPts = false,
                       bool preferRgba64 = false);

    // Enable/disable cache + session pool at runtime. When disabled, decodeFrame
    // falls back to the legacy one-shot open/seek/decode/close path.
    void setEnabled(bool enabled);
    bool isEnabled() const;

    // Set decoded-frame LRU cache budget in bytes (0 disables Layer 1 only).
    void setMemoryBudgetBytes(qint64 bytes);
    qint64 memoryBudgetBytes() const;

    // Set maximum number of idle decoder sessions kept in Layer 2 pool.
    void setMaxPooledSessions(int maxSessions);

    // Drop all cached frames and close all idle pooled decoder sessions.
    void clear();

    // Return a snapshot of current cache/pool statistics.
    Stats stats() const;

    // Reset monotonic counters (hits/misses/opens/reuses/seeks).
    void resetStats();

private:
    struct FileFingerprint {
        qint64 size = -1;
        qint64 mtimeMs = -1;
        bool operator==(const FileFingerprint &o) const noexcept {
            return size == o.size && mtimeMs == o.mtimeMs;
        }
        bool operator!=(const FileFingerprint &o) const noexcept {
            return !(*this == o);
        }
    };

    struct FrameEntry {
        QString filePath;
        FileFingerprint fp;
        bool swsMatrix = false;
        bool preferRgba64 = false;
        bool usePreviousSourceFrame = false;
        bool strictFlushPts = false;
        bool exactOnly = false;
        double requestedSourceSec = 0.0;
        double sourceInSec = 0.0;
        // Forward interval: (prevPts + 1e-6 < s && s <= framePts + 1e-6)
        // Reverse interval: (framePts + 1e-9 < s && s <= nextPts + 1e-9 && framePts + 1e-9 >= inSec)
        double prevPts = 0.0;
        double framePts = 0.0;
        double nextPts = 0.0;
        QImage image;
        qint64 bytes = 0;
    };

    using FrameIter = std::list<FrameEntry>::iterator;
    using FrameIndexList = std::list<FrameIter>;

    struct DecoderSession;

    static FileFingerprint probeFingerprint(const QString &filePath);
    static bool envEnabled();

    bool lookupFrameCache(const QString &filePath,
                          const FileFingerprint &fp,
                          bool swsMatrix,
                          double sourceSec,
                          bool usePreviousSourceFrame,
                          double sourceInSec,
                          bool strictFlushPts,
                          QImage &outImage,
                          bool preferRgba64 = false);
    void insertFrameCache(FrameEntry entry);
    void evictFramesToFitLocked(qint64 neededBytes);
    // Removes the frame at indexIt from m_lruFrames and from indexList (which must be
    // m_framesByFile[that frame's filePath]) and subtracts its bytes. Does not drop an
    // emptied hash key. Caller must hold m_cacheMutex. Returns the next index iterator.
    FrameIndexList::iterator eraseFrameLocked(FrameIndexList &indexList,
                                              FrameIndexList::iterator indexIt);

    std::unique_ptr<DecoderSession> checkoutSession(const QString &filePath,
                                                    const FileFingerprint &fp,
                                                    bool &wasReused);
    void checkinSession(std::unique_ptr<DecoderSession> session);

    QImage decodeOneShot(const QString &filePath,
                         double sourceSec,
                         bool usePreviousSourceFrame,
                         double sourceInSec,
                         bool strictFlushPts,
                         bool swsMatrix,
                         bool preferRgba64 = false);

    QImage decodeWithSession(DecoderSession &session,
                             double sourceSec,
                             bool usePreviousSourceFrame,
                             double sourceInSec,
                             bool strictFlushPts,
                             bool swsMatrix,
                             FrameEntry &outCacheEntry,
                             bool &outCanCache,
                             bool preferRgba64 = false);

    std::atomic<bool> m_enabled{true};

    mutable QMutex m_cacheMutex;
    qint64 m_budgetBytes = kDefaultMemoryBudgetBytes;
    qint64 m_currentBytes = 0;
    // LRU order: front = least-recently-used, back = most-recently-used.
    std::list<FrameEntry> m_lruFrames;
    // P1-7: filePath 別インデックス。各リストは m_lruFrames のうち同じ filePath の
    // 要素を指すイテレータを、m_lruFrames と同じ相対順 (front = LRU) で保持する。
    // m_cacheMutex で保護し、挿入・昇格・eviction・clear の全経路で整合させる。
    QHash<QString, FrameIndexList> m_framesByFile;

    mutable QMutex m_poolMutex;
    int m_maxPooledSessions = kDefaultMaxPooledSessions;
    // LRU order: front = least-recently-used, back = most-recently-used.
    std::list<std::unique_ptr<DecoderSession>> m_sessionPool;

    std::atomic<quint64> m_cacheHits{0};
    std::atomic<quint64> m_cacheMisses{0};
    std::atomic<quint64> m_sessionOpens{0};
    std::atomic<quint64> m_sessionReuses{0};
    std::atomic<quint64> m_seeksPerformed{0};
    std::atomic<quint64> m_seeksAvoided{0};
};

} // namespace playback
