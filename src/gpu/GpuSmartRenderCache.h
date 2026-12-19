#pragma once

#include <QByteArray>
#include <QHash>
#include <QImage>
#include <QMutex>
#include <QSize>
#include <functional>
#include <list>
#include <memory>

class Timeline;
struct ClipInfo;

namespace gpupipe {

// 実行中の GpuSmartRenderCache::renderOrFetchWithFn の renderFn (同じスレッド) が描いている
// フレームを「保存しない」と印を付ける。GPU が一時的に失敗して CPU に落ちた絵のように、
// キーと違う経路で描いた結果を LRU に残さないために使う。renderFn の外で呼んでも害はない。
void markCurrentFrameRenderUncacheable();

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

namespace detail {

// バイト予算つき O(1) LRU の本体 (GpuSmartRenderCache / ClipStageCache 共通)。
// スレッド安全ではない: 呼び出し側が自分の mutex で保護する。
// usedBytes <= maxBytes を常に守る (予算より大きい 1 枚は入れない、maxBytes <= 0 なら何も入れない)。
class ImageLru
{
public:
    explicit ImageLru(qint64 maxBytes) : m_maxBytes(qMax<qint64>(0, maxBytes)) {}

    void setMaxBytes(qint64 maxBytes);
    qint64 maxBytes() const { return m_maxBytes; }
    // エントリと統計 (hits / misses / evictions) を両方リセットする。
    void clear();
    // ヒットは常に数える。ミスは countMiss のときだけ数える。
    bool lookup(const QByteArray &key, QImage *outFrame, bool countMiss = true);
    // 実際に保存したときだけ true (空キー / null / 予算超過は保存しない)。
    bool insert(const QByteArray &key, qint64 timeUs, const QImage &frame);
    int invalidateRange(qint64 startUs, qint64 endUs);
    void countHit() { ++m_hits; }
    void countMiss() { ++m_misses; }
    SmartCacheStats stats() const;

private:
    struct Entry {
        QByteArray key;
        qint64 timeUs = 0;
        qint64 bytes = 0;
        QImage image;
    };

    void evictToFit(qint64 incomingBytes);

    qint64 m_maxBytes = 0;
    qint64 m_usedBytes = 0;
    quint64 m_hits = 0;
    quint64 m_misses = 0;
    quint64 m_evictions = 0;
    std::list<Entry> m_lru; // front = most recently used, back = least recently used
    QHash<QByteArray, std::list<Entry>::iterator> m_index;
};

} // namespace detail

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
    // 値だけから決まる (同じ状態なら同じキー)。ソース / LUT は path + size + mtime(ms) で指紋を取る。
    // 内容から決められないフレーム (Noise エフェクト、expression、外部ジェネレータ、OFX など
    // 毎回結果が変わりうる / 外部状態に依存するもの) では空の QByteArray を返す。
    // 空キーはキャッシュしない印で、insert / renderOrFetchWithFn は空キーを保存しない。
    static QByteArray computeFrameKey(const Timeline *tl, qint64 timeUs, const QSize &outSize);

    // 物理 RAM の約 1/6 を [128 MiB, 2 GiB] に丸めた、フレーム + クリップ段キャッシュの統合予算。
    static qint64 recommendedUnifiedBudgetBytes();

    bool lookup(const QByteArray &key, QImage *outFrame);
    void insert(const QByteArray &key, qint64 timeUs, const QImage &frame);

    // Invalidates all cached frames whose timeline timestamp falls in [startUs, endUs].
    int invalidateRange(qint64 startUs, qint64 endUs);

    // Renders via TimelineFrameRenderer on miss and caches the result for instant 60fps playback.
    QImage renderOrFetch(Timeline *tl, qint64 timeUs, const QSize &outSize);

    // キーで引き、ミスなら renderFn で描画して保存する。同じキーで同時にミスした複数スレッドの
    // うち renderFn を呼ぶのは 1 つだけで、残りは完了を待って同じ QImage を受け取る。
    // renderFn が例外で抜けた場合も待機側は解放され、そのうち 1 つが描画を引き継ぐ。
    // 空キーはキャッシュせず、毎回 renderFn を呼ぶ。clear() / invalidateRange() の後に来た
    // 呼び出しは、それ以前から描画中の結果には合流せず描画し直す。renderFn の中から同じキーを
    // 同じスレッドで要求した場合は待たずに renderFn を直接呼ぶ (結果は保存しない)。
    // renderFn の中で markCurrentFrameRenderUncacheable() が呼ばれたら、結果は返すが保存しない。
    QImage renderOrFetchWithFn(const QByteArray &key, qint64 timeUs,
                               const std::function<QImage()> &renderFn);

    // Pre-renders `frameCount` consecutive frames starting at `startUs` into the smart cache.
    int prefetchFrames(Timeline *tl, qint64 startUs, int frameCount, double fps, const QSize &outSize);

    SmartCacheStats stats() const;

private:
    struct InFlight;

    // renderOrFetchWithFn の本体。*inserted には LRU に実際に保存したかを返す。
    QImage renderOrFetchImpl(const QByteArray &key, qint64 timeUs,
                             const std::function<QImage()> &renderFn, bool *inserted);

    mutable QMutex m_mutex;
    detail::ImageLru m_lru;
    // 描画中のキー。待機スレッドはこの InFlight の条件変数で完了を待つ。clear() /
    // invalidateRange() は該当する slot をここから外し (detached)、その結果は元の待機者にだけ
    // 返して LRU には入れない。キャッシュ内部の状態で、キーには入れない。
    QHash<QByteArray, std::shared_ptr<InFlight>> m_inFlight;
    // clear() / invalidateRange() のたびに増える (m_mutex で保護)。描画開始時と値が違えば、
    // その描画結果は LRU に入れない。
    quint64 m_clearEpoch = 0;
};

// クリップ単位 (グレード / FX / LUT 適用後) の中間フレームを保持する LRU。
class ClipStageCache
{
public:
    static ClipStageCache &instance();

    explicit ClipStageCache(qint64 maxBytes = 256LL * 1024 * 1024);

    void setMaxBytes(qint64 maxBytes);
    qint64 maxBytes() const;
    void clear();

    // クリップのグレード / FX / LUT / ソース指紋と sourcePtsUs / outSize / GPU / proxy を値で
    // ハッシュする。内容から決められないクリップ (computeFrameKey と同じ条件、およびタイムライン
    // なしでは解決できないシーケンス参照) は空キーを返す。
    static QByteArray computeClipKey(const ClipInfo &clip, qint64 sourcePtsUs, const QSize &outSize,
                                     bool gpuEnabled, bool proxyMode);

    bool lookup(const QByteArray &key, QImage *outFrame);
    void insert(const QByteArray &key, const QImage &frame);

    SmartCacheStats stats() const;

private:
    mutable QMutex m_mutex;
    detail::ImageLru m_lru;
};

} // namespace gpupipe
