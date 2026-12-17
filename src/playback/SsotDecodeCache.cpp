#include "SsotDecodeCache.h"

#include "swsmatrix_flag.h"
#include "../color/SwsColorParams.h"

#include <QByteArray>
#include <QDateTime>
#include <QFileInfo>
#include <QMutexLocker>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/imgutils.h>
#include <libswscale/swscale.h>
}

namespace playback {

namespace {

constexpr int kMaxReverseGopFrames = 48;

bool openVideoInputRaw(const QString &path,
                       AVFormatContext **fmtCtx,
                       AVCodecContext **decCtx,
                       int *streamIndex)
{
    *fmtCtx = nullptr;
    *decCtx = nullptr;
    *streamIndex = -1;

    if (avformat_open_input(fmtCtx, path.toUtf8().constData(), nullptr, nullptr) < 0)
        return false;

    if (avformat_find_stream_info(*fmtCtx, nullptr) < 0) {
        avformat_close_input(fmtCtx);
        return false;
    }

    for (unsigned i = 0; i < (*fmtCtx)->nb_streams; ++i) {
        if ((*fmtCtx)->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_VIDEO) {
            *streamIndex = static_cast<int>(i);
            break;
        }
    }
    if (*streamIndex < 0) {
        avformat_close_input(fmtCtx);
        return false;
    }

    auto *codecpar = (*fmtCtx)->streams[*streamIndex]->codecpar;
    const AVCodec *codec = avcodec_find_decoder(codecpar->codec_id);
    if (!codec) {
        avformat_close_input(fmtCtx);
        return false;
    }

    *decCtx = avcodec_alloc_context3(codec);
    avcodec_parameters_to_context(*decCtx, codecpar);
    if (avcodec_open2(*decCtx, codec, nullptr) < 0) {
        avcodec_free_context(decCtx);
        avformat_close_input(fmtCtx);
        return false;
    }
    return true;
}

struct SwsConverter {
    SwsContext *ctx = nullptr;
    int width = 0;
    int height = 0;
    AVPixelFormat pixFmt = AV_PIX_FMT_NONE;
    AVColorSpace colorspace = AVCOL_SPC_UNSPECIFIED;
    AVColorRange colorRange = AVCOL_RANGE_UNSPECIFIED;
    bool swsMatrix = false;

    uint8_t *tmpData[4] = { nullptr, nullptr, nullptr, nullptr };
    int tmpStride[4] = { 0, 0, 0, 0 };
    int tmpW = 0;
    int tmpH = 0;

    ~SwsConverter() { reset(); }

    void reset()
    {
        if (ctx) {
            sws_freeContext(ctx);
            ctx = nullptr;
        }
        if (tmpData[0]) {
            av_freep(&tmpData[0]);
            tmpData[0] = tmpData[1] = tmpData[2] = tmpData[3] = nullptr;
            tmpStride[0] = tmpStride[1] = tmpStride[2] = tmpStride[3] = 0;
        }
        width = height = tmpW = tmpH = 0;
        pixFmt = AV_PIX_FMT_NONE;
        colorspace = AVCOL_SPC_UNSPECIFIED;
        colorRange = AVCOL_RANGE_UNSPECIFIED;
        swsMatrix = false;
    }

    QImage convert(const AVCodecContext *decCtx, const AVFrame *src, bool useSwsMatrix)
    {
        if (!decCtx || !src || decCtx->width <= 0 || decCtx->height <= 0)
            return QImage();

        const AVColorSpace resolvedCs = useSwsMatrix
            ? swscolor::resolveColorspace(
                  src->colorspace != AVCOL_SPC_UNSPECIFIED
                      ? src->colorspace
                      : decCtx->colorspace,
                  decCtx->width, decCtx->height)
            : AVCOL_SPC_UNSPECIFIED;
        const AVColorRange resolvedRng = useSwsMatrix
            ? swscolor::resolveRange(
                  src->color_range != AVCOL_RANGE_UNSPECIFIED
                      ? src->color_range
                      : decCtx->color_range)
            : AVCOL_RANGE_UNSPECIFIED;

        const bool needNewSws = !ctx
            || width != decCtx->width
            || height != decCtx->height
            || pixFmt != decCtx->pix_fmt
            || swsMatrix != useSwsMatrix
            || (useSwsMatrix && (colorspace != resolvedCs || colorRange != resolvedRng));

        if (needNewSws) {
            if (ctx) {
                sws_freeContext(ctx);
                ctx = nullptr;
            }
            ctx = sws_getContext(decCtx->width, decCtx->height, decCtx->pix_fmt,
                                 decCtx->width, decCtx->height, AV_PIX_FMT_RGBA,
                                 SWS_BILINEAR, nullptr, nullptr, nullptr);
            if (!ctx)
                return QImage();

            if (useSwsMatrix) {
                int *currentInvTable = nullptr;
                int *currentTable = nullptr;
                int currentSrcRange = 0;
                int currentDstRange = 0;
                int brightness = 0;
                int contrast = 0;
                int saturation = 0;
                if (sws_getColorspaceDetails(ctx, &currentInvTable,
                                             &currentSrcRange, &currentTable,
                                             &currentDstRange, &brightness,
                                             &contrast, &saturation) >= 0) {
                    const int *srcCoeffs =
                        sws_getCoefficients(swscolor::swsCoeffsId(resolvedCs));
                    const int *dstCoeffs = sws_getCoefficients(SWS_CS_DEFAULT);
                    if (srcCoeffs && dstCoeffs) {
                        (void)sws_setColorspaceDetails(
                            ctx, srcCoeffs,
                            resolvedRng == AVCOL_RANGE_JPEG ? 1 : 0,
                            dstCoeffs, 1, brightness, contrast, saturation);
                    }
                }
            }
            width = decCtx->width;
            height = decCtx->height;
            pixFmt = decCtx->pix_fmt;
            colorspace = resolvedCs;
            colorRange = resolvedRng;
            swsMatrix = useSwsMatrix;
        }

        // P1-7: 行バイト数 (width*4) が 64 の倍数なら、av_malloc した 64 バイト整列
        // バッファを QImage で包んで sws_scale の出力先にし、memcpy を省く。
        // stride は従来の QImage 既定 (width*4) と同一で、従来の av_image_alloc
        // (align 64) の stride とも一致するため、sws の経路・出力バイト・
        // sizeInBytes()/bytesPerLine() はすべて従来と同じ。
        // 寿命: バッファは QImage の cleanupFunction (av_free) だけが解放する。
        // 暗黙共有のコピーが残る間は解放されず、最後の参照が消えた時に 1 回だけ
        // 呼ばれる (detach したコピーは自前のメモリを持つ)。SwsConverter は
        // このバッファを保持しないので、セッション破棄後も画像は安全。
        // 64 の倍数でない幅は従来経路 (中間バッファ + 行ごとコピー) で
        // bytesPerLine == width*4 と出力バイト一致を保つ。
        const int rowBytesInt = decCtx->width * 4;
        if (rowBytesInt % 64 == 0) {
            const std::size_t bufBytes =
                static_cast<std::size_t>(rowBytesInt) * static_cast<std::size_t>(decCtx->height)
                + 64; // 末尾パディング (SIMD の書き込み超過対策)
            auto *buf = static_cast<uchar *>(av_malloc(bufBytes));
            if (!buf)
                return QImage();
            QImage wrapped(buf, decCtx->width, decCtx->height, rowBytesInt,
                           QImage::Format_RGBA8888,
                           [](void *p) { av_free(p); }, buf);
            if (wrapped.isNull()) {
                av_free(buf);
                return QImage();
            }
            uint8_t *dstData[4] = { buf, nullptr, nullptr, nullptr };
            int dstStride[4] = { rowBytesInt, 0, 0, 0 };
            const int scaled = sws_scale(ctx, src->data, src->linesize, 0, decCtx->height,
                                         dstData, dstStride);
            // 失敗・変換行数不足なら未初期化バッファを返さない。
            // wrapped の破棄で cleanupFunction が av_free するので手動解放は不要。
            if (scaled <= 0 || scaled < decCtx->height)
                return QImage();
            return wrapped;
        }

        if (!tmpData[0] || tmpW != decCtx->width || tmpH != decCtx->height) {
            if (tmpData[0]) {
                av_freep(&tmpData[0]);
                tmpData[0] = tmpData[1] = tmpData[2] = tmpData[3] = nullptr;
                tmpStride[0] = tmpStride[1] = tmpStride[2] = tmpStride[3] = 0;
            }
            if (av_image_alloc(tmpData, tmpStride, decCtx->width, decCtx->height,
                               AV_PIX_FMT_RGBA, 64) < 0)
                return QImage();
            tmpW = decCtx->width;
            tmpH = decCtx->height;
        }

        QImage rgba(decCtx->width, decCtx->height, QImage::Format_RGBA8888);
        if (rgba.isNull())
            return QImage();
        const int scaled = sws_scale(ctx, src->data, src->linesize, 0, decCtx->height,
                                     tmpData, tmpStride);
        if (scaled <= 0 || scaled < decCtx->height)
            return QImage();
        const std::size_t rowBytes = static_cast<std::size_t>(decCtx->width) * 4;
        for (int y = 0; y < decCtx->height; ++y) {
            std::memcpy(rgba.scanLine(y), tmpData[0] + y * tmpStride[0], rowBytes);
        }
        return rgba;
    }
};

} // namespace

struct SsotDecodeCache::DecoderSession {
    struct ReverseBufferedFrame {
        double pts = 0.0;
        AVFrame *avFrame = nullptr;
    };

    QString filePath;
    FileFingerprint fp;

    AVFormatContext *fmtCtx = nullptr;
    AVCodecContext *decCtx = nullptr;
    int videoIdx = -1;
    AVPacket *packet = nullptr;
    AVFrame *frame = nullptr;
    AVFrame *previousFrame = nullptr;
    SwsConverter sws;

    bool hasEverRead = false;
    bool hasLastDecoded = false;
    bool lastWasFlush = false;
    bool lastPrevPtsKnown = false;
    bool eofReached = false;
    double prevFramePts = -std::numeric_limits<double>::infinity();
    double lastFramePts = -std::numeric_limits<double>::infinity();
    QImage lastDecodedImage;
    bool lastSwsMatrix = false;

    std::vector<ReverseBufferedFrame> reverseGop;
    bool reverseGopValid = false;
    bool reverseGopAtEof = false;
    bool reverseGopStartsAtFileStart = false;
    double reverseGopEndPts = -std::numeric_limits<double>::infinity();

    ~DecoderSession() { close(); }

    void clearReverseGop()
    {
        for (auto &item : reverseGop) {
            if (item.avFrame)
                av_frame_free(&item.avFrame);
        }
        reverseGop.clear();
        reverseGopValid = false;
        reverseGopAtEof = false;
        reverseGopStartsAtFileStart = false;
        reverseGopEndPts = -std::numeric_limits<double>::infinity();
    }

    void pushReverseGopFrame(double pts, const AVFrame *src)
    {
        AVFrame *cloned = av_frame_alloc();
        if (!cloned)
            return;
        if (av_frame_ref(cloned, src) < 0) {
            av_frame_free(&cloned);
            return;
        }
        if (static_cast<int>(reverseGop.size()) >= kMaxReverseGopFrames) {
            if (reverseGop.front().avFrame)
                av_frame_free(&reverseGop.front().avFrame);
            reverseGop.erase(reverseGop.begin());
            reverseGopStartsAtFileStart = false;
        }
        reverseGop.push_back({pts, cloned});
    }

    void resetDecodeTracking()
    {
        hasLastDecoded = false;
        lastWasFlush = false;
        lastPrevPtsKnown = false;
        eofReached = false;
        prevFramePts = -std::numeric_limits<double>::infinity();
        lastFramePts = -std::numeric_limits<double>::infinity();
        lastDecodedImage = QImage();
        lastSwsMatrix = false;
    }

    bool open(const QString &path, const FileFingerprint &fingerprint)
    {
        close();
        if (!openVideoInputRaw(path, &fmtCtx, &decCtx, &videoIdx))
            return false;
        packet = av_packet_alloc();
        frame = av_frame_alloc();
        previousFrame = av_frame_alloc();
        if (!packet || !frame || !previousFrame) {
            close();
            return false;
        }
        filePath = path;
        fp = fingerprint;
        hasEverRead = false;
        resetDecodeTracking();
        clearReverseGop();
        return true;
    }

    bool reopen()
    {
        const QString p = filePath;
        const FileFingerprint f = fp;
        return open(p, f);
    }

    void close()
    {
        clearReverseGop();
        sws.reset();
        if (previousFrame)
            av_frame_free(&previousFrame);
        if (frame)
            av_frame_free(&frame);
        if (packet)
            av_packet_free(&packet);
        if (decCtx)
            avcodec_free_context(&decCtx);
        if (fmtCtx)
            avformat_close_input(&fmtCtx);
        videoIdx = -1;
        hasEverRead = false;
        resetDecodeTracking();
    }
};

SsotDecodeCache &SsotDecodeCache::instance()
{
    static SsotDecodeCache g_instance;
    return g_instance;
}

SsotDecodeCache::SsotDecodeCache() = default;

SsotDecodeCache::~SsotDecodeCache()
{
    clear();
}

bool SsotDecodeCache::envEnabled()
{
    const QByteArray raw = qgetenv("VEDITOR_SSOT_DECODE_CACHE");
    if (raw.isEmpty())
        return true;
    const QByteArray lowered = raw.trimmed().toLower();
    if (lowered == "0" || lowered == "false" || lowered == "off" || lowered == "no")
        return false;
    return true;
}

SsotDecodeCache::FileFingerprint SsotDecodeCache::probeFingerprint(const QString &filePath)
{
    FileFingerprint fp;
    if (filePath.isEmpty())
        return fp;
    const QFileInfo fi(filePath);
    if (!fi.exists() || !fi.isFile())
        return fp;
    fp.size = fi.size();
    fp.mtimeMs = fi.lastModified().toMSecsSinceEpoch();
    return fp;
}

void SsotDecodeCache::setEnabled(bool enabled)
{
    m_enabled.store(enabled, std::memory_order_release);
}

bool SsotDecodeCache::isEnabled() const
{
    return m_enabled.load(std::memory_order_acquire) && envEnabled();
}

void SsotDecodeCache::setMemoryBudgetBytes(qint64 bytes)
{
    QMutexLocker lock(&m_cacheMutex);
    m_budgetBytes = std::max<qint64>(0, bytes);
    if (m_budgetBytes == 0) {
        m_lruFrames.clear();
        m_framesByFile.clear();
        m_currentBytes = 0;
    } else {
        evictFramesToFitLocked(0);
    }
}

qint64 SsotDecodeCache::memoryBudgetBytes() const
{
    QMutexLocker lock(&m_cacheMutex);
    return m_budgetBytes;
}

void SsotDecodeCache::setMaxPooledSessions(int maxSessions)
{
    QMutexLocker lock(&m_poolMutex);
    m_maxPooledSessions = std::max(0, maxSessions);
    while (static_cast<int>(m_sessionPool.size()) > m_maxPooledSessions) {
        m_sessionPool.pop_front();
    }
}

void SsotDecodeCache::clear()
{
    {
        QMutexLocker lock(&m_cacheMutex);
        m_lruFrames.clear();
        m_framesByFile.clear();
        m_currentBytes = 0;
    }
    {
        QMutexLocker lock(&m_poolMutex);
        m_sessionPool.clear();
    }
}

SsotDecodeCache::Stats SsotDecodeCache::stats() const
{
    Stats s;
    s.cacheHits = m_cacheHits.load(std::memory_order_relaxed);
    s.cacheMisses = m_cacheMisses.load(std::memory_order_relaxed);
    s.sessionOpens = m_sessionOpens.load(std::memory_order_relaxed);
    s.sessionReuses = m_sessionReuses.load(std::memory_order_relaxed);
    s.seeksPerformed = m_seeksPerformed.load(std::memory_order_relaxed);
    s.seeksAvoided = m_seeksAvoided.load(std::memory_order_relaxed);
    {
        QMutexLocker lock(&m_cacheMutex);
        s.cachedBytes = static_cast<quint64>(m_currentBytes);
        s.cachedFrames = static_cast<int>(m_lruFrames.size());
    }
    {
        QMutexLocker lock(&m_poolMutex);
        s.pooledSessions = static_cast<int>(m_sessionPool.size());
    }
    return s;
}

void SsotDecodeCache::resetStats()
{
    m_cacheHits.store(0, std::memory_order_relaxed);
    m_cacheMisses.store(0, std::memory_order_relaxed);
    m_sessionOpens.store(0, std::memory_order_relaxed);
    m_sessionReuses.store(0, std::memory_order_relaxed);
    m_seeksPerformed.store(0, std::memory_order_relaxed);
    m_seeksAvoided.store(0, std::memory_order_relaxed);
}

void SsotDecodeCache::evictFramesToFitLocked(qint64 neededBytes)
{
    while (!m_lruFrames.empty() && m_currentBytes + neededBytes > m_budgetBytes) {
        // The global LRU frame is also the LRU frame of its file, i.e. the front
        // of its index list (the index keeps m_lruFrames' relative order).
        auto idx = m_framesByFile.find(m_lruFrames.front().filePath);
        Q_ASSERT(idx != m_framesByFile.end() && !idx->empty()
                 && idx->front() == m_lruFrames.begin());
        eraseFrameLocked(*idx, idx->begin());
        if (idx->empty())
            m_framesByFile.erase(idx);
    }
}

SsotDecodeCache::FrameIndexList::iterator SsotDecodeCache::eraseFrameLocked(
    FrameIndexList &indexList, FrameIndexList::iterator indexIt)
{
    m_currentBytes -= (*indexIt)->bytes;
    m_lruFrames.erase(*indexIt);
    return indexList.erase(indexIt);
}

bool SsotDecodeCache::lookupFrameCache(const QString &filePath,
                                       const FileFingerprint &fp,
                                       bool swsMatrix,
                                       double sourceSec,
                                       bool usePreviousSourceFrame,
                                       double sourceInSec,
                                       bool strictFlushPts,
                                       QImage &outImage)
{
    QMutexLocker lock(&m_cacheMutex);
    if (m_budgetBytes <= 0 || m_lruFrames.empty())
        return false;

    const auto idx = m_framesByFile.find(filePath);
    if (idx == m_framesByFile.end())
        return false;
    FrameIndexList &indexList = *idx;

    // Search this file's frames from most-recently-used to least-recently-used
    // (same relative order as m_lruFrames, so the first match is unchanged).
    for (auto idxIt = indexList.end(); idxIt != indexList.begin(); ) {
        --idxIt;
        const FrameIter it = *idxIt;
        if (it->fp != fp || it->swsMatrix != swsMatrix)
            continue;
        if (it->usePreviousSourceFrame != usePreviousSourceFrame)
            continue;

        bool matched = false;
        if (!usePreviousSourceFrame) {
            if (it->strictFlushPts == strictFlushPts
                && it->requestedSourceSec == sourceSec) {
                matched = true;
            } else if (!it->exactOnly
                       && (it->prevPts + 1e-6 < sourceSec)
                       && (sourceSec <= it->framePts + 1e-6)) {
                matched = true;
            }
        } else {
            if (it->requestedSourceSec == sourceSec
                && it->sourceInSec == sourceInSec) {
                matched = true;
            } else if (!it->exactOnly
                       && (it->framePts + 1e-9 < sourceSec)
                       && (sourceSec <= it->nextPts + 1e-9)
                       && (it->framePts + 1e-9 >= sourceInSec)) {
                matched = true;
            }
        }

        if (matched) {
            outImage = it->image;
            // Promote to most-recently-used (back).
            auto nextIt = std::next(it);
            if (nextIt != m_lruFrames.end()) {
                m_lruFrames.splice(m_lruFrames.end(), m_lruFrames, it);
            }
            if (std::next(idxIt) != indexList.end()) {
                indexList.splice(indexList.end(), indexList, idxIt);
            }
            return true;
        }
    }
    return false;
}

void SsotDecodeCache::insertFrameCache(FrameEntry entry)
{
    if (entry.image.isNull())
        return;

    QMutexLocker lock(&m_cacheMutex);
    if (m_budgetBytes <= 0)
        return;

    const qint64 imgBytes = static_cast<qint64>(entry.image.sizeInBytes());
    if (imgBytes <= 0 || imgBytes > m_budgetBytes)
        return;

    entry.bytes = imgBytes;

    const auto idx = m_framesByFile.find(entry.filePath);
    if (idx != m_framesByFile.end()) {
        FrameIndexList &indexList = *idx;

        // Drop stale entries for the same file path whose fingerprint changed.
        for (auto idxIt = indexList.begin(); idxIt != indexList.end(); ) {
            if ((*idxIt)->fp != entry.fp)
                idxIt = eraseFrameLocked(indexList, idxIt);
            else
                ++idxIt;
        }

        // Avoid duplicate entries for the exact same frame PTS and mode
        // (first match in LRU order, as before).
        for (auto idxIt = indexList.begin(); idxIt != indexList.end(); ++idxIt) {
            const FrameIter it = *idxIt;
            if (it->fp == entry.fp
                && it->swsMatrix == entry.swsMatrix
                && it->usePreviousSourceFrame == entry.usePreviousSourceFrame
                && it->exactOnly == entry.exactOnly
                && it->framePts == entry.framePts
                && (!entry.exactOnly || it->requestedSourceSec == entry.requestedSourceSec)) {
                eraseFrameLocked(indexList, idxIt);
                break;
            }
        }

        if (indexList.empty())
            m_framesByFile.erase(idx);
    }

    evictFramesToFitLocked(imgBytes);
    m_currentBytes += imgBytes;
    m_lruFrames.push_back(std::move(entry));
    m_framesByFile[m_lruFrames.back().filePath].push_back(std::prev(m_lruFrames.end()));
}

std::unique_ptr<SsotDecodeCache::DecoderSession> SsotDecodeCache::checkoutSession(
    const QString &filePath, const FileFingerprint &fp, bool &wasReused)
{
    wasReused = false;
    {
        QMutexLocker lock(&m_poolMutex);
        // Prefer the most recently used matching session (iterate from back).
        for (auto it = m_sessionPool.end(); it != m_sessionPool.begin(); ) {
            --it;
            if ((*it)->filePath == filePath) {
                if ((*it)->fp == fp) {
                    auto session = std::move(*it);
                    m_sessionPool.erase(it);
                    wasReused = true;
                    return session;
                }
                // File changed on disk: discard stale session.
                it = m_sessionPool.erase(it);
            }
        }
    }

    auto session = std::make_unique<DecoderSession>();
    if (!session->open(filePath, fp))
        return nullptr;
    return session;
}

void SsotDecodeCache::checkinSession(std::unique_ptr<DecoderSession> session)
{
    if (!session || !session->fmtCtx || !session->decCtx)
        return;

    QMutexLocker lock(&m_poolMutex);
    if (m_maxPooledSessions <= 0)
        return;

    while (static_cast<int>(m_sessionPool.size()) >= m_maxPooledSessions) {
        m_sessionPool.pop_front();
    }
    m_sessionPool.push_back(std::move(session));
}

QImage SsotDecodeCache::decodeOneShot(const QString &filePath,
                                      double sourceSec,
                                      bool usePreviousSourceFrame,
                                      double sourceInSec,
                                      bool strictFlushPts,
                                      bool swsMatrix)
{
    m_sessionOpens.fetch_add(1, std::memory_order_relaxed);
    AVFormatContext *fmtCtx = nullptr;
    AVCodecContext *decCtx = nullptr;
    int videoIdx = -1;
    if (!openVideoInputRaw(filePath, &fmtCtx, &decCtx, &videoIdx))
        return QImage();

    const double seekSourceSec = usePreviousSourceFrame
        ? qMax(0.0, sourceSec - 0.000001)
        : sourceSec;
    const int64_t seekTarget = static_cast<int64_t>(seekSourceSec * AV_TIME_BASE);
    if (seekTarget > 0) {
        m_seeksPerformed.fetch_add(1, std::memory_order_relaxed);
        av_seek_frame(fmtCtx, -1, seekTarget, AVSEEK_FLAG_BACKWARD);
        avcodec_flush_buffers(decCtx);
    }

    AVStream *vStream = fmtCtx->streams[videoIdx];
    AVPacket *packet = av_packet_alloc();
    AVFrame *frame = av_frame_alloc();
    AVFrame *previousFrame = usePreviousSourceFrame ? av_frame_alloc() : nullptr;
    SwsConverter sws;
    QImage result;

    bool decoded = false;
    while (!decoded && av_read_frame(fmtCtx, packet) >= 0) {
        if (packet->stream_index != videoIdx) {
            av_packet_unref(packet);
            continue;
        }
        if (avcodec_send_packet(decCtx, packet) < 0) {
            av_packet_unref(packet);
            continue;
        }
        av_packet_unref(packet);

        while (avcodec_receive_frame(decCtx, frame) == 0) {
            const double framePts =
                static_cast<double>(frame->pts) * av_q2d(vStream->time_base);
            if (previousFrame) {
                if (framePts + 1e-9 < sourceSec) {
                    if (framePts + 1e-9 >= sourceInSec) {
                        av_frame_unref(previousFrame);
                        av_frame_ref(previousFrame, frame);
                    }
                    av_frame_unref(frame);
                    continue;
                }
                result = sws.convert(decCtx,
                                     previousFrame->data[0] ? previousFrame : frame,
                                     swsMatrix);
                av_frame_unref(frame);
                // 変換失敗でも探索は終了し、空の result を返す(後続フレームで代替しない)。
                decoded = true;
                break;
            }
            if (framePts + 1e-6 < sourceSec) {
                av_frame_unref(frame);
                continue;
            }
            result = sws.convert(decCtx, frame, swsMatrix);
            av_frame_unref(frame);
            decoded = true;
            break;
        }
    }

    if (!decoded) {
        avcodec_send_packet(decCtx, nullptr);
        while (avcodec_receive_frame(decCtx, frame) == 0) {
            const double framePts =
                static_cast<double>(frame->pts) * av_q2d(vStream->time_base);
            if (previousFrame) {
                if (framePts + 1e-9 < sourceSec) {
                    if (framePts + 1e-9 >= sourceInSec) {
                        av_frame_unref(previousFrame);
                        av_frame_ref(previousFrame, frame);
                    }
                    av_frame_unref(frame);
                    continue;
                }
                result = sws.convert(decCtx,
                                     previousFrame->data[0] ? previousFrame : frame,
                                     swsMatrix);
                av_frame_unref(frame);
                // 変換失敗でも探索は終了し、空の result を返す(後続フレームで代替しない)。
                decoded = true;
                break;
            }
            if (strictFlushPts && framePts + 1e-6 < sourceSec) {
                av_frame_unref(frame);
                continue;
            }
            result = sws.convert(decCtx, frame, swsMatrix);
            av_frame_unref(frame);
            decoded = true;
            break;
        }
    }

    if (!decoded && previousFrame && previousFrame->data[0]) {
        result = sws.convert(decCtx, previousFrame, swsMatrix);
    }

    if (previousFrame)
        av_frame_free(&previousFrame);
    av_frame_free(&frame);
    av_packet_free(&packet);
    avcodec_free_context(&decCtx);
    avformat_close_input(&fmtCtx);
    return result;
}

QImage SsotDecodeCache::decodeWithSession(DecoderSession &session,
                                          double sourceSec,
                                          bool usePreviousSourceFrame,
                                          double sourceInSec,
                                          bool strictFlushPts,
                                          bool swsMatrix,
                                          FrameEntry &outCacheEntry,
                                          bool &outCanCache)
{
    outCanCache = false;
    AVStream *vStream = session.fmtCtx->streams[session.videoIdx];
    const double timeBase = av_q2d(vStream->time_base);

    // ── Reverse playback path (usePreviousSourceFrame == true) ─────────────
    if (usePreviousSourceFrame) {
        // Fast path: serve from buffered reverse GOP AVFrames without seeking.
        if (session.reverseGopValid && !session.reverseGop.empty()
            && (sourceSec <= session.reverseGopEndPts + 1e-9 || session.reverseGopAtEof)) {
            int lastBeforeIdx = -1;
            int firstAtOrAfterIdx = -1;
            for (int i = 0; i < static_cast<int>(session.reverseGop.size()); ++i) {
                const double pts = session.reverseGop[i].pts;
                if (pts + 1e-9 < sourceSec) {
                    lastBeforeIdx = i;
                } else {
                    firstAtOrAfterIdx = i;
                    break;
                }
            }

            if (lastBeforeIdx >= 0
                && session.reverseGop[lastBeforeIdx].pts + 1e-9 >= sourceInSec) {
                m_seeksAvoided.fetch_add(1, std::memory_order_relaxed);
                const auto &chosen = session.reverseGop[lastBeforeIdx];
                QImage img = session.sws.convert(session.decCtx, chosen.avFrame, swsMatrix);
                if (!img.isNull()) {
                    outCacheEntry.filePath = session.filePath;
                    outCacheEntry.fp = session.fp;
                    outCacheEntry.swsMatrix = swsMatrix;
                    outCacheEntry.usePreviousSourceFrame = true;
                    outCacheEntry.strictFlushPts = strictFlushPts;
                    outCacheEntry.exactOnly = false;
                    outCacheEntry.requestedSourceSec = sourceSec;
                    outCacheEntry.sourceInSec = sourceInSec;
                    outCacheEntry.framePts = chosen.pts;
                    outCacheEntry.nextPts = (firstAtOrAfterIdx >= 0)
                        ? session.reverseGop[firstAtOrAfterIdx].pts
                        : std::numeric_limits<double>::infinity();
                    outCacheEntry.image = img;
                    outCanCache = true;
                }
                return img;
            }
            if (lastBeforeIdx < 0
                && firstAtOrAfterIdx == 0
                && session.reverseGopStartsAtFileStart) {
                m_seeksAvoided.fetch_add(1, std::memory_order_relaxed);
                const auto &chosen = session.reverseGop[0];
                QImage img = session.sws.convert(session.decCtx, chosen.avFrame, swsMatrix);
                if (!img.isNull()) {
                    outCacheEntry.filePath = session.filePath;
                    outCacheEntry.fp = session.fp;
                    outCacheEntry.swsMatrix = swsMatrix;
                    outCacheEntry.usePreviousSourceFrame = true;
                    outCacheEntry.strictFlushPts = strictFlushPts;
                    outCacheEntry.exactOnly = true;
                    outCacheEntry.requestedSourceSec = sourceSec;
                    outCacheEntry.sourceInSec = sourceInSec;
                    outCacheEntry.framePts = chosen.pts;
                    outCacheEntry.image = img;
                    outCanCache = true;
                }
                return img;
            }
        }

        // Slow path: seek backward and populate reverse GOP buffer.
        const double seekSourceSec = qMax(0.0, sourceSec - 0.000001);
        const int64_t seekTarget = static_cast<int64_t>(seekSourceSec * AV_TIME_BASE);
        if (seekTarget > 0 || session.hasEverRead) {
            m_seeksPerformed.fetch_add(1, std::memory_order_relaxed);
            const int seekRc = av_seek_frame(session.fmtCtx, -1,
                                             std::max<int64_t>(0, seekTarget),
                                             AVSEEK_FLAG_BACKWARD);
            if (seekRc < 0) {
                if (!session.reopen())
                    return QImage();
                vStream = session.fmtCtx->streams[session.videoIdx];
                if (seekTarget > 0) {
                    av_seek_frame(session.fmtCtx, -1, seekTarget, AVSEEK_FLAG_BACKWARD);
                    avcodec_flush_buffers(session.decCtx);
                }
            } else {
                avcodec_flush_buffers(session.decCtx);
            }
        }

        session.hasEverRead = true;
        session.resetDecodeTracking();
        session.clearReverseGop();
        session.reverseGopStartsAtFileStart = (seekTarget <= 0);
        av_frame_unref(session.previousFrame);

        double previousFramePts = -std::numeric_limits<double>::infinity();
        double boundaryPts = std::numeric_limits<double>::infinity();
        bool usedPredecessor = false;
        QImage result;
        bool decoded = false;

        while (!decoded && av_read_frame(session.fmtCtx, session.packet) >= 0) {
            if (session.packet->stream_index != session.videoIdx) {
                av_packet_unref(session.packet);
                continue;
            }
            if (avcodec_send_packet(session.decCtx, session.packet) < 0) {
                av_packet_unref(session.packet);
                continue;
            }
            av_packet_unref(session.packet);

            while (avcodec_receive_frame(session.decCtx, session.frame) == 0) {
                const double framePts =
                    static_cast<double>(session.frame->pts) * timeBase;
                session.pushReverseGopFrame(framePts, session.frame);

                if (framePts + 1e-9 < sourceSec) {
                    if (framePts + 1e-9 >= sourceInSec) {
                        av_frame_unref(session.previousFrame);
                        av_frame_ref(session.previousFrame, session.frame);
                        previousFramePts = framePts;
                    }
                    av_frame_unref(session.frame);
                    continue;
                }
                boundaryPts = framePts;
                if (session.previousFrame->data[0]) {
                    result = session.sws.convert(session.decCtx, session.previousFrame, swsMatrix);
                    usedPredecessor = true;
                } else {
                    result = session.sws.convert(session.decCtx, session.frame, swsMatrix);
                    usedPredecessor = false;
                }
                av_frame_unref(session.frame);
                // 変換失敗はここで打ち切る。break だけだと外側ループが続き、
                // 次フレームを先頭フレームとして返却・キャッシュしてしまう。
                if (result.isNull()) {
                    av_frame_unref(session.previousFrame);
                    return QImage();
                }
                decoded = true;
                session.reverseGopEndPts = framePts;
                session.reverseGopValid = !session.reverseGop.empty();
                break;
            }
        }

        if (!decoded) {
            session.eofReached = true;
            avcodec_send_packet(session.decCtx, nullptr);
            while (avcodec_receive_frame(session.decCtx, session.frame) == 0) {
                const double framePts =
                    static_cast<double>(session.frame->pts) * timeBase;
                session.pushReverseGopFrame(framePts, session.frame);

                if (framePts + 1e-9 < sourceSec) {
                    if (framePts + 1e-9 >= sourceInSec) {
                        av_frame_unref(session.previousFrame);
                        av_frame_ref(session.previousFrame, session.frame);
                        previousFramePts = framePts;
                    }
                    av_frame_unref(session.frame);
                    continue;
                }
                boundaryPts = framePts;
                if (session.previousFrame->data[0]) {
                    result = session.sws.convert(session.decCtx, session.previousFrame, swsMatrix);
                    usedPredecessor = true;
                } else {
                    result = session.sws.convert(session.decCtx, session.frame, swsMatrix);
                    usedPredecessor = false;
                }
                av_frame_unref(session.frame);
                // 変換失敗はここで打ち切る。break だけだと外側ループが続き、
                // 次フレームを先頭フレームとして返却・キャッシュしてしまう。
                if (result.isNull()) {
                    av_frame_unref(session.previousFrame);
                    return QImage();
                }
                decoded = true;
                session.reverseGopEndPts = framePts;
                session.reverseGopValid = !session.reverseGop.empty();
                break;
            }
        }

        if (!decoded && session.previousFrame->data[0]) {
            result = session.sws.convert(session.decCtx, session.previousFrame, swsMatrix);
            usedPredecessor = true;
            decoded = !result.isNull();
            session.reverseGopAtEof = true;
            session.reverseGopValid = !session.reverseGop.empty();
        }

        av_frame_unref(session.previousFrame);

        if (!result.isNull()) {
            outCacheEntry.filePath = session.filePath;
            outCacheEntry.fp = session.fp;
            outCacheEntry.swsMatrix = swsMatrix;
            outCacheEntry.usePreviousSourceFrame = true;
            outCacheEntry.strictFlushPts = strictFlushPts;
            outCacheEntry.exactOnly = !usedPredecessor;
            outCacheEntry.requestedSourceSec = sourceSec;
            outCacheEntry.sourceInSec = sourceInSec;
            outCacheEntry.framePts = usedPredecessor ? previousFramePts : boundaryPts;
            outCacheEntry.nextPts = boundaryPts;
            outCacheEntry.image = result;
            outCanCache = true;
        }
        return result;
    }

    // ── Forward playback path (usePreviousSourceFrame == false) ────────────

    // Fast path 1: same frame interval as last decoded frame (hold / slow-mo).
    if (session.hasLastDecoded
        && !session.lastWasFlush
        && session.lastPrevPtsKnown
        && session.lastSwsMatrix == swsMatrix
        && !session.lastDecodedImage.isNull()
        && (session.prevFramePts + 1e-6 < sourceSec)
        && (sourceSec <= session.lastFramePts + 1e-6)) {
        m_seeksAvoided.fetch_add(1, std::memory_order_relaxed);
        outCacheEntry.filePath = session.filePath;
        outCacheEntry.fp = session.fp;
        outCacheEntry.swsMatrix = swsMatrix;
        outCacheEntry.usePreviousSourceFrame = false;
        outCacheEntry.strictFlushPts = strictFlushPts;
        outCacheEntry.exactOnly = false;
        outCacheEntry.requestedSourceSec = sourceSec;
        outCacheEntry.prevPts = session.prevFramePts;
        outCacheEntry.framePts = session.lastFramePts;
        outCacheEntry.image = session.lastDecodedImage;
        outCanCache = true;
        return session.lastDecodedImage;
    }

    // Fast path 2: sequential forward advance within kForwardNoSeekMaxGapSec.
    const bool canAdvanceSequential =
        session.hasLastDecoded
        && !session.eofReached
        && !session.lastWasFlush
        && (sourceSec > session.lastFramePts + 1e-6)
        && ((sourceSec - session.lastFramePts) <= kForwardNoSeekMaxGapSec);

    double runningPrevPts = -std::numeric_limits<double>::infinity();
    bool prevPtsKnown = false;
    if (canAdvanceSequential) {
        m_seeksAvoided.fetch_add(1, std::memory_order_relaxed);
        runningPrevPts = session.lastFramePts;
        prevPtsKnown = true;
    } else {
        session.clearReverseGop();
        const int64_t seekTarget = static_cast<int64_t>(sourceSec * AV_TIME_BASE);
        if (seekTarget > 0 || session.hasEverRead) {
            m_seeksPerformed.fetch_add(1, std::memory_order_relaxed);
            const int seekRc = av_seek_frame(session.fmtCtx, -1,
                                             std::max<int64_t>(0, seekTarget),
                                             AVSEEK_FLAG_BACKWARD);
            if (seekRc < 0) {
                if (!session.reopen())
                    return QImage();
                vStream = session.fmtCtx->streams[session.videoIdx];
                if (seekTarget > 0) {
                    av_seek_frame(session.fmtCtx, -1, seekTarget, AVSEEK_FLAG_BACKWARD);
                    avcodec_flush_buffers(session.decCtx);
                }
            } else {
                avcodec_flush_buffers(session.decCtx);
            }
        }
        session.resetDecodeTracking();
        runningPrevPts = -std::numeric_limits<double>::infinity();
        // Only when decoding from file start (seekTarget <= 0) is -inf the true
        // lower bound before the first decoded frame. After a mid-file seek,
        // prevPts only becomes known once we actually skip at least one earlier frame.
        prevPtsKnown = (seekTarget <= 0);
    }

    session.hasEverRead = true;

    QImage result;
    bool decoded = false;
    bool fromFlush = false;
    double decodedPts = 0.0;

    auto consumeDecodedFrames = [&]() {
        while (avcodec_receive_frame(session.decCtx, session.frame) == 0) {
            const double framePts =
                static_cast<double>(session.frame->pts) * timeBase;
            if (framePts + 1e-6 < sourceSec) {
                runningPrevPts = framePts;
                prevPtsKnown = true;
                av_frame_unref(session.frame);
                continue;
            }
            result = session.sws.convert(session.decCtx, session.frame, swsMatrix);
            decodedPts = framePts;
            av_frame_unref(session.frame);
            decoded = true;
            break;
        }
    };

    // On sequential advance, drain any frames already buffered in the decoder
    // (e.g. B-frame reorder queue) before reading the next packet.
    if (canAdvanceSequential) {
        consumeDecodedFrames();
    }

    while (!decoded && av_read_frame(session.fmtCtx, session.packet) >= 0) {
        if (session.packet->stream_index != session.videoIdx) {
            av_packet_unref(session.packet);
            continue;
        }
        if (avcodec_send_packet(session.decCtx, session.packet) < 0) {
            av_packet_unref(session.packet);
            continue;
        }
        av_packet_unref(session.packet);
        consumeDecodedFrames();
    }

    if (!decoded) {
        session.eofReached = true;
        avcodec_send_packet(session.decCtx, nullptr);
        while (avcodec_receive_frame(session.decCtx, session.frame) == 0) {
            const double framePts =
                static_cast<double>(session.frame->pts) * timeBase;
            if (strictFlushPts && framePts + 1e-6 < sourceSec) {
                runningPrevPts = framePts;
                prevPtsKnown = true;
                av_frame_unref(session.frame);
                continue;
            }
            result = session.sws.convert(session.decCtx, session.frame, swsMatrix);
            decodedPts = framePts;
            av_frame_unref(session.frame);
            decoded = true;
            fromFlush = true;
            break;
        }
    }

    if (decoded && !result.isNull()) {
        session.hasLastDecoded = true;
        session.lastWasFlush = fromFlush;
        session.lastPrevPtsKnown = prevPtsKnown;
        session.prevFramePts = runningPrevPts;
        session.lastFramePts = decodedPts;
        session.lastDecodedImage = result;
        session.lastSwsMatrix = swsMatrix;

        outCacheEntry.filePath = session.filePath;
        outCacheEntry.fp = session.fp;
        outCacheEntry.swsMatrix = swsMatrix;
        outCacheEntry.usePreviousSourceFrame = false;
        outCacheEntry.strictFlushPts = strictFlushPts;
        // Flush frames with !strictFlushPts may have framePts < sourceSec, and
        // mid-file keyframe hits have an unknown predecessor PTS; both require
        // exact-key reuse so earlier timestamps can never false-hit.
        outCacheEntry.exactOnly = (fromFlush && !strictFlushPts) || !prevPtsKnown;
        outCacheEntry.requestedSourceSec = sourceSec;
        outCacheEntry.prevPts = runningPrevPts;
        outCacheEntry.framePts = decodedPts;
        outCacheEntry.image = result;
        outCanCache = true;
    } else {
        session.hasLastDecoded = false;
        session.lastPrevPtsKnown = false;
    }

    return result;
}

QImage SsotDecodeCache::decodeFrame(const QString &filePath,
                                    double sourceSec,
                                    bool usePreviousSourceFrame,
                                    double sourceInSec,
                                    bool strictFlushPts)
{
    const bool swsMatrix = swscolor::matrixEnabledFromEnv();

    if (!isEnabled()) {
        return decodeOneShot(filePath, sourceSec, usePreviousSourceFrame,
                             sourceInSec, strictFlushPts, swsMatrix);
    }

    const FileFingerprint fp = probeFingerprint(filePath);
    if (fp.size < 0) {
        // Non-existent file or non-regular path: let one-shot handle uniformly.
        return decodeOneShot(filePath, sourceSec, usePreviousSourceFrame,
                             sourceInSec, strictFlushPts, swsMatrix);
    }

    QImage cached;
    if (lookupFrameCache(filePath, fp, swsMatrix, sourceSec,
                         usePreviousSourceFrame, sourceInSec,
                         strictFlushPts, cached)) {
        m_cacheHits.fetch_add(1, std::memory_order_relaxed);
        return cached;
    }
    m_cacheMisses.fetch_add(1, std::memory_order_relaxed);

    bool wasReused = false;
    auto session = checkoutSession(filePath, fp, wasReused);
    if (!session)
        return QImage();

    if (wasReused)
        m_sessionReuses.fetch_add(1, std::memory_order_relaxed);
    else
        m_sessionOpens.fetch_add(1, std::memory_order_relaxed);

    FrameEntry cacheEntry;
    bool canCache = false;
    QImage result = decodeWithSession(*session, sourceSec,
                                      usePreviousSourceFrame, sourceInSec,
                                      strictFlushPts, swsMatrix,
                                      cacheEntry, canCache);

    checkinSession(std::move(session));

    if (canCache && !result.isNull()) {
        insertFrameCache(std::move(cacheEntry));
    }

    return result;
}

} // namespace playback
