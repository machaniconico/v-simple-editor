#include "GpuSmartRenderCache.h"
#include "GpuShaderPipeline.h"
#include "../Timeline.h"
#include "../TimelineFrameRenderer.h"

#include <QCryptographicHash>
#include <QDataStream>
#include <QIODevice>
#include <cmath>

namespace gpupipe {

GpuSmartRenderCache &GpuSmartRenderCache::instance()
{
    static GpuSmartRenderCache s_cache;
    return s_cache;
}

GpuSmartRenderCache::GpuSmartRenderCache(qint64 maxBytes)
    : m_maxBytes(qMax<qint64>(1024 * 1024, maxBytes))
{
}

void GpuSmartRenderCache::setMaxBytes(qint64 maxBytes)
{
    QMutexLocker lock(&m_mutex);
    m_maxBytes = qMax<qint64>(1024 * 1024, maxBytes);
    evictIfNeededLocked();
}

qint64 GpuSmartRenderCache::maxBytes() const
{
    QMutexLocker lock(&m_mutex);
    return m_maxBytes;
}

void GpuSmartRenderCache::clear()
{
    QMutexLocker lock(&m_mutex);
    m_lru.clear();
    m_index.clear();
    m_usedBytes = 0;
    m_hits = 0;
    m_misses = 0;
    m_evictions = 0;
}

QByteArray GpuSmartRenderCache::computeFrameKey(const Timeline *tl, qint64 timeUs, const QSize &outSize)
{
    QByteArray raw;
    QDataStream ds(&raw, QIODevice::WriteOnly);
    ds.setVersion(QDataStream::Qt_6_5);
    ds << timeUs << outSize.width() << outSize.height() << gpuShaderPipeEnabled();

    if (tl) {
        const double tSec = static_cast<double>(timeUs) / 1e6;
        const auto &tracks = tl->videoTracks();
        ds << static_cast<int>(tracks.size());
        for (int ti = 0; ti < tracks.size(); ++ti) {
            const TimelineTrack *trk = tracks.at(ti);
            if (!trk || trk->isMuted())
                continue;
            const auto &clips = trk->clips();
            for (int ci = 0; ci < clips.size(); ++ci) {
                const ClipInfo &c = clips.at(ci);
                if (!c.visible)
                    continue;
                const double cStart = c.inPoint;
                const double cEnd = c.inPoint + c.duration;
                if (tSec < cStart - 1e-4 || tSec > cEnd + 1e-4)
                    continue;
                ds << ti << ci << c.filePath << c.inPoint << c.outPoint << c.duration
                   << c.speed << c.opacity << c.lutFilePath << c.lutIntensity
                   << c.cameraRaw.enabled << c.cameraRaw.exposureEv << c.cameraRaw.colorTempK
                   << c.cameraRaw.tint << c.cameraRaw.contrast << c.cameraRaw.highlightRecovery
                   << c.cameraRaw.shadowLift << c.cameraRaw.saturation
                   << static_cast<int>(c.shapes.size())
                   << static_cast<int>(c.effects.size());
            }
        }
    }
    return QCryptographicHash::hash(raw, QCryptographicHash::Sha256);
}

bool GpuSmartRenderCache::lookup(const QByteArray &key, QImage *outFrame)
{
    QMutexLocker lock(&m_mutex);
    auto it = m_index.find(key);
    if (it == m_index.end()) {
        ++m_misses;
        return false;
    }
    m_lru.splice(m_lru.begin(), m_lru, it.value());
    ++m_hits;
    if (outFrame)
        *outFrame = it.value()->image;
    return true;
}

void GpuSmartRenderCache::insert(const QByteArray &key, qint64 timeUs, const QImage &frame)
{
    if (key.isEmpty() || frame.isNull())
        return;
    const qint64 bytes = frame.sizeInBytes();
    QMutexLocker lock(&m_mutex);
    if (bytes > m_maxBytes)
        return;

    auto existing = m_index.find(key);
    if (existing != m_index.end()) {
        m_usedBytes -= existing.value()->bytes;
        existing.value()->timeUs = timeUs;
        existing.value()->bytes = bytes;
        existing.value()->image = frame;
        m_usedBytes += bytes;
        m_lru.splice(m_lru.begin(), m_lru, existing.value());
    } else {
        m_lru.push_front(Entry{key, timeUs, bytes, frame});
        m_index.insert(key, m_lru.begin());
        m_usedBytes += bytes;
    }
    evictIfNeededLocked();
}

int GpuSmartRenderCache::invalidateRange(qint64 startUs, qint64 endUs)
{
    const qint64 lo = qMin(startUs, endUs);
    const qint64 hi = qMax(startUs, endUs);
    QMutexLocker lock(&m_mutex);
    int removed = 0;
    for (auto it = m_lru.begin(); it != m_lru.end(); ) {
        if (it->timeUs >= lo && it->timeUs <= hi) {
            m_usedBytes -= it->bytes;
            m_index.remove(it->key);
            it = m_lru.erase(it);
            ++removed;
        } else {
            ++it;
        }
    }
    return removed;
}

QImage GpuSmartRenderCache::renderOrFetch(Timeline *tl, qint64 timeUs, const QSize &outSize)
{
    const QByteArray key = computeFrameKey(tl, timeUs, outSize);
    QImage cached;
    if (lookup(key, &cached))
        return cached;

    QImage rendered = tlrender::renderFrameAt(tl, timeUs, outSize);
    if (!rendered.isNull())
        insert(key, timeUs, rendered);
    return rendered;
}

int GpuSmartRenderCache::prefetchFrames(Timeline *tl, qint64 startUs, int frameCount, double fps, const QSize &outSize)
{
    if (!tl || frameCount <= 0 || fps <= 0.0)
        return 0;
    const qint64 stepUs = static_cast<qint64>(std::llround(1e6 / fps));
    int newlyCached = 0;
    for (int i = 0; i < frameCount; ++i) {
        const qint64 tUs = startUs + static_cast<qint64>(i) * stepUs;
        const QByteArray key = computeFrameKey(tl, tUs, outSize);
        if (lookup(key, nullptr))
            continue;
        QImage rendered = tlrender::renderFrameAt(tl, tUs, outSize);
        if (!rendered.isNull()) {
            insert(key, tUs, rendered);
            ++newlyCached;
        }
    }
    return newlyCached;
}

SmartCacheStats GpuSmartRenderCache::stats() const
{
    QMutexLocker lock(&m_mutex);
    SmartCacheStats st;
    st.entryCount = static_cast<int>(m_lru.size());
    st.usedBytes = m_usedBytes;
    st.maxBytes = m_maxBytes;
    st.hits = m_hits;
    st.misses = m_misses;
    st.evictions = m_evictions;
    return st;
}

void GpuSmartRenderCache::evictIfNeededLocked()
{
    while (m_usedBytes > m_maxBytes && !m_lru.empty()) {
        const Entry &back = m_lru.back();
        m_usedBytes -= back.bytes;
        m_index.remove(back.key);
        m_lru.pop_back();
        ++m_evictions;
    }
}

} // namespace gpupipe
