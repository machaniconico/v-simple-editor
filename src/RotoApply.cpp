#include "RotoApply.h"

#include "Rotoscope.h"
#include "VideoEffect.h"
#include <QDateTime>
#include <QFileInfo>
#include <QHash>
#include <QMutex>
#include <QMutexLocker>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>

extern "C" {
#include <libavformat/avformat.h>
#include <libavutil/pixdesc.h>
}

namespace roto {
namespace {
std::atomic<quint64> gSourceFrameIndexForCalls{0};
std::atomic<quint64> gRenderApplyCalls{0};
std::atomic<int> gLastRenderSourceFrameIndex{-1};
std::atomic<quint64> gProbeVideoStreamFpsOpens{0};
std::atomic<quint64> gClampAlphaCalls{0};
std::atomic<double> gProbeFpsOverride{0.0};
std::atomic<bool> gProbeFpsOverrideSet{false};

// The image in a format whose alpha is byte 3 of every 4-byte pixel.
QImage withByteAlpha(const QImage &image)
{
    if (image.format() == QImage::Format_RGBA8888
        || image.format() == QImage::Format_RGBA8888_Premultiplied)
        return image;
    return image.convertToFormat(QImage::Format_RGBA8888);
}
} // namespace

QImage applyEntryToFrame(const RotoClipEntry &entry, const QImage &frame,
                         int sourceFrameIndex)
{
    if (frame.isNull())
        return frame;

    QImage mask;
    if (!entry.keyframes.isEmpty()) {
        Rotoscope rotoscope;
        for (const auto &keyframe : entry.keyframes)
            rotoscope.addKeyframe(keyframe.frameNumber, keyframe.path);
        mask = rotoscope.renderMask(sourceFrameIndex, frame.size());
    } else if (!entry.path.points.isEmpty()) {
        Rotoscope rotoscope;
        rotoscope.addKeyframe(sourceFrameIndex, entry.path);
        mask = rotoscope.renderMask(sourceFrameIndex, frame.size());
    }
    if (!entry.brushMask.isNull())
        mask = combineMasksMax(mask, entry.brushMask);
    if (mask.isNull())
        return frame;
    return Rotoscope::applyToFrame(frame, mask);
}

QImage applyEntryForRender(const RotoClipEntry &entry, const QImage &frame,
                           int sourceFrameIndex)
{
    gRenderApplyCalls.fetch_add(1, std::memory_order_relaxed);
    gLastRenderSourceFrameIndex.store(sourceFrameIndex, std::memory_order_relaxed);
    const QImage applied = applyEntryToFrame(entry, frame, sourceFrameIndex);
    return applied.format() == frame.format()
        ? applied : applied.convertToFormat(frame.format());
}

quint64 renderApplyCallCount()
{
    return gRenderApplyCalls.load(std::memory_order_relaxed);
}

int lastRenderSourceFrameIndex()
{
    return gLastRenderSourceFrameIndex.load(std::memory_order_relaxed);
}

quint64 probeVideoStreamFpsOpenCount()
{
    return gProbeVideoStreamFpsOpens.load(std::memory_order_relaxed);
}

void setProbeVideoStreamFpsOverrideForTest(std::optional<double> fps)
{
    if (fps) {
        gProbeFpsOverride.store(*fps, std::memory_order_relaxed);
        gProbeFpsOverrideSet.store(true, std::memory_order_release);
    } else {
        gProbeFpsOverrideSet.store(false, std::memory_order_release);
    }
}

double probeVideoStreamFps(const QString &filePath)
{
    if (gProbeFpsOverrideSet.load(std::memory_order_acquire))
        return gProbeFpsOverride.load(std::memory_order_relaxed);
    double fps = 0.0;
    if (filePath.isEmpty() || filePath.startsWith(QStringLiteral("veditor://")))
        return fps;

    // Process-wide cache (the renderer probes every roto frame, possibly on
    // export worker threads). A missing file or a failed open is not cached,
    // so relinked media is probed again.
    static QMutex cacheMutex;
    static QHash<QString, double> cache;
    const QFileInfo info(filePath);
    QString cacheKey;
    if (info.exists()) {
        cacheKey = info.absoluteFilePath() + QLatin1Char('|') + QString::number(info.size())
            + QLatin1Char('|') + QString::number(info.lastModified().toMSecsSinceEpoch());
        QMutexLocker locker(&cacheMutex);
        const auto it = cache.constFind(cacheKey);
        if (it != cache.constEnd())
            return it.value();
    }

    gProbeVideoStreamFpsOpens.fetch_add(1, std::memory_order_relaxed);
    AVFormatContext *format = nullptr;
    if (avformat_open_input(&format, filePath.toUtf8().constData(), nullptr, nullptr) < 0)
        return fps;
    if (avformat_find_stream_info(format, nullptr) >= 0) {
        for (unsigned i = 0; i < format->nb_streams; ++i) {
            AVStream *stream = format->streams[i];
            if (stream->codecpar->codec_type != AVMEDIA_TYPE_VIDEO)
                continue;
            const AVRational rate = av_guess_frame_rate(format, stream, nullptr);
            if (rate.num > 0 && rate.den > 0)
                fps = av_q2d(rate);
            break;
        }
    }
    avformat_close_input(&format);
    if (!cacheKey.isEmpty()) {
        QMutexLocker locker(&cacheMutex);
        cache.insert(cacheKey, fps);
    }
    return fps;
}

bool probeMediaHasAlpha(const QString &filePath)
{
    if (filePath.isEmpty() || filePath.startsWith(QStringLiteral("veditor://")))
        return false;

    static QMutex cacheMutex;
    static QHash<QString, bool> cache;
    const QFileInfo info(filePath);
    QString cacheKey;
    if (info.exists()) {
        cacheKey = info.absoluteFilePath() + QLatin1Char('|') + QString::number(info.size())
            + QLatin1Char('|') + QString::number(info.lastModified().toMSecsSinceEpoch());
        QMutexLocker locker(&cacheMutex);
        const auto it = cache.constFind(cacheKey);
        if (it != cache.constEnd())
            return it.value();
    }

    bool hasAlpha = false;
    AVFormatContext *format = nullptr;
    if (avformat_open_input(&format, filePath.toUtf8().constData(), nullptr, nullptr) < 0)
        return hasAlpha;
    if (avformat_find_stream_info(format, nullptr) >= 0) {
        for (unsigned i = 0; i < format->nb_streams; ++i) {
            const AVCodecParameters *codecpar = format->streams[i]->codecpar;
            if (codecpar->codec_type != AVMEDIA_TYPE_VIDEO)
                continue;
            // The pix_fmt decides whenever it is known (opaque PNG / 24-bit
            // QTRLE are rgb24); the codec fallback only covers an unknown one.
            const AVPixelFormat pixFmt = static_cast<AVPixelFormat>(codecpar->format);
            const AVPixFmtDescriptor *descriptor = av_pix_fmt_desc_get(pixFmt);
            hasAlpha = pixFmt != AV_PIX_FMT_NONE
                ? (descriptor && (descriptor->flags & AV_PIX_FMT_FLAG_ALPHA) != 0)
                : (codecpar->codec_id == AV_CODEC_ID_QTRLE
                   || codecpar->codec_id == AV_CODEC_ID_PNG);
            break;
        }
    }
    avformat_close_input(&format);
    if (!cacheKey.isEmpty()) {
        QMutexLocker locker(&cacheMutex);
        cache.insert(cacheKey, hasAlpha);
    }
    return hasAlpha;
}

QImage combineMasksMax(const QImage &a, const QImage &b)
{
    if (a.isNull())
        return b.convertToFormat(QImage::Format_Grayscale8);
    if (b.isNull())
        return a.convertToFormat(QImage::Format_Grayscale8);

    QImage base = a.convertToFormat(QImage::Format_Grayscale8);
    QImage overlay = b.convertToFormat(QImage::Format_Grayscale8);
    if (overlay.size() != base.size()) {
        overlay = overlay.scaled(base.size(), Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
                         .convertToFormat(QImage::Format_Grayscale8);
    }

    uchar *const baseBits = base.bits(); // detach before the workers start
    if (base.isNull() || overlay.isNull())
        return base;
    const uchar *const overlayBits = overlay.constBits();
    const qsizetype baseBpl = base.bytesPerLine();
    const qsizetype overlayBpl = overlay.bytesPerLine();
    const int width = base.width();
    videoeffect::parallelRows(base.height(), 16, [&](int yStart, int yEnd) {
        for (int y = yStart; y < yEnd; ++y) {
            uchar *baseLine = baseBits + y * baseBpl;
            const uchar *overlayLine = overlayBits + y * overlayBpl;
            for (int x = 0; x < width; ++x)
                baseLine[x] = std::max(baseLine[x], overlayLine[x]);
        }
    });
    return base;
}

int sourceFrameIndexFor(double sourceSec, double fps)
{
    gSourceFrameIndexForCalls.fetch_add(1, std::memory_order_relaxed);
    return qMax(0, static_cast<int>(std::llround(sourceSec * fps)));
}

double clipEffectiveSourceFps(double probedFps, double fallbackFps)
{
    return (probedFps > 0.0) ? probedFps : qMax(1.0, fallbackFps);
}

quint64 sourceFrameIndexForCallCount()
{
    return gSourceFrameIndexForCalls.load(std::memory_order_relaxed);
}

bool hasTranslucentPixel(const QImage &image)
{
    if (image.isNull() || !image.hasAlphaChannel())
        return false;
    const QImage rgba = withByteAlpha(image);
    const int width = rgba.width();
    for (int y = 0; y < rgba.height(); ++y) {
        const uchar *line = rgba.constScanLine(y);
        int x = 0;
#if Q_BYTE_ORDER == Q_LITTLE_ENDIAN
        // Two pixels at a time: bytes 3 and 7 are the alphas.
        constexpr quint64 kAlphaPair = 0xFF000000FF000000ULL;
        for (; x + 1 < width; x += 2) {
            quint64 pair;
            std::memcpy(&pair, line + 4 * x, sizeof(pair));
            if ((pair & kAlphaPair) != kAlphaPair)
                return true;
        }
#endif
        for (; x < width; ++x) {
            if (line[4 * x + 3] != 255)
                return true;
        }
    }
    return false;
}

QImage clampAlphaToInput(const QImage &input, QImage output)
{
    if (output.isNull() || input.size() != output.size() || !input.hasAlphaChannel())
        return output;
    const QImage in = withByteAlpha(input);
    if (!hasTranslucentPixel(in))
        return output;

    gClampAlphaCalls.fetch_add(1, std::memory_order_relaxed);
    if (output.format() != QImage::Format_RGBA8888)
        output = output.convertToFormat(QImage::Format_RGBA8888);
    uchar *const dstBits = output.bits(); // detach before the workers start
    if (output.isNull())
        return output;
    const uchar *const srcBits = in.constBits();
    const qsizetype dstBpl = output.bytesPerLine();
    const qsizetype srcBpl = in.bytesPerLine();
    const int width = output.width();
    videoeffect::parallelRows(output.height(), 16, [&](int yStart, int yEnd) {
        for (int y = yStart; y < yEnd; ++y) {
            uchar *dst = dstBits + y * dstBpl;
            const uchar *src = srcBits + y * srcBpl;
            for (int x = 0; x < width; ++x)
                dst[4 * x + 3] = std::min(dst[4 * x + 3], src[4 * x + 3]);
        }
    });
    return output;
}

quint64 clampAlphaCallCountForTest()
{
    return gClampAlphaCalls.load(std::memory_order_relaxed);
}

bool effectMovesPixels(VideoEffectType type)
{
    switch (type) {
    case VideoEffectType::DisplacementMap:
    case VideoEffectType::WaveWarp:
    case VideoEffectType::Ripple:
    case VideoEffectType::Bulge:
    case VideoEffectType::Twirl:
    case VideoEffectType::Mirror:
    case VideoEffectType::PolarCoordinates:
    case VideoEffectType::MotionTile:
    case VideoEffectType::CornerPinSimple:
    case VideoEffectType::Echo:
    case VideoEffectType::LensDistortion:
    case VideoEffectType::RollingShutterRepair:
    case VideoEffectType::Flip:
    case VideoEffectType::RGBSplit:
    case VideoEffectType::GlitchVHS:
    case VideoEffectType::WarpWave:
    case VideoEffectType::WarpRipple:
    case VideoEffectType::WarpSpherize:
    case VideoEffectType::WarpFisheye:
    case VideoEffectType::WarpPinch:
        return true;
    default:
        return false;
    }
}

bool effectCarriesAlpha(VideoEffectType type)
{
    switch (type) {
    // Geometric: output alpha is the input alpha moved like RGB.
    case VideoEffectType::DisplacementMap:
    case VideoEffectType::WaveWarp:
    case VideoEffectType::Ripple:
    case VideoEffectType::Bulge:
    case VideoEffectType::Twirl:
    case VideoEffectType::Mirror:
    case VideoEffectType::PolarCoordinates:
    case VideoEffectType::MotionTile:
    case VideoEffectType::CornerPinSimple:
    case VideoEffectType::LensDistortion:
    case VideoEffectType::Flip:
    case VideoEffectType::RGBSplit:
    case VideoEffectType::GlitchVHS:
    case VideoEffectType::WarpWave:
    case VideoEffectType::WarpRipple:
    case VideoEffectType::WarpSpherize:
    case VideoEffectType::WarpFisheye:
    case VideoEffectType::WarpPinch:
    // Single-frame identity: the input alpha is returned untouched.
    case VideoEffectType::Echo:
    case VideoEffectType::RollingShutterRepair:
        return true;
    default:
        return false;
    }
}

} // namespace roto
