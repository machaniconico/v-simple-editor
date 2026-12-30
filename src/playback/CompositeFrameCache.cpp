#include "CompositeFrameCache.h"

#include <QMutexLocker>
#include <iterator>
#include <utility>

namespace playback {

static constexpr qint64 kDefaultBudgetBytes = 256LL * 1024 * 1024; // 256 MiB

CompositeFrameCache::CompositeFrameCache()
    : m_budgetBytes(kDefaultBudgetBytes)
    , m_hits(0)
    , m_misses(0)
    , m_currentBytes(0)
{
}

void CompositeFrameCache::setMemoryBudgetBytes(qint64 bytes)
{
    QMutexLocker locker(&m_mutex);
    m_budgetBytes = bytes < 0 ? 0 : bytes;
    if (m_budgetBytes == 0) {
        // Budget disabled — discard everything.
        m_lruOrder.clear();
        m_cache.clear();
        m_currentBytes = 0;
    } else {
        evictToFit(0);
    }
}

bool CompositeFrameCache::tryGet(const CompositeFrameKey& key, QImage& outImage)
{
    return tryGet(key, outImage, nullptr);
}

bool CompositeFrameCache::tryGet(const CompositeFrameKey& key, QImage& outImage,
                                 bool *v1StabBaked)
{
    QMutexLocker locker(&m_mutex);

    auto it = m_cache.find(key);
    if (it == m_cache.end()) {
        ++m_misses;
        return false;
    }

    // Promote to most-recently-used (move to back of lruOrder).
    m_lruOrder.splice(m_lruOrder.end(), m_lruOrder, it.value().lruIt);

    outImage = it.value().image;
    if (v1StabBaked)
        *v1StabBaked = it.value().v1StabBaked;
    ++m_hits;
    return true;
}

void CompositeFrameCache::put(const CompositeFrameKey& key, const QImage& image)
{
    put(key, image, false);
}

void CompositeFrameCache::put(const CompositeFrameKey& key, const QImage& image,
                              bool v1StabBaked)
{
    put(key, image, v1StabBaked, nullptr);
}

void CompositeFrameCache::put(const CompositeFrameKey& key, const QImage& image,
                              bool v1StabBaked, QImage *recycledOut)
{
    if (recycledOut)
        *recycledOut = QImage();
    QMutexLocker locker(&m_mutex);

    if (m_budgetBytes == 0 || image.isNull()) {
        return; // caching disabled
    }

    const qint64 frameBytes = static_cast<qint64>(image.sizeInBytes());
    if (frameBytes <= 0) {
        return;
    }
    if (frameBytes > m_budgetBytes) {
        // Single frame exceeds the entire budget — silently drop.
        return;
    }

    // If already cached, remove old entry first to re-insert as most-recent.
    auto existing = m_cache.find(key);
    if (existing != m_cache.end()) {
        const qint64 oldBytes = static_cast<qint64>(existing.value().image.sizeInBytes());
        m_lruOrder.erase(existing.value().lruIt);
        m_cache.erase(existing);
        m_currentBytes -= oldBytes;
    }

    // Evict LRU entries until there is room.
    evictToFit(frameBytes, &image, recycledOut);
    if (m_currentBytes > m_budgetBytes - frameBytes) {
        return;
    }

    m_lruOrder.push_back(key);
    m_cache.insert(key, Entry{image, v1StabBaked, std::prev(m_lruOrder.end())});
    m_currentBytes += frameBytes;
}

void CompositeFrameCache::invalidateRevision(quint64 currentRevision)
{
    QMutexLocker locker(&m_mutex);

    // Remove keys that belong to a different revision (single pass, LRU order).
    for (auto lit = m_lruOrder.begin(); lit != m_lruOrder.end(); ) {
        if (lit->timelineRevision != currentRevision) {
            auto cit = m_cache.find(*lit);
            if (cit != m_cache.end()) {
                m_currentBytes -= static_cast<qint64>(cit.value().image.sizeInBytes());
                m_cache.erase(cit);
            }
            lit = m_lruOrder.erase(lit);
        } else {
            ++lit;
        }
    }
    if (m_currentBytes < 0) {
        m_currentBytes = 0; // guard against underflow
    }
}

void CompositeFrameCache::clear()
{
    QMutexLocker locker(&m_mutex);
    m_lruOrder.clear();
    m_cache.clear();
    m_currentBytes = 0;
}

CompositeFrameCache::Stats CompositeFrameCache::stats() const
{
    QMutexLocker locker(&m_mutex);
    return Stats{
        m_hits,
        m_misses,
        m_currentBytes,
        static_cast<int>(m_cache.size())
    };
}

// ---------------------------------------------------------------------------
// Private helpers (caller must hold m_mutex)
// ---------------------------------------------------------------------------

void CompositeFrameCache::evictToFit(qint64 neededBytes, const QImage *incoming,
                                     QImage *recycledOut)
{
    // Evict from the front (LRU) until budget accommodates neededBytes.
    const qint64 safeNeeded = qMax<qint64>(0, neededBytes);
    const qint64 targetBytes = (safeNeeded >= m_budgetBytes)
        ? 0
        : (m_budgetBytes - safeNeeded);
    while (!m_lruOrder.empty()
           && m_currentBytes > targetBytes)
    {
        auto cit = m_cache.find(m_lruOrder.front());
        if (cit != m_cache.end()) {
            QImage &victim = cit.value().image;
            m_currentBytes -= static_cast<qint64>(victim.sizeInBytes());
            if (recycledOut && incoming && victim.size() == incoming->size()
                && victim.format() == incoming->format() && victim.isDetached()) {
                *recycledOut = std::move(victim);
                recycledOut = nullptr; // Only the first eligible LRU victim.
            }
            m_cache.erase(cit);
        }
        m_lruOrder.pop_front();
    }
    if (m_currentBytes < 0) {
        m_currentBytes = 0;
    }
}

} // namespace playback
