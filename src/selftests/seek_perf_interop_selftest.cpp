#include "SelftestGate.h"
#include "../VideoPlayer.h"
#include "../GLPreview.h"
#include "../CredentialDialog.h"
#include "../MainWindow.h"
#include "../Timeline.h"
#include "../TimelineFrameRenderer.h"
#include "../ShapeLayer.h"
#include <cerrno>
#include <QApplication>
#include <QCheckBox>
#include <QDockWidget>
#include <QFile>
#include <QScopeGuard>
#include <QScopedValueRollback>
#include <QTemporaryDir>
#include <algorithm>
#include <array>
#include <atomic>
#include <thread>
extern "C" {
#include <libavutil/pixdesc.h>
}

// Uses the same Matroska writer and encoder cleanup as d3d11-interop-blit.
bool writeSeekFixture(const QString &path, bool av1);

namespace {
struct Env {
    const char *key;
    QByteArray saved;
    Env(const char *k, const char *value) : key(k), saved(qgetenv(k)) {
        if (value) qputenv(key, value);
        else qunsetenv(key);
    }
    ~Env() {
        if (saved.isNull()) qunsetenv(key);
        else qputenv(key, saved);
    }
};

#define CHECK_SEEK(expr) do { if (!(expr)) { qWarning() << "[seek-perf]" << __LINE__ << #expr; return false; } } while (false)

using Sample = VideoPlayer::SeekPerfSample;

bool cpu(const Sample &s)
{
    return s.result == "ok" && s.route == "cpu" && !s.interopUsed && s.conversions == 1
        && s.imageNs >= 0 && s.displayNs >= 0 && s.seekCalls == 1 && s.frames > 0
        && s.decodeNs >= 0 && s.seekNs >= 0
        && s.totalNs >= s.imageNs + s.displayNs + s.decodeNs + s.seekNs;
}

bool same(const QImage &a, const QImage &b)
{
    return !a.isNull() && a.format() == b.format() && a.size() == b.size() && a == b;
}
}

struct SeekPerfProbe {
    using Stats = GLPreview::InteropStats;
    using Fault = GLPreview::InteropFault;

    static Sample request(VideoPlayer &p, int ms, bool precise = true)
    {
        if (precise) p.seek(ms);
        else p.previewSeek(ms);
        p.m_seekTimer->stop();
        p.performPendingSeek();
        return p.lastSeekPerf();
    }

    static bool portable(const QString &path, const QString &other, int gate, bool async)
    {
        Env mode("VEDITOR_V1_ASYNC_DECODE", async ? "1" : "0");
        VideoPlayer::V1TestOptions options;
        options.manualTimers = options.forceSoftware = true;
        bool fail = false, drain = false;
        int calls = 0;
        options.seekFrame = [&](AVFormatContext *f, int stream, std::int64_t ts, int flags) {
            ++calls;
            return fail ? AVERROR(EIO) : av_seek_frame(f, stream, ts, flags);
        };
        options.readFrame = [&](AVFormatContext *f, AVPacket *packet) {
            return drain && calls == 1 ? AVERROR_EOF : av_read_frame(f, packet);
        };
        Stats stats;
        VideoPlayer p(nullptr, options);
        p.setGLAcceleration(false);
        p.glPreview()->m_probe = &stats;
        p.loadFile(path);
        CHECK_SEEK(p.m_codecCtx && p.m_v1Enabled == async && !p.lastSeekPerf().requestId);
        if (gate == 8) {
            const auto s = request(p, 6101);
            return cpu(s) && !s.transfers && !stats.blits && !stats.uploads && !stats.opens
                && !p.currentPreviewPixels().isNull() && p.m_v1Pump.download;
        }
        if (gate == 1) {
            quint64 id = 0;
            for (int ms : {4100, 6100, 7900, 6101, 4100}) {
                const auto a = request(p, ms, false);
                const auto b = request(p, ms);
                CHECK_SEEK(cpu(a) && cpu(b) && !a.precise && b.precise && !b.timeline);
                CHECK_SEEK(a.requestId == ++id && b.requestId == ++id);
                CHECK_SEEK(a.requestedUs == ms * 1000 && b.sourceUs == a.requestedUs);
                CHECK_SEEK(a.frames == 1 && a.decodedUs == 4000000 && !a.transfers);
                CHECK_SEEK(b.decodedUs == (ms == 6101 ? 6133000 : ms * 1000));
                CHECK_SEEK(b.frames >= (ms >= 6100 ? 60 : 3) && p.m_currentPositionUs == b.sourceUs);
            }
            if (async) {
                drain = true;
                calls = 0;
                const auto tail = request(p, 10000);
                CHECK_SEEK(tail.eofRetry && tail.seekCalls == 2 && tail.result == "ok"
                    && tail.decodedUs == 9967000 && tail.frames > 0 && !tail.interopUsed);
                fail = true;
                const auto bad = request(p, 1234);
                CHECK_SEEK(bad.result == "failed" && bad.seekCalls == 1 && bad.seekNs >= 0
                    && !bad.frames && bad.decodeNs < 0 && bad.displayNs < 0 && bad.imageNs < 0
                    && bad.decodedUs == AV_NOPTS_VALUE && !p.hasCurrentInteropFrame());
            }
            return true;
        }

        // Compare each request with the maintenance seek (no sample, no opt-in).
        const auto parity = [&](int ms) {
            const auto s = request(p, ms);
            const auto image = p.currentPreviewPixels();
            if (!cpu(s) || !p.seekToTimelineUs(ms * 1000, true)) return false;
            return same(image, p.currentPreviewPixels()) && p.lastSeekPerf().requestId == s.requestId
                && p.m_lastDecodedFramePtsUs == s.decodedUs;
        };
        PlaybackEntry e;
        e.filePath = path;
        e.timelineEnd = e.clipOut = 4.;
        p.setSequence({e});
        CHECK_SEEK(parity(1234));
        PlaybackEntry top = e;
        top.sourceTrack = 1;
        p.setSequence({e, top});
        CHECK_SEEK(parity(1100));
        e.fitContain = true;
        e.videoScale = .75;
        p.setSequence({e});
        CHECK_SEEK(parity(1200));
        ColorCorrection cc;
        cc.brightness = 10;
        p.setColorCorrection(cc);
        EnhancedTextOverlay title;
        title.text = "seek";
        p.setTextOverlays({title});
        VideoEffect fx;
        fx.type = VideoEffectType::Sepia;
        p.setPreviewEffects({fx});
        CHECK_SEEK(parity(900));
        p.setTextOverlays({});
        p.setColorCorrection({});
        p.setPreviewEffects({});
        e.fitContain = false;
        e.videoScale = 1;
        p.setSequence({e}, {true});
        CHECK_SEEK(parity(1450));
        p.setSequence({e}, {false});
        speedramp::SpeedRamp ramp;
        ramp.keyframes = {{0, .5}, {2000000, 1.5}};
        p.setSpeedRamps({ramp});
        CHECK_SEEK(parity(1500));
        p.setSpeedRamps({});
        auto next = e;
        next.filePath = other;
        next.timelineStart = 5;
        next.timelineEnd = 9;
        p.setSequence({e, next});
        const auto gap = request(p, 4500);
        CHECK_SEEK(gap.route == "gap" && !gap.frames && p.currentPreviewPixels().isNull());
        // A gap primes the following decoder. Return to V1 before testing suppression.
        CHECK_SEEK(cpu(request(p, 1200)) && p.m_loadedFilePath == path);
        const auto skipped = request(p, 6100, false);
        CHECK_SEEK(skipped.result == "suppressed" && !skipped.seekCalls && skipped.seekNs < 0
            && skipped.decodedUs == AV_NOPTS_VALUE && !skipped.frames);
        auto *warm = p.acquireDecoderForClip(next);
        CHECK_SEEK(warm);
        auto *expectedCodec = warm->codecCtx;
        p.m_interopRejectedForDecoder = true;
        const auto switched = request(p, 6100);
        CHECK_SEEK(!p.m_interopRejectedForDecoder && p.m_codecCtx == expectedCodec);
        return cpu(switched) && switched.fileSwitch && switched.timeline
            && qAbs(switched.sourceUs - 1100000) <= 1 && p.m_loadedFilePath == other;
    }

    static bool canonical(const QString &path)
    {
        Timeline timeline;
        VideoPlayer::V1TestOptions options;
        options.manualTimers = options.forceSoftware = true;
        VideoPlayer p(nullptr, options);
        p.setGLAcceleration(false);
        p.setCanvasSize(320, 192);
        p.glPreview()->setTimeline(&timeline);
        ClipInfo base;
        base.filePath = path;
        base.duration = base.outPoint = 4.;
        TimelineSequence child;
        child.id = child.name = QStringLiteral("child");
        child.videoTracks = {{base}};
        child.audioTracks = {{}};
        TimelineSequence root;
        root.id = root.name = QStringLiteral("parent");
        root.audioTracks = {{}};
        ClipInfo nested = base;
        nested.filePath = timeline_nesting::sequenceClipFilePath(child.id);
        nested.sequenceRefId = child.id;
        root.videoTracks = {{nested}};
        timeline.setSequences({root, child}, root.id);
        const auto check = [&] {
            p.setSequence(timeline.computePlaybackSequence());
            for (int ms : {500, 900, 600}) {
                const auto before = tlrender::renderFrameAt(&timeline, ms * 1000, QSize(320, 192));
                const auto s = request(p, ms);
                CHECK_SEEK(s.route == "nested" && s.result == "ok" && !s.interopUsed);
                const auto image = p.currentPreviewPixels();
                CHECK_SEEK(p.seekToTimelineUs(ms * 1000, true) && same(image, p.currentPreviewPixels()));
                CHECK_SEEK(same(before, tlrender::renderFrameAt(&timeline, ms * 1000, QSize(320, 192))));
            }
            return true;
        };
        CHECK_SEEK(check());
        Shape square;
        square.type = ShapeType::Rectangle;
        square.properties.size = QSizeF(32, 32);
        square.position = QPointF(60, 60);
        square.fill.enabled = true;
        ClipInfo shape;
        shape.duration = shape.outPoint = 4.;
        shape.shapes = {square};
        timeline.restoreFromProject(QVector<QVector<ClipInfo>>{{base}, {shape}},
                                    QVector<QVector<ClipInfo>>{}, 0., -1., -1., 100);
        return check();
    }

    static bool av1(const QString &path, bool hardware, bool strict)
    {
        if (path.isEmpty()) {
            qInfo() << "[seek-perf] AV1 fixture unavailable, skipping media check";
            return true;
        }
        Env enable("VEDITOR_AV1_HW_DECODE", hardware ? "1" : "0");
        VideoPlayer::V1TestOptions options;
        options.manualTimers = true;
        VideoPlayer p(nullptr, options);
        if (hardware) {
            p.resize(640, 480);
            p.show();
            QApplication::processEvents();
        } else p.setGLAcceleration(false);
        p.loadFile(path);
        CHECK_SEEK(p.m_codecCtx && p.m_codecCtx->codec_id == AV_CODEC_ID_AV1);
        const QByteArray decoder = p.m_codecCtx->codec->name;
        const auto s = request(p, 400);
        PlaybackEntry entry;
        entry.filePath = path;
        auto *pool = p.openTrackDecoder(entry);
        CHECK_SEEK(pool);
        const auto cleanup = qScopeGuard([&] { p.closeTrackDecoder(pool); delete pool; });
        CHECK_SEEK(decoder == pool->codecCtx->codec->name && p.m_hwPixFmt == pool->hwPixFmt);
        if (p.m_hwPixFmt == AV_PIX_FMT_D3D11) {
            CHECK_SEEK(hardware && decoder == "av1" && s.interopUsed
                && !s.transfers && !s.conversions && !p.glPreview()->grabFramebuffer().isNull());
        } else {
            CHECK_SEEK(!hardware || !strict);
            CHECK_SEEK(cpu(s) && !s.transfers && !p.m_codecCtx->hw_device_ctx
                && !pool->codecCtx->hw_device_ctx && p.m_hwPixFmt == AV_PIX_FMT_NONE);
            const auto *software = avcodec_find_decoder_by_name("libdav1d");
            if (!software) software = avcodec_find_decoder_by_name("libaom-av1");
            if (!software) software = avcodec_find_decoder(AV_CODEC_ID_AV1);
            CHECK_SEEK(software && decoder == software->name);
        }
        return true;
    }

    static bool window(const QString &path)
    {
        MainWindow w;
        auto &p = *w.m_player;
        auto &gl = *p.glPreview();
        // A saved preview size cap would force CPU presentation.
        p.setPreviewMaxLongSide(0);
        w.hideWelcomeScreen();
        // Saved dock layouts can restore either dock and force CPU presentation.
        if (auto *scopesDock = w.findChild<QDockWidget *>(QStringLiteral("LumetriScopesDock"))) {
            scopesDock->hide();
        }
        p.setScopesVisible(false);
        auto *library = w.m_effectLibraryPanel;
        CHECK_SEEK(library && !library->previewEnabled());
        library->hide();
        w.show();
        QApplication::processEvents();
        CHECK_SEEK(!gl.grabFramebuffer().isNull());
        CHECK_SEEK(gl.isInteropAvailable());
        ClipInfo clip;
        clip.filePath = path;
        clip.duration = clip.outPoint = 10;
        w.m_timeline->restoreFromProject(QVector<QVector<ClipInfo>>{{clip}},
                                         QVector<QVector<ClipInfo>>{}, 0., -1., -1., 100);
        p.setSequence(w.m_timeline->computePlaybackSequence());
        QApplication::processEvents();
        if (p.isPlaying() || p.hasPendingPlayStart()) p.pause();
        CHECK_SEEK(!p.isPlaying() && !library->isVisible()
            && p.m_specialCompositeProvider && !w.specialPreviewNeedsCpu(6100000));
        QStringList vetoes;
        QScopedValueRollback<QStringList *> capture(p.m_seekInteropVetoes, &vetoes);
        const auto sample = request(p, 6100);
        if (!sample.interopUsed) {
            qWarning() << "[seek-perf] MainWindow interop fallback" << sample.route
                       << sample.result << "requestedUs" << sample.requestedUs
                       << "decodedUs" << sample.decodedUs << "vetoes" << vetoes;
        }
        CHECK_SEEK(sample.timeline && sample.interopUsed && !gl.grabFramebuffer().isNull());

        library->show();
        library->raise();
        QApplication::processEvents();
        CHECK_SEEK(library->isVisible() && !library->previewEnabled() && !p.isPlaying());
        CHECK_SEEK(!p.m_rawFrameStale && !library->m_thumbnailSource.isNull()
            && library->m_thumbnailSource.cacheKey() == p.currentPreviewPixels().cacheKey());

        int compositedCount = 0;
        QImage compositedFrame;
        QObject scopesProbe;
        const auto connection = QObject::connect(&p, &VideoPlayer::frameComposited,
            &scopesProbe, [&](const QImage &frame) {
                ++compositedCount;
                compositedFrame = frame;
            });
        p.setScopesVisible(true);
        CHECK_SEEK(compositedCount == 1 && !compositedFrame.isNull()
            && compositedFrame.cacheKey() == p.m_currentFrameImage.cacheKey());
        p.setScopesVisible(false);
        QObject::disconnect(connection);

        const auto checkLibrarySeek = [&](int ms, bool timeline) {
            vetoes.clear();
            const QImage previousSource = library->m_thumbnailSource;
            const auto s = request(p, ms);
            CHECK_SEEK(cpu(s) && s.timeline == timeline && s.transfers == 1);
            CHECK_SEEK(vetoes.contains(QStringLiteral("m_specialNeedsCpu && m_specialNeedsCpu(timelineUs)")));
            const auto &source = library->m_thumbnailSource;
            CHECK_SEEK(!source.isNull() && source.cacheKey() != previousSource.cacheKey()
                && source.cacheKey() == p.m_currentFrameImage.cacheKey());
            return true;
        };

        CHECK_SEEK(checkLibrarySeek(4100, true));

        // A hidden dock isolates the preview veto from the paused visibility veto.
        library->hide();
        library->m_preview->setChecked(true);
        CHECK_SEEK(!library->isVisible() && library->previewEnabled());
        CHECK_SEEK(checkLibrarySeek(6100, true));

        p.setSequence({});
        p.loadFile(path);
        CHECK_SEEK(!p.hasActiveSequence() && !p.isPlaying());
        return checkLibrarySeek(4100, false);
    }

    static bool patches(GLPreview &gl, const QImage &actual, const QImage &reference,
                        int tolerance = 3)
    {
        if (actual.isNull() || actual.size() != reference.size()) return false;
        const auto canvas = gl.canvasFrameRect();
        const double dpr = gl.devicePixelRatioF();
        const auto edge = actual.pixelColor(qRound(canvas.center().x() * dpr),
                                            qRound(canvas.top() * dpr - .5));
        CHECK_SEEK(edge.red() >= 200 && edge.green() >= 150 && edge.green() <= 215 && edge.blue() <= 45);
        const auto maxRgbDelta = [](QColor a, QColor b) {
            return std::max({qAbs(a.red() - b.red()), qAbs(a.green() - b.green()),
                             qAbs(a.blue() - b.blue())});
        };
        int checked = 0;
        for (int y = 1; y < 10; ++y) {
            for (int x = 1; x < 16; ++x) {
                const QPoint pt(qRound((canvas.left() + x * canvas.width()/16.) * dpr),
                                qRound((canvas.top() + y * canvas.height()/10.) * dpr));
                const auto color = reference.pixelColor(pt);
                // Compare flat patch interiors, excluding chroma edges and labels.
                if (maxRgbDelta(color, reference.pixelColor(pt + QPoint(2, 2))) > 2
                    || maxRgbDelta(color, reference.pixelColor(pt - QPoint(2, 2))) > 2) continue;
                const auto pixel = actual.pixelColor(pt);
                const int maxDelta = maxRgbDelta(pixel, color);
                if (maxDelta > tolerance) {
                    qWarning() << "[seek-perf] color patch mismatch at" << pt
                               << "actual RGB" << pixel.red() << pixel.green() << pixel.blue()
                               << "reference RGB" << color.red() << color.green() << color.blue()
                               << "maxDelta" << maxDelta << "tolerance" << tolerance;
                    return false;
                }
                ++checked;
            }
        }
        return checked >= 8;
    }

    static bool benchmark(VideoPlayer &p)
    {
        // Pair routes on the same warm decoder. Draw outside the measured request.
        for (bool precise : {false, true}) {
            std::array<qint64, 30> selected{};
            for (bool gpu : {false, true}) {
                Env route("VEDITOR_D3D11_INTEROP", gpu ? "1" : "0");
                std::array<double, 30> total{}, decode{}, display{};
                for (int i = 0; i < 30; ++i) {
                    const int offset = i % 2 ? 29 - i / 2 : i / 2;
                    const auto s = request(p, 4100 + offset * 130, precise);
                    CHECK_SEEK(s.result == "ok" && s.interopUsed == gpu && s.decodeNs >= 0);
                    CHECK_SEEK(s.transfers == int(!gpu) && s.conversions == int(!gpu));
                    if (gpu) CHECK_SEEK(s.decodedUs == selected[i]);
                    else selected[i] = s.decodedUs;
                    total[i] = s.totalNs / 1e6;
                    decode[i] = s.decodeNs / 1e6;
                    display[i] = s.displayNs / 1e6;
                    CHECK_SEEK(!p.glPreview()->grabFramebuffer().isNull());
                }
                for (auto *series : {&total, &decode, &display}) std::sort(series->begin(), series->end());
                qInfo() << "[seek-summary]" << (precise ? "commit" : "preview") << (gpu ? "D3D11" : "CPU")
                        << "n=30 p50/p95 ms total" << total[14] << total[28]
                        << "decode" << decode[14] << decode[28] << "display" << display[14] << display[28];
            }
        }
        return true;
    }

    static bool native(const QString &path, const QString &ten, int gate, bool async, bool strict)
    {
        Env mode("VEDITOR_V1_ASYNC_DECODE", async ? "1" : "0");
        const int oldProxy = VideoPlayer::exchangeProxyForTest(1);
        const auto restore = qScopeGuard([&] { VideoPlayer::exchangeProxyForTest(oldProxy); });
        Stats stats;
        std::atomic_int transfers{0};
        std::atomic_bool failTransfer{false}, reject{false};
        VideoPlayer::V1TestOptions options;
        options.manualTimers = true;
        options.observe = [&](const auto &e) {
            if (e.point == VideoPlayer::V1TestPoint::BeforeTransfer) ++transfers;
        };
        options.transferFrame = [&](AVFrame *dst, const AVFrame *src, int flags) {
            return failTransfer.exchange(false) ? AVERROR(EIO) : av_hwframe_transfer_data(dst, src, flags);
        };
        options.receiveFrame = [&](AVCodecContext *c, AVFrame *f) {
            const int result = avcodec_receive_frame(c, f);
            if (!result && reject) f->crop_left = 2;
            return result;
        };
        VideoPlayer p(nullptr, options);
        auto &gl = *p.glPreview();
        gl.m_probe = &stats;
        gl.enablePerfHud();
        p.resize(800, 640);
        p.show();
        QApplication::processEvents();
        p.loadFile(path);
        gl.grabFramebuffer();
        CHECK_SEEK(p.m_v1Enabled == async && gl.isInteropAvailable() && p.m_codecCtx);
        CHECK_SEEK(p.m_frame && p.m_frame->format == AV_PIX_FMT_D3D11);
        const auto surface = [&] {
            auto *f = p.m_frame;
            if (!f || !f->hw_frames_ctx || !f->hw_frames_ctx->data) return AV_PIX_FMT_NONE;
            return reinterpret_cast<AVHWFramesContext *>(f->hw_frames_ctx->data)->sw_format;
        };
        CHECK_SEEK(surface() == AV_PIX_FMT_NV12);
        gl.makeCurrent();
        const QByteArray renderer(reinterpret_cast<const char *>(gl.glGetString(GL_RENDERER)));
        qInfo() << "[seek-perf] adapter/renderer" << renderer << "driver"
                << reinterpret_cast<const char *>(gl.glGetString(GL_VERSION))
                << p.m_codecCtx->codec->name << av_get_pix_fmt_name(surface())
                << p.m_frame->width << p.m_frame->height;
        gl.doneCurrent();
        if (strict) CHECK_SEEK(renderer.contains("5090"));
        QImage ref, raw;
        qint64 pts = 0;
        const auto reference = [&](int ms, bool precise) {
            Env off("VEDITOR_D3D11_INTEROP", "0");
            const auto s = request(p, ms, precise);
            ref = gl.grabFramebuffer();
            raw = p.m_lastV1RawFrame;
            pts = s.decodedUs;
            return cpu(s) && s.transfers == 1 && !raw.isNull() && !ref.isNull();
        };
        const auto fast = [&](int ms, bool precise) {
            const int uploads = stats.uploads, blits = stats.blits, draws = stats.draws;
            const int count = transfers.load();
            const auto serial = gl.m_submissionSerial;
            const auto s = request(p, ms, precise);
            CHECK_SEEK(s.interopUsed && s.result == "ok" && s.route == "d3d11"
                && s.transfers == 0 && s.conversions == 0 && s.imageNs < 0 && s.displayNs >= 0);
            CHECK_SEEK(gl.m_submittedFrame.interop && gl.m_submittedFrame.timelineUs == ms * 1000
                && gl.m_submittedFrame.serial == serial + 1 && p.hasCurrentInteropFrame());
            const auto image = gl.grabFramebuffer();
            CHECK_SEEK(stats.draws > draws && stats.blits == blits + 1 && stats.uploads == uploads
                && transfers == count && p.m_v1Pump.download && gl.m_interopVisible);
            gl.consumeVideoSwap();
            return !image.isNull() && gl.m_drawnSubmission.serial == serial + 1
                && gl.m_presentedFrameSeq == serial + 1;
        };
        const auto play = [&] {
            QScopedValueRollback<AudioMixer *> silence(p.m_mixer, nullptr);
            p.m_lastPlayCallTimer.invalidate();
            p.play();
        };
        if (gate == 3) {
            if (strict) {
                CHECK_SEEK(p.m_frame->width == 2560 && p.m_frame->height == 1440);
                CHECK_SEEK(p.m_codecCtx->codec_id == AV_CODEC_ID_HEVC
                           || p.m_codecCtx->codec_id == AV_CODEC_ID_H264);
                if (p.m_codecCtx->codec_id == AV_CODEC_ID_H264)
                    qWarning() << "[seek-perf] H.264 mechanism only, HEVC acceptance pending";
            }
            for (int ms : {4100, 6100, 7900, 6101, 4100}) {
                for (bool precise : {false, true}) {
                    CHECK_SEEK(reference(ms, precise) && fast(ms, precise));
                    CHECK_SEEK(p.lastSeekPerf().decodedUs == pts && patches(gl, gl.grabFramebuffer(), ref));
                    if (strict) CHECK_SEEK(precise ? pts >= ms * 1000 && pts < ms * 1000 + 34000
                                                  : pts == 4000000);
                }
            }
            if (async && qgetenv("VEDITOR_SEEK_PERF_LOG") == "1") CHECK_SEEK(benchmark(p));
            play();
            CHECK_SEEK(p.isPlaying() && fast(6100, false) && fast(6101, true));
            p.pause();
            return fast(7900, false) && fast(7900, true);
        }
        if (gate == 4) {
            CHECK_SEEK(reference(6101, false) && fast(6101, false) && pts != 6101000);
            const auto serial = gl.m_submissionSerial;
            const int before = transfers.load();
            QImage emitted;
            const auto connection = QObject::connect(&p, &VideoPlayer::frameComposited,
                [&](const QImage &frame) { emitted = frame; });
            p.pause();
            QObject::disconnect(connection);
            CHECK_SEEK(same(emitted, raw) && same(p.currentPreviewPixels(), raw)
                && transfers == before + 1 && gl.m_submissionSerial == serial && gl.m_interopVisible);
            p.refreshDisplayedFrame();
            CHECK_SEEK(!gl.m_interopVisible && transfers == before + 1 && same(p.m_lastV1RawFrame, raw));
            {
                CHECK_SEEK(fast(6101, false));
                const QImage materialized = p.currentPreviewPixels();
                CHECK_SEEK(same(materialized, raw));

                int emitCount = 0;
                QImage emitted;
                const auto connection = QObject::connect(&p, &VideoPlayer::frameComposited,
                    [&](const QImage &frame) {
                        ++emitCount;
                        emitted = frame;
                    });
                const auto disconnect = qScopeGuard([&] { QObject::disconnect(connection); });
                p.pause();
                CHECK_SEEK(emitCount == 1 && same(emitted, raw));
                p.pause();
                CHECK_SEEK(emitCount == 1);
            }
            CHECK_SEEK(fast(6101, false) && same(p.currentPreviewPixels(), raw));
            ColorCorrection cc;
            cc.brightness = 10;
            p.setColorCorrection(cc);
            gl.grabFramebuffer();
            QApplication::processEvents();
            CHECK_SEEK(!gl.m_interopVisible && same(p.m_lastV1RawFrame, raw));
            p.setColorCorrection({});
            CHECK_SEEK(fast(6101, false));
            EnhancedTextOverlay title;
            title.text = "seek";
            p.setTextOverlays({title});
            CHECK_SEEK(!gl.m_interopVisible && same(raw, p.m_lastV1RawFrame));
            p.setTextOverlays({});
            CHECK_SEEK(fast(6101, false));
            gl.setVideoSourceTransform(.8, 0, 0);
            gl.grabFramebuffer();
            QApplication::processEvents();
            CHECK_SEEK(!gl.m_interopVisible && same(raw, p.m_lastV1RawFrame));
            gl.resetVideoSourceTransform();
            CHECK_SEEK(fast(6101, false));
            VideoEffect fx;
            fx.type = VideoEffectType::FilmGrain;
            p.setPreviewEffects({fx});
            p.refreshDisplayedFrame();
            return same(p.m_lastV1RawFrame, raw) && !gl.m_interopVisible;
        }
        if (gate == 5) {
            CHECK_SEEK(reference(6101, true));
            for (auto f : {Fault::Setup, Fault::Blit, Fault::Register}) {
                gl.flushInteropCache();
                stats.fault = f;
                const auto s = request(p, 6101);
                CHECK_SEEK(cpu(s) && s.transfers == 1 && s.decodedUs == pts && same(raw, p.m_lastV1RawFrame));
                stats.fault = Fault::None;
                CHECK_SEEK(fast(6101, true));
            }
            failTransfer = true;
            CHECK_SEEK(p.currentPreviewPixels().isNull() && p.m_rawFrameStale);
            CHECK_SEEK(same(p.currentPreviewPixels(), raw));
            stats.fault = Fault::Lock;
            gl.grabFramebuffer();
            stats.fault = Fault::None;
            CHECK_SEEK(fast(4100, false));
            QApplication::processEvents();
            CHECK_SEEK(gl.m_interopVisible && p.m_rawFrameStale);
            for (auto f : {Fault::Lock, Fault::Unlock}) {
                CHECK_SEEK(fast(6101, true));
                if (f == Fault::Lock) p.pause();
                stats.fault = f;
                gl.grabFramebuffer();
                QApplication::processEvents();
                stats.fault = Fault::None;
                CHECK_SEEK(!gl.m_interopVisible && same(p.m_lastV1RawFrame, raw)
                    && p.lastSeekPerf().interopUsed);
            }
            return !gl.isInteropAvailable();
        }
        if (gate == 6) {
            for (auto key : {"VEDITOR_D3D11_INTEROP", "VEDITOR_GL_INTEROP", "VEDITOR_WGL_DX_INTEROP"}) {
                Env off(key, "0");
                CHECK_SEEK(cpu(request(p, 4100)) && !gl.m_interopVisible);
            }
            p.setSpecialCompositeProvider([](qint64) { return QImage{}; });
            CHECK_SEEK(cpu(request(p, 4100)));
            p.setSpecialCompositeProvider({});
            for (int ms : {4100, 6100, 7900, 4100}) CHECK_SEEK(fast(ms, false));
            CHECK_SEEK(fast(6101, true));
            if (async) {
                reject = true;
                CHECK_SEEK(cpu(request(p, 4100, false)) && p.m_interopRejectedForDecoder);
                reject = false;
                play();
                p.driveV1TickForTest(VideoPlayer::V1TestTick::Regular);
                CHECK_SEEK(p.m_v1Epoch && p.waitForV1ReadyForTest(*p.m_v1Epoch, 1, false,
                    std::chrono::milliseconds(2000)));
                p.pause();
                p.loadFile(path);
                CHECK_SEEK(!p.m_interopRejectedForDecoder && fast(4100, false));
            }
            stats.fault = Fault::Blit;
            for (int i = 0; i < 4 && gl.isInteropAvailable(); ++i) CHECK_SEEK(cpu(request(p, 4100)));
            return !gl.isInteropAvailable() && cpu(request(p, 4100));
        }
        CHECK_SEEK(fast(4100, true));
        p.loadFile(ten);
        CHECK_SEEK(surface() == AV_PIX_FMT_P010 && reference(6101, true));
        qInfo() << "[seek-perf] Main10" << p.m_codecCtx->codec->name << av_get_pix_fmt_name(surface())
                << p.m_frame->width << p.m_frame->height;
        for (int i = 0; i < 4; ++i) {
            stats.fault = Fault::Unsupported;
            CHECK_SEEK(cpu(request(p, 6101)) && same(p.m_lastV1RawFrame, raw) && gl.isInteropAvailable());
        }
        stats.fault = Fault::None;
        CHECK_SEEK(fast(6101, true) && patches(gl, gl.grabFramebuffer(), ref, 6));
        p.m_hdrInfo.isHdr = true;
        CHECK_SEEK(cpu(request(p, 4100)));
        p.loadFile(path);
        CHECK_SEEK(fast(4100, false));
        gl.flushInteropCache();
        return stats.registrations == stats.releases && stats.ordered;
    }

    static bool available(const QString &path)
    {
        if (QApplication::platformName() != "windows" || path.isEmpty()) return false;
        VideoPlayer p;
        p.show();
        QApplication::processEvents();
        p.loadFile(path);
        return p.glPreview()->isInteropAvailable() && p.m_frame && p.m_frame->format == AV_PIX_FMT_D3D11;
    }
};

int runSeekPerfInteropSelftest()
{
    const bool legacy = playback::legacySelftest.exchange(false);
    const auto restore = qScopeGuard([&] { playback::legacySelftest = legacy; });
    const bool strict = qgetenv("VEDITOR_SEEK_PERF_REQUIRE_HW") == "1";
    selftest::GateTally tally;
    QTemporaryDir dir;
    const auto path = qEnvironmentVariable("VEDITOR_SEEK_PERF_FIXTURE");
    const auto ten = qEnvironmentVariable("VEDITOR_SEEK_PERF_MAIN10_FIXTURE");
    auto av1 = qEnvironmentVariable("VEDITOR_SEEK_PERF_AV1_FIXTURE");
    const auto small = dir.filePath("portable.mkv");
    const auto copy = dir.filePath("other.mkv");
    bool written = false;
    if (dir.isValid()) {
        std::thread encoder([&] {
            written = writeSeekFixture(small, false) && QFile::copy(small, copy);
            if (av1.isEmpty() && avcodec_find_decoder(AV_CODEC_ID_AV1)) {
                const auto generated = dir.filePath("av1.mkv");
                if (writeSeekFixture(generated, true)) av1 = generated;
            }
        });
        encoder.join();
    }
    const auto portable = [&](int n) {
        return written && SeekPerfProbe::portable(small, copy, n, true)
            && SeekPerfProbe::portable(small, copy, n, false);
    };
    tally.gate(1, portable(1), "seek timing, selection, EOF retry and failure");
    tally.gate(2, portable(2) && SeekPerfProbe::canonical(small)
        && SeekPerfProbe::av1(av1, false, false), "CPU parity and AV1 fallback");
    const bool desktop = SeekPerfProbe::available(path);
    for (int gate = 3; gate <= 7; ++gate) {
        if (!desktop || (gate == 7 && ten.isEmpty())) {
            const char *reason = !desktop ? "requires NV12 fixture, D3D11VA and desktop WGL"
                                         : "Main10 fixture unavailable";
            if (strict) tally.gate(gate, false, reason);
            else tally.skip(gate, reason);
            continue;
        }
        bool ok = SeekPerfProbe::native(path, ten, gate, true, strict)
            && SeekPerfProbe::native(path, ten, gate, false, strict);
        if (gate == 3) ok = ok && SeekPerfProbe::window(path) && SeekPerfProbe::av1(av1, true, strict);
        tally.gate(gate, ok, "native seek interop");
    }
    tally.gate(8, portable(8), "portable CPU presentation");
    return tally.finish("seek-perf-interop");
}
