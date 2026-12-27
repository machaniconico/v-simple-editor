#include "playback/PlaybackSwsBuffer.h"
#include <QDebug>
#include <QScopeGuard>
#include <future>

#ifdef QT_WIDGETS_LIB
#include "../VideoPlayer.h"
#include "../GLPreview.h"
#include "../libavcore/Encode.h"
#include <QScopedValueRollback>
#include <QTemporaryDir>
#include <QTimer>
#endif

#define CHECK_PREVIEW(expr) do { if (!(expr)) { \
    qCritical() << "playback-perf-preview failed at" << __LINE__ << #expr; return 1; \
} } while (false)

namespace {
int checkConversions(playback::PlaybackSwsBuffer &buffer, SwsContext *&ctx, int seed)
{
    AVFrame src{};
    src.width = 128;
    src.height = 72;
    src.format = AV_PIX_FMT_RGB24;
    CHECK_PREVIEW(av_image_alloc(src.data, src.linesize, src.width, src.height,
                                 AV_PIX_FMT_RGB24, 64) > 0);
    auto release = qScopeGuard([&] { av_freep(&src.data[0]); });
    SwsContext *reference = nullptr;
    auto freeReference = qScopeGuard([&] { sws_freeContext(reference); });
    QImage first, saved;
    for (auto format : {AV_PIX_FMT_RGB24, AV_PIX_FMT_RGBA, AV_PIX_FMT_RGBA64LE}) {
        for (QSize size : {QSize(128,72), QSize(65,37), QSize(32,18)}) {
            const auto before = buffer.allocCount();
            reference = sws_getCachedContext(reference, src.width, src.height, AV_PIX_FMT_RGB24,
                size.width(), size.height(), format, SWS_BILINEAR, nullptr, nullptr, nullptr);
            CHECK_PREVIEW(reference);
            const int bytes = av_image_get_linesize(format, size.width(), 0);
            QImage second, savedSecond;
            const uchar *reusable = nullptr;
            for (int n = 0; n < 120; ++n) {
                for (int y = 0; y < src.height; ++y)
                    for (int x = 0; x < src.width * 3; ++x)
                        src.data[0][y * src.linesize[0] + x] = uint8_t(x + y * 5 + seed + n);
                uint8_t *tmp[4] = {};
                int stride[4] = {};
                CHECK_PREVIEW(av_image_alloc(tmp, stride, size.width(), size.height(), format, 64) > 0);
                auto freeTmp = qScopeGuard([&] { av_freep(&tmp[0]); });
                CHECK_PREVIEW(sws_scale(reference, src.data, src.linesize, 0, src.height,
                                        tmp, stride) == size.height());
                const auto image = buffer.scaleFrameToQImagePadded(ctx, &src, size, format);
                CHECK_PREVIEW(image.size() == size && image.format() ==
                    (format == AV_PIX_FMT_RGB24 ? QImage::Format_RGB888 :
                     format == AV_PIX_FMT_RGBA ? QImage::Format_RGBA8888 : QImage::Format_RGBA64));
                for (int y = 0; y < size.height(); ++y)
                    CHECK_PREVIEW(!std::memcmp(image.constScanLine(y), tmp[0] + y * stride[0], bytes));
                if (n == 0) {
                    first = image;
                    saved = image.copy();
                } else if (n == 1) {
                    second = image;
                    savedSecond = image.copy();
                } else if (n == 3) {
                    CHECK_PREVIEW(second == savedSecond);
                    reusable = second.constBits();
                    second = {};
                } else if (n >= 4) {
                    CHECK_PREVIEW(image.constBits() == reusable);
                }
            }
            CHECK_PREVIEW(first == saved && buffer.allocCount() == before + 1);
        }
    }
    CHECK_PREVIEW(buffer.scaleFrameToQImagePadded(ctx, &src, {}, AV_PIX_FMT_RGB24).isNull());
    src.linesize[0] = 1;
    CHECK_PREVIEW(buffer.scaleFrameToQImagePadded(ctx, &src, {64,36}, AV_PIX_FMT_RGB24).isNull());
    buffer.reset();
    CHECK_PREVIEW(first == saved);
    return 0;
}
} // namespace

int runPlaybackPerfPreviewSelftest()
{
    auto worker = [](int seed) {
#ifdef QT_WIDGETS_LIB
        VideoPlayer::TrackDecoder decoder;
        auto cleanup = qScopeGuard([&] { sws_freeContext(decoder.swsCtx); });
        return checkConversions(decoder.swsBuffer, decoder.swsCtx, seed);
#else
        playback::PlaybackSwsBuffer buffer;
        SwsContext *ctx = nullptr;
        auto cleanup = qScopeGuard([&] { sws_freeContext(ctx); });
        return checkConversions(buffer, ctx, seed);
#endif
    };
    auto a = std::async(std::launch::async, worker, 7);
    auto b = std::async(std::launch::async, worker, 101);
    CHECK_PREVIEW(a.get() == 0 && b.get() == 0);
    qInfo() << "playback-perf-preview Sws PASS";

#ifdef QT_WIDGETS_LIB
    QTemporaryDir dir;
    CHECK_PREVIEW(dir.isValid());
    PlaybackEntry entry;
    entry.filePath = dir.filePath("preview.mkv");
    entry.clipOut = entry.timelineEnd = 6;
    entry.sourceClipIndex = 0;
    libavcore::EncodeRequest request;
    request.outputPath = entry.filePath.toStdString();
    request.videoCodecName = "ffv1";
    request.width = 128;
    request.height = 72;
    request.fps = 25;
    libavcore::FrameEncoder encoder;
    CHECK_PREVIEW(!encoder.open(request));
    QImage pattern(128, 72, QImage::Format_RGBA8888);
    for (int i = 0; i < 150; ++i) {
        pattern.fill(QColor(i, 128, 255-i));
        pattern.setPixelColor(i % 128, 35, Qt::white);
        CHECK_PREVIEW(encoder.pushFrame(pattern, i));
    }
    CHECK_PREVIEW(!encoder.finalize());

    const bool baseDisabled = qEnvironmentVariableIntValue("VEDITOR_CANVAS_PROXY_DISABLE") != 0;
    const int oldProxy = VideoPlayer::exchangeProxyForTest(baseDisabled ? 1 : 2);
    auto restore = qScopeGuard([&] { VideoPlayer::exchangeProxyForTest(oldProxy); });
    VideoPlayer p;
    p.setProjectOutputSize(pattern.size());
    PlaybackEntry overlay = entry;
    overlay.sourceTrack = 1;
    overlay.timelineStart = 4.84;
    overlay.clipOut = 1.16;
    p.setSequence({entry, overlay});
    CHECK_PREVIEW(p.seekToTimelineUs(0, true));
    p.m_stats = std::make_unique<playback::PlaybackStatsTracker>();
    p.m_adaptivePreviewEnabled = true;
    QScopedValueRollback<AudioMixer *> noDevice(p.m_mixer, nullptr);
    p.play();
    auto *gl = p.glPreview();
    gl->setVideoSourceTransform(1.25, 0.1, 0.2);
    gl->setVideoContentInset(0.5, 0.75);
    int frames = 0, submissions = 0;
    QObject::connect(&p, &VideoPlayer::frameComposited, &p, [&] { ++frames; });
    QObject::connect(&p, &VideoPlayer::aboutToDisplayGlFrame, &p, [&](qint64) { ++submissions; });
    QImage held, saved;
    for (int i = 1; i <= 120; ++i) {
        p.m_playbackTimer->stop();
        CHECK_PREVIEW(p.m_deadline.consume(p.m_timerToken));
        p.m_lastTickRenderMs = 0;
        p.handlePlaybackTick();
        CHECK_PREVIEW(frames == i && submissions == i && p.m_lastPresentedTimelineUs == i * 40000);
        CHECK_PREVIEW(p.m_perfTick.path == VideoPlayer::PerfPath::Direct);
        CHECK_PREVIEW(p.m_canvasBase.isNull() && p.m_canvasSpare.isNull());
        CHECK_PREVIEW(gl->compositeBakedMode() && gl->m_contentInsetFw == 1 && gl->m_contentInsetFh == 1);
        CHECK_PREVIEW(gl->videoSourceScale() == 1.25);
        CHECK_PREVIEW(gl->m_currentFrame.format() == QImage::Format_RGB888);
        VideoPlayer::DecodedLayer layer;
        layer.rgb = p.m_lastV1RawFrame;
        QImage baseline(baseDisabled ? pattern.size() : QSize(64,36), QImage::Format_ARGB32_Premultiplied);
        baseline.fill(Qt::black);
        p.composeMultiTrackFrameInto(baseline, {layer});
        CHECK_PREVIEW(gl->m_currentFrame.convertToFormat(baseline.format()) == baseline);
        if (i == 1) {
            held = gl->m_currentFrame;
            saved = held.copy();
        }
    }
    CHECK_PREVIEW(held == saved && p.m_frameCache.stats().count == 0);
    // The next decode crosses into V2. The following tick can prefetch it.
    for (int i = 121; i <= 122; ++i) {
        p.m_playbackTimer->stop();
        CHECK_PREVIEW(p.m_deadline.consume(p.m_timerToken));
        p.handlePlaybackTick();
        CHECK_PREVIEW(frames == i && submissions == i && p.m_perfTick.path != VideoPlayer::PerfPath::Direct);
    }
    auto *pool = p.acquireDecoderForClip(overlay);
    CHECK_PREVIEW(pool && pool->swsBuffer.allocCount() == 1 && !pool->lastFrameRgb.isNull());
    const auto poolFrame = pool->lastFrameRgb;
    const auto poolCopy = poolFrame.copy();
    p.m_playbackTimer->stop();
    p.m_adaptiveCanvasDivisor = baseDisabled ? 2 : 1;
    const QSize full(3840,2160), half(1920,1080);
    p.setProjectOutputSize(full);
    using Mode = VideoPlayer::SeekDisplayMode;
    using Purpose = VideoPlayer::DisplayPurpose;
    QSet<const uchar *> surfaces;
    for (int i = 0; i < 8; ++i) {
        p.displaySeekFrameConformed(p.m_lastV1RawFrame, i * 40000, Mode::Default, Purpose::Playback);
        CHECK_PREVIEW(p.m_currentFrameImage.size() == half && p.m_canvasBase.size() == half);
        surfaces.insert(p.m_canvasBase.constBits());
    }
    CHECK_PREVIEW(surfaces.size() <= 2);
    p.displaySeekFrameConformed(p.m_lastV1RawFrame, 0, Mode::Timeline, Purpose::Seek);
    CHECK_PREVIEW(p.m_currentFrameImage.size() == full && !gl->compositeBakedMode());
    p.pause();
    CHECK_PREVIEW(p.seekToTimelineUs(0, true) && p.m_currentFrameImage.size() == full);
    CHECK_PREVIEW(p.tryPromotePoolDecoderTo(1));
    CHECK_PREVIEW(!p.m_evictionGracePool.isEmpty());
    const auto before = p.m_swsBuffer.allocCount();
    p.m_activeEntry = 1;
    CHECK_PREVIEW(p.decodeNextFrame(true));
    CHECK_PREVIEW(p.m_swsBuffer.allocCount() == before + 1);
    for (int i = 0; i < 4; ++i)
        p.tickEvictionGracePool();
    CHECK_PREVIEW(p.m_evictionGracePool.isEmpty() && poolFrame == poolCopy && held == saved);
    qInfo() << "playback-perf-preview playback PASS";
#endif
    return 0;
}
