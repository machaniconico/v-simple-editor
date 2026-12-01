#pragma once

#include <QByteArray>
#include <QHash>
#include <QImage>
#include <QMutex>
#include <QSize>
#include <list>

class Timeline;

namespace gpupipe {

struct SmartCacheStats {
    int entryCount = 0;
    qint64 usedBytes = 0;
    qint64 maxBytes = 0;
    quint64 hits = 0;
    quint64 misses = 0;
    quint64 evictions = 0;

    double hitRate() const
    {
        const quint64 total = hits + misses;
        return total > 0 ? static_cast<double>(hits) / static_cast<double>(total) : 0.0;
    }
};

// Thread-safe, content-addressed LRU Smart Render Cache for GPU/multi-track real-time playback.
class GpuSmartRenderCache
{
public:
    static GpuSmartRenderCache &instance();

    explicit GpuSmartRenderCache(qint64 maxBytes = 512LL * 1024 * 1024);

    void setMaxBytes(qint64 maxBytes);
    qint64 maxBytes() const;
    void clear();

    // Computes a SHA-256 content key covering active clips, RAW/LUT/FX state, timeUs & output size.
    static QByteArray computeFrameKey(const Timeline *tl, qint64 timeUs, const QSize &outSize);

    bool lookup(const QByteArray &key, QImage *outFrame);
    void insert(const QByteArray &key, qint64 timeUs, const QImage &frame);

    // Invalidates all cached frames whose timeline timestamp falls in [startUs, endUs].
    int invalidateRange(qint64 startUs, qint64 endUs);

    // Renders via TimelineFrameRenderer on miss and caches the result for instant 60fps playback.
    QImage renderOrFetch(Timeline *tl, qint64 timeUs, const QSize &outSize);

    // Pre-renders `frameCount` consecutive frames starting at `startUs` into the smart cache.
    int prefetchFrames(Timeline *tl, qint64 startUs, int frameCount, double fps, const QSize &outSize);

    SmartCacheStats stats() const;

private:
    struct Entry {
        QByteArray key;
        qint64 timeUs = 0;
        qint64 bytes = 0;
        QImage image;
    };

    void evictIfNeededLocked();

    mutable QMutex m_mutex;
    qint64 m_maxBytes = 512LL * 1024 * 1024;
    qint64 m_usedBytes = 0;
    quint64 m_hits = 0;
    quint64 m_misses = 0;
    quint64 m_evictions = 0;
    std::list<Entry> m_lru; // front = most recently used, back = least recently used
    QHash<QByteArray, std::list<Entry>::iterator> m_index;
};

} // namespace gpupipe
