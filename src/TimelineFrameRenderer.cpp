#include "TimelineFrameRenderer.h"
#include "LensEdgeFill.h"
#include "ExternalPluginChain.h"
#include "EffectParamSchema.h"
#include "gpu/GpuShaderPipeline.h"
#include "gpu/GpuSmartRenderCache.h"
#include "color/BayerDngDecoder.h"
#include "CreativeEffects.h"
#include "ExternalGenerator.h"
#include "PuppetEngine.h"
#include "Timeline.h"
#include "OpticalFlow.h"
#include <atomic>
#include <vector>
#include "Light3D.h"
#include "BrushAnimation.h"
#include "Overlay.h"
#include "Camera3D.h"
#include "VideoEffect.h"        // VideoEffectProcessor::applyColorCorrection (CPU SSOT)
#include "LutImporter.h"        // LutImporter::loadCubeFile / applyLutWithIntensity
#include "AdjustmentLayer.h"    // composeAdjustmentLayersAt (S6 — genuine composite)
#include "TextOverlayBake.h"    // textbake::bakeOverlays (S6 — genuine text baker,
                                // thread-safe: NO QWidget on the worker thread)
#include "TextManager.h"        // EnhancedTextOverlay (S6 — per-clip overlay list)
#include "MaskSystem.h"         // S7 — genuine MaskSystem::generateMaskImage/applyMask
#include "MotionTracker.h"      // S7 — genuine TrackingResult::positionAtTime
#include "TrackMatteBake.h"     // TM-3 — shared SSOT track-matte compositor
#include "ClipGeometry.h"       // G3 — canonical clip-placement SSOT (clipgeom)
#include "LayerStyle.h"         // Per-clip layer style at the rendered-layer seam
#include "clipanim/ClipAnim.h"  // S1 — motion/opacity keyframe evaluation
#include "VideoEffectKeyers.h"
#include "TrackMatteKey.h"      // RM-1.1 — single shared clip-key formula
#include "RotoApply.h"          // US-908 — roto stage shared with the preview
#include "VfxFootageLibrary.h"  // VFX-C source-side black level + intensity
#include "ShapeLayer.h"         // SHAPE-CLIP generated source-frame SSOT
#include "Text3DLayer.h"        // US-1707 — clip 3D text on the layer source
#include "NodeEvaluator.h"      // Wave 47 — per-clip NodeGraph SSOT evaluation
#include "NodeGraph.h"
#include "StabilizerWarp.h"     // US-2111 — V1 stabilizer shared with the preview
#include <cstring>              // std::memcpy (decode row copy)
#include "playback/TrackMatteCompose16.h"
#include "playback/TlrCompose16.h"
#include "playback/HdrCompositeMath.h"
#include "playback/clipidt_flag.h"
#include "playback/hdrmatte16_flag.h"
#include "playback/hdrexport16_flag.h"
#include "playback/hdroverlay_flag.h"
#include "playback/motionblur_flag.h"
#include "playback/SnsFit.h"
#include "playback/SsotDecodeCache.h"
#include "playback/swsmatrix_flag.h"
#include "color/ClipColor.h"    // HDR Stage1 — per-clip color metadata plumbing
#include "color/ClipColorTransform.h"
#include "color/ClipOdt.h"
#include "color/SwsColorParams.h"
                                // TM-8 — track-matte wiring is now read from
                                // Timeline::trackMatteEntries() (no MainWindow
                                // include, no #define private public, no
                                // worker-thread QWidget deref — C1+C2 fixed).

#include <QtGlobal>
#include <QByteArray>
#include <QCryptographicHash>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonDocument>
#include <QMutex>
#include <QPainter>
#include <QRectF>
#include <QVector>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <limits>
#include <QImageReader>
#include <map>
#include <memory>
#include <tuple>
#include <functional>

extern "C" {
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libavutil/opt.h>
#include <libavutil/imgutils.h>
#include <libswscale/swscale.h>
}

// Test seam: default projects never enter the disabled-clip branch.
namespace clipenabletest {
std::atomic<bool> bypass{false};
std::atomic<quint64> skipped{0};
void setBypass(bool value) { bypass = value; skipped = 0; }
quint64 skipCount() { return skipped; }
// Same predicate without bumping skipCount(), for read-only queries such as
// tlrender::parentLayerAt that must not perturb the render-path counter.
bool disabledQuiet(const ClipInfo &clip)
{
    return !bypass && !clip.visible && !clipgeom::isNullObjectFilePath(clip.filePath);
}
bool disabled(const ClipInfo &clip)
{
    if (disabledQuiet(clip)) {
        ++skipped;
        return true;
    }
    return false;
}
}

namespace veditor {
bool parentingEnabledFromEnv()
{
    const QByteArray v = qgetenv("VEDITOR_PARENTING");
    return v.isEmpty() || v != "0";
}
} // namespace veditor

namespace clipmask {
QImage applyRasterAlphaMask(const QImage &sourceImage, const QVector<Mask> &masks);
}

namespace tlrender {
namespace {
thread_local bool transitionStepsEnabled = true;
thread_local int transitionStepCalls = 0;
// gradeClipNativeFrame で gpupipe を実際に呼んで null が返り CPU に落ちたら立つ。
// renderClipLayerSource はこれが立った回の絵を GPU 有効キーで ClipStageCache に保存しない。
thread_local bool gpuFallbackOccurred = false;
// この段の出力の後ろに、有効なエフェクトを持つ調整クリップか既定でないタイムライン調整レイヤーが
// 控えているときに立つ。GPU / CPU の ±1 LSB を後段の閾値系 (Bloom の明部抽出など) が増幅するので、
// 立っている間は GPU LGG / GaussianBlur / Bloom を決定的に辞退して CPU に回す
// (一過性の失敗には数えない)。入れ子レンダは外側の値を OR で引き継ぐ。
thread_local bool gpuDownstreamPending = false;
class GpuDownstreamScope
{
public:
    explicit GpuDownstreamScope(bool pending) : m_prev(gpuDownstreamPending)
    {
        gpuDownstreamPending = m_prev || pending;
    }
    ~GpuDownstreamScope() { gpuDownstreamPending = m_prev; }
    GpuDownstreamScope(const GpuDownstreamScope &) = delete;
    GpuDownstreamScope &operator=(const GpuDownstreamScope &) = delete;

private:
    bool m_prev;
};
bool clipHasEnabledEffect(const ClipInfo *clip)
{
    return clip && std::any_of(clip->effects.begin(), clip->effects.end(),
                               [](const VideoEffect &e) { return e.enabled; });
}
std::atomic<quint64> alphaCarryLoopEntries{0};
OverlapInterval transitionInterval(const PlaybackEntry &e)
{
    OverlapInterval iv;
    iv.timelineStart = e.timelineStart;
    iv.timelineEnd = e.timelineEnd;
    iv.leadInType = e.leadInType;
    iv.trailOutType = e.trailOutType;
    iv.leadInDuration = e.leadInDuration;
    iv.trailOutDuration = e.trailOutDuration;
    iv.leadInEasing = e.leadInEasing;
    iv.trailOutEasing = e.trailOutEasing;
    iv.softness = e.softness;
    iv.borderWidth = e.borderWidth;
    iv.borderColor = e.borderColor;
    return iv;
}
}
QImage readTransitionStillFrame(const QString &filePath)
{
    QImageReader reader(filePath);
    if (!reader.canRead() || reader.supportsAnimation()) return QImage();
    return reader.read().convertToFormat(QImage::Format_RGBA8888);
}
QImage prepareTransitionLayer(QImage source, const clipgeom::ClipTransform &transform,
                              QSize canvasSize)
{
    if (source.isNull()) return source;
    if (source.size() != canvasSize)
        source = source.scaled(canvasSize, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    if (transform.videoScale == 1.0 && transform.videoDx == 0.0
        && transform.videoDy == 0.0 && transform.rotationDeg == 0.0)
        return source;
    return clipgeom::renderLayer(source, transform, canvasSize, /*smooth=*/true);
}
void setTransitionStepsEnabledForTest(bool enabled)
{
    transitionStepsEnabled = enabled;
    transitionStepCalls = 0;
}
int transitionStepCallCountForTest() { return transitionStepCalls; }
quint64 alphaCarryLoopEntryCountForTest()
{
    return alphaCarryLoopEntries.load(std::memory_order_relaxed);
}

QImage applyEdgeFadeStep(QImage composed, const OverlapInterval &e, double T)
{
    ++transitionStepCalls;
    if (!transitionStepsEnabled || composed.isNull()) return composed;
    const double elapsed = T - e.timelineStart;
    const double remaining = e.timelineEnd - T;
    double alpha = 1.0;
    if (e.leadInType == TransitionType::FadeIn
        && e.leadInDuration > 0.0
        && elapsed >= 0.0 && elapsed < e.leadInDuration) {
        const double raw = qBound(0.0, elapsed / e.leadInDuration, 1.0);
        alpha = applyEasing(raw, e.leadInEasing);
    } else if (e.trailOutType == TransitionType::FadeOut
        && e.trailOutDuration > 0.0
        && remaining >= 0.0 && remaining < e.trailOutDuration) {
        const double raw = qBound(0.0, remaining / e.trailOutDuration, 1.0);
        alpha = applyEasing(raw, e.trailOutEasing);
    }
    if (alpha < 0.999) {
        QImage faded(composed.size(), QImage::Format_ARGB32_Premultiplied);
        faded.fill(Qt::black);
        QPainter pp(&faded);
        pp.setOpacity(alpha);
        pp.drawImage(0, 0, composed);
        pp.end();
        composed = faded;
    }

    return composed;
}
QImage applyEdgeFadeStep(QImage composed, const PlaybackEntry &e, double T)
{
    return applyEdgeFadeStep(composed, transitionInterval(e), T);
}
QImage applyOverlapTransitionStep(QImage composed, const QImage &neighbourLayer,
                                 const OverlapInterval &e, double T)
{
    ++transitionStepCalls;
    const double remaining = e.timelineEnd - T;
    if (!transitionStepsEnabled || composed.isNull() || neighbourLayer.isNull()
        || !isOverlapTransition(e.trailOutType) || e.trailOutDuration <= 0.0
        || remaining < 0.0 || remaining >= e.trailOutDuration)
        return composed;
    const double rawProgress = qBound(0.0,
        1.0 - remaining / e.trailOutDuration, 1.0);
    const double progress = applyEasing(rawProgress, e.trailOutEasing);
    Transition transition;
    transition.type = e.trailOutType;
    transition.softness = e.softness;
    transition.borderWidth = e.borderWidth;
    transition.borderColor = e.borderColor;
    return OverlayRenderer::applyTransition(
        composed, neighbourLayer, transition, progress);
}
QImage applyOverlapTransitionStep(QImage composed, const QImage &neighbourLayer,
                                 const PlaybackEntry &e, double T)
{
    return applyOverlapTransitionStep(composed, neighbourLayer, transitionInterval(e), T);
}

// US-1509: the layer position (canvas px, centre origin) camera3d::effectiveLayer3DAt orients from.
static QPointF layer3DPositionPx(const clipgeom::ClipTransform &t, const QSize &canvas)
{
    return QPointF(t.videoDx * canvas.width(), t.videoDy * canvas.height());
}

namespace detail {

namespace {

std::atomic_bool g_lightingSelftestSeamCalled{false};

std::atomic_bool g_lightingSelftestObservation{false};

} // namespace

QVector<QImage> applyLightingToLayerImages(
    const QVector<CompositeLayer> &layers,
    const QVector<QImage> &layerImages,
    const QSize &canvasSize,
    const QVector<QPointF> &positionOffsets,
    const QVector<Light3DState> &lights,
    const QVector3D &viewPos)
{
    if (g_lightingSelftestObservation.load(std::memory_order_relaxed))
        g_lightingSelftestSeamCalled.store(true, std::memory_order_release);
    QVector<QImage> result = layerImages;
    if (canvasSize.isEmpty() || !light3d::hasActiveLights(lights))
        return result;

    const int count = qMin(static_cast<int>(layers.size()),
                           static_cast<int>(result.size()));
    for (int i = 0; i < count; ++i) {
        if (result[i].isNull() || !layers[i].material.acceptsLights)
            continue;
        const QPointF offset = i < positionOffsets.size()
            ? positionOffsets.at(i) : QPointF();
        result[i] = light3d::applyLighting(
            result[i], lights, layers[i].layer3D,
            light3d::layerCenterWorld(QSizeF(canvasSize), offset),
            QSizeF(canvasSize), viewPos, layers[i].material);
    }
    return result;
}

void setLightingSelftestObservation(bool enabled)
{
    g_lightingSelftestObservation.store(enabled, std::memory_order_relaxed);
}

void resetLightingSelftestObservation()
{
    g_lightingSelftestSeamCalled.store(false, std::memory_order_release);
}

bool lightingSelftestSeamWasCalled()
{
    return g_lightingSelftestSeamCalled.load(std::memory_order_acquire);
}

} // namespace detail

QImage composeEcho(const QImage &base, const QVector<QImage> &echoes,
                   double decay, int blend)
{
    const double boundedDecay = qBound(0.0, decay, 1.0);
    if (base.isNull() || echoes.isEmpty() || boundedDecay <= 0.0)
        return base;

    const int mode = qBound(0, blend, 3);
    // Keep RGB premultiplied while decay changes the echo coverage. If straight
    // RGB were interpolated by srcAlpha*decay and the same alpha were retained,
    // the later clip-to-canvas SourceOver would attenuate the echo a second
    // time (visible after ChromaKey). Premultiplied channels carry that
    // attenuation exactly once.
    QImage result =
        base.convertToFormat(QImage::Format_ARGB32_Premultiplied);
    bool composed = false;

    for (int echoIndex = 0; echoIndex < echoes.size(); ++echoIndex) {
        if (echoes[echoIndex].isNull())
            continue;
        const double weight = std::pow(boundedDecay,
                                       static_cast<double>(echoIndex + 1));
        if (weight <= 0.0)
            continue;

        QImage echo = echoes[echoIndex];
        if (echo.size() != result.size()) {
            echo = echo.scaled(result.size(), Qt::IgnoreAspectRatio,
                               Qt::SmoothTransformation);
        }
        echo = echo.convertToFormat(QImage::Format_ARGB32_Premultiplied);
        composed = true;

        for (int y = 0; y < result.height(); ++y) {
            QRgb *dstLine = reinterpret_cast<QRgb *>(result.scanLine(y));
            const QRgb *srcLine = reinterpret_cast<const QRgb *>(echo.constScanLine(y));
            for (int x = 0; x < result.width(); ++x) {
                const QRgb dst = dstLine[x];
                const QRgb src = srcLine[x];
                const int dstAlpha = qAlpha(dst);
                const int weightedSrcAlpha = qBound(
                    0, qRound(static_cast<double>(qAlpha(src)) * weight), 255);
                if (weightedSrcAlpha <= 0)
                    continue;

                if (mode == 3) {
                    // Normal: plain premultiplied source-over with the echo's
                    // coverage scaled once by decay^i.
                    auto weightedPremultiplied = [weight](int channel) {
                        return qBound(
                            0, qRound(static_cast<double>(channel) * weight),
                            255);
                    };
                    const double sourceCoverage =
                        static_cast<double>(weightedSrcAlpha) / 255.0;
                    const int outAlpha = qBound(
                        0,
                        weightedSrcAlpha
                            + qRound(dstAlpha * (1.0 - sourceCoverage)),
                        255);
                    auto sourceOver = [&](int dstChannel, int srcChannel) {
                        return qBound(
                            0,
                            srcChannel + qRound(
                                dstChannel * (1.0 - sourceCoverage)),
                            outAlpha);
                    };
                    dstLine[x] = qRgba(
                        sourceOver(qRed(dst),
                                   weightedPremultiplied(qRed(src))),
                        sourceOver(qGreen(dst),
                                   weightedPremultiplied(qGreen(src))),
                        sourceOver(qBlue(dst),
                                   weightedPremultiplied(qBlue(src))),
                        outAlpha);
                    continue;
                }

                // Add/Screen/Lighten: the W3C compositing-1 separable
                // blend-composite. decay^i scales the echo's coverage (as),
                // never its straight colour. Co = as*ab*B(Cb,Cs)
                // + as*(1-ab)*Cs + ab*(1-as)*Cb over straight colours,
                // premultiplied onto ao = as + ab*(1-as). A region covered by
                // only one layer shows that layer's own colour, and an opaque
                // base can never darken under Lighten — unlike the previous
                // premultiplied max that renormalised to the larger alpha and
                // darkened semi-transparent bases under an opaque echo.
                const int srcAlphaRaw = qAlpha(src);
                const double as =
                    static_cast<double>(weightedSrcAlpha) / 255.0;
                const double ab = static_cast<double>(dstAlpha) / 255.0;
                const double ao = as + ab * (1.0 - as);
                const int outAlpha = qBound(0, qRound(ao * 255.0), 255);
                auto blendComposite = [&](int dstChannel,
                                          int srcChannelRaw) -> int {
                    const double baseColour = dstAlpha > 0
                        ? static_cast<double>(dstChannel) / dstAlpha : 0.0;
                    const double echoColour = srcAlphaRaw > 0
                        ? static_cast<double>(srcChannelRaw) / srcAlphaRaw
                        : 0.0;
                    double blended = baseColour;
                    switch (mode) {
                    case 0: // Add
                        blended = qMin(1.0, baseColour + echoColour);
                        break;
                    case 1: // Screen
                        blended = 1.0
                            - (1.0 - baseColour) * (1.0 - echoColour);
                        break;
                    case 2: // Lighten
                        blended = qMax(baseColour, echoColour);
                        break;
                    default:
                        break;
                    }
                    const double premultiplied = as * ab * blended
                        + as * (1.0 - ab) * echoColour
                        + ab * (1.0 - as) * baseColour;
                    return qBound(0, qRound(premultiplied * 255.0), outAlpha);
                };
                dstLine[x] = qRgba(
                    blendComposite(qRed(dst), qRed(src)),
                    blendComposite(qGreen(dst), qGreen(src)),
                    blendComposite(qBlue(dst), qBlue(src)),
                    outAlpha);
            }
        }
    }

    if (!composed)
        return base;
    return result.convertToFormat(base.format());
}

namespace {

// Wave 38 (A7 SSOT Decode Acceleration):
// Delegates to playback::SsotDecodeCache::instance() which preserves byte-exact
// parity with the legacy one-shot open+seek+decode+sws path while reusing
// FFmpeg decoder sessions / SwsContext / aligned scratch buffers, skipping
// av_seek_frame on sequential forward advances and reverse GOP reads, and
// serving repeated/in-interval requests from a byte-budgeted LRU frame cache.
// Set VEDITOR_SSOT_DECODE_CACHE=0 to fall back to the one-shot path.
QImage decodeClipFrameNative(const QString &filePath, double sourceSec,
                             bool usePreviousSourceFrame = false,
                             double sourceInSec = 0.0,
                             bool strictFlushPts = false)
{
    // Wave 61: Native 16-bit Bayer DNG auto-debayer (Format_RGBA64) with LRU cache.
    if (bayerdng::isDngExtension(filePath)) {
        const QImage dng16 = bayerdng::decodeDngCached16(filePath);
        if (!dng16.isNull())
            return dng16;
    }
    const bool wantRgba64 = hdrexport16::enabledFromEnv()
        || hdrmatte16::enabledFromEnv() || hdroverlay::enabledFromEnv();
    return playback::SsotDecodeCache::instance().decodeFrame(
        filePath, sourceSec, usePreviousSourceFrame, sourceInSec, strictFlushPts, wantRgba64);
}

// GPU ヘルパーが null を返した後に呼ぶ。この呼び出しスレッドの直前の GPU 呼び出しが一過性の失敗
// だったときだけフレームをキャッシュ不可にする (スレッドローカルの判定なので他スレッドの失敗と混ざらない)。
// 決定的な辞退 (遮断器が既に開いている / 8192px 超 / LUT 不正 / D3D デバイスなし) は
// 判定を立てないので、CPU 出力はそのままキャッシュされる。
void recordTransientGpuFallback()
{
    if (gpupipe::lastGpuCallHadTransientFailure()) {
        gpuFallbackOccurred = true;
        gpupipe::markCurrentFrameRenderUncacheable();
    }
}

// Phase 3: RAW が既定のクリップの Lift/Gamma/Gain (+ 3D LUT) を tryGpuRunFullClipChain の 1 回
// (1 アップロード -> LGG -> LUT -> 1 リードバック) で処理する。
// RAW 現像と LGG は同じ float パスで融合しない: CPU は RAW 後に 8bit へ量子化してから LGG を
// かけるので、融合すると暗部が大きくずれる (例: R=1, EV=-1.1 で CPU 0 / 融合 GPU 約 44)。
// CPU の LGG (VideoEffectProcessor::applyColorCorrection) は
//   v' = clamp01(G * max(v + l, 0)^(1/g))
//   (l = (lift + offset) * 0.5, g = max(2^gamma, 1e-3), G = 2^(2 * gain))
// で、GPU シェーダ (GpuShaderPipeline.cpp) は v' = clamp01(v * gainV + liftV * (1 - v))^(1/gammaV)。
// gammaV = g, gainV = G^g * (1 + l), liftV = G^g * l と置くと線形部が G^g * (v + l) になり、
// pow は単調なので clamp と順序を入れ替えられ、実数演算では両者が一致する (違うのは 8bit の丸めだけ)。
bool buildGpuGrade(const ClipInfo &clip, const ColorCorrection &cc, gpupipe::GpuClipChainParams &chain)
{
    if (!clip.cameraRaw.isDefault())
        return false;
    ColorCorrection rest = cc;
    rest.offsetR = rest.offsetG = rest.offsetB = 0.0;
    rest.liftR = rest.liftG = rest.liftB = 0.0;
    rest.gammaR = rest.gammaG = rest.gammaB = 0.0;
    rest.gainR = rest.gainG = rest.gainB = 0.0;
    if (!rest.isDefault())
        return false;

    chain = {};
    chain.hasGrade = true;
    chain.grade.raw = clip.cameraRaw;
    const double liftIn[3] = {cc.liftR + cc.offsetR, cc.liftG + cc.offsetG, cc.liftB + cc.offsetB};
    const double gammaIn[3] = {cc.gammaR, cc.gammaG, cc.gammaB};
    const double gainIn[3] = {cc.gainR, cc.gainG, cc.gainB};
    for (int c = 0; c < 3; ++c) {
        const double l = liftIn[c] * 0.5;
        const double g = std::max(std::pow(2.0, gammaIn[c]), 1e-3);
        if (!(g >= 0.05) || !std::isfinite(g))
            return false;
        const double scale = std::pow(std::pow(2.0, gainIn[c] * 2.0), g);
        const float gainV = static_cast<float>(scale * (1.0 + l));
        const float liftV = static_cast<float>(scale * l);
        if (!std::isfinite(gainV) || !std::isfinite(liftV))
            return false;
        chain.grade.lift[c] = liftV;
        chain.grade.gamma[c] = static_cast<float>(g);
        chain.grade.gain[c] = gainV;
    }
    if (clip.hasLut()) {
        if (!(clip.lutIntensity > 1e-4 && clip.lutIntensity <= 1.0))
            return false;
        chain.grade.lutIntensity = static_cast<float>(clip.lutIntensity);
        chain.lutCubePath = clip.lutFilePath;
    }
    return true;
}

QImage tryGpuFullClipChainStage(const QImage &native, const ClipInfo &clip,
                                const ColorCorrection &cc)
{
    // Outside the validated fused path, a rounding difference can be
    // amplified by later effects (especially threshold and exposure).
    gpupipe::GpuClipChainParams chain;
    if (clipHasEnabledEffect(&clip) || gpuDownstreamPending || !buildGpuGrade(clip, cc, chain))
        return {};
    const QImage out = gpupipe::tryGpuRunFullClipChain(native, chain);
    if (out.isNull())
        recordTransientGpuFallback();
    return out;
}

gpupipe::GpuEffectOp gpuEffectOp(const VideoEffect &effect);
bool needsExactToneInput(const gpupipe::GpuEffectOp &op);

// S4: grade a single clip's freshly-decoded NATIVE frame exactly the way the
// GPU preview shader grades that clip, so an export pixel-matches the preview
// whenever a colour-corrected / LUT'd clip is on screen.
//
// PIPELINE ORDER — proven against the preview fragment shader in GLPreview.cpp:
//   1. HSL secondary: the shader applies HSL qualifier secondary LGG before
//      the primary grade, while the pixels are still raw-but-keyed. This
//      CPU path mirrors that mask + lift/gamma/gain math through
//      VideoEffectProcessor::applyHslSecondary.
//   2. Colour correction: the shader runs exposure -> brightness/contrast ->
//      highlights/shadows -> saturation -> hue -> temperature/tint -> gamma
//      -> Lift/Gamma/Gain (src/GLPreview.cpp:813-831). That is byte-for-byte
//      the SAME sequence VideoEffectProcessor::applyColorCorrection executes
//      on the CPU (src/VideoEffect.cpp:161-214) — the shader comment at
//      GLPreview.cpp:812 even states "same order as CPU". So we call the real
//      applyColorCorrection (no re-implementation) for stage 1.
//   3. RGB/Luma curves: after colour correction/LGG, GLPreview remaps R/G/B
//      independently, then remaps perceptual luma and redistributes the luma
//      delta across RGB (src/GLPreview.cpp:856-867). The CPU twin is
//      VideoEffectProcessor::applyRgbLumaCurves.
//   4. 3D LUT: after curves/vignette the shader does
//      `lutColor = texture(uLut3D, clamp(color,0,1)); color = mix(color,
//      lutColor, uLutIntensity)` (src/GLPreview.cpp:864-867). The genuine CPU
//      analogue is LutImporter::applyLutWithIntensity (trilinear sample +
//      intensity mix, src/LutImporter.cpp:151-225). So colour-correction and
//      curves run BEFORE the LUT, never after.
//   (Vignette / white-balance panel globals remain outside this per-clip
//    SSOT; this consumes only state carried by ClipInfo.)
//
// GATING mirrors Exporter (src/Exporter.cpp:473-474): skip the work — and
// return the input UNTOUCHED — when the clip's HSL secondary is inactive,
// colour correction is default, has no curves, AND has no LUT, so a plain
// V1/overlay clip stays
// byte-identical to the S2/S3 decode path (no format round-trip, no rounding).
//
// FORMAT: Native GPU grades retain RGBA64. On the CPU, applyColorCorrection / applyLut both emit Format_RGB888. The rest of
// renderFrameAt (scale + ARGB32_Premultiplied composite) expects the same
// Format_RGBA8888 the decoder produced, so the graded result is converted back
// to RGBA8888 before return — keeping the contract S2/S3 rely on.
QImage gradeClipNativeFrame(const QImage &native,
                            const ClipInfo &clip,
                            double clipLocalSeconds)
{
    const ColorCorrection effectiveColor =
        clipanim::effectiveColorCorrectionAt(clip, clipLocalSeconds);
    const bool hasColor = !effectiveColor.isDefault();
    const HslSecondaryGrade effectiveHsl =
        clipanim::effectiveHslSecondaryAt(clip, clipLocalSeconds);
    const bool hasHsl = effectiveHsl.isActive();
    const bool hasRaw   = !clip.cameraRaw.isDefault();
    const bool hasCurves = clip.colorCurves.hasCurves();
    const bool hasLut   = clip.hasLut();
    if (!hasRaw && !hasHsl && !hasColor && !hasCurves && !hasLut)
        return native;                       // strict no-op == S2/S3 byte path

    // Stage 0 (Wave 48/75/81) — Camera RAW (+ fused 3D LUT single-pass when no mid-stages).
    QImage img = native;
    // 遮断器が既に開いていれば GPU 段は一切試さず、CPU 出力を gpuBroken=true のキーでキャッシュさせる。
    const bool rgba64 = native.format() == QImage::Format_RGBA64
        || native.format() == QImage::Format_RGBA64_Premultiplied;
    bool gpuPipeOn = gpupipe::gpuShaderPipeEnabled() && !gpupipe::isGpuCircuitBroken();
    // A declined fusion must not reintroduce an approximate grade through
    // the separate RAW, LUT or native 16-bit path before a hard boundary.
    if (gpuPipeOn && (hasRaw || hasLut || rgba64) && clipHasEnabledEffect(&clip)) {
        const auto effects = clipanim::effectiveEffectsAt(clip, clipLocalSeconds);
        gpuPipeOn = std::none_of(effects.begin(), effects.end(), [](const VideoEffect &effect) {
            return effect.enabled && needsExactToneInput(gpuEffectOp(effect));
        });
    }
    const bool gpuRawOk = gpuPipeOn && gpupipe::canGpuAccelerateCameraRaw(clip.cameraRaw);
    if (rgba64 && gpuPipeOn && !hasHsl && !hasCurves) {
        gpupipe::GpuClipChainParams chain;
        if (hasRaw && !hasColor && gpuRawOk) {
            chain.hasGrade = true;
            chain.grade.raw = clip.cameraRaw;
            if (hasLut) {
                chain.grade.lutIntensity = static_cast<float>(clip.lutIntensity);
                chain.lutCubePath = clip.lutFilePath;
            }
        } else if (!hasRaw && (hasColor || hasLut)) {
            if (!buildGpuGrade(clip, effectiveColor, chain))
                chain = {};
        }
        if (chain.hasGrade) {
            const QImage graded = gpupipe::tryGpuRunFullClipChain16(native, chain);
            if (!graded.isNull())
                return graded;
            recordTransientGpuFallback();
        }
    }
    // Never retry a declined native grade through the byte pipeline.
    const bool gpu8 = gpuPipeOn && !rgba64;
    const bool raw8 = gpuRawOk && !rgba64;
    if (hasRaw && hasLut && !hasHsl && !hasColor && !hasCurves && raw8) {
        if (const QImage fused = gpupipe::tryGpuDevelopAndLut3D(native, clip.cameraRaw, clip.lutFilePath, static_cast<float>(clip.lutIntensity)); !fused.isNull())
            return roto::clampAlphaToInput(native, fused.convertToFormat(QImage::Format_RGBA8888));
        recordTransientGpuFallback();
    }
    // Phase 3: RAW 既定 + 純 LGG (LUT なし) は GPU の 1 パス。RAW 有効 + CC 非既定は融合せず、
    // 下の RAW -> 8bit -> CPU LGG -> LUT に落とす (中間 8bit 量子化の有無で暗部がずれるため)。
    // LGG + LUT も融合しない: 急峻な 65^3 LUT が GPU / CPU の LGG の僅差を 2 LSB 超に増幅するので、
    // LGG は下の CPU 経路で 8bit 境界に揃えてから Stage 4 の tryGpuApplyLut3D に渡す。
    // GPU パイプがオフ (既定) か遮断器が開いているときは到達しない。
    if (!hasRaw && hasColor && !hasHsl && !hasCurves && !hasLut && gpu8) {
        if (const QImage chained = tryGpuFullClipChainStage(native, clip, effectiveColor); !chained.isNull())
            return roto::clampAlphaToInput(native, chained.convertToFormat(QImage::Format_RGBA8888));
    }
    if (hasRaw) {
        const QImage gpuImg = raw8 ? gpupipe::tryGpuDevelopCameraRaw(native, clip.cameraRaw) : QImage();
        if (raw8 && gpuImg.isNull())
            recordTransientGpuFallback();
        img = gpuImg.isNull() ? cameraraw::developFrame(native, clip.cameraRaw) : gpuImg;
    }
    // Stage 1 — HSL secondary via the CPU twin of GLPreview's uHslq* shader
    // block (runs before the primary grade, matching the preview order).
    if (hasHsl)
        img = VideoEffectProcessor::applyHslSecondary(img, effectiveHsl);

    // Stage 2 — colour correction via CPU SSOT (isDefault() short-circuits inside
    // applyColorCorrection; hasColor avoids RGB888 round-trip on LUT-only clips).
    if (hasColor)
        img = VideoEffectProcessor::applyColorCorrection(img, effectiveColor);

    // Stage 3 — RGB/Luma curves via the CPU twin of GLPreview's uCurveLut
    // shader math. Runs on colour-graded pixels and before the .cube LUT.
    if (hasCurves)
        img = VideoEffectProcessor::applyRgbLumaCurves(img, clip.colorCurves);

    // Stage 4 — 3D LUT via opt-in GPU VRAM cache (GUI toggle or VEDITOR_GPU_SHADER_PIPE=1) or CPU SSOT.
    if (hasLut) {
        const QImage gpuLut = gpu8
            ? gpupipe::tryGpuApplyLut3D(img, clip.lutFilePath, static_cast<float>(clip.lutIntensity)) : QImage();
        if (gpu8 && gpuLut.isNull())
            recordTransientGpuFallback();
        if (!gpuLut.isNull()) img = gpuLut;
        else if (const LutData lut = LutImporter::loadCubeFile(clip.lutFilePath); lut.isValid())
            img = LutImporter::applyLutWithIntensity(img, lut, clip.lutIntensity);
    }

    // Back to the decoder's format so downstream scale/composite is unchanged.
    // US-1004: the RGB888 stages drop alpha, so restore the input's alpha
    // (roto exterior, alpha media); a no-op for an opaque input.
    return roto::clampAlphaToInput(native, img.convertToFormat(QImage::Format_RGBA8888));
}

gpupipe::GpuEffectOp gpuEffectOp(const VideoEffect &effect)
{
    gpupipe::GpuEffectOp op{effect.type, effect.param1, effect.param2, effect.param3};
    op.keyColor = effect.keyColor;
    if (effect.type == VideoEffectType::LensDistortion) {
        op.centerX = effectctrl::paramValue(effect, QStringLiteral("centerX"));
        op.centerY = effectctrl::paramValue(effect, QStringLiteral("centerY"));
        op.transparentEdge = videoeffect::transparentLensEdge(
            effect, VideoEffectProcessor::isTransparentEdgeFillActive());
    }
    return op;
}

QImage applyClipEffect(const QImage &input, const VideoEffect &effect, bool laterEffectEnabled)
{
    if (effect.enabled && !effect.hasActiveEffectMask() && !laterEffectEnabled && !gpuDownstreamPending
        && gpupipe::gpuShaderPipeEnabled() && !gpupipe::isGpuCircuitBroken()) {
        const auto op = gpuEffectOp(effect);
        if (gpupipe::canGpuApplyEffect(input.size(), op)) {
            // Each GPU op already has its resolved edge fill.
            const VideoEffectProcessor::TransparentEdgeFillScope perOpFill(false);
            const QImage gpu = gpupipe::tryGpuApplyEffectChain(input, {op});
            if (!gpu.isNull())
                return gpu;
            recordTransientGpuFallback();
        }
    }
    return VideoEffectProcessor::applyEffect(input, effect);
}

bool needsLensAlphaCarry(const QVector<VideoEffect> &effects, bool mediaHasAlpha)
{
    return std::any_of(effects.begin(), effects.end(), [mediaHasAlpha](const VideoEffect &e) {
        return e.enabled && e.type == VideoEffectType::LensDistortion
            && videoeffect::transparentLensEdge(e, mediaHasAlpha);
    });
}

bool usesTransparentLensEdge(const ClipInfo &clip, const QVector<VideoEffect> &effects)
{
    const bool hasLensDistortion = std::any_of(effects.begin(), effects.end(), [](const VideoEffect &e) {
        return e.enabled && e.type == VideoEffectType::LensDistortion;
    });
    // The transparent edge also routes every frame of such a clip through the
    // carry loop below, so an alpha-dropping effect after the lens keeps the
    // edge transparent on opaque frames too (no per-frame switch).
    return hasLensDistortion && roto::probeMediaHasAlpha(clip.filePath);
}

bool needsExactToneInput(const gpupipe::GpuEffectOp &op)
{
    using Fx = VideoEffectType;
    switch (op.type) {
    case Fx::Noise: return op.param1 >= 1;
    case Fx::FilmGrain: return op.param1 > 0 && op.keyColor.red() != 0;
    case Fx::DisplacementMap: return op.param3 == 1;
    case Fx::LogToRec709: return true;
    case Fx::Curves: return op.param1 != 0 || op.param2 != 0 || op.param3 != 0;
    case Fx::Solarize: return op.param1 < 255;
    case Fx::LeaveColor: return op.param2 > 0 && op.param1 < 1;
    case Fx::PhotoFilter: return op.param1 > 0; // Luma normalization can magnify byte errors.
    case Fx::Halftone:
    case Fx::Threshold: return true;
    case Fx::Posterize: return std::round(op.param1) < 256;
    case Fx::Exposure: return op.param1 > 1;
    case Fx::BrightnessContrast: {
        const double c = (100.0 + std::clamp(op.param2, -100.0, 100.0)) / 100.0;
        return c * c > 2.0;
    }
    case Fx::Levels: {
        const double black = std::clamp(std::round(op.param1), 0.0, 254.0);
        const double white = std::clamp(std::round(op.param2), black + 1.0, 255.0);
        const double gamma = std::clamp(op.param3, 0.1, 5.0);
        // The largest one-byte step is at black for gamma < 1 and at white otherwise.
        const double step = 1.0 / (white - black);
        const double maxChange = gamma < 1.0 ? std::pow(step, gamma)
                                             : 1.0 - std::pow(1.0 - step, gamma);
        return 255.0 * maxChange > 2.0;
    }
    case Fx::HueSaturation: return op.param2 > 50.0;
    default: return false;
    }
}

QImage tryFusedClipFx(const QImage &native, const ClipInfo &clip, double seconds)
{
    if (native.isNull() || gpuDownstreamPending || clip.effects.isEmpty()
        || !gpupipe::gpuShaderPipeEnabled() || gpupipe::isGpuCircuitBroken()
        || !clip.cameraRaw.isDefault() || clip.colorCurves.hasCurves()
        || clipanim::effectiveHslSecondaryAt(clip, seconds).isActive())
        return {};
    const auto cc = clipanim::effectiveColorCorrectionAt(clip, seconds);
    gpupipe::GpuClipChainParams grade;
    if ((cc.isDefault() && !clip.hasLut()) || !buildGpuGrade(clip, cc, grade))
        return {};

    const auto effects = clipanim::effectiveEffectsAt(clip, seconds);
    const bool transparentEdge = usesTransparentLensEdge(clip, effects);
    const VideoEffectProcessor::TransparentEdgeFillScope edgeFill(transparentEdge);
    const bool carryLensAlpha = needsLensAlphaCarry(effects, transparentEdge);
    std::vector<gpupipe::GpuEffectOp> ops;
    for (const auto &effect : effects) {
        if (!effect.enabled) continue;
        auto op = gpuEffectOp(effect);
        // A byte difference from grading, LUT sampling or earlier FX can
        // cross a hard boundary or grow under a steep tone curve.
        if (needsExactToneInput(op))
            return {};
        // A grade can move a byte across a key or skin-hue boundary.
        if (videoeffect::isKeyer(op.type) || (op.type == VideoEffectType::Vibrance && op.param1 > 0)
            || effect.hasActiveEffectMask() || !gpupipe::canGpuApplyEffect(native.size(), op))
            return {};
        // Grade preserves input alpha. The fused pipeline also detects
        // translucent native frames before dispatch, as applyClipFxPack does.
        op.carryAlpha = carryLensAlpha;
        ops.push_back(op);
    }
    if (ops.empty()) return {};
    // Each GPU op already has its resolved edge fill.
    const VideoEffectProcessor::TransparentEdgeFillScope perOpFill(false);
    const QImage out = gpupipe::tryGpuApplyGradeAndEffectChain(native, grade, ops);
    if (out.isNull())
        recordTransientGpuFallback();
    return out;
}

// S5 — FX PACK stage. Apply the clip's per-clip video-effect stack exactly
// where the GPU preview shader applies it, so an export pixel-matches the
// preview whenever a clip carries effects.
//
// PIPELINE ORDER — proven against the preview fragment shader in GLPreview.cpp:
//   The entire colour-correction + LUT block lives INSIDE the
//   `if (uEffectsEnabled) { ... }` branch which OPENS at GLPreview.cpp:744 and
//   CLOSES at GLPreview.cpp:908. Within it the order is CC (GLPreview.cpp:813-
//   826) -> LGG/curves/vignette -> 3D LUT (GLPreview.cpp:863-866). The FX-pack
//   uniforms are consumed AFTER that brace closes, at GLPreview.cpp:910-916:
//     if (uFxSepiaEnable)    color = fxApplySepia(...);   // GLPreview.cpp:910
//     if (uFxGrayEnable)     color = fxApplyGray(...);     // GLPreview.cpp:911
//     if (uFxInvertEnable)   color = fxApplyInvert(...);   // GLPreview.cpp:912
//     if (uFxVignetteEnable) color = fxApplyVignette(...); // GLPreview.cpp:913
//     if (uFxNoiseEnable)    color = fxApplyNoise(...);    // GLPreview.cpp:914
//     if (uFxSharpenEnable)  color = applySharpen(...);    // GLPreview.cpp:915
//   So the shader runs the FX pack STRICTLY AFTER colour-correction and the
//   3D LUT. This SSOT therefore applies the FX stack on the ALREADY graded
//   pixels (i.e. AFTER gradeClipNativeFrame's CC -> LUT), never before.
//
// GENUINE API: the effects are applied through the very function the export
// path uses — VideoEffectProcessor::applyEffectStack (mirrors Exporter.cpp:494)
// — NOT a re-implementation. applyEffectStack internally runs
// applyColorCorrection FIRST; we hand it a DEFAULT-constructed ColorCorrection
// so that inner call is a strict no-op (applyColorCorrection short-circuits on
// cc.isDefault(), src/VideoEffect.cpp:158). The CC for this clip was already
// applied by gradeClipNativeFrame, so passing default-CC here makes
// applyEffectStack reduce to exactly "run each VideoEffect in order" — the
// genuine per-clip FX pipeline, with no double colour-correction.
//
// GATING mirrors Exporter (src/Exporter.cpp:473-474): the FX work — and the
// RGB888 round-trip it implies — is skipped, returning the input UNTOUCHED,
// whenever the clip has no effects, so a plain V1/overlay clip stays
// byte-identical to the S2/S3/S4 path (no format conversion, no rounding).
QImage applyClipFxPack(const QImage &graded, const ClipInfo &clip,
                       double clipLocalSeconds)
{
    if (clip.effects.isEmpty())
        return graded;                       // strict no-op == S2/S3/S4 byte path

    const QVector<VideoEffect> effects =
        clipanim::effectiveEffectsAt(clip, clipLocalSeconds);
    if (effects.isEmpty())
        return graded;

    // US-1301: LensDistortion's out-of-frame fill follows the clip's media
    // (alpha media -> transparent, otherwise the opaque black of before), never
    // the frame content. The media is probed only when the stack has one.
    const bool transparentEdge = usesTransparentLensEdge(clip, effects);
    const VideoEffectProcessor::TransparentEdgeFillScope edgeFill(transparentEdge);

    // US-1004: a layer whose input carries alpha < 255 (roto exterior, alpha
    // media) keeps it through every effect that does not move pixels: each such
    // effect's output alpha is clamped to the alpha carried so far (a keyer
    // combines with it by min). The effects receive exactly the images
    // applyEffectStack feeds them, so RGB is unchanged; an enabled pixel-moving
    // effect (roto::effectMovesPixels) restarts the carried alpha from its own
    // output. A disabled effect returns its input (applyEffect), so it clamps.
    // US-1211: a keyer in the stack also enters the loop on an opaque input, so
    // the alpha it cuts survives the non-geometric effects after it. Geometric
    // effects still restart the carry (unchanged).
    const bool hasKeyer = std::any_of(effects.begin(), effects.end(), [](const VideoEffect &e) {
        return e.enabled && videoeffect::isKeyer(e.type);
    });
    const bool carry = hasKeyer || roto::hasTranslucentPixel(graded)
        || needsLensAlphaCarry(effects, transparentEdge);
    if (carry)
        alphaCarryLoopEntries.fetch_add(1, std::memory_order_relaxed);

    int last = int(effects.size()) - 1;
    while (last >= 0 && !effects[last].enabled)
        --last;
    int first = last;
    std::vector<gpupipe::GpuEffectOp> tail;
    if (last > 0 && !gpuDownstreamPending && gpupipe::gpuShaderPipeEnabled()
        && !gpupipe::isGpuCircuitBroken()) {
        bool exactInputPending = false;
        for (int i = last; i >= 0; --i) {
            const auto &effect = effects[i];
            if (!effect.enabled)
                continue;
            auto op = gpuEffectOp(effect);
            if (effect.hasActiveEffectMask() || !gpupipe::canGpuApplyEffect(graded.size(), op))
                break;
            // Hard thresholds and steep tone curves can amplify a one-byte error.
            if (exactInputPending && effect.type != VideoEffectType::RGBSplit
                && effect.type != VideoEffectType::Blur && effect.type != VideoEffectType::Mosaic
                && effect.type != VideoEffectType::Flip && effect.type != VideoEffectType::Mirror)
                break;
            if ((effect.type == VideoEffectType::Bloom || effect.type == VideoEffectType::Glow)
                && op.param3 > 0)
                exactInputPending = true;
            if (needsExactToneInput(op)
                || videoeffect::isKeyer(op.type) || (op.type == VideoEffectType::Vibrance && op.param1 > 0))
                exactInputPending = true;
            op.carryAlpha = carry;
            tail.push_back(op);
            first = i;
        }
        std::reverse(tail.begin(), tail.end());
    }

    QImage result = graded;
    QImage alphaCarrier = graded;
    for (int i = 0; i <= last; ++i) {
        const auto &effect = effects[i];
        if (!effect.enabled)
            continue;
        const bool moves = carry && roto::effectMovesPixels(effect.type);
        const bool restoreCarried = moves && (effect.type == VideoEffectType::DisplacementMap
                                               || effect.type == VideoEffectType::LensDistortion);
        const QImage in = restoreCarried ? roto::clampAlphaToInput(alphaCarrier, result) : result;
        if (i == first && tail.size() >= 2) {
            const auto firstMove = std::find_if(tail.begin(), tail.end(), [](const auto &op) {
                return roto::effectMovesPixels(op.type);
            });
            // A CPU prefix can leave two different alpha planes. A later lens
            // needs both unless the suffix begins by restoring or resetting alpha.
            const bool separate = carry && in.cacheKey() != alphaCarrier.cacheKey();
            // Bulge, Twirl and other non-lens movers consume raw pixels and reset
            // the carrier. A later lens or displacement needs both planes.
            const bool needsCarrier = firstMove != tail.end()
                && (firstMove->type == VideoEffectType::LensDistortion
                    || firstMove->type == VideoEffectType::DisplacementMap);
            if (!separate || restoreCarried || !needsCarrier) {
                // Each GPU op already has its resolved edge fill.
                const VideoEffectProcessor::TransparentEdgeFillScope perOpFill(false);
                QImage gpu = gpupipe::tryGpuApplyEffectChain(in, tail);
                if (!gpu.isNull()) {
                    if (separate && firstMove == tail.end())
                        gpu = roto::clampAlphaToInput(alphaCarrier, gpu);
                    return gpu.convertToFormat(QImage::Format_RGBA8888);
                }
                recordTransientGpuFallback();
            } else {
                // Run the prefix on CPU until the first moving op can start a one-input chain.
                const VideoEffectType moveType = firstMove->type;
                tail.erase(tail.begin(), firstMove);
                while (first <= last && (effects[first].type != moveType || !effects[first].enabled))
                    ++first;
            }
        }
        result = applyClipEffect(in, effect, i < last);
        if (carry)
            alphaCarrier = moves ? result : roto::clampAlphaToInput(alphaCarrier, result);
    }
    return (carry ? alphaCarrier : result).convertToFormat(QImage::Format_RGBA8888);
}

// Phase 3: renderClipLayerSource のクリップ段 (applyClipFxStackFromSource = VFX -> グレード ->
// FX -> メッシュワープ) を ClipStageCache に載せるキー。空ならキャッシュしない。
// computeClipKey (GpuSmartRenderCache.cpp) はクリップの値、ソース / LUT の内容指紋、sourcePtsUs、
// サイズ、GPU、描画用の環境変数を入れる。入らないものはここで足すか対象外にする:
// - 段の入力画像: roto / ブラシ / スタビライザ / ネスト / デコード方向などキー外の値でも変わるので、
//   入力の QImage::cacheKey() (画像データの通し番号 + detach 回数) を足す。一致するのは同じ画素を
//   共有している画像 (デコードキャッシュのヒットなど) だけ。
// - clipLocalSeconds: キーフレーム (effectiveColorCorrectionAt / effectiveHslSecondaryAt) は
//   クリップ内時刻で決まり、同じ sourcePts に別の時刻が来うるので足す。
// - GPU のサーキットブレーカ: 開くと CPU 経路に変わるので足す (gpuOn / gpuBroken は呼び出し側が
//   描画の前後で同じ値か確かめてから保存する)。
// - 有効な FX があるクリップは対象外: VideoEffectProcessor の set*ForTesting (スレッド局所) など
//   キーに入らない切替があり、selftest が同じフレームの再描画で結果と呼び出し回数を確かめている。
// - メッシュワープ / パペットは対象外: setMeshWarpDisabledForTesting / puppetpin::disabledForTesting
//   がキーに入らない。
// - 8bit (RGBA8888) 入力かつ VEDITOR_HDR_EXPORT16 オフのときだけ (16bit HDR 経路は対象外)。
// - グレードの無いクリップは段がほぼ素通しなので対象外 (キー計算のファイル stat を省く)。
// プロキシはこの経路では clip.filePath の差し替えとして届き (内容指紋と入力サイズに入る)、
// レンダラにプロキシの状態は無いので proxyMode は false。
QByteArray clipStageCacheKey(const QImage &raw, const ClipInfo &clip, double sourceSec,
                             double localSec, bool gpuOn, bool gpuBroken)
{
    if (raw.isNull() || raw.format() != QImage::Format_RGBA8888 || hdrexport16::enabledFromEnv())
        return QByteArray();
    const bool hasGrade = !clip.cameraRaw.isDefault() || clip.hasLut()
        || clip.colorCurves.hasCurves() || !clip.colorCorrection.isDefault()
        || clip.hslSecondary.isActive();
    if (!hasGrade || clip.hasMeshWarp() || !clip.puppetPins.isEmpty()
        || (!clip.uid.isEmpty() && puppet::hasRig(clip.uid)))
        return QByteArray();
    for (const VideoEffect &effect : clip.effects) {
        if (effect.enabled)
            return QByteArray();
    }
    QByteArray key = gpupipe::ClipStageCache::computeClipKey(
        clip, qRound64(sourceSec * 1000000.0), raw.size(), gpuOn, /*proxyMode=*/false);
    if (key.isEmpty())
        return key;
    const qint64 imageId = raw.cacheKey();
    key.append(reinterpret_cast<const char *>(&imageId), sizeof(imageId));
    key.append(reinterpret_cast<const char *>(&localSec), sizeof(localSec));
    key.append(gpuBroken ? '\1' : '\0');
    // 後段に調整クリップ / 調整レイヤーがあると GPU LGG を辞退するので、経路の違う絵を混ぜない。
    key.append(gpuDownstreamPending ? '\1' : '\0');
    return key;
}

} // namespace

namespace {
std::atomic<bool> rollingShutterDisabled{false};
std::atomic<quint64> rollingShutterCalls{0};

bool activeRollingShutterEffect(const VideoEffect &effect)
{
    return effect.enabled && effect.type == VideoEffectType::RollingShutterRepair
        && std::isfinite(effect.param1) && effect.param1 > 0.0
        && std::isfinite(effect.param3) && effect.param3 > 0.0;
}

// 64bit FNV-1a(fps キャッシュキーの先頭バイトハッシュ用)
quint64 rollingShutterHeadHash(const QByteArray &bytes)
{
    quint64 h = 14695981039346656037ULL;
    for (const char c : bytes) {
        h ^= static_cast<quint8>(c);
        h *= 1099511628211ULL;
    }
    return h;
}

double rollingShutterSourceFps(const ClipInfo &clip)
{
    // Same stream-rate priority as VideoPlayer::videoFrameDurationUs.
    // Generated frames have no stream metadata and use the 30 Hz fallback.
    double fps = 30.0;
    if (clip.filePath.isEmpty() || clip.filePath.startsWith(QStringLiteral("veditor://")))
        return fps;
    // 毎フレームの avformat_open_input を避けるキャッシュ。キーはパス + mtime + サイズ +
    // 先頭 4096 バイトの FNV-1a 64bit で、同じ mtime・サイズのままヘッダ(Y4M 等)が
    // 差し替わっても取り直す。先頭を読めない場合はキャッシュを参照も登録もしない。
    // 有効なレートを実際に取得できた時だけ入れ、
    // 開けない・stream info 失敗・動画ストリーム無し・レート不正(30 Hz フォールバック)は
    // 後で状態が変わる可能性があるのでキャッシュしない。
    static QMutex fpsCacheMutex;
    static QHash<QString, double> fpsCache;
    const QFileInfo info(clip.filePath);
    QString cacheKey;
    QFile headFile(clip.filePath);
    if (headFile.open(QIODevice::ReadOnly)) {
        const QByteArray head = headFile.read(4096);
        if (headFile.error() == QFileDevice::NoError) {
            cacheKey = clip.filePath + QLatin1Char('|')
                + QString::number(info.lastModified().toMSecsSinceEpoch()) + QLatin1Char('|')
                + QString::number(info.size()) + QLatin1Char('|')
                + QString::number(rollingShutterHeadHash(head), 16);
        }
        headFile.close();
    }
    if (!cacheKey.isEmpty()) {
        QMutexLocker locker(&fpsCacheMutex);
        const auto it = fpsCache.constFind(cacheKey);
        if (it != fpsCache.constEnd())
            return it.value();
    }
    AVFormatContext *format = nullptr;
    if (avformat_open_input(&format, clip.filePath.toUtf8().constData(), nullptr, nullptr) < 0)
        return fps;
    bool gotRate = false;
    if (avformat_find_stream_info(format, nullptr) >= 0) {
        for (unsigned i = 0; i < format->nb_streams; ++i) {
            const AVStream *stream = format->streams[i];
            if (stream->codecpar->codec_type != AVMEDIA_TYPE_VIDEO)
                continue;
            AVRational rate = stream->avg_frame_rate;
            if (rate.num <= 0 || rate.den <= 0)
                rate = stream->r_frame_rate;
            if (rate.num > 0 && rate.den > 0) {
                const double q = av_q2d(rate);
                if (std::isfinite(q) && q > 0.0) {
                    fps = q;
                    gotRate = true;
                }
            }
            break;
        }
    }
    avformat_close_input(&format);
    if (gotRate && !cacheKey.isEmpty()) {
        QMutexLocker locker(&fpsCacheMutex);
        fpsCache.insert(cacheKey, fps);
    }
    return fps;
}
} // namespace

namespace {
std::atomic<bool> meshWarpDisabled{false};
std::atomic<quint64> meshWarpCalls{0};

QImage applyClipMeshWarp(const QImage &source, const ClipInfo &clip,
                         double clipLocalSeconds = 0.0)
{
    const auto puppet = [&](const QImage &frame) {
        if (!clip.hasPuppetPins())
            return frame;
        if (!clip.uid.isEmpty() && puppet::hasRig(clip.uid))
            return puppet::renderPuppetFrame(frame, puppet::rigForClip(clip.uid), clipLocalSeconds);
        return puppetpin::applyNormalized(frame, clip.puppetPins);
    };
    if (source.isNull() || !hasActiveMeshWarp(clip))
        return puppet(source);
    MeshGrid pixels = clip.meshWarp;
    for (auto &row : pixels.controlPoints)
        for (QPointF &point : row) {
            point.setX(point.x() * source.width());
            point.setY(point.y() * source.height());
        }
    ++meshWarpCalls;
    return puppet(WarpDistortion::applyMeshWarp(source, pixels).convertToFormat(source.format()));
}
} // namespace

bool hasActiveMeshWarp(const ClipInfo &clip)
{
    return !meshWarpDisabled.load() && !clip.isAdjustment && clip.hasMeshWarp();
}
void setMeshWarpDisabledForTesting(bool disabled) { meshWarpDisabled.store(disabled); }
void resetMeshWarpInvocationCountForTesting() { meshWarpCalls.store(0); }
quint64 meshWarpInvocationCountForTesting() { return meshWarpCalls.load(); }

void setRollingShutterDisabledForTesting(bool disabled)
{
    rollingShutterDisabled.store(disabled);
}
void resetRollingShutterInvocationCountForTesting() { rollingShutterCalls.store(0); }
quint64 rollingShutterInvocationCountForTesting() { return rollingShutterCalls.load(); }

bool hasActiveRollingShutter(const ClipInfo &clip, double clipLocalSeconds)
{
    if (rollingShutterDisabled.load() || clip.isAdjustment)
        return false;
    bool contains = false;
    for (const VideoEffect &effect : clip.effects)
        contains |= effect.enabled && effect.type == VideoEffectType::RollingShutterRepair;
    if (!contains)
        return false;
    for (const VideoEffect &effect : clipanim::effectiveEffectsAt(clip, clipLocalSeconds))
        if (activeRollingShutterEffect(effect))
            return true;
    return false;
}

namespace {
// US-2401: the clip-local -> source mapping of the Echo / RollingShutter samples
// and its bounds: the clip's own mapper, or, for a top-level clip with a speed
// ramp (`ramp` set by the renderer), export's ramped interval mapping.
struct SampleSourceMap {
    const ClipInfo &clip;
    const RampSourceMapping *ramp;
    double at(double local) const
    {
        return ramp ? rampedSourceSecondInInterval(clip, ramp->interval,
                                                   local + ramp->localOffsetSec)
                    : clip.sourceSecondAtLocalTime(local);
    }
    double in() const { return ramp && ramp->interval ? ramp->interval->clipIn : clip.inPoint; }
    double out() const
    {
        if (ramp && ramp->interval)
            return ramp->interval->clipOut;
        return clip.outPoint > 0.0 ? clip.outPoint : clip.duration;
    }
};
} // namespace

QImage applyRollingShutterFromSource(
    const QImage &source, const VideoEffect &effect, const ClipInfo &clip,
    double localSeconds, double sourceSeconds,
    const EchoFrameProvider &provider, double sourceFps,
    const RampSourceMapping *rampMapping)
{
    if (rollingShutterDisabled.load() || clip.isAdjustment || source.isNull()
        || !provider || !activeRollingShutterEffect(effect))
        return source;
    const double fps = std::isfinite(sourceFps) && sourceFps > 0.0
        ? sourceFps : rollingShutterSourceFps(clip);
    const double step = 1.0 / fps;
    double sign = 1.0;
    auto sample = [&](double local) {
        if (local < -1e-9 || local >= clip.effectiveDuration() - 1e-9)
            return QImage();
        const SampleSourceMap map{clip, rampMapping};
        const double src = sourceSeconds + map.at(local) - map.at(localSeconds);
        const double sourceOut = map.out();
        if (src < map.in() - 1e-9 || src >= sourceOut - 1e-9)
            return QImage();
        return provider(src, qMax(0.0, local));
    };
    QImage neighbour = sample(localSeconds + step);
    if (neighbour.isNull()) {
        sign = -1.0;
        neighbour = sample(localSeconds - step);
    }
    if (neighbour.isNull())
        return source;
    const QSize estimateSize = source.size().scaled(480, 480, Qt::KeepAspectRatio);
    const QSize size = qMax(source.width(), source.height()) > 480
        ? estimateSize : source.size();
    const QImage currentSmall = source.scaled(size, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    const QImage nextSmall = neighbour.scaled(size, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    const auto flow = opticalflow::estimateFlow(currentSmall, nextSmall);
    if (flow.v.isEmpty())
        return source;
    opticalflow::FlowField correction;
    correction.width = source.width();
    correction.height = source.height();
    correction.v.resize(correction.width * correction.height);
    const double sx = double(source.width()) / size.width();
    const double sy = double(source.height()) / size.height();
    const double direction = effect.param2 >= 0.5 ? -1.0 : 1.0;
    for (int y = 0; y < correction.height; ++y) {
        const double tau = qBound(0.0, effect.param1, 1.0)
            * (double(y) / correction.height - 0.5) * direction;
        for (int x = 0; x < correction.width; ++x) {
            const double fx = x / sx, fy = y / sy;
            const int ix = int(fx), iy = int(fy);
            const double ax = fx - ix, ay = fy - iy;
            const QPointF v = (flow.at(ix, iy) * (1.0 - ax) + flow.at(ix + 1, iy) * ax) * (1.0 - ay)
                + (flow.at(ix, iy + 1) * (1.0 - ax) + flow.at(ix + 1, iy + 1) * ax) * ay;
            correction.v[y * correction.width + x] = QPointF(v.x() * sx, v.y() * sy)
                * (-tau * qBound(0.0, effect.param3, 1.0) * sign);
        }
    }
    ++rollingShutterCalls;
    // correction is a forward displacement; warpImage takes pull coordinates.
    return opticalflow::warpImage(source, correction, -1.0);
}

bool hasActiveEcho(const ClipInfo &clip, double clipLocalSeconds)
{
    bool containsEnabledEcho = false;
    for (const VideoEffect &effect : clip.effects) {
        if (effect.enabled && effect.type == VideoEffectType::Echo) {
            containsEnabledEcho = true;
            break;
        }
    }
    if (!containsEnabledEcho)
        return false;

    const QVector<VideoEffect> effects =
        clipanim::effectiveEffectsAt(clip, clipLocalSeconds);
    for (const VideoEffect &effect : effects) {
        if (effect.enabled && effect.type == VideoEffectType::Echo)
            return true;
    }
    return false;
}

QImage applyClipFxPackWithEcho(const QImage &graded, const ClipInfo &clip,
                               double clipLocalSeconds, double sourceSeconds,
                               const EchoFrameProvider &frameProvider,
                               const RampSourceMapping *rampMapping)
{
    // Adjustment layers have no clip-local source frame to re-fetch. Keep
    // Echo a no-op there while preserving every other effect's stack order.
    if (clip.isAdjustment)
        return applyClipFxPack(graded, clip, clipLocalSeconds);

    // US-1301: same per-clip LensDistortion edge fill as applyClipFxPack, held
    // across the whole prefix so the echo / rolling-shutter recursion sees it.
    const bool transparentEdge =
        std::any_of(clip.effects.begin(), clip.effects.end(), [](const VideoEffect &e) {
            return e.enabled && e.type == VideoEffectType::LensDistortion;
        })
        && roto::probeMediaHasAlpha(clip.filePath);

    auto stableEffectsAt = [&clip](double localSeconds) {
        // effectiveEffectsAt removes time-inactive effects, which destroys
        // their stack indices. Echo recursion needs stable indices so an
        // animated prefix is evaluated at each historical sample while later
        // effects remain after the blend.
        ClipInfo evaluationClip;
        evaluationClip.effects = clip.effects;
        evaluationClip.keyframes = clip.keyframes;
        for (VideoEffect &effect : evaluationClip.effects) {
            effect.startSec = -1.0;
            effect.endSec = -1.0;
        }
        return clipanim::effectiveEffectsAt(evaluationClip, localSeconds);
    };
    auto effectActiveAt = [](const VideoEffect &effect, double localSeconds) {
        return !(effect.startSec >= 0.0 && localSeconds < effect.startSec)
            && !(effect.endSec >= 0.0 && localSeconds > effect.endSec);
    };

    // Apply a prefix recursively so a second Echo sees the complete output of
    // every preceding effect, including an earlier Echo. The recursion always
    // decreases its effect limit, so it is finite and keeps no frame history.
    // Memoization lives only for this output frame: it removes exponential
    // duplicate decodes from stacked Echo effects without becoming a seek-
    // sensitive history/ring buffer.
    using PrefixCacheKey = std::tuple<int, quint64, quint64>;
    std::map<PrefixCacheKey, QImage> prefixCache;
    auto doubleBits = [](double value) {
        quint64 bits = 0;
        static_assert(sizeof(bits) == sizeof(value),
                      "double and quint64 must have equal width");
        std::memcpy(&bits, &value, sizeof(bits));
        return bits;
    };
    std::function<QImage(const QImage &, int, double, double)> applyPrefix;
    applyPrefix = [&](const QImage &input, int effectLimit,
                      double localSeconds, double currentSourceSeconds) {
        QImage result = input;
        const QVector<VideoEffect> effects = stableEffectsAt(localSeconds);
        const int boundedLimit = qMin(
            effectLimit, static_cast<int>(effects.size()));
        for (int effectIndex = 0; effectIndex < boundedLimit; ++effectIndex) {
            const VideoEffect &effect = effects[effectIndex];
            if (!effectActiveAt(clip.effects[effectIndex], localSeconds))
                continue;
            if (activeRollingShutterEffect(effect)) {
                const EchoFrameProvider prefixProvider = [&](double src, double loc) {
                    const QImage frame = frameProvider ? frameProvider(src, loc) : QImage();
                    return frame.isNull() ? frame : applyPrefix(frame, effectIndex, loc, src);
                };
                result = VideoEffectProcessor::blendEffectMask(result, applyRollingShutterFromSource(
                    result, effect, clip, localSeconds, currentSourceSeconds, prefixProvider,
                    /*sourceFps=*/0.0, rampMapping), effect);
                continue;
            }
            if (!effect.enabled || effect.type != VideoEffectType::Echo) {
                result = VideoEffectProcessor::applyEffect(result, effect);
                continue;
            }

            const double delaySec = std::isfinite(effect.param1)
                ? qBound(0.02, effect.param1, 2.0) : 0.1;
            const int count = qBound(
                1, static_cast<int>(std::round(effect.param2)), 8);
            const double decay = std::isfinite(effect.param3)
                ? qBound(0.0, effect.param3, 1.0) : 0.5;
            const int blend = qBound(0, effect.keyColor.red(), 3);
            QVector<QImage> echoes;
            echoes.reserve(count);

            // Tolerate the floating-point noise of localSeconds - i*delaySec
            // (e.g. 0.3 - 3*0.1 == -5.6e-17): a sample landing exactly on the
            // clip head or the source bounds is still valid.
            constexpr double kEchoBoundaryEps = 1e-9;
            for (int i = 1; i <= count; ++i) {
                // Echo delay is clip-local time. Mapping t-i*delay through the
                // clip handles reverse playback, speed ramps, and time remap;
                // a reversed clip naturally resolves to a larger source PTS.
                // The caller's currentSourceSeconds anchors the samples: when
                // its mapping differs from the shared ClipInfo mapper (the
                // ramp-less legacy export mapping), the echoes shift with the
                // base frame instead of drifting onto a different time axis.
                // With matching mappings the delta is exactly zero.
                // US-2401: a top-level clip with a speed ramp takes the delta
                // and the bounds from export's interval mapping (rampMapping),
                // so a sample is that mapping at the sample's local time.
                double sampleLocalSec = localSeconds - i * delaySec;
                if (sampleLocalSec < -kEchoBoundaryEps)
                    break;
                sampleLocalSec = qMax(0.0, sampleLocalSec);
                const SampleSourceMap map{clip, rampMapping};
                const double sourceIn = map.in();
                const double sourceOut = map.out();
                const bool hasSourceBounds = sourceOut > sourceIn;
                const double sampleSourceSec = hasSourceBounds
                    ? currentSourceSeconds
                        + (map.at(sampleLocalSec) - map.at(localSeconds))
                    : currentSourceSeconds
                        + (clip.reversed ? 1.0 : -1.0) * i * delaySec;
                if (hasSourceBounds
                    && (sampleSourceSec < sourceIn - kEchoBoundaryEps
                        || sampleSourceSec > sourceOut + kEchoBoundaryEps)) {
                    continue;
                }

                const PrefixCacheKey cacheKey{
                    effectIndex, doubleBits(sampleLocalSec),
                    doubleBits(sampleSourceSec)};
                const auto cached = prefixCache.find(cacheKey);
                QImage echoFrame;
                if (cached != prefixCache.end()) {
                    echoFrame = cached->second;
                } else {
                    echoFrame = frameProvider
                        ? frameProvider(sampleSourceSec, sampleLocalSec)
                        : QImage();
                    if (!echoFrame.isNull()) {
                        echoFrame = applyPrefix(
                            echoFrame, effectIndex,
                            sampleLocalSec, sampleSourceSec);
                    }
                    prefixCache.emplace(cacheKey, echoFrame);
                }
                // Keep null entries so composeEcho retains the decay^i
                // exponent when one individual decode fails.
                echoes.append(echoFrame);
            }

            result = VideoEffectProcessor::blendEffectMask(
                result, composeEcho(result, echoes, decay, blend), effect);
        }
        return result;
    };

    const VideoEffectProcessor::TransparentEdgeFillScope edgeFill(transparentEdge);
    return applyPrefix(
        graded, static_cast<int>(clip.effects.size()),
        clipLocalSeconds, sourceSeconds)
        .convertToFormat(QImage::Format_RGBA8888);
}

namespace {

QImage applyAdjustmentClipStack(const QImage &lowerComposite,
                                const ActiveAdjustmentClip &adjustment)
{
    if (lowerComposite.isNull() || !adjustment.clip)
        return lowerComposite;
    const QImage adjusted = applyClipFxPack(lowerComposite, *adjustment.clip,
                                            adjustment.localSec);
    if (adjusted.isNull() || adjusted.size() != lowerComposite.size())
        return adjusted;

    QImage out = adjusted.convertToFormat(QImage::Format_ARGB32);
    const QImage alphaSource = lowerComposite.convertToFormat(QImage::Format_ARGB32);
    for (int y = 0; y < out.height(); ++y) {
        QRgb *dst = reinterpret_cast<QRgb *>(out.scanLine(y));
        const QRgb *src = reinterpret_cast<const QRgb *>(alphaSource.constScanLine(y));
        for (int x = 0; x < out.width(); ++x)
            dst[x] = qRgba(qRed(dst[x]), qGreen(dst[x]), qBlue(dst[x]), qAlpha(src[x]));
    }
    return out.convertToFormat(QImage::Format_RGBA8888);
}

} // namespace

QImage applyAdjustmentClipsAtTrack(const QImage &input,
                                   const QVector<ActiveAdjustmentClip> &adjustments,
                                   int trackIndex)
{
    QImage out = input;
    for (int i = 0; i < adjustments.size(); ++i) {
        const ActiveAdjustmentClip &adjustment = adjustments[i];
        if (adjustment.trackIndex != trackIndex)
            continue;
        // 同じトラックの後ろの調整クリップにエフェクトがあれば、この段の GPU Blur / Bloom は辞退する。
        const bool laterOnTrack = std::any_of(adjustments.begin() + i + 1, adjustments.end(),
            [trackIndex](const ActiveAdjustmentClip &later) {
                return later.trackIndex == trackIndex && clipHasEnabledEffect(later.clip);
            });
        const GpuDownstreamScope downstream(laterOnTrack);
        out = applyAdjustmentClipStack(
            out.convertToFormat(QImage::Format_RGBA8888),
            adjustment);
    }
    return out;
}

namespace {

// S7 — PER-CLIP MASK stage (driven by motion-tracker data for animation).
// Apply the clip's genuine AE/Premiere-style compositing mask to its
// already-graded+FX'd NATIVE frame, BEFORE the frame is scaled onto the
// shared canvas and composited over lower tracks.
//
// PIPELINE ORDER — proven against the preview:
//   A per-clip "Mask" in AE/Premiere cuts THAT layer's alpha (the masked-out
//   region becomes transparent) BEFORE the layer is composited onto the
//   tracks beneath it. The authoritative preview composites every video
//   track via VideoPlayer::composeMultiTrackFrame (called at
//   src/VideoPlayer.cpp:3833) using CompositionMode_SourceOver against an
//   ARGB32_Premultiplied canvas (src/VideoPlayer.cpp:4558-4579) — i.e. an
//   upper track's transparent pixels let the lower track show through. For
//   that SourceOver stack to reveal the lower track exactly where the mask
//   cuts the upper clip, the alpha must already be zeroed on the upper
//   clip's frame at composite time. So the per-clip mask is applied to the
//   clip's native frame AFTER grade (gradeClipNativeFrame, CC->LUT) and FX
//   (applyClipFxPack) but BEFORE scale + the multi-track SourceOver
//   composite — the same per-source-pixel position grade/FX occupy, and
//   strictly before the S6 adjustment-grade/text stages (which run on the
//   already-composited canvas). The GPU preview's US-EF-2 uMask* uniforms
//   are a SEPARATE feature (a single GLOBAL grade-localisation wrap,
//   color=mix(ungraded,color,weight) at GLPreview.cpp:886-907 — it does NOT
//   alpha-cut and is not per-clip), so it is intentionally NOT the
//   comparator here; the genuine per-clip compositing-mask SSOT is
//   MaskSystem::applyMask.
//
// GENUINE API (no re-implementation of rasterisation / feather / combine):
//   1. MaskSystem::generateMaskImage(masks, canvasSize) — the genuine mask
//      rasteriser (shape draw + feather + expansion + opacity + invert +
//      mode-combine, src/MaskSystem.cpp:381-468). Produces a Grayscale8
//      matte (255=visible, 0=masked).
//   2. MaskSystem::applyMask(frame, matte) — the genuine matte applicator
//      (multiplies the layer RGB+alpha by the matte, src/MaskSystem.cpp:
//      474-509). Returns ARGB32_Premultiplied.
//
// MOTION-TRACKING ANIMATION: when the clip carries tracker data, the genuine
// TrackingResult::positionAtTime(timeSec) (src/MotionTracker.cpp:20-45)
// gives the tracked rect at this frame's time. The mask shapes are
// translated by the tracked-centre DELTA relative to the first tracked
// frame (regions.first()) — the exact "offset the mask so it follows the
// tracked feature" semantics MotionTracker::applyToOverlay uses
// (src/MotionTracker.cpp:432-456: centre-follows-tracked-centre). Tracker
// rects are in SOURCE-pixel space and the mask is rasterised in the same
// NATIVE source-resolution canvas, so the delta is applied directly with
// no scale conversion. Empty tracker data == static mask (delta = 0).
//
// GATING mirrors hasLut()/Exporter (src/Exporter.cpp:473-474): a clip with
// no mask (maskSystem.masks() empty) returns the input UNTOUCHED — no
// generateMaskImage, no applyMask, no format round-trip — so a clip with no
// mask stays byte-identical to S2..S6 (MSE 0 preserved, no regression).
QImage applyClipMask(const QImage &frame, const ClipInfo &clip, double sourceSec)
{
    if (!clip.hasMask())
        return frame;                        // strict no-op == S2..S6 byte path

    const QSize canvasSize = frame.size();
    if (canvasSize.isEmpty())
        return frame;

    // Motion-tracker delta: translate the mask so it follows the tracked
    // feature, exactly like MotionTracker::applyToOverlay offsets a rect to
    // the tracked centre. Delta is (tracked-centre @now) − (tracked-centre
    // @first tracked frame), in native source pixels. No tracker data ->
    // zero delta -> static mask.
    QPointF trackDelta(0.0, 0.0);
    const TrackingResult &trk = clip.maskTrackingData;
    if (!trk.isEmpty()) {
        const QRect now0 = trk.positionAtTime(sourceSec);
        const QRect base0 = trk.regions.first().rect;
        if (!now0.isNull() && !base0.isNull()) {
            const QPointF nowC(now0.x() + now0.width()  / 2.0,
                               now0.y() + now0.height() / 2.0);
            const QPointF baseC(base0.x() + base0.width()  / 2.0,
                                base0.y() + base0.height() / 2.0);
            trackDelta = nowC - baseC;
        }
    }

    // Build the masks to rasterise. When the tracker moved, translate every
    // shape's rect + polygon/path points by the tracked delta (genuine
    // "mask follows tracker" animation). The genuine rasteriser then draws
    // the shifted shapes — feather/expansion/opacity/invert/combine math is
    // untouched (real MaskSystem code does it).
    QVector<Mask> masks = clip.maskSystem.masks();
    if (!trackDelta.isNull()) {
        for (Mask &m : masks) {
            m.rect.translate(trackDelta);
            for (QPointF &p : m.points)
                p += trackDelta;
        }
    }

    // Genuine rasterise + alpha application. The helper delegates the 8-bit
    // raster SSOT to MaskSystem and preserves RGBA64_Premultiplied when the
    // HDR/16-bit renderer asks for a 16-bit layer.
    const QImage masked = clipmask::applyRasterAlphaMask(frame, masks);
    if (masked.isNull())
        return frame;
    if (tlrcompose16::isRgba64Format(masked.format()))
        return masked;
    return masked.convertToFormat(QImage::Format_RGBA8888);
}

} // namespace

// S6 — ADJUSTMENT-LAYER stage. Apply the cumulative grade of every
// adjustment layer covering `usec` exactly where the GPU preview applies it.
//
// PIPELINE ORDER — proven against the preview:
//   The preview composites every video track into one canvas
//   (VideoPlayer::composeMultiTrackFrame, called at VideoPlayer.cpp:3833),
//   then GLPreview paints that canvas through the grade shader. Inside
//   GLPreview::paintGL the per-clip grade uniforms (Lift/Gamma/Gain, White
//   Balance, Vignette) are MERGED with the adjustment-layer composite at
//   GLPreview.cpp:2124-2167 (`composeAdjustmentLayersAt(m_timeline->
//   adjustmentLayers(), tlUs)` then the comp.gradingEnabled merge block).
//   So the adjustment-layer grade lands AFTER the multi-track composite,
//   over the stacked frame — never per source clip. This SSOT therefore
//   applies it to the ALREADY-composited canvas.
//
// GENUINE API: the composite itself is produced by the very function the
// preview calls — composeAdjustmentLayersAt (NOT re-implemented). The
// composite is then realised on pixels through the genuine CPU grading SSOT
// VideoEffectProcessor::applyColorCorrection (the exact CPU twin S4 proved
// matches the grade shader). The composite slider -> ColorCorrection field
// translation uses the SAME documented mapping the GLPreview merge uses:
//   * Lift:  GLPreview.cpp:2145 takes `liftU = comp.lift[ch]*0.5` and adds
//     it to m_liftGammaGain[0] (which setLiftGammaGain, GLPreview.cpp:3685,
//     fills as values[0][ch]*0.5). applyColorCorrection applies lift as
//     `r += cc.liftR*0.5` (VideoEffect.cpp:190) — the identical *0.5. So
//     comp.lift[ch] maps directly onto cc.liftR/G/B.
//   * Gain:  GLPreview.cpp:2147 takes `gainU = pow(2, comp.gain[ch]*2)`;
//     applyColorCorrection applies gain as `r *= pow(2, cc.gainR*2)`
//     (VideoEffect.cpp:205) — identical. So comp.gain[ch] maps directly
//     onto cc.gainR/G/B.
//   (gamma/WB/vignette use the same composite but the grade-shader applies
//   WB/vignette in stages applyColorCorrection models differently; this
//   SSOT scopes the adjustment grade to the lift+gain channels whose CPU
//   twin is byte-faithful, exactly as S4 scoped CC to the parameters with a
//   proven CPU analogue. Index order matches AdjustmentLayer: 0=R,1=G,2=B.)
//
// GATING: an empty / all-disabled adjustment-layer set yields
// comp.gradingEnabled=false (AdjustmentLayer.cpp:134-148); we then return
// the input UNTOUCHED so a clip with no adjustment layer stays byte-identical
// to S2/S3/S4/S5 (no format round-trip, no rounding).
namespace {

// applyAdjustmentLayers が掛ける補正。無効か恒等なら既定値 (isDefault())。
ColorCorrection adjustmentLayersCorrection(const QVector<AdjustmentLayer> &layers, qint64 usec)
{
    const AdjustmentLayerComposite comp =
        composeAdjustmentLayersAt(layers, usec);
    ColorCorrection cc;                       // identity
    if (!comp.gradingEnabled)
        return cc;

    // Translate the genuine composite into a ColorCorrection using the
    // documented GLPreview merge mapping (see header comment). Lift + gain
    // channels only — the parameters whose CPU twin in applyColorCorrection
    // is byte-faithful to the grade shader (S4-proven).
    cc.liftR = comp.lift[0];  cc.liftG = comp.lift[1];  cc.liftB = comp.lift[2];
    cc.gainR = comp.gain[0];  cc.gainG = comp.gain[1];  cc.gainB = comp.gain[2];
    return cc;
}

} // namespace

QImage applyAdjustmentLayers(const QImage &composited,
                             const QVector<AdjustmentLayer> &layers,
                             qint64 usec)
{
    // strict no-op == S2..S5 byte path when disabled or identity.
    const ColorCorrection cc = adjustmentLayersCorrection(layers, usec);
    if (cc.isDefault())
        return composited;

    // Genuine CPU grading SSOT — the very function S4 proved is the grade
    // shader's CPU twin. applyColorCorrection emits Format_RGB888; restore
    // the canvas format the caller/contract expects (S2's RGBA8888).
    const QImage graded = VideoEffectProcessor::applyColorCorrection(composited, cc);
    return graded.convertToFormat(QImage::Format_RGBA8888);
}

namespace {

// US-2110 / US-2112: a nested pass's grade. Its composite is a layer of the parent
// stack, so the grade above (whose RGB888 round trip makes every pixel opaque) must
// keep the child's alpha: the colour is graded straight (RGBA8888) and each pixel
// takes back its alpha; a fully transparent pixel stays the original pixel.
QImage applyAdjustmentLayersKeepingAlpha(const QImage &composited,
                                         const QVector<AdjustmentLayer> &layers,
                                         qint64 usec)
{
    const QImage straight = composited.convertToFormat(QImage::Format_RGBA8888);
    QImage graded = applyAdjustmentLayers(straight, layers, usec);
    if (graded.cacheKey() == straight.cacheKey())
        return composited;                    // no grade: the input untouched
    if (graded.format() != QImage::Format_RGBA8888 || graded.size() != straight.size())
        return graded;
    for (int y = 0; y < straight.height(); ++y) {
        const uchar *src = straight.constScanLine(y);
        uchar *dst = graded.scanLine(y);
        for (int x = 0; x < straight.width(); ++x) {
            const uchar alpha = src[4 * x + 3];
            if (alpha == 0)
                std::memcpy(dst + 4 * x, src + 4 * x, 4);
            else
                dst[4 * x + 3] = alpha;
        }
    }
    return graded;
}

// S6 — TEXT-OVERLAY stage. Bake the V1 active clip's text overlays exactly
// where the GPU preview bakes them.
//
// PIPELINE ORDER — proven against the preview: the multi-track composite
// produces the canvas (VideoPlayer.cpp:3833), which is handed to
// displayFrame(); displayFrame calls composeFrameWithOverlays on it at
// VideoPlayer.cpp:1911. So text overlays bake STRICTLY LAST — on top of the
// fully-composited (and adjustment-graded) frame.
//
// GENUINE API: the overlays are baked through textbake::bakeOverlays — the
// EXACT font/layout/keyframe/outline/gradient code extracted verbatim from
// the authoritative preview baker VideoPlayer::composeFrameWithOverlays
// (which now delegates to this same free function). The math is NOT
// duplicated: preview and export run the IDENTICAL baking code, so S6
// export-vs-preview text parity holds by construction. Crucially this is a
// FREE function with no QWidget — renderFrameAt runs on the RenderQueue
// WORKER THREAD (RenderQueue::startRenderPipe), and constructing a
// VideoPlayer (a QWidget) off the GUI thread is Qt undefined behaviour.
// fontScale = 1.0 and hiddenIdx = -1 reproduce EXACTLY what the prior
// VideoPlayer-seam path produced in this headless/export context (m_glPreview
// was null -> fontScale 1.0; the seam forced m_hiddenTextOverlayIndex = -1).
//
// SOURCE OF OVERLAYS: identical to the preview harvest — MainWindow reads
// the first video clip's textManager.overlays() and feeds setTextOverlays
// (src/MainWindow.cpp:994-997). This SSOT reads the SAME V1 active clip's
// TextManager so an export bakes exactly the overlays the preview shows.
//
// GATING: no V1 clip / empty TextManager -> nothing to bake -> return the
// input UNTOUCHED so a clip with no text stays byte-identical to S2..S5.
QImage applyTextOverlays(const QImage &composited,
                         qint64 usec,
                         const ClipInfo *activeTextOwner,
                         const QVector<EnhancedTextOverlay> &generatedCaptions)
{
    // The genuine text baker drives off a timeline-second playhead; pass it
    // the SAME timeline seconds renderFrameAt resolved the frame at.
    const double nowSec = static_cast<double>(usec) / 1'000'000.0;

    // Bake via the shared SSOT text baker — the SAME code the preview's
    // VideoPlayer::composeFrameWithOverlays now delegates to. NO VideoPlayer,
    // NO QWidget: safe on the RenderQueue worker thread. fontScale = 1.0 /
    // hiddenIdx = -1 == exactly what the prior headless seam produced.
    QImage result = composited;
    if (activeTextOwner && activeTextOwner->textManager.count() > 0) {
        result = textbake::bakeOverlays(
            result, activeTextOwner->textManager.overlays(), nowSec,
            /*hiddenIdx=*/-1, /*fontScale=*/1.0);
    }
    if (!generatedCaptions.isEmpty()) {
        result = textbake::bakeOverlays(
            result, generatedCaptions, nowSec,
            /*hiddenIdx=*/-1, /*fontScale=*/1.0);
    }
    return result;
}

} // namespace

// Locate the clip on a single track active at `targetSec`. Returns the clip
// index plus its timeline-start, or -1. Mirrors the S2 footprint walk
// (ClipInfo::leadInSec + effectiveDuration(), Timeline.h:124-127). The
// `clampToFirst` flag reproduces S2's behaviour of clamping a request at/before
// t=0 onto the first clip so a leading gap still yields a frame.
int activeClipOnTrack(const QVector<ClipInfo> &clips, double targetSec,
                      bool clampToFirst, double *clipTimelineStart)
{
    if (clips.isEmpty())
        return -1;

    double cursor = 0.0;
    for (int i = 0; i < clips.size(); ++i) {
        const double clipStart = cursor + clips[i].leadInSec;
        const double clipEnd = clipStart + clips[i].effectiveDuration();
        if (targetSec >= clipStart && targetSec < clipEnd) {
            *clipTimelineStart = clipStart;
            return i;
        }
        cursor = clipEnd;
    }
    if (clampToFirst && targetSec <= 0.0) {
        *clipTimelineStart = clips[0].leadInSec;
        return 0;
    }
    return -1;
}

double rampedSourceSecondInInterval(const ClipInfo &clip, const OverlapInterval *interval,
                                    double intervalLocalSec)
{
    if (!interval)
        return clip.sourceSecondAtLocalTime(intervalLocalSec);
    // Built like the reverse branch of overlapSourceSecond: the interval's
    // (borrowed) bounds and speed, the clip's ramp.
    ClipInfo mapped{};
    mapped.inPoint = interval->clipIn;
    mapped.outPoint = mapped.duration = interval->clipOut;
    mapped.speed = interval->speed;
    mapped.speedRamp = clip.speedRamp;
    return mapped.sourceSecondAtLocalTime(intervalLocalSec);
}

namespace {

// US-2401: a clip whose export source time follows its speed ramp in a top-level
// pass. Time remap still wins, reversed clips keep the reverse-composition
// branch, and a sequence reference's own ramp never maps its child timeline.
bool exportRampMapsClip(const ClipInfo &clip)
{
    return !clip.speedRamp.isIdentity() && clip.timeRemapCurve.keys.isEmpty()
        && !clip.reversed && !clip.isSequenceReference();
}

double sourceSecondForClipAtLocalTime(const ClipInfo &clip, double localSec,
                                      bool reverseCompositionActive)
{
    if (reverseCompositionActive)
        return clip.sourceSecondAtLocalTime(localSec);

    // Preserve the legacy export path byte-for-byte while reverse playback
    // is OFF. The shared ClipInfo mapper is entered only when this clip or an
    // ancestor/descendant sequence participates in reverse composition.
    const double sourceOut = (clip.outPoint > 0.0) ? clip.outPoint : clip.duration;
    if (clip.timeRemapCurve.keys.isEmpty())
        return clip.inPoint + localSec * clip.speed;
    const double remappedLocal =
        qMax(0.0, clip.timeRemapCurve.srcTimeAt(qMax(0.0, localSec)));
    if (sourceOut <= clip.inPoint)
        return clip.inPoint;
    return qBound(clip.inPoint, clip.inPoint + remappedLocal, sourceOut);
}

// Match VideoPlayer::entryLocalPositionUs within the borrowed interval.
// Direct reverse clips keep their original trim; flattened sequence entries
// instead map through the expanded interval's source range.
double overlapSourceSecond(const OverlapInterval &iv, const ClipInfo &clip,
                           double localSec, bool reverseCompositionActive,
                           bool topLevel)
{
    if (reverseCompositionActive && (clip.reversed || clip.isSequenceReference())) {
        ClipInfo mapped{};
        if (!clip.isSequenceReference()) {
            mapped = clip;
        } else {
            mapped.inPoint = iv.clipIn;
            mapped.outPoint = mapped.duration = iv.clipOut;
            mapped.speed = iv.speed;
        }
        mapped.reversed = true;
        return mapped.sourceSecondAtLocalTime(localSec);
    }
    if (topLevel && !reverseCompositionActive && exportRampMapsClip(clip))
        return rampedSourceSecondInInterval(clip, &iv, localSec);
    return qBound(iv.clipIn, iv.clipIn + localSec * iv.speed, iv.clipOut);
}

QString renderClipId(int trackIdx, int clipIdx)
{
    // RM-1.1: same shared formula as MainWindow::brushClipId and
    // RenderQueue's carrier loop (src/TrackMatteKey.h) — cannot drift.
    return trackMatteClipKey(trackIdx, clipIdx);
}

QString renderScopedClipId(int trackIdx,
                           int clipIdx,
                           int sequenceDepth,
                           const QVector<QString> &sequenceStack)
{
    const QString localId = renderClipId(trackIdx, clipIdx);
    if (sequenceDepth <= 0 || sequenceStack.isEmpty())
        return localId;

    QString scope;
    for (const QString &id : sequenceStack) {
        if (id.isEmpty())
            continue;
        if (!scope.isEmpty())
            scope += QLatin1Char('/');
        scope += id;
    }
    return scope.isEmpty()
        ? localId
        : QStringLiteral("sequence:%1:%2").arg(scope, localId);
}

// TM-8: the track-matte wiring is now intrinsic to the Timeline, its single
// source of truth. MainWindow writes it through Timeline::setTrackMatteEntries
// (GUI preview path), and RenderQueue::resolveTimeline rebuilds it after
// loading a project into a parentless Timeline (queue / file /
// batch export path). This runs on the RenderQueue WORKER thread and
// touches NOTHING but the Timeline's own QHash — no MainWindow, no
// QObject::parent() walk, no QWidget deref off the worker thread. That
// kills the C2 data race AND the C1 edit≠export divergence (the parentless
// export Timeline previously returned nullptr here → matte silently
// dropped). The QHash is keyed by "trackIdx:clipIdx" (== renderClipId).
//
// RM-3: returns the QHash BY VALUE (a cheap Qt COW snapshot). The old
// signature returned a pointer into the live Timeline member; with
// Timeline::trackMatteEntries() now returning by value that would dangle,
// and more importantly a worker-thread reader must not alias a hash the
// GUI thread may be reassigning. The caller binds the snapshot to a local.
QHash<QString, TimelineTrackMatteEntry> trackMatteClipEntriesForTimeline(const Timeline *timeline)
{
    if (!timeline)
        return {};
    return timeline->trackMatteEntries();
}

QHash<QString, QString> clipParentEntriesForTimeline(const Timeline *timeline)
{
    if (!timeline)
        return {};
    return timeline->clipParentEntries();
}

bool sameTransform(const clipgeom::ClipTransform &a,
                   const clipgeom::ClipTransform &b)
{
    return a.videoScale == b.videoScale
        && a.videoDx == b.videoDx
        && a.videoDy == b.videoDy
        && a.rotationDeg == b.rotationDeg;
}

// G3: per-layer placement now delegates to the canonical clipgeom SSOT
// (src/ClipGeometry.h). videoDx/videoDy stay NORMALIZED fractions of the
// canvas, the anchor stays the canvas centre, and — unlike the prior inline
// math — rotationDeg (== ClipInfo::rotation2DDegrees) IS now applied, so a
// rotated clip exports with its rotation. clipgeom::renderLayer returns a
// canvas-sized ARGB32_Premultiplied image with `rgb` placed; the SourceOver
// stacking below is unchanged.
QImage renderOverlayLayerImage(const QImage &rgb, double videoScale,
                               double videoDx, double videoDy,
                               double rotationDeg, const QSize &canvasSize)
{
    if (rgb.isNull() || canvasSize.isEmpty())
        return QImage();

    const clipgeom::ClipTransform t{videoScale, videoDx, videoDy, rotationDeg};
    return clipgeom::renderLayer(rgb, t, canvasSize, /*smooth=*/true);
}

struct RenderTrackSnapshot {
    QVector<ClipInfo> clips;
    bool hidden = false;
};

constexpr int kMaxNestedSequenceDepth = 8;

// US-2112: the non-active sequences' parked roto / matte / parent sidecars, taken once per
// frame (a COW snapshot, like the matte table); a nested pass draws its own sequence's.
using ParkedSidecars = QHash<QString, Timeline::SequenceSidecars>;

QImage transparentFrame(QSize size)
{
    if (size.isEmpty())
        return QImage();
    QImage image(size, QImage::Format_RGBA8888);
    image.fill(Qt::transparent);
    return image;
}

const TimelineSequence *findSequenceById(const QVector<TimelineSequence> &sequences,
                                         const QString &id)
{
    for (const TimelineSequence &sequence : sequences) {
        if (sequence.id == id)
            return &sequence;
    }
    return nullptr;
}

QVector<RenderTrackSnapshot> snapshotsFromTimeline(const Timeline *timeline)
{
    QVector<RenderTrackSnapshot> snapshots;
    if (!timeline)
        return snapshots;
    const QVector<TimelineTrack *> &tracks = timeline->videoTracks();
    snapshots.reserve(tracks.size());
    for (const TimelineTrack *track : tracks) {
        RenderTrackSnapshot snapshot;
        if (track) {
            snapshot.clips = track->clips();
            snapshot.hidden = track->isHidden();
        }
        snapshots.append(snapshot);
    }
    return snapshots;
}

QVector<RenderTrackSnapshot> snapshotsFromSequence(const TimelineSequence &sequence)
{
    QVector<RenderTrackSnapshot> snapshots;
    snapshots.reserve(sequence.videoTracks.size());
    for (const QVector<ClipInfo> &trackClips : sequence.videoTracks) {
        RenderTrackSnapshot snapshot;
        snapshot.clips = trackClips;
        snapshots.append(snapshot);
    }
    return snapshots;
}

QImage renderFrameFromTracks(const Timeline *timeline,
                             const QVector<RenderTrackSnapshot> &tracks,
                             const QVector<EnhancedTextOverlay> &generatedCaptions,
                             qint64 usec,
                             QSize outSize,
                             int sequenceDepth,
                             const QVector<TimelineSequence> &sequenceSnapshot,
                             QVector<QString> &sequenceStack,
                             const QVector<Light3DState> &projectLights,
                             const QVector3D &projectLightViewPosition,
                             bool applyTimelineGlobals,
                             bool applyProjectLighting,
                             bool sampleFromLeftBoundary,
                             const ParkedSidecars &parkedSidecars,
                             const Timeline::SequenceSidecars *nestedSidecars);

QString resolveSequenceRefIdForRender(const ClipInfo &clip)
{
    if (!clip.sequenceRefId.isEmpty())
        return clip.sequenceRefId;
    return timeline_nesting::sequenceIdFromClipFilePath(clip.filePath);
}

bool sequenceContainsReversedVideoClip(
    const QVector<TimelineSequence> &sequences,
    const QString &sequenceId,
    QVector<QString> &visited,
    int depth = 0)
{
    if (sequenceId.isEmpty() || depth > kMaxNestedSequenceDepth
        || visited.contains(sequenceId)) {
        return false;
    }
    const TimelineSequence *sequence = findSequenceById(sequences, sequenceId);
    if (!sequence)
        return false;

    visited.append(sequenceId);
    for (const QVector<ClipInfo> &track : sequence->videoTracks) {
        for (const ClipInfo &child : track) {
            if (child.reversed) {
                visited.removeLast();
                return true;
            }
            if (!child.isSequenceReference())
                continue;
            if (sequenceContainsReversedVideoClip(
                    sequences, resolveSequenceRefIdForRender(child),
                    visited, depth + 1)) {
                visited.removeLast();
                return true;
            }
        }
    }
    visited.removeLast();
    return false;
}

bool clipParticipatesInReverseComposition(
    const ClipInfo &clip,
    const QVector<TimelineSequence> &sequences)
{
    if (clip.reversed)
        return true;
    if (!clip.isSequenceReference())
        return false;
    QVector<QString> visited;
    return sequenceContainsReversedVideoClip(
        sequences, resolveSequenceRefIdForRender(clip), visited);
}

QImage renderSequenceReferenceFrame(const Timeline *timeline,
                                    const ClipInfo &clip,
                                    double sourceSec,
                                    QSize outSize,
                                    int sequenceDepth,
                                    const QVector<TimelineSequence> &sequenceSnapshot,
                                    QVector<QString> &sequenceStack,
                                    const QVector<Light3DState> &projectLights,
                                    const QVector3D &projectLightViewPosition,
                                    bool sampleFromLeftBoundary,
                                    const ParkedSidecars &parkedSidecars)
{
    if (!timeline || outSize.isEmpty())
        return QImage();

    const QString refId = resolveSequenceRefIdForRender(clip);
    if (refId.isEmpty())
        return QImage();

    if (sequenceDepth + 1 > kMaxNestedSequenceDepth
        || sequenceStack.contains(refId)) {
        return transparentFrame(outSize);
    }

    const TimelineSequence *sequence = findSequenceById(sequenceSnapshot, refId);
    if (!sequence)
        return transparentFrame(outSize);

    sequenceStack.append(refId);
    const qint64 childUsec = qMax<qint64>(
        0, qRound64(qMax(0.0, sourceSec) * 1'000'000.0));
    const Timeline::SequenceSidecars nestedSidecars = parkedSidecars.value(refId);
    const QImage rendered = renderFrameFromTracks(
        timeline,
        snapshotsFromSequence(*sequence),
        sequence->generatedCaptionOverlays,
        childUsec,
        outSize,
        sequenceDepth + 1,
        sequenceSnapshot,
        sequenceStack,
        projectLights,
        projectLightViewPosition,
        /*applyTimelineGlobals=*/false,
        // The nested result is lit once as the sequence-reference layer in
        // the parent stack. Applying it in both stacks would double-light it.
        /*applyProjectLighting=*/false,
        sampleFromLeftBoundary,
        parkedSidecars,
        &nestedSidecars);
    sequenceStack.removeLast();

    return rendered.isNull() ? transparentFrame(outSize) : rendered;
}

QImage renderClipSourceFrame(const Timeline *timeline,
                             const ClipInfo &clip,
                             double sourceSec,
                             double clipLocalSec,
                             QSize outSize,
                             int sequenceDepth,
                             const QVector<TimelineSequence> &sequenceSnapshot,
                             QVector<QString> &sequenceStack,
                             const QVector<Light3DState> &projectLights,
                             const QVector3D &projectLightViewPosition,
                             bool sampleFromLeftBoundary,
                             const ParkedSidecars &parkedSidecars,
                             bool rampEofHold = false)
{
    if (creative::hasAnyActiveConfig() && !clip.uid.isEmpty()) {
        const creative::ClipCreativeConfig ccfg = creative::configForClip(clip.uid);
        if (ccfg.posterizeTime.enabled) {
            const double qLocal = creative::quantizePosterizeTime(clipLocalSec, ccfg.posterizeTime);
            const double deltaLocal = qLocal - clipLocalSec;
            clipLocalSec = qLocal;
            const double spd = clip.speed > 0.0 ? clip.speed : 1.0;
            sourceSec = qMax(clip.inPoint, sourceSec + (clip.reversed ? -deltaLocal : deltaLocal) * spd);
        }
    }
    if (!clip.shapes.isEmpty())
        return ShapeLayer::renderShapesToImage(clip.shapes, outSize, clipLocalSec);
    if (extgen::isExternalGeneratorFilePath(clip.filePath))
        return extgen::renderGeneratorClipFrame(clip, clipLocalSec, outSize, timeline);

    // `sampleFromLeftBoundary` carries an ancestor sequence's source-time
    // direction. Compose it with this clip's resolved local direction. The
    // special gate preserves the historic renderer exactly when no reverse
    // operation participates, including legacy descending time-remap curves.
    const bool reverseCompositionActive = sampleFromLeftBoundary
        || clipParticipatesInReverseComposition(clip, sequenceSnapshot);
    bool resolvedSampleFromLeft = false;
    if (reverseCompositionActive) {
        resolvedSampleFromLeft = sampleFromLeftBoundary
            != clip.sourceTimeRunsBackwardAtLocalTime(clipLocalSec);
    }
    if (clip.isSequenceReference()) {
        return renderSequenceReferenceFrame(
            timeline, clip, sourceSec, outSize, sequenceDepth, sequenceSnapshot,
            sequenceStack, projectLights, projectLightViewPosition,
            resolvedSampleFromLeft, parkedSidecars);
    }
    // A still has one decoded frame, not footage handles with later PTS.
    // Transition-bearing stills must hold that frame throughout the borrowed
    // interval. Gate this on transitions to preserve every legacy no-
    // transition decode path (including its failure behaviour) byte-for-byte.
    if (clip.leadIn.type != TransitionType::None
        || clip.trailOut.type != TransitionType::None) {
        const QImage still = readTransitionStillFrame(clip.filePath);
        if (!still.isNull()) return still;
    }
    const QImage decoded = decodeClipFrameNative(
        clip.filePath, sourceSec,
        resolvedSampleFromLeft, clip.inPoint,
        /*strictFlushPts=*/rampEofHold && !resolvedSampleFromLeft);
    // US-2401: a ramp above 1 holds its interval's clipOut once the source is
    // used up; at the end of the file no frame starts at or after it, so the
    // hold is the last frame before it. Only the top-level ramp-mapped layer
    // (rampEofHold); nested passes and the preview's Echo source keep HEAD's.
    if (decoded.isNull() && rampEofHold && !resolvedSampleFromLeft)
        return decodeClipFrameNative(clip.filePath, sourceSec,
                                     /*usePreviousSourceFrame=*/true, clip.inPoint);
    return decoded;
}

// Roto source frame rate, chosen like the special-composite preview
// (MainWindow::buildSpecialClipComposite): a time-remap curve's own sourceFps,
// otherwise the stream's av_guess_frame_rate (probeVideoSourceInfo), otherwise
// the project fps through roto::clipEffectiveSourceFps.
double rotoSourceFps(const ClipInfo &clip, double projectFps)
{
    if (clip.hasTimeRemap() && clip.timeRemapCurve.sourceFps > 0.0)
        return clip.timeRemapCurve.sourceFps;
    return roto::clipEffectiveSourceFps(roto::probeVideoStreamFps(clip.filePath), projectFps);
}

QImage applyVfxFootageControls(const QImage &native, const ClipInfo &clip)
{
    if (!clip.isVfxFootage || native.isNull())
        return native;
    const QImage tightened = vfxfootage::VfxFootageLibrary::applyBlackLevel(
        native, clip.vfxBlackLevel);
    return vfxfootage::VfxFootageLibrary::applyIntensity(
        tightened, clip.vfxIntensity);
}

// US-908: roto stage right after each top-level layer decode (V1, upper
// layers, transition incoming), before VFX/grade/FX/mask — the preview's
// position (MainWindow::buildSpecialClipComposite -> applyStoredRotoData).
// A reversed clip's source second is the right-hand boundary of the decoded
// frame (reverse decode keeps the last frame strictly before it); the preview
// indexes the mask one source frame earlier, in both its time-remap and plain
// reversed branches. Do the same here.
QImage applyRotoForRender(const Timeline *timeline,
                          const QHash<QString, RotoClipEntry> &rotoEntries,
                          int t, int clipIdx, const ClipInfo &c,
                          const QImage &raw, double sourceSec, double localSec)
{
    if (rotoEntries.isEmpty() || raw.isNull())
        return raw;
    const auto it = rotoEntries.constFind(renderClipId(t, clipIdx));
    if (it == rotoEntries.cend())
        return raw;
    const double fps = rotoSourceFps(c, timeline->projectFrameRate());
    if (c.reversed && c.sourceTimeRunsBackwardAtLocalTime(localSec)) {
        // A RenderInPlace stand-in (its original on the same media) has an
        // inPoint lowered by the handles. Its retained samples clamp to the
        // original's inPoint, as the source timeline does.
        const ClipInfo *original = c.renderInPlaceOriginal.get();
        const double inSec = original && original->filePath == c.filePath
                && sourceSec >= original->inPoint
            ? original->inPoint : c.inPoint;
        sourceSec = qMax(inSec, sourceSec - 1.0 / fps);
    }
    return roto::applyEntryForRender(
        it.value(), raw, roto::sourceFrameIndexFor(sourceSec, fps));
}

// US-1707: one Text3DLayer per (clip, config), built on first use by whichever
// thread renders it. renderFrame is const but fills a mutable mesh cache, so
// the whole call runs under the lock. Never freed: a QFont outliving the
// application at static destruction is not safe.
QMutex g_text3DLayerCacheMutex;
std::map<QByteArray, std::unique_ptr<Text3DLayer>> &text3DLayerCache()
{
    static auto *cache = new std::map<QByteArray, std::unique_ptr<Text3DLayer>>();
    return *cache;
}
std::atomic<quint64> g_clipLayerSourceCalls{0};

// US-1707: alpha-over the clip's 3D text on its native layer source, after the
// clip mask (user decision M: the mask does not cut the text) and before the
// placement transform, with the same painter calls as the preview
// (MainWindow::buildSpecialClipComposite). A text that draws nothing (empty
// string) leaves the source untouched.
QImage applyClipText3D(const QImage &native, const ClipInfo &clip,
                       double localSec, const QString &clipId)
{
    if (clip.text3DConfig.isEmpty() || native.isNull())
        return native;
    QByteArray key = clipId.toUtf8();
    key += '\n';
    key += QCryptographicHash::hash(
        QJsonDocument(clip.text3DConfig).toJson(QJsonDocument::Compact),
        QCryptographicHash::Sha1);
    QImage textImage;
    {
        QMutexLocker lock(&g_text3DLayerCacheMutex);
        auto &cache = text3DLayerCache();
        auto it = cache.find(key);
        if (it == cache.end()) {
            if (cache.size() >= 64)
                cache.clear();
            auto layer = std::make_unique<Text3DLayer>();
            layer->fromJson(clip.text3DConfig);
            it = cache.emplace(key, std::move(layer)).first;
        }
        textImage = it->second->renderFrame(native.size(), localSec,
                                            it->second->camera());
    }
    if (textImage.isNull())
        return native;
    const QImage alpha = textImage.convertToFormat(QImage::Format_Alpha8);
    bool drawsAnything = false;
    for (int y = 0; y < alpha.height() && !drawsAnything; ++y) {
        const uchar *row = alpha.constScanLine(y);
        for (int x = 0; x < alpha.width(); ++x) {
            if (row[x] != 0) {
                drawsAnything = true;
                break;
            }
        }
    }
    if (!drawsAnything)
        return native;
    QImage base = native.convertToFormat(QImage::Format_ARGB32);
    QPainter painter(&base);
    painter.setRenderHint(QPainter::SmoothPixmapTransform, true);
    painter.drawImage(QRect(QPoint(0, 0), base.size()), textImage);
    painter.end();
    return base;
}

// US-1708: one BrushAnimation per (clip, brush data), built on first use by
// whichever thread renders it, under the same lock discipline as the 3D text
// layers (renderFrame runs under the lock). Never freed, like text3DLayerCache.
QMutex g_brushAnimationCacheMutex;
std::map<QByteArray, std::unique_ptr<BrushAnimation>> &brushAnimationCache()
{
    static auto *cache = new std::map<QByteArray, std::unique_ptr<BrushAnimation>>();
    return *cache;
}

} // namespace

// US-1708: draw the clip's brush strokes onto the roto'd raw source, before
// VFX / grade (the preview's non-composite-baked stage: the brush goes on the
// decoded frame and the shader grades it afterwards). Progress follows the
// clip's "brush_progress" keyframes. No strokes, or progress 0, leave the
// source byte-unchanged. US-1805: public so the special-composite preview draws
// at the same stage through the same cache.
QImage applyClipBrushSource(const QImage &raw, const ClipInfo &clip, double localSec,
                            const QString &clipId)
{
    if (clip.brushData.isEmpty() || raw.isNull())
        return raw;
    const double progress = clip.keyframes.valueAt(
        QStringLiteral("brush_progress"), localSec, 0.0);
    if (progress <= 0.0)
        return raw;
    QByteArray key = clipId.toUtf8();
    key += '\n';
    key += QCryptographicHash::hash(
        QJsonDocument(clip.brushData).toJson(QJsonDocument::Compact),
        QCryptographicHash::Sha1);
    QImage out = raw;
    QMutexLocker lock(&g_brushAnimationCacheMutex);
    auto &cache = brushAnimationCache();
    auto it = cache.find(key);
    if (it == cache.end()) {
        if (cache.size() >= 64)
            cache.clear();
        auto animation = std::make_unique<BrushAnimation>();
        animation->fromJson(clip.brushData);
        it = cache.emplace(key, std::move(animation)).first;
    }
    OverlayRenderer::renderBrushOverlay(out, it->second.get(), progress);
    return out;
}

bool timelineBrushWantsSpecialPath(const Timeline *timeline, double timelineSec)
{
    if (!timeline)
        return false;
    // Nor parenting, which renderFrameAt applies and the special composite
    // does not: an entry is checked against the active clips below.
    const QHash<QString, QString> parentEntries = veditor::parentingEnabledFromEnv()
        ? timeline->clipParentEntries() : QHash<QString, QString>();
    // An effective blend (the rule of the overlay loop below: VFX footage above
    // V1) is drawn by the composite, with or without a track matte (both go
    // through trackmatte::composite's blend rule). A non-VFX blend is ignored
    // here as in the export.
    QSet<QString> activeClipIds;
    bool hasBrush = false;
    // US-2113: a borrowed overlap window (two active clips on a track) is a
    // transition frame: it keeps the GL path.
    {
        QSet<int> seenTracks;
        for (const auto &pair : brushActiveClipsAt(timeline, timelineSec)) {
            if (seenTracks.contains(pair.first)) {
                const auto *t = timeline->videoTracks().value(pair.first, nullptr);
                if (t && !t->isHidden())
                    return false;
            }
            seenTracks.insert(pair.first);
        }
    }
    const auto &videoTracks = timeline->videoTracks();
    for (int trackIdx = 0; trackIdx < videoTracks.size(); ++trackIdx) {
        const auto *track = videoTracks[trackIdx];
        if (!track || track->isHidden())
            continue;
        // The layer loop's choice, so a clip elsewhere on the timeline does not
        // change this frame's route.
        const QVector<ClipInfo> &clips = track->clips();
        double clipStart = 0.0;
        const int clipIdx = activeClipOnTrack(clips, timelineSec,
                                              /*clampToFirst=*/trackIdx == 0, &clipStart);
        if (clipIdx < 0)
            continue;
        const ClipInfo &clip = clips[clipIdx];
        const double clipEnd = clipStart + clip.effectiveDuration();
        activeClipIds.insert(renderClipId(trackIdx, clipIdx));
        if (clip.isAdjustment || clip.hasMask())
            return false;
        // Nor clips the special composite cannot draw as renderFrameAt does
        // (shape, nested sequence, disabled): those frames keep their HEAD
        // preview instead of losing the layer.
        if (!clip.shapes.isEmpty() || clip.isSequenceReference() || !clip.visible
            || extgen::isExternalGeneratorFilePath(clip.filePath))
            return false;
        // Nor what it places statically: keyframed transform / opacity (any
        // track but brush_progress), SNS fit.
        for (const KeyframeTrack &kf : clip.keyframes.tracks()) {
            if (kf.propertyName() != QLatin1String("brush_progress"))
                return false;
        }
        if (clip.fitContain || clip.fitCover)
            return false;
        if (!clip.layerStyle.isIdentity())
            return false;
        // Nor the windows of the transitions it skips: an edge fade draws
        // whatever the neighbours (applyEdgeFadeStep), a neighbour's transition
        // overlaps this clip. Any type, whatever the alignment: conservative.
        if ((clip.leadIn.type != TransitionType::None
             && timelineSec < clipStart + clip.leadIn.duration)
            || (clip.trailOut.type != TransitionType::None
                && timelineSec >= clipEnd - clip.trailOut.duration))
            return false;
        if (clipIdx > 0 && clip.leadInSec <= 0.0) {
            const ClipInfo &previous = clips[clipIdx - 1];
            if (previous.trailOut.type != TransitionType::None
                && timelineSec < clipStart + previous.trailOut.duration)
                return false;
        }
        if (clipIdx + 1 < clips.size() && clips[clipIdx + 1].leadInSec <= 0.0) {
            const ClipInfo &next = clips[clipIdx + 1];
            if (next.leadIn.type != TransitionType::None
                && timelineSec >= clipEnd - next.leadIn.duration)
                return false;
        }
        hasBrush = hasBrush || !clip.brushData.isEmpty();
    }
    for (auto it = parentEntries.cbegin(); it != parentEntries.cend(); ++it) {
        if (activeClipIds.contains(it.key()) || activeClipIds.contains(it.value()))
            return false;
    }
    return hasBrush;
}

QImage decodeClipSourceFrame(const QString &filePath, double sourceSec,
                             bool usePreviousSourceFrame, double sourceInSec,
                             bool strictFlushPts)
{
    return decodeClipFrameNative(filePath, sourceSec, usePreviousSourceFrame, sourceInSec,
                                 strictFlushPts);
}

namespace {

// US-1707: the native layer source of one clip (rule (78)): roto -> VFX ->
// grade -> FX pack / echo stack / mesh warp -> clip mask -> 3D text, before
// fit and placement. V1, the upper layers and the overlap-transition neighbour
// all build their source here. Only the echo past-frame provider stays raw.
// Null when the clip decodes nothing; each caller keeps its own null branch.
// promoteMaskTo16 keeps the V1 / upper-layer RGBA64 mask input under the HDR
// flags (the transition neighbour never had it).
QImage renderClipLayerSource(const Timeline *timeline,
                             const QHash<QString, RotoClipEntry> &rotoEntries,
                             int trackIdx, int clipIdx, const ClipInfo &clip,
                             double sourceSec, double localSec, QSize outSize,
                             int sequenceDepth,
                             const QVector<TimelineSequence> &sequenceSnapshot,
                             QVector<QString> &sequenceStack,
                             const QVector<Light3DState> &projectLights,
                             const QVector3D &projectLightViewPosition,
                             bool sampleFromLeftBoundary,
                             const ParkedSidecars &parkedSidecars,
                             bool promoteMaskTo16,
                             bool stopAfterBrush = false,
                             const RampSourceMapping *rampMapping = nullptr)
{
    g_clipLayerSourceCalls.fetch_add(1, std::memory_order_relaxed);
    const QString scopedClipId = renderScopedClipId(trackIdx, clipIdx, sequenceDepth,
                                                    sequenceStack);
    // US-2401: the end-of-file hold of a top-level ramp-mapped layer.
    const bool rampEofHold = sequenceDepth == 0 && rampMapping;
    const QImage roto = applyRotoForRender(timeline, rotoEntries, trackIdx, clipIdx, clip,
        renderClipSourceFrame(
            timeline, clip, sourceSec, localSec, outSize, sequenceDepth,
            sequenceSnapshot, sequenceStack, projectLights,
            projectLightViewPosition, sampleFromLeftBoundary, parkedSidecars,
            rampEofHold),
        sourceSec, localSec);
    if (roto.isNull())
        return QImage();
    // US-1708: the brush goes on the raw (after roto, before VFX / grade) and
    // that image feeds both the echo and the plain branch.
    QImage raw = applyClipBrushSource(roto, clip, localSec, scopedClipId);
    // US-2111 / US-2300: the stabilizer of every layer that carries keys (any track,
    // a nested child at its own source time) on the brushed source, before VFX /
    // grade, at the export's source time and the decoded size.
    raw = stabwarp::applyForExport(raw, clip, trackIdx, sequenceDepth, sourceSec);
    if (stopAfterBrush)
        return raw;
    QImage fx;
    if (hasActiveEcho(clip, localSec) || hasActiveRollingShutter(clip, localSec)) {
        const EchoFrameProvider echoFrameProvider =
            [&](double sampleSourceSec, double sampleLocalSec) -> QImage {
                const QImage sampleRaw = renderClipSourceFrame(
                    timeline, clip, sampleSourceSec, sampleLocalSec,
                    outSize, sequenceDepth,
                    sequenceSnapshot, sequenceStack, projectLights,
                    projectLightViewPosition, sampleFromLeftBoundary, parkedSidecars,
                    rampEofHold);
                if (sampleRaw.isNull())
                    return QImage();
                // US-2010 / Wave 45 (ECHO-PAST-FRAME-TEXT): each past sample
                // carries the brush at its own local time, before VFX / grade,
                // and renders the clip's 3D text at sampleLocalSec when present
                // (strict no-op when text3DConfig is empty).
                const QImage preparedSample = prepareClipSourceForEcho(
                    stabwarp::applyForExport(
                        applyClipBrushSource(sampleRaw, clip, sampleLocalSec, scopedClipId),
                        clip, trackIdx, sequenceDepth, sampleSourceSec),
                    clip, sampleLocalSec);
                return applyClipText3D(preparedSample, clip, sampleLocalSec, scopedClipId);
            };
        fx = applyClipFxStackWithEchoFromSource(
            raw, clip, localSec, sourceSec, echoFrameProvider, rampMapping);
    } else {
        // Phase 3: クリップ段キャッシュ (キーの範囲と対象外は clipStageCacheKey)。
        const bool gpuOn = gpupipe::gpuShaderPipeEnabled();
        const bool gpuBroken = gpupipe::isGpuCircuitBroken();
        const QByteArray stageKey = clipStageCacheKey(raw, clip, sourceSec, localSec, gpuOn, gpuBroken);
        gpupipe::ClipStageCache &stageCache = gpupipe::ClipStageCache::instance();
        if (stageKey.isEmpty() || !stageCache.lookup(stageKey, &fx)) {
            // GPU 呼び出しが null で CPU に落ちた回を検出する。入れ子レンダでも外側の判定を
            // 壊さないよう、外側の値を退避してから false にし、終わったら OR して戻す。
            const bool outerGpuFallback = gpuFallbackOccurred;
            gpuFallbackOccurred = false;
            fx = applyClipFxStackFromSource(raw, clip, localSec);
            const bool stageGpuFallback = gpuFallbackOccurred;
            gpuFallbackOccurred = outerGpuFallback || stageGpuFallback;
            // 描画中に GPU 設定 / ブレーカが変わった結果、GPU が一時的に null を返して CPU に
            // 落ちた結果はキーと違う経路の絵なので保存しない。
            if (!stageKey.isEmpty() && !stageGpuFallback
                && gpupipe::gpuShaderPipeEnabled() == gpuOn
                && gpupipe::isGpuCircuitBroken() == gpuBroken)
                stageCache.insert(stageKey, fx);
        }
    }
    if (creative::hasAnyActiveConfig() && !clip.uid.isEmpty() && !fx.isNull()) {
        const creative::ClipCreativeConfig ccfg = creative::configForClip(clip.uid);
        if (ccfg.halation.enabled)
            fx = creative::applyFilmHalation(fx, ccfg.halation);
        if (ccfg.cameraDof.enabled && clip.is3DLayer) {
            const Camera3DState cam = timeline ? timeline->projectCamera() : Camera3DState{};
            const double dist = creative::layerDistanceFromCamera(clip.layer3D, cam);
            const double blurPx = creative::computeDofBlurRadiusPx(dist, ccfg.cameraDof);
            if (blurPx >= 0.5)
                fx = creative::applyCameraDofBlur(fx, blurPx);
        }
    }
    // Wave 47: per-clip procedural NodeGraph SSOT evaluation. Strict no-op when
    // clip.nodeGraphJson is empty.
    if (!clip.nodeGraphJson.isEmpty() && !fx.isNull()) {
        NodeGraph graph;
        graph.fromJson(clip.nodeGraphJson);
        if (graph.outputNode() != nullptr) {
            NodeEvaluator evaluator;
            evaluator.setGraph(&graph);
            evaluator.setOutputSize(fx.size());
            evaluator.setSourceImage(fx);
            const QImage evaluated = evaluator.render(localSec);
            if (!evaluated.isNull())
                fx = evaluated;
        }
    }
    // Wave 54: per-clip OpenFX external plugin chain SSOT evaluation.
    // Strict no-op when no OFX slot is bound to `clip.filePath`.
    if (!clip.filePath.isEmpty() && !fx.isNull()
        && extplugin::ExternalPluginChainManager::instance().hasOfxForClip(clip.filePath)) {
        fx = extplugin::ExternalPluginChainManager::instance().processOfxClipFrame(
            clip.filePath, fx);
    }
    // S7: the per-clip compositing mask (motion-tracker animated) on the
    // graded+FX'd native frame, before it is scaled onto the canvas. No-op
    // when the clip has no mask.
    if (promoteMaskTo16 && clip.hasMask()
        && (hdrexport16::enabledFromEnv() || hdrmatte16::enabledFromEnv())) {
        fx = fx.convertToFormat(QImage::Format_RGBA64);
    }
    return applyClipText3D(applyClipMask(fx, clip, sourceSec), clip, localSec,
                           scopedClipId);
}

// ── Per-track clip selection shared by renderFrameFromTracks and
// tlrender::parentLayerAt (US-804). Extracted verbatim from the former
// inline blocks of renderFrameFromTracks; evaluation order and comparisons
// are unchanged so export stays byte-identical.

// Overlap-transition intervals per track ({} when no clip has a transition).
QVector<QVector<OverlapInterval>> overlapIntervalsForTracks(
    const Timeline *timeline,
    const QVector<RenderTrackSnapshot> &tracks,
    bool applyTimelineGlobals,
    bool *hasTransitionsOut)
{
    // Preserve the ClipInfo path exactly unless this sample is inside a real
    // borrowed overlap. In particular, nested/source-speed mapping outside
    // that window must not inherit playback's flattened interval mapping.
    bool hasTransitions = false;
    for (const auto &track : tracks)
        for (const auto &clip : track.clips)
            hasTransitions |= clip.leadIn.type != TransitionType::None
                           || clip.trailOut.type != TransitionType::None;
    QVector<QVector<OverlapInterval>> intervals;
    if (hasTransitions && applyTimelineGlobals)
        intervals = timeline->videoOverlapIntervals();
    else if (hasTransitions) {
        for (const auto &track : tracks) {
            QVector<OverlapInterval> ivs;
            double start = 0.0;
            for (int i = 0; i < track.clips.size(); ++i) {
                const ClipInfo &c = track.clips[i];
                start += qMax(0.0, c.leadInSec);
                OverlapInterval iv;
                iv.timelineStart = start;
                iv.timelineEnd = start + c.effectiveDuration();
                iv.clipIn = c.inPoint;
                iv.clipOut = c.outPoint > 0.0 ? c.outPoint : c.duration;
                iv.speed = c.speed > 0.0 ? c.speed : 1.0;
                iv.clipIdx = i;
                iv.leadInType = c.leadIn.type;
                iv.trailOutType = c.trailOut.type;
                iv.leadInDuration = c.leadIn.duration;
                iv.trailOutDuration = c.trailOut.duration;
                iv.trailOutAlignment = c.trailOut.alignment;
                iv.leadInEasing = c.leadIn.easing;
                iv.trailOutEasing = c.trailOut.easing;
                iv.softness = c.trailOut.softness;
                iv.borderWidth = c.trailOut.borderWidth;
                iv.borderColor = c.trailOut.borderColor;
                if (c.effectiveDuration() > 0.0) ivs.append(iv);
                start = iv.timelineEnd;
            }
            Timeline::applyOverlapTransitionsToIntervals(ivs,
                [&](const OverlapInterval &a) {
                    return qMax(0.0, (track.clips[a.clipIdx].duration - a.clipOut) / a.speed);
                }, [](const OverlapInterval &b) {
                    return qMax(0.0, b.clipIn / b.speed);
                });
            intervals.append(ivs);
        }
    }
    *hasTransitionsOut = hasTransitions;
    return intervals;
}

// Per track: the (outgoing, incoming) interval pair whose borrowed overlap
// window contains targetSec, or -1/-1.
void overlapPairsAt(const QVector<RenderTrackSnapshot> &tracks,
                    const QVector<QVector<OverlapInterval>> &intervals,
                    double targetSec,
                    QVector<int> &overlapA,
                    QVector<int> &overlapB)
{
    overlapA = QVector<int>(tracks.size(), -1);
    overlapB = QVector<int>(tracks.size(), -1);
    for (int t = 0; t < intervals.size() && t < tracks.size(); ++t) {
        if (tracks[t].hidden) continue;
        const auto &ivs = intervals[t];
        for (int j = 1; j < ivs.size(); ++j) {
            const auto &a = ivs[j - 1];
            const auto &b = ivs[j];
            if (isOverlapTransition(a.trailOutType)
                && a.trailOutType == b.leadInType
                && b.timelineStart < a.timelineEnd
                && targetSec >= b.timelineStart && targetSec < a.timelineEnd
                && a.clipIdx >= 0 && a.clipIdx < tracks[t].clips.size()
                && b.clipIdx >= 0 && b.clipIdx < tracks[t].clips.size()) {
                // Child overlaps are rendered recursively in sequence time.
                // Do not remap the parent source through flattened child intervals.
                if (a.clipIdx == b.clipIdx
                    && tracks[t].clips[a.clipIdx].isSequenceReference())
                    continue;
                overlapA[t] = j - 1;
                overlapB[t] = j;
                break;
            }
        }
    }
}

// Same-track choice: inside a borrowed overlap the outgoing clip wins unless
// it is disabled; otherwise the first clip whose [start, end) holds
// targetSec. countDisabled=false keeps clipenabletest::skipCount() untouched.
const OverlapInterval &selectedOverlapInterval(
    const QVector<RenderTrackSnapshot> &tracks,
    const QVector<QVector<OverlapInterval>> &intervals,
    const QVector<int> &overlapA, const QVector<int> &overlapB,
    int t, bool countDisabled)
{
    const auto &a = intervals[t][overlapA[t]];
    const ClipInfo &aClip = tracks[t].clips[a.clipIdx];
    const bool aDisabled = countDisabled ? clipenabletest::disabled(aClip)
                                         : clipenabletest::disabledQuiet(aClip);
    return aDisabled ? intervals[t][overlapB[t]] : a;
}

int selectClipOnTrack(const QVector<RenderTrackSnapshot> &tracks,
                      const QVector<QVector<OverlapInterval>> &intervals,
                      const QVector<int> &overlapA, const QVector<int> &overlapB,
                      int t, double targetSec, bool clamp, double *start,
                      bool countDisabled)
{
    if (overlapA[t] >= 0) {
        const auto &selected = selectedOverlapInterval(
            tracks, intervals, overlapA, overlapB, t, countDisabled);
        *start = selected.timelineStart;
        return selected.clipIdx;
    }
    return activeClipOnTrack(tracks[t].clips, targetSec, clamp, start);
}

// US-2401: outside a borrowed overlap window, a ramped clip's layer local time
// (from its own start) moves to its interval's local time by the seconds a
// transition borrowed before its in point; no interval = the clip's own bounds.
RampSourceMapping rampMappingOutsideOverlap(
    const QVector<QVector<OverlapInterval>> &intervals, int t, int clipIdx,
    const ClipInfo &c)
{
    if (t >= 0 && t < intervals.size())
        for (const OverlapInterval &iv : intervals[t])
            if (iv.clipIdx == clipIdx)
                return RampSourceMapping{&iv, (c.inPoint - iv.clipIn) / iv.speed};
    return RampSourceMapping{};
}

double sourceSecondOnTrack(const QVector<RenderTrackSnapshot> &tracks,
                           const QVector<QVector<OverlapInterval>> &intervals,
                           const QVector<int> &overlapA, const QVector<int> &overlapB,
                           int t, int clipIdx, const ClipInfo &c, double local,
                           bool reverse, bool topLevel, bool countDisabled)
{
    if (overlapA[t] >= 0) {
        const auto &selected = selectedOverlapInterval(
            tracks, intervals, overlapA, overlapB, t, countDisabled);
        return overlapSourceSecond(selected, c, local, reverse, topLevel);
    }
    if (topLevel && !reverse && exportRampMapsClip(c)) {
        const RampSourceMapping m = rampMappingOutsideOverlap(intervals, t, clipIdx, c);
        return rampedSourceSecondInInterval(c, m.interval, local + m.localOffsetSec);
    }
    return sourceSecondForClipAtLocalTime(c, local, reverse);
}

// US-2401: the Echo / RollingShutter sample mapping of the layer sourceSecondOnTrack
// maps (same interval and offset), or none when that layer keeps its own mapper.
std::optional<RampSourceMapping> rampSampleMappingOnTrack(
    const QVector<RenderTrackSnapshot> &tracks,
    const QVector<QVector<OverlapInterval>> &intervals,
    const QVector<int> &overlapA, const QVector<int> &overlapB,
    int t, int clipIdx, const ClipInfo &c, bool reverse, bool topLevel)
{
    if (!topLevel || reverse || !exportRampMapsClip(c))
        return std::nullopt;
    if (overlapA[t] >= 0)
        return RampSourceMapping{&selectedOverlapInterval(
            tracks, intervals, overlapA, overlapB, t, /*countDisabled=*/false), 0.0};
    return rampMappingOutsideOverlap(intervals, t, clipIdx, c);
}

std::atomic<quint64> g_parentLayerAtCalls{0};
std::atomic<bool> g_layerTimeObservation{false};
QMutex g_layerTimeObservationMutex;
QVector<detail::ObservedLayerTime> g_observedLayerTimes;

// A clip-less V1 is a transparent base only under an upper track with clips:
// a timeline with no clip at all still renders an empty frame (user decision 3).
bool anyUpperTrackHoldsClip(const QVector<RenderTrackSnapshot> &tracks)
{
    for (int t = 1; t < tracks.size(); ++t)
        if (!tracks[t].clips.isEmpty())
            return true;
    return false;
}

// renderFrameFromTracks returns an empty frame BEFORE collecting any upper
// layer when V1 is visible, holds clips, but has no clip at targetSec (no V1
// clip selected), or when no track holds a clip at all. A hidden V1, or a
// clip-less V1 under an upper track with clips, is a transparent base. Same expressions as
// the "Resolve + decode the V1 base layer" block there; keep both in sync.
// (A V1 runtime decode failure also returns early there; that is dynamic and
// not mirrored, like ParentLayerHit::decodable.)
bool upperLayersReachedByRenderer(
    const QVector<RenderTrackSnapshot> &tracks,
    const QVector<QVector<OverlapInterval>> &intervals,
    const QVector<int> &overlapA, const QVector<int> &overlapB,
    double targetSec)
{
    if (tracks.isEmpty())
        return false;
    const RenderTrackSnapshot &v1 = tracks.first();
    if (v1.hidden)
        return true;
    if (v1.clips.isEmpty())
        return anyUpperTrackHoldsClip(tracks);
    double v1Start = 0.0;
    return selectClipOnTrack(tracks, intervals, overlapA, overlapB, 0,
                             targetSec, /*clampToFirst=*/true, &v1Start,
                             /*countDisabled=*/false) >= 0;
}

void observeLayerTime(int trackIdx, int clipIdx, double localSec, double sourceSec)
{
    if (!g_layerTimeObservation.load(std::memory_order_relaxed))
        return;
    QMutexLocker lock(&g_layerTimeObservationMutex);
    g_observedLayerTimes.append(
        detail::ObservedLayerTime{trackIdx, clipIdx, localSec, sourceSec});
}

// Core of tlrender::parentLayerAt over an already-built track snapshot.
// Mirrors the overlay-layer admission in renderFrameFromTracks: V1 (track 0)
// is the base layer and never a parent (the parent resolver rejects index 0),
// hidden tracks, unselected clips, disabled clips and adjustment clips never
// become layers.
std::optional<ParentLayerHit> parentLayerAtInTracks(
    const QVector<RenderTrackSnapshot> &tracks,
    const QVector<QVector<OverlapInterval>> &intervals,
    const QVector<int> &overlapA, const QVector<int> &overlapB,
    double targetSec, int trackIdx, int clipIdx,
    const QVector<TimelineSequence> &sequenceSnapshot,
    bool sampleFromLeftBoundary, bool topLevel)
{
    // Test-only count; default OFF costs one relaxed load + branch.
    if (g_layerTimeObservation.load(std::memory_order_relaxed))
        g_parentLayerAtCalls.fetch_add(1, std::memory_order_relaxed);
    if (trackIdx <= 0 || trackIdx >= tracks.size())
        return std::nullopt;
    if (!upperLayersReachedByRenderer(tracks, intervals, overlapA, overlapB,
                                      targetSec))
        return std::nullopt;
    const RenderTrackSnapshot &trk = tracks[trackIdx];
    if (trk.hidden || clipIdx < 0 || clipIdx >= trk.clips.size())
        return std::nullopt;
    double start = 0.0;
    const int idx = selectClipOnTrack(tracks, intervals, overlapA, overlapB,
                                      trackIdx, targetSec, /*clamp=*/false,
                                      &start, /*countDisabled=*/false);
    if (idx != clipIdx)
        return std::nullopt;
    const ClipInfo &c = trk.clips[idx];
    if (clipenabletest::disabledQuiet(c) || c.isAdjustment)
        return std::nullopt;
    ParentLayerHit hit;
    hit.timelineSec = targetSec;
    hit.clipLocalSeconds = targetSec - start;
    const bool reverse = sampleFromLeftBoundary
        || clipParticipatesInReverseComposition(c, sequenceSnapshot);
    hit.sourceSeconds = sourceSecondOnTrack(
        tracks, intervals, overlapA, overlapB, trackIdx, idx, c,
        hit.clipLocalSeconds, reverse, topLevel, /*countDisabled=*/false);
    const QFileInfo parentFileInfo(c.filePath);
    hit.decodable = clipgeom::isNullObjectFilePath(c.filePath)
        || extgen::isExternalGeneratorFilePath(c.filePath)
        || !c.sequenceRefId.isEmpty()
        || (parentFileInfo.exists() && parentFileInfo.size() > 0);
    return hit;
}

QImage renderFrameFromTracks(const Timeline *timeline,
                             const QVector<RenderTrackSnapshot> &tracks,
                             const QVector<EnhancedTextOverlay> &generatedCaptions,
                             qint64 usec,
                             QSize outSize,
                             int sequenceDepth,
                             const QVector<TimelineSequence> &sequenceSnapshot,
                             QVector<QString> &sequenceStack,
                             const QVector<Light3DState> &projectLights,
                             const QVector3D &projectLightViewPosition,
                             bool applyTimelineGlobals,
                             bool applyProjectLighting,
                             bool sampleFromLeftBoundary,
                             const ParkedSidecars &parkedSidecars,
                             const Timeline::SequenceSidecars *nestedSidecars)
{
    if (outSize.isEmpty())
        return QImage();
    if (sequenceDepth > kMaxNestedSequenceDepth)
        return transparentFrame(outSize);

    // ── Gather every video track's clip list ────────────────────────────────
    // m_videoTracks[0] is V1 (alias m_videoTrack); each subsequent index is an
    // overlay track (V2, V3, ...). Per Timeline::computePlaybackSequence
    // (src/Timeline.cpp:4871-4875) every visible track contributes its full
    // clip intervals with NO mutual subtraction — the compositor stacks them.
    // PlaybackTypes.h defines the canonical V1-wins model: higher-index tracks
    // are painted first as the back layers, and V1 is painted last/frontmost.
    if (tracks.isEmpty())
        return QImage();

    const qint64 sampledUsec = sampleFromLeftBoundary
        ? qMax<qint64>(0, usec - 1)
        : usec;
    const double targetSec = static_cast<double>(sampledUsec) / 1'000'000.0;
    const Camera3DState projectCamera = applyTimelineGlobals && timeline
        ? timeline->projectCameraAt(targetSec) : Camera3DState{};
    const clipanim::EvalEnv evalEnv = dynamicEvalEnv(timeline);
    // US-1505: the env of one clip (timeline start clipStartSec). Only at the root
    // (sequence depth 0, a Timeline) does a clip with expression bindings get its
    // audioLevel() sampler, from the Timeline's audio-level snapshot; a nested
    // sequence's clips (other link groups / clip starts) read level 0.
    const auto clipEvalEnv = [&](const ClipInfo &clip, double clipStartSec) {
        clipanim::EvalEnv env = evalEnv;
        if (sequenceDepth == 0 && timeline && !clip.expressions.isEmpty())
            env.audioLevelAtTime = timeline->expressionAudioLevelSampler(clip, clipStartSec);
        return env;
    };
    QVector<ActiveAdjustmentClip> activeAdjustments;

    bool hasTransitions = false;
    const QVector<QVector<OverlapInterval>> intervals = overlapIntervalsForTracks(
        timeline, tracks, applyTimelineGlobals, &hasTransitions);
    QVector<int> overlapA;
    QVector<int> overlapB;
    overlapPairsAt(tracks, intervals, targetSec, overlapA, overlapB);
    auto selectClip = [&](int t, bool clamp, double *start) {
        return selectClipOnTrack(tracks, intervals, overlapA, overlapB,
                                 t, targetSec, clamp, start,
                                 /*countDisabled=*/true);
    };
    auto sourceAt = [&](int t, int clipIdx, const ClipInfo &c, double local, bool reverse) {
        return sourceSecondOnTrack(tracks, intervals, overlapA, overlapB,
                                   t, clipIdx, c, local, reverse,
                                   /*topLevel=*/sequenceDepth == 0,
                                   /*countDisabled=*/true);
    };
    // US-2401: the same mapping for the layer's Echo / RollingShutter samples.
    auto rampSamplesAt = [&](int t, int clipIdx, const ClipInfo &c, bool reverse) {
        return rampSampleMappingOnTrack(tracks, intervals, overlapA, overlapB,
                                        t, clipIdx, c, reverse,
                                        /*topLevel=*/sequenceDepth == 0);
    };
    // US-908: roto stage (applyRotoForRender, inside renderClipLayerSource).
    // Echo samples get none, as in the preview. US-2112: a nested pass takes its
    // sequence's parked roto (sequence-local "t:c" ids).
    const QHash<QString, RotoClipEntry> rotoEntries =
        (sequenceDepth == 0 && timeline) ? timeline->rotoEntries()
        : nestedSidecars                 ? nestedSidecars->roto
                                         : QHash<QString, RotoClipEntry>();
    // S6 adjustment grade: the active timeline's layers, or (US-2110 / US-2112)
    // a nested pass's own parked layers at its sequence-local time, so a nested
    // sequence keeps the grade it shows when active and the parent's layers
    // still grade the parent composite exactly once.
    const QVector<AdjustmentLayer> passAdjustments =
        (applyTimelineGlobals && timeline) ? timeline->adjustmentLayers()
        : nestedSidecars                   ? nestedSidecars->adjustments
                                           : QVector<AdjustmentLayer>();
    const bool passAdjustmentsGrade =
        !adjustmentLayersCorrection(passAdjustments, sampledUsec).isDefault();
    // RM-3: bind the carrier snapshot to a LOCAL value (Timeline::
    // trackMatteEntries() now returns by value) so this worker thread
    // never aliases a hash the GUI thread may be reassigning.
    const QHash<QString, TimelineTrackMatteEntry> trackMatteEntries = applyTimelineGlobals
        ? trackMatteClipEntriesForTimeline(timeline)
        : nestedSidecars ? nestedSidecars->matte : QHash<QString, TimelineTrackMatteEntry>();
    // 下の層収集と同じ選び方で、エフェクトを持つ調整クリップのトラックを先に拾う
    // (クリップの GPU 段が後段の調整クリップを知るため。activeAdjustments は収集中に埋まる)。
    QVector<int> effectAdjustmentTracks;
    for (int t = 0; t < tracks.size(); ++t) {
        if (tracks[t].hidden || tracks[t].clips.isEmpty())
            continue;
        double start = 0.0;
        const int idx = selectClip(t, /*clampToFirst=*/t == 0, &start);
        if (idx < 0)
            continue;
        const ClipInfo &c = tracks[t].clips[idx];
        if (c.isAdjustment && !clipenabletest::disabled(c) && clipHasEnabledEffect(&c))
            effectAdjustmentTracks.append(t);
    }
    // トラック t のクリップの後ろに調整クリップ / 調整レイヤーが控えるか。マットなしの合成は
    // 上のトラックから V1 へ (t' < t の調整クリップが後)、マット合成は合成後に t' >= 1 を全て掛ける。
    // マットの有無は層の収集後に決まるので、マット指定があれば後者も含めて控えめに判定する。
    const auto clipFollowedByAdjustment = [&](int t) {
        if (passAdjustmentsGrade)
            return true;
        return std::any_of(effectAdjustmentTracks.begin(), effectAdjustmentTracks.end(),
            [&](int adjTrack) {
                return adjTrack < t || (!trackMatteEntries.isEmpty() && adjTrack >= 1);
            });
    };
    // US-1707: every top-level clip layer source of this composition.
    auto layerSource = [&](int t, int clipIdx, const ClipInfo &c,
                           double sourceSec, double localSec,
                           bool promoteMaskTo16,
                           const RampSourceMapping *rampMapping) {
        const GpuDownstreamScope downstream(clipFollowedByAdjustment(t));
        return renderClipLayerSource(
            timeline, rotoEntries, t, clipIdx, c, sourceSec, localSec, outSize,
            sequenceDepth, sequenceSnapshot, sequenceStack, projectLights,
            projectLightViewPosition, sampleFromLeftBoundary, parkedSidecars,
            promoteMaskTo16, /*stopAfterBrush=*/false, rampMapping);
    };

    // The preview applies transitions to its primary playback entry only,
    // selected by (timelineStart, sourceTrack). Other tracks have already
    // contributed to the completed canvas at this seam.
    auto finishTransitions = [&](QImage composed) {
        if (!hasTransitions || composed.isNull()) return composed;
        int primaryTrack = -1;
        int primaryIndex = -1;
        double earliest = (std::numeric_limits<double>::max)();
        for (int t = 0; t < intervals.size() && t < tracks.size(); ++t) {
            if (tracks[t].hidden) continue;
            for (int j = 0; j < intervals[t].size(); ++j) {
                const auto &iv = intervals[t][j];
                if (clipenabletest::disabled(tracks[t].clips[iv.clipIdx])) continue;
                if (targetSec >= iv.timelineStart && targetSec < iv.timelineEnd
                    && iv.timelineStart < earliest) {
                    earliest = iv.timelineStart;
                    primaryTrack = t;
                    primaryIndex = j;
                }
            }
        }
        if (primaryTrack < 0) return composed;
        const auto &a = intervals[primaryTrack][primaryIndex];
        // A nested layer already contains its child edge fades. Transitions
        // between distinct parent clips still belong to this composition.
        const bool nestedInterval = a.clipIdx >= 0
            && a.clipIdx < tracks[primaryTrack].clips.size()
            && tracks[primaryTrack].clips[a.clipIdx].isSequenceReference();
        if (!nestedInterval && (a.leadInType == TransitionType::FadeIn
            || a.trailOutType == TransitionType::FadeOut))
            composed = applyEdgeFadeStep(composed, a, targetSec);
        if (overlapA[primaryTrack] != primaryIndex) return composed;
        const auto &b = intervals[primaryTrack][overlapB[primaryTrack]];
        const ClipInfo &c = tracks[primaryTrack].clips[b.clipIdx];
        if (clipenabletest::disabled(c)) return composed;
        const double local = targetSec - b.timelineStart;
        const bool reverse = sampleFromLeftBoundary
            || clipParticipatesInReverseComposition(c, sequenceSnapshot);
        const bool topLevel = sequenceDepth == 0;
        const double source = overlapSourceSecond(b, c, local, reverse, topLevel);
        const RampSourceMapping neighbourRamp{&b, 0.0};
        const bool neighbourRamped = topLevel && !reverse && exportRampMapsClip(c);
        QImage neighbour = layerSource(primaryTrack, b.clipIdx, c, source, local,
                                       /*promoteMaskTo16=*/false,
                                       neighbourRamped ? &neighbourRamp : nullptr);
        if (neighbour.isNull()) return composed;
        neighbour = snsfit::maybeFit(neighbour, c.fitContain, c.fitCover, outSize);
        const clipgeom::ClipTransform neighbourTransform =
            clipanim::effectiveTransformAt(c, local, clipEvalEnv(c, b.timelineStart));
        if (applyTimelineGlobals && timeline && projectCamera.trueProjection)
            neighbour = applyProjectCameraProjection(
                neighbour,
                camera3d::effectiveLayer3DAt(
                    c, clipanim::layer3DAt(c, local),
                    layer3DPositionPx(neighbourTransform, evalEnv.canvas), projectCamera),
                c.is3DLayer, projectCamera, outSize);
        neighbour = prepareTransitionLayer(neighbour, neighbourTransform, outSize);
        return applyOverlapTransitionStep(composed, neighbour, a, targetSec);
    };

    // ── Resolve + decode the V1 base layer ──────────────────────────────────
    // The early return below (no V1 clip selected) and the transparent base
    // for a hidden or clip-less V1 are mirrored by upperLayersReachedByRenderer for
    // tlrender::parentLayerAt; change both together.
    // Single-track byte-identity with S2: V1 alone with a default transform
    // must produce the SAME pixels S2 returned (decode native -> scale to
    // outSize, NO QPainter / format conversion). The overlay path below only
    // runs when an upper track actually has an active clip.
    const RenderTrackSnapshot &v1 = tracks.first();
    const bool v1Hidden = v1.hidden;
    ClipInfo hiddenV1Clip{};
    hiddenV1Clip.opacity = 0.0;
    const ClipInfo *v1ClipPtr = &hiddenV1Clip;
    double v1EffectiveOpacity = 0.0;
    int v1Idx = -1;
    double v1Start = 0.0;
    double v1LocalSec = 0.0;
    QImage base;
    QImage v1LayerSource;
    clipgeom::ClipTransform v1Transform;
    bool v1NullObject = false;
    bool v1Disabled = false;
    if (v1Hidden) {
        base = QImage(outSize, QImage::Format_RGBA8888);
        base.fill(Qt::transparent);
    } else {
        const QVector<ClipInfo> &v1Clips = v1.clips;
        if (v1Clips.isEmpty()) {
            // A visible V1 with no clip at all composites the upper tracks
            // over a transparent base, like a hidden V1. A timeline with no
            // video clip anywhere renders nothing (user decision 3).
            if (!anyUpperTrackHoldsClip(tracks))
                return QImage();
            v1NullObject = true;
            base = QImage(outSize, QImage::Format_RGBA8888);
            base.fill(Qt::transparent);
        } else {
            v1Idx = selectClip(0, /*clampToFirst=*/true, &v1Start);
            if (v1Idx < 0)
                return QImage();

            const ClipInfo &v1Clip = v1Clips[v1Idx];
            v1Disabled = clipenabletest::disabled(v1Clip);
            v1ClipPtr = v1Disabled ? &hiddenV1Clip : &v1Clip;
        // Timeline-second -> source-second mapping. Empty time-remap curves keep
        // the legacy inPoint + local*speed path; one-key curves resolve to the
        // constant held source time used by computePlaybackSequence.
        v1LocalSec = targetSec - v1Start;                     // >= 0
        const bool v1ReverseComposition = sampleFromLeftBoundary
            || clipParticipatesInReverseComposition(
                v1Clip, sequenceSnapshot);
        const double v1SourceSec = sourceAt(0, v1Idx, v1Clip, v1LocalSec, v1ReverseComposition);
        const std::optional<RampSourceMapping> v1Ramp =
            rampSamplesAt(0, v1Idx, v1Clip, v1ReverseComposition);
        const bool v1HasKeyframes = clipanim::hasAnyDynamicTransform(v1Clip);
        const clipanim::EvalEnv v1Env = v1HasKeyframes ? clipEvalEnv(v1Clip, v1Start) : evalEnv;
        v1Transform = v1HasKeyframes
            ? clipanim::effectiveTransformAt(v1Clip, v1LocalSec, v1Env)
            : clipgeom::ClipTransform{v1Clip.videoScale, v1Clip.videoDx,
                                      v1Clip.videoDy, v1Clip.rotation2DDegrees};
        v1EffectiveOpacity = v1HasKeyframes
            ? clipanim::effectiveOpacityAt(v1Clip, v1LocalSec, v1Clip.opacity, v1Env)
            : v1Clip.opacity;
        v1NullObject = v1Clip.isAdjustment
            || (v1Clip.shapes.isEmpty()
                && clipgeom::isNullObjectFilePath(v1Clip.filePath));
        if (v1Disabled) {
            v1EffectiveOpacity = 0.0;
            base = transparentFrame(outSize);
        } else if (v1Clip.isAdjustment) {
            activeAdjustments.append(ActiveAdjustmentClip{0, &v1Clip, v1LocalSec});
            v1EffectiveOpacity = 0.0;
            base = QImage(outSize, QImage::Format_RGBA8888);
            base.fill(Qt::transparent);
        } else if (v1NullObject) {
            v1EffectiveOpacity = 0.0;
            base = QImage(outSize, QImage::Format_RGBA8888);
            base.fill(Qt::transparent);
        } else {

        // S4 / S5 / S7 (+ US-1707 3D text): the V1 clip's native layer source —
        // grade, FX and mask in NATIVE resolution before it is scaled onto the
        // canvas, each a strict no-op for a default clip so a lone V1 clip
        // stays byte-identical to S2.
        const QImage v1Native = layerSource(0, v1Idx, v1Clip, v1SourceSec, v1LocalSec,
                                            /*promoteMaskTo16=*/true,
                                            v1Ramp ? &*v1Ramp : nullptr);
        if (v1Native.isNull())
            return QImage();
        const bool contained =
            snsfit::shouldFit(v1Clip.fitContain, v1Clip.fitCover, outSize, v1Native.size());
        QImage v1Contained =
            snsfit::maybeFit(v1Native, v1Clip.fitContain, v1Clip.fitCover, outSize);
        // Nested sequence contents are projected once, as the parent reference layer.
        if (applyTimelineGlobals && timeline && projectCamera.trueProjection)
            v1Contained = applyProjectCameraProjection(
                v1Contained,
                camera3d::effectiveLayer3DAt(
                    v1Clip, clipanim::layer3DAt(v1Clip, v1LocalSec),
                    layer3DPositionPx(v1Transform, evalEnv.canvas), projectCamera),
                v1Clip.is3DLayer, projectCamera, outSize);
        v1LayerSource = v1Contained;

        // Base canvas placement — V1 clip transform applied via clipgeom SSOT.
        // Fast path (byte-identical to S2, MSE=0 preserved): when the V1 clip
        // carries the exact-default transform (videoScale==1.0, videoDx==0.0,
        // videoDy==0.0, rotation2DDegrees==0.0) skip clipgeom entirely and use
        // the direct scaled() path so untransformed single-track projects stay
        // byte-identical to the S2 reference.
        // Transformed path: any deviation from exact-default (Ken-Burns, pan,
        // rotate, motion-track) routes through clipgeom::renderLayer so export
        // matches the GLPreview transform — closing the edit≠export gap for V1.
        const bool v1TransformIsDefault =
            v1Transform.videoScale == 1.0 &&
            v1Transform.videoDx == 0.0 &&
            v1Transform.videoDy == 0.0 &&
            v1Transform.rotationDeg == 0.0;
        base = v1TransformIsDefault && !contained
            ? v1Contained.scaled(outSize, Qt::IgnoreAspectRatio,
                                 Qt::SmoothTransformation)
            : clipgeom::renderLayer(
                  v1Contained,
                  v1Transform,
                  outSize, /*smooth=*/true);
        }
        }
    }
    const ClipInfo &v1Clip = *v1ClipPtr;

    // ── Collect render layers from tracks V1.. (ascending = bottom-to-top) ──
    struct RenderLayer {
        CompositeLayer layer;
        QString clipId;
        int trackIndex = 0;
        int clipIndex = -1;
        QImage image;      // already transformed to outSize
        QImage sourceRgb;  // canvas/fitted source before placement
        clipgeom::ClipTransform transform;
        LayerStyle layerStyle;
        bool nullObject = false;
        bool is3DLayer = false;
        clipcolor::ColorMeta colorMeta;
    };
    struct OverlayLayer {
        QString clipId;
        int trackIndex = 0;
        QImage rgb;        // already scaled to outSize (the shared canvas grid)
        QImage image;      // placed canvas image, after parenting/light setup
        double opacity = 1.0;
        double videoScale = 1.0;
        double videoDx = 0.0;
        double videoDy = 0.0;
        double rotationDeg = 0.0;   // G3: == ClipInfo::rotation2DDegrees
        BlendMode blendMode = BlendMode::Normal;
        LayerStyle layerStyle;
        clipcolor::ColorMeta colorMeta;
        Layer3DTransform layer3D;
        LayerMaterial material;
    };
    QVector<RenderLayer> renderLayers;
    QVector<OverlayLayer> overlays;
    {
        RenderLayer baseLayer;
        baseLayer.clipId =
            renderScopedClipId(0, v1Idx, sequenceDepth, sequenceStack);
        baseLayer.trackIndex = 0;
        baseLayer.clipIndex = v1Idx;
        baseLayer.image = base;
        baseLayer.sourceRgb = v1LayerSource;
        baseLayer.transform = v1Transform;
        baseLayer.layerStyle = v1Clip.layerStyle;
        baseLayer.nullObject = v1NullObject;
        baseLayer.colorMeta = v1Clip.colorMeta;
        baseLayer.layer.layer3D = camera3d::effectiveLayer3DAt(
            v1Clip, clipanim::layer3DAt(v1Clip, v1LocalSec),
            layer3DPositionPx(v1Transform, evalEnv.canvas), projectCamera);
        baseLayer.layer.material = v1Clip.material;
        baseLayer.layer.name = v1Clip.displayName;
        baseLayer.layer.visible = !v1NullObject && v1EffectiveOpacity > 0.001;
        baseLayer.layer.opacity = qBound(0.0, v1EffectiveOpacity, 1.0);
        baseLayer.layer.blendMode = BlendMode::Normal;
        baseLayer.layer.zOrder = 0;
        baseLayer.layer.inPoint = v1Start;
        baseLayer.layer.outPoint = v1Start + v1Clip.effectiveDuration();
        renderLayers.append(baseLayer);
    }

    for (int t = 1; t < tracks.size(); ++t) {
        const RenderTrackSnapshot &trk = tracks[t];
        if (trk.hidden)
            continue;
        const QVector<ClipInfo> &clips = trk.clips;
        double start = 0.0;
        // Overlay tracks do NOT clamp-to-first: an upper track only
        // contributes where it genuinely has a clip under the playhead
        // (matches computePlaybackSequence's interval-only stacking).
        const int idx = selectClip(t, /*clampToFirst=*/false, &start);
        if (idx < 0)
            continue;
        const ClipInfo &c = clips[idx];
        if (clipenabletest::disabled(c)) continue;
        const double localSec = targetSec - start;            // >= 0
        const bool reverseComposition = sampleFromLeftBoundary
            || clipParticipatesInReverseComposition(c, sequenceSnapshot);
        const double srcSec = sourceAt(t, idx, c, localSec, reverseComposition);
        const std::optional<RampSourceMapping> cRamp =
            rampSamplesAt(t, idx, c, reverseComposition);
        observeLayerTime(t, idx, localSec, srcSec);
        const bool cHasKeyframes = clipanim::hasAnyDynamicTransform(c);
        const clipanim::EvalEnv cEnv = cHasKeyframes ? clipEvalEnv(c, start) : evalEnv;
        const clipgeom::ClipTransform cTransform = cHasKeyframes
            ? clipanim::effectiveTransformAt(c, localSec, cEnv)
            : clipgeom::ClipTransform{c.videoScale, c.videoDx,
                                      c.videoDy, c.rotation2DDegrees};
        const double cOpacity = cHasKeyframes
            ? clipanim::effectiveOpacityAt(c, localSec, c.opacity, cEnv)
            : c.opacity;
        if (c.isAdjustment) {
            activeAdjustments.append(ActiveAdjustmentClip{t, &c, localSec});
            continue;
        }
        const bool cNullObject = c.shapes.isEmpty()
            && clipgeom::isNullObjectFilePath(c.filePath);
        if (cNullObject) {
            RenderLayer renderLayer;
            renderLayer.clipId =
                renderScopedClipId(t, idx, sequenceDepth, sequenceStack);
            renderLayer.trackIndex = t;
            renderLayer.clipIndex = idx;
            renderLayer.colorMeta = c.colorMeta;
            renderLayer.transform = cTransform;
            renderLayer.layerStyle = c.layerStyle;
            renderLayer.layer.layer3D = camera3d::effectiveLayer3DAt(
                c, clipanim::layer3DAt(c, localSec),
                layer3DPositionPx(cTransform, evalEnv.canvas), projectCamera);
            renderLayer.layer.material = c.material;
            renderLayer.nullObject = true;
            renderLayer.is3DLayer = c.is3DLayer;
            renderLayer.layer.name = c.displayName;
            renderLayer.layer.visible = false;
            renderLayer.layer.opacity = 0.0;
            renderLayer.layer.blendMode = BlendMode::Normal;
            renderLayer.layer.zOrder = t;
            renderLayer.layer.inPoint = start;
            renderLayer.layer.outPoint = start + c.effectiveDuration();
            renderLayer.image = QImage(outSize, QImage::Format_ARGB32_Premultiplied);
            renderLayer.image.fill(Qt::transparent);
            renderLayers.append(renderLayer);
            continue;
        }
        // S4 / S5 / S7 (+ US-1707 3D text): the overlay's native layer source,
        // in the same CC -> LUT -> FX -> MASK per-clip order as V1, BEFORE it
        // is scaled onto the shared canvas. No-op for plain overlays, so S3's
        // multi-track MSE stays ~0.
        QImage native = layerSource(t, idx, c, srcSec, localSec,
                                    /*promoteMaskTo16=*/true,
                                    cRamp ? &*cRamp : nullptr);
        if (native.isNull())
            continue;
        native = snsfit::maybeFit(native, c.fitContain, c.fitCover, outSize);
        RenderLayer renderLayer;
        renderLayer.clipId =
            renderScopedClipId(t, idx, sequenceDepth, sequenceStack);
        renderLayer.trackIndex = t;
        renderLayer.clipIndex = idx;
        renderLayer.colorMeta = c.colorMeta;
        renderLayer.transform = cTransform;
        renderLayer.layerStyle = c.layerStyle;
        const Layer3DTransform cLayer3D = camera3d::effectiveLayer3DAt(
            c, clipanim::layer3DAt(c, localSec),
            layer3DPositionPx(cTransform, evalEnv.canvas), projectCamera);
        renderLayer.layer.layer3D = cLayer3D;
        renderLayer.layer.material = c.material;
        renderLayer.is3DLayer = c.is3DLayer;
        // Scale the overlay source to the shared canvas grid first; the
        // compositor's videoScale then sizes the dst rect relative to the
        // canvas exactly as composeMultiTrackFrame does for L.rgb.
        QImage rgb = native.scaled(outSize, Qt::IgnoreAspectRatio,
                                   Qt::SmoothTransformation);
        // Nested sequence contents are projected once, as the parent reference layer.
        if (applyTimelineGlobals && timeline && projectCamera.trueProjection)
            rgb = applyProjectCameraProjection(
                rgb, cLayer3D, c.is3DLayer, projectCamera, outSize);
        renderLayer.sourceRgb = rgb;
        renderLayer.layer.name = c.displayName;
        renderLayer.layer.visible = cOpacity > 0.001;
        renderLayer.layer.opacity = qBound(0.0, cOpacity, 1.0);
        renderLayer.layer.blendMode = c.isVfxFootage
            ? c.blendMode : BlendMode::Normal;
        renderLayer.layer.zOrder = t;
        renderLayer.layer.inPoint = start;
        renderLayer.layer.outPoint = start + c.effectiveDuration();
        // G3: the matte path's per-layer image is placed via the same
        // clipgeom SSOT (renderOverlayLayerImage now delegates to it),
        // including rotation, so trackmatte::composite receives correctly
        // placed layers. Layer style is applied at the actual compositor
        // boundary below; identity clips skip the call.
        renderLayer.image = renderOverlayLayerImage(
            rgb, cTransform.videoScale, cTransform.videoDx, cTransform.videoDy,
            cTransform.rotationDeg, outSize);

        // Straight ClipInfo -> layer copy, identical to the preview harvest
        // (src/VideoPlayer.cpp:4848-4850 finalizeOverlayFromDecoder and the
        // layer fill at VideoPlayer.cpp:3656/3734).
        OverlayLayer overlay;
        overlay.clipId = renderLayer.clipId;
        overlay.trackIndex = t;
        overlay.rgb = rgb;
        overlay.image = renderLayer.image;
        overlay.opacity = cOpacity;
        overlay.blendMode = renderLayer.layer.blendMode;
        overlay.videoScale = cTransform.videoScale;
        overlay.videoDx = cTransform.videoDx;
        overlay.videoDy = cTransform.videoDy;
        overlay.rotationDeg = cTransform.rotationDeg;   // G3: carry clip rotation
        overlay.layerStyle = c.layerStyle;
        overlay.colorMeta = c.colorMeta;
        overlay.layer3D = cLayer3D;
        overlay.material = c.material;
        overlays.append(overlay);

        renderLayers.append(renderLayer);
    }

    // US-2112: the root pass reads the Timeline's tables, a nested pass its sequence's
    // parked ones, keyed by the sequence-local "t:c" id of this pass's layers.
    const auto localClipId = [&](int i) {
        return renderClipId(renderLayers[i].trackIndex, renderLayers[i].clipIndex);
    };
    if (veditor::parentingEnabledFromEnv()) {
        if (const QHash<QString, QString> parentEntries = applyTimelineGlobals
                ? clipParentEntriesForTimeline(timeline)
                : nestedSidecars ? nestedSidecars->parent : QHash<QString, QString>();
            !parentEntries.isEmpty()) {
            QHash<QString, int> indexByClipId;
            for (int i = 0; i < renderLayers.size(); ++i)
                indexByClipId.insert(localClipId(i), i);

            QVector<clipgeom::ClipTransform> rawTransforms;
            QVector<clipgeom::ClipTransform> effectiveTransforms(renderLayers.size());
            QVector<char> resolved(renderLayers.size(), 0);
            rawTransforms.reserve(renderLayers.size());
            for (const RenderLayer &layer : renderLayers)
                rawTransforms.append(layer.transform);

            std::function<bool(int, int, QVector<int>&)> resolve =
                [&](int idx, int depth, QVector<int> &stack) -> bool {
                    if (idx < 0 || idx >= renderLayers.size())
                        return false;
                    if (stack.contains(idx))
                        return false;
                    if (resolved[idx])
                        return true;
                    if (depth > 8) {
                        effectiveTransforms[idx] = rawTransforms[idx];
                        return true;
                    }

                    stack.append(idx);
                    clipgeom::ClipTransform effective = rawTransforms[idx];
                    const auto it = parentEntries.constFind(localClipId(idx));
                    if (it != parentEntries.cend() && !it.value().isEmpty()) {
                        const int parentIdx = indexByClipId.value(it.value(), -1);
                        if (parentIdx <= 0 || parentIdx == idx) {
                            stack.removeLast();
                            return false;
                        }
                        // US-804: the parent layer's admission goes through the
                        // shared gate (same selection as the layer loop above).
                        if (!parentLayerAtInTracks(
                                tracks, intervals, overlapA, overlapB, targetSec,
                                renderLayers[parentIdx].trackIndex,
                                renderLayers[parentIdx].clipIndex,
                                sequenceSnapshot, sampleFromLeftBoundary,
                                /*topLevel=*/sequenceDepth == 0)) {
                            stack.removeLast();
                            return false;
                        }
                        if (!resolve(parentIdx, depth + 1, stack)) {
                            stack.removeLast();
                            return false;
                        }
                        clipgeom::ClipTransform parentXf = effectiveTransforms[parentIdx];
                        // Wave 46 (CHILD-3D-FOLLOW): when the parent is a 3D layer/null
                        // under a true-projection 3D camera, project its 3D world position
                        // to normalized 2D canvas coordinates so children follow it.
                        if (applyTimelineGlobals && projectCamera.trueProjection
                            && renderLayers[parentIdx].is3DLayer
                            && outSize.width() > 0 && outSize.height() > 0) {
                            const Layer3DTransform &p3d = renderLayers[parentIdx].layer.layer3D;
                            const QVector3D worldPx(
                                static_cast<float>(parentXf.videoDx * outSize.width() + p3d.worldX),
                                static_cast<float>(parentXf.videoDy * outSize.height() + p3d.worldY),
                                static_cast<float>(p3d.positionZ));
                            if (const auto projected =
                                    camera3d::projectWorldPoint(worldPx, projectCamera, outSize)) {
                                parentXf.videoDx =
                                    (projected->x() - outSize.width() * 0.5) / outSize.width();
                                parentXf.videoDy =
                                    (projected->y() - outSize.height() * 0.5) / outSize.height();
                            }
                        }
                        effective = clipgeom::composeParented(
                            rawTransforms[idx], parentXf, outSize);
                    }
                    effectiveTransforms[idx] = effective;
                    resolved[idx] = 1;
                    stack.removeLast();
                    return true;
                };

            QHash<QString, int> overlayIndexByClipId;
            for (int i = 0; i < overlays.size(); ++i)
                overlayIndexByClipId.insert(overlays[i].clipId, i);

            for (int i = 0; i < renderLayers.size(); ++i) {
                QVector<int> stack;
                if (!resolve(i, 0, stack))
                    continue;
                const clipgeom::ClipTransform effective = effectiveTransforms[i];
                renderLayers[i].transform = effective;
                if (const int overlayIdx = overlayIndexByClipId.value(renderLayers[i].clipId, -1);
                    overlayIdx >= 0) {
                    overlays[overlayIdx].videoScale = effective.videoScale;
                    overlays[overlayIdx].videoDx = effective.videoDx;
                    overlays[overlayIdx].videoDy = effective.videoDy;
                    overlays[overlayIdx].rotationDeg = effective.rotationDeg;
                }
                if (renderLayers[i].nullObject
                    || renderLayers[i].sourceRgb.isNull()
                    || sameTransform(rawTransforms[i], effective)) {
                    continue;
                }
                QImage placed = clipgeom::renderLayer(
                    renderLayers[i].sourceRgb, effective, outSize, /*smooth=*/true);
                renderLayers[i].image = placed;
                if (const int overlayIdx = overlayIndexByClipId.value(
                        renderLayers[i].clipId, -1);
                    overlayIdx >= 0) {
                    overlays[overlayIdx].image = placed;
                }
                if (i == 0)
                    base = renderLayers[i].image;
            }
        }
    }

    // RM-3: trackMatteEntries is the local snapshot taken above.
    {
        if (!trackMatteEntries.isEmpty()) {
            QHash<QString, int> indexByClipId;
            for (int i = 0; i < renderLayers.size(); ++i)
                indexByClipId.insert(localClipId(i), i);

            for (int i = 0; i < renderLayers.size(); ++i) {
                const auto it = trackMatteEntries.constFind(localClipId(i));
                if (it == trackMatteEntries.cend())
                    continue;
                const int srcIdx =
                    indexByClipId.value(it.value().matteSourceClipId, -1);
                // RM-3: renderLayers[0] is the V1 base. A malformed / hand-
                // edited matteSourceClipId that resolves to the base (or to
                // this same layer, or to nothing) must be IGNORED — leave the
                // layer matte-free so it composites normally rather than
                // matte'ing against the base and blanking the frame.
                if (srcIdx <= 0 || srcIdx == i)
                    continue;
                renderLayers[i].layer.matteType = it.value().matteType;
                renderLayers[i].layer.matteSourceLayerIndex = srcIdx;
            }
        }
    }

    // Project lighting is deliberately applied after canonical clip placement
    // and before either matte or ordinary SourceOver composition. This is the
    // same seam used by LayerCompositor: every layer receives the same
    // canvas-centre-plus-pixel-offset world anchor, and nested sequence output
    // is lit once as its parent reference layer.
    if (applyProjectLighting) {
        QVector<CompositeLayer> lightingLayers;
        QVector<QImage> lightingImages;
        QVector<QPointF> lightingOffsets;
        lightingLayers.reserve(renderLayers.size());
        lightingImages.reserve(renderLayers.size());
        lightingOffsets.reserve(renderLayers.size());
        for (const RenderLayer &renderLayer : renderLayers) {
            lightingLayers.append(renderLayer.layer);
            lightingImages.append(renderLayer.image);
            lightingOffsets.append(QPointF(
                renderLayer.transform.videoDx * outSize.width(),
                renderLayer.transform.videoDy * outSize.height()));
        }
        const QVector<QImage> litImages = detail::applyLightingToLayerImages(
            lightingLayers, lightingImages, outSize, lightingOffsets,
            projectLights, projectLightViewPosition);
        for (int i = 0; i < renderLayers.size(); ++i)
            renderLayers[i].image = litImages.at(i);
        if (!renderLayers.isEmpty())
            base = renderLayers.first().image;
        for (OverlayLayer &overlay : overlays) {
            for (const RenderLayer &renderLayer : renderLayers) {
                if (renderLayer.clipId == overlay.clipId) {
                    overlay.image = renderLayer.image;
                    break;
                }
            }
        }
    }

    const bool hasOverlayLayers = renderLayers.size() > 1;
    bool hasTrackMatteLayer = false;
    for (int i = 0; i < renderLayers.size(); ++i) {
        const CompositeLayer &layer = renderLayers[i].layer;
        const int sourceIndex = layer.matteSourceLayerIndex;
        if (layer.matteType != TrackMatteType::None
            && sourceIndex >= 0
            && sourceIndex < renderLayers.size()
            && sourceIndex != i) {
            hasTrackMatteLayer = true;
            break;
        }
    }

    auto applyAdjustmentClipsAtTrack =
        [&](const QImage &input, int trackIndex) -> QImage {
            // 後で掛かる調整クリップ (マットなし: 上から V1 へなので t' < trackIndex、マット合成:
            // t = 1.. の昇順なので t' > trackIndex) か調整レイヤーがあれば GPU Blur / Bloom を辞退する。
            // 同じトラック内の後ろの調整クリップは tlrender::applyAdjustmentClipsAtTrack が見る。
            const bool followed = passAdjustmentsGrade
                || std::any_of(activeAdjustments.begin(), activeAdjustments.end(),
                       [&](const ActiveAdjustmentClip &later) {
                           const bool after = hasTrackMatteLayer
                               ? later.trackIndex > trackIndex
                               : later.trackIndex < trackIndex;
                           return after && clipHasEnabledEffect(later.clip);
                       });
            const GpuDownstreamScope downstream(followed);
            return tlrender::applyAdjustmentClipsAtTrack(input, activeAdjustments, trackIndex);
        };

    // No overlays -> the multi-track stack reduces to the V1 base. S6 still
    // runs the adjustment-layer grade + text-overlay bake on it (both strict
    // no-ops when the timeline has no adjustment layer / the V1 clip has no
    // text, so a lone V1 clip with a default transform stays byte-identical
    // to S2/S3/S4/S5 — applyAdjustmentLayers/applyTextOverlays return the
    // input UNTOUCHED in that case, no QPainter, no convert).
    if (!hasOverlayLayers && !hasTrackMatteLayer && activeAdjustments.isEmpty()) {
        QImage styledBase = base;
        if (!v1Clip.layerStyle.isIdentity())
            styledBase = layerstyle::apply(styledBase, v1Clip.layerStyle);
        // A lone V1 clip below full opacity is painted over a transparent
        // canvas exactly like the composite path below (SourceOver, layer
        // skipped at opacity <= 0.001), so it matches the same clip on V2
        // over an empty V1. Opacity 1.0 keeps the untouched shortcut bytes.
        if (v1Idx >= 0 && !v1Disabled && !v1NullObject && v1EffectiveOpacity < 1.0) {
            QImage composed(styledBase.size(), QImage::Format_ARGB32_Premultiplied);
            composed.fill(Qt::transparent);
            const double v1Opacity = qBound(0.0, v1EffectiveOpacity, 1.0);
            if (v1Opacity > 0.001) {
                QPainter p(&composed);
                p.setRenderHint(QPainter::SmoothPixmapTransform, false);
                p.setCompositionMode(QPainter::CompositionMode_SourceOver);
                p.setOpacity(v1Opacity);
                p.drawImage(0, 0, styledBase);
            }
            styledBase = composed.convertToFormat(QImage::Format_RGBA8888);
        }
        const QImage adj = applyTimelineGlobals
            ? applyAdjustmentLayers(styledBase, passAdjustments, sampledUsec)
            : applyAdjustmentLayersKeepingAlpha(styledBase, passAdjustments, sampledUsec);
        return finishTransitions(applyTextOverlays(
            adj, sampledUsec, &v1Clip, generatedCaptions));
    }

    // ── Composite ──────────────────────────────────────────────────────────
    // Matte-free timelines keep the VideoPlayer::composeMultiTrackFrame
    // compositing semantics (src/VideoPlayer.cpp:4542-4582): ARGB32_Premul
    // canvas, SourceOver, per-clip opacity. When a valid track matte is
    // active, the same decoded layer stack is handed to the shared
    // trackmatte::composite SSOT instead of re-implementing matte here.
    //
    // The retained compositing rules (exact source line):
    //   - canvas := ARGB32_Premultiplied copy of v1 base   (VideoPlayer.cpp:4558)
    //   - SmoothPixmapTransform = false                      (VideoPlayer.cpp:4565)
    //   - CompositionMode_SourceOver                         (VideoPlayer.cpp:4566)
    //   - skip layer when rgb null or opacity <= 0.001       (VideoPlayer.cpp:4570)
    //   - opacity = qBound(0.0, L.opacity, 1.0)               (VideoPlayer.cpp:4577)
    //   - SourceOver-composite the placed layer over the canvas
    // G3: the per-layer GEOMETRIC PLACEMENT (scale + normalized centre offset
    // + rotation) is now produced by the canonical clipgeom SSOT
    // (clipgeom::renderLayer) instead of inline dst-rect math, so a rotated
    // clip (rotation2DDegrees != 0) now exports ROTATED. clipgeom::renderLayer
    // returns a canvas-sized layer with `rgb` placed; that placed layer is
    // then SourceOver-composited at the clip's opacity exactly as before.
    QImage stacked;
    if (!hasTrackMatteLayer) {
        const bool use16 = hdrexport16::enabledFromEnv()
            || (hdrmatte16::enabledFromEnv() && clipodt::enabledFromEnv());
        if (!activeAdjustments.isEmpty() && use16) {
            // Wave 41 (F47): 16-bit HDR composite path for matte-free frames
            // with adjustment clips. Preserves exact V1-wins + per-track
            // adjustment z-order, IDT / linear-working + ODT tonemapping.
            const QSize canvas(base.width(), base.height());
            const bool odtEnabled = clipodt::enabledFromEnv();
            const bool idtEnabled = clipidt::enabledFromEnv();
            aces::ColorSpace v1OutputSpace = aces::ColorSpace::sRGB;
            if (!odtEnabled && idtEnabled)
                v1OutputSpace = clipcolor::acesSpaceFor(v1Clip.colorMeta);

            QImage c64(canvas, QImage::Format_RGBA64_Premultiplied);
            c64.fill(Qt::transparent);
            bool hasContent = false;

            auto composeOne16 = [&](QImage img, double opacity, BlendMode blendMode,
                                    const decltype(v1Clip.colorMeta) &colorMeta) {
                if (img.isNull() || opacity <= 0.001)
                    return;
                if (odtEnabled)
                    img = clipcolor::toLinearWorking(img, colorMeta);
                else if (idtEnabled)
                    img = clipcolor::toUnifiedSpace(img, colorMeta, v1OutputSpace);

                QVector<gpucomposite::LayerDesc> descs;
                QVector<QImage> images;
                if (hasContent) {
                    gpucomposite::LayerDesc baseDesc;
                    baseDesc.sourceTrack = 0;
                    baseDesc.srcSize = canvas;
                    baseDesc.visible = true;
                    baseDesc.opacity = 1.0;
                    baseDesc.matteType = gpucomposite::MatteType::None;
                    baseDesc.blendModeOrdinal = static_cast<int>(BlendMode::Normal);
                    descs.append(baseDesc);
                    images.append(c64);
                }
                gpucomposite::LayerDesc topDesc;
                topDesc.sourceTrack = descs.size();
                topDesc.srcSize = canvas;
                topDesc.visible = true;
                topDesc.opacity = qBound(0.0, opacity, 1.0);
                topDesc.matteType = gpucomposite::MatteType::None;
                topDesc.blendModeOrdinal = static_cast<int>(blendMode);
                descs.append(topDesc);
                images.append(img);

                trackmatte16::MatteColorCtx ctx;
                c64 = trackmatte16::composeExport(descs, images, canvas, ctx);
                hasContent = true;
            };

            auto paintOverlayTrack16 = [&](int trackIndex, bool specialBlend) {
                for (const OverlayLayer &L : overlays) {
                    if (L.trackIndex != trackIndex)
                        continue;
                    if ((L.blendMode != BlendMode::Normal) != specialBlend)
                        continue;
                    QImage placed = L.image;
                    if (!L.layerStyle.isIdentity())
                        placed = layerstyle::apply(placed, L.layerStyle);
                    composeOne16(placed, L.opacity, L.blendMode, L.colorMeta);
                }
            };

            auto hasAdjustmentAtTrack16 = [&](int trackIndex) -> bool {
                for (const ActiveAdjustmentClip &adjustment : activeAdjustments) {
                    if (adjustment.trackIndex == trackIndex)
                        return true;
                }
                return false;
            };

            auto applyAdjustmentTrack16 = [&](int trackIndex) {
                if (!hasContent || !hasAdjustmentAtTrack16(trackIndex))
                    return;
                QImage before8 = hdrcomposite::to8bit(c64)
                                     .convertToFormat(QImage::Format_RGBA8888);
                QImage after8 = applyAdjustmentClipsAtTrack(before8, trackIndex);
                if (after8 != before8) {
                    c64 = after8.convertToFormat(QImage::Format_RGBA64_Premultiplied);
                }
            };

            for (int t = tracks.size() - 1; t >= 1; --t) {
                paintOverlayTrack16(t, false);
                applyAdjustmentTrack16(t);
            }

            if (v1Clip.isAdjustment) {
                applyAdjustmentTrack16(0);
            } else {
                const double v1Opacity = qBound(0.0, v1EffectiveOpacity, 1.0);
                if (v1Opacity > 0.001) {
                    QImage v1Base = base;
                    if (!v1Clip.layerStyle.isIdentity())
                        v1Base = layerstyle::apply(v1Base, v1Clip.layerStyle);
                    composeOne16(v1Base, v1Opacity, BlendMode::Normal, v1Clip.colorMeta);
                }
            }

            for (int t = 1; t < tracks.size(); ++t)
                paintOverlayTrack16(t, true);

            if (odtEnabled && hasContent) {
                c64 = clipodt::applyOdt16(
                    c64,
                    clipodt::OdtParams{
                        clipcolor::acesSpaceFor(v1Clip.colorMeta), true
                    });
            }
            stacked = hdrcomposite::to8bit(c64)
                          .convertToFormat(QImage::Format_RGBA8888);
        } else if (!activeAdjustments.isEmpty()) {
            QImage composed(base.size(), QImage::Format_ARGB32_Premultiplied);
            composed.fill(Qt::transparent);
            const QSize canvas(composed.width(), composed.height());

            auto paintPlacedLayer = [&](const QImage &placed, double opacity,
                                        BlendMode blendMode) {
                if (placed.isNull() || opacity <= 0.001)
                    return;
                if (blendMode != BlendMode::Normal) {
                    composed = LayerCompositor::blendImages(
                        composed, placed, blendMode,
                        qBound(0.0, opacity, 1.0))
                        .convertToFormat(QImage::Format_ARGB32_Premultiplied);
                    return;
                }
                QPainter p(&composed);
                p.setRenderHint(QPainter::SmoothPixmapTransform, false);
                p.setCompositionMode(QPainter::CompositionMode_SourceOver);
                p.setOpacity(qBound(0.0, opacity, 1.0));
                p.drawImage(0, 0, placed);
            };

            auto paintOverlayTrack = [&](int trackIndex, bool specialBlend) {
                for (const OverlayLayer &L : overlays) {
                    if (L.trackIndex != trackIndex)
                        continue;
                    if ((L.blendMode != BlendMode::Normal) != specialBlend)
                        continue;
                    QImage placed = L.image;
                    if (!L.layerStyle.isIdentity())
                        placed = layerstyle::apply(placed, L.layerStyle);
                    paintPlacedLayer(placed, L.opacity, L.blendMode);
                }
            };

            auto hasAdjustmentAtTrack = [&](int trackIndex) -> bool {
                for (const ActiveAdjustmentClip &adjustment : activeAdjustments) {
                    if (adjustment.trackIndex == trackIndex)
                        return true;
                }
                return false;
            };

            auto applyAdjustmentTrack = [&](int trackIndex) {
                if (!hasAdjustmentAtTrack(trackIndex))
                    return;
                QImage adjusted = applyAdjustmentClipsAtTrack(
                    composed.convertToFormat(QImage::Format_RGBA8888), trackIndex);
                composed = adjusted.convertToFormat(QImage::Format_ARGB32_Premultiplied);
            };

            // V1-wins stacking: paint highest track first (backmost), then walk
            // toward V1. An adjustment clip applies at its own z position to the
            // partial composite already painted behind it; lower-index/front
            // tracks are painted afterwards and are therefore unaffected.
            for (int t = tracks.size() - 1; t >= 1; --t) {
                paintOverlayTrack(t, false);
                applyAdjustmentTrack(t);
            }

            if (v1Clip.isAdjustment) {
                applyAdjustmentTrack(0);
            } else {
                const double v1Opacity = qBound(0.0, v1EffectiveOpacity, 1.0);
                if (v1Opacity > 0.001) {
                    QImage v1Base = base;
                    if (!v1Clip.layerStyle.isIdentity())
                        v1Base = layerstyle::apply(v1Base, v1Clip.layerStyle);
                    paintPlacedLayer(v1Base, v1Opacity, BlendMode::Normal);
                }
            }

            // Light-producing VFX footage is intentionally evaluated after
            // the V1 base. This keeps an upper-track black background from
            // covering the edit underneath while retaining the same blend
            // math as LayerCompositor's 13-mode implementation.
            for (int t = 1; t < tracks.size(); ++t)
                paintOverlayTrack(t, true);

            stacked = composed.convertToFormat(QImage::Format_RGBA8888);
        } else {
        // V1-wins stacking (PlaybackTypes.h:34): V1 (the base layer) paints
        // LAST so it ends up ON TOP; the overlay tracks (V2, V3, …) paint
        // UNDERNEATH it. `overlays` is collected ascending by track (V2 first,
        // V_max last), so paint them in REVERSE (highest track first = backmost)
        // and then paint the V1 base last (frontmost). This matches the
        // preview compositor's descending clipstack::layerPaintOrderLess sort,
        // so an opaque V1 occludes V2 in export exactly as in preview.
        const bool hasSpecialBlend = std::any_of(
            overlays.cbegin(), overlays.cend(),
            [](const OverlayLayer &layer) {
                return layer.blendMode != BlendMode::Normal;
            });
        if (use16 && hasSpecialBlend) {
            // 16 bit blend: the same order as the 8 bit chain below (Normal
            // layers back to front with V1 last, then the blend layers
            // ascending), composed by trackmatte16::composeExport with no
            // matte, with the same input transforms and output tonemap as the
            // blend-free 16 bit branch and the matte path.
            const QSize canvas(base.width(), base.height());
            const bool odtEnabled = clipodt::enabledFromEnv();
            const bool idtEnabled = clipidt::enabledFromEnv();
            aces::ColorSpace v1OutputSpace = aces::ColorSpace::sRGB;
            if (!odtEnabled && idtEnabled)
                v1OutputSpace = clipcolor::acesSpaceFor(v1Clip.colorMeta);

            QVector<gpucomposite::LayerDesc> descs;
            QVector<QImage> images;
            descs.reserve(overlays.size() + 1);
            images.reserve(overlays.size() + 1);
            auto addLayer = [&](QImage img, double opacity, BlendMode blendMode,
                                const decltype(v1Clip.colorMeta) &colorMeta) {
                if (odtEnabled)
                    img = clipcolor::toLinearWorking(img, colorMeta);
                else if (idtEnabled)
                    img = clipcolor::toUnifiedSpace(img, colorMeta, v1OutputSpace);
                gpucomposite::LayerDesc d;
                d.sourceTrack = descs.size();
                d.srcSize = canvas;
                d.visible = true;
                d.opacity = qBound(0.0, opacity, 1.0);
                d.matteType = gpucomposite::MatteType::None;
                d.blendModeOrdinal = static_cast<int>(blendMode);
                descs.append(d);
                images.append(img);
            };

            for (int i = overlays.size() - 1; i >= 0; --i) {
                const OverlayLayer &L = overlays[i];
                if (L.blendMode != BlendMode::Normal
                    || L.image.isNull() || L.opacity <= 0.001) {
                    continue;
                }
                QImage placed = L.image;
                if (!L.layerStyle.isIdentity())
                    placed = layerstyle::apply(placed, L.layerStyle);
                addLayer(placed, L.opacity, BlendMode::Normal, L.colorMeta);
            }
            const double v1Opacity = qBound(0.0, v1EffectiveOpacity, 1.0);
            if (v1Opacity > 0.001) {
                QImage v1Base = base;
                if (!v1Clip.layerStyle.isIdentity())
                    v1Base = layerstyle::apply(v1Base, v1Clip.layerStyle);
                addLayer(v1Base, v1Opacity, BlendMode::Normal, v1Clip.colorMeta);
            }
            for (int i = 0; i < overlays.size(); ++i) {
                const OverlayLayer &L = overlays[i];
                if (L.blendMode == BlendMode::Normal
                    || L.image.isNull() || L.opacity <= 0.001) {
                    continue;
                }
                QImage placed = L.image;
                if (!L.layerStyle.isIdentity())
                    placed = layerstyle::apply(placed, L.layerStyle);
                addLayer(placed, L.opacity, L.blendMode, L.colorMeta);
            }

            trackmatte16::MatteColorCtx ctx;
            QImage c64 = trackmatte16::composeExport(descs, images, canvas, ctx);
            if (odtEnabled) {
                c64 = clipodt::applyOdt16(
                    c64,
                    clipodt::OdtParams{
                        clipcolor::acesSpaceFor(v1Clip.colorMeta), true
                    });
            }
            stacked = hdrcomposite::to8bit(c64)
                          .convertToFormat(QImage::Format_RGBA8888);
        } else if (use16) {
            const QSize canvas(base.width(), base.height());
            QVector<QImage> placedBackToFront;
            QVector<double> opacities;
            placedBackToFront.reserve(overlays.size() + 1);
            opacities.reserve(overlays.size() + 1);

            const bool odtEnabled = clipodt::enabledFromEnv();
            const bool idtEnabled = clipidt::enabledFromEnv();
            aces::ColorSpace v1OutputSpace = aces::ColorSpace::sRGB;
            if (!odtEnabled && idtEnabled)
                v1OutputSpace = clipcolor::acesSpaceFor(v1Clip.colorMeta);

            for (int i = overlays.size() - 1; i >= 0; --i) {
                const OverlayLayer &L = overlays[i];
                if (L.image.isNull() || L.opacity <= 0.001)
                    continue;
                QImage placed = L.image;
                if (!L.layerStyle.isIdentity())
                    placed = layerstyle::apply(placed, L.layerStyle);
                if (odtEnabled)
                    placed = clipcolor::toLinearWorking(placed, L.colorMeta);
                else if (idtEnabled)
                    placed = clipcolor::toUnifiedSpace(placed, L.colorMeta, v1OutputSpace);
                placedBackToFront.append(placed);
                opacities.append(qBound(0.0, L.opacity, 1.0));
            }

            const double v1Opacity = qBound(0.0, v1EffectiveOpacity, 1.0);
            if (v1Opacity > 0.001) {
                QImage v1Base = base;
                if (!v1Clip.layerStyle.isIdentity())
                    v1Base = layerstyle::apply(v1Base, v1Clip.layerStyle);
                if (odtEnabled)
                    v1Base = clipcolor::toLinearWorking(v1Base, v1Clip.colorMeta);
                else if (idtEnabled)
                    v1Base = clipcolor::toUnifiedSpace(v1Base,
                                                       v1Clip.colorMeta,
                                                       v1OutputSpace);
                placedBackToFront.append(v1Base);
                opacities.append(v1Opacity);
            }

            if (odtEnabled) {
                QImage c64 = tlrcompose16::composeRgba64(placedBackToFront,
                                                         opacities,
                                                         canvas);
                const clipodt::OdtParams odtP{
                    clipcolor::acesSpaceFor(v1Clip.colorMeta), true
                };
                c64 = clipodt::applyOdt16(c64, odtP);
                stacked = hdrcomposite::to8bit(c64)
                              .convertToFormat(QImage::Format_RGBA8888);
            } else {
                stacked = tlrcompose16::composeRgba64ToRgba8888(placedBackToFront,
                                                                opacities,
                                                                canvas);
            }
        } else {
        QImage composed(base.size(), QImage::Format_ARGB32_Premultiplied);
        composed.fill(Qt::transparent);
        QPainter p(&composed);
        p.setRenderHint(QPainter::SmoothPixmapTransform, false);
        p.setCompositionMode(QPainter::CompositionMode_SourceOver);

        const QSize canvas(composed.width(), composed.height());
        for (int i = overlays.size() - 1; i >= 0; --i) {
            const OverlayLayer &L = overlays[i];
            if (L.blendMode != BlendMode::Normal)
                continue;
            if (L.image.isNull() || L.opacity <= 0.001)
                continue;
            QImage placed = L.image;
            if (!L.layerStyle.isIdentity())
                placed = layerstyle::apply(placed, L.layerStyle);
            p.setOpacity(qBound(0.0, L.opacity, 1.0));
            p.drawImage(0, 0, placed);
        }
        // V1 base painted last → on top. `base` is already placed at outSize
        // via the V1 clip transform (fast-path scaled() or clipgeom).
        const double v1Opacity = qBound(0.0, v1EffectiveOpacity, 1.0);
        if (v1Opacity > 0.001) {
            QImage v1Base = base;
            if (!v1Clip.layerStyle.isIdentity())
                v1Base = layerstyle::apply(v1Base, v1Clip.layerStyle);
            p.setOpacity(v1Opacity);
            p.drawImage(0, 0, v1Base);
        }
        p.end();

        // Screen/Add (and the other supported modes) are overlaid after V1.
        // The CPU reference is the existing LayerCompositor, so preview and
        // export share the exact same blend equation.
        for (int i = 0; i < overlays.size(); ++i) {
            const OverlayLayer &L = overlays[i];
            if (L.blendMode == BlendMode::Normal
                || L.image.isNull() || L.opacity <= 0.001) {
                continue;
            }
            QImage placed = L.image;
            if (!L.layerStyle.isIdentity())
                placed = layerstyle::apply(placed, L.layerStyle);
            composed = LayerCompositor::blendImages(
                composed, placed, L.blendMode,
                qBound(0.0, L.opacity, 1.0));
        }

        stacked = composed.convertToFormat(QImage::Format_RGBA8888);
        }
        }
    } else {
        // Track-matte timelines: the matte ADJACENCY contract ("the clip above
        // provides the matte'd clip's alpha") is encoded as array-index links
        // (matteSourceLayerIndex) resolved above in the ascending index space,
        // and trackmatte::composite's isValidMatteSource hard-reserves index 0
        // as the V1 base (never a matte source). Reversing the array to put V1
        // frontmost would push the highest track to index 0 and make a
        // legitimately-top matte SOURCE fail that guard — silently dropping the
        // matte. So the shared SSOT array order is kept ascending here to
        // PRESERVE the matte adjacency relationships exactly (per the spec's
        // "判断が難しければマット隣接関係は維持" fallback). The z-order flip to
        // V1-on-top is applied to every non-matte path (matte-free branch above,
        // preview compositor, special-clip composite); matte'd stacks keep their
        // adjacency-driven order so the alpha relationships stay correct.
        QVector<CompositeLayer> layers;
        QVector<QImage> layerImages;
        layers.reserve(renderLayers.size());
        layerImages.reserve(renderLayers.size());
        for (const RenderLayer &renderLayer : renderLayers) {
            layers.append(renderLayer.layer);
            QImage layerImage = renderLayer.image;
            if (!renderLayer.layerStyle.isIdentity())
                layerImage = layerstyle::apply(layerImage, renderLayer.layerStyle);
            layerImages.append(layerImage);
        }

        if (hdrmatte16::enabledFromEnv()
            || (hdrexport16::enabledFromEnv() && clipodt::enabledFromEnv())) {
            const QSize canvas(base.width(), base.height());   // == outSize
            const bool odtEnabled = clipodt::enabledFromEnv();
            const bool idtEnabled = clipidt::enabledFromEnv();
            aces::ColorSpace v1OutputSpace = aces::ColorSpace::sRGB;
            if (!odtEnabled && idtEnabled)
                v1OutputSpace = clipcolor::acesSpaceFor(v1Clip.colorMeta);

            QVector<gpucomposite::LayerDesc> descs;
            QVector<QImage> images;
            descs.reserve(renderLayers.size());
            images.reserve(renderLayers.size());
            for (const RenderLayer &rl : renderLayers) {
                gpucomposite::LayerDesc d;
                d.sourceTrack = descs.size();              // ascending; composeExport uses array order anyway
                d.srcSize = rl.image.isNull() ? canvas : rl.image.size();
                d.visible = rl.layer.visible;
                d.opacity = rl.layer.opacity;
                d.matteType = static_cast<gpucomposite::MatteType>(
                    static_cast<int>(rl.layer.matteType));
                d.matteSourceIndex = rl.layer.matteSourceLayerIndex;
                d.blendModeOrdinal = static_cast<int>(rl.layer.blendMode);
                descs.append(d);

                QImage img = rl.image;
                if (!rl.layerStyle.isIdentity())
                    img = layerstyle::apply(img, rl.layerStyle);
                if (odtEnabled)
                    img = clipcolor::toLinearWorking(img, rl.colorMeta);
                else if (idtEnabled)
                    img = clipcolor::toUnifiedSpace(img, rl.colorMeta, v1OutputSpace);
                images.append(img);
            }

            trackmatte16::MatteColorCtx ctx;
            if (odtEnabled) {
                ctx.matteSourceIsLinear = true;
                ctx.odtForLuma = clipodt::OdtParams{
                    clipcolor::acesSpaceFor(v1Clip.colorMeta), false
                };
            } else {
                // Matte source is already display-referred (IDT-unified or raw).
                ctx.matteSourceIsLinear = false;
            }

            QImage c64 = trackmatte16::composeExport(descs, images, canvas, ctx);
            if (odtEnabled) {
                c64 = clipodt::applyOdt16(
                    c64,
                    clipodt::OdtParams{
                        clipcolor::acesSpaceFor(v1Clip.colorMeta), true
                    });
            }
            stacked = hdrcomposite::to8bit(c64)
                          .convertToFormat(QImage::Format_RGBA8888);
        } else {
            const QImage composed = trackmatte::composite(layers, layerImages, outSize);
            stacked = composed.convertToFormat(QImage::Format_RGBA8888);
        }
    }

    if (hasTrackMatteLayer && !activeAdjustments.isEmpty()) {
        for (int t = 1; t < tracks.size(); ++t)
            stacked = applyAdjustmentClipsAtTrack(stacked, t);
    }

    // Public contract: Format_RGBA8888 at outSize (Timeline.h header / S2).
    // Keep callers and framediff::mse on the documented format.

    // S6 — over the fully-composited multi-track frame, apply the
    // adjustment-layer grade THEN bake text overlays, in the preview's order
    // (composite -> adjustment grade @GLPreview.cpp:2124-2167 -> text bake
    // @VideoPlayer.cpp:1911). Both are strict no-ops when the timeline has no
    // adjustment layer / the V1 clip has no text, preserving S3 multi-track
    // parity exactly.
    const QImage adj = applyTimelineGlobals
        ? applyAdjustmentLayers(stacked, passAdjustments, sampledUsec)
        : applyAdjustmentLayersKeepingAlpha(stacked, passAdjustments, sampledUsec);
    return finishTransitions(applyTextOverlays(
        adj, sampledUsec, &v1Clip, generatedCaptions));
}

QImage renderFrameAtSingleWithSequenceSnapshot(
    const Timeline *timeline,
    qint64 usec,
    QSize outSize,
    const QVector<TimelineSequence> &sequenceSnapshot,
    const ParkedSidecars &parkedSidecars)
{
    if (!timeline)
        return QImage();
    QVector<QString> sequenceStack;
    const QString activeId = timeline->activeSequenceId();
    if (!activeId.isEmpty())
        sequenceStack.append(activeId);
    const QVector<Light3D> lightSnapshot = timeline->projectLights();
    const QVector<Light3DState> projectLights = light3d::statesAt(
        lightSnapshot, static_cast<double>(usec) / 1'000'000.0);
    const QVector<EnhancedTextOverlay> generatedCaptionSnapshot =
        timeline->generatedCaptionOverlays();
    return renderFrameFromTracks(timeline,
                                 snapshotsFromTimeline(timeline),
                                 generatedCaptionSnapshot,
                                 usec,
                                 outSize,
                                 /*sequenceDepth=*/0,
                                 sequenceSnapshot,
                                 sequenceStack,
                                 projectLights,
                                 timeline->projectLightViewPosition(),
                                 /*applyTimelineGlobals=*/true,
                                 /*applyProjectLighting=*/true,
                                 /*sampleFromLeftBoundary=*/false,
                                 parkedSidecars,
                                 /*nestedSidecars=*/nullptr);
}

} // namespace

static QImage renderClipSourceAtStage(const Timeline *timeline, int trackIdx, int clipIdx,
                                      qint64 usec, QSize outSize, bool stopAfterBrush)
{
    if (!timeline)
        return QImage();
    if (outSize.isEmpty())
        outSize = timeline->projectOutputSize();
    if (outSize.isEmpty())
        return QImage();
    // Same clip choice and time mapping as renderFrameAt's top-level pass
    // (selectClipOnTrack / sourceSecondOnTrack, the `sourceAt` of
    // renderFrameFromTracks), without counting disabled-clip skips.
    const QVector<RenderTrackSnapshot> tracks = snapshotsFromTimeline(timeline);
    if (trackIdx < 0 || trackIdx >= tracks.size()
        || clipIdx < 0 || clipIdx >= tracks[trackIdx].clips.size())
        return QImage();
    const double targetSec = static_cast<double>(usec) / 1'000'000.0;
    bool hasTransitions = false;
    const QVector<QVector<OverlapInterval>> intervals = overlapIntervalsForTracks(
        timeline, tracks, /*applyTimelineGlobals=*/true, &hasTransitions);
    QVector<int> overlapA;
    QVector<int> overlapB;
    overlapPairsAt(tracks, intervals, targetSec, overlapA, overlapB);
    double start = 0.0;
    if (selectClipOnTrack(tracks, intervals, overlapA, overlapB, trackIdx,
                          targetSec, /*clamp=*/trackIdx == 0, &start,
                          /*countDisabled=*/false) != clipIdx)
        return QImage();
    const QVector<TimelineSequence> sequenceSnapshot = timeline->sequences();
    const ClipInfo &c = tracks[trackIdx].clips[clipIdx];
    const double localSec = targetSec - start;
    const bool reverse = clipParticipatesInReverseComposition(c, sequenceSnapshot);
    const double sourceSec = sourceSecondOnTrack(
        tracks, intervals, overlapA, overlapB, trackIdx, clipIdx, c, localSec, reverse,
        /*topLevel=*/true, /*countDisabled=*/false);
    const std::optional<RampSourceMapping> rampSamples = rampSampleMappingOnTrack(
        tracks, intervals, overlapA, overlapB, trackIdx, clipIdx, c, reverse,
        /*topLevel=*/true);
    QVector<QString> sequenceStack;
    const QString activeId = timeline->activeSequenceId();
    if (!activeId.isEmpty())
        sequenceStack.append(activeId);
    const QVector<Light3DState> projectLights = light3d::statesAt(
        timeline->projectLights(), targetSec);
    return renderClipLayerSource(
        timeline, timeline->rotoEntries(), trackIdx, clipIdx, c, sourceSec,
        localSec, outSize, /*sequenceDepth=*/0, sequenceSnapshot, sequenceStack,
        projectLights, timeline->projectLightViewPosition(),
        /*sampleFromLeftBoundary=*/false, timeline->parkedSidecarsBySequence(),
        /*promoteMaskTo16=*/true, stopAfterBrush, rampSamples ? &*rampSamples : nullptr);
}

QImage renderClipSourceAt(const Timeline *timeline, int trackIdx, int clipIdx,
                          qint64 usec, QSize outSize)
{
    return renderClipSourceAtStage(timeline, trackIdx, clipIdx, usec, outSize, false);
}

bool clipLocalSecAt(const Timeline *timeline, int trackIdx, int clipIdx,
                    double timelineSec, double *localSec)
{
    if (!timeline || !localSec)
        return false;
    const QVector<RenderTrackSnapshot> tracks = snapshotsFromTimeline(timeline);
    if (trackIdx < 0 || trackIdx >= tracks.size()
        || clipIdx < 0 || clipIdx >= tracks[trackIdx].clips.size())
        return false;
    bool hasTransitions = false;
    const QVector<QVector<OverlapInterval>> intervals = overlapIntervalsForTracks(
        timeline, tracks, /*applyTimelineGlobals=*/true, &hasTransitions);
    QVector<int> overlapA;
    QVector<int> overlapB;
    overlapPairsAt(tracks, intervals, timelineSec, overlapA, overlapB);
    if (overlapA[trackIdx] >= 0) {
        // Export draws the incoming B member at targetSec - b.timelineStart,
        // so either overlap member measures local time from its own interval.
        for (const int idx : {overlapA[trackIdx], overlapB[trackIdx]}) {
            if (idx >= 0 && intervals[trackIdx][idx].clipIdx == clipIdx) {
                *localSec = timelineSec - intervals[trackIdx][idx].timelineStart;
                return true;
            }
        }
    }
    double start = 0.0;
    if (selectClipOnTrack(tracks, intervals, overlapA, overlapB, trackIdx,
                          timelineSec, /*clamp=*/trackIdx == 0, &start,
                          /*countDisabled=*/false) == clipIdx) {
        *localSec = timelineSec - start;
        return true;
    }
    double cursor = 0.0;
    for (int i = 0; i < clipIdx; ++i)
        cursor += tracks[trackIdx].clips[i].leadInSec
                + tracks[trackIdx].clips[i].effectiveDuration();
    const ClipInfo &c = tracks[trackIdx].clips[clipIdx];
    *localSec = qBound(0.0, timelineSec - (cursor + c.leadInSec), c.effectiveDuration());
    return true;
}

QVector<QPair<int, int>> brushActiveClipsAt(const Timeline *timeline, double timelineSec)
{
    QVector<QPair<int, int>> active;
    if (!timeline)
        return active;
    const QVector<RenderTrackSnapshot> tracks = snapshotsFromTimeline(timeline);
    bool hasTransitions = false;
    const QVector<QVector<OverlapInterval>> intervals = overlapIntervalsForTracks(
        timeline, tracks, /*applyTimelineGlobals=*/true, &hasTransitions);
    QVector<int> overlapA;
    QVector<int> overlapB;
    overlapPairsAt(tracks, intervals, timelineSec, overlapA, overlapB);
    for (int t = 0; t < tracks.size(); ++t) {
        if (overlapA[t] >= 0) {
            active.append({t, intervals[t][overlapA[t]].clipIdx});
            active.append({t, intervals[t][overlapB[t]].clipIdx});
            continue;
        }
        double start = 0.0;
        const int idx = selectClipOnTrack(tracks, intervals, overlapA, overlapB, t,
                                          timelineSec, /*clamp=*/t == 0, &start,
                                          /*countDisabled=*/false);
        if (idx >= 0)
            active.append({t, idx});
    }
    return active;
}

bool exportSelectedClipAt(const Timeline *timeline, int trackIdx, double timelineSec,
                          int *clipIdx, double *selectedStartSec)
{
    if (!timeline || !clipIdx || !selectedStartSec)
        return false;
    const QVector<RenderTrackSnapshot> tracks = snapshotsFromTimeline(timeline);
    if (trackIdx < 0 || trackIdx >= tracks.size())
        return false;
    bool hasTransitions = false;
    const QVector<QVector<OverlapInterval>> intervals = overlapIntervalsForTracks(
        timeline, tracks, /*applyTimelineGlobals=*/true, &hasTransitions);
    QVector<int> overlapA;
    QVector<int> overlapB;
    overlapPairsAt(tracks, intervals, timelineSec, overlapA, overlapB);
    double start = 0.0;
    const int idx = selectClipOnTrack(tracks, intervals, overlapA, overlapB, trackIdx,
                                      timelineSec, /*clamp=*/trackIdx == 0, &start,
                                      /*countDisabled=*/false);
    if (idx < 0)
        return false;
    *clipIdx = idx;
    *selectedStartSec = start;
    return true;
}

QImage renderClipLayerSourceStageForTest(const Timeline *timeline, int trackIdx, int clipIdx,
                                         qint64 usec, Stage stage, QSize outSize)
{
    return renderClipSourceAtStage(timeline, trackIdx, clipIdx, usec, outSize,
                                   stage == Stage::AfterBrush);
}

quint64 clipLayerSourceCallsForTest()
{
    return g_clipLayerSourceCalls.load(std::memory_order_relaxed);
}

QImage renderClipSourceFrameForEcho(const Timeline *timeline,
                                    const ClipInfo &clip,
                                    double sourceSeconds,
                                    double clipLocalSeconds,
                                    QSize outSize,
                                    qint64 timelineUsec,
                                    bool prepare)
{
    if (!timeline || outSize.isEmpty())
        return QImage();

    const QVector<TimelineSequence> sequenceSnapshot = timeline->sequences();
    QVector<QString> sequenceStack;
    const QString activeId = timeline->activeSequenceId();
    if (!activeId.isEmpty())
        sequenceStack.append(activeId);
    const QVector<Light3DState> projectLights = light3d::statesAt(
        timeline->projectLights(),
        static_cast<double>(timelineUsec) / 1'000'000.0);

    const QImage source = renderClipSourceFrame(
        timeline, clip, sourceSeconds, clipLocalSeconds,
        outSize, /*sequenceDepth=*/0,
        sequenceSnapshot, sequenceStack, projectLights,
        timeline->projectLightViewPosition(),
        /*sampleFromLeftBoundary=*/false, timeline->parkedSidecarsBySequence());
    if (source.isNull())
        return QImage();
    if (!prepare)
        return source;
    const QImage prepared = prepareClipSourceForEcho(source, clip, clipLocalSeconds);
    return applyClipText3D(prepared, clip, clipLocalSeconds, clip.uid);
}

QImage prepareClipSourceForEcho(const QImage &source, const ClipInfo &clip,
                                double clipLocalSeconds)
{
    if (source.isNull())
        return source;
    return gradeClipNativeFrame(
        applyVfxFootageControls(source, clip), clip, clipLocalSeconds);
}

QImage applyClipFxStackFromSource(const QImage &source, const ClipInfo &clip,
                                  double clipLocalSeconds)
{
    if (source.isNull()) return source;
    const QImage native = applyVfxFootageControls(source, clip);
    QImage result = tryFusedClipFx(native, clip, clipLocalSeconds);
    if (result.isNull()) {
        const QImage graded = native.isNull() ? native : gradeClipNativeFrame(native, clip, clipLocalSeconds);
        result = applyClipFxPack(graded, clip, clipLocalSeconds);
    }
    return applyClipMeshWarp(result, clip, clipLocalSeconds);
}

QImage applyClipFxStackWithEchoFromSource(
    const QImage &source, const ClipInfo &clip, double clipLocalSeconds,
    double sourceSeconds, const EchoFrameProvider &frameProvider,
    const RampSourceMapping *rampMapping)
{
    // US-1301: the CPU preview sends every mesh-warp / puppet clip here. Without
    // an active Echo / RollingShutter, take the export path (applyClipFxPack has
    // the US-1004 alpha carry loop; applyClipFxPackWithEcho does not).
    if (!hasActiveEcho(clip, clipLocalSeconds)
        && !hasActiveRollingShutter(clip, clipLocalSeconds))
        return applyClipFxStackFromSource(source, clip, clipLocalSeconds);
    return applyClipMeshWarp(applyClipFxPackWithEcho(
        prepareClipSourceForEcho(source, clip, clipLocalSeconds),
        clip, clipLocalSeconds, sourceSeconds, frameProvider, rampMapping), clip, clipLocalSeconds);
}

QImage detail::renderFrameAtSingle(const Timeline *timeline, qint64 usec, QSize outSize)
{
    if (!timeline)
        return QImage();
    const QVector<TimelineSequence> sequenceSnapshot = timeline->sequences();
    return renderFrameAtSingleWithSequenceSnapshot(timeline, usec, outSize,
                                                   sequenceSnapshot,
                                                   timeline->parkedSidecarsBySequence());
}

QImage renderFrameAt(const Timeline *timeline, qint64 usec, QSize outSize)
{
    return detail::renderFrameAtSingle(timeline, usec, outSize);
}

QImage renderFrameAt(const Timeline *timeline, qint64 usec, QSize outSize,
                     double frameDurationUs)
{
    const bool envMotionBlur = motionblur::enabledFromEnv();
    if (!motionblur::activeForTimeline(timeline, envMotionBlur)
        || frameDurationUs <= 0.0) {
        return detail::renderFrameAtSingle(timeline, usec, outSize);
    }

    const int n = motionblur::sampleCountFromEnv();
    const double shutterAngle = motionblur::shutterAngleFromEnv();
    if (shutterAngle <= 0.0)
        return detail::renderFrameAtSingle(timeline, usec, outSize);

    const QVector<TimelineSequence> sequenceSnapshot =
        timeline ? timeline->sequences() : QVector<TimelineSequence>();
    const ParkedSidecars parkedSidecars =
        timeline ? timeline->parkedSidecarsBySequence() : ParkedSidecars();
    const double windowUs = (shutterAngle / 360.0) * frameDurationUs;

    QVector<QImage> samples;
    samples.reserve(n);
    for (int k = 0; k < n; ++k) {
        const double centered =
            static_cast<double>(k) - (static_cast<double>(n - 1) / 2.0);
        const qint64 sampleUsec =
            usec + qRound64(centered * windowUs / static_cast<double>(n));
        samples.append(renderFrameAtSingleWithSequenceSnapshot(
            timeline, sampleUsec, outSize, sequenceSnapshot, parkedSidecars));
    }

    const QImage averaged = motionblur::averagePremultiplied(samples);
    return averaged.isNull()
        ? renderFrameAtSingleWithSequenceSnapshot(timeline, usec, outSize,
                                                  sequenceSnapshot, parkedSidecars)
        : averaged;
}

clipanim::EvalEnv dynamicEvalEnv(const Timeline *timeline)
{
    clipanim::EvalEnv env;
    if (timeline) {
        env.fps = timeline->projectFrameRate();
        env.canvas = timeline->projectOutputSize();
    }
    return env;
}

std::optional<ParentLayerHit> parentLayerAt(const Timeline *timeline, qint64 usec,
                                            int trackIdx, int clipIdx)
{
    if (!timeline)
        return std::nullopt;
    // Same inputs renderFrameAt's top-level pass uses: timeline tracks,
    // timeline overlap intervals, no left-boundary sampling.
    const QVector<RenderTrackSnapshot> tracks = snapshotsFromTimeline(timeline);
    const double targetSec = static_cast<double>(usec) / 1'000'000.0;
    bool hasTransitions = false;
    const QVector<QVector<OverlapInterval>> intervals = overlapIntervalsForTracks(
        timeline, tracks, /*applyTimelineGlobals=*/true, &hasTransitions);
    QVector<int> overlapA;
    QVector<int> overlapB;
    overlapPairsAt(tracks, intervals, targetSec, overlapA, overlapB);
    return parentLayerAtInTracks(tracks, intervals, overlapA, overlapB,
                                 targetSec, trackIdx, clipIdx,
                                 timeline->sequences(),
                                 /*sampleFromLeftBoundary=*/false, /*topLevel=*/true);
}

namespace detail {

void resetParentLayerAtCallCountForTest()
{
    g_parentLayerAtCalls.store(0, std::memory_order_relaxed);
}

quint64 parentLayerAtCallCountForTest()
{
    return g_parentLayerAtCalls.load(std::memory_order_relaxed);
}

void setLayerTimeObservationForTest(bool enabled)
{
    QMutexLocker lock(&g_layerTimeObservationMutex);
    g_observedLayerTimes.clear();
    g_layerTimeObservation.store(enabled, std::memory_order_relaxed);
}

QVector<ObservedLayerTime> observedLayerTimesForTest()
{
    QMutexLocker lock(&g_layerTimeObservationMutex);
    return g_observedLayerTimes;
}

QImage decodeClipFrameNativeForTest(const QString &filePath, double sourceSec,
                                   bool usePreviousSourceFrame, double sourceInSec)
{
    // Thin pass-through to the production decode helper so the parity
    // selftest's reference path uses the byte-identical libav+sws decode
    // renderFrameAt applies per layer. No logic is duplicated.
    return decodeClipFrameNative(filePath, sourceSec, usePreviousSourceFrame, sourceInSec);
}


} // namespace detail

} // namespace tlrender
