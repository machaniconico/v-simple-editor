#include "VideoPlayer.h"
#include "ExternalGenerator.h"
#include "libavcore/FrameGrab.h"
#include <QCoreApplication>
#include <QEvent>
#include <QScopedValueRollback>
#include <QScopeGuard>
#include <QSet>
#include "GLPreview.h"
#include "TimelineFrameRenderer.h"
#include "Timeline.h"
#include "LayerStyle.h"
#include "UndoTrace.h"
#include "ProxyManager.h"
#include "StabilizerWarp.h"    // US-2203: stabwarp::applyForExport for V1's layer
#include "TextOverlayBake.h"   // textbake::bakeOverlays (shared text baker SSOT)
#include "ClipGeometry.h"      // clipgeom::renderLayer (shared clip-placement SSOT)
#include "clipanim/ClipAnim.h" // S1 — motion/opacity keyframe evaluation
#include "TrackMatteKey.h"     // STAGE4B: trackMatteClipKey (canonical matte clip key)
#include "VfxFootageLibrary.h" // VFX-C source-side black level + intensity
#include "playback/LiveMatteResolve.h" // STAGE4B: clipstack::resolveLiveMatteSources
#include "playback/clipidt_flag.h"
#include "playback/hdrexport16_flag.h"
#include "playback/hdrmatte16_flag.h"
#include "playback/hdroverlay_flag.h"
#include "playback/idtgpu_flag.h"   // Stage9-GPU-IDT Story2: VEDITOR_HDR_IDT_GPU
#include "playback/PixFmtDepth.h"   // pixfmtdepth::bitDepthFromPixFmt (null-safe per-component depth)
#include "playback/SnsFit.h"
#include "playback/TlrCompose16.h"
#include "playback/HdrCompositeMath.h"
#include "color/ClipColorTransform.h"
#include "color/ClipOdt.h"
#include "gpucomposite_flag.h"
#include "gpu/GpuSmartRenderCache.h" // P3-2: 再生 / スクラブの SSOT フレームを内容キーでキャッシュ
#include <condition_variable>
#include <utility>
#include <algorithm>           // std::stable_sort

// Free comparator for the production layer sort. Extracted from the inline
// lambda in handlePlaybackTick so the S3-STACK predicate sub-assertion in
// main.cpp can exercise the EXACT same comparator and catch a re-inversion.
// Returns true when `a` should paint BEFORE `b` (i.e. is deeper in the stack).
// V1-wins stacking (PlaybackTypes.h:34): V1 (sourceTrack 0) paints LAST so it
// ends up ON TOP; the highest track (largest sourceTrack) paints FIRST so it is
// the backmost layer. SourceOver draws the last image frontmost, so to make V1
// frontmost the comparator sorts DESCENDING by sourceTrack (V_max first → back,
// V1 last → front).
// Lives in namespace clipstack to avoid GLOBAL-namespace ODR/symbol pollution.
namespace clipstack {
bool layerPaintOrderLess(const VideoPlayer::DecodedLayer &a,
                         const VideoPlayer::DecodedLayer &b)
{
    return a.sourceTrack > b.sourceTrack;
}
} // namespace clipstack

#if defined(_WIN32)
// Phase 1e — d3d11.h pulls in WinSDK 10.0.26100 headers that fight Qt's
// QCborTag operator==, so we keep the AVD3D11VADeviceContext peek inside
// D3D11Bridge.cpp where d3d11.h is the only public header. Here we just
// forward-declare the bridge entry point.
extern "C" void *veditor_avHwDeviceCtxToD3D11Device(AVBufferRef *ref);
#endif
#include <QSettings>
#include <QResizeEvent>
#include <QSignalBlocker>
#include <QStackedWidget>
#include <QUrl>
#include <QtGlobal>
#include <QDebug>
#include <QPointer>
#include <QTimer>
#include <QElapsedTimer>
#include <QJsonDocument>
#include <QJsonObject>
#include <QtConcurrent>
#include <QPaintEvent>
#include <QPainter>
#include <QPainterPath>
#include <QLinearGradient>
#include <QRadialGradient>
#include <QPen>
#include <QFontDatabase>
#include <QFontMetrics>
#include <atomic>
#include <cmath>
#include <limits>
#include <stdexcept>

extern "C" {
#include <libavutil/imgutils.h>
}

namespace veditor {
bool parentingEnabledFromEnv();
}

namespace clipmask {
QImage applyRasterAlphaMask(const QImage &sourceImage, const QVector<Mask> &masks);
}

namespace videopreview {
const ClipInfo *clipForPlaybackEntry(const Timeline *timeline, const PlaybackEntry &entry)
{
    if (!timeline)
        return nullptr;
    const auto &tracks = timeline->videoTracks();
    const auto *track = tracks.value(entry.sourceTrack, nullptr);
    if (!track)
        return nullptr;
    const auto &clips = track->clips();
    if (entry.sourceClipIndex < 0 || entry.sourceClipIndex >= clips.size())
        return nullptr;
    return &clips[entry.sourceClipIndex];
}

namespace {

bool gpuPreviewSupportsEffect(VideoEffectType type)
{
    return type == VideoEffectType::Blur
        || type == VideoEffectType::Noise
        || type == VideoEffectType::Sepia
        || type == VideoEffectType::Grayscale
        || type == VideoEffectType::Invert
        || type == VideoEffectType::Vignette;
}

QImage prepareClipForCpuComposite(
    const QImage &source, const ClipInfo &clip, double clipLocalSeconds,
    double sourceSeconds,
    const std::function<QImage(double, double)> &frameProvider,
    const QVector<Mask> &masks,
    const PlaybackEntry *v1Entry = nullptr, int trackIdx = -1,
    const tlrender::RampSourceMapping *rampMapping = nullptr)
{
    // US-2204: V1's stabilizer goes on the source before the clip-local FX, and on
    // every echo sample at its own source time, as tlrender::renderClipSource does.
    // `v1Entry` null (the selftest seams) = no stabilizer.
    ClipInfo stabClip;
    if (v1Entry)
        stabClip.stabilizerKeyframes = v1Entry->stabilizerKeyframes;
    const auto stabilize = [&](const QImage &frame, double sourceSec) {
        return v1Entry ? stabwarp::applyForExport(frame, stabClip, trackIdx,
                                                  /*sequenceDepth=*/0, sourceSec,
                                                  v1Entry->stabilizerSourceSize)
                       : frame;
    };
    std::function<QImage(double, double)> sampleProvider = frameProvider;
    if (v1Entry && frameProvider) {
        // The caller hands over the raw sample (prepare=false): stabilize, then
        // VFX / grade, the export provider's order.
        sampleProvider = [&](double sampleSourceSec, double sampleLocalSec) {
            return tlrender::prepareClipSourceForEcho(
                stabilize(frameProvider(sampleSourceSec, sampleLocalSec),
                          sampleSourceSec),
                clip, sampleLocalSec);
        };
    }
    const QImage stabilized = stabilize(source, sourceSeconds);
    const QImage effected = (tlrender::hasActiveEcho(clip, clipLocalSeconds)
        || tlrender::hasActiveRollingShutter(clip, clipLocalSeconds)
        || tlrender::hasActiveMeshWarp(clip) || clip.hasPuppetPins())
        ? tlrender::applyClipFxStackWithEchoFromSource(
              stabilized, clip, clipLocalSeconds, sourceSeconds, sampleProvider, rampMapping)
        : tlrender::applyClipFxStackFromSource(
              stabilized, clip, clipLocalSeconds);
    if (effected.isNull() || masks.isEmpty())
        return effected;
    return clipmask::applyRasterAlphaMask(effected, masks);
}

} // namespace

bool stackRequiresClipLocalCpu(const QVector<VideoEffect> &effects,
                               bool gpuAvailable)
{
    return std::any_of(
        effects.cbegin(), effects.cend(),
        [gpuAvailable](const VideoEffect &effect) {
            if (!effect.enabled)
                return false;
            const bool hasTiming = effect.startSec >= 0.0
                || effect.endSec >= 0.0;
            return !gpuAvailable || hasTiming || effect.hasActiveEffectMask()
                || !gpuPreviewSupportsEffect(effect.type);
        });
}

QImage prepareEchoClipForComposite(
    const QImage &source, const ClipInfo &clip, double clipLocalSeconds,
    double sourceSeconds,
    const std::function<QImage(double, double)> &frameProvider,
    const QVector<Mask> &masks)
{
    return prepareClipForCpuComposite(
        source, clip, clipLocalSeconds, sourceSeconds, frameProvider, masks);
}

bool shouldApplyCanvasPreviewStack(const QVector<VideoEffect> &evaluated,
                                   bool gpuAvailable,
                                   bool clipFxHandledPerClip,
                                   bool sequencePlayback)
{
    if (evaluated.isEmpty() || clipFxHandledPerClip)
        return false;
    if (!sequencePlayback)
        return true;
    return !stackRequiresClipLocalCpu(evaluated, gpuAvailable);
}

QImage warpV1LayerForPreview(const QImage &v1, const PlaybackEntry &entry, qint64 sourceUs)
{
    ClipInfo clip;
    clip.stabilizerKeyframes = entry.stabilizerKeyframes;
    return stabwarp::applyForExport(v1, clip, entry.sourceTrack, /*sequenceDepth=*/0,
                                    static_cast<double>(sourceUs) / 1.0e6,
                                    entry.stabilizerSourceSize);
}
} // namespace videopreview

QImage VideoPlayer::composeCpuPreviewForTest(
    const QImage &v1Source, const ClipInfo &v1Clip,
    const std::function<QImage(double, double)> &v1FrameProvider,
    const QImage &v2Source, const ClipInfo &v2Clip,
    const std::function<QImage(double, double)> &v2FrameProvider,
    double clipLocalSeconds, double sourceSeconds, QSize canvasSize)
{
    if (v1Source.isNull() || v2Source.isNull() || canvasSize.isEmpty())
        return QImage();

    const QVector<VideoEffect> v1Effects =
        clipanim::effectiveEffectsAt(v1Clip, clipLocalSeconds);
    const QVector<VideoEffect> v2Effects =
        clipanim::effectiveEffectsAt(v2Clip, clipLocalSeconds);
    if (!v1Clip.hasPuppetPins() && !v2Clip.hasPuppetPins()
        && !tlrender::hasActiveMeshWarp(v1Clip)
        && !tlrender::hasActiveMeshWarp(v2Clip)
        && !videopreview::stackRequiresClipLocalCpu(v1Effects)
        && !videopreview::stackRequiresClipLocalCpu(v2Effects)) {
        return QImage();
    }

    const QImage v1Prepared = videopreview::prepareClipForCpuComposite(
        v1Source, v1Clip, clipLocalSeconds, sourceSeconds,
        v1FrameProvider, v1Clip.maskSystem.masks());
    const QImage v2Prepared = videopreview::prepareClipForCpuComposite(
        v2Source, v2Clip, clipLocalSeconds, sourceSeconds,
        v2FrameProvider, v2Clip.maskSystem.masks());
    if (v1Prepared.isNull() || v2Prepared.isNull())
        return QImage();

    QImage composed(canvasSize, QImage::Format_ARGB32_Premultiplied);
    composed.fill(Qt::black);
    QPainter painter(&composed);
    painter.setRenderHint(QPainter::SmoothPixmapTransform, false);
    painter.setCompositionMode(QPainter::CompositionMode_SourceOver);

    auto paintClip = [&](const QImage &prepared, const ClipInfo &clip) {
        const clipgeom::ClipTransform transform{
            clip.videoScale, clip.videoDx, clip.videoDy,
            clip.rotation2DDegrees};
        const QImage placed = clipgeom::renderLayer(
            prepared, transform, canvasSize, /*smooth=*/false);
        painter.setOpacity(qBound(0.0, clip.opacity, 1.0));
        painter.drawImage(0, 0, placed);
    };

    // V1-wins ordering is the production VideoPlayer ordering: V2 is the
    // back layer and V1 is painted last/frontmost.
    paintClip(v2Prepared, v2Clip);
    paintClip(v1Prepared, v1Clip);
    painter.end();
    return composed.convertToFormat(QImage::Format_RGBA8888);
}

namespace {

// P3-2: プレビュー表示用の tlrender::renderFrameAt をスマートキャッシュ経由にする。
// 引数 (timeline, usec, size) はすべて computeFrameKey に入っている。内容から決められない
// フレーム (空キー) は毎回描画する。同じキーの同時ミスは 1 回だけ描画される。
// 描画に失敗した null フレームは ImageLru::insert が保存しない。オフライン素材を含む
// タイムラインは、素材の層が落ちた絵を残さないようキャッシュを通さずに毎回描画する。
struct PreviewFrameResult {
    QImage image;
    playback::PlaybackStatsTracker::PathKind path;
};

PreviewFrameResult renderPreviewFrameCached(const Timeline *timeline, qint64 usec, const QSize &size)
{
    using Path = playback::PlaybackStatsTracker::PathKind;
    if (timeline && timeline->offlineClipCount() > 0)
        return {tlrender::renderFrameAt(timeline, usec, size), Path::CPU};

    // The synchronous callback runs only on a miss. A shared in-flight
    // result is a hit too, independent of other threads' cache activity.
    Path path = Path::Cache;
    QImage image = gpupipe::GpuSmartRenderCache::instance().renderOrFetchWithFn(
        gpupipe::GpuSmartRenderCache::computeFrameKey(timeline, usec, size), usec,
        [timeline, usec, size, &path]() {
            path = Path::CPU;
            return tlrender::renderFrameAt(timeline, usec, size);
        });
    return {std::move(image), path};
}

// Phase 1e — playback preview divisor for the playback decode path.
// Default 2 (half-res preview) so playback at 1440p / 4K sources hits the
// frame budget on systems where HW transfer + sws_scale is the bottleneck.
// QSettings controls it at runtime; VEDITOR_PLAYBACK_PROXY is used only as
// the first-run seed when no saved preference exists.
// Pause and export stay at full resolution because they bypass these
// decode wrappers — the user only sees aliasing during active playback.
std::atomic<int> g_playbackProxyPref{-1};

inline int normalizePlaybackProxyDivisor(int v)
{
    if (v != 1 && v != 2 && v != 4 && v != 8)
        return 2;
    return v;
}

inline int playbackProxyDivisor()
{
    int v = g_playbackProxyPref.load(std::memory_order_relaxed);
    if (v != -1)
        return v;

    QSettings prefs("VSimpleEditor", "Preferences");
    if (prefs.contains("playbackProxyDivisor")) {
        v = prefs.value("playbackProxyDivisor", 2).toInt();
    } else {
        const QByteArray raw = qgetenv("VEDITOR_PLAYBACK_PROXY");
        bool ok = false;
        const int envDivisor = raw.toInt(&ok);
        v = ok ? envDivisor : 2;
    }

    v = normalizePlaybackProxyDivisor(v);
    int expected = -1;
    if (g_playbackProxyPref.compare_exchange_strong(expected, v, std::memory_order_relaxed))
        return v;
    return expected;
}

bool pixelFormatHasAlpha(AVPixelFormat pixelFormat)
{
    const AVPixFmtDescriptor *descriptor = av_pix_fmt_desc_get(pixelFormat);
    return descriptor && (descriptor->flags & AV_PIX_FMT_FLAG_ALPHA) != 0;
}

using videopreview::clipForPlaybackEntry;

ReversePlaybackKey playbackEntryKey(const PlaybackEntry &entry)
{
    return {
        TrackKey{
            entry.filePath,
            qRound64(entry.clipIn * 1000.0),
            entry.sourceTrack,
            entry.sourceClipIndex
        },
        qRound64(entry.timelineStart * AV_TIME_BASE)
    };
}

bool playbackEntryIsReversed(const Timeline *timeline,
                             const PlaybackEntry &entry,
                             const QHash<ReversePlaybackKey, bool> *states = nullptr)
{
    if (states) {
        const auto state = states->constFind(playbackEntryKey(entry));
        if (state != states->constEnd())
            return state.value();
    }
    const ClipInfo *clip = clipForPlaybackEntry(timeline, entry);
    return clip && clip->reversed;
}

bool playbackEntrySourceRunsBackwardAt(
    const Timeline *timeline,
    const PlaybackEntry &entry,
    int64_t timelineUs,
    const QHash<ReversePlaybackKey, bool> *states = nullptr)
{
    if (!playbackEntryIsReversed(timeline, entry, states))
        return false;
    const ClipInfo *clip = clipForPlaybackEntry(timeline, entry);
    if (!clip || clip->isSequenceReference())
        return true;
    const double timelineSec = static_cast<double>(timelineUs) / AV_TIME_BASE;
    return clip->sourceTimeRunsBackwardAtLocalTime(
        qMax(0.0, timelineSec - entry.timelineStart));
}

int64_t decodableSourcePositionUs(const Timeline *timeline,
                                  const PlaybackEntry &entry,
                                  int64_t timelineUs,
                                  int64_t mappedSourceUs,
                                  int64_t frameDurationUs,
                                  const QHash<ReversePlaybackKey, bool> *states = nullptr)
{
    if (!playbackEntrySourceRunsBackwardAt(
            timeline, entry, timelineUs, states)) {
        return mappedSourceUs;
    }
    double sourceIn = entry.clipIn;
    double sourceOut = entry.clipOut;
    if (const ClipInfo *clip = clipForPlaybackEntry(timeline, entry);
        clip && !clip->isSequenceReference()) {
        sourceIn = clip->inPoint;
        sourceOut = clip->outPoint > 0.0
            ? clip->outPoint : clip->duration;
    }
    const int64_t inUs = qRound64(sourceIn * AV_TIME_BASE);
    const int64_t outUs = qRound64(sourceOut * AV_TIME_BASE);
    // sourceSecondAtLocalTime() intentionally maps timeline boundaries to
    // source boundaries (t=start -> outPoint). A video frame occupies the
    // interval ending at that boundary, so reverse decoding must request the
    // immediately preceding source frame. Without this one-frame conversion,
    // the last frame is displayed twice and the first frame is omitted.
    const int64_t sourceFrameUs = qMax<int64_t>(1, frameDurationUs);
    const int64_t lastFrameUs = qMax(
        inUs, outUs - sourceFrameUs);
    return qBound(inUs, mappedSourceUs - sourceFrameUs, lastFrameUs);
}

bool isNullObjectPath(const QString &path)
{
    return clipgeom::isNullObjectFilePath(path);
}

bool isNullObjectEntry(const PlaybackEntry &entry)
{
    return isNullObjectPath(entry.filePath);
}

bool isAdjustmentEntry(const Timeline *timeline, const PlaybackEntry &entry)
{
    const ClipInfo *clip = clipForPlaybackEntry(timeline, entry);
    return clip && clip->isAdjustment;
}

bool isShapeClipEntry(const Timeline *timeline, const PlaybackEntry &entry)
{
    const ClipInfo *clip = clipForPlaybackEntry(timeline, entry);
    // Keep disabled clip intervals as clock carriers, but never open their
    // decoder: the canonical renderer supplies transparent pixels instead.
    return clip && (!clip->shapes.isEmpty()
        || (!clip->visible && !clipgeom::isNullObjectFilePath(clip->filePath)));
}

const ClipInfo *activeClipOnTrack(const QVector<ClipInfo> &clips,
                                  double targetSec)
{
    if (clips.isEmpty())
        return nullptr;

    double cursor = 0.0;
    for (const ClipInfo &clip : clips) {
        const double clipStart = cursor + qMax(0.0, clip.leadInSec);
        const double clipEnd = clipStart + clip.effectiveDuration();
        if (targetSec >= clipStart && targetSec < clipEnd)
            return &clip;
        cursor = clipEnd;
    }
    return targetSec <= 0.0 ? &clips.first() : nullptr;
}

bool trackHasActiveSequenceReference(const QVector<ClipInfo> &clips,
                                     double targetSec)
{
    const ClipInfo *clip = activeClipOnTrack(clips, targetSec);
    return clip && clip->isSequenceReference();
}

bool timelineHasActiveSequenceReference(const Timeline *timeline, qint64 timelineUsec)
{
    if (!timeline)
        return false;
    const double targetSec = static_cast<double>(timelineUsec) / AV_TIME_BASE;
    for (const TimelineTrack *track : timeline->videoTracks()) {
        if (!track || track->isHidden())
            continue;
        if (trackHasActiveSequenceReference(track->clips(), targetSec))
            return true;
    }
    return false;
}

bool timelineHasActiveShapeClip(const Timeline *timeline, qint64 timelineUsec)
{
    if (!timeline)
        return false;
    // Disabled clips require the canonical compositor, including empty V1 gaps.
    const auto hasDisabled = [](const QVector<ClipInfo> &clips) {
        return std::any_of(clips.cbegin(), clips.cend(), [](const ClipInfo &c) {
            return !c.visible && !clipgeom::isNullObjectFilePath(c.filePath);
        });
    };
    for (const auto *track : timeline->videoTracks())
        if (track && hasDisabled(track->clips())) return true;
    for (const auto &sequence : timeline->sequences())
        for (const auto &clips : sequence.videoTracks)
            if (hasDisabled(clips)) return true;
    const double targetSec = static_cast<double>(timelineUsec) / AV_TIME_BASE;
    for (const TimelineTrack *track : timeline->videoTracks()) {
        if (!track || track->isHidden())
            continue;
        const ClipInfo *clip = activeClipOnTrack(track->clips(), targetSec);
        if (clip && (!clip->shapes.isEmpty() || extgen::isExternalGeneratorFilePath(clip->filePath)))
            return true;
    }
    return false;
}

bool sequenceTreeHasReversedVideoClip(
    const QVector<TimelineSequence> &sequences,
    const QString &sequenceId,
    QSet<QString> &visited,
    int depth = 0)
{
    if (sequenceId.isEmpty() || depth > 8 || visited.contains(sequenceId))
        return false;
    visited.insert(sequenceId);

    const TimelineSequence *sequence = nullptr;
    for (const TimelineSequence &candidate : sequences) {
        if (candidate.id == sequenceId) {
            sequence = &candidate;
            break;
        }
    }
    if (!sequence)
        return false;

    for (const QVector<ClipInfo> &track : sequence->videoTracks) {
        for (const ClipInfo &clip : track) {
            if (clip.reversed)
                return true;
            if (!clip.isSequenceReference())
                continue;
            QString childId = clip.sequenceRefId;
            if (childId.isEmpty()) {
                childId = timeline_nesting::sequenceIdFromClipFilePath(
                    clip.filePath);
            }
            if (sequenceTreeHasReversedVideoClip(
                    sequences, childId, visited, depth + 1)) {
                return true;
            }
        }
    }
    return false;
}

bool timelineHasActiveReversedSequenceReference(
    const Timeline *timeline, qint64 timelineUsec)
{
    if (!timeline)
        return false;
    const double targetSec = static_cast<double>(timelineUsec) / AV_TIME_BASE;
    const QVector<TimelineSequence> sequences = timeline->sequences();
    for (const TimelineTrack *track : timeline->videoTracks()) {
        if (!track || track->isHidden())
            continue;
        const ClipInfo *clip = activeClipOnTrack(track->clips(), targetSec);
        if (!clip || !clip->isSequenceReference())
            continue;
        if (clip->reversed)
            return true;
        QString sequenceId = clip->sequenceRefId;
        if (sequenceId.isEmpty()) {
            sequenceId = timeline_nesting::sequenceIdFromClipFilePath(
                clip->filePath);
        }
        QSet<QString> visited;
        if (sequenceTreeHasReversedVideoClip(
                sequences, sequenceId, visited)) {
            return true;
        }
    }
    return false;
}

// US-2302: how a paused frame at `timelineUs` is shown. SeekOnly = the frames the
// nested-sequence SSOT drew before (a reversed reference, a shape clip or a hidden
// clip): a seek there only moves the decoder. KeepDecoder = any other active sequence
// reference: shown through the SSOT too, while a seek still decodes to the target.
// None = the flattened entry frame.
enum class NestedPreview { None, SeekOnly, KeepDecoder };

NestedPreview nestedSequencePreviewMode(const Timeline *timeline, qint64 timelineUs)
{
    if (timelineHasActiveReversedSequenceReference(timeline, timelineUs)
        || timelineHasActiveShapeClip(timeline, timelineUs))
        return NestedPreview::SeekOnly;
    if (timelineHasActiveSequenceReference(timeline, timelineUs))
        return NestedPreview::KeepDecoder;
    return NestedPreview::None;
}

// The frames the SSOT shows, paused or playing (any sequence reference or shape clip).
bool nestedSequencePreviewActive(const Timeline *timeline, qint64 timelineUs)
{
    return nestedSequencePreviewMode(timeline, timelineUs) != NestedPreview::None;
}

// Match the half-open entry comparisons even when the cut falls between µs ticks.
int64_t firstUsAtOrAfter(double cutSec)
{
    int64_t t = static_cast<int64_t>(std::floor(cutSec * AV_TIME_BASE));
    while (static_cast<double>(t) / AV_TIME_BASE < cutSec)
        ++t;
    return t;
}

// US-2400: the most frames one decoder sync decodes (the GOP of the Wave 23 media).
constexpr int kDecoderSyncMaxFrames = 60;

int previewPrimaryEntryIndexAt(const Timeline *timeline,
                               const QVector<PlaybackEntry> &sequence,
                               int preferredIdx,
                               qint64 timelineUsec)
{
    auto usableMediaEntry = [&](int idx) {
        return idx >= 0 && idx < sequence.size()
            && !isAdjustmentEntry(timeline, sequence.at(idx))
            && (!isNullObjectEntry(sequence.at(idx))
                || isShapeClipEntry(timeline, sequence.at(idx)));
    };
    if (usableMediaEntry(preferredIdx))
        return preferredIdx;

    const double tSec = static_cast<double>(timelineUsec) / AV_TIME_BASE;
    int bestIdx = -1;
    for (int i = 0; i < sequence.size(); ++i) {
        const PlaybackEntry &entry = sequence.at(i);
        if (tSec < entry.timelineStart || tSec >= entry.timelineEnd)
            continue;
        if (!usableMediaEntry(i))
            continue;
        if (bestIdx < 0 || entry.sourceTrack < sequence.at(bestIdx).sourceTrack)
            bestIdx = i;
    }
    return bestIdx >= 0 ? bestIdx : preferredIdx;
}

double entryClipLocalSeconds(const PlaybackEntry &entry, qint64 timelineUsec)
{
    return (static_cast<double>(timelineUsec) - entry.timelineStart * 1'000'000.0)
        / 1'000'000.0;
}

QPointF previewMaskTrackDelta(const ClipInfo &clip, double sourceSec)
{
    const TrackingResult &trk = clip.maskTrackingData;
    if (trk.isEmpty())
        return QPointF();

    const QRect now0 = trk.positionAtTime(sourceSec);
    const QRect base0 = trk.regions.first().rect;
    if (now0.isNull() || base0.isNull())
        return QPointF();

    const QPointF nowC(now0.x() + now0.width() / 2.0,
                       now0.y() + now0.height() / 2.0);
    const QPointF baseC(base0.x() + base0.width() / 2.0,
                        base0.y() + base0.height() / 2.0);
    return nowC - baseC;
}

void translateMask(Mask &mask, const QPointF &delta)
{
    if (delta.isNull())
        return;
    mask.rect.translate(delta);
    for (QPointF &point : mask.points)
        point += delta;
}

void scaleMask(Mask &mask, double sx, double sy)
{
    if (qFuzzyCompare(sx, 1.0) && qFuzzyCompare(sy, 1.0))
        return;
    mask.rect = QRectF(mask.rect.x() * sx,
                       mask.rect.y() * sy,
                       mask.rect.width() * sx,
                       mask.rect.height() * sy);
    for (QPointF &point : mask.points)
        point = QPointF(point.x() * sx, point.y() * sy);
}

QVector<Mask> previewMasksForFrame(const ClipInfo &clip,
                                   double sourceSec,
                                   QSize sourceSize,
                                   QSize frameSize)
{
    QVector<Mask> masks = clip.maskSystem.masks();
    if (masks.isEmpty())
        return masks;

    const QPointF delta = previewMaskTrackDelta(clip, sourceSec);
    for (Mask &mask : masks)
        translateMask(mask, delta);

    if (sourceSize.width() > 0 && sourceSize.height() > 0
        && frameSize.width() > 0 && frameSize.height() > 0
        && sourceSize != frameSize) {
        const double sx = static_cast<double>(frameSize.width())
            / static_cast<double>(sourceSize.width());
        const double sy = static_cast<double>(frameSize.height())
            / static_cast<double>(sourceSize.height());
        if (std::isfinite(sx) && std::isfinite(sy) && sx > 0.0 && sy > 0.0) {
            for (Mask &mask : masks)
                scaleMask(mask, sx, sy);
        }
    }

    return masks;
}

QImage applyPreviewClipMask(const QImage &frame,
                            const Timeline *timeline,
                            const PlaybackEntry &entry,
                            double sourceSec,
                            QSize sourceSize)
{
    if (frame.isNull())
        return frame;
    const ClipInfo *clip = clipForPlaybackEntry(timeline, entry);
    if (!clip || !clip->hasMask())
        return frame;

    const QVector<Mask> masks =
        previewMasksForFrame(*clip, sourceSec, sourceSize, frame.size());
    if (masks.isEmpty())
        return frame;
    return clipmask::applyRasterAlphaMask(frame, masks);
}

QImage applyVfxFootageControls(const QImage &frame,
                               const PlaybackEntry &entry)
{
    if (!entry.isVfxFootage || frame.isNull())
        return frame;
    const QImage tightened = vfxfootage::VfxFootageLibrary::applyBlackLevel(
        frame, entry.vfxBlackLevel);
    return vfxfootage::VfxFootageLibrary::applyIntensity(
        tightened, entry.vfxIntensity);
}

struct ActivePreviewAdjustmentClip {
    int trackIndex = 0;
    const ClipInfo *clip = nullptr;
    double localSec = 0.0;
};

bool appendPreviewAdjustmentClip(const Timeline *timeline,
                                 const PlaybackEntry &entry,
                                 qint64 timelineUsec,
                                 QVector<ActivePreviewAdjustmentClip> *out)
{
    if (!out)
        return false;
    const ClipInfo *clip = clipForPlaybackEntry(timeline, entry);
    if (!clip || !clip->isAdjustment)
        return false;
    out->append(ActivePreviewAdjustmentClip{
        entry.sourceTrack, clip, entryClipLocalSeconds(entry, timelineUsec)});
    return true;
}

QImage applyPreviewAdjustmentClipStack(
    const QImage &lowerComposite,
    const ActivePreviewAdjustmentClip &adjustment)
{
    if (lowerComposite.isNull() || !adjustment.clip)
        return lowerComposite;
    if (adjustment.clip->effects.isEmpty())
        return lowerComposite;

    const QVector<VideoEffect> effects =
        clipanim::effectiveEffectsAt(*adjustment.clip, adjustment.localSec);
    if (effects.isEmpty())
        return lowerComposite;

    // Adjustment layers have no clip-local source frame. Echo's single-frame
    // implementation is intentionally a no-op; the remaining effects retain
    // their original order on the already-composited lower tracks.
    const QImage adjusted = VideoEffectProcessor::applyEffectStack(
        lowerComposite, ColorCorrection(), effects);
    if (adjusted.isNull() || adjusted.size() != lowerComposite.size())
        return adjusted;

    QImage out = adjusted.convertToFormat(QImage::Format_ARGB32);
    const QImage alphaSource =
        lowerComposite.convertToFormat(QImage::Format_ARGB32);
    for (int y = 0; y < out.height(); ++y) {
        QRgb *dst = reinterpret_cast<QRgb *>(out.scanLine(y));
        const QRgb *src =
            reinterpret_cast<const QRgb *>(alphaSource.constScanLine(y));
        for (int x = 0; x < out.width(); ++x)
            dst[x] = qRgba(qRed(dst[x]), qGreen(dst[x]), qBlue(dst[x]), qAlpha(src[x]));
    }
    return out.convertToFormat(QImage::Format_RGBA8888);
}

QImage applyPreviewAdjustmentClipsAtTrack(
    const QImage &input,
    const QVector<ActivePreviewAdjustmentClip> &adjustments,
    int trackIndex)
{
    QImage out = input;
    for (const ActivePreviewAdjustmentClip &adjustment : adjustments) {
        if (adjustment.trackIndex != trackIndex)
            continue;
        out = applyPreviewAdjustmentClipStack(
            out.convertToFormat(QImage::Format_RGBA8888),
            adjustment);
    }
    return out;
}

bool hasPreviewAdjustmentAtTrack(
    const QVector<ActivePreviewAdjustmentClip> &adjustments,
    int trackIndex)
{
    for (const ActivePreviewAdjustmentClip &adjustment : adjustments) {
        if (adjustment.trackIndex == trackIndex)
            return true;
    }
    return false;
}

bool hasDecodedTrackMatte(const QVector<VideoPlayer::DecodedLayer> &layers)
{
    return std::any_of(
        layers.cbegin(), layers.cend(),
        [](const VideoPlayer::DecodedLayer &layer) {
            return layer.matteType != TrackMatteType::None;
        });
}

bool hasDecodedSpecialBlend(const QVector<VideoPlayer::DecodedLayer> &layers)
{
    return std::any_of(
        layers.cbegin(), layers.cend(),
        [](const VideoPlayer::DecodedLayer &layer) {
            return layer.blendMode != BlendMode::Normal;
        });
}

clipgeom::ClipTransform transformForLayer(const VideoPlayer::DecodedLayer &layer);
QVector<clipgeom::ClipTransform> effectiveLayerTransforms(
    const QVector<VideoPlayer::DecodedLayer> &layers,
    QSize canvas);

void composePreviewFrameWithAdjustmentClips(
    QImage &canvas,
    const QVector<VideoPlayer::DecodedLayer> &layers,
    const QVector<ActivePreviewAdjustmentClip> &adjustments)
{
    if (canvas.isNull())
        return;
    if (adjustments.isEmpty())
        return;

    Q_ASSERT(canvas.format() == QImage::Format_ARGB32_Premultiplied);
    if (canvas.format() != QImage::Format_ARGB32_Premultiplied)
        return;

    canvas.fill(Qt::transparent);
    const QSize cs(canvas.width(), canvas.height());
    const QVector<clipgeom::ClipTransform> effectiveTransforms =
        veditor::parentingEnabledFromEnv()
            ? effectiveLayerTransforms(layers, cs)
            : QVector<clipgeom::ClipTransform>{};

    auto paintTrack = [&](int trackIndex, bool specialBlendPass) {
        const bool kSmooth = false;
        for (int i = 0; i < layers.size(); ++i) {
            const VideoPlayer::DecodedLayer &L = layers.at(i);
            if (L.sourceTrack != trackIndex)
                continue;
            if (L.isNullObject || L.rgb.isNull() || L.opacity <= 0.001)
                continue;
            if ((L.blendMode != BlendMode::Normal) != specialBlendPass)
                continue;
            const clipgeom::ClipTransform t = effectiveTransforms.isEmpty()
                ? transformForLayer(L)
                : effectiveTransforms.value(i, transformForLayer(L));
            QImage placed = clipgeom::renderLayer(L.rgb, t, cs, kSmooth);
            if (!L.layerStyle.isIdentity())
                placed = layerstyle::apply(placed, L.layerStyle);
            if (specialBlendPass) {
                canvas = LayerCompositor::blendImages(
                    canvas, placed, L.blendMode,
                    qBound(0.0, L.opacity, 1.0))
                    .convertToFormat(QImage::Format_ARGB32_Premultiplied);
            } else {
                QPainter p(&canvas);
                p.setCompositionMode(QPainter::CompositionMode_SourceOver);
                p.setOpacity(qBound(0.0, L.opacity, 1.0));
                p.drawImage(0, 0, placed);
            }
        }
    };

    auto applyAdjustmentTrack = [&](int trackIndex) {
        if (!hasPreviewAdjustmentAtTrack(adjustments, trackIndex))
            return;
        QImage adjusted = applyPreviewAdjustmentClipsAtTrack(
            canvas.convertToFormat(QImage::Format_RGBA8888),
            adjustments,
            trackIndex);
        canvas = adjusted.convertToFormat(QImage::Format_ARGB32_Premultiplied);
    };

    int maxTrack = 0;
    for (const VideoPlayer::DecodedLayer &layer : layers)
        maxTrack = qMax(maxTrack, layer.sourceTrack);
    for (const ActivePreviewAdjustmentClip &adjustment : adjustments)
        maxTrack = qMax(maxTrack, adjustment.trackIndex);

    for (int track = maxTrack; track >= 1; --track) {
        paintTrack(track, false);
        applyAdjustmentTrack(track);
    }

    if (hasPreviewAdjustmentAtTrack(adjustments, 0))
        applyAdjustmentTrack(0);
    else
        paintTrack(0, false);

    // Screen/Add footage must be evaluated after the V1 base, otherwise an
    // opaque V1 layer would hide the light-producing overlay. Keep this pass
    // in the same order as TimelineFrameRenderer's adjustment path.
    for (int track = 1; track <= maxTrack; ++track)
        paintTrack(track, true);
}

QImage applyPreviewAdjustmentClipsAfterMatte(
    const QImage &input,
    const QVector<ActivePreviewAdjustmentClip> &adjustments)
{
    QImage out = input;
    int maxTrack = 0;
    for (const ActivePreviewAdjustmentClip &adjustment : adjustments)
        maxTrack = qMax(maxTrack, adjustment.trackIndex);
    for (int track = 1; track <= maxTrack; ++track)
        out = applyPreviewAdjustmentClipsAtTrack(out, adjustments, track);
    return out;
}

clipgeom::ClipTransform transformForLayer(const VideoPlayer::DecodedLayer &layer)
{
    return clipgeom::ClipTransform{layer.videoScale, layer.videoDx,
                                   layer.videoDy, layer.rotation2DDegrees};
}

QString clipIdForLayer(const VideoPlayer::DecodedLayer &layer)
{
    if (layer.sourceTrack < 0 || layer.sourceClipIndex < 0)
        return QString();
    return trackMatteClipKey(layer.sourceTrack, layer.sourceClipIndex);
}

// US-1005 PARENT-SSOT: a parent candidate is adopted only when the renderer's
// gate tlrender::parentLayerAt(timeline, timelineUsec, parent) hits and is
// decodable (disabled parent, the borrowed incoming clip of an overlap, etc.
// are rejected exactly as in renderFrameAt). The gate is evaluated once per
// parent candidate, and only for layers that carry a parentClipId.
void resolveDecodedLayerParentSources(QVector<VideoPlayer::DecodedLayer> &layers,
                                      const Timeline *timeline, qint64 timelineUsec)
{
    QVector<int> order;
    order.reserve(layers.size());
    for (int i = 0; i < layers.size(); ++i)
        order.append(i);
    std::stable_sort(order.begin(), order.end(),
                     [&](int a, int b) {
                         return layers.at(a).sourceTrack < layers.at(b).sourceTrack;
                     });

    QHash<QString, int> canonicalByClipId;
    QVector<int> canonicalByActual(layers.size(), -1);
    QVector<int> actualByCanonical(layers.size(), -1);
    for (int ci = 0; ci < order.size(); ++ci) {
        const int actual = order.at(ci);
        canonicalByActual[actual] = ci;
        actualByCanonical[ci] = actual;
        const QString clipId = clipIdForLayer(layers[actual]);
        if (!clipId.isEmpty())
            canonicalByClipId.insert(clipId, ci);
        layers[actual].parentSourceIndex = -1;
        layers[actual].parentHit = false;
        layers[actual].parentHitDecodable = false;
        layers[actual].parentLocalSeconds = 0.0;
        layers[actual].parentSourceSeconds = 0.0;
    }

    QHash<int, std::optional<tlrender::ParentLayerHit>> hitByParentActual;
    for (int actual = 0; actual < layers.size(); ++actual) {
        if (layers[actual].parentClipId.isEmpty())
            continue;
        const int parentCanonical =
            canonicalByClipId.value(layers[actual].parentClipId, -1);
        const int childCanonical = canonicalByActual.value(actual, -1);
        if (parentCanonical <= 0 || parentCanonical == childCanonical)
            continue;
        const int parentActual = actualByCanonical.value(parentCanonical, -1);
        if (parentActual < 0 || parentActual == actual)
            continue;
        auto cached = hitByParentActual.constFind(parentActual);
        if (cached == hitByParentActual.cend()) {
            const VideoPlayer::DecodedLayer &parent = layers.at(parentActual);
            cached = hitByParentActual.insert(
                parentActual,
                timeline ? tlrender::parentLayerAt(timeline, timelineUsec,
                                                   parent.sourceTrack,
                                                   parent.sourceClipIndex)
                         : std::nullopt);
        }
        const std::optional<tlrender::ParentLayerHit> &hit = cached.value();
        if (!hit)
            continue;
        layers[actual].parentHit = true;
        layers[actual].parentHitDecodable = hit->decodable;
        layers[actual].parentLocalSeconds = hit->clipLocalSeconds;
        layers[actual].parentSourceSeconds = hit->sourceSeconds;
        if (hit->decodable)
            layers[actual].parentSourceIndex = parentActual;
    }
}

QVector<clipgeom::ClipTransform> effectiveLayerTransforms(
    const QVector<VideoPlayer::DecodedLayer> &layers,
    QSize canvas)
{
    QVector<clipgeom::ClipTransform> effective;
    effective.reserve(layers.size());
    for (const auto &layer : layers)
        effective.append(transformForLayer(layer));

    QVector<int> state(layers.size(), 0);
    QVector<char> valid(layers.size(), 1);

    std::function<bool(int, int)> resolve = [&](int idx, int depth) -> bool {
        if (idx < 0 || idx >= layers.size())
            return false;
        if (state[idx] == 1) {
            valid[idx] = 0;
            effective[idx] = transformForLayer(layers[idx]);
            state[idx] = 2;
            return false;
        }
        if (state[idx] == 2)
            return valid[idx] != 0;
        if (depth > 8) {
            effective[idx] = transformForLayer(layers[idx]);
            return true;
        }

        state[idx] = 1;
        const int parentIdx = layers[idx].parentSourceIndex;
        if (parentIdx < 0 || parentIdx >= layers.size()
            || parentIdx == idx || layers[parentIdx].sourceTrack <= 0) {
            effective[idx] = transformForLayer(layers[idx]);
            valid[idx] = 1;
            state[idx] = 2;
            return true;
        }
        if (!resolve(parentIdx, depth + 1)) {
            effective[idx] = transformForLayer(layers[idx]);
            valid[idx] = 0;
            state[idx] = 2;
            return false;
        }

        effective[idx] = clipgeom::composeParented(
            transformForLayer(layers[idx]), effective[parentIdx], canvas);
        valid[idx] = 1;
        state[idx] = 2;
        return true;
    };

    for (int i = 0; i < layers.size(); ++i)
        resolve(i, 0);
    return effective;
}

bool sameEffectValue(const VideoEffect &a, const VideoEffect &b)
{
    return a.type == b.type
        && a.enabled == b.enabled
        && a.param1 == b.param1
        && a.param2 == b.param2
        && a.param3 == b.param3
        && a.keyColor == b.keyColor;
}

QVector<int> resolvePreviewEffectSourceIndices(const QVector<VideoEffect> &source,
                                               const QVector<VideoEffect> &preview)
{
    QVector<int> indices;
    indices.reserve(preview.size());
    QVector<bool> used(source.size(), false);

    for (const VideoEffect &effect : preview) {
        int found = -1;
        for (int i = 0; i < source.size(); ++i) {
            if (!used[i] && sameEffectValue(source[i], effect)) {
                found = i;
                break;
            }
        }
        if (found < 0) {
            for (int i = 0; i < source.size(); ++i) {
                if (!used[i] && source[i].type == effect.type) {
                    found = i;
                    break;
                }
            }
        }
        indices.append(found);
        if (found >= 0)
            used[found] = true;
    }

    return indices;
}

KeyframeTrack remapKeyframeTrack(const KeyframeTrack &sourceTrack,
                                 const QString &propertyName)
{
    KeyframeTrack remapped = sourceTrack;
    remapped.setPropertyName(propertyName);
    return remapped;
}

StringKeyframeTrack remapStringKeyframeTrack(
    const StringKeyframeTrack &sourceTrack,
    const QString &propertyName)
{
    StringKeyframeTrack remapped(propertyName, sourceTrack.defaultValue());
    for (const StringKeyframePoint &kf : sourceTrack.keyframes())
        remapped.addKeyframe(kf.time, kf.value);
    return remapped;
}

ClipInfo remappedPreviewClip(const ClipInfo &sourceClip,
                             const QVector<VideoEffect> &previewEffects)
{
    ClipInfo previewClip = sourceClip;
    previewClip.effects.clear();

    // Preserve grade/motion/etc. tracks, but remove effect-indexed tracks;
    // those must follow the dialog stack after add/remove/reorder operations.
    QVector<QString> numericEffectTracks;
    for (const KeyframeTrack &track : previewClip.keyframes.tracks()) {
        if (track.propertyName().startsWith(QStringLiteral("effect.")))
            numericEffectTracks.append(track.propertyName());
    }
    for (const QString &trackName : numericEffectTracks)
        previewClip.keyframes.removeTrack(trackName);

    QVector<QString> stringEffectTracks;
    for (const StringKeyframeTrack &track : previewClip.keyframes.stringTracks()) {
        if (track.propertyName().startsWith(QStringLiteral("effect.")))
            stringEffectTracks.append(track.propertyName());
    }
    for (const QString &trackName : stringEffectTracks)
        previewClip.keyframes.removeStringTrack(trackName);

    const QVector<int> sourceIndices = resolvePreviewEffectSourceIndices(
        sourceClip.effects, previewEffects);
    for (int previewIndex = 0;
         previewIndex < previewEffects.size()
         && previewIndex < sourceIndices.size();
         ++previewIndex) {
        const int sourceIndex = sourceIndices[previewIndex];
        VideoEffect effect = previewEffects[previewIndex];
        if (sourceIndex < 0 || sourceIndex >= sourceClip.effects.size()) {
            effect.startSec = -1.0;
            effect.endSec = -1.0;
            previewClip.effects.append(effect);
            continue;
        }

        effect.startSec = sourceClip.effects[sourceIndex].startSec;
        effect.endSec = sourceClip.effects[sourceIndex].endSec;
        previewClip.effects.append(effect);

        const QString sourcePrefix =
            QStringLiteral("effect.%1.").arg(sourceIndex);
        const QString previewPrefix =
            QStringLiteral("effect.%1.").arg(previewIndex);
        for (const KeyframeTrack &sourceTrack : sourceClip.keyframes.tracks()) {
            if (!sourceTrack.propertyName().startsWith(sourcePrefix))
                continue;
            const QString targetName = previewPrefix
                + sourceTrack.propertyName().mid(sourcePrefix.size());
            previewClip.keyframes.addTrack(
                remapKeyframeTrack(sourceTrack, targetName));
            const LoopMode loopMode = sourceClip.keyframes.loopOutMode(
                sourceTrack.propertyName());
            if (loopMode != LoopMode::None)
                previewClip.keyframes.setLoopOutMode(targetName, loopMode);
        }
        for (const StringKeyframeTrack &sourceTrack
             : sourceClip.keyframes.stringTracks()) {
            if (!sourceTrack.propertyName().startsWith(sourcePrefix))
                continue;
            const QString targetName = previewPrefix
                + sourceTrack.propertyName().mid(sourcePrefix.size());
            previewClip.keyframes.addStringTrack(
                remapStringKeyframeTrack(sourceTrack, targetName));
        }
    }

    return previewClip;
}

QVector<VideoEffect> effectivePreviewEffectsAt(
    const QVector<VideoEffect> &staticEffects,
    const Timeline *timeline,
    const QVector<PlaybackEntry> &sequence,
    qint64 timelineUsec,
    int preferredEntryIndex = -1)
{
    if (staticEffects.isEmpty() || !timeline)
        return staticEffects;

    const PlaybackEntry *entry =
        preferredEntryIndex >= 0 && preferredEntryIndex < sequence.size()
        ? &sequence.at(preferredEntryIndex) : nullptr;
    if (!entry) {
        const int selectedClip = timeline->selectedVideoClipIndex();
        if (selectedClip < 0)
            return staticEffects;

        for (const PlaybackEntry &candidate : sequence) {
            if (candidate.sourceTrack == 0
                && candidate.sourceClipIndex == selectedClip) {
                entry = &candidate;
                break;
            }
        }
    }
    if (!entry)
        return staticEffects;

    const ClipInfo *clip = clipForPlaybackEntry(timeline, *entry);
    if (!clip)
        return staticEffects;

    const double clipLocalSec =
        (static_cast<double>(timelineUsec) - entry->timelineStart * 1'000'000.0)
        / 1'000'000.0;
    const ClipInfo previewClip = remappedPreviewClip(*clip, staticEffects);
    return clipanim::effectiveEffectsAt(previewClip, clipLocalSec);
}

void applyLayerMotionOpacity(const Timeline *timeline,
                             const PlaybackEntry &entry,
                             qint64 timelineUsec,
                             double staticOpacity,
                             VideoPlayer::DecodedLayer *layer)
{
    if (!layer)
        return;

    layer->opacity = staticOpacity;
    layer->videoScale = entry.videoScale;
    layer->videoDx = entry.videoDx;
    layer->videoDy = entry.videoDy;
    layer->rotation2DDegrees = entry.rotation2DDegrees;
    layer->isVfxFootage = entry.isVfxFootage;
    layer->blendMode = entry.blendMode;
    layer->vfxIntensity = entry.vfxIntensity;
    layer->vfxBlackLevel = entry.vfxBlackLevel;

    const ClipInfo *clip = clipForPlaybackEntry(timeline, entry);
    if (!clip || !clipanim::hasAnyDynamicTransform(*clip))
        return;

    const double clipLocalSec =
        (static_cast<double>(timelineUsec) - entry.timelineStart * 1'000'000.0)
        / 1'000'000.0;
    clipanim::EvalEnv env = tlrender::dynamicEvalEnv(timeline);
    // US-1505: an expression's audioLevel() reads the Timeline's audio-level snapshot.
    if (timeline && !clip->expressions.isEmpty())
        env.audioLevelAtTime = timeline->expressionAudioLevelSampler(*clip, entry.timelineStart);
    const clipgeom::ClipTransform transform =
        clipanim::effectiveTransformAt(*clip, clipLocalSec, env);
    layer->opacity =
        clipanim::effectiveOpacityAt(*clip, clipLocalSec, staticOpacity, env);
    layer->videoScale = transform.videoScale;
    layer->videoDx = transform.videoDx;
    layer->videoDy = transform.videoDy;
    layer->rotation2DDegrees = transform.rotationDeg;
}

void populateLayerMetadata(const Timeline *timeline,
                           const PlaybackEntry &entry, int seqIdx,
                           VideoPlayer::DecodedLayer *layer)
{
    if (!layer)
        return;
    layer->sourceTrack = entry.sourceTrack;
    layer->sourceClipIndex = entry.sourceClipIndex;
    layer->sequenceIdx = seqIdx;
    layer->layerStyle = entry.layerStyle;
    if (layer->layerStyle.isIdentity()) {
        if (const ClipInfo *clip = clipForPlaybackEntry(timeline, entry))
            layer->layerStyle = clip->layerStyle;
    }
    layer->fitContain = entry.fitContain;
    layer->fitCover = entry.fitCover;
    layer->matteType = static_cast<TrackMatteType>(entry.matteTypeOrdinal);
    layer->matteSourceClipId = entry.matteSourceClipId;
    layer->parentClipId = entry.parentClipId;
    layer->isNullObject = isNullObjectEntry(entry);
}

// Phase 1e Win #9 — canvas proxy divisor for the multi-track compose path.
// playbackProxyDivisor() shrinks the *source* layer images via sws_scale dst
// dims; that already cuts decode bandwidth, but the compositor canvas
// (m_canvasBase) was still allocated at full m_canvasWidth/m_canvasHeight.
// The result: every multi-track tick paid for an 8 MB ARGB32 fill, a 4x
// pixel-write upscale during QPainter::drawImage (540p layer -> 1080p
// canvas), and a 4x larger texture upload. By matching the canvas size to
// the decoded layer resolution we collapse the upscale to a 1:1 blit and
// quarter the fill / upload bandwidth — GLPreview's fragment shader still
// stretches the smaller texture to the widget viewport with bilinear
// sampling, so the visible output is the same as PLAYBACK_PROXY=2 already
// produces for the V1-only fast path.
//
// Default: divisor follows playbackProxyDivisor() so the canvas always
// matches the decoded layer res (PLAYBACK_PROXY=1 keeps the canvas
// full-res, preserving legacy behaviour for users who opt out of decode
// proxy). VEDITOR_CANVAS_PROXY_DISABLE=1 forces full-res canvas
// regardless, in case the proxy interaction surfaces a regression.
//
// Caller-side guard (handlePlaybackTick): when m_textOverlays is non-empty
// we revert to full-res because composeFrameWithOverlays paints text at
// pixel coordinates over m_canvasBase — shrinking the canvas would reposition
// the text after GL upscale. Multi-track + text overlays therefore stays
// on the legacy full-res path; no regression for that minority case.
inline int canvasProxyDivisor()
{
    static const bool kDisabled = []() {
        return qEnvironmentVariableIntValue("VEDITOR_CANVAS_PROXY_DISABLE") != 0;
    }();
    if (kDisabled)
        return 1;
    return qMax(1, playbackProxyDivisor());
}

bool extractD3D11FrameRef(const AVFrame *frame, playback::Nv12Input &input)
{
    if (!frame || frame->format != AV_PIX_FMT_D3D11 || !frame->data[0] || !frame->buf[0]
        || !frame->hw_frames_ctx || !frame->hw_frames_ctx->data
        || frame->crop_left || frame->crop_right || frame->crop_top || frame->crop_bottom
        || (frame->sample_aspect_ratio.num && frame->sample_aspect_ratio.num != frame->sample_aspect_ratio.den)
        || av_frame_get_side_data(frame, AV_FRAME_DATA_DISPLAYMATRIX)
        || av_frame_get_side_data(frame, AV_FRAME_DATA_MASTERING_DISPLAY_METADATA)
        || av_frame_get_side_data(frame, AV_FRAME_DATA_CONTENT_LIGHT_LEVEL)
#ifdef AV_FRAME_FLAG_INTERLACED
        || (frame->flags & AV_FRAME_FLAG_INTERLACED)
#else
        || frame->interlaced_frame
#endif
        || !playback::resolveNv12Color(*frame, input.color)) return false;
    input.texture = frame->data[0];
    input.slice = reinterpret_cast<std::intptr_t>(frame->data[1]);
    input.width = frame->width;
    input.height = frame->height;
    input.frames = frame->hw_frames_ctx->data;
    return true;
}

// US-WIRE-3: transparent overlay for rubber-band region selection on the
// preview widget. The overlay is a child of VideoPlayer, positioned over
// GLPreview, and paints a translucent drag rect with 2px white outline.
class RegionPickerOverlay : public QWidget
{
public:
    using Callback = std::function<void(QRect)>;

    explicit RegionPickerOverlay(QWidget *parent)
        : QWidget(parent)
    {
        setMouseTracking(true);
        setFocusPolicy(Qt::StrongFocus);
        setCursor(Qt::CrossCursor);
        hide();
    }

    void setCallback(Callback cb) { m_callback = std::move(cb); }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        p.fillRect(rect(), QColor(0, 0, 0, 30));
        if (m_dragging && m_currentRect.width() > 0 && m_currentRect.height() > 0) {
            QColor fill(255, 255, 255, 38);
            p.fillRect(m_currentRect, fill);
            p.setPen(QPen(Qt::white, 2));
            p.drawRect(m_currentRect);
        }
    }

    void mousePressEvent(QMouseEvent *e) override
    {
        if (e->button() == Qt::LeftButton) {
            m_dragging = true;
            m_origin = e->pos();
            m_currentRect = QRect();
            update();
        }
    }

    void mouseMoveEvent(QMouseEvent *e) override
    {
        if (m_dragging) {
            m_currentRect = QRect(m_origin, e->pos()).normalized();
            update();
        }
    }

    void mouseReleaseEvent(QMouseEvent *e) override
    {
        if (e->button() == Qt::LeftButton && m_dragging) {
            m_dragging = false;
            m_currentRect = QRect(m_origin, e->pos()).normalized();
            update();
            if (m_currentRect.width() >= 4 && m_currentRect.height() >= 4 && m_callback) {
                m_callback(m_currentRect);
            }
        }
    }

    void keyPressEvent(QKeyEvent *e) override
    {
        if (e->key() == Qt::Key_Escape) {
            if (m_callback) m_callback(QRect());
        }
    }

private:
    Callback m_callback;
    bool m_dragging = false;
    QPoint m_origin;
    QRect m_currentRect;
};

class WbEyedropperOverlay : public QWidget
{
public:
    using Callback = std::function<void(QPoint)>;

    explicit WbEyedropperOverlay(QWidget *parent)
        : QWidget(parent)
    {
        setMouseTracking(true);
        setFocusPolicy(Qt::StrongFocus);
        setCursor(Qt::CrossCursor);
        setAttribute(Qt::WA_NoSystemBackground, true);
        setAttribute(Qt::WA_TranslucentBackground, true);
        hide();
    }

    void setCallback(Callback cb) { m_callback = std::move(cb); }

protected:
    void mousePressEvent(QMouseEvent *e) override
    {
        if (e->button() == Qt::LeftButton && m_callback) {
            m_callback(e->pos());
            e->accept();
            return;
        }
        QWidget::mousePressEvent(e);
    }

    void keyPressEvent(QKeyEvent *e) override
    {
        if (e->key() == Qt::Key_Escape && m_callback) {
            m_callback(QPoint(-1, -1));
            e->accept();
            return;
        }
        QWidget::keyPressEvent(e);
    }

private:
    Callback m_callback;
};


// VEDITOR_TICK_TRACE=1 turns on per-tick wall-time accumulators that print a
// 30-tick rollup line to qInfo. Default off — read once per process so the
// hot path stays at one branch on a cached bool.
inline bool tickTraceEnabled()
{
    static const bool enabled = qEnvironmentVariableIntValue("VEDITOR_TICK_TRACE") != 0;
    return enabled;
}

// Phase 1e Win #10 — VEDITOR_STALL_TRACE=1 logs wall-time around the
// known multi-second stall candidates (cold openTrackDecoder probing
// avformat_find_stream_info, V2 prefetch waitForFinished, blockingMap
// overlay decode, clip transition advanceToEntry, AudioMixer's
// av_read_frame inside refillRingForEntry). Default off; emits
// qWarning only when a section exceeds its per-section threshold so
// the log stays short enough to attach to a bug report. The intent
// is to identify whether stalls are caused by cold decoder open
// (avformat_find_stream_info on a 4h H.264 source), prefetch
// synchronization (Win #6 worker waiting on FFmpeg HW transfer),
// blockingMap overlay decode contention, clip transition
// resetDecoder, or audio refill blocking I/O.
inline bool stallTraceEnabled()
{
    static const bool enabled = qEnvironmentVariableIntValue("VEDITOR_STALL_TRACE") != 0;
    return enabled;
}

inline constexpr qint64 kStallThresholdOpenMs = 100;
inline constexpr qint64 kStallThresholdWaitMs = 200;
inline constexpr qint64 kStallThresholdTickMs = 200;

inline qint64 nsToMs(qint64 ns) { return ns / 1000000LL; }

QString formatTimestamp(int64_t positionUs, bool showHours)
{
    const int totalSeconds = static_cast<int>(qMax<int64_t>(0, positionUs / AV_TIME_BASE));
    const int hours = totalSeconds / 3600;
    const int minutes = (totalSeconds % 3600) / 60;
    const int seconds = totalSeconds % 60;

    if (showHours) {
        return QString("%1:%2:%3")
            .arg(hours, 2, 10, QChar('0'))
            .arg(minutes, 2, 10, QChar('0'))
            .arg(seconds, 2, 10, QChar('0'));
    }

    return QString("%1:%2")
        .arg(minutes, 2, 10, QChar('0'))
        .arg(seconds, 2, 10, QChar('0'));
}

}

int VideoPlayer::exchangeProxyForTest(int value)
{
    return g_playbackProxyPref.exchange(value, std::memory_order_relaxed);
}

void setPlaybackProxyDivisorPreference(int div)
{
    div = normalizePlaybackProxyDivisor(div);
    g_playbackProxyPref.store(div, std::memory_order_relaxed);
    QSettings("VSimpleEditor", "Preferences").setValue("playbackProxyDivisor", div);
}

namespace {
// QScopedValueRollback for a player member. A callback can destroy the player
// while the value is overridden.
class PlayerFlagRollback {
public:
    PlayerFlagRollback(VideoPlayer *owner, bool &flag, bool value)
        : player(owner), target(flag), previous(std::exchange(flag, value)) {}
    ~PlayerFlagRollback() { if (player) target = previous; }
    Q_DISABLE_COPY(PlayerFlagRollback)
private:
    QPointer<VideoPlayer> player;
    bool &target;
    const bool previous;
};
}

VideoPlayer::V1Lease::V1Lease(VideoPlayer* owner)
    : player(owner), previous(owner->m_v1Exclusive)
{
    owner->m_v1Exclusive = true;
}

VideoPlayer::V1Lease::~V1Lease()
{
    if (!player) return;
    player->m_v1Exclusive = previous;
    if (!previous && !player->m_playbackTickInProgress && player->m_v1DeferredRedraw) {
        player->m_v1DeferredRedraw = false;
        player->refreshDisplayedFrame();
    }
}

VideoPlayer::V1TestEvent VideoPlayer::v1Event(V1TestPoint point) const
{
    V1TestEvent event{point, std::this_thread::get_id(), m_v1Epoch.value_or(0), m_v1Key};
    event.codec = m_codecCtx;
    event.formatBinding = m_v1Binding.get();
    return event;
}

void VideoPlayer::observeV1(V1TestEvent event) const
{
    // The observer can destroy the player, and with it the stored callback.
    const auto observe = m_v1Options.observe;
    if (observe) observe(event);
}

int64_t VideoPlayer::v1Now() const
{
    return m_v1Options.nowNs ? m_v1Options.nowNs() : playback::PlaybackDeadlineScheduler::nowNs();
}

playback::AudibleClockSnapshot VideoPlayer::v1Clock(int64_t now) const
{
    return m_v1Options.audibleClockAt ? m_v1Options.audibleClockAt(now)
                                      : m_mixer->audibleClockSnapshot(now);
}

// AVIO copies the interrupt callback when opening the URL. Keep the binding
// with the format (including on promotion), changing only the exclusive token.
void VideoPlayer::InterruptBinding::install(AVFormatContext *&format)
{
    if (!format) format = avformat_alloc_context();
    if (!format) return;
    previous = format->interrupt_callback;
    format->interrupt_callback = {[](void *opaque) -> int {
        auto &binding = *static_cast<InterruptBinding*>(opaque);
        if (binding.active && binding.active->discardRequested()) return 1;
        const auto prior = binding.previous;
        return prior.callback ? prior.callback(prior.opaque) : 0;
    }, this};
}

// An interrupted read can leave AVERROR_EXIT latched across a seek.
// Preserve genuine I/O errors so they still reach the decoder.
static void clearInterruptedAvio(AVFormatContext *format)
{
    if (format && format->pb && format->pb->error == AVERROR_EXIT) {
        format->pb->error = 0;
        format->pb->eof_reached = 0;
    }
}

// The receiver lives on the GUI thread. Its lifetime ends only after the
// command barrier. Posted calls own neither a player nor a frame.
struct VideoPlayer::SeekRelay : QObject {
    // GUI-owned, one-shot preview. The original SW frame stays in the
    // ordered prefix. Only its refcounted software planes cross to the task.
    struct SeedPreview {
        std::shared_ptr<AVFrame> source;
        int divisor = 0;
        QFuture<QImage> image;

        void prepare() {
            if (!source || divisor) return;
            divisor = playbackProxyDivisor();
            image = QtConcurrent::run([frame = source, proxy = divisor] {
                playback::PlaybackSwsBuffer buffer;
                SwsContext *ctx = nullptr;
                const QSize size(qMax(2, frame->width / proxy), qMax(2, frame->height / proxy));
                auto rgb = buffer.scaleFrameToQImagePadded(ctx, frame.get(), size, AV_PIX_FMT_RGB24, true);
                sws_freeContext(ctx);
                return rgb;
            });
        }
    } preview;

    // A queued update can be coalesced with the next submission. Render
    // only an outstanding observed draw, before its texture is replaced.
    // QOpenGLWidget paints its FBO here, leaving window composition to Qt.
    static void drawPending(GLPreview *widget) {
        if (!widget || !widget->m_onVideoDraw || !widget->isVisible()
            || widget->m_videoDrawGeneration != widget->m_displayGeneration) return;
        QPaintEvent paint(widget->rect());
        widget->paintEvent(&paint);
    }

    std::function<void()> wake;
    void post() {
        QCoreApplication::postEvent(this, new QEvent(QEvent::User), Qt::HighEventPriority);
    }
    void customEvent(QEvent *event) override {
        if (event->type() != QEvent::User) return QObject::customEvent(event);
        auto callback = wake; // Delivery may destroy the player and its relay.
        callback();
    }
};

struct VideoPlayer::SeekJob {
    using Point = SeekPoint;
    using Op = SeekOp;
    using Stage = playback::V1ErrorStage;
    using Kind = playback::V1DecodeKind;
    struct Result {
        playback::V1Frame image;
        V1Timing timing{};
        SeekEvent event{Point::Selected};
        SeekPerfSample perf;
        std::shared_ptr<void> ref;
        bool fatal = false, proven = true;
    };
    SeekTarget target;
    V1TestOptions options;
    SeekRelay *relay = nullptr;
    playback::V1FfmpegCursor *pump = nullptr;
    playback::V1CancelToken token;
    playback::PlaybackDeadlineScheduler cadence;
    AVRational base{}, rate{};
    int64_t start = 0, duration = 0, step = 0, dispatchNs = 0, receivedNs = 0;
    SeekPerfSample perf;
    SeekEvent id{Point::Acquire}, call{Point::BeforeCall};
    InterruptBinding *binding = nullptr;
    bool cpu = false, warm = false, downgraded = false;
    bool local = false, localFailed = false, skipWarm = false, exhaustPool = false;
    bool forwardRequest = false, advancing = false, proven = true, retired = false;
    std::size_t consume = 0, calls = 0;
    V1Timing watermark{0, AV_NOPTS_VALUE, 0};
    int64_t origin = AV_NOPTS_VALUE, nextSync = AV_NOPTS_VALUE, budgetStart = 0, tolerance = 0;
    Reason abandoned = Reason::None;
    int warmTransfers = 0;
    int64_t warmNs = -1;
    std::atomic_bool done{false}, waiting{false}, moved{false}, acquired{false};
    std::atomic_size_t seedCount{0};
    std::atomic_uint64_t revision{0};
    std::mutex mutex;
    std::unique_ptr<Result> stages[2];
    std::condition_variable published;
    bool stage2Released = false; // protected by mutex
    bool snapshotPending = false; // GUI only
    bool reissued = false; // GUI only
    playback::V1Handoff seed;
    std::shared_ptr<AVFrame> firstNv12;
    playback::V1Frame boundary;
    std::shared_ptr<std::atomic_int> guiRefs = std::make_shared<std::atomic_int>(0);
    std::shared_ptr<std::atomic_int> workerRefs = std::make_shared<std::atomic_int>(0);

    static int64_t now() {
        return std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
    }
    std::optional<int> fault(SeekFault f) const {
        return options.asyncSeekFault ? options.asyncSeekFault(f) : std::nullopt;
    }
    void trace(SeekEvent e) const {
        if (!options.observeAsyncSeek) return;
        if (e.timeNs < 0) e.timeNs = now();
        options.observeAsyncSeek(e);
    }
    void mark(Point point) const {
        auto e = id;
        e.point = point;
        trace(e);
    }
    // Record both boundaries while owning the mailbox, but invoke observers
    // only after unlocking. In particular a GUI observer can take a snapshot.
    template<class F> void mailbox(F action) {
        SeekEvent e{Point::QueueLock};
        {
            std::lock_guard lock(mutex);
            if (options.observeAsyncSeek) e.timeNs = now();
            action();
            if (options.observeAsyncSeek) {
                e.durationNs = now() - e.timeNs;
                e.cursor = {target.decoder, revision.load()};
            }
        }
        if (!options.observeAsyncSeek) return;
        e.requestId = perf.requestId;
        e.generation = perf.generation;
        e.lockHeld = true;
        trace(e);
        e.lockHeld = false;
        e.code = 1;
        e.timeNs += e.durationNs;
        trace(e);
    }
    bool cancelled() const { return token.discardRequested() || token.preserveRequested(); }
    void cancel(playback::V1QuiesceMode mode = playback::V1QuiesceMode::Discard) {
        {
            std::lock_guard lock(mutex);
            token.revoke(mode);
        }
        published.notify_all();
    }
    void releaseWarmPrefix() {
        if (options.manualSeekDelivery) return;
        {
            std::lock_guard lock(mutex);
            stage2Released = true;
        }
        published.notify_one();
    }
    static Op operation(V1TestPoint point) {
        switch (point) {
        case V1TestPoint::BeforeRead: return Op::Read;
        case V1TestPoint::BeforeSend: return Op::Send;
        case V1TestPoint::BeforeReceive: return Op::Receive;
        case V1TestPoint::BeforeTransfer: return Op::Transfer;
        case V1TestPoint::BeforeCopyProps: return Op::CopyProps;
        case V1TestPoint::BeforeSeek: return Op::Seek;
        case V1TestPoint::BeforeFlush: return Op::Flush;
        default: return Op::Retry;
        }
    }
    int64_t budgetNow() const { return options.forwardNowNs ? options.forwardNowNs() : now(); }
    bool withinBudget() {
        if (budgetNow() - budgetStart > 20'000'000) abandoned = Reason::TimeBudget;
        return abandoned == Reason::None;
    }
    bool enter(Op op, bool drain = false) {
        if (cancelled()) return false;
        if (advancing) {
            if (calls >= 128) abandoned = Reason::CallBudget;
            if (!withinBudget()) return false;
            moved = true;
        }
        call = id;
        call.warm = warm;
        call.operation = op;
        call.drain = drain;
        call.point = Point::BeforeCall;
        trace(call);
        if (cancelled()) return false;
        if (advancing) {
            if (!withinBudget()) return false;
            ++calls;
        }
        call.point = Point::EnterCall;
        trace(call);
        // A forward invocation is committed once EnterCall fires. The pump
        // observes a concurrent revoke on exit and drops the result.
        return advancing || !cancelled();
    }
    void leave(int code) {
        if (advancing) withinBudget();
        if (call.operation == Op::Receive && !code) receivedNs = now();
        call.point = Point::ExitCall;
        call.code = code;
        trace(call);
    }
    void instrument(playback::V1FfmpegCursor &c) {
        if (options.observeAsyncSeek) {
            c.transferLease = [this](const AVFrame *frame) {
                auto e = id;
                e.hardware = true;
                e.warm = warm;
                e.identity = identity(frame);
                return retain(e, false);
            };
        }
        if (options.observeAsyncSeek || advancing) {
            // decodeV1Frame already checks the token around each call.
            c.entering = [this](auto p, bool drain) { return enter(operation(p), drain); };
            c.exited = [this](auto, int code) { leave(code); };
        }
        c.transferFrame = [this](AVFrame *dst, const AVFrame *src, int flags) {
            if (warm) ++warmTransfers;
            else ++perf.transfers;
            const auto transfer = [&] {
                if (!advancing && cancelled()) return AVERROR_EXIT;
                return options.transferFrame ? options.transferFrame(dst, src, flags)
                                             : av_hwframe_transfer_data(dst, src, flags);
            };
            if (!src->hw_frames_ctx || !options.observeAsyncSeek) return transfer();
            return playback::D3D11Nv12Blitter::withContext(src->hw_frames_ctx->data,
                lockObserver(), transfer);
        };
    }
    playback::D3D11Nv12Blitter::LockObserver lockObserver() const {
        if (!options.observeAsyncSeek) return {};
        return [observe = options.observeAsyncSeek, e = id](int level, int code) mutable {
            e.point = level == 0 ? Point::FfmpegLock : level == 1 ? Point::DeviceLock : Point::WglLock;
            e.code = code;
            e.lockHeld = code == 0;
            observe(e);
        };
    }
    static std::uintptr_t identity(const AVFrame *f) {
        if (!f) return 0;
        const auto texture = reinterpret_cast<std::uintptr_t>(f->data[0]);
        return playback::v1HardwareFrame(f) ? texture ^ reinterpret_cast<std::uintptr_t>(f->data[1]) : texture;
    }
    std::shared_ptr<void> retain(SeekEvent event, bool gui) {
        if (!event.hardware || !options.observeAsyncSeek) return {};
        event.point = Point::FrameRetain;
        event.guiHeld = gui;
        auto count = gui ? guiRefs : workerRefs;
        ++*count;
        trace(event);
        return std::shared_ptr<void>(nullptr, [count, event, observe = options.observeAsyncSeek](void*) mutable {
            --*count;
            event.point = Point::FrameRelease;
            if (observe) observe(event);
        });
    }
    bool publish(std::unique_ptr<Result> r, int stage, bool continuation = false) {
        if (cancelled()) return false;
        auto e = r->event;
        e.stage = stage;
        e.hardware = playback::v1HardwareFrame(r->image.frame.get());
        e.identity = identity(r->image.frame.get());
        e.sentinel = r->image.sentinel;
        e.ptsUs = r->timing.timestamp == AV_NOPTS_VALUE ? AV_NOPTS_VALUE : r->timing.sourceUs;
        e.point = Point::Selected;
        if (!continuation && r->image.frame) trace(e);
        if (cancelled()) return false;
        r->event = e;
        r->ref = retain(e, true);
        const auto enqueue = now();
        if (stage == 1) perf.keyEnqueueNs = enqueue;
        else if (!continuation) perf.finalEnqueueNs = enqueue;
        r->perf = perf;
        mailbox([&] {
            if (!cancelled()) stages[stage-1].swap(r);
        });
        if (cancelled()) return false;
        if (options.manualSeekDelivery) published.notify_all();
        e.point = Point::Enqueue;
        e.timeNs = enqueue;
        e.durationNs = receivedNs ? e.timeNs - receivedNs : 0;
        if (cancelled()) return false;
        trace(e);
        if (!options.manualSeekDelivery) relay->post();
        return !cancelled();
    }
    void fail(Stage stage, int code, bool fatal) {
        auto r = std::make_unique<Result>();
        r->event = id;
        r->event.errorStage = stage;
        r->event.code = code;
        r->timing.timestamp = AV_NOPTS_VALUE;
        r->fatal = fatal;
        switch (stage) {
        case Stage::Seek: perf.failureOperation = QStringLiteral("seek"); break;
        case Stage::Flush: perf.failureOperation = QStringLiteral("flush"); break;
        case Stage::Read: perf.failureOperation = QStringLiteral("read"); break;
        case Stage::Send: perf.failureOperation = QStringLiteral("send"); break;
        case Stage::Receive: perf.failureOperation = code ? QStringLiteral("receive") : QStringLiteral("empty walk"); break;
        case Stage::Transfer: perf.failureOperation = QStringLiteral("transfer"); break;
        default: perf.failureOperation = QStringLiteral("decode"); break;
        }
        publish(std::move(r), 2);
    }
    bool reposition(int64_t anchor, bool tail) {
        auto &c = *pump;
        id.positionUs = anchor;
        c.identity.cursor = id.cursor;
        auto event = c.identity;
        event.thread = std::this_thread::get_id();
        event.tailSeek = tail;
        event.point = V1TestPoint::BeforeSeek;
        if (c.observe) c.observe(event);
        // Duration denotes the exclusive end. A backward seek exactly
        // there can resolve to an empty GOP in indexed demuxers.
        auto relative = av_rescale_q(anchor, AV_TIME_BASE_Q, base);
        if (anchor == duration && relative > 0) --relative;
        const auto timestamp = relative + start;
        if (!enter(Op::Seek)) return false;
        moved = true;
        ++perf.seekCalls;
        const auto t = now();
        clearInterruptedAvio(c.format);
        int rc = options.seekFrame ? options.seekFrame(c.format, c.stream, timestamp, AVSEEK_FLAG_BACKWARD)
                                  : av_seek_frame(c.format, c.stream, timestamp, AVSEEK_FLAG_BACKWARD);
        perf.seekNs = std::max<qint64>(0, perf.seekNs) + now() - t;
        leave(rc);
        if (cancelled()) return false;
        if (rc < 0) {
            event.point = V1TestPoint::SeekFailed;
            event.resultCode = rc;
            if (c.observe) c.observe(event);
            fail(Stage::Seek, rc, true);
            return false;
        }
        event.point = V1TestPoint::BeforeFlush;
        if (c.observe) c.observe(event);
        if (!enter(Op::Flush)) return false;
        if (options.flushBuffers) rc = options.flushBuffers(c.codec);
        else { avcodec_flush_buffers(c.codec); rc = 0; }
        rc = fault(SeekFault::Flush).value_or(rc);
        leave(rc);
        if (cancelled()) return false;
        if (rc < 0) {
            fail(Stage::Flush, rc, true);
            return false;
        }
        c.resetAfterFlush();
        mark(Point::ResetCursor);
        return !cancelled();
    }
    V1Timing timing(AVFrame *frame, V1Timing prev) const {
        double delta;
        return frameTiming(frame, prev, delta, base, start, duration, step, cadence);
    }
    void tag(playback::V1Frame &image, V1Timing time) const {
        if (options.nearFrameSentinel) image.sentinel = options.nearFrameSentinel(image.frame.get());
        else if (!image.frame->opaque_ref && time.timestamp != AV_NOPTS_VALUE)
            image.sentinel = av_rescale_q(time.sourceUs, AV_TIME_BASE_Q, av_inv_q(rate));
    }
    void warmPrefix(V1Timing prev) {
        watermark = prev;
        warm = true;
        pump->download = true;
        if (skipWarm || !target.precise || !fault(SeekFault::WarmAdmission).value_or(1)) return;
        const auto limit = std::min<std::size_t>(3, options.capacity);
        // Let Stage 2 use the D3D11 context before successor downloads.
        // A stalled GUI must not block the decoder indefinitely.
        if (limit && !options.manualSeekDelivery) {
            std::unique_lock lock(mutex);
            published.wait_for(lock, std::chrono::milliseconds(18), [&] {
                return stage2Released || cancelled();
            });
        }
        const auto begin = now();
        bool ready = false;
        while (!cancelled() && seed.size() < limit && !seed.hasTerminal()) {
            if (waiting && ready) break;
            mark(Point::WarmReserve);
            if (cancelled()) break;
            auto decoded = playback::decodeV1Frame(*pump, token);
            if (token.discardRequested()) break;
            if (decoded.kind == Kind::Retry) continue;
            if (decoded.kind == Kind::Cancelled) break;
            auto item = playback::v1Result(std::move(decoded), 0);
            auto e = id;
            e.warm = true;
            e.code = item.error.code;
            e.errorStage = item.error.stage;
            if (item.frame.frame) {
                prev = timing(item.frame.frame.get(), prev);
                tag(item.frame, prev);
                if (prev.timestamp == AV_NOPTS_VALUE || prev.sourceUs <= watermark.sourceUs
                    || keyFrame(item.frame.frame.get())) origin = AV_NOPTS_VALUE;
                watermark = prev;
                if (prev.sourceUs >= target.out) {
                    boundary = std::move(item.frame);
                    break;
                }
                e.ptsUs = prev.sourceUs;
                e.sentinel = item.frame.sentinel;
                e.hardware = playback::v1HardwareFrame(item.frame.frame.get());
                const auto *sw = item.frame.frame.get();
                if (!ready && !cpu && !e.hardware && !sw->hw_frames_ctx
                    && sw->format == AV_PIX_FMT_NV12 && sw->buf[0])
                    firstNv12.reset(av_frame_clone(sw), playback::V1FrameFree{});
                e.point = Point::SeedPush;
            } else e.point = Point::SeedTerminal;
            seed.append(id.cursor, std::move(item));
            seedCount = seed.size();
            if (e.point == Point::SeedPush || seed.hasTerminal()) trace(e);
            if (e.point == Point::SeedPush) {
                ready = true;
                id.sentinel = e.sentinel + 1;
            }
        }
        // Keep one compressed input ready for reordered software streams.
        // Leave receive enabled: a delayed output must precede the next send.
        if (!cancelled() && !waiting && seed.size() == limit && !seed.hasTerminal()
            && pump->codec->has_b_frames && !pump->codec->hw_device_ctx && !pump->pendingPacket
            && !pump->demuxEof && !pump->fatal && enter(Op::Read)) {
            const int rc = pump->readNextPacket();
            leave(rc);
            if (rc < 0 && rc != AVERROR(EAGAIN) && rc != AVERROR_EOF && !cancelled())
                pump->fatal = playback::V1DecodeError{rc, Stage::Read, false};
        }
        warmNs = now() - begin;
    }
    static bool keyFrame(const AVFrame *f) {
#ifdef AV_FRAME_FLAG_KEY
        return f->flags & AV_FRAME_FLAG_KEY;
#else
        return f->key_frame;
#endif
    }
    // The borrowed pump retains packet, receive and reorder state. No output
    // escapes this scope on failure, including a surface awaiting download.
    Reason advance() {
        if (pump->identity.cursor.decoderInstance != id.cursor.decoderInstance ||
            pump->identity.cursor.cursorRevision + 1 != id.cursor.cursorRevision ||
            pump->stream != target.stream) return Reason::NoProof;
        pump->identity.cursor = id.cursor;
        pump->download = cpu;
        auto prev = watermark;
        id.ptsUs = prev.sourceUs;
        id.nearRoute = Route::Forward;
        mark(Point::ForwardAttempt);
        calls = options.forwardCallPreincrement;
        budgetStart = budgetNow();
        auto outputs = options.forwardOutputPreincrement;
        while (!cancelled()) {
            if (outputs >= 8) return Reason::OutputBudget;
            auto decoded = playback::decodeV1Frame(*pump, token);
            if (cancelled()) return Reason::None;
            if (decoded.kind != Kind::Frame && abandoned != Reason::None) return abandoned;
            if (decoded.kind == Kind::Retry) continue;
            if (decoded.kind == Kind::EndOfStream || decoded.error.code == AVERROR_EOF) return Reason::Eof;
            if (decoded.kind != Kind::Frame) {
                if (decoded.error.code == AVERROR(ENOMEM) && pump->codec->hw_device_ctx)
                    return Reason::Pool;
                return decoded.error.recoverable || decoded.error.code == AVERROR_INVALIDDATA
                    ? Reason::Recoverable : Reason::Fatal;
            }
            ++outputs;
            ++perf.frames;
            auto *f = decoded.frame.frame.get();
            const auto time = timing(f, prev);
            tag(decoded.frame, time);
            id.sentinel = decoded.frame.sentinel;
            id.ptsUs = time.timestamp == AV_NOPTS_VALUE ? AV_NOPTS_VALUE : time.sourceUs;
            auto output = id;
            output.hardware = playback::v1HardwareFrame(f);
            output.identity = identity(f);
            auto held = retain(output, false);
            mark(Point::Consume);
            mark(Point::DecodedOutput);
            mark(Point::ForwardOutput);
            if (abandoned != Reason::None) return abandoned;
            if (output.hardware && (exhaustPool || fault(SeekFault::PoolCapacity).value_or(5) < 5))
                return Reason::Pool;
            if (time.timestamp == AV_NOPTS_VALUE) return Reason::MissingPts;
            if (time.sourceUs <= prev.sourceUs) return Reason::NonIncreasingPts;
            if (keyFrame(f) || time.timestamp >= nextSync) return Reason::NewGop;
            prev = time;
            if (time.sourceUs < target.source) continue;
            if (time.sourceUs >= target.out || time.sourceUs - target.source > tolerance)
                return Reason::Overshoot;
            auto result = std::make_unique<Result>();
            result->event = id;
            result->image = std::move(decoded.frame);
            result->timing = time;
            held.reset();
            advancing = false;
            perf.decodeNs = now() - dispatchNs;
            if (publish(std::move(result), 2)) warmPrefix(time);
            return Reason::None;
        }
        return Reason::None;
    }
    void walk() {
        if (advancing) {
            const auto reason = advance();
            if (cancelled() || reason == Reason::None) return;
            advancing = false;
            perf.decodeNs = now() - dispatchNs;
            if (reason == Reason::Pool) {
                mark(Point::PoolExhausted);
                mark(Point::PoolRetry);
                cpu = true;
            }
            id.nearReason = reason;
            mark(Point::ForwardFallback);
            id.nearRoute = Route::None;
            id.nearReason = Reason::None;
            id.ptsUs = AV_NOPTS_VALUE;
            id.sentinel = 0;
            std::lock_guard lock(mutex);
            if (cancelled()) return;
            revision = ++id.cursor.cursorRevision;
        }
        // Keep the previous output intact until receive succeeds (EOF can
        // select it). Recycle only empty AVFrame shells, never pool surfaces.
        decltype(playback::V1Frame::frame) spare;
        const bool recycle = !cpu && !pump->allocFrame;
        const auto restoreAllocator = qScopeGuard([&] {
            if (recycle) pump->allocFrame = {};
        });
        if (recycle) {
            pump->allocFrame = [&spare] {
                return spare ? spare.release() : av_frame_alloc();
            };
        }
        int64_t anchor = target.source;
        bool poolRetry = false;
        for (;;) {
            if (cancelled() || !reposition(anchor, perf.eofRetry)) return;
            origin = AV_NOPTS_VALUE;
            proven = !perf.eofRetry;
            V1Timing prev{anchor, AV_NOPTS_VALUE, 0};
            auto last = std::make_unique<Result>();
            last->event = id;
            // Unlike a published result, this lease never leaves the walk.
            std::optional<SeekEvent> lastRef;
            const auto releaseLast = [&] {
                if (!lastRef) return;
                --*workerRefs;
                auto event = *lastRef;
                lastRef.reset();
                event.point = Point::FrameRelease;
                options.observeAsyncSeek(event);
            };
            const auto releaseOnExit = qScopeGuard([&] { releaseLast(); });
            const auto begin = now();
            bool retry = false;
            pump->download = cpu;
            for (;;) {
                if (cancelled()) return;
                // A fixed pool can lose its reserve after Stage 1. Stop
                // retaining surfaces before requesting another output.
                if (!cpu && last->image.frame && fault(SeekFault::PoolCapacity).value_or(5) < 5) {
                    mark(Point::PoolExhausted);
                    cpu = pump->download = downgraded = true;
                    releaseLast();
                    pump->deferredTransfer = std::move(last->image);
                    auto saved = playback::decodeV1Frame(*pump, token);
                    if (cancelled()) return;
                    if (saved.kind != Kind::Frame) {
                        fail(Stage::Transfer, saved.error.code, false);
                        return;
                    }
                    last->image = std::move(saved.frame);
                }
                if (cancelled()) return;
                auto decoded = playback::decodeV1Frame(*pump, token);
                if (cancelled() || decoded.kind == Kind::Cancelled) return;
                if (decoded.kind == Kind::Retry) continue;
                if (decoded.kind == Kind::Error) {
                    const auto err = decoded.error;
                    if (err.recoverable) { proven = false; continue; }
                    const bool pool = (err.stage == Stage::Receive || err.stage == Stage::Send)
                        && pump->codec->hw_device_ctx && err.code == AVERROR(ENOMEM);
                    if (pool && !poolRetry) {
                        if (!downgraded) mark(Point::PoolExhausted);
                        mark(Point::PoolRetry);
                        poolRetry = cpu = retry = true;
                        break;
                    }
                    fail(err.stage, err.code, !pool);
                    return;
                }
                if (decoded.kind == Kind::EndOfStream) { proven = false; break; }
                ++perf.frames;
                const bool first = !last->image.frame;
                releaseLast();
                if (recycle && !cpu && !first) {
                    spare = std::move(last->image.frame);
                    av_frame_unref(spare.get());
                }
                last->image = std::move(decoded.frame);
                auto *f = last->image.frame.get();
                const auto prior = prev;
                prev = last->timing = timing(f, prev);
                if (prev.timestamp == AV_NOPTS_VALUE || (!first && prev.sourceUs <= prior.sourceUs))
                    proven = false;
                if (first && keyFrame(f)) origin = prev.timestamp;
                else if (keyFrame(f) || !proven) origin = AV_NOPTS_VALUE;
                tag(last->image, prev);
                if (options.observeAsyncSeek && playback::v1HardwareFrame(f)) {
                    auto &e = lastRef.emplace(id);
                    e.identity = identity(f);
                    e.hardware = true;
                    e.point = Point::FrameRetain;
                    ++*workerRefs;
                    trace(e);
                }
                id.sentinel = last->image.sentinel;
                if (options.observeAsyncSeek) {
                    mark(Point::Consume);
                    mark(Point::DecodedOutput);
                }
                ++id.sentinel;
                if (cancelled()) return;
                if (!target.precise || (prev.timestamp != AV_NOPTS_VALUE && prev.sourceUs >= anchor)) break;
                const bool key = keyFrame(f);
                if (first && key && prev.timestamp != AV_NOPTS_VALUE && !poolRetry && !perf.eofRetry) {
                    auto head = std::make_unique<Result>();
                    head->event = id;
                    head->timing = prev;
                    head->image.frame.reset(av_frame_clone(f));
                    if (head->image.frame) {
                        head->image.sentinel = last->image.sentinel;
                        if (!publish(std::move(head), 1)) return;
                    }
                }
            }
            perf.decodeNs = std::max<qint64>(0, perf.decodeNs) + now() - begin;
            if (!retry && last->image.frame) {
                releaseLast();
                last->proven = proven;
                if (publish(std::move(last), 2)) warmPrefix(prev);
                return;
            }
            if (!retry) {
                const auto tail = std::max<int64_t>(0, duration - step);
                if (!duration || anchor < tail || perf.eofRetry) {
                    fail(Stage::Receive, 0, false);
                    return;
                }
                perf.eofRetry = cpu = true;
                anchor = tail;
            }
            if (!enter(Op::Retry)) return;
            leave(0);
            if (cancelled()) return;
            std::lock_guard lock(mutex);
            if (cancelled()) return;
            revision = ++id.cursor.cursorRevision;
        }
    }
    void run() {
        if (cancelled()) return;
        acquired = true;
        perf.dispatchNs = dispatchNs = now();
        mark(Point::Acquire);
        auto dispatch = id;
        dispatch.point = Point::Dispatch;
        dispatch.timeNs = dispatchNs;
        trace(dispatch);
        auto &c = *pump;
        if (binding) binding->active = &token;
        c.identity.thread = std::this_thread::get_id();
        instrument(c);
        try { walk(); }
        catch (...) { fail(Stage::CallbackException, AVERROR_EXTERNAL, true); }
        if (binding) binding->active = nullptr;
        c.transferLease = {};
        c.entering = {};
        c.exited = {};
        c.transferFrame = options.transferFrame;
        c.download = true;
        mark(Point::BeforeAcknowledge);
        if (token.discardRequested()) {
            seed = {};
            boundary = {};
            seedCount = 0;
            mark(Point::Cancelled);
        }
        done = true;
        if (options.manualSeekDelivery) published.notify_all();
        auto ack = id;
        ack.point = Point::Acknowledge;
        ack.cursorDirty = token.discardRequested() && (moved || retired);
        ack.durationNs = warmNs;
        trace(ack);
        relay->post();
    }
    void fallback(std::shared_ptr<Result> r) {
        if (token.discardRequested()) return;
        try {
            warm = false;
            playback::V1FfmpegCursor c;
            c.format = pump->format;
            c.codec = pump->codec;
            c.packet = pump->packet;
            c.stream = target.stream;
            c.observe = options.observe;
            c.identity = pump->identity;
            c.copyFrameProps = options.copyFrameProps;
            c.allocFrame = options.allocFrame;
            c.deferredTransfer = std::move(r->image);
            instrument(c);
            // The fallback occupies the original final slot during transfer.
            c.transferLease = {};
            auto sw = playback::decodeV1Frame(c, token);
            r->ref.reset();
            if (cancelled()) return;
            if (sw.kind != Kind::Frame) fail(Stage::Transfer, sw.error.code, false);
            else {
                r->image = std::move(sw.frame);
                publish(std::make_unique<Result>(std::move(*r)), 2, true);
            }
        } catch (...) {
            fail(Stage::CallbackException, AVERROR_EXTERNAL, true);
        }
    }
};

VideoPlayer::V1TestSnapshot VideoPlayer::v1SnapshotForTest() const
{
    // Acknowledgement releases the previous cursor before the worker can
    // acquire its replacement. For manual delivery, take the first snapshot
    // after that handoff at a mailbox boundary. Never wait on a still-held
    // predecessor, or indefinitely on a paused decoder/observer.
    if (const auto job = m_job; job && job->snapshotPending) {
        const auto previous = m_retiringSeek.lock();
        if (!previous || previous->done) {
            job->snapshotPending = false;
            std::unique_lock lock(job->mutex);
            job->published.wait_for(lock, std::chrono::milliseconds(50), [&] {
                return job->stages[0] || job->stages[1] || job->done || job->cancelled();
            });
        }
    }
    const auto counts = m_v1Worker->counts();
    const bool busy = asyncSeekBusy();
    const bool idle = !m_v1Epoch && !busy;
    V1TestSnapshot s{m_v1Worker->state(), m_v1Epoch, m_v1Key, counts.queued, counts.reserved,
            m_v1Prefix.size(), counts.terminal || m_v1Prefix.hasTerminal(), m_v1Eof,
            m_playing, m_pendingSeekMs >= 0, m_seekInProgress, !m_v1Invalid && m_codecCtx,
            idle && m_v1Pump.pendingPacket, idle && m_v1Pump.demuxEof,
            idle && m_v1Pump.drainAccepted, bool(m_lookahead), bool(m_v1Ticket), m_v1Regular,
            m_v1Ticket, m_deadline.token(), m_deadline.deadlineNs(), m_deadline.lastSyncAdjustNs(),
            m_currentPositionUs, m_timelinePositionUs, std::max<int64_t>(0, m_unreachedSyncUs),
            m_activeEntry, m_skippedThisTick, m_v1Width, m_v1Height};
    s.asyncSeekBusy = busy;
    s.asyncCursorDirty = m_asyncDirty;
    s.asyncSeekGeneration = m_asyncGen;
    s.playStartPending = hasPendingPlayStart();
    s.displaySerial = m_serial;
    s.pendingAsyncRequests = m_target ? 1 : 0;
    s.guiHwRefs = m_displayRef.use_count() ? 1 : 0;
    if (m_job) {
        s.cursor.cursorRevision = m_job->revision;
        s.pendingAsyncRequests = !m_job->acquired;
        s.asyncSeekState = !m_job->acquired ? AsyncSeekTestState::Retiring
            : m_asyncCommitted ? AsyncSeekTestState::Warming
            : m_delivering ? AsyncSeekTestState::Delivering : AsyncSeekTestState::Seeking;
        s.workerHwRefs = m_job->workerRefs->load();
        s.guiHwRefs = m_job->guiRefs->load() + (m_displayEvent.generation != m_asyncGen && m_displayRef.use_count());
        if (m_asyncCommitted && m_job->done) s.handedBack = m_job->seedCount;
        std::lock_guard lock(m_job->mutex);
        for (auto &r : m_job->stages) if (r) ++s.stagePayloads;
        if (m_inDelivery && m_inDelivery->frame) ++s.stagePayloads;
    } else if (busy) s.asyncSeekState = m_target ? AsyncSeekTestState::Pending : AsyncSeekTestState::Retiring;
    return s;
}

bool VideoPlayer::waitForV1ReadyForTest(playback::V1Epoch epoch, std::size_t n,
                                        bool terminal, std::chrono::milliseconds watchdog)
{
    return m_v1Worker->waitReady(epoch, n, terminal, watchdog);
}

void VideoPlayer::driveV1TickForTest(V1TestTick kind, std::uint64_t ticket)
{
    if (asyncSeekBusy()) return;
    if (kind == V1TestTick::PendingSeekWindow) {
        if (m_pendingSeekMs >= 0 && !m_seekInProgress) handlePlaybackTick();
    } else if (kind == V1TestTick::Regular) {
        playbackTimeout(0);
    } else if (ticket) {
        playbackTimeout(ticket);
    }
}

void VideoPlayer::playbackTimeout(std::uint64_t ticket)
{
    if (asyncSeekBusy() || (m_asyncEnabled && (m_pendingSeekMs >= 0 || m_seekInProgress
        || m_v1Invalid || m_v1Exclusive))) return;
    if (ticket) {
        if (ticket != m_v1Ticket || !(m_v1Key == m_v1RetryKey)
            || m_deadline.token() != m_v1Deadline || !m_playing || m_playbackSpeed <= 0
            || m_pendingSeekMs >= 0 || m_seekInProgress || m_v1Invalid || m_v1Exclusive)
            return;
        m_v1Ticket = 0;
        auto event = v1Event(V1TestPoint::RetryFired);
        event.timerToken = ticket;
        QPointer<VideoPlayer> alive(this);
        observeV1(event);
        if (!alive) return;
    } else {
        if (!m_v1Regular || !m_deadline.consume(m_timerToken)) return;
        m_v1Regular = false;
    }
    handlePlaybackTick();
}

void VideoPlayer::invalidateV1Retry()
{
    m_v1Acquire = {};
    if (!m_v1Ticket) return;
    m_playbackTimer->stop();
    auto event = v1Event(V1TestPoint::RetryInvalidated);
    event.timerToken = m_v1Ticket;
    m_v1Ticket = 0;
    observeV1(event);
}

void VideoPlayer::armV1Retry()
{
    if (asyncSeekBusy() || (m_asyncEnabled && m_v1Exclusive)) return;
    if (m_v1Ticket || m_v1Regular || !m_playing || m_playbackSpeed <= 0
        || m_pendingSeekMs >= 0 || m_seekInProgress || m_v1Invalid || !m_codecCtx)
        return;
    m_v1RetryKey = m_v1Key;
    m_v1Deadline = m_deadline.token();
    m_v1Ticket = ++m_v1Generation;
    auto event = v1Event(V1TestPoint::RetryArmed);
    event.timerToken = m_v1Ticket;
    event.delayMs = m_v1Options.uiRetryMs;
    if (!m_v1Options.manualTimers) m_playbackTimer->start(event.delayMs);
    observeV1(event);
}

void VideoPlayer::bindV1Format(AVCodecContext* codec, AVPixelFormat fmt, FormatBinding& binding)
{
    if (!m_v1Enabled || !codec) return;
    if (!binding && m_v1Options.formatForBinding)
        fmt = m_v1Options.formatForBinding(codec).value_or(fmt);
    if (!binding && fmt == AV_PIX_FMT_NONE) return;
    if (!binding) binding = std::make_unique<AVPixelFormat>(fmt);
    codec->opaque = binding.get();
    codec->get_format = [](AVCodecContext* ctx, const AVPixelFormat* formats) {
        const auto preferred = *static_cast<const AVPixelFormat*>(ctx->opaque);
        for (auto p = formats; *p != AV_PIX_FMT_NONE; ++p)
            if (*p == preferred) return preferred;
        return ctx->codec_id == AV_CODEC_ID_AV1 ? AV_PIX_FMT_NONE : formats[0];
    };
    auto event = v1Event(V1TestPoint::FormatRebound);
    event.codec = codec;
    event.formatBinding = binding.get();
    observeV1(event);
}

void VideoPlayer::closeV1Codec(AVCodecContext*& codec, FormatBinding& binding)
{
    // Take ownership first. An observer can destroy the player, which closes
    // whatever its members still hold.
    auto *closing = std::exchange(codec, nullptr);
    const auto released = std::move(binding);
    auto event = v1Event(V1TestPoint::CodecClosed);
    event.codec = closing;
    event.formatBinding = released.get();
    QPointer<VideoPlayer> alive(this);
    if (closing) seekTrace(SeekPoint::CodecClose);
    avcodec_free_context(&closing);
    if (alive) observeV1(event);
}

void VideoPlayer::snapshotV1Stream()
{
    const auto* stream = m_formatCtx->streams[m_videoStreamIndex];
    m_v1TimeBase = stream->time_base;
    m_v1StreamSar = stream->sample_aspect_ratio;
    m_v1Start = stream->start_time;
    if (m_scriptTiming) {
        m_v1TimeBase = m_scriptTiming->first;
        m_v1Start = m_scriptTiming->second;
    }
    m_v1Rate = stream->avg_frame_rate;
    if (m_v1Rate.num <= 0 || m_v1Rate.den <= 0) m_v1Rate = stream->r_frame_rate;
    if (m_v1Rate.num <= 0 || m_v1Rate.den <= 0) m_v1Rate = {30, 1};
    m_v1Width = m_codecCtx->width;
    m_v1Height = m_codecCtx->height;
}

void VideoPlayer::resetV1Cursor(bool newDecoder)
{
    m_asyncDirty = m_cacheDirty = m_recoveringCache;
    m_watermark.timestamp = m_gopOrigin = AV_NOPTS_VALUE;
    if (newDecoder) {
        QPointer<VideoPlayer> alive(this);
        invalidateHistory();
        // A reentrant load can also have failed and left no decoder.
        if (!alive || !m_formatCtx || !m_codecCtx) return;
    }
    if (newDecoder) {
        m_asyncDeviceFailed = false;
        m_hwReserve = m_codecCtx->hw_device_ctx ? m_codecCtx->extra_hw_frames : 0;
    }
    if (newDecoder) {
        m_v1Key = {++m_v1Instance, 0};
        m_interopRejectedForDecoder = false; // Includes pool promotion without resetDecoder().
    }
    if (newDecoder || !m_v1Enabled) ++m_v1Key.cursorRevision;
    m_v1Invalid = m_v1Reported = m_v1Eof = false;
    m_v1Read = playback::V1PollKind::Inactive;
    snapshotV1Stream();
    auto& c = m_v1Pump;
    c = {};
    c.format = m_formatCtx;
    c.codec = m_codecCtx;
    c.packet = m_packet;
    c.resetAfterFlush();
    c.stream = m_videoStreamIndex;
    c.identity = v1Event(V1TestPoint::BeforeReceive);
    c.observe = m_v1Options.observe;
    c.allocFrame = m_v1Options.allocFrame;
    c.readFrame = m_v1Options.readFrame;
    c.sendPacket = m_v1Options.sendPacket;
    c.receiveFrame = m_v1Options.receiveFrame;
    c.transferFrame = m_v1Options.transferFrame;
    c.copyFrameProps = m_v1Options.copyFrameProps;
}

void VideoPlayer::discardV1()
{
    QPointer<VideoPlayer> alive(this);
    asyncBarrier();
    if (!alive) return;
    m_boundaryFrame = {};
    invalidateV1Retry();
    if (!alive) return;
    if (m_v1Epoch) {
        m_v1Worker->quiesce();
        m_v1Epoch.reset();
    }
    m_v1Prefix = {};
    av_frame_free(&m_lookahead);
    m_v1Ahead = {};
    if (m_packet) av_packet_unref(m_packet);
    m_v1Pump = {};
    m_v1Eof = false;
}

void VideoPlayer::preserveV1()
{
    QPointer<VideoPlayer> alive(this);
    seekTrace(SeekPoint::Preserve);
    if (!alive) return;
    invalidateV1Retry();
    if (!alive) return;
    if (!m_v1Epoch) return;
    m_v1Prefix = m_v1Worker->quiesce(playback::V1QuiesceMode::PreserveCursor);
    m_v1Epoch.reset();
}

void VideoPlayer::admitV1()
{
    if (asyncSeekBusy()) return;
    if (m_asyncDirty || m_asyncInline || m_boundaryFrame.frame) return;
    if (!m_v1Epoch && !m_v1Prefix.compatible(m_v1Key)) {
        QPointer<VideoPlayer> alive(this);
        discardSeed();
        if (!alive) return;
        m_v1Prefix = {};
        m_asyncDirty = true;
        return;
    }
    if (m_seedGen && (seekFault(SeekFault::SeedWorkerBusy) || seekFault(SeekFault::SeedOversize)
        || seekFault(SeekFault::SeedWorkerKey) || seekFault(SeekFault::SeedEpochExhausted))) {
        m_asyncInline = true;
        return;
    }
    if (!m_v1Enabled || m_v1Epoch || m_v1Invalid || !m_v1Pump.codec || m_v1Exclusive
        || (!m_playing && !m_asyncPlay) || m_playbackSpeed <= 0 || m_pendingSeekMs >= 0 || m_seekInProgress
        || m_stillImage || timelineDrivenEntry() || !m_v1Pump.download || m_inlineInterop
        || playback::v1HardwareFrame(m_lookahead)
        || (sequenceActive() && (m_activeEntry < 0 || m_activeEntry >= m_sequence.size()
            || m_sequence[m_activeEntry].sourceTrack != 0 || isTimelinePositionInGap(m_timelinePositionUs))))
        return;
    // Only the borrowed adapter and the copied hook cross the thread boundary.
    m_v1Epoch = m_v1Worker->start(m_v1Key,
        [pump = &m_v1Pump, before = m_v1Options.beforeWorkerDecode,
         tag = m_v1Options.nearFrameSentinel](const auto& token) {
            if (before) before(token);
            if (token.discardRequested() || token.preserveRequested()) return playback::V1DecodeStep{};
            auto result = playback::decodeV1Frame(*pump, token);
            if (tag && result.frame.frame) result.frame.sentinel = tag(result.frame.frame.get());
            return result;
        }, &m_v1Prefix, m_asyncPlay
            ? std::function<void()>([relay = m_relay.get()] { relay->post(); })
            : std::function<void()>{});
    if (!m_v1Epoch && m_seedGen) m_asyncInline = true;
}

void VideoPlayer::reportV1Error(const playback::V1DecodeError& error)
{
    if (!error.recoverable && m_v1Reported) return;
    if (!error.recoverable) m_v1Reported = true;
    auto event = v1Event(V1TestPoint::ErrorReported);
    event.errorStage = error.stage;
    event.resultCode = error.code;
    event.recoverable = error.recoverable;
    static constexpr const char* stages[] = {
        "Read", "Send", "Receive", "Transfer", "FrameProperties", "FrameAllocation",
        "AdapterSetup", "CallbackException", "Progress", "Seek", "Flush"
    };
    qWarning() << "V1 decode" << stages[int(error.stage)] << "code" << error.code;
    observeV1(event);
}

playback::V1PollResult VideoPlayer::pollV1(bool probe, bool recovery)
{
    using namespace playback;
    QPointer<VideoPlayer> alive(this);
    if (!probe) m_v1Eof = false;
    if (m_v1Invalid || (m_asyncDirty && !recovery) || asyncSeekBusy()) return {V1PollKind::Inactive};
    if (!m_v1Epoch && !m_v1Prefix.compatible(m_v1Key)) {
        discardSeed();
        if (!alive) return {V1PollKind::Inactive};
        m_v1Prefix = {};
        m_asyncDirty = true;
        return {V1PollKind::Inactive};
    }
    if (m_lookahead) {
        V1PollResult item{V1PollKind::Frame, m_v1Ahead.epoch};
        item.frame.frame.reset(m_lookahead);
        m_lookahead = nullptr;
        item.frame.width = m_v1Ahead.width;
        item.frame.height = m_v1Ahead.height;
        item.frame.sentinel = m_v1Ahead.sentinel;
        m_v1Ahead = {};
        if (!probe) m_v1Read = item.kind;
        return item;
    }
    for (;;) {
        auto item = m_v1Epoch ? m_v1Worker->tryPop(*m_v1Epoch) : m_v1Prefix.tryPop();
        if (item.kind == V1PollKind::Frame && m_seedGen && m_v1Options.observeAsyncSeek) {
            SeekEvent e{SeekPoint::SeedPop};
            e.generation = m_seedGen;
            e.cursor = m_v1Key;
            e.epoch = item.epoch;
            e.sentinel = item.frame.sentinel;
            const auto observe = m_v1Options.observeAsyncSeek;
            observe(e);
            if (!alive) return {V1PollKind::Inactive};
        }
        if (!m_v1Epoch && item.kind == V1PollKind::WouldBlock && m_boundaryFrame.frame) {
            // Do not expose an out-point frame or fabricate decoder EOF.
            m_atWarmBoundary = true;
            m_v1Read = V1PollKind::Inactive;
            return {V1PollKind::Inactive};
        }
        if (!m_v1Epoch && item.kind == V1PollKind::WouldBlock) {
            // Only the inline pump may retain a decoder surface. Prefix
            // and lookahead above always drain before touching the cursor.
            const PlayerFlagRollback download(this, m_v1Pump.download,
                m_inlineInterop && !m_v1Exclusive && !m_decoderSyncing ? false : m_v1Pump.download);
            // The call borrows m_v1Pump and runs its observers. Destroying the
            // player there has to read as a discard before control returns to
            // the decode loop, which checks the token before the cursor.
            V1CancelToken token;
            const auto watch = m_v1Pump.observe || m_v1Pump.exited
                ? connect(this, &QObject::destroyed, [&token] { token.revoke(); })
                : QMetaObject::Connection{};
            item = v1Result(decodeV1Frame(m_v1Pump, token), 0);
            if (!alive) return {V1PollKind::Inactive};
            disconnect(watch);
            if (item.kind == V1PollKind::Frame) seekTrace(SeekPoint::Consume);
            if (!alive) return {V1PollKind::Inactive};
            if (item.kind == V1PollKind::EndOfStream ||
                (item.kind == V1PollKind::Error && !item.error.recoverable)) {
                m_v1Prefix.latch(m_v1Key, std::move(item));
                item = m_v1Prefix.tryPop();
            }
        }
        if (item.kind == V1PollKind::Error) {
            if (!probe || item.error.recoverable) reportV1Error(item.error);
            if (!alive) return {V1PollKind::Inactive};
            if (!probe && item.error.recoverable && !recovery) continue;
        }
        if (!m_v1Epoch && item.frame.frame && m_v1Options.nearFrameSentinel)
            item.frame.sentinel = m_v1Options.nearFrameSentinel(item.frame.frame.get());
        if (!probe) {
            m_v1Read = item.kind;
            m_v1Eof = item.kind == V1PollKind::EndOfStream;
        }
        return item;
    }
}

bool VideoPlayer::readV1(bool display, bool* eof, AVFrame* raw)
{
    auto* target = raw ? raw : m_frame;
    const bool probe = target != m_frame;
    QPointer<VideoPlayer> alive(this);
    auto item = pollV1(probe);
    if (!alive) return false;
    if (eof) *eof = !probe && m_v1Eof;
    if (item.kind != playback::V1PollKind::Frame) return false;
    auto& meta = probe ? m_v1Ahead : m_v1Current;
    meta = {item.frame.width, item.frame.height, item.frame.sentinel, item.epoch};
    av_frame_unref(target);
    av_frame_move_ref(target, item.frame.frame.get());
    return raw || presentDecodedFrame(target, display);
}

namespace {
class SeekStage {
    qint64 *duration;
    QElapsedTimer timer;
public:
    SeekStage(VideoPlayer::SeekPerfSample *sample, qint64 VideoPlayer::SeekPerfSample::*field)
        : duration(sample ? &(sample->*field) : nullptr)
    {
        if (duration) timer.start();
    }
    ~SeekStage()
    {
        if (duration) *duration = qMax<qint64>(0, *duration) + timer.nsecsElapsed();
    }
};

void logSeek(const VideoPlayer::SeekPerfSample &s)
{
    const auto ms = [](qint64 ns) { return ns < 0 ? QJsonValue() : QJsonValue(ns / 1e6); };
    QJsonObject record{
        {"requestId", qint64(s.requestId)}, {"precise", s.precise}, {"timeline", s.timeline},
        {"requestedUs", s.requestedUs}, {"sourceUs", s.sourceUs < 0 ? QJsonValue() : QJsonValue(s.sourceUs)},
        {"decodedUs", s.decodedUs == AV_NOPTS_VALUE ? QJsonValue() : QJsonValue(s.decodedUs)},
        {"result", s.result}, {"route", s.route}, {"interopUsed", s.interopUsed},
        {"fileSwitch", s.fileSwitch}, {"eofRetry", s.eofRetry}, {"seekCalls", s.seekCalls},
        {"frames", s.frames}, {"transfers", s.transfers}, {"conversions", s.conversions},
        {"seekMs", ms(s.seekNs)}, {"decodeMs", ms(s.decodeNs)}, {"imageMs", ms(s.imageNs)},
        {"displayMs", ms(s.displayNs)}, {"totalMs", ms(s.totalNs)}};
    if (s.generation) {
        record.insert("generation", qint64(s.generation));
        record.insert("ingressNs", s.ingressNs);
        record.insert("returnedNs", s.returnedNs);
        record.insert("dispatchNs", s.dispatchNs);
        record.insert("keyEnqueueNs", s.keyEnqueueNs);
        record.insert("keySubmitNs", s.keySubmitNs);
        record.insert("finalEnqueueNs", s.finalEnqueueNs);
        record.insert("finalSubmitNs", s.finalSubmitNs);
        record.insert("failureOperation", s.failureOperation);
        record.insert("failureCode", s.failureCode);
    }
    qInfo().noquote() << "[seek-perf]" << QJsonDocument(record).toJson(QJsonDocument::Compact);
}
}

bool VideoPlayer::asyncSeekBusy() const
{
    return m_target || m_job || m_waitingForEpoch || (m_v1Worker && m_v1Worker->busy());
}

std::optional<int> VideoPlayer::seekFault(SeekFault f) const
{
    return m_v1Options.asyncSeekFault ? m_v1Options.asyncSeekFault(f) : std::nullopt;
}

void VideoPlayer::seekTrace(SeekPoint point, int64_t position) const
{
    if (!m_v1Options.observeAsyncSeek) return;
    SeekEvent e{point};
    e.generation = m_asyncGen;
    e.cursor = m_v1Key;
    e.busy = asyncSeekBusy();
    e.positionUs = position;
    e.timeNs = SeekJob::now();
    // The observer can destroy the player, and with it the stored callback.
    const auto observe = m_v1Options.observeAsyncSeek;
    observe(e);
}

std::optional<VideoPlayer::SeekTarget> VideoPlayer::resolveAsync(qint64 us, bool precise) const
{
    if (!m_asyncEnabled || !m_v1Enabled || !m_interrupt || !m_formatCtx || !m_codecCtx || !m_frame
        || !m_packet || m_videoStreamIndex < 0 || m_v1Invalid || m_asyncDeviceFailed
        || m_stillImage || m_playbackSpeed <= 0 || m_onionSkin.enabled
        || !seekFault(SeekFault::CursorAdapter).value_or(1)
        || seekFault(SeekFault::Admission).value_or(1) <= 0) return {};
    SeekTarget t;
    t.file = m_loadedFilePath;
    t.stream = m_videoStreamIndex;
    t.decoder = m_v1Key.decoderInstance;
    t.mapping = m_mapping;
    t.epoch = m_contentEpoch;
    t.precise = precise;
    t.request = us;
    t.timeline = t.source = m_durationUs > 0 ? qMin<qint64>(us, m_durationUs) : us;
    if (!sequenceActive()) return t;
    t.timeline = std::clamp<qint64>(us, 0, m_sequenceDurationUs);
    const auto *timeline = previewTimeline();
    const auto active = findActiveEntriesAt(t.timeline);
    if (active.size() != 1 || isTimelinePositionInGap(t.timeline)
        || nestedSequencePreviewActive(timeline, t.timeline)
        || (m_specialCompositeProvider && (!m_specialNeedsCpu || m_specialNeedsCpu(t.timeline)))) return {};
    t.entry = previewPrimaryEntryIndexAt(timeline, m_sequence, findActiveEntryAt(t.timeline), t.timeline);
    if (t.entry < 0 || t.entry != active.front()) return {};
    const auto &e = m_sequence[t.entry];
    if (e.filePath != t.file || e.sourceTrack || e.speed <= 0
        || playbackEntryIsReversed(timeline, e, &m_reverseStates)
        || extgen::isExternalGeneratorFilePath(e.filePath) || isShapeClipEntry(timeline, e)
        || timeline_nesting::isSequenceClipFilePath(e.filePath) || isOverlapTransition(e.trailOutType)
        || (t.entry < m_speedRamps.size() && !m_speedRamps[t.entry].isIdentity())) return {};
    if (const auto *clip = clipForPlaybackEntry(timeline, e)) {
        const auto local = entryClipLocalSeconds(e, t.timeline);
        if (!clip->visible || clip->isSequenceReference() || !clip->timeRemapCurve.keys.isEmpty()
            || !clip->speedRamp.isIdentity() || !clip->shapes.isEmpty()
            || tlrender::hasActiveEcho(*clip, local) || tlrender::hasActiveRollingShutter(*clip, local))
            return {};
        if (!m_fullPreviewEffects.isEmpty()) {
            const auto preview = remappedPreviewClip(*clip, m_fullPreviewEffects);
            if (tlrender::hasActiveEcho(preview, local) || tlrender::hasActiveRollingShutter(preview, local))
                return {};
        }
    }
    t.source = decodableSourcePositionUs(timeline, e, t.timeline, entryLocalPositionUs(t.entry, t.timeline),
                                          m_frameDurationUs, &m_reverseStates);
    if (m_durationUs > 0) t.source = qMin<qint64>(t.source, m_durationUs);
    t.sourceIn = qRound64(e.clipIn * AV_TIME_BASE);
    t.out = qRound64(e.clipOut * AV_TIME_BASE);
    return t;
}

void VideoPlayer::discardSeed(bool retiring)
{
    if (!m_seedGen && !(m_cacheDirty && (m_lookahead || m_boundaryFrame.frame ||
        m_v1Prefix.size() || m_v1Prefix.hasTerminal()))) return;
    m_relay->preview = {};
    SeekEvent e{SeekPoint::SeedDiscard};
    e.generation = std::exchange(m_seedGen, 0);
    e.cursor = m_v1Key;
    if (!retiring && (m_v1Prefix.size() || m_lookahead || m_boundaryFrame.frame)) m_asyncDirty = true;
    m_atWarmBoundary = false;
    m_boundaryFrame = {};
    m_v1Prefix = {};
    av_frame_free(&m_lookahead);
    m_v1Ahead = {};
    m_asyncInline = false;
    const auto observe = m_v1Options.observeAsyncSeek;
    if (observe) observe(e);
}

void VideoPlayer::revokeAsync()
{
    m_target.reset();
    if (m_waitingForEpoch) {
        m_waitingForEpoch = false;
        m_retiringPrefix.reset();
        m_asyncDirty = true;
        if (m_v1Epoch) {
            m_v1Worker->revoke();
            m_v1Epoch.reset();
        }
    }
    m_asyncCommitted = false;
    m_firstReadyAt = -1;
    m_firstReadyExpired = false;
    if (!m_job) return;
    auto job = std::move(m_job);
    if (job->options.manualSeekDelivery) m_retiringSeek = job;
    job->cancel();
    if (m_inDelivery) *m_inDelivery = {};
    std::shared_ptr<void> lease;
    if (m_deliveryRef) lease = std::move(*m_deliveryRef);
    m_asyncDirty |= job->retired || job->moved.load() || (job->acquired && !job->done);
    SeekEvent e{SeekPoint::Revoke};
    e.generation = m_asyncGen;
    e.cursor = m_v1Key;
    std::unique_ptr<SeekJob::Result> drops[2];
    {
        std::lock_guard lock(job->mutex);
        m_v1Key.cursorRevision = job->revision.load();
        for (int i = 0; i < 2; ++i) drops[i] = std::move(job->stages[i]);
    }
    // Everything below runs observers, which can destroy the player or start
    // another request. Only locals may be used from here on.
    lease.reset();
    job->trace(e);
    for (auto &r : drops) if (r) {
        r->event.point = SeekPoint::Drop;
        job->trace(r->event);
    }
}

void VideoPlayer::asyncBarrier(bool keepSeed)
{
    if (!m_asyncGen && !m_job && !m_target) return;
    QPointer<VideoPlayer> alive(this);
    if (m_job || m_target || (m_asyncPlay && !m_recoveringCache) || m_waitingForEpoch) {
        invalidatePlayStart();
        m_pendingSeekMs = -1;
        if (m_seekTimer) m_seekTimer->stop();
    }
    if (keepSeed && m_waitingForEpoch) {
        returnFirstReservation();
        m_v1Worker->barrier();
        finishFirstReservation();
        if (!alive) return;
    }
    if (keepSeed && m_job && m_asyncCommitted) {
        m_job->cancel(playback::V1QuiesceMode::PreserveCursor);
        m_v1Worker->barrier();
        completeAsync();
        if (!alive) return;
    }
    auto retiring = m_job;
    revokeAsync();
    if (!alive) return;
    if (m_v1Worker && m_v1Worker->busy()) {
        seekTrace(SeekPoint::Wait);
        if (!alive) return;
        m_v1Worker->barrier();
    }
    if (retiring) {
        retiring->seed = {};
        retiring->boundary = {};
    }
    m_satisfied.reset();
    if (!keepSeed) discardSeed();
}

bool VideoPlayer::beginAsync(qint64 us, bool precise)
{
    // One shot: the next request consumes it, whichever its precision. Only a
    // precise request has near-frame routes to suppress.
    const bool forced = std::exchange(m_forceCanonical, false);
    if (!m_asyncEnabled) return true;
    QPointer<VideoPlayer> alive(this);
    auto request = m_asyncGen;
    const auto current = [&] { return alive && m_asyncGen == request; };
    m_ingressNs = SeekJob::now();
    const bool idle = !asyncSeekBusy() && !m_playing && !hasPendingPlayStart();
    m_ingressVeto = (m_job || m_waitingForEpoch || m_v1Epoch || m_v1Worker->busy())
        ? Reason::Unacknowledged : (m_playing || hasPendingPlayStart()) ? Reason::Ingress : Reason::None;
    if (forced) m_ingressVeto = Reason::Admission;
    revokeAsync();
    if (!current()) return false;
    if (m_asyncGen == (std::numeric_limits<std::uint64_t>::max)()) {
        m_asyncEnabled = false;
        invalidateHistory();
        if (alive) asyncBarrier();
        return bool(alive);
    }
    request = ++m_asyncGen;
    if (!idle) m_satisfied.reset();
    auto target = resolveAsync(us, precise);
    if (!current()) return false;
    m_target = std::move(target);
    if (!m_target) {
        m_satisfied.reset();
        discardSeed();
        if (!current()) return false;
        seekTrace(SeekPoint::Veto);
        return current();
    }
    if (m_v1Epoch) {
        m_v1Worker->revoke();
        m_v1Epoch.reset();
        m_asyncDirty = true;
    }
    if (m_playing && sequenceActive() && m_mixer && !m_audioHeld) {
        m_audioHeld = true;
        m_mixer->cancelPreroll();
        m_mixer->pause();
        if (!current()) return false;
        seekTrace(SeekPoint::MixerPause);
    }
    return current();
}

VideoPlayer::Reason VideoPlayer::proveForward(const SeekTarget& t, SeekJob& job) const
{
    if (m_v1Prefix.hasTerminal()) return Reason::Terminal;
    if (m_boundaryFrame.frame) return Reason::Boundary;
    if (m_v1Pump.demuxEof || m_v1Pump.drainAccepted || m_v1Pump.drained || m_v1Pump.fatal
        || m_v1Pump.deferredTransfer.frame || m_v1Eof) return Reason::Drain;
    if (m_watermark.timestamp == AV_NOPTS_VALUE || m_watermark.sourceUs >= t.source)
        return Reason::Watermark;
    if (m_missingIndex || m_gopOrigin == AV_NOPTS_VALUE || !(m_v1Pump.identity.cursor == m_v1Key))
        return Reason::NoProof;

    // Index entries use the demux time base even when the adapter supplies
    // rescaled timestamps. Require a confirmed key output and a closing sync.
    auto *stream = m_formatCtx->streams[t.stream];
    const auto stamp = [&](int i) {
        return av_rescale_q(avformat_index_get_entry(stream, i)->timestamp, stream->time_base, m_v1TimeBase);
    };
    const auto origin = av_rescale_q(m_gopOrigin, m_v1TimeBase, stream->time_base);
    const int first = av_index_search_timestamp(stream, origin, AVSEEK_FLAG_BACKWARD);
    if (first < 0 || stamp(first) != m_gopOrigin
        || !(avformat_index_get_entry(stream, first)->flags & AVINDEX_KEYFRAME)) return Reason::NoProof;
    const int count = avformat_index_get_entries_count(stream);
    int i = first + 1;
    while (i < count && !(avformat_index_get_entry(stream, i)->flags & AVINDEX_KEYFRAME)) ++i;
    if (i == count) return Reason::NoProof;
    const auto anchor = streamTimestampForPosition(t.source);
    const auto end = m_testNextSync.value_or(positionFromStreamTimestamp(stamp(i)));
    if (t.source >= end || anchor < m_gopOrigin) return Reason::NoProof;
    const auto roundedEnd = m_testNextSync ? streamTimestampForPosition(end) : stamp(i);
    if (anchor >= roundedEnd) return Reason::RoundedAnchor;
    const auto demuxAnchor = av_rescale_q(anchor, m_v1TimeBase, stream->time_base);
    if (av_index_search_timestamp(stream, demuxAnchor, AVSEEK_FLAG_BACKWARD) != first)
        return Reason::NoProof;
    if (m_watermark.timestamp < m_gopOrigin || m_watermark.timestamp >= stamp(i)) return Reason::NoProof;
    job.nextSync = stamp(i);
    job.origin = m_gopOrigin;
    job.watermark = m_watermark;
    job.tolerance = seekTolerance();
    return Reason::None;
}

bool VideoPlayer::tryLocal(const std::shared_ptr<SeekJob>& job, Route route,
    const playback::V1Frame& image, V1Timing timing, std::size_t consume)
{
    auto r = std::make_unique<SeekJob::Result>();
    if (route != Route::Cache || !seekFault(SeekFault::NearCacheReference))
        r->image.frame.reset(av_frame_clone(image.frame.get()));
    if (!r->image.frame) return false;
    r->image.sentinel = image.sentinel;
    r->timing = timing;
    r->event = job->id;
    r->event.stage = 2;
    r->event.nearRoute = route;
    r->event.ptsUs = timing.sourceUs;
    r->event.sentinel = image.sentinel;
    r->event.identity = SeekJob::identity(image.frame.get());
    r->perf = job->perf;
    r->perf.dispatchNs = job->dispatchNs;
    job->local = true;
    job->consume = consume;
    job->stages[1] = std::move(r);
    m_job = job;
    m_pendingSeekMs = -1;
    m_pendingSeekPrecise = false;
    m_seekRequestId = job->perf.requestId;
    QPointer<VideoPlayer> alive(this);
    deliverAsync(m_asyncGen, 2);
    if (!alive || m_job != job) return true;
    m_job.reset();
    m_asyncCommitted = false;
    if (job->localFailed) {
        job->local = false;
        m_pendingSeekMs = sliderPositionForUs(job->target.timeline);
        m_pendingSeekPrecise = true;
        return false;
    }
    if (job->target.epoch == m_contentEpoch && m_asyncPlay) {
        const auto intent = m_startGeneration;
        if (m_asyncDirty && !recoverAsync()) return true;
        // A recovery observer can pause, which withdraws the play intent.
        if (alive && intent == m_startGeneration) resumeAsync();
    }
    return true;
}

bool VideoPlayer::dispatchAsync(Route arrow)
{
    if (!m_target) return false;
    const auto t = *m_target;
    m_target.reset();
    if (t.epoch != m_contentEpoch || t.mapping != m_mapping || t.decoder != m_v1Key.decoderInstance
        || t.file != m_loadedFilePath || t.stream != m_videoStreamIndex) return false;
    const auto started = SeekJob::now();
    SeekPerfSample sample;
    sample.requestedUs = t.request;
    sample.timeline = sequenceActive();
    sample.sourceUs = t.source;
    sample.precise = t.precise;
    sample.requestId = m_seekRequestId + 1;
    sample.generation = m_asyncGen;
    sample.ingressNs = m_ingressNs;
    sample.returnedNs = m_returnedNs;
    m_keySubmitNs = -1;
    if (arrow == Route::None && m_satisfied && m_satisfied->epoch == t.epoch
        && m_committedSerial == m_serial && !m_asyncDirty && !m_asyncPlay
        && !m_playing && m_satisfied->mapping == t.mapping && m_satisfied->decoder == t.decoder
        && m_satisfied->file == t.file && m_satisfied->stream == t.stream
        && m_satisfied->precise == t.precise && m_satisfied->entry == t.entry
        && m_satisfied->timeline == t.timeline && m_satisfied->source == t.source) {
        sample.decodedUs = m_lastDecodedFramePtsUs;
        sample.result = QStringLiteral("ok");
        sample.route = QStringLiteral("retained");
        sample.totalNs = SeekJob::now() - started;
        ++m_seekRequestId;
        m_lastSeekPerf = sample;
        m_pendingSeekMs = -1;
        m_pendingSeekPrecise = false;
        return true;
    }
    auto job = std::make_shared<SeekJob>();
    job->target = t;
    job->options = m_v1Options;
    if (job->options.manualSeekDelivery) {
        const auto previous = m_retiringSeek.lock();
        job->snapshotPending = previous && !previous->done;
    }
    job->relay = m_relay.get();
    job->pump = &m_v1Pump;
    job->binding = m_interrupt.get();
    job->base = m_v1TimeBase;
    job->rate = m_v1Rate;
    job->start = m_v1Start == AV_NOPTS_VALUE ? 0 : m_v1Start;
    job->duration = m_durationUs;
    job->step = m_frameDurationUs > 0 ? m_frameDurationUs : 33333;
    job->cadence.setClipBoundaryRate(m_v1Rate.num, m_v1Rate.den);
    job->perf = sample;
    job->waiting = m_asyncPlay || m_playing;
    const int reserve = seekFault(SeekFault::PoolHeadroom).value_or(m_hwReserve);
    job->cpu = reserve < 5 || !interopEligible(t.timeline, true, true, nullptr, &t);
    job->id.cursor = m_v1Key;
    job->revision = m_v1Key.cursorRevision;
    job->id.generation = m_asyncGen;
    job->id.requestId = sample.requestId;
    job->id.precise = t.precise;
    job->dispatchNs = started;
    QPointer<VideoPlayer> alive(this);
    const auto superseded = [&] { return !alive || m_asyncGen != sample.generation; };
    const auto veto = [&](Route route, Reason why) {
        auto e = job->id;
        e.point = SeekPoint::NearRouteVeto;
        e.nearRoute = route;
        e.nearReason = why;
        e.positionUs = t.source;
        job->trace(e);
        return superseded() || m_contentEpoch != t.epoch;
    };
    if (t.precise && t.epoch == m_contentEpoch && !m_delivering) {
        Reason common = m_ingressVeto;
        if (common == Reason::None && (m_v1Epoch || m_v1Worker->busy() || m_retiringPrefix))
            common = Reason::Unacknowledged;
        if (common == Reason::None && (!seekTolerance() || t.source < t.sourceIn || t.source >= t.out
            || (m_durationUs > 0 && t.source >= m_durationUs))) common = Reason::Boundary;
        Reason chain = common;
        const auto displayed = m_lastDecodedFramePtsUs;
        if (chain == Reason::None) {
            if (m_asyncDirty) chain = Reason::Dirty;
            else if ((!m_seedGen && m_v1Prefix.size()) || m_seedEpoch != t.epoch || !m_displayTarget || !t.sameClip(*m_displayTarget))
                chain = Reason::Epoch;
            else if (!(m_seedKey == m_v1Key) || !m_v1Prefix.compatible(m_v1Key)) chain = Reason::CursorKey;
            else if (m_lookahead) chain = Reason::Lookahead;
            else if (displayed < 0 || t.source <= displayed ||
                     (arrow != Route::Prefix && t.source - displayed > forwardWindow())) chain = Reason::Window;
        }
        bool failed = false;
        if (arrow != Route::Cache) {
            V1Timing prior{displayed, m_lastFrameTimestamp, m_ptsPeriodNs};
            for (std::size_t i = 0; chain == Reason::None && i < m_v1Prefix.size(); ++i) {
                const auto& item = *m_v1Prefix.probe(i);
                auto *f = item.frame.frame.get();
                if (!f) { chain = Reason::Recoverable; break; }
                double delta;
                const auto time = nextV1Timing(f, prior, delta);
                if (time.timestamp == AV_NOPTS_VALUE) chain = Reason::MissingPts;
                else if (time.sourceUs <= prior.sourceUs) chain = Reason::NonIncreasingPts;
                else if (time.sourceUs >= t.out) chain = Reason::Boundary;
                else if (time.sourceUs >= t.source || arrow == Route::Prefix) {
                    if (playback::v1HardwareFrame(f) || f->hw_frames_ctx) chain = Reason::Hardware;
                    else if (arrow != Route::Prefix && time.sourceUs - t.source > seekTolerance())
                        chain = Reason::Overshoot;
                    else {
                        if (tryLocal(job, Route::Prefix, item.frame, time, i + 1)) return true;
                        chain = Reason::Presentation;
                        failed = true;
                    }
                    break;
                }
                prior = time;
            }
            if (chain == Reason::None && prior.timestamp != m_watermark.timestamp) chain = Reason::Watermark;
            if (veto(Route::Prefix, chain == Reason::None ? Reason::BeforeTarget : chain)) return superseded();
        }
        if (!failed && arrow != Route::Prefix) {
            Reason miss = common;
            if (miss == Reason::None && !job->cpu) miss = Reason::Hardware;
            if (miss == Reason::None) {
                const auto it = cached(t);
                if (it == m_history.end()) miss = Reason::ExactKey;
                else if (displayed < 0 || std::abs(t.source - displayed) > 500000) miss = Reason::Radius;
                else if (it->timing.sourceUs < t.source || it->timing.sourceUs >= t.out
                         || it->timing.sourceUs - t.source > seekTolerance()) miss = Reason::Boundary;
                else {
                    if (tryLocal(job, Route::Cache, it->image, it->timing, 0)) return true;
                    failed = true;
                    miss = job->localFailed ? Reason::Presentation : Reason::CacheReference;
                }
            }
            if (veto(Route::Cache, miss)) return superseded();
        }
        if (arrow == Route::None && !failed) {
            if (chain == Reason::None) chain = proveForward(t, *job);
            if (chain == Reason::None) {
                job->forwardRequest = job->advancing = true;
                job->retired = m_v1Prefix.size() != 0;
                job->exhaustPool = std::exchange(m_exhaustPool, false);
            } else if (veto(Route::Forward, chain)) return superseded();
        }
    }
    if (arrow != Route::None) {
        m_pendingSeekMs = -1;
        m_pendingSeekPrecise = false;
        return false;
    }
    auto pool = job->id;
    pool.point = SeekPoint::PoolAdmission;
    pool.code = reserve;
    pool.hardware = !job->cpu;
    job->trace(pool);
    if (superseded() || m_contentEpoch != t.epoch) return superseded();
    job->skipWarm = std::exchange(m_skipWarm, false);
    m_satisfied.reset();
    discardSeed(job->advancing);
    if (superseded() || m_contentEpoch != t.epoch) {
        if (alive) m_asyncDirty |= job->retired;
        return superseded();
    }
    av_frame_free(&m_lookahead);
    m_v1Ahead = {};
    if (m_frame && playback::v1HardwareFrame(m_frame)) {
        if (m_rawFrameStale && !m_displayFrame.frame) {
            m_displayFrame.frame.reset(av_frame_alloc());
            if (!m_displayFrame.frame) {
                m_asyncDirty |= job->retired;
                return false;
            }
            av_frame_move_ref(m_displayFrame.frame.get(), m_frame);
        } else av_frame_unref(m_frame);
    }
    // Retries advance the same reservation under the mailbox mutex. A
    // superseding ingress collects the high-water revision before dispatch.
    ++m_v1Key.cursorRevision;
    job->id.cursor = m_v1Key;
    job->revision = m_v1Key.cursorRevision;
    job->id.packetIdentity = m_packet;
    job->id.bindingIdentity = m_v1Binding.get();
    job->id.durationNs = SeekJob::now() - started;
    if (!m_v1Worker->submit([job] { job->run(); })) {
        m_asyncDirty |= job->retired;
        return false;
    }
    m_job = job;
    m_seekRequestId = sample.requestId;
    m_pendingSeekMs = -1;
    m_pendingSeekPrecise = false;
    return true;
}

void VideoPlayer::asyncWake()
{
    if (m_waitingForEpoch) {
        finishFirstReservation();
        return;
    }
    if (!m_job) return;
    QPointer<VideoPlayer> alive(this);
    const auto gen = m_asyncGen;
    if (!m_v1Options.manualSeekDelivery) {
        if (deliverAsync(gen, 1)) {
            // Stage 2 posts its own wake. Re-arm only if a nested event
            // loop could have consumed it during Stage 1 delivery.
            if (alive && gen == m_asyncGen && m_job) {
                std::lock_guard lock(m_job->mutex);
                if (m_job->stages[1]) m_relay->post();
            }
            return;
        }
        if (!alive || gen != m_asyncGen) return;
        deliverAsync(gen, 2);
    }
    if (alive && gen == m_asyncGen) completeAsync();
}

void VideoPlayer::completeAsync()
{
    if (!m_job || !m_asyncCommitted || !m_job->done || m_delivering) return;
    if (m_v1Worker->busy()) {
        m_relay->post();
        return;
    }
    auto job = std::move(m_job);
    m_asyncCommitted = false;
    m_firstReadyAt = -1;
    if (job->token.discardRequested() || m_asyncDirty || job->revision != m_v1Key.cursorRevision
        || job->target.mapping != m_mapping || job->target.decoder != m_v1Key.decoderInstance) return;
    if (qgetenv("VEDITOR_SEEK_PERF_LOG") == "1")
        qInfo() << "[seek-warm]" << m_asyncGen << job->warmNs << job->warmTransfers;
    m_watermark = job->watermark;
    m_gopOrigin = job->origin;
    m_seedEpoch = job->target.epoch;
    m_seedKey = m_v1Key;
    m_v1Prefix = std::move(job->seed);
    if (auto &b = job->boundary; b.frame) {
        m_boundaryFrame = std::move(b);
    }
    if (job->target.precise) {
        m_seedGen = m_asyncGen;
        m_relay->preview = {std::move(job->firstNv12)};
        m_asyncInline = m_firstReadyExpired || seekFault(SeekFault::InlineConsumer).value_or(0);
        QPointer<VideoPlayer> alive(this);
        seekTrace(SeekPoint::SeedAdopt);
        if (!alive) return;
    }
    if ((m_asyncPlay || m_playing) && !m_v1Exclusive) resumeAsync();
}

void VideoPlayer::returnFirstReservation()
{
    if (!m_waitingForEpoch || !m_v1Epoch) return;
    m_retiringPrefix = std::make_shared<playback::V1Handoff>();
    m_v1Worker->revoke([prefix = m_retiringPrefix, relay = m_relay.get()](auto result) {
        *prefix = std::move(result);
        relay->post();
    });
    m_v1Epoch.reset();
}

void VideoPlayer::finishFirstReservation()
{
    if (!m_waitingForEpoch) return;
    if (m_retiringPrefix) {
        if (m_v1Worker->busy()) {
            m_relay->post();
            return;
        }
        m_v1Prefix = std::move(*m_retiringPrefix);
        m_retiringPrefix.reset();
        m_asyncInline = true;
    } else {
        const auto counts = m_v1Worker->counts();
        if (m_holdReady || !m_v1Epoch || (!counts.queued && !counts.terminal)) return;
    }
    m_firstReadyAt = -1;
    m_waitingForEpoch = false;
    if ((m_asyncPlay || m_playing) && !m_v1Exclusive) resumeAsync();
}

void VideoPlayer::waitFirstReady()
{
    if (!m_job || !m_asyncCommitted || !(m_asyncPlay || m_playing)) return;
    m_job->waiting = true;
    if (m_firstReadyAt < 0) {
        m_firstReadyAt = v1Now();
        if (!m_v1Options.manualTimers)
            QTimer::singleShot(50, Qt::PreciseTimer, this, [this, gen = m_asyncGen, intent = m_startGeneration] {
                if (gen == m_asyncGen && intent == m_startGeneration) expireAsyncSeekFirstReadyForTest();
            });
    }
    completeAsync();
}

bool VideoPlayer::expireAsyncSeekFirstReadyForTest()
{
    if (m_waitingForEpoch && m_v1Epoch && m_firstReadyAt >= 0
        && (m_holdReady || v1Now() - m_firstReadyAt >= 50000000)) {
        const auto counts = m_v1Worker->counts();
        if (!m_holdReady && (counts.queued || counts.terminal)) return false;
        m_holdReady = false;
        QPointer<VideoPlayer> alive(this);
        seekTrace(SeekPoint::FirstReadyTimeout);
        if (alive) returnFirstReservation();
        return true;
    }
    if (!m_job || !m_asyncCommitted || m_firstReadyAt < 0 || m_firstReadyExpired
        || v1Now() - m_firstReadyAt < 50000000 || m_job->seedCount || m_job->done) return false;
    m_firstReadyExpired = true;
    m_job->cancel(playback::V1QuiesceMode::PreserveCursor);
    seekTrace(SeekPoint::FirstReadyTimeout);
    return true;
}

void VideoPlayer::resumeAsync()
{
    if (asyncSeekBusy() || m_v1Invalid || m_asyncDirty) return;
    QPointer<VideoPlayer> alive(this);
    const auto intent = m_startGeneration;
    // Observers can pause, seek or destroy the player at every step below.
    const auto superseded = [&] { return !alive || m_startGeneration != intent; };
    if (m_seedGen && !m_v1Prefix.size() && m_v1Prefix.hasTerminal() && m_v1Options.observeAsyncSeek) {
        const auto terminal = m_v1Prefix.tryPop(); // latched, never removed by tryPop
        SeekEvent e{SeekPoint::SeedTerminal};
        e.cursor = m_v1Key;
        e.generation = m_seedGen;
        e.code = terminal.error.code;
        e.errorStage = terminal.error.stage;
        const auto observe = m_v1Options.observeAsyncSeek;
        observe(e);
        if (superseded()) return;
    }
    // Overlap conversion with preroll and the first frame interval. Never
    // wait for this work to start the clock or to consume the prefix.
    if (m_seedGen && m_relay->preview.source && !primaryWantsRgba64())
        m_relay->preview.prepare();
    m_satisfied.reset();
    // Cache recovery stops at the displayed frame and has no seed. Reserve
    // its successor before preroll too, so the first tick sees a ready queue.
    const bool recovered = m_displayEvent.nearRoute == Route::Cache;
    if ((m_seedGen || recovered) && !m_asyncInline && (m_holdReady || !m_v1Prefix.size()) && !m_v1Prefix.hasTerminal()
        && !m_boundaryFrame.frame && !m_v1Epoch) {
        admitV1();
        if (superseded()) return;
        if (m_v1Epoch) {
            m_waitingForEpoch = true;
            m_firstReadyAt = v1Now();
            if (!m_v1Options.manualTimers)
                QTimer::singleShot(50, Qt::PreciseTimer, this, [this, intent = m_startGeneration] {
                    if (intent == m_startGeneration) expireAsyncSeekFirstReadyForTest();
                });
            finishFirstReservation();
            return;
        }
    }
    const auto cursor = m_timelinePositionUs;
    auto finish = [self = QPointer<VideoPlayer>(this), intent, cursor](AudioMixer::PrerollResult) {
        if (!self || self->m_startGeneration != intent || self->m_timelinePositionUs != cursor
            || self->asyncSeekBusy() || !self->m_asyncPlay) return;
        self->m_asyncPlay = false;
        self->m_audioHeld = false;
        self->seekTrace(SeekPoint::PrerollDone, cursor);
        if (!self || self->m_startGeneration != intent) return;
        if (!self->m_playing) self->finishPlayStart(intent);
        else {
            if (self->sequenceActive() && self->m_mixer && self->m_audioSequenceHadEntries) {
                self->seekTrace(SeekPoint::MixerPlay, cursor);
                if (!self || self->m_startGeneration != intent || !self->m_playing || self->m_v1Invalid) return;
                self->m_mixer->play();
            }
            if (self && self->m_startGeneration == intent && self->m_playing)
                self->restartPlaybackDeadline();
        }
    };
    m_asyncPlay = true;
    if (sequenceActive() && m_mixer && m_audioSequenceHadEntries && !m_muted) {
        seekTrace(SeekPoint::Preroll, cursor);
        if (superseded()) return;
        // Preroll can complete synchronously and destroy the player.
        const auto preroll = m_v1Options.asyncSeekPreroll;
        if (preroll) preroll(finish);
        else m_mixer->prerollBounded(finish);
    } else finish(AudioMixer::PrerollResult::Ready);
}

qint64 VideoPlayer::forwardWindow() const
{
    return std::clamp<int64_t>(m_frameDurationUs, 0, 31250) * 8;
}

qint64 VideoPlayer::seekTolerance() const
{
    return std::clamp<int64_t>(m_frameDurationUs, 0, 50000);
}

void VideoPlayer::cacheEvent(SeekPoint point, qint64 source, Reason reason) const
{
    if (!m_v1Options.observeAsyncSeek) return;
    SeekEvent e{point};
    e.nearRoute = Route::Cache;
    e.nearReason = reason;
    e.positionUs = source;
    e.cursor = m_v1Key;
    e.generation = m_asyncGen;
    e.requestId = m_seekRequestId;
    e.epoch = m_contentEpoch;
    // The observer can destroy the player, and with it the stored callback.
    const auto observe = m_v1Options.observeAsyncSeek;
    observe(e);
}

void VideoPlayer::releaseRecord(History::iterator it, bool evict)
{
    QPointer<VideoPlayer> alive(this);
    const auto source = it->target.source;
    m_nearStats.chargedBytes -= it->bytes;
    m_history.erase(it);
    ++m_nearStats.releases;
    if (evict) {
        ++m_nearStats.evictions;
        cacheEvent(SeekPoint::CacheEvict, source);
        if (!alive) return;
    }
    cacheEvent(SeekPoint::FrameRelease, source);
    if (!alive) return;
    cacheEvent(SeekPoint::CacheRelease, source);
}

void VideoPlayer::invalidateHistory()
{
    QPointer<VideoPlayer> alive(this);
    ++m_contentEpoch;
    m_gopOrigin = AV_NOPTS_VALUE;
    m_watermark.timestamp = AV_NOPTS_VALUE;
    m_satisfied.reset();
    ++m_nearStats.invalidations;
    while (!m_history.empty()) {
        releaseRecord(m_history.begin(), false);
        if (!alive) return;
    }
    cacheEvent(SeekPoint::CacheInvalidate, -1);
}

VideoPlayer::History::iterator VideoPlayer::cached(const SeekTarget& t)
{
    return std::find_if(m_history.begin(), m_history.end(), [&](const auto& r) {
        return t.source == r.target.source && t.sameClip(r.target);
    });
}

VideoPlayer::Reason VideoPlayer::remember(const SeekTarget& t, const AVFrame *f,
    V1Timing time, std::uint64_t sentinel, bool proven)
{
    const auto reject = [&](Reason reason) {
        ++m_nearStats.rejects;
        cacheEvent(SeekPoint::CacheReject, t.source, reason);
        return reason;
    };
    if (!f || f == m_swFrame) return reject(Reason::Backing);
    if (playback::v1HardwareFrame(f) || f->hw_frames_ctx) return reject(Reason::Hardware);
    if (!f->buf[0]) return reject(Reason::Backing);
    // The primary decoder creates no player-owned opaque payloads.
    if (f->opaque_ref) return reject(Reason::Opaque);
    if (!t.precise || t.epoch != m_contentEpoch || t.source < t.sourceIn || t.source >= t.out)
        return reject(Reason::Admission);
    if (!proven || time.timestamp == AV_NOPTS_VALUE) return reject(Reason::MissingPts);
    if (time.sourceUs < t.source) return reject(Reason::BeforeTarget);
    if (!seekTolerance() || time.sourceUs - t.source > seekTolerance()) return reject(Reason::Overshoot);
    if (time.sourceUs >= t.out || (m_durationUs > 0 && time.sourceUs >= m_durationUs))
        return reject(Reason::Boundary);

    constexpr std::size_t limit = 64u << 20;
    std::size_t bytes = 0;
    const auto charge = [&](const AVBufferRef *b) {
        if (!b || !b->size) return Reason::Extent;
        if (b->size > SIZE_MAX - bytes) return Reason::Overflow;
        bytes += b->size;
        return Reason::None;
    };
    for (auto *b : f->buf) {
        if (!b) continue;
        if (auto r = charge(b); r != Reason::None) return reject(r);
    }
    if ((f->nb_extended_buf && !f->extended_buf) || (f->nb_side_data && !f->side_data))
        return reject(Reason::Extent);
    for (int i = 0; i < f->nb_extended_buf; ++i)
        if (auto r = charge(f->extended_buf[i]); r != Reason::None) return reject(r);
    for (int i = 0; i < f->nb_side_data; ++i) {
        if (!f->side_data[i]) return reject(Reason::Extent);
        if (auto r = charge(f->side_data[i]->buf); r != Reason::None) return reject(r);
    }
    if (bytes > limit) return reject(Reason::Oversize);
    const int planes = av_pix_fmt_count_planes(static_cast<AVPixelFormat>(f->format));
    if (planes <= 0 || f->width <= 0 || f->height <= 0) return reject(Reason::Backing);
    const auto format = static_cast<AVPixelFormat>(f->format);
    const AVPixFmtDescriptor *desc = av_pix_fmt_desc_get(format);
    if (!desc || planes > 4 || !f->extended_data) return reject(Reason::Backing);
    if (desc->flags & AV_PIX_FMT_FLAG_HWACCEL) return reject(Reason::Hardware);
    ptrdiff_t strides[4]{};
    std::size_t sizes[4]{};
    for (int i = 0; i < planes; ++i) strides[i] = std::abs(int64_t(f->linesize[i]));
    if (av_image_fill_plane_sizes(sizes, format, f->height, strides) < 0)
        return reject(Reason::Extent);
    for (int i = 0; i < planes; ++i) {
        const auto *owner = av_frame_get_plane_buffer(const_cast<AVFrame*>(f), i);
        if (!owner || !f->data[i] || f->data[i] != f->extended_data[i]) return reject(Reason::Backing);
        const auto row = av_image_get_linesize(format, f->width, i);
        if (row <= 0 || strides[i] < row || sizes[i] < std::size_t(strides[i])) return reject(Reason::Extent);
        const auto offset = std::size_t(f->data[i] - owner->data);
        const auto span = sizes[i] - strides[i];
        if (offset > owner->size || owner->size - offset < std::size_t(row)
            || span > (f->linesize[i] < 0 ? offset : owner->size - offset - row))
            return reject(Reason::Extent);
    }
    // av_pix_fmt_count_planes() leaves out the palette in data[1].
    if (desc->flags & AV_PIX_FMT_FLAG_PAL) {
        const auto *owner = av_frame_get_plane_buffer(const_cast<AVFrame*>(f), 1);
        if (!owner || !owner->data || !f->data[1] || f->data[1] != f->extended_data[1])
            return reject(Reason::Backing);
        const auto offset = std::size_t(f->data[1] - owner->data);
        if (offset > owner->size || owner->size - offset < AVPALETTE_SIZE) return reject(Reason::Extent);
    }

    playback::V1Frame image;
    if (!seekFault(SeekFault::NearCacheReference)) image.frame.reset(av_frame_clone(f));
    if (!image.frame) return reject(Reason::Allocation);
    image.sentinel = sentinel;
    image.width = f->width;
    image.height = f->height;
    std::optional<History> incoming;
    try {
        incoming.emplace();
        incoming->push_back({t, std::move(image), time, bytes});
    } catch (const std::bad_alloc&) { return reject(Reason::Allocation); }
    QPointer<VideoPlayer> alive(this);
    const uint64_t startEpoch = m_contentEpoch;
    const uint64_t startGen = m_asyncGen;
    const uint64_t startRequest = m_seekRequestId;
    // Make room before inserting, so no observer sees the cache over its limits.
    // Observers can re-enter and change the cache: look everything up each pass.
    for (;;) {
        const auto prior = cached(t);
        const bool evict = prior == m_history.end();
        if (evict && (m_history.empty()
                || (m_history.size() < 12 && m_nearStats.chargedBytes + bytes <= limit)))
            break;
        releaseRecord(evict ? m_history.begin() : prior, evict);
        if (!alive || m_contentEpoch != startEpoch || m_asyncGen != startGen || m_seekRequestId != startRequest)
            return Reason::None;
    }
    m_history.splice(m_history.end(), *incoming);
    m_nearStats.chargedBytes += bytes;
    ++m_nearStats.inserts;
    cacheEvent(SeekPoint::FrameRetain, t.source);
    if (!alive) return Reason::None;
    cacheEvent(SeekPoint::CacheInsert, t.source);
    return Reason::None;
}

VideoPlayer::NearFrameTestSnapshot VideoPlayer::nearFrameSnapshotForTest() const
{
    auto s = m_nearStats;
    s.records = m_history.size();
    for (const auto& r : m_history)
        if (playback::v1HardwareFrame(r.image.frame.get()) || r.image.frame->hw_frames_ctx) ++s.cacheHwRefs;
    for (std::size_t i = 0; auto *item = m_v1Prefix.probe(i); ++i)
        s.prefix.append(item->frame.sentinel);
    s.terminal = m_v1Prefix.hasTerminal();
    s.boundary = bool(m_boundaryFrame.frame);
    s.lookahead = m_lookahead != nullptr;
    s.seedGeneration = m_seedGen;
    s.epoch = m_contentEpoch;
    s.watermarkUs = m_watermark.timestamp == AV_NOPTS_VALUE ? AV_NOPTS_VALUE : m_watermark.sourceUs;
    s.framePeriodUs = m_frameDurationUs;
    s.windowUs = forwardWindow();
    s.toleranceUs = seekTolerance();
    return s;
}

bool VideoPlayer::setNearFrameInputForTest(NearFrameTestInput input)
{
    using Input = NearFrameTestInput;
    using Kind = playback::V1PollKind;
    if (input == Input::ReleaseFirstReady) {
        m_holdReady = false;
        finishFirstReservation();
        return true;
    }
    if (asyncSeekBusy() || m_v1Epoch) return false;
    QPointer<VideoPlayer> alive(this);
    const auto *head = m_v1Prefix.probe(0);
    switch (input) {
    case Input::EofTerminal:
    case Input::ErrorTerminal: {
        playback::V1PollResult item{input == Input::EofTerminal ? Kind::EndOfStream : Kind::Error};
        item.error = {AVERROR_EXTERNAL, playback::V1ErrorStage::Receive, false};
        m_v1Prefix.latch(m_v1Key, std::move(item));
        break;
    }
    case Input::BoundaryFrame: return bool(m_boundaryFrame.frame);
    case Input::SeedKeyMismatch: {
        auto prior = std::exchange(m_v1Prefix, {});
        ++m_seedKey.cursorRevision;
        while (prior.size()) m_v1Prefix.append(m_seedKey, prior.tryPop());
        if (prior.hasTerminal()) m_v1Prefix.latch(m_seedKey, prior.tryPop());
        break;
    }
    case Input::SeedEpochMismatch: --m_seedEpoch; break;
    case Input::PrefixMissingPts:
    case Input::PrefixNonIncreasingPts:
    case Input::PrefixErrorItem: {
        if (!head || !head->frame.frame) return false;
        auto prior = std::exchange(m_v1Prefix, {});
        auto item = prior.tryPop();
        if (input == Input::PrefixErrorItem) {
            item = {Kind::Error};
            item.error = {AVERROR_INVALIDDATA, playback::V1ErrorStage::Receive, true};
        } else {
            auto *f = item.frame.frame.get();
            f->pts = f->best_effort_timestamp = input == Input::PrefixMissingPts
                ? AV_NOPTS_VALUE : m_lastFrameTimestamp;
        }
        m_v1Prefix.append(m_v1Key, std::move(item));
        while (prior.size()) m_v1Prefix.append(m_v1Key, prior.tryPop());
        if (prior.hasTerminal()) m_v1Prefix.latch(m_v1Key, prior.tryPop());
        break;
    }
    case Input::Lookahead:
        if (!head || m_lookahead) return false;
        m_lookahead = av_frame_clone(head->frame.frame.get());
        return m_lookahead != nullptr;
    case Input::Draining: m_v1Pump.drainAccepted = true; break;
    case Input::MissingIndex: m_missingIndex = true; break;
    case Input::RoundedAnchor:
        m_testNextSync = m_watermark.sourceUs + m_frameDurationUs + 1;
        break;
    case Input::SuppressNextWarm: m_skipWarm = true; break;
    case Input::DelayFirstReady: m_holdReady = true; break;
    case Input::ReleaseFirstReady: break; // handled before the ownership check
    case Input::FormatDiscontinuity:
        discardSeed();
        if (alive) invalidateHistory();
        break;
    case Input::DecoderReset:
    case Input::StreamChange:
    case Input::DeviceRebind:
    case Input::ProxyReplacement:
        // A single-stream fixture uses a full source reopen for these
        // transitions, including decoder, stream and binding teardown.
        loadFile(QString(m_loadedFilePath));
        break;
    case Input::ContentRevision: applyPlaybackQualityChanged(); break;
    case Input::ExhaustGeneration:
        m_asyncGen = UINT64_MAX;
        return beginAsync(0, true);
    case Input::DisableAsync:
        asyncBarrier();
        if (!alive) break;
        m_asyncEnabled = false;
        invalidateHistory();
        break;
    case Input::SyntheticPool: m_syntheticPool = true; break;
    case Input::PoolExhaustion: m_exhaustPool = true; break;
    }
    return true;
}

bool VideoPlayer::setNearFrameScriptTimingForTest(AVRational base, std::int64_t start)
{
    if (asyncSeekBusy() || m_v1Epoch || base.num <= 0 || base.den <= 0) return false;
    m_scriptTiming.emplace(base, start);
    snapshotV1Stream();
    return true;
}

VideoPlayer::NearFrameReason VideoPlayer::insertNearFrameForTest(qint64 us, const AVFrame *frame)
{
    auto t = resolveAsync(us, true);
    if (!t || !frame) return Reason::Admission;
    double delta;
    const auto time = nextV1Timing(frame, {0, AV_NOPTS_VALUE, 0}, delta);
    return remember(*t, frame, time, m_v1Options.nearFrameSentinel && frame->buf[0]
        ? m_v1Options.nearFrameSentinel(frame) : 0, true);
}

void VideoPlayer::seekPreciseUsForTest(qint64 us)
{
    seekPreciseUs(us);
}

void VideoPlayer::forceNextSeekCanonicalForTest()
{
    m_forceCanonical = true;
}

bool VideoPlayer::deliverAsyncSeekForTest(std::uint64_t generation, int stage)
{
    return deliverAsync(generation, stage);
}

void VideoPlayer::traceDraw(SeekEvent event)
{
    if (!m_glPreview || !m_v1Options.observeAsyncSeek) return;
    // Hardware seeks arm before displayD3D11Frame advances its generation.
    // An incidental paint of the old texture must not consume the callback.
    m_glPreview->m_videoDrawGeneration = m_glPreview->m_displayGeneration + (event.hardware ? 1 : 0);
    m_glPreview->m_onVideoDraw = [observe = m_v1Options.observeAsyncSeek, event]() mutable {
        event.point = SeekPoint::Draw;
        event.timeNs = SeekJob::now();
        observe(event);
    };
}

bool VideoPlayer::deliverAsync(std::uint64_t generation, int stage)
{
    if (!m_job || m_delivering || m_asyncCommitted || generation != m_asyncGen
        || (stage != 1 && stage != 2)) return false;
    const auto job = m_job;
    const auto &t = job->target;
    QPointer<VideoPlayer> alive(this);
    // A canonical 5B delivery can render a changed preview stack between
    // stages. A fast selection must retain its original proof throughout.
    auto expectedSerial = m_serial;
    auto deliveryEpoch = job->local || job->forwardRequest ? t.epoch : m_contentEpoch;
    auto current = [&] {
        return alive && m_job == job && expectedSerial == m_serial && job->perf.requestId == m_seekRequestId
            && deliveryEpoch == m_contentEpoch && m_asyncGen == generation && !job->token.discardRequested()
            && t.decoder == m_v1Key.decoderInstance && t.stream == m_videoStreamIndex
            && t.file == m_loadedFilePath && t.mapping == m_mapping
            && !seekFault(SeekFault::MappingIdentity) && !seekFault(SeekFault::DecoderIdentity);
    };
    // Drop this delivery. With `retry`, rearm the request and its play intent
    // as a new canonical generation; otherwise release the intent, since a
    // leftover m_asyncPlay would make every later play() return early.
    const auto discard = [&](bool retry) {
        if (!retry || generation != m_asyncGen || job->perf.requestId != m_seekRequestId
            || t.mapping != m_mapping || t.decoder != m_v1Key.decoderInstance
            || t.stream != m_videoStreamIndex || t.file != m_loadedFilePath) {
            const auto owner = m_asyncGen;
            revokeAsync();
            if (alive && m_asyncGen == owner && m_asyncPlay) invalidatePlayStart();
            return;
        }
        const auto intent = m_startGeneration;
        const bool play = std::exchange(m_asyncPlay, false);
        const bool canonical = std::exchange(m_forceCanonical, t.precise);
        // A request made by an observer replaces this one and its intent.
        if (!beginAsync(t.request, t.precise)) return;
        m_forceCanonical |= canonical;
        const auto request = m_asyncGen;
        // A second discard goes to the synchronous seek, which has no epoch
        // check, so callbacks that keep changing content cannot loop here.
        if (job->reissued && m_target) {
            m_target.reset();
            discardSeed();
            if (!alive || m_asyncGen != request) return;
        }
        m_pendingSeekMs = sliderPositionForUs(t.request);
        m_pendingSubMs = int(t.request % 1000);
        m_pendingSeekPrecise = t.precise;
        // A pause from an observer above has withdrawn the intent.
        if (m_startGeneration == intent) m_asyncPlay = play;
        m_returnedNs = SeekJob::now();
        // Deferred so that no delivery stack enters a dispatch or a seek.
        QTimer::singleShot(0, this, [this, generation = m_asyncGen, mapping = m_mapping] {
            if (generation != m_asyncGen || m_pendingSeekMs < 0) return;
            QPointer<VideoPlayer> alive(this);
            if (mapping != m_mapping) {
                m_target.reset();
                m_pendingSeekMs = -1;
                if (m_asyncPlay) invalidatePlayStart();
                return;
            }
            if (m_target && m_target->epoch != m_contentEpoch) {
                m_target = resolveAsync(m_target->request, m_target->precise);
                if (!m_target) discardSeed();
                if (!alive) return;
            }
            performPendingSeek();
            if (alive && m_job && generation == m_asyncGen) m_job->reissued = true;
        });
    };
    if (!current()) {
        discard(deliveryEpoch != m_contentEpoch);
        return false;
    }
    if (stage == 2) {
        bool head;
        std::unique_ptr<SeekJob::Result> obsolete;
        {
            std::lock_guard lock(job->mutex);
            // Explicit final delivery supersedes a still queued preview.
            if (job->options.manualSeekDelivery && job->stages[1])
                obsolete = std::move(job->stages[0]);
            head = bool(job->stages[0]);
        }
        if (obsolete) {
            obsolete->event.point = SeekPoint::Drop;
            job->trace(obsolete->event);
            obsolete.reset();
            if (!current()) return false;
        }
        if (head) {
            deliverAsync(generation, 1);
            if (!alive) return false;
            expectedSerial = m_serial;
            if (!current()) return false;
        }
    }
    std::unique_ptr<SeekJob::Result> r;
    job->mailbox([&] { r = std::move(job->stages[stage-1]); });
    if (!r || !current()) return false;
    auto e = r->event;
    if (e.cursor.cursorRevision != job->revision || r->perf.requestId != m_seekRequestId) {
        e.point = SeekPoint::Drop;
        job->trace(e);
        return false;
    }
    m_delivering = true;
    m_inDelivery = &r->image;
    m_deliveryRef = &r->ref;
    auto cleanup = qScopeGuard([&] {
        if (!alive) return;
        m_presentTarget = nullptr;
        m_delivering = false;
        m_inDelivery = nullptr;
        m_deliveryRef = nullptr;
        if (m_job == job && (deliveryEpoch != m_contentEpoch || expectedSerial != m_serial)) {
            discard(deliveryEpoch != m_contentEpoch);
            return;
        }
        if (!job->local && m_job == job && m_asyncCommitted) {
            if (m_asyncPlay || m_playing) waitFirstReady();
            else completeAsync();
        }
    });
    const V1Lease lease(this);
    const auto began = SeekJob::now();
    auto &sample = r->perf;
    auto failure = [&](int code, bool fatal) {
        if (stage == 1 || !current()) return;
        if (job->local) {
            job->localFailed = true;
            return;
        }
        m_v1Key.cursorRevision = job->revision.load();
        m_asyncDirty |= job->moved.load() || job->retired;
        if (fatal || m_asyncDeviceFailed) invalidateHistory();
        if (!alive) return;
        m_v1Invalid = fatal;
        job->cancel();
        m_satisfied.reset();
        discardSeed();
        if (!alive || m_job != job) return;
        av_frame_free(&m_lookahead);
        e.code = code;
        e.point = SeekPoint::Failed;
        job->trace(e);
        if (!alive || m_job != job) return;
        sample.result = QStringLiteral("failed");
        sample.failureCode = code;
        sample.keySubmitNs = m_keySubmitNs;
        sample.totalNs = SeekJob::now() - job->dispatchNs;
        m_lastSeekPerf = sample;
        if (fatal) {
            reportV1Error({code, e.errorStage, false});
            if (!alive) return;
            if (m_mixer) {
                seekTrace(SeekPoint::MixerStop);
                if (!alive) return;
                m_mixer->stop();
                if (!alive) return;
            }
        }
        if (fatal || m_playing || m_asyncPlay) pause();
        if (!alive || m_job != job) return;
        std::shared_ptr<void> released; // Runs an observer, so it goes last.
        const bool provisional = m_displayEvent.stage == 1 && m_displayEvent.generation == generation;
        if (provisional && m_backupFrame.frame && m_backupTarget && !m_asyncDeviceFailed) {
            m_presentTarget = &*m_backupTarget;
            auto restored = m_backupEvent;
            restored.identity = SeekJob::identity(m_backupFrame.frame.get());
            if (submitInteropFrame(m_backupFrame.frame.get(), m_backupTarget->timeline,
                                   m_backupTarget->source, true, &restored)) {
                m_displayFrame = std::move(m_backupFrame);
                released = std::move(m_displayRef);
                m_displayTarget = m_backupTarget;
                restored.serial = ++m_serial;
                m_displayEvent = restored;
            }
            m_presentTarget = nullptr;
        } else if (provisional && !m_backupImage.isNull()) {
            m_displayTarget = m_backupTarget;
            m_presentTarget = nullptr;
            m_displayFrame = {};
            released = std::move(m_displayRef);
            m_rawFrameStale = m_frameCompositedStale = false;
            m_currentFrameImage = m_backupImage;
            m_lastV1RawFrame = m_backupRaw;
            m_lastSourceFrame = m_backupSource;
            m_lastSourceFrameHasBakedText = m_backupText;
            m_lastSourceFrameV1StabBaked = m_backupStab;
            m_displayEvent = {SeekPoint::Submit};
            m_displayEvent.serial = ++m_serial;
            presentDisplay(m_currentFrameImage, sequenceActive() ? m_timelinePositionUs : m_currentPositionUs,
                           {}, m_backupStab);
        }
        if (alive && m_job == job) m_job.reset();
    };
    if (!r->image.frame) {
        failure(e.code, r->fatal);
        return true;
    }
    if (stage == 2) {
        const int status = seekFault(SeekFault::DeviceStatus).value_or(
            playback::D3D11Nv12Blitter::deviceStatus(sharedD3D11Device()));
        if (status < 0) {
            sample.failureOperation = QStringLiteral("device");
            m_asyncDeviceFailed = m_interopRejectedForDecoder = true;
            failure(status, false);
            return true;
        }
    }
    if (stage == 2 && m_displayEvent.stage == 1 && m_displayEvent.hardware
        && m_displayEvent.generation == generation) {
        SeekRelay::drawPending(m_glPreview);
        if (!current()) return true;
    }
    e.point = SeekPoint::BeforeSubmit;
    job->trace(e);
    if (!current()) return true;
    if (m_useGL && m_glPreview) {
        emit aboutToDisplayGlFrame(t.timeline);
        if (!current()) return true;
    }
    // A newly introduced temporal effect needs a decoder-dependent redraw.
    // Defer legacy work so no delivery stack enters seekInternal.
    if ((job->local || t.entry >= 0 || e.nearRoute == Route::Forward)
        && !resolveAsync(t.timeline, t.precise)) {
        discard(true);
        return true;
    }
    if (!current()) return true;
    if (stage == 1 && m_displayEvent.stage != 1) {
        m_backupTarget = m_displayTarget;
        m_backupEvent = m_displayEvent;
        m_backupFrame = {};
        if (m_rawFrameStale && m_displayFrame.frame && m_backupTarget
            && seekFault(SeekFault::RetainCommittedDisplay).value_or(1))
            m_backupFrame.frame.reset(playback::D3D11Nv12Blitter::copyForRestore(m_displayFrame.frame.get()));
        m_backupImage = seekFault(SeekFault::RetainCommittedDisplay).value_or(1)
            ? m_currentFrameImage : QImage{};
        m_backupSource = m_lastSourceFrame;
        m_backupRaw = m_lastV1RawFrame;
        m_backupText = m_lastSourceFrameHasBakedText;
        m_backupStab = m_lastSourceFrameV1StabBaked;
    }
    auto *frame = r->image.frame.get();
    const bool changedSize = m_v1Width > 0 && m_v1Height > 0
        && (m_v1Width != frame->width || m_v1Height != frame->height);
    if (job->local && changedSize) {
        job->localFailed = true;
        return true;
    }
    m_presentTarget = &t;
    e.serial = m_serial + 1;
    const auto commit = [&] {
        m_asyncCommitted = true;
        m_asyncDirty = m_cacheDirty = e.nearRoute == Route::Cache;
        m_v1Key = e.cursor;
        m_v1Current = {frame->width, frame->height, e.sentinel, 0};
        m_v1Width = frame->width;
        m_v1Height = frame->height;
        av_frame_unref(m_frame);
        av_frame_move_ref(m_frame, frame);
        if (e.hardware) m_displayFrame = {};
        m_v1Read = playback::V1PollKind::Frame;
        m_v1Eof = m_v1Reported = false;
        m_deliveredPtsUs = r->timing.sourceUs;
        m_lastDecodedFramePtsUs = e.ptsUs;
        m_lastFrameTimestamp = r->timing.timestamp;
        m_ptsPeriodNs = r->timing.periodNs;
        m_lastRawFrameDurationNs = m_deadline.validatedFrameDurationNs(r->timing.durationNs);
        m_monotonicEntry = -1;
        m_currentPositionUs = t.source;
        m_timelinePositionUs = t.timeline;
        if (t.entry >= 0) {
            if (m_activeEntry != t.entry) {
                m_unreachedSyncUs = m_lastWindowSyncPlayheadUs = -1;
                m_lastWindowSyncEntry = -1;
            }
            m_activeEntry = t.entry;
            const auto &entry = m_sequence[t.entry];
            if (m_glPreview) m_glPreview->setVideoSourceTransform(entry.videoScale, entry.videoDx, entry.videoDy);
            setCompositeBakedModeForDisplay(false);
        }
        m_committedSerial = m_serial;
        m_satisfied = t;
        m_backupFrame = {};
        m_backupTarget.reset();
        m_backupRaw = m_backupImage = m_backupSource = {};
    };
    if (e.hardware) {
        bool submitted = false;
        if (e.ptsUs != AV_NOPTS_VALUE && !seekFault(SeekFault::InteropVeto)) {
            using Fault = GLPreview::InteropFault;
            m_glPreview->m_seekFault = seekFault(SeekFault::InteropSetup) ? Fault::Setup
                : seekFault(SeekFault::InteropRegister) ? Fault::Register
                : seekFault(SeekFault::InteropBlit) ? Fault::Blit : Fault::None;
            traceDraw(e);
            submitted = submitInteropFrame(frame, t.timeline, t.source, true, &e);
            if (!alive) return true;
            m_glPreview->m_seekFault = Fault::None;
            const bool valid = current();
            if (!submitted || !valid) m_glPreview->m_onVideoDraw = {};
            if (!valid) return true;
        }
        if (!submitted) {
            // The fallback queues behind this worker and cannot submit yet.
            if (stage == 2) job->releaseWarmPrefix();
            e.point = SeekPoint::Veto;
            job->trace(e);
            if (!current()) return true;
            if (stage == 2) {
                m_inDelivery = nullptr;
                m_deliveryRef = nullptr;
                auto payload = std::shared_ptr<SeekJob::Result>(std::move(r));
                if (!m_v1Worker->submit([job, payload] { job->fallback(payload); }))
                    failure(AVERROR_EXTERNAL, false);
            }
            return true;
        }
        e.point = SeekPoint::Blit;
        job->trace(e);
        if (!current()) return true;
        sample.interopUsed = true;
        sample.route = QStringLiteral("d3d11");
    } else {
        const auto imageStart = SeekJob::now();
        auto *sw = seekFault(SeekFault::EnsureSwFrame) ? nullptr : ensureSwFrame(frame);
        if (!alive) return true;
        auto raw = sw && !seekFault(SeekFault::FrameToImage) ? seekFrameToImage(sw) : QImage{};
        const auto presentError = seekFault(SeekFault::Present);
        if (raw.isNull() || presentError) {
            sample.failureOperation = !sw ? QStringLiteral("ensureSwFrame")
                : raw.isNull() ? QStringLiteral("frameToImage") : QStringLiteral("present");
            const int code = !sw ? seekFault(SeekFault::EnsureSwFrame).value_or(0)
                : raw.isNull() ? seekFault(SeekFault::FrameToImage).value_or(0) : presentError.value_or(0);
            failure(code < 0 ? code : 0, false);
            return true;
        }
        sample.imageNs = SeekJob::now() - imageStart;
        ++sample.conversions;
        e.point = SeekPoint::Conversion;
        job->trace(e);
        if (!current()) return true;
        auto image = raw;
        if (t.entry >= 0)
            image = preparePreviewClipFrame(raw, m_sequence[t.entry], t.entry, t.source / 1e6,
                                            QSize(sw->width, sw->height), t.timeline);
        if (!current()) return true;
        if (image.isNull()) { failure(0, false); return true; }
        if (job->local || e.nearRoute == Route::Forward) {
            const auto verified = resolveAsync(t.timeline, t.precise);
            if (!current()) return true;
            if (!verified || !verified->sameClip(t) || verified->source != t.source
                || (e.nearRoute == Route::Cache &&
                    (cached(t) == m_history.end() ||
                     (seekFault(SeekFault::PoolHeadroom).value_or(m_hwReserve) >= 5
                      && interopEligible(t.timeline, true, true, nullptr, &t))))) {
                if (job->local) job->localFailed = true;
                else discard(true);
                return true;
            }
        }
        if (job->local) {
            // After this point the local selection owns the display. Publish
            // cursor, provenance and position together before any callbacks.
            m_displayFrame = {};
            auto released = std::move(m_displayRef);
            m_displayTarget = t;
            expectedSerial = m_serial = e.serial;
            m_displayEvent = e;
            commit();
            m_relay->preview = {};
            if (e.nearRoute == Route::Cache) {
                discardSeed();
            } else {
                std::array<SeekEvent, 8> popped{};
                for (std::size_t i = 0; i < job->consume; ++i) {
                    auto item = m_v1Prefix.tryPop();
                    auto& pop = popped[i];
                    pop = e;
                    pop.point = SeekPoint::SeedPop;
                    pop.generation = m_seedGen;
                    pop.consumerGeneration = generation;
                    pop.sentinel = item.frame.sentinel;
                }
                for (std::size_t i = 0; i < job->consume; ++i) {
                    job->trace(popped[i]);
                    if (!current()) return true;
                }
            }
            released.reset();
            if (!current()) return true;
        }
        m_lastV1RawFrame = raw;
        m_lastFrameOdtApplied = m_lastFrameTransitionsApplied = false;
        displaySeekFrameConformed(image, t.timeline, t.entry >= 0 ? SeekDisplayMode::Timeline
                                                                  : SeekDisplayMode::Default, DisplayPurpose::Seek);
        if (!current()) return true;
        sample.route = QStringLiteral("cpu");
    }
    // Publish the surface with its serial. A synchronous Submit observer
    // can request pixels before the final cursor commit moves it to m_frame.
    m_displayFrame = {};
    if (e.hardware) m_displayFrame = std::move(r->image);
    auto released = std::exchange(m_displayRef, std::move(r->ref));
    e.point = SeekPoint::Submit;
    e.timeNs = SeekJob::now();
    if (!job->local) expectedSerial = e.serial = ++m_serial;
    m_displayEvent = e;
    m_displayTarget = t;
    if (stage == 2 && !job->local) job->releaseWarmPrefix();
    if (!e.hardware) traceDraw(e);
    released.reset();
    if (!current()) return true;
    job->trace(e);
    if (!current()) return true;
    m_presentTarget = nullptr;
    if (stage == 1) {
        m_keySubmitNs = e.timeNs;
        if (!e.hardware) emit frameComposited(m_currentFrameImage);
        return true;
    }
    if (job->done) {
        sample.warmNs = job->warmNs;
        sample.warmTransfers = job->warmTransfers;
    }
    switch (e.nearRoute) {
    case Route::Cache: sample.route = QStringLiteral("near-cache"); break;
    case Route::Prefix: sample.route = QStringLiteral("prefix"); break;
    case Route::Forward: sample.route = QStringLiteral("forward"); break;
    default: break;
    }
    sample.keySubmitNs = m_keySubmitNs;
    sample.finalSubmitNs = e.timeNs;
    sample.displayNs = e.timeNs - began;
    sample.decodedUs = e.ptsUs;
    sample.totalNs = e.timeNs - job->dispatchNs;
    sample.result = QStringLiteral("ok");
    if (!job->local) commit();
    if (t.precise) m_avSync.resetGuard(v1Now());
    if (t.entry >= 0 && m_mixer) {
        e.point = SeekPoint::MixerSeek;
        e.positionUs = t.timeline;
        job->trace(e);
        if (!current()) return true;
        m_mixer->seekTo(t.timeline, t.precise ? AudioMixer::SeekKind::Committed : AudioMixer::SeekKind::Scrub);
        if (!current()) return true;
    }
    m_postSeekResyncRequested = true;
    m_qualityPolicy.reset();
    m_adaptiveCanvasDivisor = 1;
    m_adaptiveQualityTier = 0;
    m_lastTickRenderMs = 0;
    updatePlayButton();
    if (!e.hardware) {
        e.point = SeekPoint::FrameSignal;
        job->trace(e);
        if (!current()) return true;
        emit frameComposited(m_currentFrameImage);
    }
    if (!current()) return true;
    e.point = SeekPoint::PositionPublish;
    e.positionUs = t.timeline;
    job->trace(e);
    if (!current()) return true;
    publishPosition(t.timeline, t.entry >= 0 ? m_sequenceDurationUs : m_durationUs);
    if (!current()) return true;
    if (changedSize) {
        invalidateHistory();
        if (!alive) return true;
        deliveryEpoch = m_contentEpoch;
    }
    if (e.nearRoute == Route::Cache) {
        auto hit = cached(t);
        if (hit != m_history.end()) {
            m_history.splice(m_history.end(), m_history, hit);
            ++m_nearStats.hits;
            cacheEvent(SeekPoint::CacheHit, t.source);
        }
    } else if (t.precise && !e.hardware && t.epoch == m_contentEpoch) {
        remember(t, m_frame, r->timing, e.sentinel, r->proven && !sample.eofRetry);
    }
    if (!current()) return true;
    m_lastSeekPerf = sample;
    if (qgetenv("VEDITOR_SEEK_PERF_LOG") == "1") logSeek(sample);
    return true;
}

bool VideoPlayer::recoverAsync()
{
    if (!m_asyncDirty) return !m_v1Invalid;
    if (m_v1Invalid || !m_codecCtx || asyncSeekBusy() || m_recoveringCache) return false;
    QPointer<VideoPlayer> alive(this);
    const auto request = m_asyncGen;
    const auto decoder = m_v1Key.decoderInstance;
    // A new request or decoder takes the cursor over. It does not inherit the
    // failure handling below.
    const auto superseded = [&] {
        return !alive || m_asyncGen != request || m_v1Key.decoderInstance != decoder;
    };
    const auto anchor = m_currentPositionUs;
    const auto until = m_lastDecodedFramePtsUs >= 0 ? m_lastDecodedFramePtsUs : anchor;
    const bool strict = m_cacheDirty;
    m_recoveringCache = strict;
    const auto finish = qScopeGuard([self = QPointer<VideoPlayer>(this)] {
        if (self) self->m_recoveringCache = false;
    });
    if (!seekV1(streamTimestampForPosition(anchor), false, nullptr) || superseded()) return false;
    m_v1Pump.download = true;
    std::optional<SeekJob> transport;
    QMetaObject::Connection watch;
    if (strict && m_v1Options.observeAsyncSeek) {
        auto& observer = transport.emplace();
        observer.options = m_v1Options;
        observer.id.cursor = m_v1Key;
        observer.instrument(m_v1Pump);
        // The entry hook answers from this token after running the observer.
        watch = connect(this, &QObject::destroyed, [&observer] { observer.token.revoke(); });
    }
    const auto detach = qScopeGuard([self = QPointer<VideoPlayer>(this), &transport, &watch] {
        disconnect(watch);
        if (!self || !transport) return;
        self->m_v1Pump.entering = {};
        self->m_v1Pump.exited = {};
        self->m_v1Pump.transferLease = {};
        self->m_v1Pump.transferFrame = self->m_v1Options.transferFrame;
    });
    for (;;) {
        auto item = pollV1(false, strict);
        if (superseded()) return false;
        const auto *f = item.frame.frame.get();
        if (!f) break;
        const auto ts = f->best_effort_timestamp != AV_NOPTS_VALUE ? f->best_effort_timestamp : f->pts;
        if (ts == AV_NOPTS_VALUE) {
            if (strict) break;
            return true;
        }
        const auto pts = positionFromStreamTimestamp(ts);
        if (pts < until) continue;
        if (strict && pts != until) break;
        m_asyncDirty = m_cacheDirty = false;
        return true;
    }
    m_v1Invalid = true;
    invalidateHistory();
    if (!alive) return false;
    pause();
    if (alive && m_mixer) m_mixer->stop();
    return false;
}

bool VideoPlayer::seekV1(int64_t timestamp, bool tail, SeekPerfSample *sample)
{
    QPointer<VideoPlayer> alive(this);
    // Callbacks run between the FFmpeg calls and can also replace the decoder.
    const auto decoder = m_v1Key.decoderInstance;
    const auto lost = [&] { return !alive || m_v1Key.decoderInstance != decoder; };
    if (m_v1Enabled) {
        discardV1();
        if (lost()) return false;
        ++m_v1Key.cursorRevision;
    }
    SeekEvent op{SeekPoint::EnterCall, SeekOp::Seek};
    op.cursor = m_v1Key;
    op.positionUs = positionFromStreamTimestamp(timestamp);
    auto trace = [&](SeekPoint point, int code = 0) {
        op.point = point;
        op.code = code;
        const auto observe = m_v1Options.observeAsyncSeek;
        if (observe) observe(op);
        return !lost();
    };
    auto event = v1Event(V1TestPoint::BeforeSeek);
    event.tailSeek = tail;
    observeV1(event);
    if (lost()) return false;
    int rc;
    if (sample) {
        ++sample->seekCalls;
        sample->eofRetry |= tail;
    }
    {
        SeekStage stage(sample, &SeekPerfSample::seekNs);
        if (!trace(SeekPoint::EnterCall)) return false;
        clearInterruptedAvio(m_formatCtx);
        rc = m_v1Enabled && m_v1Options.seekFrame
            ? m_v1Options.seekFrame(m_formatCtx, m_videoStreamIndex, timestamp, AVSEEK_FLAG_BACKWARD)
            : av_seek_frame(m_formatCtx, m_videoStreamIndex, timestamp, AVSEEK_FLAG_BACKWARD);
    }
    if (!trace(SeekPoint::ExitCall, rc)) return false;
    if (rc < 0) {
        if (m_v1Enabled) {
            m_v1Invalid = true;
            invalidateHistory();
            if (!alive) return false;
            event.point = V1TestPoint::SeekFailed;
            event.resultCode = rc;
            observeV1(event);
            if (!alive) return false;
            qWarning() << "V1 seek failed" << (tail ? "tail" : "initial") << rc;
            pause();
            if (!alive) return false;
            --m_pauses; // Not a caller's pause: a file switch may keep playing.
            if (m_mixer) {
                observeV1(v1Event(V1TestPoint::MixerStop));
                if (!alive) return false;
                m_mixer->stop();
            }
        }
        return false;
    }
    av_frame_free(&m_lookahead);
    observeV1(v1Event(V1TestPoint::BeforeFlush));
    if (lost()) return false;
    op.operation = SeekOp::Flush;
    if (!trace(SeekPoint::EnterCall)) return false;
    if (m_v1Options.flushBuffers) rc = m_v1Options.flushBuffers(m_codecCtx);
    else avcodec_flush_buffers(m_codecCtx);
    rc = seekFault(SeekFault::Flush).value_or(rc);
    if (!trace(SeekPoint::ExitCall, rc)) return false;
    if (rc < 0) {
        reportV1Error({rc, playback::V1ErrorStage::Flush, false});
        if (!alive) return false;
        m_v1Invalid = true;
        invalidateHistory();
        if (!alive) return false;
        pause();
        if (!alive) return false;
        --m_pauses;
        if (m_mixer) m_mixer->stop();
        return false;
    }
    resetV1Cursor(false);
    if (!trace(SeekPoint::ResetCursor)) return false;
    m_v1Pump.download = false;
    return true;
}

VideoPlayer::VideoPlayer(QWidget *parent)
    : VideoPlayer(parent, V1TestOptions{})
{}

VideoPlayer::VideoPlayer(QWidget *parent, const V1TestOptions& options)
    : QWidget(parent)
    , m_v1Options(options)
    , m_v1Enabled(!playback::legacySelftest && qgetenv("VEDITOR_V1_ASYNC_DECODE") != "0")
    , m_v1Worker(std::make_unique<playback::V1DecodePrefetcher>(options.capacity, options.workerRetry))
    , m_gpuEffectsEnabled(QSettings("VSimpleEditor", "Preferences")
                              .value("gpuEffectsEnabled", true).toBool())
{
    if (options.uiRetryMs < 1 || options.uiRetryMs > 5)
        throw std::invalid_argument("Invalid V1 UI retry delay");
    m_asyncEnabled = qgetenv("VEDITOR_ASYNC_SEEK") != "0" && !playback::legacyAsyncSeekSelftest
        && (!options.manualTimers || options.asyncSeekOptIn);
    m_asyncGen = options.initialAsyncSeekGeneration;
    m_relay = std::make_unique<SeekRelay>();
    m_relay->wake = [this] { asyncWake(); };
    m_v1Worker->setObserver(options.observe);
    if (options.observeAsyncSeek) {
        m_v1Worker->setQueueObserver([observe = options.observeAsyncSeek](
            auto epoch, auto cursor, auto acquired, auto releasing) {
            SeekEvent e{SeekPoint::QueueLock};
            e.epoch = epoch;
            e.cursor = cursor;
            e.timeNs = acquired;
            e.lockHeld = true;
            observe(e);
            e.timeNs = releasing;
            e.lockHeld = false;
            e.code = 1;
            observe(e);
        });
    }
    qInfo() << "VideoPlayer::ctor";
    setupUI();
    if (options.observeAsyncSeek) {
        m_glPreview->m_interopEvent = [observe = options.observeAsyncSeek](GLPreview::InteropEvent event) {
            using Event = GLPreview::InteropEvent;
            observe(SeekEvent{event == Event::Open ? SeekPoint::DeviceOpen
                : event == Event::Close ? SeekPoint::DeviceClose
                : event == Event::Register ? SeekPoint::Register : SeekPoint::Unregister});
        };
    }
    if (qgetenv("VEDITOR_PERF_HUD") == "1") {
        m_stats = std::make_unique<playback::PlaybackStatsTracker>();
        m_glPreview->enablePerfHud();
        connect(m_glPreview, &GLPreview::playbackPresented,
                this, &VideoPlayer::recordPerfPresentation);
        resetPerfSession();
    }
    m_playbackTimer = new QTimer(this);
    m_playbackTimer->setSingleShot(true);
    // PreciseTimer keeps the actual fire interval close to the requested
    // value; default CoarseTimer on Windows snaps to 16 ms steps which
    // capped multi-track playback at ~30 fps even when each tick fits
    // inside an 8 ms budget.
    m_playbackTimer->setTimerType(Qt::PreciseTimer);
    // Same-thread direct delivery. QTimer rejects stopped/replaced timer IDs.
    connect(m_playbackTimer, &QTimer::timeout, this, [this] {
        playbackTimeout(m_v1Ticket);
    });

    m_seekTimer = new QTimer(this);
    m_seekTimer->setSingleShot(true);
    m_seekTimer->setInterval(15);
    connect(m_seekTimer, &QTimer::timeout, this, &VideoPlayer::performPendingSeek);

    m_mixer = new AudioMixer(this);
    connect(m_mixer, &AudioMixer::decoderError, this,
            [](const QString &msg) { qWarning() << "AudioMixer:" << msg; });

    // ADAPTIVE-1: 既定 ON。VEDITOR_ADAPTIVE_PREVIEW_DISABLE=1 で完全バイパス
    // (scaleFactor 強制 1.0 + キャッシュ無効) → 従来挙動とビット同一。
    m_adaptivePreviewEnabled =
        qEnvironmentVariableIntValue("VEDITOR_ADAPTIVE_PREVIEW_DISABLE") == 0;
}

VideoPlayer::~VideoPlayer()
{
    m_v1Exclusive = true;
    m_playbackTimer->stop();
    m_seekTimer->stop();
    discardV1();
    invalidateHistory();
    m_v1Worker.reset();
    m_relay.reset();
    invalidatePlayStart();
    qInfo() << "VideoPlayer::dtor";
    // Stop any in-flight timers before decoder teardown so a queued
    // handlePlaybackTick doesn't fire on a half-destroyed object.
    if (m_playbackTimer) m_playbackTimer->stop();
    if (m_seekTimer)     m_seekTimer->stop();
    // US-WIRE-3: clean up region picker overlay if active
    if (m_regionPickerOverlay) {
        m_regionPickerOverlay->deleteLater();
        m_regionPickerOverlay = nullptr;
    }
    if (m_wbEyedropperOverlay) {
        m_wbEyedropperOverlay->deleteLater();
        m_wbEyedropperOverlay = nullptr;
    }
    // resetDecoder() はクリップ切り替え用の関数で、末尾で UI (シークバー/再生ボタン/
    // 位置表示) を更新し positionChanged 系のシグナルも走る。破棄中にそれを行うと、
    // 既に畳まれ始めた子ウィジェットやシグナル接続先を触って 0xC0000005 になる
    // (mainwindow-lifecycle / precompose-e2e / light3d が全て破棄時に落ちていた原因)。
    // 破棄中は UI 更新を抑止し、リソース解放だけを行わせる。
    m_suppressUiUpdates = true;
    // NOTE: ここで m_mixer->shutdown() を先行呼び出しする案を試したが、実測で
    // 明確に退行した (light3d が 15/15 失敗 = 100%、mainwindow-lifecycle も
    // 30回中22回失敗へ悪化)。AudioMixer の停止は ~AudioMixer 側の teardown に
    // 任せる。破棄時の残存クラッシュは別経路にあるため、ここでの先行停止では直らない。
    resetDecoder();
    // Tear down V2+ decoder pool after the legacy V1 decoder is gone, then
    // release the shared HW device context. The pool decoders only hold
    // av_buffer_ref'd handles to m_sharedPoolHwDeviceCtx, so freeing them
    // first decrements the refcount to 1 (held by VideoPlayer itself).
    clearAllPoolDecoders();
    if (m_glPreview) {
        m_glPreview->setSharedD3D11Device(nullptr);
    }
    if (m_sharedPoolHwDeviceCtx)
        av_buffer_unref(&m_sharedPoolHwDeviceCtx);
    m_sharedPoolHwPixFmt = AV_PIX_FMT_NONE;
    // Final release of the V1 HW device context (resetDecoder no longer
    // touches it so it survives clip switches; release at process exit).
    if (m_hwDeviceCtx)
        av_buffer_unref(&m_hwDeviceCtx);

}

void VideoPlayer::setupUI()
{
    auto *layout = new QVBoxLayout(this);

    auto *displayStack = new QStackedWidget(this);
    displayStack->setObjectName(QStringLiteral("videoDisplayStack"));

    m_videoDisplay = new QLabel(this);
    m_videoDisplay->setAlignment(Qt::AlignCenter);
    // Soft minimum kept small so the preview can be shrunk to give the
    // timeline more vertical room; setCanvasSize tightens this once a clip
    // is loaded.
    m_videoDisplay->setMinimumSize(240, 135);
    m_videoDisplay->setText("Drop a video file or use File > Open");
    m_videoDisplay->setStyleSheet("background-color: #1a1a1a; color: #888; font-size: 16px;");

    m_glPreview = new GLPreview(this);
    connect(m_glPreview, &GLPreview::interopRefreshRequested, this, [this] {
        refreshDisplayedFrame();
    });
    m_glPreview->setMinimumSize(240, 135);
    // PV-B: プレビュー右クリック → VideoPlayer 経由で MainWindow へ転送。
    connect(m_glPreview, &GLPreview::contextMenuRequested,
            this, &VideoPlayer::previewContextMenuRequested);
    connect(m_glPreview, &GLPreview::textRectRequested,
            this, &VideoPlayer::textRectRequested);
    connect(m_glPreview, &GLPreview::textInlineCommitted,
            this, &VideoPlayer::textInlineCommitted);
    connect(m_glPreview, &GLPreview::textOverlayEditCommitted,
            this, &VideoPlayer::textOverlayEditCommitted);
    connect(m_glPreview, &GLPreview::textOverlayEditStarted,
            this, [this](int idx) { setHiddenTextOverlayIndex(idx); });
    connect(m_glPreview, &GLPreview::textOverlayEditEnded,
            this, [this]() { setHiddenTextOverlayIndex(-1); });
    connect(m_glPreview, &GLPreview::textOverlayRectChanged,
            this, &VideoPlayer::textOverlayRectChanged);
    connect(m_glPreview, &GLPreview::videoSourceTransformChanged,
            this, [this](double scale, double dx, double dy) {
                // V3 sprint: prefer m_editTargetEntry when set (Timeline 上で
                // V2/V3 clip を選択している状態)。invalid なら m_activeEntry
                // にフォールバックして V1 編集の従来挙動を維持。
                int targetIdx = (m_editTargetEntry >= 0
                                 && m_editTargetEntry < m_sequence.size())
                                ? m_editTargetEntry
                                : m_activeEntry;
                if (targetIdx < 0 || targetIdx >= m_sequence.size())
                    return;
                const auto &entry = m_sequence[targetIdx];
                static bool loggedFirstDragEmit = false;
                if (!loggedFirstDragEmit) {
                    qInfo() << "[drag-emit] first emit since startup — m_editTargetEntry="
                            << m_editTargetEntry
                            << "m_activeEntry=" << m_activeEntry
                            << "targetIdx=" << targetIdx
                            << "entry.sourceTrack=" << (targetIdx >= 0 ? m_sequence[targetIdx].sourceTrack : -1)
                            << "entry.sourceClipIndex=" << (targetIdx >= 0 ? m_sequence[targetIdx].sourceClipIndex : -1);
                    loggedFirstDragEmit = true;
                }
                emit videoSourceTransformChanged(entry.sourceTrack, entry.sourceClipIndex,
                                                 scale, dx, dy);
            });

    displayStack->addWidget(m_videoDisplay); // index 0: software
    displayStack->addWidget(m_glPreview);    // index 1: GL
    displayStack->setCurrentIndex(m_useGL ? 1 : 0);

    layout->addWidget(displayStack, 1);

    auto *controls = new QHBoxLayout();

    m_proxyButton = new QPushButton(this);
    // Frame step: |◀ and ▶|
    m_stepBackButton = new QPushButton(QString::fromUtf8("\xE2\x8F\xAE"), this); // ⏮
    m_stepFwdButton  = new QPushButton(QString::fromUtf8("\xE2\x8F\xAD"), this); // ⏭
    // Unicode media controls: ▶ U+25B6 / ⏸ U+23F8 / ⏹ U+23F9
    // m_playButton doubles as pause: updatePlayButton() flips its glyph
    // and tooltip based on m_playing, and the click is wired to togglePlay()
    // so a single press swaps the state instead of needing two buttons.
    m_playButton = new QPushButton(this);
    m_stopButton = new QPushButton(QString::fromUtf8("\xE2\x8F\xB9"), this);
    m_seekBar = new QSlider(Qt::Horizontal, this);
    m_timeLabel = new QLabel("00:00 / 00:00", this);

    const QString mediaBtnStyle =
        "QPushButton { background-color: #444; color: #ddd; border: 1px solid #666;"
        "  border-radius: 4px; font-size: 16px; padding: 0; }"
        "QPushButton:hover { background-color: #555; }"
        "QPushButton:pressed { background-color: #666; }"
        "QPushButton:disabled { color: #777; background-color: #383838; }";
    m_playButton->setFixedSize(40, 32);
    m_stopButton->setFixedSize(40, 32);
    updatePlayButton();
    m_stopButton->setStyleSheet(mediaBtnStyle);
    m_stopButton->setToolTip(QStringLiteral("停止"));
    m_stepBackButton->setFixedSize(40, 32);
    m_stepFwdButton->setFixedSize(40, 32);
    m_stepBackButton->setStyleSheet(mediaBtnStyle);
    m_stepFwdButton->setStyleSheet(mediaBtnStyle);
    m_stepBackButton->setToolTip(QStringLiteral("1フレーム戻る (←)"));
    m_stepFwdButton->setToolTip(QStringLiteral("1フレーム進む (→)"));
    connect(m_stepBackButton, &QPushButton::clicked, this, &VideoPlayer::stepBackward);
    connect(m_stepFwdButton,  &QPushButton::clicked, this, &VideoPlayer::stepForward);

    {
        QSettings prefs("VSimpleEditor", "Preferences");
        int saved = m_v1Options.manualTimers ? 1 : prefs.value("proxyDivisor", 1).toInt();
        if (saved != 1 && saved != 2 && saved != 4 && saved != 8) saved = 1;
        m_proxyDivisor = saved;
    }
    auto proxyLabel = [](int d) {
        switch (d) {
        case 2: return QStringLiteral("1/2");
        case 4: return QStringLiteral("1/4");
        case 8: return QStringLiteral("1/8");
        default: return QStringLiteral("Full");
        }
    };
    m_proxyButton->setText(proxyLabel(m_proxyDivisor));
    m_proxyButton->setFixedSize(56, 32);
    m_proxyButton->setStyleSheet(mediaBtnStyle);
    m_proxyButton->setToolTip(QStringLiteral("プロキシ設定 (再生用プロキシ ON/OFF と プレビュー解像度)"));
    // Forward to MainWindow's proxy settings dialog so this seekbar-left
    // affordance and the toolbar's "プロキシモード切替" / "プロキシ生成..."
    // entries all drive the same configuration surface.
    connect(m_proxyButton, &QPushButton::clicked, this, &VideoPlayer::proxySettingsRequested);
    m_timeLabel->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    m_timeLabel->setAlignment(Qt::AlignCenter);
    const int timeWidth = m_timeLabel->fontMetrics().horizontalAdvance(QStringLiteral("00:00:00 / 00:00:00"));
    m_timeLabel->setMinimumWidth(qMax(136, timeWidth + 8));
    m_seekBar->setRange(0, 0);
    m_seekBar->setTracking(false);

    // Iteration 15 — preview maximize toggle button. Sits at the right end
    // of the controls row (the bottom-right of the preview area). Toggling
    // emits previewMaximizeChanged; MainWindow hides/shows the timeline
    // and its Esc shortcut routes back into setPreviewMaximized(false).
    m_maximizeButton = new QPushButton(QString::fromUtf8("\xE2\x9B\xB6"), this); // ⛶
    m_maximizeButton->setCheckable(true);
    m_maximizeButton->setFixedSize(40, 32);
    m_maximizeButton->setStyleSheet(mediaBtnStyle);
    m_maximizeButton->setToolTip(QStringLiteral("プレビュー最大化 (Esc で解除)"));
    connect(m_maximizeButton, &QPushButton::toggled,
            this, &VideoPlayer::setPreviewMaximized);

    controls->addWidget(m_proxyButton);
    controls->addWidget(m_stepBackButton);
    controls->addWidget(m_playButton);
    controls->addWidget(m_stopButton);
    controls->addWidget(m_stepFwdButton);
    controls->addWidget(m_seekBar);
    controls->addWidget(m_timeLabel);
    controls->addWidget(m_maximizeButton);

    layout->addLayout(controls);

    connect(m_playButton, &QPushButton::clicked, this, &VideoPlayer::togglePlay);
    connect(m_stopButton, &QPushButton::clicked, this, &VideoPlayer::stop);
    connect(m_seekBar, &QSlider::sliderMoved, this, [this](int pos) {
        m_lastDragMs = pos;
        previewSeek(pos);
    });
    connect(m_seekBar, &QSlider::sliderReleased, this, [this]() {
        if (m_lastDragMs >= 0)
            seek(m_lastDragMs);
    });
    connect(m_seekBar, &QSlider::valueChanged, this, [this](int value) {
        if (m_lastDragMs >= 0) {
            m_lastDragMs = -1;
            return;
        }
        if (!m_seekBar->isSliderDown())
            seek(value);
    });
}

void VideoPlayer::setProxyDivisor(int divisor)
{
    QPointer<VideoPlayer> alive(this);
    asyncBarrier();
    if (!alive) return;
    static const QSet<int> allowed = {1, 2, 4, 8};
    if (!allowed.contains(divisor) || divisor == m_proxyDivisor)
        return;
    invalidateHistory();
    if (!alive) return;
    m_proxyDivisor = divisor;
    if (m_proxyButton) {
        const QString text = (divisor == 1) ? QStringLiteral("Full")
                            : QStringLiteral("1/%1").arg(divisor);
        m_proxyButton->setText(text);
    }
    if (!m_v1Options.manualTimers)
        QSettings("VSimpleEditor", "Preferences").setValue("proxyDivisor", m_proxyDivisor);
    refreshDisplayedFrame();
}

void VideoPlayer::applyPlaybackQualityChanged()
{
    QPointer<VideoPlayer> alive(this);
    asyncBarrier();
    if (!alive) return;
    invalidateHistory();
    if (!alive) return;
    ++m_timelineRevision;
    m_frameCache.invalidateRevision(m_timelineRevision);
    refreshDisplayedFrame();
}

namespace {
bool offersD3D11(const AVCodec *codec)
{
    if (!codec) return false;
    for (int i = 0; ; ++i) {
        const auto *cfg = avcodec_get_hw_config(codec, i);
        if (!cfg) return false;
        if ((cfg->methods & AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX)
            && cfg->device_type == AV_HWDEVICE_TYPE_D3D11VA && cfg->pix_fmt == AV_PIX_FMT_D3D11)
            return true;
    }
}

// Native AV1 can open successfully and fail on the first sequence header.
// Probe this stream on this device without consuming the player's packets.
bool probeAv1Surface(AVCodecContext *ctx, const char *url, int stream)
{
    AVFormatContext *input = nullptr;
    if (!url || avformat_open_input(&input, url, nullptr, nullptr) < 0) return false;
    AVPacket *packet = av_packet_alloc();
    AVFrame *frame = av_frame_alloc();
    const auto cleanup = qScopeGuard([&] {
        av_frame_free(&frame);
        av_packet_free(&packet);
        avformat_close_input(&input);
    });
    if (!packet || !frame) return false;
    for (int i = 0; i < 256 && av_read_frame(input, packet) >= 0; ++i) {
        const bool video = packet->stream_index == stream;
        const int sent = video ? avcodec_send_packet(ctx, packet) : 0;
        av_packet_unref(packet);
        if (!video) continue;
        if (sent < 0) return false;
        const int rc = avcodec_receive_frame(ctx, frame);
        if (rc == AVERROR(EAGAIN)) continue;
        if (rc < 0 || frame->format != AV_PIX_FMT_D3D11 || !frame->data[0]
            || !frame->hw_frames_ctx || !frame->hw_frames_ctx->data) return false;
        const auto *frames = reinterpret_cast<const AVHWFramesContext *>(frame->hw_frames_ctx->data);
        return frames->sw_format == AV_PIX_FMT_NV12 || frames->sw_format == AV_PIX_FMT_P010;
    }
    return false;
}
}

AVCodecContext *VideoPlayer::openPreviewDecoder(AVFormatContext *format, int stream,
                                               AVBufferRef *device, AVPixelFormat &hwFormat,
                                               FormatBinding *binding)
{
    QPointer<VideoPlayer> alive(this);
    const auto *par = format->streams[stream]->codecpar;
    const bool av1 = par->codec_id == AV_CODEC_ID_AV1;
    const bool hwReady = device && !m_v1Options.forceSoftware;
    hwFormat = AV_PIX_FMT_NONE;
    const auto open = [&](const AVCodec *codec, bool hw) -> AVCodecContext * {
        if (!codec) return nullptr;
        AVCodecContext *ctx = avcodec_alloc_context3(codec);
        if (!ctx || avcodec_parameters_to_context(ctx, par) < 0) {
            avcodec_free_context(&ctx);
            return nullptr;
        }
        if (hw && (ctx->hw_device_ctx = av_buffer_ref(device))) {
            hwFormat = AV_PIX_FMT_D3D11;
            ctx->extra_hw_frames = std::max(ctx->extra_hw_frames, 5);
            // Stateless across pool promotion, even with async decode disabled.
            ctx->get_format = [](AVCodecContext *c, const AVPixelFormat *formats) {
                for (auto p = formats; *p != AV_PIX_FMT_NONE; ++p)
                    if (*p == AV_PIX_FMT_D3D11) return *p;
                return c->codec_id == AV_CODEC_ID_AV1 ? AV_PIX_FMT_NONE : formats[0];
            };
        } else if (hw && av1) {
            avcodec_free_context(&ctx);
            return nullptr;
        }
        if (binding) bindV1Format(ctx, hwFormat, *binding);
        if (avcodec_open2(ctx, codec, nullptr) < 0
            || (av1 && hw && !probeAv1Surface(ctx, format->url, stream))) {
            hwFormat = AV_PIX_FMT_NONE;
            if (binding) closeV1Codec(ctx, *binding);
            else avcodec_free_context(&ctx);
            return nullptr;
        }
        if (av1 && hw) avcodec_flush_buffers(ctx);
        return ctx;
    };

    if (av1 && hwReady && qgetenv("VEDITOR_AV1_HW_DECODE") != "0") {
        const auto *native = avcodec_find_decoder_by_name("av1");
        if (offersD3D11(native)) {
            if (auto *ctx = open(native, true)) return ctx;
            if (!alive) return nullptr;
            qInfo() << "AV1 D3D11VA probe failed, reopening in software";
        }
    }
    const AVCodec *codec = nullptr;
    if (av1) {
        codec = avcodec_find_decoder_by_name("libdav1d");
        if (!codec) codec = avcodec_find_decoder_by_name("libaom-av1");
    }
    if (!codec) codec = avcodec_find_decoder(par->codec_id);
    return open(codec, !av1 && hwReady && offersD3D11(codec));
}

void VideoPlayer::loadFile(const QString &filePath)
{
    invalidatePlayStart();
    loadFileInternal(filePath);
}

void VideoPlayer::loadFileInternal(const QString &filePath)
{
    QPointer<VideoPlayer> alive(this);
    const QString source = filePath; // The caller's entry can be replaced below.
    asyncBarrier();
    if (!alive) return;
    const V1Lease exclusive(this);
    // Cross-file handoffs also call loadFile while the tick is running.
    if (!m_playbackTickInProgress)
        resetPerfSession();
    undotrace::log("loadFile:enter");
    qInfo() << "VideoPlayer::loadFile BEGIN" << filePath;
    // Audio is now driven by the independent A-track schedule via
    // setAudioSequence -> AudioMixer. loadFile only reloads the FFmpeg
    // video decoder. No audio touching here — audio is owned by the mixer
    // and is independent of which video file the FFmpeg decoder is on, since
    // the audio schedule owns the audio channel the old 200ms mute lockout
    // is no longer applicable.
    resetDecoder();
    // A callback can destroy the player or load a file itself. That later load
    // owns the decoder.
    if (!alive || m_formatCtx) return;
    qInfo() << "  resetDecoder done";
    m_loadedFilePath = source;
    m_stillImage = libavcore::isStillImage(source);

    const QByteArray pathUtf8 = source.toUtf8();
    if (m_asyncEnabled) {
        m_interrupt = std::make_unique<InterruptBinding>();
        m_interrupt->install(m_formatCtx);
    }
    if (avformat_open_input(&m_formatCtx, pathUtf8.constData(), nullptr, nullptr) != 0) {
        qWarning() << "avformat_open_input failed for" << source;
        m_videoDisplay->setText("Failed to open file");
        undotrace::log("loadFile:exit");
        return;
    }
    qInfo() << "  avformat_open_input ok";

    undotrace::log("loadFile:beforeFindStream");
    if (avformat_find_stream_info(m_formatCtx, nullptr) < 0) {
        qWarning() << "avformat_find_stream_info failed";
        resetDecoder();
        if (!alive) return;
        m_videoDisplay->setText("Failed to read stream info");
        undotrace::log("loadFile:exit");
        return;
    }
    undotrace::log("loadFile:afterFindStream");
    qInfo() << "  avformat_find_stream_info ok, nb_streams=" << m_formatCtx->nb_streams;

    m_videoStreamIndex = -1;
    for (unsigned i = 0; i < m_formatCtx->nb_streams; i++) {
        if (m_formatCtx->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_VIDEO) {
            m_videoStreamIndex = static_cast<int>(i);
            break;
        }
    }

    if (m_videoStreamIndex < 0) {
        resetDecoder();
        if (!alive) return;
        m_videoDisplay->setText("No video stream found");
        undotrace::log("loadFile:exit");
        return;
    }

    auto *codecpar = m_formatCtx->streams[m_videoStreamIndex]->codecpar;
    m_hdrInfo = {};
    m_hdrInfo.primaries = codecpar->color_primaries;
    m_hdrInfo.trc = codecpar->color_trc;
    m_hdrInfo.colorspace = codecpar->color_space;
    // Per-component (luma) depth — null-safe and subsampling-correct.
    // av_get_bits_per_pixel(desc)/3 collapsed 10/12-bit 4:2:0 HDR to 8-bit and
    // would deref a null descriptor for unknown formats; pixfmtdepth reads
    // comp[0].depth directly. Mirrors Timeline::addClip's ingest probe.
    m_hdrInfo.bitDepth = pixfmtdepth::bitDepthFromPixFmt(codecpar->format);
    m_hdrInfo.isHdr = (codecpar->color_trc == AVCOL_TRC_SMPTE2084
                       || codecpar->color_trc == AVCOL_TRC_ARIB_STD_B67);

    undotrace::log("loadFile:beforeHwDevice");
    const bool hwDeviceReady = !m_v1Options.forceSoftware && (m_hwDeviceCtx
        || av_hwdevice_ctx_create(&m_hwDeviceCtx, AV_HWDEVICE_TYPE_D3D11VA,
                                   nullptr, nullptr, 0) >= 0);
    undotrace::log("loadFile:afterHwDevice");
    auto *codecCtx = openPreviewDecoder(m_formatCtx, m_videoStreamIndex,
                                    hwDeviceReady ? m_hwDeviceCtx : nullptr, m_hwPixFmt, &m_v1Binding);
    if (!alive) return;
    m_codecCtx = codecCtx;
    if (m_hwPixFmt == AV_PIX_FMT_NONE) av_buffer_unref(&m_hwDeviceCtx);
    if (m_glPreview)
        m_glPreview->setSharedD3D11Device(m_hwDeviceCtx ? sharedD3D11Device() : nullptr);
    if (!m_codecCtx) {
        resetDecoder();
        if (!alive) return;
        m_videoDisplay->setText("Failed to open codec");
        undotrace::log("loadFile:exit");
        return;
    }

    m_packet = av_packet_alloc();
    m_frame = av_frame_alloc();
    m_swFrame = av_frame_alloc();
    if (!m_packet || !m_frame || !m_swFrame) {
        resetDecoder();
        if (!alive) return;
        m_videoDisplay->setText("Failed to allocate decode buffers");
        undotrace::log("loadFile:exit");
        return;
    }
    qInfo() << "  packet/frame allocated";

    if (m_formatCtx->duration > 0) {
        m_durationUs = m_formatCtx->duration;
    } else {
        AVStream *stream = m_formatCtx->streams[m_videoStreamIndex];
        if (stream->duration > 0)
            m_durationUs = av_rescale_q(stream->duration, stream->time_base, AV_TIME_BASE_Q);
    }

    resetV1Cursor(true);
    if (!alive || !m_codecCtx) return;
    updateStreamFrameRate();
    m_displayAspectRatio = streamDisplayAspectRatio();
    qInfo() << "  duration=" << m_durationUs << "frameDur=" << m_frameDurationUs
            << "aspect=" << m_displayAspectRatio;
    if (m_glPreview)
        m_glPreview->setDisplayAspectRatio(
            m_projectOutputSize.isValid() ? effectiveDisplayAspectRatio()
                                          : m_displayAspectRatio);
    if (!m_suppressUiUpdates) {
        m_seekBar->setRange(0, sliderPositionForUs(m_durationUs));
        emit durationChanged(static_cast<double>(m_durationUs) / AV_TIME_BASE);
        if (!alive) return;
    }

    qInfo() << "  entering seekInternal(0)";
    const bool primed = seekInternal(0, true, true);
    if (!alive) return;
    if (!primed) {
        qWarning() << "seekInternal(0) failed";
        resetDecoder();
        if (!alive) return;
        m_videoDisplay->setText("Failed to decode first frame");
        undotrace::log("loadFile:exit");
        return;
    }
    qInfo() << "  seekInternal(0) ok";

    // NOTE: AudioMixer owns the audio path now. loadFile only touches the
    // video decoder; audio entry switching, mute, and seek are all driven
    // by setAudioSequence -> m_mixer.

    // If a sequence is active, restore its slider range so the seekbar shows
    // the full timeline rather than just this file's duration.
    if (sequenceActive()) {
        applySequenceSliderRange();
        emit durationChanged(static_cast<double>(m_sequenceDurationUs) / AV_TIME_BASE);
        if (!alive) return;
    }

    updatePositionUi();
    qInfo() << "VideoPlayer::loadFile END";
    undotrace::log("loadFile:exit");
}

void VideoPlayer::setSequence(const QVector<PlaybackEntry> &entries,
                              const QVector<bool> &reversedFlags)
{
    QPointer<VideoPlayer> alive(this);
    asyncBarrier();
    if (!alive) return;
    invalidateHistory();
    if (!alive) return;
    ++m_mapping;
    const V1Lease exclusive(this);
    const bool resumeRetry = m_v1Ticket != 0;
    preserveV1();
    if (!alive) return;
    const auto wake = qScopeGuard([&] { if (alive && resumeRetry) armV1Retry(); });
    const bool wasPendingPlay = hasPendingPlayStart();
    invalidatePlayStart();
    m_retryPlayStart = wasPendingPlay && !entries.isEmpty();
    resetPerfSession();
    undotrace::log("setSeq:enter");
    qInfo() << "VideoPlayer::setSequence count=" << entries.size();
    // ADAPTIVE-1: タイムライン編集 / undo / クリップ変更はすべて setSequence に
    // 集約される (sequenceChanged → MainWindow → setSequence)。世代カウンタを進め、
    // 旧世代の合成キャッシュを破棄する。これにより編集後に同一プレイヘッドへ戻った
    // 際に古い (編集前の) 合成フレームが誤って serve されることを防ぐ。
    ++m_timelineRevision;
    m_frameCache.invalidateRevision(m_timelineRevision);
    m_loggedCullState = false; // re-emit [cull] diagnostic for the new project
    // Phase 1e Win #16 (Iteration 9) — invalidate any pending preroll
    // de-dup. The new sequence may renumber entries, so the cached
    // prerolled index can point at an unrelated clip after reconciliation.
    m_prerolledEntryIdx = -1;
    // Iteration 10 — capture wasEmpty before the assignment below so the
    // empty -> non-empty auto-play branch at function tail can fire only on
    // the very first sequence delivery (app launch + first clip drop).
    // Subsequent re-emits (proxy promote, edit, scrub) already carry the
    // user's prior playing/paused state via Iteration 10 boundary auto-resume.
    const int64_t previousPositionUs = m_timelinePositionUs;
    const bool seqWasEmpty = m_sequence.isEmpty();
    const QHash<ReversePlaybackKey, bool> previousReverseStates = m_reverseStates;
    PlaybackEntry previousActiveEntry;
    const bool hadPreviousActiveEntry = m_activeEntry >= 0
        && m_activeEntry < m_sequence.size();
    const int previousActiveIndex = m_activeEntry;
    if (hadPreviousActiveEntry)
        previousActiveEntry = m_sequence[m_activeEntry];

    // V3 sprint — preserve drag-edit target across sequenceChanged round-trips.
    // Timeline::setClipVideoTransform fires sequenceChanged on every drag event,
    // which lands here. If we just clear m_editTargetEntry, the second-and-later
    // emits of a drag gesture silently retarget to m_activeEntry (V1) and the
    // drag scales the wrong clip.
    int prevEditTrack = -1;
    int prevEditClip = -1;
    if (m_editTargetEntry >= 0 && m_editTargetEntry < m_sequence.size()) {
        const auto &prev = m_sequence[m_editTargetEntry];
        prevEditTrack = prev.sourceTrack;
        prevEditClip = prev.sourceClipIndex;
    }
    m_editTargetEntry = -1;    // cleared now; re-resolved on the new sequence below

    // Topmost-track-wins via single-decoder pipeline: take Timeline's
    // sequence as-is. Timeline::computePlaybackSequence sorts by
    // (timelineStart asc, sourceTrack asc), so findActiveEntryAt naturally
    // hits V1 first wherever V1 exists; in V1-empty gaps only V2 (or V3,
    // ...) matches — that's what lets seeks into V2-only regions load V2's
    // source instead of bouncing back to V1's head. The Stage 2 multi-layer
    // compositor will replace this with per-sourceTrack LayerDecoders.
    int64_t totalUs = 0;
    for (const auto &e : entries) {
        const int64_t entryEndUs = static_cast<int64_t>(e.timelineEnd * AV_TIME_BASE);
        if (entryEndUs > totalUs) totalUs = entryEndUs;
    }

    m_monotonicEntry = -1;
    m_sequence = entries;
    const Timeline *timeline = previewTimeline();
    m_reverseStates.clear();
    m_reverseStates.reserve(m_sequence.size());
    if (timeline) {
        for (int entryIndex = 0; entryIndex < m_sequence.size(); ++entryIndex) {
            PlaybackEntry &entry = m_sequence[entryIndex];
            const ReversePlaybackKey key = playbackEntryKey(entry);
            const bool reversed = entryIndex < reversedFlags.size()
                ? reversedFlags[entryIndex]
                : playbackEntryIsReversed(timeline, entry);
            m_reverseStates.insert(key, reversed);
            if (!entry.layerStyle.isIdentity())
                continue;
            if (const ClipInfo *clip = clipForPlaybackEntry(timeline, entry))
                entry.layerStyle = clip->layerStyle;
        }
    } else {
        for (int entryIndex = 0; entryIndex < m_sequence.size(); ++entryIndex) {
            const PlaybackEntry &entry = m_sequence[entryIndex];
            const ReversePlaybackKey key = playbackEntryKey(entry);
            m_reverseStates.insert(
                key, entryIndex < reversedFlags.size()
                    ? reversedFlags[entryIndex] : false);
        }
    }
    m_sequenceDurationUs = totalUs;

    // Phase 1d pool reconciliation. For every active V2+ TrackDecoder, drop
    // it to the eviction grace pool when the (filePath, clipIn, sourceTrack)
    // key disappears from the new sequence. The grace TTL keeps lastFrameRgb
    // available for a few ticks after eviction so harvestOverlayLayer can
    // fall back to it while the replacement decoder catches up. The slot
    // manager release mirrors the qHash-based packing used in
    // acquireDecoderForClip.
    {
        QSet<TrackKey> newKeys;
        for (const auto &e : entries) {
            // Include every entry (V1 included). V1 enters the pool when
            // it isn't m_activeEntry — Scenario E: V2 starts earlier than
            // V1 so m_sequence sorts V2 first; the legacy decoder rides
            // V2 while V1 has to come from the pool to paint on top.
            // Excluding V1 here would force-evict its pool decoder on
            // every Timeline edit and the user sees a stutter every
            // drag/trim commit.
            newKeys.insert(TrackKey{e.filePath, qRound64(e.clipIn * 1000.0),
                                    e.sourceTrack, e.sourceClipIndex});
        }
        for (auto it = m_trackDecoders.begin(); it != m_trackDecoders.end(); ) {
            const TrackKey &k = it.key();
            if (newKeys.contains(k)) {
                ++it;
                continue;
            }
            TrackDecoder *d = it.value();
            const int slotClipId = static_cast<int>(qHash(k));
            m_slotManager.releaseSlot(slotClipId);
            m_slotIdToKey.remove(slotClipId);
            it = m_trackDecoders.erase(it);
            if (d) {
                d->graceTtlTicks = 4;
                m_evictionGracePool.append(d);
            }
        }
    }

    if (entries.isEmpty()) {
        // Timeline emptied (all clips deleted). Pause and clear the slider so
        // the player doesn't keep ticking against a stale file. We don't tear
        // down the decoder — preview path may still be using it.
        // V3 sprint visibility-toggle fix: keep m_timelinePositionUs intact so
        // toggling the only visible video track OFF (which produces an empty
        // sequence) doesn't reset the playhead to 0; toggling back ON resumes
        // at the previous position.
        m_activeEntry = -1;
        m_lastWindowSyncPlayheadUs = -1;
        m_lastWindowSyncEntry = -1;
        if (m_playing) pause();
        if (!alive) return;
        // V3 sprint visibility-toggle fix (part 2): block the seek bar's
        // valueChanged → seek(0) side effect. Shrinking the range to (0,0)
        // forces the slider value to 0, and the valueChanged handler
        // (ctor) would otherwise call seek(0) — which emits positionChanged(0)
        // (snapping the Timeline playhead/timebar back to the start) AND
        // overwrites m_timelinePositionUs to 0, defeating the position
        // preservation intended above so re-showing the only video track no
        // longer resumes at the prior playhead. Mirrors the QSignalBlocker
        // already guarding setValue() in updatePositionUi()/seek-commit.
        if (m_seekBar) {
            const QSignalBlocker seekBarBlocker(m_seekBar);
            m_seekBar->setRange(0, 0);
        }
        emit durationChanged(0.0);
        if (!alive) return;
        // US-T35 clear any OBS-style transform so a fresh import starts at
        // identity instead of inheriting the last clip's scale/offset.
        if (m_glPreview)
            m_glPreview->resetVideoSourceTransform();
        // Drop the cached compositor base on Timeline-empty too.
        // Otherwise a re-import after clearing keeps the previous V1 frame
        // around and the first compositor tick on the new clip flashes
        // the stale picture (paired with resetDecoder's clear).
        m_lastV1RawFrame = QImage();
        // Defect-2 fix: 空タイムラインは黒プレビューでなければならない。
        // 黒フレームも通常の表示経路へ通し、比較前の source として保持する。
        // これにより GL / QPixmap の両経路で stale 表示を消し、比較 OFF や対象削除時も
        // setStillCompare() -> refreshDisplayedFrame() で通常の黒へ再描画できる。
        const QSize blankSize = m_projectOutputSize.isValid()
            ? m_projectOutputSize
            : QSize(m_canvasWidth  > 0 ? m_canvasWidth  : 16,
                    m_canvasHeight > 0 ? m_canvasHeight : 16);
        QImage blank(blankSize, QImage::Format_ARGB32_Premultiplied);
        blank.fill(Qt::black);
        displayFrame(blank, false, m_timelinePositionUs, false);
        undotrace::log("setSeq:exit");
        return;
    }

    // Slider range follows the sequence total.
    applySequenceSliderRange();
    emit durationChanged(static_cast<double>(m_sequenceDurationUs) / AV_TIME_BASE);
    if (!alive) return;

    // Clamp current timeline position into the new sequence and pick an
    // active entry. Default to 0 if we have no prior position (e.g. first add).
    int64_t clamped = qBound<int64_t>(0, m_timelinePositionUs, m_sequenceDurationUs);
    int desiredIdx = findActiveEntryAt(clamped);
    if (desiredIdx < 0) {
        // V3 sprint visibility-toggle fix: don't snap to first entry's head
        // (which would reset to 0 when first entry starts at timeline 0).
        // Try to find an entry whose range encompasses or is closest to the
        // current playhead, preserving user position across visibility toggles.
        int bestIdx = 0;
        qint64 bestDistance = std::numeric_limits<qint64>::max();
        for (int i = 0; i < m_sequence.size(); ++i) {
            const auto &e = m_sequence[i];
            const qint64 startUs = static_cast<qint64>(e.timelineStart * AV_TIME_BASE);
            const qint64 endUs   = static_cast<qint64>(e.timelineEnd   * AV_TIME_BASE);
            if (clamped >= startUs && clamped <= endUs) {
                bestIdx = i;
                bestDistance = 0;
                break;
            }
            const qint64 d = qMin(qAbs(clamped - startUs), qAbs(clamped - endUs));
            if (d < bestDistance) {
                bestDistance = d;
                bestIdx = i;
            }
        }
        desiredIdx = bestIdx;
        // Clamp into the chosen entry's range so the playhead stays inside a
        // valid clip segment.
        const auto &chosen = m_sequence[bestIdx];
        const qint64 cStart = static_cast<qint64>(chosen.timelineStart * AV_TIME_BASE);
        const qint64 cEnd   = static_cast<qint64>(chosen.timelineEnd   * AV_TIME_BASE);
        clamped = qBound(cStart, clamped, cEnd);
    }
    desiredIdx = previewPrimaryEntryIndexAt(timeline, m_sequence, desiredIdx, clamped);

    const auto &target = m_sequence[desiredIdx];
    const bool targetIsShapeClip = isShapeClipEntry(timeline, target);
    const bool needFileSwitch = !targetIsShapeClip
        && ((target.filePath != m_loadedFilePath) || !m_formatCtx);
    // A failed seek retains the last displayed position for rollback. When
    // recovering with another source, prime the new clip at its own in-point.
    // Decide before loadFileInternal resets the invalid cursor flag.
    if (m_v1Invalid && needFileSwitch)
        clamped = qMax<int64_t>(0, qRound64(target.timelineStart * AV_TIME_BASE));
    const bool shapePreviewActive = timelineHasActiveShapeClip(timeline, clamped);
    const ReversePlaybackKey targetKey = playbackEntryKey(target);
    const bool reverseStateChanged = previousReverseStates.contains(targetKey)
        && previousReverseStates.value(targetKey)
            != m_reverseStates.value(targetKey, false);
    if (reverseStateChanged && m_retryPlayStart)
        invalidatePlayStart();
    const auto changedDouble = [](double before, double after) {
        return !qFuzzyCompare(before + 1.0, after + 1.0);
    };
    const bool reverseMappingFeatureActive =
        m_reverseStates.value(targetKey, false)
        || previousReverseStates.value(targetKey, false)
        || timelineHasActiveReversedSequenceReference(timeline, clamped);
    const bool sourceMappingChanged =
        hadPreviousActiveEntry
        && previousActiveIndex == desiredIdx
        && (changedDouble(previousActiveEntry.clipIn, target.clipIn)
            || changedDouble(previousActiveEntry.clipOut, target.clipOut)
            || changedDouble(previousActiveEntry.timelineStart,
                             target.timelineStart)
            || changedDouble(previousActiveEntry.timelineEnd,
                             target.timelineEnd)
            || changedDouble(previousActiveEntry.speed, target.speed));
    // Idempotency: if the structurally identical entry is already active and
    // the file is already loaded, skip the seek entirely so back-to-back
    // sequenceChanged emissions (e.g. video track + audio track both
    // emitting modified() during a single addClip) don't repeatedly disturb
    // the mixer and cause audible artifacts.
    const bool entryStructurallyChanged = needFileSwitch
        || (m_activeEntry != desiredIdx) || reverseStateChanged
        || ((reverseMappingFeatureActive || m_v1Enabled) && sourceMappingChanged) || shapePreviewActive;

    // Snapshot playback state BEFORE loadFile+resetDecoder tear down the
    // playback timer, so we can resurrect it after the file swap completes.
    const bool wasPlaying = m_playing;
    const auto pauses = m_pauses;
    qInfo() << "VideoPlayer::setSequence flow"
            << "wasPlaying=" << wasPlaying
            << "needFileSwitch=" << needFileSwitch
            << "entryStructurallyChanged=" << entryStructurallyChanged
            << "desiredIdx=" << desiredIdx
            << "m_activeEntry(before)=" << m_activeEntry;

    if (needFileSwitch) {
        const bool prevRetain = m_retainLastFrameAcrossLoad;
        m_retainLastFrameAcrossLoad = true;   // preserve m_lastV1RawFrame during undo file-switch
        undotrace::log("setSeq:beforeLoadFile");
        loadFileInternal(target.filePath);  // resets decoder, clears m_playing
        if (!alive) return;
        undotrace::log("setSeq:afterLoadFile");
        m_retainLastFrameAcrossLoad = prevRetain;
        // Undo the reset, but not a pause requested by one of its callbacks.
        if (wasPlaying && m_pauses == pauses)
            m_playing = true;
    }

    m_activeEntry = desiredIdx;
    m_unreachedSyncUs = -1; // US-2400: the entry indices are rebuilt
    m_lastWindowSyncPlayheadUs = -1;
    m_lastWindowSyncEntry = -1;
    m_timelinePositionUs = clamped;
    const bool positionClamped = clamped != previousPositionUs;

    if (entryStructurallyChanged || positionClamped) {
        const NestedPreview nestedMode =
            nestedSequencePreviewMode(timeline, clamped);
        const bool nestedSequencePreview = nestedMode != NestedPreview::None;
        const int64_t localUs = decodableSourcePositionUs(
            timeline, target, clamped,
            entryLocalPositionUs(desiredIdx, clamped),
            m_frameDurationUs, &m_reverseStates);
        const auto restore = qScopeGuard([&] {
            if (alive && m_v1Invalid) {
                m_activeEntry = previousActiveIndex;
                m_timelinePositionUs = previousPositionUs;
            }
        });
        undotrace::log("setSeq:beforeSeek");
        seekInternal(localUs, !nestedSequencePreview, true,
                     nestedMode == NestedPreview::KeepDecoder);
        if (!alive || m_v1Invalid) return;
        if (nestedSequencePreview
            && !displayNestedSequenceFrameAt(timeline, clamped) && alive) {
            // Offline/missing nested media keeps the historic flattened
            // decoder fallback instead of leaving the prior frame visible.
            seekInternal(localUs, true, true);
        }
        if (!alive || m_v1Invalid) return;
        undotrace::log("setSeq:afterSeek");
    }
    // Re-anchor audio before retrying any pending playback start.
    if (positionClamped && m_mixer)
        m_mixer->seekTo(m_timelinePositionUs);

    // Keep the play/pause button enabled states in sync with m_playing.
    // Without this, the button may show the wrong enabled state after we
    // restore m_playing post-loadFile — and the user experiences a "dead"
    // pause button even though the click is wired.
    updatePlayButton();

    // Re-resolve edit target on the new sequence. setEditTargetByClip falls
    // back to -1 if no matching clip exists (project change / clip deleted).
    if (prevEditTrack >= 0 && prevEditClip >= 0) {
        setEditTargetByClip(prevEditTrack, prevEditClip);
    }

    updatePositionUi();
    if (!alive) return;

    if (wasPlaying && (needFileSwitch || previousPositionUs != m_timelinePositionUs
                       || previousActiveIndex != m_activeEntry || reverseStateChanged
                       || sourceMappingChanged))
        restartPlaybackDeadline();
    if (!alive) return;

    // Iteration 10 — auto-play on the first non-empty sequence delivery.
    // User-accepted side effect of the boundary auto-resume request:
    // "アプリ立ち上げて最初にクリップ貼った時も自動で再生始まるかも". The
    // QTimer::singleShot defers play() to the next event loop tick so any
    // pending loadFile / seekInternal(0) inside this setSequence call has
    // settled before play() arms the playback timer (avoids the cold-open
    // !advanced safety-net that motivated Fix J in the first place).
    static const bool kAutoplayDisabled =
        qEnvironmentVariableIntValue("VEDITOR_AUTOPLAY_ON_FIRST_SEQUENCE_DISABLE") != 0;
    // Iteration 12: gate auto-play behind a user preference (default OFF).
    // User feedback after Iteration 10 shipped: the auto-play side effect on
    // first clip drop was useful but should be opt-in via 環境設定 menu, not
    // forced on. The envvar override still wins (force-disable for CI/test
    // automation); the QSettings key is the user-facing toggle.
    const bool autoplayPref = QSettings("VSimpleEditor", "Preferences")
        .value("autoPlayOnFirstSequence", false).toBool();
    if (!wasPendingPlay && !kAutoplayDisabled && autoplayPref
        && seqWasEmpty && !entries.isEmpty() && !m_playing) {
        // NIT-1 (architect Iteration 10): re-check guard inside the lambda
        // because the user could delete the just-dropped clip before the
        // next event loop tick, leaving an empty sequence that would
        // otherwise generate one spurious tick + redundant pause() chain.
        QTimer::singleShot(0, this, [this, pauses]() {
            if (m_pauses == pauses && !m_playing && !m_sequence.isEmpty()) play();
        });
    }
    undotrace::log("setSeq:exit");
    queuePlayStartRetry();
}

void VideoPlayer::setAudioSequence(const QVector<PlaybackEntry> &entries,
                                   const QVector<bool> &reversedFlags)
{
    const bool wasPendingPlay = hasPendingPlayStart();
    invalidatePlayStart();
    qInfo() << "VideoPlayer::setAudioSequence count=" << entries.size();
    const bool hadEntries = m_audioSequenceHadEntries;
    m_audioSequenceHadEntries = !entries.isEmpty();
    if (m_stats)
        m_stats->invalidateAudio();
    if (!m_mixer) return;
    m_retryPlayStart = wasPendingPlay;
    m_mixer->setSequence(entries, reversedFlags);
    if (entries.isEmpty()) {
        m_mixer->stop();
    } else {
        // AudioMixer::setSequence handles moved timeline ranges. Seek only
        // when the first schedule needs to land on the current playhead.
        if (!hadEntries)
            m_mixer->seekTo(m_timelinePositionUs);
        if (m_playing && m_playbackSpeed >= 0.0)
            m_mixer->play();
        else
            m_mixer->pause();
    }
    queuePlayStartRetry();
}

void VideoPlayer::setMuted(bool muted)
{
    if (m_muted == muted) return;
    m_muted = muted;
    if (m_stats && muted) {
        m_stats->invalidateAudio();
        if (m_playing)
            refreshPerfHud(perfNowNs());
    }
    if (!m_mixer) return;
    const int trackCount = m_audioSequenceHadEntries ? 16 : 1;
    for (int i = 0; i < trackCount; ++i) {
        m_mixer->setTrackMute(i, muted);
    }
}

// US-INT-2 Phase A: store per-entry speed ramps parallel to m_sequence.
// The active consumer is entryLocalPositionUs (video reprojection); audio
// time-stretching is deferred to Phase B. Caller (MainWindow) MUST invoke
// setSpeedRamps in lockstep with setSequence to keep parallel arrays
// consistent. A size mismatch is logged but tolerated — entryLocalPositionUs
// guards out-of-range indices and falls back to identity.
void VideoPlayer::setSpeedRamps(const QVector<speedramp::SpeedRamp> &ramps)
{
    QPointer<VideoPlayer> alive(this);
    asyncBarrier();
    if (!alive) return;
    invalidateHistory();
    if (!alive) return;
    ++m_mapping;
    qInfo() << "VideoPlayer::setSpeedRamps count=" << ramps.size()
            << "(sequence size=" << m_sequence.size() << ")";
    const bool activeRampChanged = m_activeEntry >= 0
        && m_activeEntry < m_sequence.size()
        && !(m_speedRamps.value(m_activeEntry) == ramps.value(m_activeEntry));
    if (activeRampChanged) preserveV1();
    if (!alive) return;
    m_speedRamps = ramps;
    if (activeRampChanged && m_playing)
        restartPlaybackDeadline();
    if (!alive) return;
    if (m_speedRamps.size() != m_sequence.size()) {
        qWarning()
            << "VideoPlayer::setSpeedRamps SIZE MISMATCH — entries past"
            << m_speedRamps.size() << "fall back to identity ramp";
    }
    const Timeline *timeline = previewTimeline();
    const bool activeReversed = m_activeEntry >= 0
        && m_activeEntry < m_sequence.size()
        && playbackEntryIsReversed(
            timeline, m_sequence[m_activeEntry], &m_reverseStates);
    const bool reverseMappingFeatureActive = activeReversed
        || timelineHasActiveReversedSequenceReference(
            timeline, m_timelinePositionUs);
    if (activeRampChanged && reverseMappingFeatureActive
        && !m_playing && sequenceActive()) {
        seekToTimelineUs(m_timelinePositionUs, /*precise=*/true);
    }
}

int VideoPlayer::findActiveEntryAt(int64_t timelineUs) const
{
    if (m_sequence.isEmpty()) return -1;
    const double tSec = static_cast<double>(timelineUs) / AV_TIME_BASE;
    for (int i = 0; i < m_sequence.size(); ++i) {
        const auto &e = m_sequence[i];
        if (tSec >= e.timelineStart && tSec < e.timelineEnd)
            return i;
    }
    // At or past the very end → last entry.
    if (tSec >= m_sequence.last().timelineEnd - 1e-6)
        return m_sequence.size() - 1;
    // Before the first → first.
    if (tSec < m_sequence.first().timelineStart)
        return 0;
    // Gap between clips — snap forward to the NEXT clip. Without this, a
    // 1-frame step that lands on / just past clip[i].timelineEnd but
    // before clip[i+1].timelineStart returned -1 → caller's fallback
    // collapsed it to idx=0 (or the last clamped position) and the user
    // got stuck at the boundary. Forward stepping was the visible victim
    // because backward-into-a-loaded-prev-clip happened to switch files
    // anyway via needSwitch, but the seek still failed — same root cause.
    for (int i = 0; i < m_sequence.size() - 1; ++i) {
        if (tSec >= m_sequence[i].timelineEnd
            && tSec < m_sequence[i + 1].timelineStart) {
            return i + 1;
        }
    }
    return -1;
}

QVector<int> VideoPlayer::findActiveEntriesAt(int64_t timelineUs) const
{
    QVector<int> result;
    if (m_sequence.isEmpty()) return result;
    const double tSec = static_cast<double>(timelineUs) / AV_TIME_BASE;
    for (int i = 0; i < m_sequence.size(); ++i) {
        const auto &e = m_sequence[i];
        if (tSec >= e.timelineStart && tSec < e.timelineEnd)
            result.append(i);
    }
    return result;
}

bool VideoPlayer::isTimelinePositionInGap(int64_t timelineUs) const
{
    if (m_sequence.isEmpty())
        return false;
    const double tSec = static_cast<double>(timelineUs) / AV_TIME_BASE;
    // At or past the very end of the sequence clamps to the last entry, not a gap.
    if (tSec >= m_sequence.last().timelineEnd - 1e-6)
        return false;
    return findActiveEntriesAt(timelineUs).isEmpty();
}

int64_t VideoPlayer::entryLocalPositionUs(int entryIdx, int64_t timelineUs) const
{
    if (entryIdx < 0 || entryIdx >= m_sequence.size()) return 0;
    const auto &e = m_sequence[entryIdx];
    const double tSec = static_cast<double>(timelineUs) / AV_TIME_BASE;
    const double offsetIntoEntry = qMax(0.0, tSec - e.timelineStart);
    const double speed = (e.speed > 0.0) ? e.speed : 1.0;
    const Timeline *timeline = previewTimeline();
    const ClipInfo *clip = clipForPlaybackEntry(timeline, e);
    if (playbackEntryIsReversed(timeline, e, &m_reverseStates)) {
        ClipInfo mappedClip{};
        if (clip && !clip->isSequenceReference()) {
            mappedClip = *clip;
        } else {
            mappedClip.inPoint = e.clipIn;
            mappedClip.outPoint = e.clipOut;
            mappedClip.duration = e.clipOut;
            mappedClip.speed = speed;
        }
        mappedClip.reversed = true;
        return qRound64(mappedClip.sourceSecondAtLocalTime(offsetIntoEntry)
                        * AV_TIME_BASE);
    }
    // Wave 25 (CHANGE 6): Time remap takes precedence over speed ramp in preview,
    // matching export (TimelineFrameRenderer::exportRampMapsClip).
    if (clip && !clip->isSequenceReference() && !clip->timeRemapCurve.keys.isEmpty()) {
        const double sourceOut = (clip->outPoint > 0.0) ? clip->outPoint : clip->duration;
        const double remappedLocal =
            qMax(0.0, clip->timeRemapCurve.srcTimeAt(offsetIntoEntry));
        const double mappedSec = (sourceOut <= clip->inPoint)
            ? clip->inPoint
            : qBound(clip->inPoint, clip->inPoint + remappedLocal, sourceOut);
        return qRound64(mappedSec * AV_TIME_BASE);
    }
    // US-INT-2 Phase A: ramp-aware reprojection. The legacy uniform
    // `clip.speed` (carried on PlaybackEntry as `e.speed`) and the
    // per-clip SpeedRamp curve compose multiplicatively — first scale
    // timeline-time into the already-uniformly-stretched clip frame
    // (offsetIntoEntry * speed), then bend that linear axis through the
    // ramp via timelineToSourceUs(). Identity ramp short-circuits to
    // the legacy uniform formula so identity clips and clips on builds
    // without ramps are bit-exact unchanged. The size guard handles the
    // brief window after setSequence runs but before setSpeedRamps lands.
    const bool haveRamp = (entryIdx < m_speedRamps.size())
                       && !m_speedRamps[entryIdx].isIdentity();
    if (!haveRamp) {
        const double localSec = e.clipIn + offsetIntoEntry * speed;
        return static_cast<int64_t>(localSec * AV_TIME_BASE);
    }
    const qint64 localTlUs = qRound64(offsetIntoEntry * AV_TIME_BASE);
    const qint64 srcOffsetUs =
        m_speedRamps[entryIdx].clampedTimelineToSourceUs(localTlUs, speed);
    const int64_t clipInUs = static_cast<int64_t>(e.clipIn * AV_TIME_BASE);
    // Wave 25 (B2): clamp ramped source position to [clipIn, clipOut], matching
    // ClipInfo::sourceSecondAtLocalTime / TimelineFrameRenderer export clamp.
    int64_t targetUs = clipInUs + srcOffsetUs;
    if (e.clipOut > e.clipIn) {
        const int64_t clipOutUs = qRound64(e.clipOut * AV_TIME_BASE);
        targetUs = qBound(clipInUs, targetUs, clipOutUs);
    }
    return targetUs;
}

int64_t VideoPlayer::fileLocalToTimelineUs(int entryIdx, int64_t fileLocalUs) const
{
    if (entryIdx < 0 || entryIdx >= m_sequence.size()) return 0;
    const auto &e = m_sequence[entryIdx];
    const double fileLocalSec = static_cast<double>(fileLocalUs) / AV_TIME_BASE;
    const double speed = (e.speed > 0.0) ? e.speed : 1.0;
    const Timeline *timeline = previewTimeline();
    const ClipInfo *clip = clipForPlaybackEntry(timeline, e);
    if (playbackEntryIsReversed(timeline, e, &m_reverseStates)) {
        ClipInfo mappedClip{};
        if (clip && !clip->isSequenceReference()) {
            mappedClip = *clip;
        } else {
            mappedClip.inPoint = e.clipIn;
            mappedClip.outPoint = e.clipOut;
            mappedClip.duration = e.clipOut;
            mappedClip.speed = speed;
        }
        mappedClip.reversed = true;
        const double timelineSec = e.timelineStart
            + mappedClip.localSecondAtSourceTime(fileLocalSec);
        return qRound64(timelineSec * AV_TIME_BASE);
    }
    // US-INT-2 Phase B: ramp-aware inverse. Mirror the entryLocalPositionUs
    // forward path (offsetIntoEntry * speed → timelineToSourceUs → +clipIn).
    // Mathematical inverse modulo ~1 us integer truncation; stepForward's
    // qMax(...+1, projected) floor absorbs that residual on the user surface.
    // Identity ramps short-circuit to the legacy uniform formula so identity
    // clips and clips on builds without ramps remain bit-exact unchanged.
    const bool haveRamp = (entryIdx < m_speedRamps.size())
                       && !m_speedRamps[entryIdx].isIdentity();
    if (!haveRamp) {
        const double offsetIntoEntry = qMax(0.0, (fileLocalSec - e.clipIn) / speed);
        const double timelineSec = e.timelineStart + offsetIntoEntry;
        return static_cast<int64_t>(timelineSec * AV_TIME_BASE);
    }
    const int64_t clipInUs = static_cast<int64_t>(e.clipIn * AV_TIME_BASE);
    const qint64 srcOffsetUs = qMax<qint64>(0, fileLocalUs - clipInUs);
    const qint64 localTlUs =
        m_speedRamps[entryIdx].clampedSourceToTimelineUs(srcOffsetUs, speed);
    const double offsetIntoEntry =
        qMax(0.0, static_cast<double>(localTlUs) / AV_TIME_BASE);
    const double timelineSec = e.timelineStart + offsetIntoEntry;
    return static_cast<int64_t>(timelineSec * AV_TIME_BASE);
}

double VideoPlayer::effectiveClipSourceSpeedAt(int entryIdx, int64_t timelineUs) const
{
    if (!sequenceActive() || entryIdx < 0 || entryIdx >= m_sequence.size())
        return 1.0;
    const auto &e = m_sequence[entryIdx];
    const double uniSpeed = (e.speed > 0.0) ? e.speed : 1.0;
    const bool haveRamp = (entryIdx < m_speedRamps.size())
                       && !m_speedRamps[entryIdx].isIdentity();
    if (!haveRamp) {
        return qBound(speedramp::SpeedRamp::kMinSpeed,
                      uniSpeed,
                      speedramp::SpeedRamp::kMaxSpeed);
    }
    const double tSec = static_cast<double>(timelineUs) / AV_TIME_BASE;
    const qint64 localTlUs = qRound64(qMax(0.0, tSec - e.timelineStart) * AV_TIME_BASE);
    return m_speedRamps[entryIdx].clampedEffectiveSpeedAt(localTlUs, uniSpeed);
}

bool VideoPlayer::displayNestedSequenceFrameAt(const Timeline *timeline,
                                               int64_t timelineUs)
{
    if (!nestedSequencePreviewActive(timeline, timelineUs))
        return false;
    QSize renderSize = m_projectOutputSize.isValid()
        ? m_projectOutputSize
        : QSize(m_canvasWidth, m_canvasHeight);
    if (renderSize.isEmpty() && m_codecCtx
        && m_v1Width > 0 && m_v1Height > 0) {
        renderSize = QSize(m_v1Width, m_v1Height);
    }
    if (renderSize.isEmpty())
        return false;

    changePerfStage(PerfStage::Compose);
    const bool prevHint = extgen::previewModeHintForCurrentThread();
    extgen::setPreviewModeHintForCurrentThread(true);
    // 外部ジェネレータ (プレビューヒントが効く唯一の経路) を含むフレームは空キーになり、
    // キャッシュされずにこのヒントのまま毎回描画される。
    const auto [ssotFrame, ssotPath] = renderPreviewFrameCached(
        timeline, timelineUs, renderSize);
    extgen::setPreviewModeHintForCurrentThread(prevHint);
    if (ssotFrame.isNull())
        return false;
    if (m_perfTick.active) {
        m_perfTick.path = ssotPath;
        m_perfTick.canvasDivisor = 1;
    }
    if (m_glPreview)
        setCompositeBakedModeForDisplay(true);
    // US-2203: renderFrameAt has stabilized V1 (stabwarp::applyForExport).
    cachePreviewComposite(ssotFrame, true);
    m_lastFrameTransitionsApplied = true;
    m_lastFrameOdtApplied = false;
    displayFrame(ssotFrame, true, timelineUs, true);
    return true;
}

void VideoPlayer::applySequenceSliderRange()
{
    if (!m_seekBar)
        return;
    const int64_t sliderMaxMs = qMin<int64_t>(m_sequenceDurationUs / 1000,
                                              std::numeric_limits<int>::max());
    // The sequence reconciles the playhead explicitly after a range clamp.
    const QSignalBlocker seekBarBlocker(m_seekBar);
    m_seekBar->setRange(0, static_cast<int>(sliderMaxMs));
}

int VideoPlayer::sliderTimelinePosition(int64_t timelineUs) const
{
    const int64_t ms = qMax<int64_t>(0, timelineUs / 1000);
    return static_cast<int>(qMin<int64_t>(ms, std::numeric_limits<int>::max()));
}

bool VideoPlayer::seekToTimelineUs(int64_t timelineUs, bool precise, bool continuousBoundary,
                                   SeekPerfSample *sample)
{
    QPointer<VideoPlayer> alive(this);
    if (asyncSeekBusy()) asyncBarrier();
    if (!alive) return false;
    const V1Lease exclusive(this);
    if (!m_seekInProgress || !m_retryPlayStart) invalidatePlayStart(); // see performPendingSeek
    if (m_sequence.isEmpty()) return false;
    timelineUs = qBound<int64_t>(0, timelineUs, m_sequenceDurationUs);
    int idx = findActiveEntryAt(timelineUs);
    if (idx < 0) idx = 0;
    if (idx >= m_sequence.size()) return false;
    idx = previewPrimaryEntryIndexAt(
        previewTimeline(),
        m_sequence,
        idx,
        timelineUs);
    if (idx < 0 || idx >= m_sequence.size()) return false;

    const auto e = m_sequence[idx]; // Callbacks can replace m_sequence.
    const bool targetIsShapeClip = isShapeClipEntry(previewTimeline(), e);
    const bool needSwitch = !targetIsShapeClip
        && ((e.filePath != m_loadedFilePath) || !m_formatCtx);
    // Freeze UI updates across the loadFile → seek chain so the slider
    // doesn't flash back to 0 while the intermediate seekInternal(0) runs
    // inside loadFile. We explicitly call updatePositionUi at the end.
    if (sample) sample->fileSwitch = needSwitch;
    const bool prevSuppress = m_suppressUiUpdates;
    m_suppressUiUpdates = needSwitch;
    const auto oldEntry = m_activeEntry;
    const auto oldTimeline = m_timelinePositionUs;
    const auto oldSource = m_currentPositionUs;
    const auto oldImage = m_currentFrameImage;
    const auto oldRaw = m_lastV1RawFrame;
    const auto oldDisplay = m_lastSourceFrame;
    const auto restorePosition = qScopeGuard([&] {
        if (!alive || !m_v1Invalid) return;
        m_activeEntry = oldEntry;
        m_timelinePositionUs = oldTimeline;
        m_currentPositionUs = oldSource;
        m_currentFrameImage = oldImage;
        m_lastV1RawFrame = oldRaw;
        m_lastSourceFrame = oldDisplay;
        m_suppressUiUpdates = prevSuppress;
    });
    const bool wasPlayingOuter = m_playing;
    const auto pauses = m_pauses;
    if (needSwitch) {
        // Phase 1e Win #16 (Iteration 9) — try hot-swap before legacy
        // loadFile. When the target entry's TrackDecoder is already warm
        // (V2+ pool entries usually are; V1 becomes warm via boundary
        // preroll), the swap is a sub-ms pointer move and the entire
        // resetDecoder→avformat_open_input chain is skipped.
        const bool promoted = tryPromotePoolDecoderTo(idx);
        if (!alive) return false;
        if (!promoted) {
            // Phase 1e Win #15 (Fix M) — same retention rationale as
            // advanceToEntry: keep the displayed frame across the loadFile
            // latency so the cross-file seek doesn't flash a black GLPreview.
            m_retainLastFrameAcrossLoad = true;
            // Reloads the video decoder; audio routes through the mixer. A play
            // intent held by performPendingSeek survives the file switch.
            if (m_seekInProgress && m_retryPlayStart) loadFileInternal(e.filePath);
            else loadFile(e.filePath);
            if (!alive) return false;
            m_retainLastFrameAcrossLoad = false;
        }
        // Undo the reset, but not a pause requested by one of its callbacks.
        if (wasPlayingOuter && m_pauses == pauses)
            m_playing = true;
    }

    if (idx != m_activeEntry) {
        m_unreachedSyncUs = -1; // US-2400: another entry
        m_lastWindowSyncPlayheadUs = -1;
        m_lastWindowSyncEntry = -1;
    }
    m_activeEntry = idx;
    m_timelinePositionUs = timelineUs;
    const Timeline *previewTimeline = this->previewTimeline();
    const NestedPreview nestedMode =
        nestedSequencePreviewMode(previewTimeline, timelineUs);
    const bool nestedSequencePreview = nestedMode != NestedPreview::None;
    const int64_t localUs = decodableSourcePositionUs(
        previewTimeline, e, timelineUs,
        entryLocalPositionUs(idx, timelineUs),
        m_frameDurationUs, &m_reverseStates);
    // US-2420 waveFix: an explicit backward seek within the same entry (even < 1 frame
    // earlier than an unreached target) flushes the decoder and must not be suppressed by c4.
    if (m_unreachedSyncUs >= 0 && m_unreachedSyncEntry == m_activeEntry
        && m_unreachedSyncFile == m_loadedFilePath && localUs < m_unreachedSyncUs) {
        m_unreachedSyncUs = -1;
    }
    const bool inGap = isTimelinePositionInGap(timelineUs);
    bool ok = false;
    bool nestedSequenceRendered = false;
    if (inGap) {
        // Wave 39 (US-2403 G18 d3): seeking into a gap keeps the next entry's
        // decoder primed at its head without displaying its first frame, and
        // presents an empty frame matching tlrender::renderFrameAt.
        ok = seekInternal(localUs, false, precise, false, SeekDisplayMode::Timeline, sample);
        if (!alive) return false;
        SeekStage stage(sample, &SeekPerfSample::displayNs);
        if (sample) sample->route = QStringLiteral("gap");
        m_rawFrameStale = false;
        m_frameCompositedStale = false;
        if (m_v1Invalid) return false;
        m_currentFrameImage = QImage();
        m_lastV1RawFrame = QImage();
        m_lastSourceFrame = QImage();
        m_lastSourceFrameHasBakedText = false;
        m_lastSourceFrameV1StabBaked = false;
        m_timelinePositionUs = timelineUs;
        if (m_glPreview) {
            const int w = m_canvasWidth > 0 ? m_canvasWidth : 64;
            const int h = m_canvasHeight > 0 ? m_canvasHeight : 36;
            QImage black(w, h, QImage::Format_RGBA8888);
            black.fill(Qt::black);
            setCompositeBakedModeForDisplay(false);
            updateGlEffectsForBakedDisplay(timelineUs);
            emit aboutToDisplayGlFrame(timelineUs);
            if (!alive) return false;
            m_glPreview->displayFrame(black);
        }
    } else {
        ok = seekInternal(localUs, !nestedSequencePreview, precise,
                          nestedMode == NestedPreview::KeepDecoder, SeekDisplayMode::Timeline,
                          sample, !nestedSequencePreview && !targetIsShapeClip);
        if (!alive || m_v1Invalid) return false;
        if (nestedSequencePreview) {
            SeekStage stage(sample, &SeekPerfSample::displayNs);
            nestedSequenceRendered = displayNestedSequenceFrameAt(previewTimeline, timelineUs);
            if (!alive) return false;
            if (sample && nestedSequenceRendered) sample->route = QStringLiteral("nested");
        }
        if (nestedSequenceRendered)
            ok = true;
        if (nestedSequencePreview) {
            if (!nestedSequenceRendered) {
                // Keep the historic flattened-frame fallback when the nested
                // renderer cannot produce an image (missing/offline media).
                ok = seekInternal(localUs, true, precise, false, SeekDisplayMode::Timeline, sample);
                if (!alive) return false;
            }
        }
    }
    if (idx >= m_sequence.size()) {
        m_suppressUiUpdates = prevSuppress;
        return false;
    }
    // Push the seeked-to clip's own transform so cross-clip seeks don't
    // inherit the previously-active clip's OBS-style scale/offset.
    // V3 sprint fix (architect NIT) — prefer edit-target transform on seek so
    // a seek while V3 is selected doesn't briefly flash V1's transform.
    if (m_glPreview) {
        const int displayIdx = (m_editTargetEntry >= 0
                                && m_editTargetEntry < m_sequence.size())
                               ? m_editTargetEntry
                               : idx;
        const auto &targetE = m_sequence[displayIdx];
        m_glPreview->setVideoSourceTransform(targetE.videoScale, targetE.videoDx, targetE.videoDy);
        // Drop composite-baked mode here too: a seek-while-paused that
        // followed a composite tick (flag = true) would otherwise render
        // the seek-displayed raw V1 frame at viewport identity even
        // though it now needs the entry's scale applied. The next
        // playback tick re-sets the flag based on willComposite, so this
        // is always safe.
        // Keep the latch when a special composite was the last upload (the
        // paused displayFrame above already presented it).
        if (!m_lastDisplayWasSpecial)
            setCompositeBakedModeForDisplay(nestedSequenceRendered);
    }
    m_suppressUiUpdates = prevSuppress;

    if (m_v1Invalid) return false;
    if (precise && !continuousBoundary)
        m_avSync.resetGuard(v1Now());

    // The committed seek or boundary tick owns the next timer reservation.
    // Audio side stays in step via the mixer's master clock — a seek
    // updates m_writeCursorUs and lazily re-seeks every active entry.
    if (m_mixer) {
        using Seek = AudioMixer::SeekKind;
        m_mixer->seekTo(timelineUs, continuousBoundary ? Seek::ContinuousBoundary
            : precise ? Seek::Committed : Seek::Scrub);
        if (!alive) return false;
        // A gap seek can reset the audio clock after this tick's last presentation.
        if (inGap && m_stats)
            recordPerfAudioIfInvalid();
    }
    updatePlayButton();
    if (!alive) return false;

    updatePositionUi();
    return ok;
}

bool VideoPlayer::advanceToEntry(int newEntryIdx, bool snapToEntryStart)
{
    QPointer<VideoPlayer> alive(this);
    asyncBarrier();
    if (!alive) return false;
    const V1Lease exclusive(this);
    if (newEntryIdx < 0 || newEntryIdx >= m_sequence.size())
        return false;
    const qint64 nextTimelineUs =
        static_cast<qint64>(m_sequence.at(newEntryIdx).timelineStart * AV_TIME_BASE);
    newEntryIdx = previewPrimaryEntryIndexAt(
        previewTimeline(),
        m_sequence,
        newEntryIdx,
        nextTimelineUs);
    if (newEntryIdx < 0 || newEntryIdx >= m_sequence.size())
        return false;

    const auto next = m_sequence[newEntryIdx]; // Callbacks can replace m_sequence.
    qInfo() << "VideoPlayer::advanceToEntry idx=" << newEntryIdx
            << "file=" << next.filePath
            << "timelineStart=" << next.timelineStart
            << "clipIn=" << next.clipIn;

    const auto previousEntry = m_activeEntry;
    const auto previousTimeline = m_timelinePositionUs;
    const auto previousSource = m_currentPositionUs;
    const auto restore = qScopeGuard([&] {
        if (!alive || !m_v1Invalid) return;
        m_activeEntry = previousEntry;
        m_timelinePositionUs = previousTimeline;
        m_currentPositionUs = previousSource;
    });
    const bool wasPlaying = m_playing;
    const auto pauses = m_pauses;
    // Undo what the switch resets, but not a pause requested by a callback.
    const auto keepPlaying = [&] { return wasPlaying && m_pauses == pauses; };
    const bool targetIsShapeClip = isShapeClipEntry(previewTimeline(), next);
    const bool needSwitch = !targetIsShapeClip
        && (next.filePath != m_loadedFilePath);
    // Suppress intermediate UI updates across the loadFile → seek chain so the
    // slider doesn't flash back to 0 while resetDecoder/seekInternal(0) inside
    // loadFile temporarily clear the slider range.
    const bool prevSuppress = m_suppressUiUpdates;
    m_suppressUiUpdates = needSwitch;
    if (needSwitch) {
        // Phase 1e Win #16 (Iteration 9) — try the Premiere Pro-style
        // hot-swap first. When handlePlaybackTick prerolled the next
        // entry's pool decoder before the boundary, the swap is a sub-ms
        // pointer move and the loadFile / resetDecoder chain (with its
        // 60-200 ms stall + black-frame window) is bypassed entirely.
        // Fall back to legacy loadFile when no warm pool decoder exists.
        const bool promoted = tryPromotePoolDecoderTo(newEntryIdx);
        if (!alive) return false;
        if (!promoted) {
            // Phase 1e Win #15 (Fix M) — keep the previous clip's last
            // displayed frame alive through resetDecoder so the GLPreview
            // doesn't flash black/empty during the loadFile latency window
            // (~60-145 ms for a typical proxy). Cleared again right after.
            m_retainLastFrameAcrossLoad = true;
            loadFile(next.filePath); // loadFile only reloads the video decoder; audio is driven by setAudioSequence
            if (!alive) return false;
            m_retainLastFrameAcrossLoad = false;
        }
    }

    if (newEntryIdx >= m_sequence.size()) {
        m_suppressUiUpdates = prevSuppress;
        return false;
    }
    if (newEntryIdx != m_activeEntry) {
        m_unreachedSyncUs = -1; // US-2400: another entry
        m_lastWindowSyncPlayheadUs = -1;
        m_lastWindowSyncEntry = -1;
    }
    m_monotonicEntry = -1;
    m_activeEntry = newEntryIdx;
    // US-T35 apply the new entry's per-clip video source transform to the
    // GL preview so each clip keeps its own scale/offset.
    // V3 sprint fix (architect NIT) — prefer edit-target transform on boundary
    // cross so a seek/advance while V3 is selected doesn't briefly flash V1's transform.
    if (m_glPreview) {
        const int displayIdx = (m_editTargetEntry >= 0
                                && m_editTargetEntry < m_sequence.size())
                               ? m_editTargetEntry
                               : newEntryIdx;
        const auto &targetE = m_sequence[displayIdx];
        m_glPreview->setVideoSourceTransform(targetE.videoScale, targetE.videoDx, targetE.videoDy);
        // Match the seek path's defensive un-bake — a paused boundary
        // crossing followed by a single-clip displayFrame would otherwise
        // render at viewport identity if the prior tick was composite.
        setCompositeBakedModeForDisplay(false);
    }
    const int64_t firstUs = wasPlaying ? firstUsAtOrAfter(next.timelineStart)
        : static_cast<int64_t>(next.timelineStart * AV_TIME_BASE);
    const Timeline *previewTimeline = this->previewTimeline();
    const int64_t startLocalUs = decodableSourcePositionUs(
        previewTimeline, next, firstUs,
        entryLocalPositionUs(newEntryIdx, firstUs),
        m_frameDurationUs, &m_reverseStates);
    const NestedPreview nestedMode =
        nestedSequencePreviewMode(previewTimeline, firstUs);
    const bool nestedSequencePreview = nestedMode != NestedPreview::None;
    if (!wasPlaying)
        m_timelinePositionUs = firstUs;
    if (!wasPlaying && snapToEntryStart && !nestedSequencePreview) {
        const int64_t startUs = firstUsAtOrAfter(next.timelineStart);
        // Present an ordinary boundary frame at the time the step will land on,
        // so GL evaluates the new entry's grade. The step handles nested cuts.
        if (startUs != m_timelinePositionUs
            && !nestedSequencePreviewActive(previewTimeline, startUs)) {
            m_timelinePositionUs = startUs;
        }
    }
    const auto presentStart = [&] {
        return seekInternal(startLocalUs, !nestedSequencePreview, true,
                            nestedMode == NestedPreview::KeepDecoder);
    };
    const auto rate = streamFrameRate();
    bool seekOk = wasPlaying
        ? m_deadline.handoffClip(rate.num, rate.den, firstUs,
                                 m_timelinePositionUs, presentStart)
        : presentStart();
    if (!alive) return false;
    if (m_v1Invalid) {
        m_suppressUiUpdates = prevSuppress;
        return false;
    }
    const bool nestedSequenceRendered = nestedSequencePreview
        && displayNestedSequenceFrameAt(
            previewTimeline, m_timelinePositionUs);
    if (!alive) return false;
    if (nestedSequenceRendered)
        seekOk = true;
    if (nestedSequencePreview && !nestedSequenceRendered)
        seekOk = seekInternal(startLocalUs, true, true);
    if (!alive) return false;
    if (m_glPreview && nestedSequenceRendered)
        setCompositeBakedModeForDisplay(true);
    if (!seekOk) {
        m_suppressUiUpdates = prevSuppress;
        return false;
    }

    // Video changes source here. Audio keeps its independent timeline schedule.
    m_timelinePositionUs = firstUs;

    // Run the auto-resume play() BEFORE the mixer seekTo below. AudioMixer
    // dedup branches all gate on m_playing.load(); calling seekTo first when
    // playback was paused mid-boundary would land in the unguarded full
    // sinkSnap->reset()+start() path and produce an OS-level click.
    //
    // Iteration 10 — auto-resume invariant on clip boundary. User report:
    // "クリップの切り替えの所で止まる、クリップの最初所に来たら自動で再生
    // される様には出来る？" Even with Iteration 9 hot-swap clean, a
    // subtle race in the playback chain (AudioMixer state callback,
    // tick safety-net, downstream UI signal) can
    // still flip m_playing back to false during the transition. Forcing
    // wasPlaying invariant here delivers the user's stated guarantee:
    // landing on a clip's first frame means playback continues. We bypass
    // play() to avoid Fix J's 200ms debounce + Fix L's re-anchor logic
    // (m_activeEntry is already correct so re-anchor is unnecessary).
    static const bool kBoundaryAutoresumeDisabled =
        qEnvironmentVariableIntValue("VEDITOR_BOUNDARY_AUTORESUME_DISABLE") != 0;
    if (!kBoundaryAutoresumeDisabled && keepPlaying()) {
        const bool wasNotPlaying = !m_playing;
        m_playing = true;
        if (wasNotPlaying) emit stateChanged(true);
        if (!alive) return false;
        if (m_mixer && keepPlaying()) m_mixer->play();
        if (!alive) return false;
    }

    if (m_mixer) {
        const bool continuousBoundary = wasPlaying && std::abs(m_playbackSpeed - 1.0) < 1e-6;
        m_mixer->seekTo(m_timelinePositionUs, continuousBoundary
            ? AudioMixer::SeekKind::ContinuousBoundary : AudioMixer::SeekKind::Committed);
        if (!alive) return false;
    }

    if (keepPlaying())
        m_playing = true;
    m_suppressUiUpdates = prevSuppress;
    // resetDecoder (called from loadFile) ran updatePlayButton with
    // m_playing=false and disabled the pause button. After we restore
    // m_playing above, sync the button enabled state again — otherwise
    // the user sees the pause button as un-clickable across every clip
    // boundary that crosses a file switch.
    updatePlayButton();
    if (!alive) return false;
    if (wasPlaying) {
        forceTimelineUiToCurrent();
        if (alive) scheduleNextFrame();
    } else {
        updatePositionUi();
    }
    return true;
}

bool VideoPlayer::tryPromotePoolDecoderTo(int newEntryIdx)
{
    QPointer<VideoPlayer> alive(this);
    asyncBarrier();
    if (!alive) return false;
    const V1Lease exclusive(this);
    // Phase 1e Win #16 (Iteration 9) — Premiere Pro-style decoder hot-swap.
    // Iterations 5-8 (Fix J/K/L/M) layered debounce / dedup / re-anchor /
    // last-frame-retention on top of advanceToEntry's loadFile call,
    // because that call took 60-200 ms on the main thread and forced the
    // UI / AudioMixer / GL pipeline into a series of stop-restart cycles
    // that each had their own race conditions. The actual fix is to
    // remove the loadFile from the boundary path entirely: when the next
    // entry's TrackDecoder has already been opened by handlePlaybackTick's
    // boundary preroll (or by V2+ overlay rendering), move its
    // formatCtx/codecCtx/frame/swFrame/packet straight into the V1 primary
    // slots and demote the old primary to the eviction grace pool. The
    // sub-ms pointer swap eliminates the underlying race.
    static const bool kHotSwapDisabled =
        qEnvironmentVariableIntValue("VEDITOR_HOTSWAP_DISABLE") != 0;
    if (kHotSwapDisabled) return false;
    if (newEntryIdx < 0 || newEntryIdx >= m_sequence.size()) return false;

    const PlaybackEntry next = m_sequence[newEntryIdx]; // Callbacks can replace m_sequence.
    const TrackKey nextKey{next.filePath, qRound64(next.clipIn * 1000.0),
                           next.sourceTrack, next.sourceClipIndex};

    auto it = m_trackDecoders.find(nextKey);
    if (it == m_trackDecoders.end()) return false;

    TrackDecoder *target = it.value();
    if (!target || !target->formatCtx || !target->codecCtx) return false;

    QElapsedTimer swapTimer;
    swapTimer.start();
    const int prevEntry = m_activeEntry;

    discardV1();
    if (!alive) return false;
    invalidateHistory();
    if (!alive) return false;
    m_displayFrame = {};
    m_backupFrame = {};
    m_displayTarget.reset();
    m_backupTarget.reset();
    auto lease = std::move(m_displayRef);
    m_displayEvent = {SeekPoint::Submit};
    lease.reset();
    if (!alive) return false;
    // Callbacks above and below can also edit the sequence and its pool.
    const auto pooled = [&] {
        if (!alive) return false;
        it = m_trackDecoders.find(nextKey);
        return it != m_trackDecoders.end() && it.value() == target;
    };
    if (!pooled()) return false;
    bindV1Format(m_codecCtx, m_hwPixFmt, m_v1Binding);
    if (!pooled()) return false;
    bindV1Format(target->codecCtx, target->hwPixFmt, target->binding);
    if (!pooled()) return false;
    observeV1(v1Event(V1TestPoint::BeforePrimarySwap));
    if (!pooled()) return false;

    // Release the slot the pool decoder was holding — primary doesn't go
    // through DecoderSlotManager (V1's slot is intentionally unmanaged).
    const int targetSlotId = static_cast<int>(qHash(nextKey));
    m_slotManager.releaseSlot(targetSlotId);
    m_slotIdToKey.remove(targetSlotId);
    av_frame_free(&m_lookahead);
    m_monotonicEntry = -1;

    // Demote the old primary into the eviction grace pool so any in-flight
    // tick that still has a stale pointer to its codec can finish before
    // the heavy avformat_close_input runs (graceTtlTicks=4 ≈ 4 ticks).
    if (prevEntry >= 0 && prevEntry < m_sequence.size()
        && m_formatCtx && m_codecCtx) {
        const PlaybackEntry &old = m_sequence[prevEntry];
        TrackDecoder *evicted = new TrackDecoder();
        evicted->sourceClipIndex = old.sourceClipIndex;
        evicted->sourceTrack = old.sourceTrack;
        evicted->filePath = m_loadedFilePath;
        evicted->clipIn = old.clipIn;
        evicted->formatCtx = m_formatCtx;
        evicted->interrupt = std::move(m_interrupt);
        evicted->codecCtx = m_codecCtx;
        evicted->binding = std::move(m_v1Binding);
        evicted->swsCtx = m_swsCtx;
        evicted->frame = m_frame;
        evicted->swFrame = m_swFrame;
        evicted->packet = m_packet;
        evicted->videoStreamIndex = m_videoStreamIndex;
        evicted->hwPixFmt = m_hwPixFmt;
        evicted->durationUs = m_durationUs;
        evicted->frameDurationUs = m_frameDurationUs;
        evicted->displayAspect = m_displayAspectRatio;
        evicted->currentPositionUs = m_currentPositionUs;
        evicted->lastFrameRgb = m_lastV1RawFrame;
        evicted->firstFrameDecoded = !m_lastV1RawFrame.isNull();
        evicted->graceTtlTicks = 4;

        m_evictionGracePool.append(evicted);
    } else {
        // No prior primary to demote — drop any stray state.
        if (m_swsCtx) { sws_freeContext(m_swsCtx); m_swsCtx = nullptr; }
        if (m_frame) av_frame_free(&m_frame);
        if (m_swFrame) av_frame_free(&m_swFrame);
        if (m_packet) av_packet_free(&m_packet);
        if (m_codecCtx) closeV1Codec(m_codecCtx, m_v1Binding);
        if (!pooled()) return false;
        if (m_formatCtx) avformat_close_input(&m_formatCtx);
    }

    m_trackDecoders.erase(it);
    const std::unique_ptr<TrackDecoder> shell(target);

    // Move target's contexts into primary slots. target's codecCtx already
    // has hw_device_ctx ref'd to m_sharedPoolHwDeviceCtx; legacy m_hwDeviceCtx
    // stays separate and continues to ref V1-only HW state. GLPreview's
    // interop binding is updated explicitly below (NIT-1) so the cache
    // re-keys on the pool device — sharedD3D11Device()'s legacy-first
    // fallback would otherwise leave the cache pointing at m_hwDeviceCtx.
    m_formatCtx = target->formatCtx;
    m_interrupt = std::move(target->interrupt);
    m_codecCtx = target->codecCtx;
    m_v1Binding = std::move(target->binding);
    // swsCtx is canvas-size-dependent — pool's may not match the primary
    // canvas. Free target's, leave m_swsCtx null so frameToImage rebuilds.
    if (target->swsCtx) sws_freeContext(target->swsCtx);
    m_swsCtx = nullptr;
    m_swsBuffer.reset();
    m_frameGeometryValid = false;
    m_frame = target->frame;
    m_swFrame = target->swFrame;
    m_packet = target->packet;
    m_videoStreamIndex = target->videoStreamIndex;
    m_hwPixFmt = target->hwPixFmt;
    m_durationUs = target->durationUs;
    m_lastFrameTimestamp = AV_NOPTS_VALUE;
    m_lastDecodedFramePtsUs = AV_NOPTS_VALUE;

    // A CodecClose observer can destroy the player. Transfer ownership before eviction.
    while (m_evictionGracePool.size() > 4) {
        TrackDecoder *oldest = m_evictionGracePool.takeFirst();
        if (oldest) {
            closeTrackDecoder(oldest);
            delete oldest;
            if (!alive) return false;
        }
    }

    m_ptsPeriodNs = 0;
    m_lastRawFrameDurationNs = 0;
    resetV1Cursor(true);
    if (!alive || !m_codecCtx) return false;
    updateStreamFrameRate();
    m_displayAspectRatio = target->displayAspect;
    m_currentPositionUs = target->currentPositionUs;
    m_loadedFilePath = next.filePath;
    m_stillImage = libavcore::isStillImage(m_loadedFilePath);
    // US-2400: a new decoder context; what it delivered last is not known here.
    m_deliveredPtsUs = -1;
    m_unreachedSyncUs = -1;
    m_lastWindowSyncPlayheadUs = -1;
    m_lastWindowSyncEntry = -1;

    if (!m_v1Enabled && m_codecCtx)
        m_codecCtx->opaque = nullptr;

    // Rebuild HDR metadata from the new primary's codec parameters,
    // mirroring loadFile's logic so downstream code sees identical fields.
    m_hdrInfo = {};
    if (m_formatCtx && m_videoStreamIndex >= 0
        && m_videoStreamIndex < static_cast<int>(m_formatCtx->nb_streams)) {
        auto *codecpar = m_formatCtx->streams[m_videoStreamIndex]->codecpar;
        m_hdrInfo.primaries = codecpar->color_primaries;
        m_hdrInfo.trc = codecpar->color_trc;
        m_hdrInfo.colorspace = codecpar->color_space;
        // Per-component (luma) depth — see loadFile note. pixfmtdepth is
        // null-safe and subsampling-correct (was av_get_bits_per_pixel/3).
        m_hdrInfo.bitDepth = pixfmtdepth::bitDepthFromPixFmt(codecpar->format);
        m_hdrInfo.isHdr = (codecpar->color_trc == AVCOL_TRC_SMPTE2084
                           || codecpar->color_trc == AVCOL_TRC_ARIB_STD_B67);
    }

    // UI updates that loadFile would normally fire — seekbar range and
    // duration signal anchored to the freshly-active file.
    if (!m_suppressUiUpdates) {
        m_seekBar->setRange(0, sliderPositionForUs(m_durationUs));
        if (sequenceActive()) {
            applySequenceSliderRange();
            emit durationChanged(static_cast<double>(m_sequenceDurationUs) / AV_TIME_BASE);
        } else {
            emit durationChanged(static_cast<double>(m_durationUs) / AV_TIME_BASE);
        }
        if (!alive) return false;
    }
    if (m_glPreview) {
        m_glPreview->setDisplayAspectRatio(
            m_projectOutputSize.isValid() ? effectiveDisplayAspectRatio()
                                          : m_displayAspectRatio);
#if defined(_WIN32)
        // The promoted decoder may use a different device from the legacy hint.
        void *poolDevice = veditor_avHwDeviceCtxToD3D11Device(m_sharedPoolHwDeviceCtx);
        m_glPreview->setSharedD3D11Device(poolDevice ? poolDevice : sharedD3D11Device());
#endif
    }

    qInfo() << "VideoPlayer::tryPromotePoolDecoderTo SWAPPED entry"
            << prevEntry << "->" << newEntryIdx
            << "file=" << next.filePath
            << "elapsed=" << swapTimer.elapsed() << "ms";
    return true;
}

void VideoPlayer::setCanvasSize(int width, int height)
{
    m_canvasWidth = width;
    m_canvasHeight = height;
    double ar = static_cast<double>(width) / height;
    // Per-canvas floor matches the constructor minimum so loading a clip
    // never grows the floor back up and trapping the user above 240x135.
    m_videoDisplay->setMinimumSize(
        qMin(240, width / 2),
        qMin(135, height / 2));
    if (m_currentFrameImage.isNull() && !m_rawFrameStale) {
        QString orientation = (ar > 1.0) ? "Landscape" : (ar < 1.0) ? "Portrait" : "Square";
        m_videoDisplay->setText(QString("%1x%2 %3\nDrop a video file or use File > Open")
            .arg(width).arg(height).arg(orientation));
    } else {
        if (m_projectOutputSize.isValid()) {
            if (!m_pendingSizeRefresh) {
                m_pendingSizeRefresh = true;
                QTimer::singleShot(0, this, [this]() {
                    m_pendingSizeRefresh = false;
                    if (m_job && m_job->target.epoch == m_contentEpoch) return;
                    refreshDisplayedFrame();
                });
            }
        } else {
            refreshDisplayedFrame();   // default project: synchronous, bit-identical
        }
    }
}

void VideoPlayer::setProjectOutputSize(const QSize &size)
{
    const QSize normalized = size.isValid() ? size : QSize();
    if (m_projectOutputSize == normalized)
        return;
    QPointer<VideoPlayer> alive(this);
    invalidateHistory();
    if (!alive) return;
    m_projectOutputSize = normalized;
    if (m_glPreview)
        m_glPreview->setDisplayAspectRatio(
            m_projectOutputSize.isValid() ? effectiveDisplayAspectRatio()
                                          : m_displayAspectRatio);
    if (m_projectOutputSize.isValid()) {
        if (!m_pendingSizeRefresh) {
            m_pendingSizeRefresh = true;
            QTimer::singleShot(0, this, [this]() {
                m_pendingSizeRefresh = false;
                // A seek dispatched with this output size already conforms
                // its result. Redrawing the previous frame would revoke it.
                if (m_job && m_job->target.epoch == m_contentEpoch) return;
                refreshDisplayedFrame();
            });
        }
    } else {
        refreshDisplayedFrame();   // default project: synchronous, bit-identical
    }
}

void VideoPlayer::play()
{
    startPlayback(/*bypassDebounce=*/false);
}

void VideoPlayer::startPlayback(bool bypassDebounce)
{
    if (m_v1Invalid) return;
    qInfo() << "VideoPlayer::play() entry m_playing=" << m_playing
            << "speed=" << m_playbackSpeed
            << "tlPos=" << m_timelinePositionUs
            << "activeEntry=" << m_activeEntry;
    const bool shapeTimelinePreview = sequenceActive()
        && timelineHasActiveShapeClip(previewTimeline(), m_timelinePositionUs);
    if ((!m_formatCtx || !m_codecCtx) && !shapeTimelinePreview) {
        qWarning() << "VideoPlayer::play() no decoder, abort";
        return;
    }

    if (m_playing || hasPendingPlayStart())
        return;

    // ADAPTIVE-1: 新しい再生セッションはフル品質から開始する。前回の再生で
    // 下がった scaleFactor を引き継がないよう policy をリセットする (guard 通過後
    // = 実際に再生を開始するときだけ。debounce/既再生の早期 return では触らない)。
    // 以降の tick が updateAdaptiveQuality() で実測に応じて再度ラダーを下げる。
    m_qualityPolicy.reset();
    m_adaptiveCanvasDivisor = 1;
    m_adaptiveQualityTier = 0;
    m_lastTickRenderMs = 0.0;

    // Phase 1e Win #12 — Fix J: collapse rapid play() bursts. The
    // tick safety-net auto-pauses
    // and stops the AudioMixer when a tick can't decode in time, which can
    // happen on the first tick after play() during a cold-open. Each
    // pause→play→pause cycle synchronously dispatches a QAudioSink stop/
    // start (~10-20 ms on the main thread) and the UI's button feedback
    // can re-emit play() before the cycle settles. Log
    // veditor_20260501_091710.log @ 09:20:18-19 caught 4 entries in 934 ms
    // → 10.7 s paintGL stall. A 200 ms window collapses the cascade while
    // still letting deliberate user pause→play sequences (~250 ms reaction
    // floor) through.
    static const bool kPlayDebounceDisabled =
        qEnvironmentVariableIntValue("VEDITOR_PLAY_DEBOUNCE_DISABLE") != 0;
    if (!bypassDebounce && !kPlayDebounceDisabled
        && m_lastPlayCallTimer.isValid()
        && m_lastPlayCallTimer.elapsed() < 200) {
        qInfo() << "VideoPlayer::play() debounced — within 200 ms of last call (elapsed="
                << m_lastPlayCallTimer.elapsed() << "ms)";
        return;
    }
    if (!bypassDebounce)
        m_lastPlayCallTimer.restart();

    // A deferred seek invalidates outstanding starts. Commit it before
    // anchoring the playhead and issuing this start's preroll generation.
    // Callbacks on the way can pause, seek or destroy the player. Each advances
    // the generation beyond what this start accounts for and withdraws it.
    QPointer<VideoPlayer> alive(this);
    const auto superseded = [&](uint64_t expected) {
        return !alive || m_startGeneration != expected;
    };
    if (m_asyncEnabled) {
        const auto entryGen = m_startGeneration;
        seekTrace(SeekPoint::PlayAccepted);
        if (superseded(entryGen)) return;
        // Settings can change while the seek timer is armed. Recheck admission
        // before handing play to async so a veto falls through to sync seek and start.
        if (m_target && m_target->precise && m_target->epoch != m_contentEpoch) {
            m_target = resolveAsync(m_target->request, true);
            if (!m_target) discardSeed();
            if (superseded(entryGen)) return;
        }
        if ((m_target && m_target->precise) || (m_job && m_job->target.precise && m_delivering)) {
            m_asyncPlay = true;
            ++m_startGeneration;
            if (m_target) {
                m_seekTimer->stop();
                performPendingSeek();
            }
            return;
        }
        if (m_job && m_asyncCommitted && m_job->target.precise) {
            m_asyncPlay = true;
            ++m_startGeneration;
            waitFirstReady();
            return;
        }
        if (m_target || m_job) {
            const auto wanted = m_target ? *m_target : m_job->target;
            // seek() itself invalidates the start exactly once.
            const auto seekGen = m_startGeneration + 1;
            seek(sliderPositionForUs(wanted.timeline));
            if (superseded(seekGen)) return;
            if (m_target) {
                m_asyncPlay = true;
                ++m_startGeneration;
                m_seekTimer->stop();
                performPendingSeek();
                return;
            }
        }
        // The barrier itself invalidates the start once if it cancels any of these.
        const auto startGen = m_startGeneration + (m_target || m_job || m_waitingForEpoch ? 1 : 0);
        if (asyncSeekBusy()) asyncBarrier();
        if (superseded(startGen)) return;
        const bool cachedStart = m_cacheDirty;
        if (m_asyncDirty && m_pendingSeekMs < 0 && !recoverAsync()) return;
        if (superseded(startGen)) return;
        if ((cachedStart || m_seedGen) && m_pendingSeekMs < 0) {
            ++m_startGeneration;
            m_asyncPlay = true;
            resumeAsync();
            return;
        }
    }
    if ((m_seekTimer && m_seekTimer->isActive()) || m_pendingSeekMs >= 0) {
        if (m_seekTimer) m_seekTimer->stop();
        if (!m_seekInProgress && m_pendingSeekMs >= 0) {
            // performPendingSeek() advances the generation once, then holds this
            // intent in m_retryPlayStart so that only a callback can change it.
            // Take it back here to start now instead of from its queued retry.
            const auto startGen = m_startGeneration + 1;
            m_asyncPlay = true;
            performPendingSeek();
            if (superseded(startGen) || m_pendingSeekMs >= 0) return;
            m_retryPlayStart = false;
        }
    }
    resetPerfSession();

    // Phase 1e Win #14 — Fix L: re-anchor m_activeEntry against the current
    // playhead before the first tick. Empirical log
    // veditor_20260501_105849.log @ 11:02:26-28 caught play() three times
    // in a row with `m_playing=false speed=1 tlPos=7540076009 activeEntry=0`,
    // i.e. the playhead is past entry 0's clipOut (ナイトレイン 6386 s) but
    // m_activeEntry still pointed at entry 0. handlePlaybackTick's
    // reachedEntryEnd path (line 2748) sees m_currentPositionUs ≥
    // entryEndLocalUs immediately, drops into the Stage 1+2 candidate
    // search, and — because findActiveEntryAt's strict `<` boundary at
    // line 778 misses the next entry whose timelineStart equals the
    // current entry's timelineEnd — falls into the end-of-sequence
    // pause() at line 2880. That leaves m_currentPositionUs pinned at
    // clipOut, m_activeEntry untouched, and the next play() click
    // re-enters the same loop. User-visible: "前の clip 終端で停止、再生
    // 押しなおしても動かない、seek bar を次 clip 上まで持って行ってから
    // 再生で 2 clip まで動く".
    //
    // Resolution: when the cached activeEntry is out-of-range or its
    // file-local clipOut has been reached, resolve the entry from the
    // current m_timelinePositionUs and route through seekToTimelineUs —
    // which handles loadFile + decoder seek + m_activeEntry assignment
    // atomically, and also kicks AudioMixer::seekTo so the master clock
    // re-anchors. Fall back to the entry's timelineStart if the cached
    // tlPos pre-dates it (defensive).
    static const bool kPlayReanchorDisabled =
        qEnvironmentVariableIntValue("VEDITOR_PLAY_REANCHOR_DISABLE") != 0;
    if (!kPlayReanchorDisabled && sequenceActive() && !m_sequence.isEmpty()) {
        bool entryStale = (m_activeEntry < 0 || m_activeEntry >= m_sequence.size());
        if (!entryStale) {
            const auto &ae = m_sequence[m_activeEntry];
            // Phase 1e Win #15 (Fix M): judge stale on the TIMELINE axis, not
            // file-local. The original Fix L test
            // `m_currentPositionUs >= ae.clipOut * AV_TIME_BASE` mixed two
            // different position spaces — m_currentPositionUs is the
            // *currently-loaded file's* local cursor, but resetDecoder
            // (VideoPlayer.cpp:1597) clears it back to 0 on every
            // loadFile, including loadFiles invoked from a cross-file seek
            // toward a later entry. Empirical log
            // veditor_20260501_113335.log @ 11:35:42-49 caught 12 play()
            // entries with `tlPos=6386090998 activeEntry=0` (entry 0
            // ナイトレイン timelineEnd=6386.09 s) and zero `Fix L:
            // re-anchor` lines — m_currentPositionUs had been reset to 0,
            // entryStale stayed false, the re-anchor never fired. Comparing
            // the timeline cursor against the active entry's timeline
            // [start, end) range removes that dependency: as long as the
            // playhead is outside the entry's own timeline range, the
            // entry is stale regardless of which file's cursor lives in
            // m_currentPositionUs.
            const int64_t aeStartUs = static_cast<int64_t>(ae.timelineStart * AV_TIME_BASE);
            const int64_t aeEndUs = static_cast<int64_t>(ae.timelineEnd * AV_TIME_BASE);
            entryStale = (m_timelinePositionUs < aeStartUs
                       || m_timelinePositionUs >= aeEndUs);
        }
        if (entryStale) {
            const int resolved = findActiveEntryAt(m_timelinePositionUs);
            if (resolved >= 0 && resolved < m_sequence.size()
                && resolved != m_activeEntry) {
                const int64_t startUs = static_cast<int64_t>(
                    m_sequence[resolved].timelineStart * AV_TIME_BASE);
                qInfo() << "VideoPlayer::play() Fix L/M: re-anchor activeEntry"
                        << m_activeEntry << "->" << resolved
                        << "tlPos=" << m_timelinePositionUs
                        << "currentPos=" << m_currentPositionUs;
                const auto pos = qMax(m_timelinePositionUs, startUs);
                if (resolveAsync(pos, true)) {
                    const auto seekGen = m_startGeneration + 1;
                    seek(sliderPositionForUs(pos));
                    if (superseded(seekGen)) return;
                    m_target = resolveAsync(pos, true);
                    m_asyncPlay = true;
                    ++m_startGeneration;
                    m_seekTimer->stop();
                    performPendingSeek();
                    return;
                }
                // Hold the intent like performPendingSeek(): the seek's own
                // invalidations skip it, so only a callback can withdraw it.
                const auto seekGen = m_startGeneration;
                const bool wasSeeking = std::exchange(m_seekInProgress, true);
                m_retryPlayStart = true;
                seekToTimelineUs(pos, /*precise=*/true);
                if (!alive) return;
                m_seekInProgress = wasSeeking;
                if (superseded(seekGen)) {
                    // A callback's seek could not arm the timer meanwhile.
                    if (!wasSeeking && m_pendingSeekMs >= 0 && m_seekTimer
                        && !m_v1Options.manualTimers)
                        m_seekTimer->start();
                    return;
                }
                m_retryPlayStart = false;
            }
        }
    }

    if (m_v1Invalid) return;
    const auto generation = ++m_startGeneration;
    if (m_mixer && m_audioSequenceHadEntries && m_playbackSpeed > 0.0 && !m_muted) {
        const auto cursor = m_timelinePositionUs;
        m_mixer->prerollBounded([self = QPointer<VideoPlayer>(this), generation, cursor]
                                (AudioMixer::PrerollResult) {
            if (self && self->m_timelinePositionUs == cursor)
                self->finishPlayStart(generation);
        });
        return;
    }
    finishPlayStart(generation);
}

bool VideoPlayer::hasPendingPlayStart() const
{
    return !m_playing && (m_asyncPlay || m_retryPlayStart
        || (m_mixer && m_mixer->prerollPending()));
}

void VideoPlayer::invalidatePlayStart()
{
    m_asyncPlay = false;
    ++m_startGeneration;
    m_retryPlayStart = false;
    if (m_mixer) m_mixer->cancelPreroll();
}

void VideoPlayer::queuePlayStartRetry()
{
    if (!m_retryPlayStart)
        return;
    // Timeline can deliver both schedules and the audio ramp settings in
    // one update. Start preroll once those synchronous changes have landed.
    QTimer::singleShot(0, this, [this, generation = m_startGeneration] {
        if (generation != m_startGeneration || !m_retryPlayStart)
            return;
        m_retryPlayStart = false;
        if (!m_playing && sequenceActive())
            startPlayback(/*bypassDebounce=*/true);
    });
}

void VideoPlayer::finishPlayStart(uint64_t generation)
{
    if (asyncSeekBusy()) return;
    QPointer<VideoPlayer> alive(this);
    {
        const V1Lease exclusive(this);
        if (generation != m_startGeneration || m_playing || m_v1Invalid) return;
        if (m_mixer && m_audioSequenceHadEntries && m_playbackSpeed > 0.0) {
            seekTrace(SeekPoint::MixerPlay, m_timelinePositionUs);
            if (!alive || generation != m_startGeneration || m_playing || m_v1Invalid) return;
            m_mixer->play();
        }
        if (!alive || generation != m_startGeneration || m_playing || m_v1Invalid) return;
        m_avSync.resetGuard(v1Now());
        m_playing = true;
        updatePlayButton();
        if (!alive || generation != m_startGeneration || !m_playing) return;
        emit stateChanged(true);
        // Direct slots can pause, seek, replace the sequence or destroy us.
        if (!alive || generation != m_startGeneration || !m_playing) return;
    }
    if (alive && generation == m_startGeneration && m_playing) restartPlaybackDeadline();
}

void VideoPlayer::pause()
{
    QPointer<VideoPlayer> alive(this);
    const uint64_t myPause = ++m_pauses; // Count before callbacks so seekV1 can undo just its own pause.
    const bool busy = asyncSeekBusy();
    const bool wasPlaying = m_playing;
    // Only a nested pause or a new play request withdraws this pause. A bare
    // seek also advances the generation, but the player must still stop.
    const auto supersededBeforeClear = [&](uint64_t sinceGen) {
        return m_pauses != myPause
            || (m_startGeneration != sinceGen
                && ((!wasPlaying && m_playing) || hasPendingPlayStart()));
    };
    const auto entryGen = m_startGeneration;
    seekTrace(SeekPoint::Pause);
    if (!alive || supersededBeforeClear(entryGen)) return;
    if (m_job) m_job->waiting = false;
    if (m_waitingForEpoch) returnFirstReservation();
    m_firstReadyAt = -1;
    // Proxy reconfiguration can immediately reissue a cancelled start.
    if (hasPendingPlayStart())
        m_lastPlayCallTimer.invalidate();
    invalidatePlayStart();
    const auto afterInvalidateGen = m_startGeneration;
    resetPerfSession(); // stop() also comes through pause().
    if (!busy) preserveV1();
    if (!alive || supersededBeforeClear(afterInvalidateGen)) return;
    m_v1Regular = false;
    m_deadline.pause();
    if (m_playbackTimer)
        m_playbackTimer->stop();

    m_playing = false;
    const auto supersededAfterClear = [&]() {
        return m_pauses != myPause || m_playing || hasPendingPlayStart();
    };
    m_audioHeld = false;
    if (busy && m_mixer) m_mixer->pause();
    if (!alive || supersededAfterClear()) return;
    // Populate CPU consumers without replacing the visible interop texture.
    // Leave stale set on failure so a later refresh can retry or seek.
    const bool materialized = m_rawFrameStale && hasCurrentInteropFrame() && materializeInteropFrame();
    if (!alive || supersededAfterClear()) return;
    if (materialized) {
        m_frameCompositedStale = false;
        emit frameComposited(m_currentFrameImage);
    } else if (m_frameCompositedStale && !m_currentFrameImage.isNull()) {
        m_frameCompositedStale = false;
        emit frameComposited(m_currentFrameImage);
    }
    if (!alive || supersededAfterClear()) return;
    updatePlayButton();
    if (!alive || supersededAfterClear()) return;
    emit stateChanged(false);
    if (!alive || supersededAfterClear()) return;
    if (!busy && m_mixer) m_mixer->pause();
}

bool VideoPlayer::stepLocal(qint64 us, Route route)
{
    if (m_asyncGen == UINT64_MAX || m_delivering || m_job || m_target) return false;
    const auto started = SeekJob::now();
    auto target = resolveAsync(us, true);
    if (!target || (sequenceActive() && target->entry != m_activeEntry)) return false;
    if (route == Route::Cache && cached(*target) == m_history.end()) return false;
    m_target = *target;
    m_ingressVeto = Reason::None;
    m_ingressNs = started;
    m_returnedNs = SeekJob::now();
    ++m_asyncGen;
    return dispatchAsync(route);
}

void VideoPlayer::stepForward()
{
    const bool eligible = m_asyncEnabled && !m_playing && !m_job && !m_v1Epoch
        && !m_waitingForEpoch && !m_v1Worker->busy() && !m_asyncDirty;
    const V1Lease exclusive(this);
    QPointer<VideoPlayer> alive(this);
    asyncBarrier(true);
    if (!alive) return;
    pause();
    if (!alive) return;
    // Frame-step is an immediate explicit action. Any deferred slider /
    // timeline seek left armed by m_seekTimer would otherwise fire
    // ~15 ms later and overwrite the stepped position with a stale
    // target. pause() does NOT stop m_seekTimer.
    if (m_seekTimer)
        m_seekTimer->stop();
    m_pendingSeekMs = -1;
    m_pendingSeekPrecise = false;

    if (eligible && m_seedGen) {
        const auto *head = m_v1Prefix.probe(0);
        if (head && head->frame.frame) {
            double delta;
            auto timing = nextV1Timing(head->frame.frame.get(), {m_lastDecodedFramePtsUs,
                m_lastFrameTimestamp, m_ptsPeriodNs}, delta);
            if (timing.timestamp != AV_NOPTS_VALUE && timing.sourceUs > m_lastDecodedFramePtsUs
                && (!sequenceActive() || m_activeEntry >= 0)) {
                const auto ui = sequenceActive() ? fileLocalToTimelineUs(m_activeEntry, timing.sourceUs)
                                                 : timing.sourceUs;
                if (stepLocal(ui, Route::Prefix) || !alive) return;
            }
        }
    }
    const bool recovering = m_asyncDirty;
    if (recovering && !recoverAsync()) return;
    if ((recovering || (m_seedGen && m_v1Prefix.size())) && !m_v1Invalid) {
        if (decodeNextFrame(true) && alive && sequenceActive() && m_mixer)
            m_mixer->seekTo(m_timelinePositionUs);
        return;
    }
    const int64_t step = m_frameDurationUs > 0 ? m_frameDurationUs : AV_TIME_BASE / 30;

    if (!sequenceActive()) {
        // Single-file mode — step within file-local coordinates.
        const int64_t target = qMin(m_durationUs > 0 ? m_durationUs - 1 : INT64_MAX,
                                    m_currentPositionUs + step);
        if (target <= m_currentPositionUs) return;
        seekInternal(target, /*displayFrame=*/true, /*precise=*/true);
        if (!alive || m_v1Invalid) return;
        m_currentPositionUs = target;
        updatePositionUi();
        return;
    }

    // Sequence mode — guarantee m_timelinePositionUs advances by `step`,
    // crossing clip boundaries / gaps as needed. The user invariant is
    // "1F never gets stuck except at timeline 0 / sequence end". To honour
    // it we (a) compute the desired new timeline position, (b) drive the
    // seek/advance through the existing infrastructure, then (c) FORCE
    // m_timelinePositionUs to the desired position even if updatePositionUi
    // reprojected it backward from m_currentPositionUs (the historic
    // forward-step revert path).
    const int64_t maxUs = m_sequenceDurationUs > 0
        ? m_sequenceDurationUs - 1 : INT64_MAX;
    // US-INT-2 Phase B: under a non-identity ramp, advancing the playhead
    // by `step` (= source-frame duration) in TIMELINE space does not land
    // on the next decoded source frame — a 2x ramp puts the next decoded
    // frame only step/2 timeline-us away, while a 0.5x ramp puts it 2*step
    // away. Walk through source space (entryLocalPositionUs → +step →
    // fileLocalToTimelineUs) so 1F→ matches the visible decoder advance for
    // ramped clips. Identity ramps short-circuit to the legacy timeline
    // arithmetic so the historic non-ramp invariants ("never stuck at
    // boundary", gap-cross behaviour) stay bit-exact.
    int64_t newPos;
    {
        const Timeline *timeline = previewTimeline();
        const bool activeReversed = m_activeEntry >= 0
            && m_activeEntry < m_sequence.size()
            && playbackEntryIsReversed(
                timeline, m_sequence[m_activeEntry], &m_reverseStates);
        const bool reverseTimelineDriven = activeReversed
            || timelineHasActiveReversedSequenceReference(
                timeline, m_timelinePositionUs);
        const bool haveRampHere = (m_activeEntry >= 0
                && m_activeEntry < static_cast<int>(m_speedRamps.size()))
            && !m_speedRamps[m_activeEntry].isIdentity()
            && !reverseTimelineDriven;
        if (haveRampHere) {
            const int64_t curSrc =
                entryLocalPositionUs(m_activeEntry, m_timelinePositionUs);
            const int64_t projected =
                fileLocalToTimelineUs(m_activeEntry, curSrc + step);
            // qMax(...+1, projected): the inverse-then-forward round trip
            // through SpeedRamp can land on the same us as m_timelinePositionUs
            // for sub-microsecond ramp+truncation residuals — guarantee at
            // least 1us forward progress so the user is never frame-stuck.
            newPos = qMin(maxUs,
                qMax<int64_t>(m_timelinePositionUs + 1, projected));
        } else {
            newPos = qMin(maxUs, m_timelinePositionUs + step);
        }
    }
    if (newPos == m_timelinePositionUs) return; // at end of sequence
    // US-2403: the playhead before the step (the decode below can reproject it).
    const int64_t fromUs = m_timelinePositionUs;
    // Resolve a cut without selecting an overlay that began inside the old entry.
    // cutUs is computed once by each caller and also used for its crossing test.
    const auto nextEntryAtCut = [this](int curIdx, int64_t cutUs) {
        const auto &cur = m_sequence[curIdx];
        const auto nonOverlap = [&](int i) {
            return i >= 0 && i < m_sequence.size() && i != curIdx
                && m_sequence[i].timelineStart >= cur.timelineEnd - 1e-6;
        };
        const int resolved = findActiveEntryAt(cutUs);
        if (nonOverlap(resolved))
            return resolved;
        const double cutSec = static_cast<double>(cutUs) / AV_TIME_BASE;
        for (int i = 0; i < m_sequence.size(); ++i) {
            if (nonOverlap(i) && cutSec >= m_sequence[i].timelineStart
                && cutSec < m_sequence[i].timelineEnd)
                return i;
        }
        return -1;
    };
    // US-2403: after advanceToEntry, which truncates the start, the step lands on the
    // first us of the entry, and an SSOT frame shown at the truncated time is shown at it.
    const auto landOnEntryStart = [this, &alive]() {
        const int64_t startUs = firstUsAtOrAfter(m_sequence[m_activeEntry].timelineStart);
        if (m_timelinePositionUs >= startUs)
            return;
        const int64_t truncUs = m_timelinePositionUs;
        m_timelinePositionUs = startUs;
        const Timeline *timeline = previewTimeline();
        if (nestedSequencePreviewActive(timeline, truncUs)
            != nestedSequencePreviewActive(timeline, startUs)) {
            // The truncated cut can still belong to A's SSOT while B is plain.
            // Re-enter the seek display path to replace that composite and baked mode.
            seekToTimelineUs(startUs, /*precise=*/true);
            if (!alive || m_v1Invalid) return;
            m_timelinePositionUs = startUs;
        } else if (nestedSequencePreviewActive(timeline, startUs)) {
            displayNestedSequenceFrameAt(timeline, startUs);
        }
        if (alive) forceTimelineUiToCurrent();
    };

    // Wave 39 (US-2403 G18 d3): stepping forward from inside a gap lands
    // cleanly on the next clip's first frame (never skipping it).
    if (isTimelinePositionInGap(fromUs)) {
        const int nextIdx = findActiveEntryAt(fromUs);
        if (nextIdx >= 0 && nextIdx < static_cast<int>(m_sequence.size())) {
            const int64_t startUs = firstUsAtOrAfter(m_sequence[nextIdx].timelineStart);
            seekToTimelineUs(startUs, /*precise=*/true);
            if (!alive || m_v1Invalid) return;
            m_timelinePositionUs = startUs;
            forceTimelineUiToCurrent();
            return;
        }
    }

    const int idx = findActiveEntryAt(newPos);
    if (idx >= 0 && idx < static_cast<int>(m_sequence.size())
        && m_activeEntry >= 0 && m_activeEntry < static_cast<int>(m_sequence.size())
        && idx != m_activeEntry) {
        const auto &cur = m_sequence[m_activeEntry];
        const auto &next = m_sequence[idx];
        if (next.timelineStart >= cur.timelineEnd - 1e-6) {
            // Non-overlap cross — clean snap to next entry's start.
            // US-2403: from inside the previous entry the step lands there, on the
            // next entry's first frame, whatever the target past it.
            const int64_t endUs = firstUsAtOrAfter(cur.timelineEnd);
            const bool fromInsideCur = fromUs < endUs;
            const int cutIdx = fromInsideCur ? nextEntryAtCut(m_activeEntry, endUs) : -1;
            const int nextIdx = fromInsideCur && cutIdx >= 0 ? cutIdx : idx;
            advanceToEntry(nextIdx, /*snapToEntryStart=*/fromInsideCur);
            if (!alive || m_v1Invalid) return;
            if (fromInsideCur)
                landOnEntryStart();
            // advanceToEntry sets m_timelinePositionUs to next.timelineStart.
            // For a gap-stretched step (target landed past next.timelineStart),
            // force forward so the user actually advances by `step`.
            if (!fromInsideCur && newPos > m_timelinePositionUs) {
                m_timelinePositionUs = newPos;
                forceTimelineUiToCurrent();
            }
            return;
        }
    }

    // Same-entry or overlap step — natural decode advances the file
    // decoder by exactly 1 frame, sidestepping precise-seek-within-GOP
    // rounding. Reproject from the actual decoded PTS so the timeline
    // axis tracks frame-rate accurately (avoids ~1-frame skew compounding
    // on VFR or 23.976 sources). Force-forward to newPos ONLY when the
    // reprojection went backward (reproject regression scenario).
    const Timeline *timeline = previewTimeline();
    const bool activeReversed = m_activeEntry >= 0
        && m_activeEntry < m_sequence.size()
        && playbackEntryIsReversed(
            timeline, m_sequence[m_activeEntry], &m_reverseStates);
    const bool reverseTimelineDriven = activeReversed
        || timelineHasActiveReversedSequenceReference(
            timeline, m_timelinePositionUs);
    // US-2302: the nested-sequence SSOT shows the frames where the helper says so,
    // decided at the step's target time (a step can enter an interval while the
    // active entry stays the same). Leaving an interval inside the active entry
    // seeks, so the flattened frame, the baked mode and the transform are set up
    // as a seek sets them.
    const bool ssotAtTarget = nestedSequencePreviewActive(timeline, newPos);
    const bool ssotAtCurrent =
        nestedSequencePreviewActive(timeline, m_timelinePositionUs);
    if (reverseTimelineDriven
        || (idx == m_activeEntry && ssotAtCurrent && !ssotAtTarget)) {
        seekToTimelineUs(newPos, /*precise=*/true);
        if (!alive || m_v1Invalid) return;
        m_timelinePositionUs = newPos;
        forceTimelineUiToCurrent();
        return;
    }
    // Into or inside an SSOT interval the decoder still advances one frame, as a
    // forward playback tick does: the flattened display deferred, then the SSOT.
    // US-2400: from the playhead's frame, where a seek may have left the decoder behind.
    const int64_t syncedUs = syncDecoderToPlayheadIfBehind(/*consumerDecodeFollows=*/true);
    if (!alive || m_v1Invalid || (syncedUs >= 0 && (m_v1Read == playback::V1PollKind::Error
        || m_v1Read == playback::V1PollKind::WouldBlock))) return;
    m_deferDisplayThisTick = ssotAtTarget;
    const bool advanced = decodeNextFrame(true);
    if (!alive) return;
    m_deferDisplayThisTick = false;
    if (!advanced && (m_v1Read == playback::V1PollKind::Error
        || m_v1Read == playback::V1PollKind::WouldBlock)) return;
    if (!advanced && syncedUs >= 0)
        rememberUnreachedDecoderSync(syncedUs);
    if (advanced) {
        const int64_t projected = (m_activeEntry >= 0
                && m_activeEntry < static_cast<int>(m_sequence.size()))
            ? fileLocalToTimelineUs(m_activeEntry, m_currentPositionUs)
            : newPos;
        // US-2403: a step from inside the active entry whose decoded frame lies at or
        // past the entry's end lands on the next entry's first frame, as a step whose
        // target reaches it does. The target can stop short of the end while the
        // decoder does not: seek(ms) floors to the millisecond, the truncated step
        // loses 1 us per step, and at a speed other than 1 a source frame spans
        // more or less than `step`.
        if (idx == m_activeEntry && m_activeEntry >= 0
            && m_activeEntry < static_cast<int>(m_sequence.size())) {
            const auto &cur = m_sequence[m_activeEntry];
            const int64_t endUs = firstUsAtOrAfter(cur.timelineEnd);
            const int nextIdx = nextEntryAtCut(m_activeEntry, endUs);
            if (nextIdx >= 0 && fromUs < endUs && projected >= endUs) {
                advanceToEntry(nextIdx, /*snapToEntryStart=*/true);
                if (!alive || m_v1Invalid) return;
                landOnEntryStart();
                return;
            }
        }
        m_timelinePositionUs = qMax(projected, newPos);
        if (!ssotAtTarget) {
            forceTimelineUiToCurrent();
            return;
        }
        if (!nestedSequencePreviewActive(timeline, m_timelinePositionUs))
            m_timelinePositionUs = newPos;
        if (displayNestedSequenceFrameAt(timeline, m_timelinePositionUs)) {
            if (alive) forceTimelineUiToCurrent();
            return;
        }
    }

    // EOF on the active source — fall back to seekToTimelineUs which
    // will hot-swap or loadFile if the resolved entry differs. After
    // it returns, force m_timelinePositionUs forward in case
    // updatePositionUi snapped it back.
    // US-2403: a step from the active entry's last frame whose source ends at the
    // entry's out point (EOF) lands on the next entry's first frame, as a step
    // whose decoded frame lies past the out point does.
    if (!advanced && idx == m_activeEntry && m_activeEntry >= 0
        && m_activeEntry < static_cast<int>(m_sequence.size())) {
        const auto &cur = m_sequence[m_activeEntry];
        const int64_t endUs = firstUsAtOrAfter(cur.timelineEnd);
        const int nextIdx = nextEntryAtCut(m_activeEntry, endUs);
        if (fromUs < endUs && newPos + step > endUs && nextIdx >= 0) {
            advanceToEntry(nextIdx, /*snapToEntryStart=*/true);
            if (!alive || m_v1Invalid) return;
            landOnEntryStart();
            return;
        }
    }
    seekToTimelineUs(newPos, /*precise=*/true);
    if (!alive || m_v1Invalid) return;
    if (m_timelinePositionUs < newPos) {
        m_timelinePositionUs = newPos;
        forceTimelineUiToCurrent();
    }
}

void VideoPlayer::stepBackward()
{
    const bool eligible = m_asyncEnabled && !m_playing && !m_job && !m_v1Epoch
        && !m_waitingForEpoch && !m_v1Worker->busy();
    QPointer<VideoPlayer> alive(this);
    asyncBarrier(eligible);
    if (!alive) return;
    const V1Lease exclusive(this);
    pause();
    if (!alive) return;
    if (m_seekTimer)
        m_seekTimer->stop();
    m_pendingSeekMs = -1;
    m_pendingSeekPrecise = false;
    const int64_t step = m_frameDurationUs > 0 ? m_frameDurationUs : AV_TIME_BASE / 30;
    if (sequenceActive()) {
        // US-INT-2 Phase B: ramp-aware backward step. Walk one source-frame
        // back through entryLocalPositionUs → -step → fileLocalToTimelineUs
        // so 1F← matches the previous decoded frame on ramped clips.
        // Identity ramps and entries outside m_speedRamps fall back to the
        // legacy timeline arithmetic for bit-exact compatibility.
        int64_t target;
        {
            const Timeline *timeline = previewTimeline();
            const bool activeReversed = m_activeEntry >= 0
                && m_activeEntry < m_sequence.size()
                && playbackEntryIsReversed(
                    timeline, m_sequence[m_activeEntry], &m_reverseStates);
            const bool reverseTimelineDriven = activeReversed
                || timelineHasActiveReversedSequenceReference(
                    timeline, m_timelinePositionUs);
            const bool haveRampHere = (m_activeEntry >= 0
                    && m_activeEntry < static_cast<int>(m_speedRamps.size()))
                && !m_speedRamps[m_activeEntry].isIdentity()
                && !reverseTimelineDriven;
            if (haveRampHere) {
                const int64_t curSrc =
                    entryLocalPositionUs(m_activeEntry, m_timelinePositionUs);
                const int64_t prevSrc = qMax<int64_t>(0, curSrc - step);
                const int64_t projected =
                    fileLocalToTimelineUs(m_activeEntry, prevSrc);
                // Mirror of stepForward's +1 floor: under near-zero local
                // speed the backward project can land on the same us; force
                // at least 1us regress so the user doesn't get stuck.
                target = qMax<int64_t>(0,
                    qMin<int64_t>(m_timelinePositionUs - 1, projected));
            } else {
                target = qMax<int64_t>(0, m_timelinePositionUs - step);
            }
        }
        if (eligible && target != m_timelinePositionUs && stepLocal(target, Route::Cache)) return;
        if (!alive) return;
        discardSeed();
        if (!alive) return;
        if (target == m_timelinePositionUs) return; // at start
        const bool landed = seekToTimelineUs(target, /*precise=*/true);
        if (!alive || m_v1Invalid) return;
        // A truncated source request can reproject just short of the
        // requested tick even when the decoded frame lands exactly on it.
        if (m_timelinePositionUs > target ||
            (landed && m_timelinePositionUs < target && m_lastDecodedFramePtsUs >= 0 &&
             fileLocalToTimelineUs(m_activeEntry, m_lastDecodedFramePtsUs) == target)) {
            m_timelinePositionUs = target;
            forceTimelineUiToCurrent();
        }
    } else {
        const int64_t target = qMax<int64_t>(0, m_currentPositionUs - step);
        if (eligible && target != m_currentPositionUs && stepLocal(target, Route::Cache)) return;
        if (!alive) return;
        discardSeed();
        if (!alive) return;
        seekInternal(target, /*displayFrame=*/true, /*precise=*/true);
        if (!alive || m_v1Invalid) return;
        m_currentPositionUs = target;
        updatePositionUi();
    }
}

// Force seekbar / time label / positionChanged signal to reflect the
// CURRENT m_timelinePositionUs without reprojecting from m_currentPositionUs.
// stepForward / stepBackward use this when they need to override the
// reproject-from-file-local that updatePositionUi() does in sequence mode.
void VideoPlayer::forceTimelineUiToCurrent()
{
    if (m_suppressUiUpdates) return;
    const int64_t displayUs = sequenceActive()
        ? m_timelinePositionUs : m_currentPositionUs;
    const int64_t totalUs = sequenceActive()
        ? m_sequenceDurationUs : m_durationUs;
    publishPosition(displayUs, totalUs);
}

void VideoPlayer::stop()
{
    QPointer<VideoPlayer> alive(this);
    asyncBarrier();
    if (!alive) return;
    invalidateHistory();
    if (!alive) return;
    const V1Lease exclusive(this);
    pause();
    if (!alive) return;
    // ADAPTIVE-1: 停止は静止画フル品質提示。品質ポリシーを 1.0 にリセットし、
    // 続く sequence-aware seek (performPendingSeek → seekInternal → displayFrame)
    // がフル解像度で 1 回だけ再描画されるようにする。新たな displayFrame 呼び出しや
    // 再描画ループはここでは起こさない (停止フリッカー修正の不変条件を維持)。
    m_qualityPolicy.reset();
    m_adaptiveCanvasDivisor = 1;
    m_adaptiveQualityTier = 0;
    m_lastTickRenderMs = 0.0;
    if (m_seekTimer)
        m_seekTimer->stop();
    // Rewind to the head. In sequence (timeline) mode the head is TIMELINE 0,
    // which MUST go through the sequence-aware seek path (seekToTimelineUs via
    // performPendingSeek). A raw file-local seekInternal(0) leaves the timeline
    // position projection stale — updatePositionUi() then rejects the large
    // delta, so the seek bar never returns to 0 and the preview can desync to a
    // black frame. Run the seek synchronously here exactly once.
    if (sequenceActive()) {
        m_pendingSeekMs = m_pendingSubMs = 0;
        m_pendingSeekPrecise = true;
        performPendingSeek();
    } else {
        seekInternal(0, true, true);
    }
    if (!alive || m_v1Invalid) return;
    // Discard any deferred scrub/preview seek left armed so it can't repaint
    // over the head frame after this returns (defence against the post-stop
    // repaint loop).
    if (m_seekTimer)
        m_seekTimer->stop();
    m_pendingSeekMs = -1;
    m_pendingSeekPrecise = false;
    if (m_mixer) {
        m_mixer->stop();
        m_mixer->seekTo(0);
    }
}

void VideoPlayer::seek(int positionMs)
{
    seekPreciseUs(qint64(qMax(0, positionMs)) * 1000);
}

void VideoPlayer::seekPreciseUs(qint64 us)
{
    const int positionMs = sliderPositionForUs(us);
    if (!beginAsync(us, true)) return;
    invalidatePlayStart();
    // In sequence mode positionMs is interpreted as TIMELINE ms (the slider
    // and Timeline both speak timeline coordinates). In legacy single-file
    // mode it's the file-local ms — performPendingSeek picks the right path.
    if (!sequenceActive() && (!m_formatCtx || !m_codecCtx))
        return;

    resetPerfSession();
    QPointer<VideoPlayer> alive(this);
    invalidateV1Retry();
    if (!alive) return;
    m_v1Regular = false;
    m_deadline.invalidate();
    m_pendingSeekMs = qMax(0, positionMs);
    m_pendingSubMs = int(us % 1000);
    m_pendingSeekPrecise = true;
    if (m_playbackTimer)
        m_playbackTimer->stop();

    if (!m_v1Options.manualTimers && !m_v1Options.manualSeekDispatch && !m_seekInProgress && m_seekTimer && !m_seekTimer->isActive())
        m_seekTimer->start();
    if (m_asyncEnabled) m_returnedNs = SeekJob::now();
}

void VideoPlayer::previewSeek(int positionMs)
{
    m_pendingSubMs = 0;
    if (!beginAsync(qint64(qMax(0, positionMs)) * 1000, false)) return;
    if (m_asyncEnabled) m_pendingSeekPrecise = false;
    invalidatePlayStart();
    if (!sequenceActive() && (!m_formatCtx || !m_codecCtx))
        return;

    resetPerfSession();
    QPointer<VideoPlayer> alive(this);
    invalidateV1Retry();
    if (!alive) return;
    m_v1Regular = false;
    m_deadline.invalidate();
    m_pendingSeekMs = qMax(0, positionMs);
    if (m_playbackTimer)
        m_playbackTimer->stop();

    if (!m_v1Options.manualTimers && !m_v1Options.manualSeekDispatch && !m_seekInProgress && m_seekTimer && !m_seekTimer->isActive())
        m_seekTimer->start();
    if (m_asyncEnabled) m_returnedNs = SeekJob::now();
}

void VideoPlayer::setPlaybackSpeed(double speed)
{
    if (qFuzzyIsNull(speed))
        speed = 1.0;

    const double prevSpeed = m_playbackSpeed;
    const double absSpeed = qBound(0.25, std::abs(speed), 16.0);
    const double newSpeed = speed < 0.0 ? -absSpeed : absSpeed;
    const bool changed = newSpeed != prevSpeed;
    QPointer<VideoPlayer> alive(this);
    if (changed) asyncBarrier();
    if (!alive) return;
    if (changed && newSpeed < 0.0) {
        preserveV1();
        if (!alive) return;
        invalidatePlayStart();
    }
    if (std::abs(prevSpeed - 1.0) >= 1e-6 && std::abs(newSpeed - 1.0) < 1e-6)
        m_avSync.resetGuard(v1Now());
    m_playbackSpeed = newSpeed;
    if (m_stats && std::abs(m_playbackSpeed - 1.0) >= 1e-6) {
        m_stats->invalidateAudio();
        if (changed && m_playing)
            refreshPerfHud(perfNowNs());
    }
    emit playbackSpeedChanged(m_playbackSpeed);
    if (!alive) return;

    if (changed && m_playing)
        restartPlaybackDeadline();
    if (!alive) return;

    if (m_mixer) {
        if (m_playbackSpeed < 0.0) {
            // Reverse playback: silence the mixer. We don't yet support
            // reverse audio — pause until forward playback resumes.
            m_mixer->pause();
        } else {
            // Re-anchor the mixer if we're coming out of reverse: the
            // video timeline cursor moved backward while the mixer was
            // paused, so resuming without a seek would play audio from
            // the pre-reverse position.
            if (prevSpeed < 0.0) {
                m_mixer->seekTo(m_timelinePositionUs);
            } else if (!hasPendingPlayStart()
                       && prevSpeed > 0.0 && std::abs(prevSpeed - 1.0) >= 1e-6
                       && std::abs(m_playbackSpeed - 1.0) < 1e-6) {
                // Audio stays at 1.0x. Re-anchor on return to 1.0x once
                // preroll no longer owns the start cursor.
                m_mixer->seekTo(sequenceActive() ? m_timelinePositionUs : m_currentPositionUs,
                                AudioMixer::SeekKind::Committed);
            }
            if (m_playing) {
                m_mixer->play();
            }
        }
    }
}

void VideoPlayer::speedUp()
{
    if (!m_playing) {
        const bool wasPending = hasPendingPlayStart();
        QPointer<VideoPlayer> alive(this);
        setPlaybackSpeed(1.0);
        if (!alive) return;
        startPlayback(/*bypassDebounce=*/wasPending);
        return;
    }

    if (m_playbackSpeed < 0.0)
        setPlaybackSpeed(1.0);
    else
        setPlaybackSpeed(qMin(16.0, m_playbackSpeed * 2.0));
}

void VideoPlayer::speedDown()
{
    if (!m_playing) {
        const bool wasPending = hasPendingPlayStart();
        QPointer<VideoPlayer> alive(this);
        setPlaybackSpeed(-1.0);
        if (!alive) return;
        startPlayback(/*bypassDebounce=*/wasPending);
        return;
    }

    if (m_playbackSpeed > 0.0)
        setPlaybackSpeed(-1.0);
    else
        setPlaybackSpeed(qMax(-16.0, m_playbackSpeed * 2.0));
}

void VideoPlayer::togglePlay()
{
    if (m_playing || hasPendingPlayStart()) {
        pause();
    } else {
        QPointer<VideoPlayer> alive(this);
        setPlaybackSpeed(1.0);
        if (alive) play();
    }
}

void VideoPlayer::setPreviewMaximized(bool maximized)
{
    if (m_previewMaximized == maximized) return;
    m_previewMaximized = maximized;
    if (m_maximizeButton) {
        QSignalBlocker block(m_maximizeButton);
        m_maximizeButton->setChecked(maximized);
        // Glyph swap: ⛶ (4 corners outward) when normal, ⤡ (4 corners
        // inward) when maximized — mirrors common video-player UX.
        m_maximizeButton->setText(maximized
            ? QString::fromUtf8("\xE2\xA4\xA1")    // ⤡
            : QString::fromUtf8("\xE2\x9B\xB6")); // ⛶
        m_maximizeButton->setToolTip(maximized
            ? QStringLiteral("プレビュー最大化解除 (Esc)")
            : QStringLiteral("プレビュー最大化 (Esc で解除)"));
    }
    emit previewMaximizeChanged(maximized);
}

void VideoPlayer::updateTimeLabel(int64_t displayUs, int64_t totalUs)
{
    const bool showHours = qMax(displayUs, totalUs) >= 3600LL * AV_TIME_BASE;
    m_timeLabel->setText(QStringLiteral("%1 / %2")
        .arg(formatTimestamp(displayUs, showHours), formatTimestamp(totalUs, showHours)));
}

void VideoPlayer::updatePlayButton()
{
    // The play button doubles as pause: flip its glyph and tooltip
    // depending on the current state. Stop stays always enabled.
    if (m_playButton) {
        m_playButton->setText(m_playing
            ? QString::fromUtf8("\xE2\x8F\xB8")    // ⏸ pause
            : QString::fromUtf8("\xE2\x96\xB6")); // ▶ play
        const QString action = m_playing ? QStringLiteral("一時停止") : QStringLiteral("再生");
        m_playButton->setAccessibleName(action);
        m_playButton->setToolTip(m_playing
            ? QStringLiteral("一時停止 (Space)")
            : QStringLiteral("再生 (Space)"));
        static const QString style = QStringLiteral(
            "QPushButton { background-color: %1; color: white; border: 1px solid %2;"
            "  border-radius: 4px; font-size: 16px; padding: 0; }"
            "QPushButton:hover { background-color: %3; }"
            "QPushButton:pressed { background-color: %4; }"
            "QPushButton:focus { border-color: white; }");
        static const QString playStyle = style.arg("#2563eb", "#75a7ff", "#296ade", "#1947a8");
        static const QString pauseStyle = style.arg("#04765f", "#53d8b3", "#068268", "#055342");
        const QString &buttonStyle = m_playing ? pauseStyle : playStyle;
        if (m_playButton->styleSheet() != buttonStyle)
            m_playButton->setStyleSheet(buttonStyle);
        m_playButton->setEnabled(true);
    }
    if (m_stopButton) m_stopButton->setEnabled(true);
}

void *VideoPlayer::sharedD3D11Device() const noexcept
{
#if defined(_WIN32)
    if (void *dev = veditor_avHwDeviceCtxToD3D11Device(m_hwDeviceCtx)) return dev;
    return veditor_avHwDeviceCtxToD3D11Device(m_sharedPoolHwDeviceCtx);
#else
    return nullptr;
#endif
}

void VideoPlayer::setScopesVisible(bool visible)
{
    m_scopesVisible = visible;
    if (visible && (asyncSeekBusy() || m_displayEvent.stage)) {
        if (m_frameCompositedStale && !currentPreviewPixels().isNull()) {
            m_frameCompositedStale = false;
            emit frameComposited(m_currentFrameImage);
        }
        return;
    }
    if (!visible) return;
    if (m_rawFrameStale) {
        refreshDisplayedFrame();
    } else if (m_frameCompositedStale && !m_currentFrameImage.isNull()) {
        m_frameCompositedStale = false;
        emit frameComposited(m_currentFrameImage);
    }
}

bool VideoPlayer::interopEligible(qint64 timelineUs, bool seek, bool p010,
                                  QStringList *vetoes, const SeekTarget *target) const
{
    const int entryIndex = target ? target->entry : m_activeEntry;
    // Playback short-circuits as usual. The selftest collects every applicable
    // veto at the seek decision, before CPU presentation changes the state.
    const auto initialVetoCount = vetoes ? vetoes->size() : 0;
#define INTEROP_VETO(condition) \
    if (condition) { \
        if (!vetoes) return false; \
        vetoes->append(QStringLiteral(#condition)); \
    }

    if (seek) {
        INTEROP_VETO(!target && !m_v1Exclusive);
        INTEROP_VETO(!target && !m_seekInProgress);
        INTEROP_VETO(m_lastDisplayWasSpecial);
        INTEROP_VETO(m_pendingSizeRefresh);
    } else {
        INTEROP_VETO(asyncSeekBusy() || m_v1Invalid || m_asyncDirty);
        INTEROP_VETO(!m_playbackTickInProgress);
        INTEROP_VETO(!m_playing);
        INTEROP_VETO(m_v1Exclusive);
        INTEROP_VETO(m_seekInProgress);
        INTEROP_VETO(m_pendingSeekMs >= 0);
    }
    INTEROP_VETO(m_playbackSpeed <= 0);
    INTEROP_VETO(m_interopRejectedForDecoder);
    INTEROP_VETO(m_decoderSyncing);
    INTEROP_VETO(m_stillImage);
    // The synthetic binding has no window or native device. Its presenter
    // accepts only the instrumented texture shape in submitInteropFrame.
    if (target && m_syntheticPool) return !seekFault(SeekFault::InteropVeto);
    INTEROP_VETO(!m_useGL);
    INTEROP_VETO(!m_glPreview);
    INTEROP_VETO(m_glPreview && !m_glPreview->isVisible());
    INTEROP_VETO(m_scopesVisible);
    INTEROP_VETO(m_deferDisplayThisTick);
    INTEROP_VETO(m_projectOutputSize.isValid());
    INTEROP_VETO(m_stillCompare.enabled);
    INTEROP_VETO(m_previewMaxLongSide > 0);
    INTEROP_VETO(!m_codecCtx);
    INTEROP_VETO(m_hwPixFmt != AV_PIX_FMT_D3D11);
    INTEROP_VETO(!sharedD3D11Device());
    INTEROP_VETO(m_hdrInfo.primaries == AVCOL_PRI_BT2020);
    INTEROP_VETO(m_hdrInfo.colorspace == AVCOL_SPC_BT2020_NCL);
    INTEROP_VETO(m_hdrInfo.colorspace == AVCOL_SPC_BT2020_CL);
    INTEROP_VETO(m_glPreview && !m_glPreview->isInteropAvailable());
    if (m_glPreview && !m_glPreview->allowsInteropProcessing(vetoes) && !vetoes)
        return false;
    INTEROP_VETO(clipidt::enabledFromEnv());
    INTEROP_VETO(clipodt::enabledFromEnv());

    INTEROP_VETO(seek && m_specialCompositeProvider && !m_specialNeedsCpu);
    INTEROP_VETO(m_specialNeedsCpu && m_specialNeedsCpu(timelineUs));
    const auto plainColor = [seek, p010](const clipcolor::ColorMeta &meta) {
        return meta.isDefault() || (seek && !meta.isHdr
            && meta.primaries == clipcolor::Primaries::Rec709
            && (meta.transfer == clipcolor::Transfer::sRGB || meta.transfer == clipcolor::Transfer::Rec709)
            && (meta.bitDepth == 8 || (p010 && meta.bitDepth == 10)));
    };
    DecodedLayer layer;
    const auto *timeline = previewTimeline();
    if (timeline) {
        INTEROP_VETO(timeline->projectCameraAt(timelineUs / 1e6).trueProjection);
        for (const auto &a : timeline->adjustmentLayers()) {
            INTEROP_VETO(timelineUs >= a.timelineStartUs && timelineUs < a.timelineEndUs);
        }
    }
    if (sequenceActive()) {
        const auto active = findActiveEntriesAt(timelineUs);
        const bool validEntry = entryIndex >= 0 && entryIndex < m_sequence.size();
        INTEROP_VETO(!validEntry);
        INTEROP_VETO(active.size() != 1);
        INTEROP_VETO(active.size() == 1 && active.front() != entryIndex);
        INTEROP_VETO(!target && timelineDrivenEntry());
        INTEROP_VETO(nestedSequencePreviewActive(timeline, timelineUs));
        INTEROP_VETO(hasClipLocalCpuFxAt(timelineUs));
        if (!validEntry) return false;
        const auto &e = m_sequence.at(entryIndex);
        if (seek) {
            INTEROP_VETO(isTimelinePositionInGap(timelineUs));
            INTEROP_VETO(e.filePath != m_loadedFilePath);
            INTEROP_VETO(extgen::isExternalGeneratorFilePath(e.filePath));
            INTEROP_VETO(isShapeClipEntry(timeline, e));
            INTEROP_VETO(playbackEntryIsReversed(timeline, e, &m_reverseStates));
            INTEROP_VETO(timelineHasActiveReversedSequenceReference(timeline, timelineUs));
            if (m_editTargetEntry >= 0 && m_editTargetEntry < m_sequence.size()) {
                const auto &edit = m_sequence.at(m_editTargetEntry);
                INTEROP_VETO(edit.videoScale != 1);
                INTEROP_VETO(edit.videoDx);
                INTEROP_VETO(edit.videoDy);
                INTEROP_VETO(edit.rotation2DDegrees);
            }
        }
        INTEROP_VETO(e.sourceTrack != 0);
        INTEROP_VETO(e.speed <= 0);
        INTEROP_VETO(e.opacity != 1);
        INTEROP_VETO(e.blendMode != BlendMode::Normal);
        INTEROP_VETO(e.videoScale != 1);
        INTEROP_VETO(e.videoDx);
        INTEROP_VETO(e.videoDy);
        INTEROP_VETO(e.rotation2DDegrees);
        INTEROP_VETO(!plainColor(e.colorMeta));
        INTEROP_VETO(e.isVfxFootage);
        INTEROP_VETO(entryIndex < m_speedRamps.size() && !m_speedRamps.at(entryIndex).isIdentity());
        layer.colorMeta = e.colorMeta;
        populateLayerMetadata(timeline, e, entryIndex, &layer);
        if (const auto *clip = clipForPlaybackEntry(timeline, e)) {
            // Live edits can precede the debounced PlaybackEntry refresh.
            INTEROP_VETO(!clip->visible);
            INTEROP_VETO(clip->videoScale != 1);
            INTEROP_VETO(clip->videoDx);
            INTEROP_VETO(clip->videoDy);
            INTEROP_VETO(clip->rotation2DDegrees);
            INTEROP_VETO(clip->opacity != 1);
            INTEROP_VETO(clip->blendMode != BlendMode::Normal);
            INTEROP_VETO(clip->isVfxFootage);
            INTEROP_VETO(clip->fitContain);
            INTEROP_VETO(clip->fitCover);
            INTEROP_VETO(!plainColor(clip->colorMeta));
            INTEROP_VETO(extgen::isExternalGeneratorFilePath(clip->filePath));
            INTEROP_VETO(!clip->layerStyle.isIdentity());
            INTEROP_VETO(clip->leadIn.type != TransitionType::None);
            INTEROP_VETO(clip->trailOut.type != TransitionType::None);
            INTEROP_VETO(clipanim::hasHslSecondaryKeyframes(*clip));
            INTEROP_VETO(clipanim::effectiveHslSecondaryAt(*clip, timelineUs / 1e6 - e.timelineStart).isActive());
        }
    }
    const auto c = playbackCanvasConditions(layer);
    const bool main10 = seek && p010 && !m_hdrInfo.isHdr && m_hdrInfo.bitDepth <= 10
        && !layer.colorMeta.isHdr && layer.colorMeta.bitDepth <= 10;
    INTEROP_VETO(!seek && !c.playback);
    INTEROP_VETO(c.text);
    INTEROP_VETO(c.hdr && !main10);
    INTEROP_VETO(c.matte);
    INTEROP_VETO(c.pixelDependent);
#undef INTEROP_VETO
    return !vetoes || vetoes->size() == initialVetoCount;
}

bool VideoPlayer::submitInteropFrame(AVFrame *frame, qint64 pts, qint64 logicalUs, bool seek, const SeekEvent *event)
{
    const auto *target = event ? m_presentTarget : nullptr;
    const auto decoded = event ? event->ptsUs : m_lastDecodedFramePtsUs;
    auto *vetoes = seek ? m_seekInteropVetoes : nullptr;
    const auto reject = [vetoes](const char *reason) {
        if (vetoes) vetoes->append(QString::fromLatin1(reason));
        return false;
    };
    if ((!target && frame != m_frame) || !frame || frame->format != AV_PIX_FMT_D3D11)
        return reject("invalid D3D11 frame");
    if (m_syntheticPool && event)
        return !frame->hw_frames_ctx && frame->buf[0] && frame->buf[0]->size == 32
            && frame->data[0] == frame->buf[0]->data;
    auto *frames = frame->hw_frames_ctx
        ? reinterpret_cast<AVHWFramesContext *>(frame->hw_frames_ctx->data) : nullptr;
    const bool p010 = frames && frames->sw_format == AV_PIX_FMT_P010;
    if (p010 && (!seek || primaryWantsRgba64()))
        return reject("P010 requires a seek and SDR output");
    if (!interopEligible(pts, seek, p010, vetoes, target))
        return reject("requested timeline position rejected");
    if (seek) {
        const auto mapped = sequenceActive()
            ? fileLocalToTimelineUs(target ? target->entry : m_activeEntry, decoded) : decoded;
        if (mapped != pts && !interopEligible(mapped, true, p010, vetoes, target))
            return reject("decoded frame timeline position rejected");
    }
    playback::Nv12Input input;
    if (!extractD3D11FrameRef(frame, input)) {
        m_interopRejectedForDecoder = true;
        return reject("extractD3D11FrameRef failed");
    }
    const auto sar = m_v1StreamSar.num > 0 && m_v1StreamSar.den > 0
        ? m_v1StreamSar : frame->sample_aspect_ratio;
    const double aspect = double(input.width) / qMax(1, input.height)
        * (sar.num > 0 && sar.den > 0 ? av_q2d(sar) : 1.0);
    if (event && m_job && m_v1Options.observeAsyncSeek) {
        input.lockObserver = [observe = m_v1Options.observeAsyncSeek, e = *event](int level, int code) mutable {
            e.point = level == 0 ? SeekPoint::FfmpegLock : level == 1 ? SeekPoint::DeviceLock : SeekPoint::WglLock;
            e.code = code;
            e.lockHeld = code == 0;
            observe(e);
        };
    }
    if (!event) changePerfStage(PerfStage::Compose);
    if (m_glPreview->displayD3D11Frame(input, aspect, pts)) {
        m_displayAspectRatio = aspect;
        m_gpuCursor = event ? event->cursor : m_v1Key;
        m_gpuSourceUs = logicalUs;
        m_gpuDecodedUs = decoded;
        m_gpuTimestamp = event ? (frame->best_effort_timestamp != AV_NOPTS_VALUE
            ? frame->best_effort_timestamp : frame->pts) : m_lastFrameTimestamp;
        m_rawFrameStale = true;
        m_frameCompositedStale = true;
        m_lastV1RawFrame = m_lastSourceFrame = m_currentFrameImage = {};
        m_lastSourceFrameHasBakedText = m_lastSourceFrameV1StabBaked = false;
        m_lastFrameOdtApplied = m_lastFrameTransitionsApplied = m_frameGeometryValid = false;
        if (event) return true;
        if (m_perfTick.active) {
            m_perfTick.path = PerfPath::Direct;
            m_perfTick.decodeDivisor = 1;
            m_perfTick.size = QSize(input.width, input.height);
        }
        recordPresentation(pts);
        changePerfStage(PerfStage::Other);
        return true;
    }
    // Only recheck on failure. Invalid depends solely on the input,
    // while setup, blit and registration failures must remain retryable.
    using Blitter = playback::D3D11Nv12Blitter;
    if (Blitter{}.inspect(input) == Blitter::Match::Invalid)
        m_interopRejectedForDecoder = true;
    if (!event) changePerfStage(PerfStage::Decode);
    return reject("displayD3D11Frame failed");
}

void VideoPlayer::displaySeekFrameConformed(const QImage &v1Image,
                                            qint64 displayTimelineUsec,
                                            SeekDisplayMode mode, DisplayPurpose purpose)
{
    const int entryIndex = m_presentTarget ? m_presentTarget->entry : m_activeEntry;
    const qint64 timelineUsec =
        resolvedDisplayTimelineUsec(displayTimelineUsec);
    const PlaybackEntry *entry = nullptr;
    if (sequenceActive()
        && entryIndex >= 0
        && entryIndex < m_sequence.size()) {
        entry = &m_sequence[entryIndex];
    }
    // A lone layer (any track, US-2301): the GL stabilizes it, unless the clip-local
    // CPU FX path already stabilized it before the FX (US-2204, preparePreviewClipFrame).
    const ClipInfo *seekClip = entry ? clipForPlaybackEntry(previewTimeline(), *entry) : nullptr;
    const bool v1StabBaked = seekClip && !seekClip->isAdjustment
        && hasClipLocalCpuFxAt(timelineUsec);
    // Match seekToTimelineUs's final ordinary-frame mode before GL reads
    // the uniforms. presentDisplay can still override it for special/still frames.
    if (mode == SeekDisplayMode::Timeline)
        setCompositeBakedModeForDisplay(false);
    if (!m_projectOutputSize.isValid()) {
        if (m_perfTick.active)
            m_perfTick.path = PerfPath::Direct;
        displayFrame(v1Image, false, timelineUsec, v1StabBaked);
        return;
    }

    const bool fitContain = entry ? entry->fitContain : false;
    const bool fitCover = entry ? entry->fitCover : false;
    {
        double insetFw = 1.0, insetFh = 1.0;
        if (fitContain && !fitCover) {
            snsfit::containContentInset(v1Image.size(), m_projectOutputSize, insetFw, insetFh);
        }
        if (m_glPreview)
            m_glPreview->setVideoContentInset(insetFw, insetFh);
    }
    QImage conformed = snsfit::maybeFit(v1Image, fitContain, fitCover, m_projectOutputSize);

    DecodedLayer layer;
    layer.rgb = conformed;
    layer.opacity = 1.0;
    if (entry) {
        layer.colorMeta = entry->colorMeta;
        applyLayerMotionOpacity(previewTimeline(),
                                *entry, timelineUsec, layer.opacity, &layer);
        populateLayerMetadata(previewTimeline(),
                              *entry, entryIndex, &layer);
    }
    layer.fitContain = fitContain;
    layer.fitCover = fitCover;
    layer.isFresh = true;

    const bool playbackUse = purpose == DisplayPurpose::Playback && m_playing
        && !m_seekInProgress && !m_projectOutputSize.isEmpty();
    QImage seekCanvas;
    int divisor = 1;
    if (playbackUse) {
        const QSize sourceSize = v1Image.size();
        const auto raster = playback::PlaybackPerfPolicy::canvas(
            m_projectOutputSize, playbackCanvasConditions(layer),
            canvasProxyDivisor(), m_adaptiveCanvasDivisor, &sourceSize);
        divisor = raster.divisor;
        if (!prepareCpuCanvas(raster.size))
            return;
    } else {
        seekCanvas = QImage(m_projectOutputSize, QImage::Format_ARGB32_Premultiplied);
    }
    if (m_perfTick.active) {
        m_perfTick.path = PerfPath::CPU;
        m_perfTick.canvasDivisor = divisor;
    }
    QImage &canvas = playbackUse ? m_canvasBase : seekCanvas;
    canvas.fill(Qt::black);
    QVector<DecodedLayer> singleLayer;
    singleLayer.append(layer);
    composeMultiTrackFrameInto(canvas, singleLayer);
    if (m_glPreview && mode == SeekDisplayMode::Default)
        setCompositeBakedModeForDisplay(true);
    m_lastFrameOdtApplied = false;
    displayFrame(canvas, false, timelineUsec, v1StabBaked);
}

bool VideoPlayer::pushActiveClipColorCorrectionToGlPreview()
{
    // Baked/composited frames already include per-clip grade. When the
    // user disables GPU preview effects, keep GLPreview's shader state
    // unchanged so static grade remains available through the legacy path.
    if (!m_useGL || !m_glPreview)
        return false;
    if (!m_gpuEffectsEnabled) {
        return false;
    }
    if (m_glPreview->compositeBakedMode())
        return false;
    if (!sequenceActive()
        || m_activeEntry < 0
        || m_activeEntry >= m_sequence.size()) {
        return false;
    }

    const Timeline *timeline = previewTimeline();
    const PlaybackEntry &entry = m_sequence[m_activeEntry];
    const ClipInfo *clip = clipForPlaybackEntry(timeline, entry);
    if (!clip)
        return false;

    const double clipLocalSec = entryClipLocalSeconds(entry, m_timelinePositionUs);
    const ColorCorrection effective =
        clipanim::effectiveColorCorrectionAt(*clip, clipLocalSec);
    m_glPreview->setColorCorrection(effective);
    return true;
}

void VideoPlayer::setParentAdmissionObservationForTest(bool enabled)
{
    m_parentAdmissionObservation = enabled;
    m_parentAdmissionRecords.clear();
}

QVector<VideoPlayer::ParentAdmissionRecord>
VideoPlayer::parentAdmissionRecordsForTest() const
{
    return m_parentAdmissionRecords;
}

void VideoPlayer::recordParentAdmissionForTest(
    const char *path, const QVector<DecodedLayer> &layers, QSize canvas)
{
    const QVector<clipgeom::ClipTransform> effective =
        effectiveLayerTransforms(layers, canvas);
    const quint64 serial = ++m_parentAdmissionSerial;
    for (int i = 0; i < layers.size(); ++i) {
        const DecodedLayer &layer = layers.at(i);
        ParentAdmissionRecord record;
        record.path = QString::fromLatin1(path);
        record.resolveSerial = serial;
        record.timelineUs = m_timelinePositionUs;
        record.canvas = canvas;
        record.adaptiveCanvasDivisor = m_adaptiveCanvasDivisor;
        record.layerIndex = i;
        record.sourceTrack = layer.sourceTrack;
        record.sourceClipIndex = layer.sourceClipIndex;
        record.parentClipId = layer.parentClipId;
        record.parentSourceIndex = layer.parentSourceIndex;
        record.parentHit = layer.parentHit;
        record.parentHitDecodable = layer.parentHitDecodable;
        record.parentLocalSeconds = layer.parentLocalSeconds;
        record.parentSourceSeconds = layer.parentSourceSeconds;
        record.localTransform = transformForLayer(layer);
        record.effectiveTransform = effective.value(i, record.localTransform);
        m_parentAdmissionRecords.append(record);
    }
}

bool VideoPlayer::pushActiveClipColorCorrectionToGlPreviewForTest(qint64 timelineUsec)
{
    const qint64 previousTimelineUsec = m_timelinePositionUs;
    m_timelinePositionUs = timelineUsec;
    const bool pushed = pushActiveClipColorCorrectionToGlPreview();
    m_timelinePositionUs = previousTimelineUsec;
    return pushed;
}

qint64 VideoPlayer::nextDecodedSourceUsForTest()
{
    QPointer<VideoPlayer> alive(this);
    if (asyncSeekBusy()) asyncBarrier();
    if (!alive) return -1;
    if (m_asyncDirty && !recoverAsync()) return -1;
    return decodeNextFrame(false) && alive ? m_currentPositionUs : -1;
}

// US-2202: the production compose + present on this player: the layers are
// composed onto a copy of `canvasBase` (the callers' black canvas, V1 among the
// layers with sequenceIdx == activeEntry) and the result goes through displayFrame
// as the SSOT / playback paths hand it over (overlays baked). US-2203 / US-2301:
// the keyed layers are stabilized before the composite as the playback tick and
// the paused refresh do (warpV1ForCpuComposite on their layers, before the fit).
QImage VideoPlayer::composeAndPresentForTest(const QImage &canvasBase,
                                             const QVector<DecodedLayer> &layers,
                                             const QVector<PlaybackEntry> &seq,
                                             int activeEntry, qint64 tlUs)
{
    m_sequence = seq;
    m_activeEntry = activeEntry;
    m_timelinePositionUs = tlUs;
    QVector<DecodedLayer> composed = layers;
    const bool v1StabBaked = warpV1ForCpuComposite(composed);
    QImage canvas = canvasBase.copy();
    composeMultiTrackFrameInto(canvas, composed);
    displayFrame(canvas, /*overlaysAlreadyBaked=*/true, tlUs, v1StabBaked);
    return canvas;
}

QImage VideoPlayer::displayFrameForTest(
    const QImage &composed, const QImage &neighbourLayer,
    const QVector<PlaybackEntry> &sequence, int activeEntry, qint64 timelineUsec,
    bool transitionsAlreadyApplied)
{
    VideoPlayer player;
    player.m_sequence = sequence;
    player.m_activeEntry = activeEntry;
    player.m_timelinePositionUs = timelineUsec;
    player.m_transitionNeighbourForTest = neighbourLayer;
    player.m_lastFrameTransitionsApplied = transitionsAlreadyApplied;
    player.displayFrame(composed, /*overlaysAlreadyBaked=*/true, timelineUsec,
                        /*v1StabBaked=*/false);
    return player.m_currentFrameImage;
}

// Display-local finalization shared by displayFrame and displaySpecialComposite:
// exposure aid, onion skin, safe zone and preview cap on a copy only.
QImage VideoPlayer::finalizeDisplayLocalCopy(QImage display) const
{
    if (m_exposureAidMode != exposureaid::AidMode::None && !display.isNull()) {
        display = exposureaid::apply(display, m_exposureAidMode, m_exposureAidConfig);
    }
    auto applyPreviewCap = [this](const QImage &src) {
        if (m_previewMaxLongSide > 0 && !src.isNull()
            && qMax(src.width(), src.height()) > m_previewMaxLongSide) {
            return (src.width() >= src.height())
                ? src.scaledToWidth(m_previewMaxLongSide, Qt::SmoothTransformation)
                : src.scaledToHeight(m_previewMaxLongSide, Qt::SmoothTransformation);
        }
        return src;
    };

    if (m_onionSkin.enabled && !display.isNull()) {
        // SAFE-ZONE: onion skin 有効時はユーザー指定どおり full-res の表示用コピーへ
        // セーフゾーンを先に焼き、ghost 合成後に PV-C 縮小する。書き出しは非通過。
        if (m_safeZonePlatform != safezone::Platform::None)
            display = safezone::apply(display, m_safeZonePlatform);

        // ONION-SKIN: renderFrameAt は独立した libav decoder を開く SSOT 経路。
        // 再生中は重い前後フレーム decode を避け、通常のプレビュー描画だけ継続する。
        if (!m_playing) {
            QVector<QImage> before;
            QVector<QImage> after;
            const Timeline *tl = previewTimeline();
            const qint64 durationUs = (m_sequenceDurationUs > 0)
                ? m_sequenceDurationUs
                : (tl ? static_cast<qint64>(tl->totalDuration() * AV_TIME_BASE) : 0);
            const qint64 frameUs = (m_frameDurationUs > 0)
                ? m_frameDurationUs
                : (AV_TIME_BASE / 30);
            const qint64 posUs = sequenceActive() ? m_timelinePositionUs : m_currentPositionUs;

            auto collectGhosts = [&](int count, int direction, QVector<QImage> *out) {
                if (!tl || !out || count <= 0 || durationUs <= 0 || frameUs <= 0)
                    return;
                for (int k = 1; k <= count; ++k) {
                    const qint64 targetUs = posUs + static_cast<qint64>(direction) * frameUs * k;
                    if (targetUs < 0 || targetUs > durationUs)
                        continue;
                    const QImage ghost = tlrender::renderFrameAt(tl, targetUs, display.size());
                    if (!ghost.isNull())
                        out->append(ghost);
                }
            };
            collectGhosts(qMax(0, m_onionSkin.framesBefore), -1, &before);
            collectGhosts(qMax(0, m_onionSkin.framesAfter), 1, &after);
            if (!before.isEmpty() || !after.isEmpty())
                display = onionskin::compose(display, before, after, m_onionSkin);
        }

        // PV-C: プレビュー最大解像度キャップ。onion skin 合成後の display 専用コピーにだけ
        // 縮小を掛け、GL アップロード/描画/スコープ前段の負荷を軽くする。
        display = applyPreviewCap(display);
    } else {
        // PV-C: プレビュー最大解像度キャップ。エイド適用後の display 専用コピーにだけ
        // 縮小を掛け、GL アップロード/描画/スコープ前段の負荷を軽くする。
        // m_currentFrameImage / frameComposited (上で full res 送出済) と書き出し
        // (renderFrameAt 系=この経路を通らない) は不変。0=無制限で従来ビット同一。
        display = applyPreviewCap(display);
        // SAFE-ZONE: SNS セーフゾーンオーバーレイ。display-local 適用のみ。export 非通過。
        if (m_safeZonePlatform != safezone::Platform::None && !display.isNull()) {
            display = safezone::apply(display, m_safeZonePlatform);
        }
    }
    return display;
}

void VideoPlayer::displayFrame(const QImage &image, bool overlaysAlreadyBaked,
                               qint64 displayTimelineUsec, bool v1StabBaked)
{
    const int entryIndex = m_presentTarget ? m_presentTarget->entry : m_activeEntry;
    const bool transitionsAlreadyApplied = m_lastFrameTransitionsApplied;
    m_lastFrameTransitionsApplied = false;
    undotrace::log("displayFrame:enter");
    const qint64 timelineUsec =
        resolvedDisplayTimelineUsec(displayTimelineUsec);
    if (m_perfTick.active && !image.isNull() && m_perfTick.decodeDivisor == 0)
        m_perfTick.decodeDivisor = 1; // No proxy conversion ran in this tick.
    if (m_perfTick.active && (m_perfTick.path == PerfPath::Cache || m_perfTick.path == PerfPath::GPU))
        m_perfTick.size = image.size(); // Before display-only scaling and overlays.
    m_rawFrameStale = false;
    m_frameCompositedStale = false;
    m_lastSourceFrame = image;
    m_lastSourceFrameHasBakedText = overlaysAlreadyBaked;
    m_lastSourceFrameV1StabBaked = v1StabBaked;
    QImage composed = composeFrameWithOverlays(image, overlaysAlreadyBaked);

    // Edge-attached transitions: FadeIn / FadeOut alpha-ramp against black.
    // CrossDissolve uses the timeline-overlap path — Timeline overlaps the
    // CrossDissolve pair so B is in m_sequence with timelineStart pulled
    // back by D, and the blend happens via harvestOverlayLayer below.
    if (!transitionsAlreadyApplied && !composed.isNull() && sequenceActive()
        && entryIndex >= 0 && entryIndex < m_sequence.size()) {
        const auto &e = m_sequence[entryIndex];
        const double T = static_cast<double>(m_presentTarget ? timelineUsec : m_timelinePositionUs)
                       / static_cast<double>(AV_TIME_BASE);
        const double remaining = e.timelineEnd - T;
        if (e.leadInType == TransitionType::FadeIn
            || e.trailOutType == TransitionType::FadeOut)
            composed = tlrender::applyEdgeFadeStep(composed, e, T);

        // Overlap blend for boundary transitions (CrossDissolve / Wipe /
        // Slide). Timeline pulled the next clip's timelineStart back by D
        // so we look up the same-track neighbour with a matching leadIn
        // type and blend its currently-playing frame via the type-specific
        // path inside OverlayRenderer::applyTransition.
        if (isOverlapTransition(e.trailOutType)
            && e.trailOutDuration > 0.0
            && remaining >= 0.0 && remaining < e.trailOutDuration) {
            int nextIdx = -1;
            const double overlapStart = e.timelineEnd - e.trailOutDuration;
            // eps covers floating-point rounding only — the search range
            // [overlapStart, e.timelineEnd] is the actual overlap window.
            const double eps = 1e-3;
            for (int i = 0; i < m_sequence.size(); ++i) {
                if (i == entryIndex) continue;
                const auto &c = m_sequence[i];
                if (c.sourceTrack != e.sourceTrack) continue;
                if (c.leadInType != e.trailOutType) continue;
                if (c.timelineStart >= overlapStart - eps
                    && c.timelineStart <= e.timelineEnd + eps) {
                    if (nextIdx < 0
                        || m_sequence[nextIdx].timelineStart > c.timelineStart) {
                        nextIdx = i;
                    }
                }
            }
            if (nextIdx >= 0) {
                DecodedLayer layer;
                if (harvestOverlayLayer(m_sequence[nextIdx], nextIdx, &layer)
                    && !layer.rgb.isNull()) {
                    const QImage neighbour = tlrender::prepareTransitionLayer(
                        snsfit::maybeFit(layer.rgb, layer.fitContain,
                                         layer.fitCover, composed.size()),
                        clipgeom::ClipTransform{layer.videoScale, layer.videoDx,
                                                layer.videoDy, layer.rotation2DDegrees},
                        composed.size());
                    composed = tlrender::applyOverlapTransitionStep(
                        composed, neighbour, e, T);
                }
            }
        }
    }

    // AR-2: ACES シーンリファード色管理を最終フレームへ適用する。enabled=false の
    // ときは一切呼ばず (applyPipelineToImage 自体も enabled=false なら no-op だが、
    // 関数呼び出しと QImage 共有コピーすら避けて従来パスとビット同一を厳守する)。
    // レガシー Exporter は Exporter 側でのみ適用するため、composeFrameWithOverlays /
    // renderFrameAt の共通コアには ACES を入れていない (二重適用回避)。
    if (m_acesPipeline.enabled && !composed.isNull() && !m_lastFrameOdtApplied) {
        composed = aces::applyPipelineToImage(composed, m_acesPipeline);
    }

    m_currentFrameImage = composed;
    if (!m_presentTarget) {
        QPointer<VideoPlayer> alive(this);
        const auto generation = m_asyncGen;
        emit frameComposited(composed);
        if (!alive || generation != m_asyncGen) return;
    }

    // US-1106: a paused frame shows the special composite (roto / matte /
    // time-remap ...) when the provider has one for this time. The ordinary
    // frame stays the frameComposited payload and m_currentFrameImage; only
    // the presented image is replaced.
    QImage special;
    if (!m_presentTarget && !m_playing && m_specialCompositeProvider && !m_inSpecialCompositeProvider
        && m_useGL && m_glPreview) {
        QScopedValueRollback<bool> guard(m_inSpecialCompositeProvider, true);
        special = m_specialCompositeProvider(timelineUsec);
    }
    presentDisplay(composed, timelineUsec, special, v1StabBaked);
}

// US-2202: the active entry's stabilizer for the GL: its keys, the size they
// were analysed at (the entry's filePath may be a smaller proxy) and the source
// time. US-2301: whichever track the entry is on, as the GL's single uStab is
// bound to the lone layer shown. US-2111: a shown special composite already has
// its layers stabilized on the CPU (buildSpecialClipComposite), so the GL warps
// nothing. US-2203: neither does a frame whose keyed layers are baked (`v1StabBaked`).
void VideoPlayer::pushV1StabilizerToGl(const PlaybackEntry &ae, bool special,
                                       bool v1StabBaked)
{
    if (special || v1StabBaked) {
        m_glPreview->setStabilizerKeyframes({});
        return;
    }
    m_glPreview->setStabilizerKeyframes(ae.stabilizerKeyframes);
    m_glPreview->setStabilizerSourceSize(ae.stabilizerSourceSize);
    m_glPreview->setStabilizerSourceTimeUs(v1StabilizerSourceUs(m_activeEntry));
}

// US-2301: an entry's keys are sampled at the position its decoder used
// (entryLocalPositionUs: reversed and speed-ramp aware), on every track.
qint64 VideoPlayer::v1StabilizerSourceUs(int entryIdx) const
{
    return entryLocalPositionUs(entryIdx, m_timelinePositionUs);
}

bool VideoPlayer::warpV1ForCpuComposite(QVector<DecodedLayer> &layers) const
{
    if (m_activeEntry < 0 || m_activeEntry >= m_sequence.size())
        return false;
    // US-2204: a frame with clip-local CPU FX has every keyed layer stabilized
    // before the FX in preparePreviewClipFrame (US-2301: on any track, alone or
    // not), so none is warped again here.
    if (hasClipLocalCpuFxAt(m_timelinePositionUs))
        return true;
    const bool overlay = std::any_of(
        layers.cbegin(), layers.cend(),
        [this](const DecodedLayer &L) { return L.sequenceIdx != m_activeEntry; });
    if (!overlay)
        return false;
    // The GL would warp the whole composite (the other layers too), so every layer
    // that carries keys is warped here, each at its own source time (US-2301), and
    // the GL gets no keys.
    for (DecodedLayer &L : layers) {
        if (L.rgb.isNull() || L.sequenceIdx < 0 || L.sequenceIdx >= m_sequence.size())
            continue;
        const PlaybackEntry &entry = m_sequence[L.sequenceIdx];
        if (entry.stabilizerKeyframes.isEmpty())
            continue;
        L.rgb = videopreview::warpV1LayerForPreview(L.rgb, entry,
                                                    v1StabilizerSourceUs(L.sequenceIdx));
    }
    return true;
}

void VideoPlayer::presentDisplay(const QImage &composed, qint64 timelineUsec,
                                 const QImage &special, bool v1StabBaked)
{
    const int entryIndex = m_presentTarget ? m_presentTarget->entry : m_activeEntry;
    // EXP-AID: 露出/フォーカス確認エイド (フォルスカラー / ゼブラ / フォーカスピーキング)。
    // これは画面確認専用のオーバーレイなので「表示用の一時コピー」にだけ適用し、
    // m_currentFrameImage / frameComposited のペイロード / 合成キャッシュ
    // (cachePreviewComposite は displayFrame より前で素のフレームを put 済み) は
    // 一切汚さない。mode == None (既定) のときは apply を呼ばず composed をそのまま
    // 使うので従来パスとビット同一・性能無影響。書き出し (renderFrameAt /
    // TimelineFrameRenderer / RenderQueue / Exporter) はこの経路を通らないため、
    // エイドが書き出し画に焼き込まれることはない。displayFrame 1 回あたりの画像
    // 加工が 1 つ増えるだけで、displayFrame の発火回数は不変 (1 tick = 最大 1 frame)。
    // 精度が必要なエッジ/輝度判定のためエイドは PV-C 縮小前の full res に適用し、
    // aid=None + cap=0 の既定パスは従来どおり composed をそのまま表示へ渡す。
    // STILLS-WIPE: the live side must be the same fully processed timeline
    // frame used by "現在フレームを書き出し" and still capture.  The decoded
    // preview image can still be raw and would otherwise receive the active
    // clip grade later in GLPreview.  Resolve only the display-local copy from
    // renderFrameAt; m_currentFrameImage, frameComposited, and preview caches
    // remain on the normal path, so comparison cannot affect export/cache.
    // US-1106: a special composite is not a timeline frame; it stays the live
    // side of the comparison instead of being replaced by renderFrameAt.
    QImage display = special.isNull()
        ? stillCompareDisplaySource(composed, timelineUsec)
        : finishSpecialComposite(special, timelineUsec);
    display = finalizeDisplayLocalCopy(display);

    // STILLS-WIPE: 保存スチルとの比較は display 専用コピーに 1 回だけ適用する。
    // m_currentFrameImage / frameComposited / 合成キャッシュは上で確定済みであり、
    // renderFrameAt / Exporter もこの経路を通らないため書き出しには影響しない。
    display = compositeStillCompare(display);
    if (m_perfTick.active && m_perfTick.path == PerfPath::Direct)
        m_perfTick.size = display.size();

    if (m_useGL && m_glPreview) {
        m_glPreview->setDisplayAspectRatio(effectiveDisplayAspectRatio());
        int hdrTransfer = 0;
        if (m_hdrInfo.isHdr) {
            if (m_hdrInfo.trc == AVCOL_TRC_SMPTE2084) hdrTransfer = 1;
            else if (m_hdrInfo.trc == AVCOL_TRC_ARIB_STD_B67) hdrTransfer = 2;
        }
        m_glPreview->setHdrTransfer(hdrTransfer);
        // US-INT-4: push the active entry's stabilizer keyframes (any track,
        // US-2301) and the current source time so GLPreview's binary-search
        // lookup can pick the matching keyframe and bake the inverse 2D affine
        // pre-warp.
        if (sequenceActive() && entryIndex >= 0 && entryIndex < m_sequence.size())
            pushV1StabilizerToGl(m_sequence[entryIndex], !special.isNull(),
                                 v1StabBaked);
        else
            m_glPreview->setStabilizerKeyframes({});
        // A clip-local CPU stack already includes each clip's grade/LUT and
        // ordered FX. Running the GL branch on that frame would reorder or
        // duplicate the stack and no longer match export.
        // US-1106: a special composite already holds every clip grade/FX, so
        // it is shown in baked mode. The next ordinary frame ends that state
        // (unless a playback path has since set the baked mode itself, which
        // clears the latch in setCompositeBakedModeForDisplay).
        const bool isSpecial = !special.isNull();
        if (isSpecial) {
            setCompositeBakedModeForDisplay(true);
            m_lastDisplayWasSpecial = true;
        } else {
            endSpecialDisplayLatch();
        }
        const bool glEffectsAlreadyBaked =
            updateGlEffectsForBakedDisplay(timelineUsec);
        if (!glEffectsAlreadyBaked)
            pushActiveClipColorCorrectionToGlPreview();
        if (stillCompareActive())
            applyStillCompareGlBypass();
        // ACES / exposure aids return straight RGBA8888 / ARGB32; GLPreview's
        // output stage reads premultiplied, so keep special alpha frames
        // premultiplied. Ordinary frames are uploaded unchanged.
        if (isSpecial && display.hasAlphaChannel()
            && display.format() != QImage::Format_ARGB32_Premultiplied)
            display = display.convertToFormat(QImage::Format_ARGB32_Premultiplied);
        undotrace::log("displayFrame:beforeGL");
        if (!m_presentTarget) {
            QPointer<VideoPlayer> alive(this);
            const auto gen = m_asyncGen;
            emit aboutToDisplayGlFrame(timelineUsec);
            if (!alive || gen != m_asyncGen) return;
        }
        m_glPreview->displayFrame(display, m_perfTick.active ? timelineUsec : -1);
        if (!m_presentTarget) recordPresentation(timelineUsec);
        undotrace::log("displayFrame:afterGL");
    } else {
        const QSize targetSize = fittedDisplaySize(m_videoDisplay->size());
        const QPixmap pixmap = QPixmap::fromImage(display);
        const auto scaled = pixmap.scaled(targetSize, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        m_videoDisplay->setPixmap(scaled);
        if (m_perfTick.active && !scaled.isNull())
            recordPerfPresentation(timelineUsec);
        if (!m_presentTarget) recordPresentation(timelineUsec);
    }
    changePerfStage(PerfStage::Other);
}

void VideoPlayer::setTextOverlays(const QVector<EnhancedTextOverlay> &overlays)
{
    m_textOverlays = overlays;
    // Drop the hidden-during-edit index if the overlay list shrank under it.
    if (m_hiddenTextOverlayIndex >= m_textOverlays.size())
        m_hiddenTextOverlayIndex = -1;
    refreshTextOverlayHits();
    refreshDisplayedFrame();
}

void VideoPlayer::refreshTextOverlayHits()
{
    if (!m_glPreview)
        return;
    QVector<GLPreview::TextOverlayHit> hits;
    hits.reserve(m_textOverlays.size());
    for (int i = 0; i < m_textOverlays.size(); ++i) {
        const auto &ov = m_textOverlays[i];
        if (!ov.visible || ov.text.isEmpty())
            continue;
        // Skip overlays whose rect dimensions are zero — they're auto-sized
        // at paint time and don't have a stable hit area until the frame
        // is rendered. Click-to-edit works for explicit-size overlays only.
        if (ov.width <= 0.0 || ov.height <= 0.0)
            continue;
        GLPreview::TextOverlayHit hit;
        hit.index = i;
        hit.text = ov.text;
        hit.normalizedRect = QRectF(ov.x, ov.y, ov.width, ov.height);
        hits.append(hit);
    }
    m_glPreview->setTextOverlayHitList(hits);
}

int VideoPlayer::previewEffectTargetEntryIndex(const Timeline *timeline) const
{
    int targetEntryIndex =
        m_editTargetEntry >= 0 && m_editTargetEntry < m_sequence.size()
        ? m_editTargetEntry : -1;
    if (targetEntryIndex < 0 && timeline) {
        const int selectedClip = timeline->selectedVideoClipIndex();
        for (int i = 0; i < m_sequence.size(); ++i) {
            const PlaybackEntry &candidate = m_sequence.at(i);
            if (candidate.sourceTrack == 0
                && candidate.sourceClipIndex == selectedClip) {
                targetEntryIndex = i;
                break;
            }
        }
    }
    if (targetEntryIndex < 0
        && m_activeEntry >= 0 && m_activeEntry < m_sequence.size()) {
        targetEntryIndex = m_activeEntry;
    }
    return targetEntryIndex;
}

bool VideoPlayer::activePreviewClipCpuStack(qint64 timelineUsec,
                                            int *targetEntryIndex) const
{
    if (targetEntryIndex)
        *targetEntryIndex = -1;

    const bool wantsPreviewFx = !m_fullPreviewEffects.isEmpty()
                                && (m_previewEffectsLive || !m_playing);
    const Timeline *timeline = previewTimeline();
    if (!wantsPreviewFx || !timeline || !sequenceActive())
        return false;

    const int target = previewEffectTargetEntryIndex(timeline);
    if (target < 0 || target >= m_sequence.size())
        return false;
    const double timelineSec =
        static_cast<double>(timelineUsec) / AV_TIME_BASE;
    const PlaybackEntry &targetEntry = m_sequence.at(target);
    if (timelineSec < targetEntry.timelineStart
        || timelineSec >= targetEntry.timelineEnd) {
        return false;
    }
    const ClipInfo *targetClip = clipForPlaybackEntry(timeline, targetEntry);
    if (!targetClip || targetClip->isAdjustment
        || isNullObjectEntry(targetEntry))
        return false;

    // A selected GPU-capable stack also belongs here when a sibling clip has
    // forced the complete frame onto CPU. The selected stack then has to be
    // rebuilt on its own clip instead of leaking through canvas-final FX.
    if (!hasClipLocalCpuFxAt(timelineUsec))
        return false;

    if (targetEntryIndex)
        *targetEntryIndex = target;
    return true;
}

bool VideoPlayer::hasClipLocalCpuFxAt(qint64 timelineUsec) const
{
    const Timeline *timeline = previewTimeline();
    if (!timeline || !sequenceActive())
        return false;

    const bool gpuAvailable = m_gpuEffectsEnabled && m_useGL && m_glPreview;
    int previewTarget = -1;
    const bool previewOverride = !m_fullPreviewEffects.isEmpty()
        && (m_previewEffectsLive || !m_playing);
    if (previewOverride) {
        previewTarget = previewEffectTargetEntryIndex(timeline);
        if (previewTarget >= 0 && previewTarget < m_sequence.size()) {
            const PlaybackEntry &entry = m_sequence.at(previewTarget);
            const double timelineSec =
                static_cast<double>(timelineUsec) / AV_TIME_BASE;
            const ClipInfo *clip = clipForPlaybackEntry(timeline, entry);
            if (timelineSec >= entry.timelineStart
                && timelineSec < entry.timelineEnd
                && clip && !clip->isAdjustment
                && !isNullObjectEntry(entry)) {
                const QVector<VideoEffect> evaluated =
                    effectivePreviewEffectsAt(
                        m_fullPreviewEffects, timeline, m_sequence,
                        timelineUsec, previewTarget);
                if (clip->hasPuppetPins() || tlrender::hasActiveMeshWarp(*clip)
                    || videopreview::stackRequiresClipLocalCpu(
                        evaluated, gpuAvailable)) {
                    return true;
                }
            }
        }
    }

    const QVector<int> activeEntries = findActiveEntriesAt(timelineUsec);
    for (int entryIndex : activeEntries) {
        if (previewOverride && entryIndex == previewTarget)
            continue;
        const PlaybackEntry &entry = m_sequence.at(entryIndex);
        const ClipInfo *clip = clipForPlaybackEntry(timeline, entry);
        if (!clip || clip->isAdjustment || isNullObjectEntry(entry))
            continue;
        const QVector<VideoEffect> evaluated = clipanim::effectiveEffectsAt(
            *clip, entryClipLocalSeconds(entry, timelineUsec));
        if (clip->hasPuppetPins() || tlrender::hasActiveMeshWarp(*clip)
            || videopreview::stackRequiresClipLocalCpu(
                evaluated, gpuAvailable)) {
            return true;
        }
    }
    return false;
}

QImage VideoPlayer::preparePreviewClipFrame(
    const QImage &source,
    const PlaybackEntry &entry,
    int entryIndex,
    double sourceSeconds,
    QSize sourceSize,
    qint64 timelineUsec,
    bool *clipFxApplied) const
{
    if (clipFxApplied)
        *clipFxApplied = false;

    QImage prepared = applyVfxFootageControls(source, entry);
    const Timeline *timeline = previewTimeline();
    const ClipInfo *sourceClip = clipForPlaybackEntry(timeline, entry);
    if (sourceClip && !sourceClip->isAdjustment) {
        const double clipLocalSec = entryClipLocalSeconds(entry, timelineUsec);
        const bool frameNeedsClipCpu = hasClipLocalCpuFxAt(timelineUsec);
        const bool previewOverride = !m_fullPreviewEffects.isEmpty()
            && (m_previewEffectsLive || !m_playing)
            && previewEffectTargetEntryIndex(timeline) == entryIndex;
        const ClipInfo previewClip = previewOverride
            ? remappedPreviewClip(*sourceClip, m_fullPreviewEffects)
            : *sourceClip;
        const bool hasEcho =
            tlrender::hasActiveEcho(previewClip, clipLocalSec)
            || tlrender::hasActiveRollingShutter(previewClip, clipLocalSec);

        if (frameNeedsClipCpu) {
            // Once one active stack needs CPU, GL grading/effects are disabled
            // for the composited frame. Bake every active clip independently
            // so [GPU FX, CPU FX] order, masks, and track isolation are kept.
            const QSize echoRenderSize = source.size();
            // US-2204: the stabilizer goes before the clip-local FX; the caller
            // hands the frame on as baked (clipFxApplied) so the GL warps nothing.
            // A stabilized echo sample is raw here: prepareClipForCpuComposite
            // warps it, then applies VFX / grade (export order). US-2301: every
            // entry that carries keys, on any track.
            const bool stabV1 = !entry.stabilizerKeyframes.isEmpty();
            tlrender::EchoFrameProvider echoFrameProvider;
            if (hasEcho) {
                const ClipInfo sourceClipSnapshot = *sourceClip;
                echoFrameProvider =
                    [timeline, sourceClipSnapshot, echoRenderSize, timelineUsec, stabV1](
                        double sampleSourceSec, double sampleLocalSec) -> QImage {
                        return tlrender::renderClipSourceFrameForEcho(
                            timeline, sourceClipSnapshot, sampleSourceSec,
                            sampleLocalSec, echoRenderSize, timelineUsec,
                            /*prepare=*/!stabV1);
                    };
            }
            const QVector<Mask> masks = previewMasksForFrame(
                *sourceClip, sourceSeconds, sourceSize, source.size());
            // Wave 25 (C-03): pass RampSourceMapping for ramped Echo / RollingShutter
            // clips so preview matches TimelineFrameRenderer inside borrowed intervals.
            OverlapInterval rampInterval{};
            tlrender::RampSourceMapping rampMap{};
            const tlrender::RampSourceMapping *rampMapPtr = nullptr;
            if (hasEcho && !sourceClip->speedRamp.isIdentity()
                && sourceClip->timeRemapCurve.keys.isEmpty()
                && !sourceClip->reversed && !sourceClip->isSequenceReference()) {
                rampInterval.timelineStart = entry.timelineStart;
                rampInterval.timelineEnd = entry.timelineEnd;
                rampInterval.clipIn = entry.clipIn;
                rampInterval.clipOut = entry.clipOut;
                rampInterval.speed = entry.speed;
                rampMap.interval = &rampInterval;
                rampMap.localOffsetSec = 0.0;
                rampMapPtr = &rampMap;
            }
            prepared = videopreview::prepareClipForCpuComposite(
                source, previewClip, clipLocalSec, sourceSeconds,
                echoFrameProvider, masks, stabV1 ? &entry : nullptr,
                entry.sourceTrack, rampMapPtr);
            if (clipFxApplied)
                *clipFxApplied = true;
            return prepared;
        }
    }

    // The legacy frame path remains untouched unless an enabled active effect
    // explicitly required clip-local CPU processing above.
    return applyPreviewClipMask(
        prepared, timeline, entry, sourceSeconds, sourceSize);
}

QImage VideoPlayer::composeFrameWithOverlays(const QImage &source,
                                             bool textAlreadyBaked) const
{
    if (source.isNull())
        return source;

    const qint64 previewTimelineUsec =
        sequenceActive() ? m_timelinePositionUs : m_currentPositionUs;
    const bool clipFxHandledPerClip =
        hasClipLocalCpuFxAt(previewTimelineUsec);
    const QVector<VideoEffect> &cpuPreviewStack = m_previewEffects;
    const bool wantsPreviewFx = !cpuPreviewStack.isEmpty()
                                && (m_previewEffectsLive || !m_playing);
    // Every active layer was already graded and FX-processed when the frame
    // took the clip-local CPU path. Reapplying the selected stack here would
    // duplicate it and leak it into sibling tracks.
    QVector<VideoEffect> previewEffects =
        wantsPreviewFx && !clipFxHandledPerClip
        ? effectivePreviewEffectsAt(cpuPreviewStack,
                                    previewTimeline(),
                                    m_sequence,
                                    previewTimelineUsec)
        : QVector<VideoEffect>();
    // A clip-local stack whose target entry is inactive at this time must not
    // fall back to the canvas either: FilmGrain would cover sibling tracks and
    // Echo would silently no-op. shouldApplyCanvasPreviewStack keeps the
    // single-file legacy path unchanged.
    const bool canvasGpuAvailable =
        m_gpuEffectsEnabled && m_useGL && m_glPreview;
    if (!videopreview::shouldApplyCanvasPreviewStack(
            previewEffects, canvasGpuAvailable, clipFxHandledPerClip,
            sequenceActive())) {
        previewEffects.clear();
    }
    const bool applyPreviewFx = !previewEffects.isEmpty();

    // Preview proxy: only shrink during playback, keep paused frames full-res.
    const int proxy = (applyPreviewFx && m_playing) ? qMax(1, m_proxyDivisor) : 1;
    auto runProxy = [proxy, &previewEffects](const QImage &img) {
        if (proxy <= 1)
            return VideoEffectProcessor::applyEffectStack(
                img, ColorCorrection(), previewEffects);
        const QImage small = img.scaled(img.width() / proxy, img.height() / proxy,
                                        Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        const QImage processed = VideoEffectProcessor::applyEffectStack(
            small, ColorCorrection(), previewEffects);
        return processed.scaled(img.width(), img.height(),
                                Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    };

    if (textAlreadyBaked || m_textOverlays.isEmpty()) {
        if (!applyPreviewFx) return source;
        return runProxy(source);
    }

    const QImage composed = bakeTextOverlaysForDisplay(source, previewTimelineUsec);
    if (applyPreviewFx)
        return runProxy(composed);
    return composed;
}

QImage VideoPlayer::bakeTextOverlaysForDisplay(const QImage &source,
                                               qint64 timelineUsec) const
{
    const double nowSec = static_cast<double>(timelineUsec) / AV_TIME_BASE;

    // US-T32 WYSIWYG: the inline text tool draws at the literal pointSize
    // in widget coordinates. When compose bakes overlays into the source
    // image at (W,H) and GLPreview later scales it to the current letterbox
    // for display, the display scale is letterboxH/H. To land at the same
    // visible pointSize we inverse-scale by H/letterboxH so the committed
    // text matches the inline input size 1:1 on screen. (Headless / export:
    // m_glPreview is null -> letterboxH = H -> fontScale = 1.0, which is
    // exactly what the SSOT renderer passes textbake::bakeOverlays directly.)
    const double H = static_cast<double>(source.height());
    double letterboxH = H;
    if (m_glPreview) {
        const QRectF lb = m_glPreview->letterboxRect();
        if (lb.height() > 0.0 && std::isfinite(lb.height()))
            letterboxH = lb.height();
    }
    const double fontScale = (letterboxH > 0.0) ? (H / letterboxH) : 1.0;

    // The actual fonts/keyframe/outline/gradient bake is the SINGLE shared
    // implementation textbake::bakeOverlays (extracted verbatim from this
    // function). The SSOT renderer's worker-thread export path calls the
    // SAME function directly (no VideoPlayer / no QWidget off the GUI
    // thread), so an exported frame's text pixel-matches this preview bake
    // by construction.
    return textbake::bakeOverlays(
        source, m_textOverlays, nowSec, m_hiddenTextOverlayIndex, fontScale);
}

// US-1106: the special composite's share of displayFrame's frame finishing:
// title bake and ACES. No preview FX and no transitions (the special
// composite already holds every clip FX).
QImage VideoPlayer::finishSpecialComposite(const QImage &frame,
                                           qint64 timelineUsec) const
{
    QImage finished = frame;
    if (!m_textOverlays.isEmpty())
        finished = bakeTextOverlaysForDisplay(finished, timelineUsec);
    if (m_acesPipeline.enabled && !m_lastFrameOdtApplied)
        finished = aces::applyPipelineToImage(finished, m_acesPipeline);
    return finished;
}

void VideoPlayer::setHiddenTextOverlayIndex(int index)
{
    if (m_hiddenTextOverlayIndex == index) return;
    m_hiddenTextOverlayIndex = index;
    refreshDisplayedFrame();
}

// US-WIRE-3: enter region picker mode. Creates a transparent overlay on
// top of GLPreview; the user drags a rectangle on it and the callback
// receives the QRect in source-frame pixel coordinates.
void VideoPlayer::enterRegionPickerMode(std::function<void(QRect)> callback)
{
    exitWbEyedropperMode();
    exitRegionPickerMode();
    if (!callback || !m_glPreview) return;
    m_regionPickerCallback = std::move(callback);
    m_regionPickerActive = true;

    // Find the QStackedWidget that parents GLPreview so we can match
    // the overlay geometry exactly to GLPreview's widget rect.
    QStackedWidget *stack = qobject_cast<QStackedWidget *>(m_glPreview->parentWidget());
    QRect overlayGeo = stack ? stack->geometry() : m_glPreview->geometry();

    auto *picker = new RegionPickerOverlay(this);
    m_regionPickerOverlay = picker;
    m_regionPickerOverlay->setGeometry(overlayGeo);

    picker->setCallback([this](QRect widgetRect) {
        if (!m_regionPickerCallback) return;

        if (widgetRect.isNull()) {
            m_regionPickerCallback = nullptr;
            exitRegionPickerMode();
            return;
        }

        // Map from widget (overlay) coordinates → source-frame pixel
        // coordinates using GLPreview's letterbox rect.
        QRectF lb = m_glPreview ? m_glPreview->letterboxRect() : QRectF();
        int srcW = (m_codecCtx && m_v1Width > 0)
                       ? m_v1Width : m_canvasWidth;
        int srcH = (m_codecCtx && m_v1Height > 0)
                       ? m_v1Height : m_canvasHeight;

        QRect mapped = widgetRect;
        if (lb.width() > 1.0 && lb.height() > 1.0) {
            double sx = static_cast<double>(srcW) / lb.width();
            double sy = static_cast<double>(srcH) / lb.height();
            int mx = qMax(0, qRound((widgetRect.x() - lb.x()) * sx));
            int my = qMax(0, qRound((widgetRect.y() - lb.y()) * sy));
            int mw = qMin(srcW - mx, qMax(1, qRound(widgetRect.width() * sx)));
            int mh = qMin(srcH - my, qMax(1, qRound(widgetRect.height() * sy)));
            mapped = QRect(mx, my, mw, mh);
        }

        m_regionPickerCallback(mapped);
        exitRegionPickerMode();
    });

    m_regionPickerOverlay->show();
    m_regionPickerOverlay->raise();
    m_regionPickerOverlay->setFocus();
}

void VideoPlayer::exitRegionPickerMode()
{
    m_regionPickerActive = false;
    m_regionPickerCallback = nullptr;
    if (m_regionPickerOverlay) {
        m_regionPickerOverlay->deleteLater();
        m_regionPickerOverlay = nullptr;
    }
}

void VideoPlayer::enterWbEyedropperMode(std::function<void(QColor)> callback)
{
    exitRegionPickerMode();
    exitWbEyedropperMode();
    if (!callback || !m_glPreview)
        return;

    m_wbEyedropperCallback = std::move(callback);
    m_wbEyedropperActive = true;
    QPointer<VideoPlayer> alive(this);
    if (m_rawFrameStale) refreshDisplayedFrame();
    if (!alive) return;

    QStackedWidget *stack = qobject_cast<QStackedWidget *>(m_glPreview->parentWidget());
    const QRect overlayGeo = stack ? stack->geometry() : m_glPreview->geometry();

    auto *picker = new WbEyedropperOverlay(this);
    m_wbEyedropperOverlay = picker;
    m_wbEyedropperOverlay->setGeometry(overlayGeo);

    picker->setCallback([this](QPoint widgetPos) {
        if (!m_wbEyedropperCallback)
            return;

        QColor sampled;
        if (widgetPos.x() >= 0 && widgetPos.y() >= 0
            && m_glPreview && !m_currentFrameImage.isNull()) {
            const QRectF lb = m_glPreview->letterboxRect();
            if (lb.width() > 1.0 && lb.height() > 1.0
                && lb.contains(QPointF(widgetPos))) {
                const int srcW = m_currentFrameImage.width();
                const int srcH = m_currentFrameImage.height();
                const double sx = static_cast<double>(srcW) / lb.width();
                const double sy = static_cast<double>(srcH) / lb.height();
                const int px = qBound(0, static_cast<int>((widgetPos.x() - lb.x()) * sx), srcW - 1);
                const int py = qBound(0, static_cast<int>((widgetPos.y() - lb.y()) * sy), srcH - 1);
                sampled = m_currentFrameImage.pixelColor(px, py);
            }
        }

        auto cb = std::move(m_wbEyedropperCallback);
        m_wbEyedropperCallback = nullptr;
        exitWbEyedropperMode();
        cb(sampled);
    });

    m_wbEyedropperOverlay->show();
    m_wbEyedropperOverlay->raise();
    m_wbEyedropperOverlay->setFocus();
}

void VideoPlayer::exitWbEyedropperMode()
{
    m_wbEyedropperActive = false;
    m_wbEyedropperCallback = nullptr;
    if (m_wbEyedropperOverlay) {
        m_wbEyedropperOverlay->deleteLater();
        m_wbEyedropperOverlay = nullptr;
    }
}

// US-EF-2: enter mask drawing mode. Reuses the US-WIRE-3 region picker
// overlay (same drag-rect UX) but the callback receives a normalized
// QRectF in [0..1] vTexCoord space — derived from the source-frame pixel
// rect by dividing by the codec's frame size. This matches what GLPreview's
// uMaskRect uniform expects, so callers can feed the result into
// ColorGradingPanel::setMaskRect or GLPreview::setMask directly.
void VideoPlayer::enterMaskEditMode(std::function<void(QRectF)> callback)
{
    if (!callback) return;
    // Wrap the user callback so the QRect → QRectF conversion happens here
    // and the rest of the picker plumbing stays unchanged.
    enterRegionPickerMode([this, cb = std::move(callback)](QRect srcRect) {
        if (srcRect.isNull() || srcRect.width() <= 0 || srcRect.height() <= 0) {
            cb(QRectF());
            return;
        }
        const int srcW = (m_codecCtx && m_v1Width > 0)
                             ? m_v1Width  : m_canvasWidth;
        const int srcH = (m_codecCtx && m_v1Height > 0)
                             ? m_v1Height : m_canvasHeight;
        if (srcW <= 0 || srcH <= 0) {
            cb(QRectF());
            return;
        }
        QRectF normalized(static_cast<double>(srcRect.x()) / srcW,
                          static_cast<double>(srcRect.y()) / srcH,
                          static_cast<double>(srcRect.width())  / srcW,
                          static_cast<double>(srcRect.height()) / srcH);
        cb(normalized);
    });
}

void VideoPlayer::exitMaskEditMode()
{
    exitRegionPickerMode();
}

void VideoPlayer::setColorCorrection(const ColorCorrection &cc)
{
    if (m_glPreview)
        m_glPreview->setColorCorrection(cc);
}

void VideoPlayer::setAcesPipeline(const aces::AcesPipeline &pipeline)
{
    // AR-2: MainWindow SSOT (m_acesPipeline) をプレビューへ反映する。displayFrame は
    // enabled=true のときだけ最終合成結果へ aces::applyPipelineToImage を適用するので、
    // ここでは設定を保持し、表示中フレームを即再描画して反映するだけでよい。
    // refreshDisplayedFrame は m_lastSourceFrame (合成前の生フレーム) から
    // composeFrameWithOverlays を再実行 → displayFrame へ流すため、新しい
    // ACES 設定が即座に効く。null キャッシュ時は次の通常 tick / seek で反映される。
    m_acesPipeline = pipeline;
    refreshDisplayedFrame();
}

void VideoPlayer::setExposureAidMode(exposureaid::AidMode mode)
{
    // EXP-AID: 露出/フォーカス確認エイドのモードを切り替える。値を保持するだけで、
    // 実際の加工は displayFrame が表示直前に「表示用 QImage の一時コピー」へ行う
    // (キャッシュ / 保持フレーム / 書き出しには非適用)。refreshDisplayedFrame は
    // m_lastSourceFrame (合成前の生フレーム) から composeFrameWithOverlays を
    // 再実行 → displayFrame へ流すので、一時停止中でも即座に反映される。
    if (m_exposureAidMode == mode)
        return;
    m_exposureAidMode = mode;
    refreshDisplayedFrame();
}

void VideoPlayer::setPreviewMaxLongSide(int px)
{
    // PV-C: 0=無制限。負値は 0 に丸める。変化時のみ現在フレームを再描画。
    const int next = (px > 0) ? px : 0;
    if (m_previewMaxLongSide == next)
        return;
    QPointer<VideoPlayer> alive(this);
    invalidateHistory();
    if (!alive) return;
    m_previewMaxLongSide = next;
    // An undelivered seek renders at the new size. A redraw would revoke it.
    if (m_job && !m_asyncCommitted) return;
    refreshDisplayedFrame();
}

void VideoPlayer::setSafeZonePlatform(safezone::Platform p)
{
    // SAFE-ZONE: SNS セーフゾーンオーバーレイのプラットフォームを切り替える。
    // 実際の描画は displayFrame が表示直前に「表示用 QImage の一時コピー」へ行う
    // (キャッシュ / 保持フレーム / 書き出しには非適用)。
    if (m_safeZonePlatform == p)
        return;
    m_safeZonePlatform = p;
    refreshDisplayedFrame();
}

void VideoPlayer::setOnionSkinConfig(const onionskin::Config &cfg)
{
    // ONION-SKIN: 前後フレームの半透明オーバーレイを切り替える。表示用 QImage の
    // 一時コピーだけを加工し、renderFrameAt / Exporter / RenderQueue には焼き込まない。
    const bool same = m_onionSkin.enabled == cfg.enabled
        && m_onionSkin.framesBefore == cfg.framesBefore
        && m_onionSkin.framesAfter == cfg.framesAfter
        && std::abs(m_onionSkin.opacity - cfg.opacity) < 1e-9
        && m_onionSkin.tintColors == cfg.tintColors;
    if (same)
        return;
    m_onionSkin = cfg;
    refreshDisplayedFrame();
}

void VideoPlayer::setStillCompare(const stillcompare::Config &cfg)
{
    const stillcompare::Config next{
        cfg.enabled,
        cfg.mode,
        qBound(0.0, cfg.position, 1.0),
        cfg.still
    };
    const bool wasActive = stillCompareActive();
    const bool nextActive = next.enabled && !next.still.isNull();
    if (m_stillCompare.enabled == next.enabled
        && m_stillCompare.mode == next.mode
        && qFuzzyCompare(m_stillCompare.position + 1.0, next.position + 1.0)
        && m_stillCompare.still == next.still) {
        return;
    }
    if (!wasActive && nextActive)
        beginStillCompareGlBypass();
    m_stillCompare = next;
    const qint64 previewUsec =
        sequenceActive() ? m_timelinePositionUs : m_currentPositionUs;
    if (nextActive)
        applyStillCompareGlBypass();
    else if (wasActive)
        restoreStillCompareGlState();
    // Update the grade/effect-stack bypass immediately. Some paused preview
    // modes upload through MainWindow after this setter and do not call
    // displayFrame.
    updateGlEffectsForBakedDisplay(previewUsec);
    refreshDisplayedFrame();
}

QImage VideoPlayer::applyStillCompareForDisplay(const QImage &image,
                                                qint64 displayTimelineUsec,
                                                bool externalPreview)
{
    const qint64 timelineUsec =
        resolvedDisplayTimelineUsec(displayTimelineUsec);
    // MainWindow's special/effect/node previews are already rendered by
    // their own pipeline. They are not timeline frames and must remain the
    // live side of the comparison instead of being replaced by renderFrameAt.
    QImage display = externalPreview
        ? image
        : stillCompareDisplaySource(image, timelineUsec);
    // US-1106: the direct MainWindow redisplays skip presentDisplay, so they
    // end a special-composite latch here and restore the GL grade/effects.
    if (externalPreview && m_lastDisplayWasSpecial) {
        endSpecialDisplayLatch();
        const bool baked = updateGlEffectsForBakedDisplay(timelineUsec);
        if (!baked)
            pushActiveClipColorCorrectionToGlPreview();
    }
    if (externalPreview && stillCompareActive())
        setCompositeBakedModeForDisplay(true);
    if (stillCompareActive())
        applyStillCompareGlBypass();
    return compositeStillCompare(display);
}

void VideoPlayer::setSpecialCompositeProvider(SpecialCompositeProvider provider,
                                              std::function<bool(qint64)> needsCpu)
{
    m_specialNeedsCpu = std::move(needsCpu);
    QPointer<VideoPlayer> alive(this);
    invalidateHistory();
    if (!alive) return;
    m_specialCompositeProvider = std::move(provider);
}

void VideoPlayer::displaySpecialComposite(const QImage &frame)
{
    if (frame.isNull())
        return;
    presentDisplay(QImage(), m_timelinePositionUs, frame, /*v1StabBaked=*/false);
}

const Timeline *VideoPlayer::previewTimeline() const
{
    if (m_stillCompareGlBypassActive && m_stillCompareGlTimeline)
        return m_stillCompareGlTimeline;
    return m_glPreview ? m_glPreview->timeline() : nullptr;
}

qint64 VideoPlayer::resolvedDisplayTimelineUsec(qint64 requestedUsec) const
{
    if (requestedUsec >= 0)
        return requestedUsec;
    return sequenceActive() ? m_timelinePositionUs : m_currentPositionUs;
}

bool VideoPlayer::stillCompareActive() const
{
    return m_stillCompare.enabled && !m_stillCompare.still.isNull();
}

void VideoPlayer::endSpecialDisplayLatch()
{
    if (m_lastDisplayWasSpecial) {
        m_lastDisplayWasSpecial = false;
        setCompositeBakedModeForDisplay(false);
    }
}

void VideoPlayer::setCompositeBakedModeForDisplay(bool baked)
{
    m_lastDisplayWasSpecial = false;
    m_stillCompareNormalCompositeBakedMode = baked;
    if (!m_glPreview)
        return;
    if (m_stillCompareGlBypassActive) {
        // The comparison image is itself a display-local composite. Keep GL
        // bypassed while retaining the normal path's latest intended mode.
        m_glPreview->setCompositeBakedMode(true);
        return;
    }
    m_glPreview->setCompositeBakedMode(baked);
}

QImage VideoPlayer::stillCompareDisplaySource(const QImage &fallback,
                                              qint64 displayTimelineUsec) const
{
    const Timeline *timeline = previewTimeline();
    if (!stillCompareActive() || !timeline) {
        return fallback;
    }

    // Match MainWindow's frame-export/still-capture SSOT arguments: the
    // exact timeline timestamp belonging to the frame being presented and the
    // configured canvas size. The timestamp is passed down by the decode path
    // before updatePositionUi() mutates the public playhead clock.
    const qint64 usec = qMax<qint64>(0, displayTimelineUsec);
    QSize renderSize(qMax(1, m_canvasWidth), qMax(1, m_canvasHeight));
    if ((m_canvasWidth <= 0 || m_canvasHeight <= 0) && fallback.size().isValid())
        renderSize = fallback.size();
    const QImage rendered = tlrender::renderFrameAt(timeline, usec, renderSize);
    return rendered.isNull() ? fallback : rendered;
}

QImage VideoPlayer::compositeStillCompare(const QImage &display) const
{
    if (!m_stillCompare.enabled || m_stillCompare.still.isNull()
        || display.isNull()) {
        return display;
    }
    return stillcompare::apply(display, m_stillCompare.still,
                               m_stillCompare.mode,
                               m_stillCompare.position);
}

void VideoPlayer::beginStillCompareGlBypass()
{
    if (!m_glPreview || m_stillCompareGlBypassActive)
        return;
    m_stillCompareGlTimeline = m_glPreview->timeline();
    m_stillCompareNormalCompositeBakedMode =
        m_glPreview->compositeBakedMode();
    m_stillCompareGlBypassActive = true;
    // GLPreview derives single-clip motion and opacity directly from Timeline
    // even in composite-baked mode. Detach only its paint-time lookup while
    // comparison is active; VideoPlayer keeps using the saved non-owning
    // pointer through previewTimeline().
    m_glPreview->setTimeline(nullptr);
}

void VideoPlayer::applyStillCompareGlBypass()
{
    if (!m_glPreview || !m_stillCompareGlBypassActive)
        return;
    m_glPreview->setCompositeBakedMode(true);
    m_glPreview->setSharpen(0.0f);
    m_glPreview->setBlur(0.0f);
    m_glPreview->setLensDistortion(0.0f);
    m_glPreview->setGlow(false, 0.8f, 0.0f, 0.0f);
    m_glPreview->setBloom(false, 0.8f, 0.0f, 0.0f);
    m_glPreview->setChromaticAberration(false, 0.0f, 2.0f);
    m_glPreview->setLightWrap(false, 0.0f, 0.0f);
    m_glPreview->setRotation3D(0.0f, 0.0f, 0.0f, 2.0f);
    m_glPreview->setStabilizerKeyframes({});
}

void VideoPlayer::restorePreviewPostEffects()
{
    if (!m_glPreview)
        return;
    m_glPreview->setSharpen(m_previewSharpen);
    m_glPreview->setBlur(m_previewBlur);
    m_glPreview->setLensDistortion(m_previewLens);
    m_glPreview->setGlow(m_previewGlowEnabled, m_previewGlowThreshold,
                         m_previewGlowRadius, m_previewGlowIntensity);
    m_glPreview->setBloom(m_previewBloomEnabled, m_previewBloomThreshold,
                          m_previewBloomIntensity, m_previewBloomSpread);
    m_glPreview->setChromaticAberration(
        m_previewChromAbEnabled, m_previewChromAbAmount,
        m_previewChromAbFalloff);
    m_glPreview->setLightWrap(m_previewLightWrapEnabled,
                              m_previewLightWrapAmount,
                              m_previewLightWrapRadius);
    m_glPreview->setRotation3D(m_previewRot3DX, m_previewRot3DY,
                               m_previewRot3DZ,
                               m_previewPerspectiveDist);
}

void VideoPlayer::restoreStillCompareGlState()
{
    if (!m_glPreview || !m_stillCompareGlBypassActive)
        return;
    m_glPreview->setTimeline(const_cast<Timeline *>(m_stillCompareGlTimeline));
    restorePreviewPostEffects();
    if (sequenceActive() && m_activeEntry >= 0
        && m_activeEntry < m_sequence.size()) {
        m_glPreview->setStabilizerKeyframes(
            m_sequence[m_activeEntry].stabilizerKeyframes);
    } else {
        m_glPreview->setStabilizerKeyframes({});
    }
    // Restore the mode required by the latest normal preview path, not the
    // value that happened to be present when comparison was enabled.
    m_glPreview->setCompositeBakedMode(
        m_stillCompareNormalCompositeBakedMode);
    m_stillCompareGlTimeline = nullptr;
    m_stillCompareGlBypassActive = false;
}

void VideoPlayer::setPreviewEffectsPack(float sharpen, float blur, float lens)
{
    m_previewSharpen = sharpen;
    m_previewBlur = blur;
    m_previewLens = lens;
    if (!m_glPreview || stillCompareActive())
        return;
    m_glPreview->setSharpen(sharpen);
    m_glPreview->setBlur(blur);
    m_glPreview->setLensDistortion(lens);
}

void VideoPlayer::setPreviewGlow(bool enabled, float threshold, float radius,
                                 float intensity)
{
    m_previewGlowEnabled = enabled;
    m_previewGlowThreshold = threshold;
    m_previewGlowRadius = radius;
    m_previewGlowIntensity = intensity;
    if (m_glPreview && !stillCompareActive())
        m_glPreview->setGlow(enabled, threshold, radius, intensity);
}

void VideoPlayer::setPreviewBloom(bool enabled, float threshold,
                                  float intensity, float spread)
{
    m_previewBloomEnabled = enabled;
    m_previewBloomThreshold = threshold;
    m_previewBloomIntensity = intensity;
    m_previewBloomSpread = spread;
    if (m_glPreview && !stillCompareActive())
        m_glPreview->setBloom(enabled, threshold, intensity, spread);
}

void VideoPlayer::setPreviewChromaticAberration(bool enabled, float amount,
                                                float radialFalloff)
{
    m_previewChromAbEnabled = enabled;
    m_previewChromAbAmount = amount;
    m_previewChromAbFalloff = radialFalloff;
    if (m_glPreview && !stillCompareActive())
        m_glPreview->setChromaticAberration(enabled, amount, radialFalloff);
}

void VideoPlayer::setPreviewLightWrap(bool enabled, float amount, float radius)
{
    m_previewLightWrapEnabled = enabled;
    m_previewLightWrapAmount = amount;
    m_previewLightWrapRadius = radius;
    if (m_glPreview && !stillCompareActive())
        m_glPreview->setLightWrap(enabled, amount, radius);
}

void VideoPlayer::setPreviewRotation3D(float xDeg, float yDeg, float zDeg,
                                       float perspectiveDist)
{
    m_previewRot3DX = xDeg;
    m_previewRot3DY = yDeg;
    m_previewRot3DZ = zDeg;
    m_previewPerspectiveDist = perspectiveDist;
    if (m_glPreview && !stillCompareActive())
        m_glPreview->setRotation3D(xDeg, yDeg, zDeg, perspectiveDist);
}

bool VideoPlayer::updateGlEffectsForBakedDisplay(qint64 timelineUsec)
{
    const bool clipCpuFxBaked = hasClipLocalCpuFxAt(timelineUsec);
    // renderFrameAt has already applied every clip grade/LUT. The comparison
    // composite therefore has the same invariant as the clip-local CPU path:
    // GLPreview must not apply the current clip's grade/effects to the whole
    // image (especially the saved-still side). The shared latch also restores
    // the prior GPU preview stack as soon as neither baked condition remains.
    const bool glEffectsAlreadyBaked =
        clipCpuFxBaked || stillCompareActive() || m_lastDisplayWasSpecial;
    if (!m_glPreview)
        return glEffectsAlreadyBaked;
    if (glEffectsAlreadyBaked && !m_clipCpuDisabledGlGrade) {
        m_glPreview->setEffectsEnabled(false);
        m_glPreview->setVideoEffects({});
        m_clipCpuDisabledGlGrade = true;
    } else if (!glEffectsAlreadyBaked && m_clipCpuDisabledGlGrade) {
        m_glPreview->setEffectsEnabled(true);
        m_glPreview->setVideoEffects(m_gpuPreviewEffects);
        m_clipCpuDisabledGlGrade = false;
    }
    return glEffectsAlreadyBaked;
}

void VideoPlayer::setExposureAidConfig(const exposureaid::AidConfig &cfg)
{
    // EXP-AID: しきい値・縞幅・感度・色などのパラメータを更新する。モードと同じく
    // 表示直前の一時加工にしか使われない。
    m_exposureAidConfig = cfg;
    refreshDisplayedFrame();
}

void VideoPlayer::setPreviewEffects(const QVector<VideoEffect> &effects, bool live)
{
    m_previewEffectsLive = live;

    const bool gpuEnabled = m_gpuEffectsEnabled && m_useGL && m_glPreview;
    const bool requiresClipCpu =
        videopreview::stackRequiresClipLocalCpu(effects, gpuEnabled);
    const bool previouslyRequiredClipCpu =
        videopreview::stackRequiresClipLocalCpu(
            m_fullPreviewEffects, gpuEnabled);

    QVector<VideoEffect> gpu;
    QVector<VideoEffect> cpu;
    if (requiresClipCpu) {
        // Preserve the entire ordered stack on one backend. This covers Echo,
        // FilmGrain, and future effects outside GLPreview's supported subset.
        cpu = effects;
    } else {
        for (const VideoEffect &effect : effects) {
            const QVector<VideoEffect> singleEffect{effect};
            if (!videopreview::stackRequiresClipLocalCpu(
                    singleEffect, gpuEnabled)) {
                gpu.append(effect);
            } else {
                cpu.append(effect);
            }
        }
    }

    QPointer<VideoPlayer> alive(this);
    if (requiresClipCpu || previouslyRequiredClipCpu ||
        !std::equal(effects.begin(), effects.end(), m_fullPreviewEffects.cbegin(), m_fullPreviewEffects.cend(),
            [](const VideoEffect& a, const VideoEffect& b) {
                return sameEffectValue(a, b) && a.startSec == b.startSec && a.endSec == b.endSec
                    && a.mask.toJson() == b.mask.toJson();
            })) invalidateHistory();
    if (!alive) return;
    m_fullPreviewEffects = effects;
    m_previewEffects = cpu;
    m_gpuPreviewEffects = gpu;
    if (m_glPreview)
        m_glPreview->setVideoEffects(
            m_clipCpuDisabledGlGrade ? QVector<VideoEffect>() : gpu);

    if (requiresClipCpu || previouslyRequiredClipCpu) {
        ++m_timelineRevision;
        m_frameCache.invalidateRevision(m_timelineRevision);
    }

    if (!asyncSeekBusy()) refreshDisplayedFrame();
}

void VideoPlayer::setGpuEffectsEnabled(bool enabled)
{
    if (m_gpuEffectsEnabled == enabled)
        return;
    QPointer<VideoPlayer> alive(this);
    invalidateHistory();
    if (!alive) return;
    m_gpuEffectsEnabled = enabled;
}

void VideoPlayer::setGLAcceleration(bool enabled)
{
    QPointer<VideoPlayer> alive(this);
    asyncBarrier();
    if (!alive) return;
    if (m_useGL != enabled) {
        invalidateHistory();
        if (!alive) return;
        resetPerfSession();
    }
    m_useGL = enabled;
    auto *stack = qobject_cast<QStackedWidget*>(m_videoDisplay->parentWidget());
    if (stack)
        stack->setCurrentIndex(enabled ? 1 : 0);
    refreshDisplayedFrame();
}

void VideoPlayer::setTextToolActive(bool active)
{
    if (m_textToolActive == active)
        return;
    m_textToolActive = active;
    // Forward the mode to GLPreview (owns the drag capture + I-beam cursor)
    // and mirror the cursor on the QLabel fallback for non-GL software mode.
    if (m_glPreview)
        m_glPreview->setTextToolActive(active);
    if (m_videoDisplay) {
        if (active)
            m_videoDisplay->setCursor(Qt::IBeamCursor);
        else
            m_videoDisplay->unsetCursor();
    }
}

void VideoPlayer::clearTextToolRect()
{
    if (m_glPreview)
        m_glPreview->clearTextToolRect();
}

void VideoPlayer::setTextToolStyle(const QFont &font, const QColor &color)
{
    if (m_glPreview)
        m_glPreview->setTextToolStyle(font, color);
}

void VideoPlayer::setSnapStrength(double pixels)
{
    if (m_glPreview)
        m_glPreview->setSnapStrength(pixels);
}

bool VideoPlayer::isTextToolEditing() const
{
    return m_glPreview && m_glPreview->isTextToolEditing();
}

QString VideoPlayer::currentTextToolInputText() const
{
    return m_glPreview ? m_glPreview->currentTextToolInputText() : QString();
}

void VideoPlayer::commitCurrentTextToolEdit()
{
    if (m_glPreview)
        m_glPreview->commitCurrentTextToolEdit();
}

void VideoPlayer::resetDecoder()
{
    QPointer<VideoPlayer> alive(this);
    asyncBarrier();
    if (!alive) return;
    if (m_relay) QCoreApplication::removePostedEvents(m_relay.get());
    m_displayFrame = {};
    m_backupFrame = {};
    m_displayTarget.reset();
    m_backupTarget.reset();
    m_displayRef.reset();
    if (!alive) return;
    m_displayEvent = {SeekPoint::Submit};
    m_backupImage = m_backupRaw = m_backupSource = {};
    m_audioHeld = m_asyncDirty = m_cacheDirty = m_asyncDeviceFailed = false;
    m_scriptTiming.reset();
    m_testNextSync.reset();
    m_missingIndex = m_syntheticPool = m_exhaustPool = false;
    invalidateHistory();
    if (!alive) return;
    ++m_mapping;
    const V1Lease exclusive(this);
    if (m_playbackTimer)
        m_playbackTimer->stop();
    if (m_seekTimer)
        m_seekTimer->stop();

    // Audio lifecycle belongs to AudioMixer now — do NOT touch the mixer
    // here. resetDecoder is called from loadFile() on every video entry
    // boundary; the mixer keeps its own decoder pool keyed by AudioTrackKey
    // and stays in step via setAudioSequence + the master clock.

    m_playing = false;
    m_v1Regular = false;
    discardV1();
    if (!alive) return;
    m_v1Key = {};
    m_v1Invalid = false;
    m_v1Rate = {30, 1};
    m_v1TimeBase = {0, 1};
    m_rawFrameStale = false;
    m_frameCompositedStale = false;
    m_interopRejectedForDecoder = false;
    m_v1StreamSar = {0, 1};
    m_v1Start = AV_NOPTS_VALUE;
    m_v1Width = m_v1Height = 0;
    m_v1Current = {};
    m_monotonicEntry = -1;
    m_videoStreamIndex = -1;
    m_hdrInfo = {};
    m_durationUs = 0;
    m_currentPositionUs = 0;
    m_deliveredPtsUs = -1; // US-2400
    m_unreachedSyncUs = -1;
    m_lastWindowSyncPlayheadUs = -1;
    m_lastWindowSyncEntry = -1;
    m_frameDurationUs = 0;
    m_stillImage = false;
    m_deadline.setClipBoundaryRate(30, 1);
    m_ptsPeriodNs = 0;
    m_lastRawFrameDurationNs = 0;
    m_lastFrameTimestamp = AV_NOPTS_VALUE;
    m_lastDecodedFramePtsUs = AV_NOPTS_VALUE;
    m_displayAspectRatio = 0.0;
    // Phase 1e Win #15 (Fix M): retain the last presented QImage across
    // an advanceToEntry/seekToTimelineUs cross-file hand-off so the
    // GLPreview keeps showing the previous clip's final frame until the
    // new file's first decoded frame replaces it (≈60-145 ms window,
    // dominated by avformat_find_stream_info + first seek). Honoured
    // only when VideoPlayer::advanceToEntry has set
    // m_retainLastFrameAcrossLoad; the freshly-imported / Timeline-
    // empty path still clears as before.
    static const bool kLastFrameRetentionDisabled =
        qEnvironmentVariableIntValue("VEDITOR_LAST_FRAME_RETENTION_DISABLE") != 0;
    if (kLastFrameRetentionDisabled || !m_retainLastFrameAcrossLoad)
        m_currentFrameImage = QImage();
    m_pendingSeekMs = -1;
    m_pendingSeekPrecise = false;
    // A committed cross-file request owns this flag through the load prime.
    if (!m_retainLastFrameAcrossLoad) m_seekInProgress = false;

    m_swsBuffer.reset();
    m_frameGeometryValid = false;
    if (m_swsCtx) {
        sws_freeContext(m_swsCtx);
        m_swsCtx = nullptr;
    }
    if (m_frame)
        av_frame_free(&m_frame);
    if (m_swFrame)
        av_frame_free(&m_swFrame);
    if (m_packet)
        av_packet_free(&m_packet);
    // A CodecClose observer can destroy the player or load another file, so
    // detach the old input first. That later load owns the decoder.
    const auto interrupt = std::move(m_interrupt);
    auto *format = std::exchange(m_formatCtx, nullptr);
    if (m_codecCtx)
        closeV1Codec(m_codecCtx, m_v1Binding);
    if (format)
        avformat_close_input(&format);
    if (!alive || m_formatCtx) return;
    // Do NOT unref m_hwDeviceCtx here — it's reused across loadFile calls
    // (see hwDeviceReady gate in loadFile). Final release happens in the
    // destructor after clearAllPoolDecoders. Skipping per-clip teardown
    // saves ~22 ms per track switch (avoid av_hwdevice_ctx_create rebuild)
    // and lets GL reuse its owned output across compatible clip changes.
    m_hwPixFmt = AV_PIX_FMT_NONE;
    if (m_glPreview && !m_hwDeviceCtx)
        m_glPreview->setSharedD3D11Device(nullptr);

    // Drop the cached compositor base. Otherwise the next tick after a
    // clip switch (advanceToEntry → loadFile → resetDecoder → fresh
    // decode) hands the compositor the previous clip's V1 frame as the
    // canvas base, and the user briefly sees the old clip behind any
    // V2+ overlays.
    // Phase 1e Win #15 (Fix M) — same retention window as
    // m_currentFrameImage above. The compositor's V1 base canvas keeps
    // the previous frame so a still-running V2/V3/V4 overlay doesn't see
    // a black backdrop while the new V1 file warms up.
    if (kLastFrameRetentionDisabled || !m_retainLastFrameAcrossLoad)
        m_lastV1RawFrame = QImage();

    updatePlayButton();
    if (!alive) return;
    if (!m_suppressUiUpdates && m_seekBar) {
        // A decoder reset can be part of a pending play start's file switch.
        const QSignalBlocker seekBarBlocker(m_seekBar);
        m_seekBar->setRange(0, 0);
    }
    if (m_glPreview)
        m_glPreview->setDisplayAspectRatio(0.0);
    updatePositionUi();
}

void VideoPlayer::restartPlaybackDeadline()
{
    if (!m_playing || asyncSeekBusy())
        return;
    QPointer<VideoPlayer> alive(this);
    invalidateV1Retry();
    if (!alive) return;
    m_v1Regular = false;
    m_playbackTimer->stop();
    m_lastPresentedMonoNs = -1;
    m_monotonicEntry = -1;
    if (m_asyncEnabled && !m_asyncDirty && m_hwPixFmt != AV_PIX_FMT_D3D11)
        admitV1();
    if (!alive) return;
    const auto now = v1Now();
    m_deadline.reset(now);
    scheduleNextFrame();
    if (alive && m_v1Options.observeAsyncSeek && m_v1Regular) {
        SeekEvent e{SeekPoint::Deadline};
        e.generation = m_asyncGen;
        e.timeNs = now;
        e.durationNs = m_deadline.deadlineNs() - now;
        const auto observe = m_v1Options.observeAsyncSeek;
        observe(e);
    }
}

bool VideoPlayer::timelineDrivenEntry() const
{
    if (!sequenceActive() || m_activeEntry < 0 || m_activeEntry >= m_sequence.size())
        return false;
    const auto &entry = m_sequence[m_activeEntry];
    const Timeline *timeline = previewTimeline();
    return m_stillImage || isShapeClipEntry(timeline, entry)
        || extgen::isExternalGeneratorFilePath(entry.filePath)
        || playbackEntryIsReversed(timeline, entry, &m_reverseStates)
        || timelineHasActiveReversedSequenceReference(timeline, m_timelinePositionUs);
}

int64_t VideoPlayer::perfNowNs()
{
    ++m_perfClockReads;
    return v1Now();
}

void VideoPlayer::resetPerfSession()
{
    if (!m_stats)
        return;
    m_perfTick = {};
    m_stats->resetSession();
    m_glPreview->resetPerfHud();
    if (m_submitHud)
        m_submitHud->hide();
}

void VideoPlayer::recordPerfPresentation(qint64 timelineUs)
{
    if (!m_stats || !(m_playing || m_perfTick.active) || timelineUs < 0)
        return;
    const auto now = perfNowNs();
    m_stats->recordPresented(now);
    if (std::abs(m_playbackSpeed - 1.0) < 1e-6 && !m_muted && m_mixer && m_audioSequenceHadEntries) {
        ++m_perfAudioReads;
        const auto audio = v1Clock(now);
        if (m_avSync.inStartupGuard(now, audio))
            m_stats->recordInvalidAudio(now, audio.generation);
        else
            m_stats->recordAudio(now, timelineUs, audio);
    } else {
        m_stats->invalidateAudio();
    }
}

void VideoPlayer::recordPerfAudioIfInvalid()
{
    if (!m_stats || !m_mixer || !m_audioSequenceHadEntries || m_muted
        || !(std::abs(m_playbackSpeed - 1.0) < 1e-6))
        return;

    const auto now = perfNowNs();
    ++m_perfAudioReads;
    const auto audio = v1Clock(now);
    if (!audio.validForSync || !audio.hasAudiblePosition || m_avSync.inStartupGuard(now, audio)
        || m_stats->hasNewAudioGeneration(audio.generation))
        m_stats->recordInvalidAudio(now, audio.generation);
}

// Only one GUI interval is live, including when decode calls into display.
void VideoPlayer::changePerfStage(PerfStage stage)
{
    auto &t = m_perfTick;
    if (!t.active || stage == t.stage)
        return;
    const auto now = perfNowNs();
    if (t.stage != PerfStage::Other) {
        auto &elapsed = t.stage == PerfStage::Decode ? t.decode : t.compose;
        elapsed = std::max<int64_t>(0, elapsed) + (now - t.mark);
    }
    t.mark = now;
    t.stage = stage;
}

void VideoPlayer::finishPerfTick()
{
    auto &t = m_perfTick;
    if (!t.active)
        return;
    changePerfStage(PerfStage::Other);
    t.active = false;
    // A clip handoff can seek audio after submitting the frame.
    recordPerfAudioIfInvalid();
    const auto now = perfNowNs();
    m_stats->recordTick(now, t.decode, t.compose, now - t.start, m_skippedThisTick,
                        t.decodeDivisor, t.canvasDivisor, t.path, t.size.width(), t.size.height());
    refreshPerfHud(now);
}

void VideoPlayer::refreshPerfHud(int64_t now)
{
    if (!m_stats->shouldRefreshHud(now))
        return;
    ++m_perfRefreshes;
    const QString text = m_stats->snapshot(now).hudText(!m_useGL);
    if (m_useGL) {
        m_glPreview->setPerfHudText(text);
    } else {
        if (!m_submitHud) {
            m_submitHud = new QLabel(m_videoDisplay);
            m_submitHud->setAttribute(Qt::WA_TransparentForMouseEvents);
            m_submitHud->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
            m_submitHud->setStyleSheet("background:rgba(0,0,0,175);color:white;font-size:12px;padding:5px;");
        }
        m_submitHud->setText(text);
        m_submitHud->adjustSize();
        const QSize video = fittedDisplaySize(m_videoDisplay->size());
        const QPoint origin = m_videoDisplay->rect().center() - QRect(QPoint(), video).center();
        m_submitHud->move(origin + QPoint(video.width() - m_submitHud->width() - 6, 6));
        m_submitHud->setVisible(!m_videoDisplay->pixmap().isNull()
            && video.width() >= m_submitHud->width() + 12 && video.height() >= m_submitHud->height() + 12);
    }
}

void VideoPlayer::recordPresentation(int64_t timelineUs)
{
    if (!m_playbackTickInProgress || !sequenceActive())
        return;
    m_lastPresentedMonoNs = v1Now();
    m_lastPresentedTimelineUs = timelineUs;
}

void VideoPlayer::scheduleNextFrame(bool walking)
{
    if (asyncSeekBusy() || (m_asyncEnabled && (m_v1Invalid || m_v1Exclusive))) return;
    if (!m_playing || !m_playbackTimer || m_pendingSeekMs >= 0 || m_seekInProgress)
        return;

    const auto sync = [this, walking](double periodNs, bool overrun) -> int64_t {
        if (overrun || walking || !m_mixer || m_lastPresentedMonoNs < 0
            || m_avSync.mode() == playback::AvSyncMode::Off)
            return 0;
        const auto audio = v1Clock(m_lastPresentedMonoNs);
        return m_avSync.computeAdjustment(audio, m_lastPresentedMonoNs, m_lastPresentedTimelineUs,
                                          periodNs, overrun, m_playbackSpeed, sequenceActive(),
                                          m_playing, walking, m_skippedThisTick);
    };
    int delay;
    if (m_playbackSpeed > 0 && (walking || timelineDrivenEntry()
                                || isTimelinePositionInGap(m_timelinePositionUs))) {
        // timelineStepUs already includes the transport multiplier.
        delay = m_deadline.advanceFixed(v1Now(), 1.0, sync);
    } else {
        double clipSpeed = 1.0;
        const speedramp::SpeedRamp *ramp = nullptr;
        int64_t clipInUs = 0;
        if (sequenceActive() && m_activeEntry >= 0 && m_activeEntry < m_sequence.size()) {
            const auto &entry = m_sequence[m_activeEntry];
            if (m_activeEntry < m_speedRamps.size() && !m_speedRamps[m_activeEntry].isIdentity()) {
                ramp = &m_speedRamps[m_activeEntry];
                clipSpeed = entry.speed > 0 ? entry.speed : 1.0;
                clipInUs = static_cast<int64_t>(entry.clipIn * AV_TIME_BASE);
            } else {
                clipSpeed = effectiveClipSourceSpeedAt(m_activeEntry, m_timelinePositionUs);
            }
        }
        // An exact seek can leave the playhead before the decoded frame.
        const int64_t rampSourceUs = m_lastDecodedFramePtsUs >= 0
            ? m_lastDecodedFramePtsUs : m_currentPositionUs;
        double tickNs = 0.0;
        if (ramp && m_formatCtx && m_videoStreamIndex >= 0)
            tickNs = av_q2d(m_v1TimeBase) * 1e9;
        delay = m_deadline.advanceSource(v1Now(), m_playbackSpeed, clipSpeed,
                                         rampSourceUs, clipInUs, ramp, m_ptsPeriodNs,
                                         m_lastRawFrameDurationNs, tickNs, sync);
    }
    if (delay >= 0) {
        m_timerToken = m_deadline.token();
        m_v1Regular = true;
        auto event = v1Event(V1TestPoint::ScheduleRegular);
        event.timerToken = m_timerToken;
        event.delayMs = delay;
        if (!m_v1Options.manualTimers) m_playbackTimer->start(delay);
        observeV1(event);
    }
}

void VideoPlayer::performPendingSeek()
{
    if (m_seekInProgress || m_pendingSeekMs < 0)
        return;
    QPointer<VideoPlayer> alive(this);
    const int remainder = std::exchange(m_pendingSubMs, 0);
    if (dispatchAsync()) return;
    // A content change during dispatch keeps the request for the legacy seek,
    // but a barrier in the same callback has already cancelled it.
    if (!alive || m_pendingSeekMs < 0) return;
    // Drop the async start before the barrier can cancel the legacy seek.
    // The start itself is still wanted and is reissued once that seek lands.
    const auto pauses = m_pauses;
    const bool requestedPlay = std::exchange(m_asyncPlay, false);
    if (asyncSeekBusy()) asyncBarrier();
    if (!alive || m_pendingSeekMs < 0) return;
    const bool play = requestedPlay && m_pauses == pauses;
    QElapsedTimer total;
    total.start();
    SeekPerfSample sample;
    sample.requestId = ++m_seekRequestId;
    sample.requestedUs = qint64(m_pendingSeekMs) * 1000 + remainder;
    sample.precise = m_pendingSeekPrecise;
    sample.timeline = sequenceActive();
    const auto publish = qScopeGuard([&] {
        if (!alive) return;
        sample.totalNs = total.nsecsElapsed();
        m_lastSeekPerf = sample;
        if (qgetenv("VEDITOR_SEEK_PERF_LOG") == "1") logSeek(sample);
    });
    invalidatePlayStart();

    const bool seqMode = sequenceActive();
    if (!seqMode && (!m_formatCtx || !m_codecCtx)) {
        m_pendingSeekMs = -1;
        return;
    }

    m_seekInProgress = true;
    // Hold the play intent as a pending retry: the seek's own invalidations
    // skip it, while a reentrant pause, seek or play change advances the
    // generation and takes the intent over.
    m_retryPlayStart = play;
    const auto playGen = m_startGeneration;

    const bool wasPlaying = m_playing;
    const int requestedMs = m_pendingSeekMs;
    const bool precise = m_pendingSeekPrecise;
    m_pendingSeekMs = -1;
    m_pendingSeekPrecise = false;

    bool seekOk;
    if (seqMode) {
        const int64_t timelineUs = static_cast<int64_t>(requestedMs) * 1000 + remainder;
        // Preview seeks (non-precise / drag) MUST NOT switch files. Each
        // file switch reloads the FFmpeg video decoder and the user
        // hears the old audio briefly overlapping with the new — perceived
        // as "double playback". Refuse cross-file preview seeks; the final
        // committed seek (sliderReleased / valueChanged) handles the switch.
        if (!precise) {
            const int64_t clampedTimelineUs = qBound<int64_t>(0, timelineUs, m_sequenceDurationUs);
            const int idx = findActiveEntryAt(clampedTimelineUs);
            if (idx >= 0 && idx < m_sequence.size()
                && m_sequence[idx].filePath != m_loadedFilePath
                && m_formatCtx) {
                qInfo() << "VideoPlayer: skipping preview file switch idx=" << idx;
                sample.result = QStringLiteral("suppressed");
                sample.sourceUs = entryLocalPositionUs(idx, clampedTimelineUs);
                seekOk = false;
            } else {
                seekOk = seekToTimelineUs(timelineUs, precise, false, &sample);
            }
        } else {
            seekOk = seekToTimelineUs(timelineUs, precise, false, &sample);
        }
    } else {
        const int64_t targetUs = static_cast<int64_t>(requestedMs) * 1000 + remainder;
        seekOk = seekInternal(targetUs, true, precise, false, SeekDisplayMode::Default, &sample, true);
    }
    if (!alive) return;
    if (seekOk) sample.result = QStringLiteral("ok");

    m_seekInProgress = false;
    const bool resumePlay = play && m_startGeneration == playGen
        && seekOk && !m_playing && m_pendingSeekMs < 0;
    if (play && m_startGeneration == playGen) m_retryPlayStart = resumePlay;
    // After a seek completes, V2+ pool decoders may still hold lastFrameRgb
    // and currentPositionUs from before the seek. Ask the next playback tick
    // to clear firstFrameDecoded on every active pool decoder so
    // harvestOverlayLayer drops into its catch-up loop and lands on the
    // correct file-local position for the new playhead.
    m_postSeekResyncRequested = true;

    // ADAPTIVE-1: シーク確定 (scrub 終了 / 明示シーク) は静止画提示でもある。
    // 品質ポリシーを 1.0 にリセットし、次 tick / 静止再描画がフル解像度で合成される
    // ようにする (停止画くっきり)。seekInternal/seekToTimelineUs が既に displayFrame
    // を 1 回呼んでいるので、ここでは新たな displayFrame / 再描画ループは起こさない
    // (フリッカー再発防止: 1 経路 = 最大 1 frame を維持)。
    m_qualityPolicy.reset();
    m_adaptiveCanvasDivisor = 1;
    m_adaptiveQualityTier = 0;
    m_lastTickRenderMs = 0.0;

    if (m_pendingSeekMs >= 0) {
        if (m_seekTimer && !m_v1Options.manualTimers)
            m_seekTimer->start();
        return;
    }

    // NOTE: audio is owned by AudioMixer's master clock — seekToTimelineUs
    // calls m_mixer->seekTo with the timeline position. Do NOT push a
    // setPosition equivalent here; the previous shim used VIDEO file-local
    // coordinates as an AUDIO player position which caused drift after seek.

    if (wasPlaying && m_playing) {
        if (m_audioHeld && m_mixer) {
            m_audioHeld = false;
            m_mixer->play();
            if (!alive) return;
        }
        if (!seekOk && precise)
            qWarning() << "Playback seek failed at" << requestedMs;
        restartPlaybackDeadline();
    }
    if (alive && resumePlay && m_startGeneration == playGen) {
        QTimer::singleShot(0, this, [this, playGen] {
            if (playGen != m_startGeneration || !m_retryPlayStart) return;
            m_retryPlayStart = false;
            startPlayback(/*bypassDebounce=*/true);
        });
    }
}

void VideoPlayer::updatePositionUi(double previousPeriodNs, double incomingPtsDeltaNs)
{
    if (m_suppressUiUpdates) return;
    int64_t displayUs;
    int64_t totalUs;
    if (sequenceActive()) {
        // Reproject the current file-local position into timeline coordinates
        // so the slider, time label and positionChanged signal all speak the
        // same timeline-space the Timeline widget uses.
        // US-VFF-003: reject stale-timelineStart reprojections. v2diag captured
        // a transient V2 timelineStart=7649.7s that settled to 6386.09s;
        // reprojecting the same file-local cursor through that stale start
        // produced the bogus 10628s seekTo leak into AudioMixer (see
        // .omc/state/v2ff_rca.md). The 2-frame acceptance window admits
        // decoder-driven progression; explicit seeks bypass via the seek flags.
        if (!timelineDrivenEntry()
            && !isTimelinePositionInGap(m_timelinePositionUs)
            && m_activeEntry >= 0 && m_activeEntry < m_sequence.size()) {
            const int64_t projected =
                fileLocalToTimelineUs(m_activeEntry, m_currentPositionUs);
            const double clipSpeed = effectiveClipSourceSpeedAt(m_activeEntry, m_timelinePositionUs);
            const int64_t deltaUs = projected - m_timelinePositionUs;
            const double sourceStepUs =
                m_deadline.reprojectionSourceStepUs(previousPeriodNs, incomingPtsDeltaNs);
            int64_t mappedSpanUs = 0;
            if (m_activeEntry < m_speedRamps.size() && !m_speedRamps[m_activeEntry].isIdentity()) {
                const int64_t prevSourceUs = entryLocalPositionUs(m_activeEntry, m_timelinePositionUs);
                const int64_t mappedStartUs = fileLocalToTimelineUs(m_activeEntry, prevSourceUs);
                const int64_t mappedEndUs = fileLocalToTimelineUs(
                    m_activeEntry, prevSourceUs + static_cast<int64_t>(std::ceil(sourceStepUs)));
                // Using both mapped endpoints cancels a stale entry timelineStart.
                mappedSpanUs = mappedEndUs - mappedStartUs;
            }
            if (m_deadline.acceptsReprojection(deltaUs, clipSpeed, sourceStepUs, mappedSpanUs)
                || m_seekInProgress || m_pendingSeekMs >= 0) {
                m_timelinePositionUs = projected;
            } else {
                ++m_staleReprojectionRejects;
                static QElapsedTimer s_warnThrottle;
                if (!s_warnThrottle.isValid() || s_warnThrottle.elapsed() > 1000) {
                    qWarning().nospace()
                        << "[VFF] rejected stale reprojection: projected=" << projected
                        << " canonical=" << m_timelinePositionUs
                        << " delta=" << deltaUs << " entry=" << m_activeEntry;
                    s_warnThrottle.start();
                }
            }
        }
        displayUs = m_timelinePositionUs;
        totalUs = m_sequenceDurationUs;
    } else {
        displayUs = m_currentPositionUs;
        totalUs = m_durationUs;
    }

    publishPosition(displayUs, totalUs);
}

void VideoPlayer::publishPosition(int64_t displayUs, int64_t totalUs)
{
    const int sliderValue = qMin(sliderTimelinePosition(displayUs), m_seekBar->maximum());
    if (!m_seekBar->isSliderDown()) {
        const QSignalBlocker blocker(m_seekBar);
        m_seekBar->setValue(sliderValue);
    }
    updateTimeLabel(displayUs, totalUs);
    emit positionChanged(static_cast<double>(displayUs) / AV_TIME_BASE);
}

bool VideoPlayer::seekInternal(int64_t positionUs, bool displayFrame, bool precise,
                               bool decodeWithoutDisplay, SeekDisplayMode mode,
                               SeekPerfSample *sample, bool allowInterop)
{
    QPointer<VideoPlayer> alive(this);
    if (asyncSeekBusy()) asyncBarrier();
    if (!alive) return false;
    seekTrace(SeekPoint::SeekInternal);
    if (!alive) return false;
    const V1Lease exclusive(this);
    // Sequence reconciliation also seeks the decoder. The old preroll
    // is already cancelled and the replacement start still needs this seek.
    if (!m_retryPlayStart)
        invalidatePlayStart();
    const PerfStage prevStage = m_perfTick.stage;
    changePerfStage(PerfStage::Decode);
    const auto restorePerfStage = qScopeGuard([this, alive, prevStage] {
        if (alive) changePerfStage(prevStage);
    });
    undotrace::log("seek:enter");
    if (!m_formatCtx || !m_codecCtx || m_videoStreamIndex < 0)
        return false;

    const bool recovering = m_v1Invalid;
    bool completed = false;
    const int64_t originalUs = m_currentPositionUs;
    const auto previousMeta = m_v1Current;
    playback::V1Frame previous;
    if (m_v1Enabled && (displayFrame || decodeWithoutDisplay) && m_frame && m_frame->data[0]) {
        previous.frame.reset(av_frame_alloc());
        if (!previous.frame) return false;
    }
    const auto rollback = qScopeGuard([&] {
        if (!alive) return;
        m_v1Pump.download = true;
        if (recovering && !completed) {
            discardV1();
            if (!alive) return;
            m_v1Invalid = true;
        }
        if (!m_v1Invalid && (completed || m_v1Read != playback::V1PollKind::Error)) return;
        m_currentPositionUs = originalUs;
        m_v1Current = previousMeta;
        if (previous.frame && previous.frame->data[0]) {
            av_frame_unref(m_frame);
            av_frame_move_ref(m_frame, previous.frame.get());
            m_v1Width = m_frame->width;
            m_v1Height = m_frame->height;
        }
    });
    const int64_t targetUs = qMax<int64_t>(0, (m_durationUs > 0) ? qMin(positionUs, m_durationUs) : positionUs);
    if (sample) sample->sourceUs = targetUs;
    if (!seekV1(streamTimestampForPosition(targetUs), false, sample)) return false;
    if (previous.frame) av_frame_move_ref(previous.frame.get(), m_frame);
    m_monotonicEntry = -1;
    m_currentPositionUs = targetUs;
    m_lastFrameTimestamp = AV_NOPTS_VALUE;
    m_lastDecodedFramePtsUs = AV_NOPTS_VALUE;
    m_ptsPeriodNs = 0;
    m_lastRawFrameDurationNs = 0;
    m_deliveredPtsUs = -1; // US-2400: flushed, nothing delivered yet

    if (!displayFrame && !decodeWithoutDisplay) {
        completed = true;
        updatePositionUi();
        return true;
    }

    bool foundFrame = false;
    undotrace::log("seek:beforeDecodeLoop");
    const auto walk = [&](int64_t until, bool firstOnly) {
        SeekStage stage(sample, &SeekPerfSample::decodeNs);
        while (decodeNextFrame(false)) {
            if (sample) {
                ++sample->frames;
                sample->decodedUs = m_lastDecodedFramePtsUs;
            }
            undotrace::log("seek:decodeIter");
            foundFrame = true;
            if (firstOnly || m_currentPositionUs >= until) break;
        }
    };
    walk(targetUs, !precise);
    if (!alive || m_v1Read == playback::V1PollKind::Error) return false;
    if ((!foundFrame || !m_frame || !m_frame->data[0])
        && targetUs > 0 && m_durationUs > 0) {
        const int64_t stepBackUs = qMax<int64_t>(1, m_frameDurationUs > 0 ? m_frameDurationUs : 33333);
        if (targetUs >= m_durationUs - stepBackUs) {
            const int64_t tailUs = qMax<int64_t>(0, m_durationUs - stepBackUs);
            const int64_t tailTs = streamTimestampForPosition(tailUs);
            if (seekV1(tailTs, true, sample)) {
                m_lastFrameTimestamp = AV_NOPTS_VALUE;
                m_lastDecodedFramePtsUs = AV_NOPTS_VALUE;
                m_ptsPeriodNs = 0;
                m_lastRawFrameDurationNs = 0;
                m_currentPositionUs = tailUs;
                m_deliveredPtsUs = -1;
                walk(tailUs, false);
            }
        }
    }
    if (!alive || m_v1Invalid || m_v1Read == playback::V1PollKind::Error) return false;
    undotrace::log("seek:afterDecodeLoop");

    if (foundFrame && m_frame) {
        const auto finish = [&] {
            if (!alive) return false;
            m_currentPositionUs = targetUs;
            completed = true;
            updatePositionUi();
            return true;
        };
        const auto displayUs = sequenceActive() ? m_timelinePositionUs : targetUs;
        if (sample && allowInterop && displayFrame && !decodeWithoutDisplay && !sample->eofRetry
            && m_frame->format == AV_PIX_FMT_D3D11 && m_lastDecodedFramePtsUs != AV_NOPTS_VALUE) {
            {
                SeekStage stage(sample, &SeekPerfSample::displayNs);
                sample->interopUsed = submitInteropFrame(m_frame, displayUs, targetUs, true);
            }
            if (!alive) return false;
            if (sample->interopUsed) {
                sample->route = QStringLiteral("d3d11");
                return finish();
            }
        } else if (sample && m_seekInteropVetoes) {
            auto &vetoes = *m_seekInteropVetoes;
            if (!allowInterop) vetoes.append(QStringLiteral("!allowInterop"));
            if (!displayFrame) vetoes.append(QStringLiteral("!displayFrame"));
            if (decodeWithoutDisplay) vetoes.append(QStringLiteral("decodeWithoutDisplay"));
            if (sample->eofRetry) vetoes.append(QStringLiteral("eofRetry"));
            if (m_frame->format != AV_PIX_FMT_D3D11)
                vetoes.append(QStringLiteral("m_frame->format != AV_PIX_FMT_D3D11"));
            if (m_lastDecodedFramePtsUs == AV_NOPTS_VALUE)
                vetoes.append(QStringLiteral("m_lastDecodedFramePtsUs == AV_NOPTS_VALUE"));
        }
        AVFrame *displayable;
        QImage image;
        {
            SeekStage stage(sample, &SeekPerfSample::imageNs);
            displayable = ensureSwFrame(m_frame, sample);
            if (!displayable) return false;
            if (sample) ++sample->conversions;
            image = frameToImage(displayable);
            if (image.isNull()) return false;
        }
        changePerfStage(displayFrame ? PerfStage::Compose : PerfStage::Other);
        const Timeline *previewTimeline = this->previewTimeline();
        const bool activeReversed = sequenceActive()
            && m_activeEntry >= 0 && m_activeEntry < m_sequence.size()
            && playbackEntryIsReversed(previewTimeline,
                                       m_sequence[m_activeEntry],
                                       &m_reverseStates);
        const bool reverseTimelineDriven = activeReversed
            || timelineHasActiveReversedSequenceReference(
                previewTimeline, m_timelinePositionUs);
        const bool shapeTimelineDriven = timelineHasActiveShapeClip(
            previewTimeline, m_timelinePositionUs);
        if (reverseTimelineDriven || shapeTimelineDriven || decodeWithoutDisplay || displayFrame) {
            // The normal streaming path fills these caches in
            // presentDecodedFrame(). Reverse playback seeks instead, so keep
            // the compositor's V1 source current here as well. US-2302 / Wave 39
            // (CHANGE 3): KeepDecoder and plain display seeks also update the
            // raw V1 cache so paused clip-local CPU FX redraws
            // (refreshPreviewClipCpuComposite) never compose a stale frame.
            m_rawFrameStale = false;
            m_frameCompositedStale = false;
            m_lastV1RawFrame = image;
            m_lastSourceFrame = image;
            m_lastSourceFrameHasBakedText = false;
            m_lastSourceFrameV1StabBaked = false; // US-2203: a raw V1 frame
        }
        // This path displays a non-baked frame (decodeWithoutDisplay: the
        // caller shows the frame through the nested-sequence SSOT instead).
        if (displayFrame) {
            SeekStage stage(sample, &SeekPerfSample::displayNs);
            if (sample) sample->route = QStringLiteral("cpu");
            QImage displayImage = image;
            if (sequenceActive()
                && m_activeEntry >= 0
                && m_activeEntry < m_sequence.size()) {
                const auto &entry = m_sequence[m_activeEntry];
                displayImage = preparePreviewClipFrame(
                    displayImage, entry, m_activeEntry,
                    static_cast<double>(targetUs) / AV_TIME_BASE,
                    QSize(displayable->width, displayable->height),
                    m_timelinePositionUs);
            }
            m_lastFrameOdtApplied = false;
            if (!reverseTimelineDriven || !m_deferDisplayThisTick)
                this->displaySeekFrameConformed(
                    displayImage,
                    sequenceActive() ? m_timelinePositionUs : targetUs, mode, DisplayPurpose::Seek);
        }
        return finish();
    }

    if (!recovering && m_v1Read != playback::V1PollKind::Error) updatePositionUi();
    return false;
}

int64_t VideoPlayer::syncDecoderToPlayheadIfBehind(bool consumerDecodeFollows, bool streaming)
{
    QPointer<VideoPlayer> alive(this);
    if (asyncSeekBusy()) asyncBarrier();
    if (!alive) return -1;
    if (m_asyncDirty && !recoverAsync()) return -1;
    // A reported fatal result stays on this cursor until an explicit seek.
    if (m_v1Invalid || m_v1Reported) return -1;
    // (c1) Forward media entry where the decoder may lag behind the playhead
    // (SSOT intervals and Wave 39 A3 plain non-precise previewSeek).
    if (!sequenceActive() || m_activeEntry < 0 || m_activeEntry >= m_sequence.size()
        || !m_formatCtx || !m_codecCtx || m_videoStreamIndex < 0)
        return -1;
    const Timeline *timeline = previewTimeline();
    const PlaybackEntry &entry = m_sequence[m_activeEntry];
    if (isShapeClipEntry(timeline, entry)
        || playbackEntryIsReversed(timeline, entry, &m_reverseStates)
        || timelineHasActiveReversedSequenceReference(timeline, m_timelinePositionUs))
        return -1;
    // (c2) Sync an unknown/behind decoder, or rewind after a paused CPU redraw
    // when the consumer's next frame would exceed the reprojection window.
    const int64_t frameUs = m_frameDurationUs > 0 ? m_frameDurationUs : AV_TIME_BASE / 30;
    const bool nextFrameWouldBeRejected = consumerDecodeFollows && m_deliveredPtsUs >= 0
        // Below 0.5x a single source step exceeds the window: rewinding cannot
        // make that step fit. Leave those clips on the existing playback path.
        && fileLocalToTimelineUs(m_activeEntry, m_deliveredPtsUs + frameUs)
                - fileLocalToTimelineUs(m_activeEntry, m_deliveredPtsUs) <= 2 * frameUs
        && (m_lastWindowSyncEntry != m_activeEntry
            || m_lastWindowSyncPlayheadUs != m_timelinePositionUs)
        && fileLocalToTimelineUs(m_activeEntry, m_deliveredPtsUs + frameUs)
            > m_timelinePositionUs + 2 * frameUs;
    if (m_deliveredPtsUs >= 0
        && m_timelinePositionUs - fileLocalToTimelineUs(m_activeEntry, m_deliveredPtsUs)
            <= frameUs * 3 / 2
        && !nextFrameWouldBeRejected)
        return -1;
    // (c3) The target lies inside the file.
    const int64_t targetUs = entryLocalPositionUs(m_activeEntry, m_timelinePositionUs);
    if (m_durationUs > 0 && targetUs >= m_durationUs) {
        ++m_decoderSyncPastEndSkips;
        return -1;
    }
    // (c4) Not a target this file and entry could not reach before, unless it is
    // at least a frame earlier (walking forward past it does not sync again).
    if (m_unreachedSyncUs >= 0 && m_unreachedSyncEntry == m_activeEntry
        && m_unreachedSyncFile == m_loadedFilePath
        && targetUs > m_unreachedSyncUs - frameUs) {
        ++m_decoderSyncUnreachedSkips;
        return -1;
    }

    const bool wake = !streaming && m_v1Ticket;
    const auto resume = qScopeGuard([&] { if (alive && wake && !m_v1Exclusive) armV1Retry(); });
    const PlayerFlagRollback exclusive(this, m_v1Exclusive, !streaming || m_v1Exclusive);
    const PlayerFlagRollback syncing(this, m_decoderSyncing, true);
    const PlayerFlagRollback quiet(this, m_suppressUiUpdates, true);
    const int64_t playheadUs = m_timelinePositionUs;
    // Decode on from the delivered frame when it is known, before the target and
    // within the frame limit; otherwise seek again.
    const bool decodeOn = m_deliveredPtsUs >= 0 && m_deliveredPtsUs < targetUs
        && targetUs - m_deliveredPtsUs <= kDecoderSyncMaxFrames * frameUs;
    if (decodeOn && !streaming) preserveV1();
    if (!alive) return -1;
    bool reached = false;
    bool decoded = false;
    const bool continuing = streaming && m_v1Acquire.syncTarget == targetUs;
    const bool started = continuing || decodeOn || seekInternal(targetUs, false, true);
    if (!alive) return -1;
    if (started) {
        if (!continuing) ++m_decoderSyncs;
        if (nextFrameWouldBeRejected) {
            m_lastWindowSyncPlayheadUs = playheadUs;
            m_lastWindowSyncEntry = m_activeEntry;
        }
        // For clips slower than 0.75x stop before the target if the
        // following consumer frame would fall outside the reprojection window.
        const auto atTarget = [&](int64_t source) {
            return source >= targetUs || (consumerDecodeFollows && source + frameUs >= targetUs
                && fileLocalToTimelineUs(m_activeEntry, source + 2 * frameUs)
                    > playheadUs + 2 * frameUs);
        };
        if (m_v1Enabled) {
            // Intermediate frames affect VFR cadence but cannot change the
            // committed frame, position or geometry on starvation or error.
            auto& progress = m_v1Acquire;
            progress.syncTarget = targetUs;
            playback::V1PollResult last;
            std::optional<V1Timing> beforeLast;
            while (progress.syncFrames < kDecoderSyncMaxFrames) {
                auto item = pollV1(false);
                if (!alive) return -1;
                if (!streaming && item.kind == playback::V1PollKind::EndOfStream)
                    break;
                if (item.kind != playback::V1PollKind::Frame) {
                    if (!streaming) progress = {};
                    return targetUs;
                }
                ++progress.syncFrames;
                double deltaNs;
                const auto timing = nextV1Timing(item.frame.frame.get(),
                    progress.timing.value_or(V1Timing{m_currentPositionUs, m_lastFrameTimestamp,
                                                      m_ptsPeriodNs}), deltaNs);
                reached = atTarget(timing.sourceUs);
                if (!streaming) {
                    // EOF can follow any frame. Keep its predecessor's timing
                    // because presentDecodedFrame computes the final step.
                    beforeLast = progress.timing;
                    last = std::move(item);
                }
                progress.timing = timing;
                if (reached) break;
            }
            if (streaming) {
                progress.synced = true;
            } else {
                if (last.frame.frame) {
                    progress.timing = beforeLast;
                    m_v1Current = {last.frame.width, last.frame.height, last.frame.sentinel, last.epoch};
                    av_frame_unref(m_frame);
                    av_frame_move_ref(m_frame, last.frame.frame.get());
                    decoded = presentDecodedFrame(m_frame, false);
                    if (!alive) return -1;
                }
                progress = {};
            }
        } else {
            for (int n = 0; n < kDecoderSyncMaxFrames && decodeNextFrame(false); ++n) {
                decoded = true;
                reached = atTarget(m_deliveredPtsUs);
                if (reached) break;
            }
        }
    }
    if (m_v1Invalid || m_v1Read == playback::V1PollKind::Error
        || m_v1Read == playback::V1PollKind::WouldBlock) return targetUs;
    // The frame cache a KeepDecoder seek fills (seekInternal's decodeWithoutDisplay
    // branch), which the clip-local CPU preview composes from.
    if (decoded && m_frame) {
        if (AVFrame *displayable = ensureSwFrame(m_frame)) {
            const QImage image = frameToImage(displayable);
            if (!image.isNull()) {
                m_rawFrameStale = false;
                m_frameCompositedStale = false;
                m_lastV1RawFrame = image;
                m_lastSourceFrame = image;
                m_lastSourceFrameHasBakedText = false;
                m_lastSourceFrameV1StabBaked = false;
            }
        }
    }
    if (!alive) return -1;
    m_timelinePositionUs = playheadUs;
    if (!reached && !(streaming && m_v1Enabled))
        rememberUnreachedDecoderSync(targetUs);
    return targetUs;
}

void VideoPlayer::rememberUnreachedDecoderSync(int64_t targetUs)
{
    observeV1(v1Event(V1TestPoint::SyncUnreached));
    m_unreachedSyncUs = targetUs;
    m_unreachedSyncEntry = m_activeEntry;
    m_unreachedSyncFile = m_loadedFilePath;
}

bool VideoPlayer::decodeCatchupFrame(bool *decoderEof)
{
    QPointer<VideoPlayer> alive(this);
    if (!m_v1Acquire.audio) {
        m_v1Acquire.start = v1Now();
        m_v1Acquire.audio = v1Clock(m_v1Acquire.start);
    }
    const auto start = m_v1Acquire.start;
    const auto audio = *m_v1Acquire.audio;
    if (!decodeNextFrame(false, decoderEof, m_frame, true))
        return false;

    // Hold the candidate until a real successor is known. A failed probe
    // leaves it presentable, and a rejected successor stays queued in order.
    const auto &entry = m_sequence[m_activeEntry];
    const auto clipOutUs = static_cast<int64_t>(entry.clipOut * AV_TIME_BASE);
    const auto endUs = qRound64(entry.timelineEnd * AV_TIME_BASE);
    const auto sourcePts = [this](const AVFrame *frame) -> int64_t {
        const auto pts = frame->best_effort_timestamp != AV_NOPTS_VALUE
            ? frame->best_effort_timestamp : frame->pts;
        return pts == AV_NOPTS_VALUE ? -1 : positionFromStreamTimestamp(pts);
    };
    const auto plainAt = [this](int64_t us) {
        const auto active = findActiveEntriesAt(us);
        return active.size() == 1 && active.front() == m_activeEntry
            && !nestedSequencePreviewActive(previewTimeline(), us);
    };
    while (m_skippedThisTick < 2 && (!m_v1Enabled || m_v1Options.capacity > 1)) {
        const int64_t pts = sourcePts(m_frame);
        if (pts <= m_lastDecodedFramePtsUs || pts >= clipOutUs
            || (m_durationUs > 0 && pts >= m_durationUs))
            break;
        const auto candidate = fileLocalToTimelineUs(m_activeEntry, pts);
        const double speed = effectiveClipSourceSpeedAt(m_activeEntry, candidate);
        const playback::CatchupCandidate frame{m_timelinePositionUs, candidate, endUs,
            m_deadline.sourcePeriodNs() / speed};
        if (!m_avSync.shouldSkipNextFrame(audio, start, frame, m_skippedThisTick,
                v1Now() - start, m_playbackSpeed, sequenceActive(), m_playing, false)
            || !plainAt(candidate))
            break;

        AVFrame *nextFrame = av_frame_alloc();
        if (!nextFrame || !decodeNextFrame(false, nullptr, nextFrame, true)) {
            av_frame_free(&nextFrame);
            if (!alive) return false;
            break;
        }
        m_lookahead = nextFrame;
        const auto nextPts = sourcePts(m_lookahead);
        if (nextPts <= pts || nextPts >= clipOutUs || (m_durationUs > 0 && nextPts >= m_durationUs))
            break;
        const auto next = fileLocalToTimelineUs(m_activeEntry, nextPts);
        if (!m_avSync.canReplace(frame, next, audio.audibleUs) || !plainAt(next))
            break;

        presentDecodedFrame(m_frame, false);
        if (!alive) return false;
        // Keep the stale-reprojection guard local to one source step. Only
        // the final presentation updates widgets and emits positionChanged.
        m_timelinePositionUs = candidate;
        ++m_skippedThisTick;
        av_frame_unref(m_frame);
        av_frame_move_ref(m_frame, m_lookahead);
        m_v1Current = m_v1Ahead;
        av_frame_free(&m_lookahead);
    }
    if (m_skippedThisTick)
        m_deadline.rebaseAfterCatchup(start);
    return presentDecodedFrame(m_frame, true);
}

bool VideoPlayer::decodeNextFrame(bool displayFrame, bool *decoderEof, AVFrame *raw, bool streaming)
{
    if (decoderEof)
        *decoderEof = false;
    if (!m_formatCtx || !m_codecCtx || !m_packet || !m_frame)
        return false;

    if (m_v1Enabled) {
        if (streaming || (m_v1Exclusive && !m_v1Epoch)) return readV1(displayFrame, decoderEof, raw);
        const bool wake = m_v1Ticket != 0;
        QPointer<VideoPlayer> alive(this);
        const auto resume = qScopeGuard([&] { if (alive && wake) armV1Retry(); });
        const V1Lease exclusive(this);
        preserveV1();
        return alive && readV1(displayFrame, decoderEof, raw);
    }
    if (raw == nullptr || raw == m_frame) m_v1Eof = false;
    // Raw reads defer all position/cadence changes until catch-up commits.
    AVFrame *target = raw ? raw : m_frame;
    const bool probing = target != m_frame;
    int receiveResult;
    const auto receiveFrame = [&]() -> bool {
        if (m_lookahead) {
            av_frame_unref(target);
            av_frame_move_ref(target, m_lookahead);
            av_frame_free(&m_lookahead);
            receiveResult = 0;
        } else {
            observeV1(v1Event(V1TestPoint::BeforeReceive));
            receiveResult = avcodec_receive_frame(m_codecCtx, target);
        }
        if (receiveResult == 0)
            return raw || presentDecodedFrame(m_frame, displayFrame);
        return false;
    };

    if (receiveFrame())
        return true;

    // A speculative read must stop on the first decoder error. Normal
    // playback retains its existing packet recovery and EOF handling.
    if (probing && receiveResult != AVERROR(EAGAIN))
        return false;
    int readResult;
    for (;;) {
        observeV1(v1Event(V1TestPoint::BeforeRead));
        readResult = av_read_frame(m_formatCtx, m_packet);
        if (readResult < 0) break;
        if (m_packet->stream_index != m_videoStreamIndex) {
            av_packet_unref(m_packet);
            continue;
        }

        observeV1(v1Event(V1TestPoint::BeforeSend));
        const int sendResult = avcodec_send_packet(m_codecCtx, m_packet);
        av_packet_unref(m_packet);
        if (sendResult < 0) {
            if (probing)
                return false;
            continue;
        }

        if (receiveFrame())
            return true;
        if (probing && receiveResult != AVERROR(EAGAIN))
            return false;
    }
    if (probing && readResult != AVERROR_EOF)
        return false;

    observeV1(v1Event(V1TestPoint::BeforeSend));
    const int drainResult = avcodec_send_packet(m_codecCtx, nullptr);
    if (drainResult >= 0 && receiveFrame())
        return true;

    if (decoderEof)
        m_v1Eof = *decoderEof = readResult == AVERROR_EOF
            && (drainResult == AVERROR_EOF || (drainResult >= 0 && receiveResult == AVERROR_EOF));
    return false;
}

VideoPlayer::V1Timing VideoPlayer::nextV1Timing(const AVFrame* frame, V1Timing previous,
                                                 double& incomingPtsDeltaNs) const
{
    return frameTiming(frame, previous, incomingPtsDeltaNs, m_v1TimeBase,
                       m_v1Start == AV_NOPTS_VALUE ? 0 : m_v1Start, m_durationUs, m_frameDurationUs, m_deadline);
}

VideoPlayer::V1Timing VideoPlayer::frameTiming(const AVFrame *frame, V1Timing previous,
    double &incomingPtsDeltaNs, AVRational base, int64_t start, int64_t durationUs, int64_t step,
    const playback::PlaybackDeadlineScheduler &cadence)
{
    int64_t positionUs = previous.sourceUs;
    const int64_t bestEffortTimestamp =
        (frame->best_effort_timestamp != AV_NOPTS_VALUE) ? frame->best_effort_timestamp : frame->pts;

    if (bestEffortTimestamp != AV_NOPTS_VALUE) {
        positionUs = av_rescale_q(bestEffortTimestamp - start, base, AV_TIME_BASE_Q);
    } else if (step > 0) {
        positionUs += step;
    }

    positionUs = qMax<int64_t>(0, positionUs);
    if (durationUs > 0)
        positionUs = qMin(positionUs, durationUs);
    // Estimate VFR cadence without looking ahead or decoding extra frames.
    // Flushes clear the prior timestamp so a seek is never a frame interval.
    const AVRational timeBase = base;
    const double tickNs = av_q2d(timeBase) * 1e9;
#if LIBAVUTIL_VERSION_MAJOR >= 58
    const int64_t duration = frame->duration;
#else
    const int64_t duration = frame->pkt_duration;
#endif
    incomingPtsDeltaNs = previous.timestamp != AV_NOPTS_VALUE
        && bestEffortTimestamp > previous.timestamp
        ? (static_cast<double>(bestEffortTimestamp) - previous.timestamp) * tickNs : 0;
    const double durationNs = duration > 0 ? duration * tickNs : 0;
    return {positionUs, bestEffortTimestamp,
            cadence.presentationPeriodNs(incomingPtsDeltaNs, durationNs, tickNs, previous.periodNs),
            durationNs};
}

bool VideoPlayer::presentDecodedFrame(AVFrame *frame, bool displayFrameRequested)
{
    QPointer<VideoPlayer> alive(this);
    if (m_asyncEnabled) {
        if (m_v1Width > 0 && m_v1Height > 0 &&
            (m_v1Width != frame->width || m_v1Height != frame->height)) invalidateHistory();
        if (!alive) return false;
        m_gopOrigin = AV_NOPTS_VALUE;
        m_watermark.timestamp = AV_NOPTS_VALUE;
        m_satisfied.reset();
        m_displayTarget.reset();
        m_backupTarget.reset();
        m_backupFrame = {};
        m_displayFrame = {};
        m_displayRef.reset();
        if (!alive) return false;
        m_displayEvent = {SeekPoint::Submit};
    }
    if (m_v1Enabled) {
        const auto sar = m_v1StreamSar.num > 0 && m_v1StreamSar.den > 0
            ? m_v1StreamSar : frame->sample_aspect_ratio;
        if (frame->width != m_v1Width || frame->height != m_v1Height
            || (sar.num > 0 && sar.den > 0)) {
            const double ratio = sar.num > 0 && sar.den > 0 ? av_q2d(sar) : 1.0;
            m_displayAspectRatio = double(frame->width) * ratio / frame->height;
        }
        m_v1Width = frame->width;
        m_v1Height = frame->height;
    } else {
        m_v1Width = m_codecCtx->width;
        m_v1Height = m_codecCtx->height;
    }
    // Apply private decode-on timing only when the consumer frame commits.
    const auto previous = m_v1Acquire.timing.value_or(
        V1Timing{m_currentPositionUs, m_lastFrameTimestamp, m_ptsPeriodNs});
    m_v1Acquire.timing.reset();
    double incomingPtsDeltaNs;
    const auto timing = nextV1Timing(frame, previous, incomingPtsDeltaNs);
    const auto positionUs = timing.sourceUs;
    const auto previousPeriodNs = previous.periodNs;
    const auto bestEffortTimestamp = timing.timestamp;
    m_lastFrameTimestamp = timing.timestamp;
    m_ptsPeriodNs = timing.periodNs;
    const double durationNs = timing.durationNs;
    m_lastRawFrameDurationNs = m_deadline.validatedFrameDurationNs(durationNs);
    m_lastDecodedFramePtsUs = bestEffortTimestamp != AV_NOPTS_VALUE ? positionUs : AV_NOPTS_VALUE;
    m_currentPositionUs = positionUs;
    m_deliveredPtsUs = positionUs; // US-2400 (s1)
    // A consumer decode clears (s2) once it reaches the unreached target; short of
    // it, (c4) keeps blocking the re-seek and the tick walks forward as before.
    if (!m_decoderSyncing && m_unreachedSyncUs >= 0
        && positionUs >= m_unreachedSyncUs
                - (m_frameDurationUs > 0 ? m_frameDurationUs : AV_TIME_BASE / 30))
        m_unreachedSyncUs = -1;

    if (displayFrameRequested) {
        const auto presented = [&] {
            if (!alive) return;
            if (m_asyncEnabled) {
                m_displayEvent.serial = ++m_serial;
                m_displayEvent.generation = m_asyncGen;
                m_displayEvent.ptsUs = m_lastDecodedFramePtsUs;
                traceDraw(m_displayEvent);
                if (m_playing && m_v1Options.observeAsyncSeek) {
                    auto shown = m_displayEvent;
                    shown.point = SeekPoint::PlaybackPresented;
                    shown.sentinel = m_v1Current.sentinel;
                    shown.cursor = m_v1Key;
                    const auto observe = m_v1Options.observeAsyncSeek;
                    observe(shown);
                    if (!alive) return;
                }
            }
            auto event = v1Event(V1TestPoint::Present);
            event.sentinel = m_v1Current.sentinel;
            event.epoch = m_v1Current.epoch;
            event.width = m_v1Width;
            event.height = m_v1Height;
            observeV1(event);
            if (alive) updatePositionUi(previousPeriodNs, incomingPtsDeltaNs);
        };
        const qint64 pts = sequenceActive() && m_activeEntry >= 0 && m_activeEntry < m_sequence.size()
            ? fileLocalToTimelineUs(m_activeEntry, positionUs) : positionUs;
        if (submitInteropFrame(frame, pts, positionUs, false)) {
            presented();
            return true;
        }
        if (!alive) return false;
        AVFrame *displayable = ensureSwFrame(frame);
        if (!displayable)
            return false;
        const QImage image = frameToImage(displayable);
        if (image.isNull())
            return false;
        // Cache the raw V1 source BEFORE the display gate so the Phase 1d
        // compositor in handlePlaybackTick has the latest frame to paint
        // overlays on, even when we defer the displayFrame call below.
        // m_lastV1RawFrame is the dedicated compositor base — it stays a
        // pristine V1 frame regardless of what displayFrame writes back
        // into m_lastSourceFrame later in the pipeline.
        const auto sar = frame->sample_aspect_ratio;
        m_frameGeometryValid = (!sar.num || sar.num == sar.den)
            && !frame->crop_left && !frame->crop_right && !frame->crop_top && !frame->crop_bottom
            && frame->width == (m_v1Enabled ? m_v1Current.width : m_v1Width)
            && frame->height == (m_v1Enabled ? m_v1Current.height : m_v1Height);
        m_rawFrameStale = false;
        m_frameCompositedStale = false;
        m_lastV1RawFrame = image;
        m_lastSourceFrame = image;
        m_lastSourceFrameHasBakedText = false;
        m_lastSourceFrameV1StabBaked = false; // US-2203: a raw V1 frame
        if (!m_deferDisplayThisTick) {
            changePerfStage(PerfStage::Compose);
            const qint64 displayTimelineUs = pts;
            QImage displayImage = image;
            if (sequenceActive()
                && m_activeEntry >= 0
                && m_activeEntry < m_sequence.size()) {
                const auto &entry = m_sequence[m_activeEntry];
                const double sourceSec =
                    static_cast<double>(
                        entryLocalPositionUs(m_activeEntry, displayTimelineUs))
                    / AV_TIME_BASE;
                displayImage = preparePreviewClipFrame(
                    displayImage, entry, m_activeEntry, sourceSec,
                    QSize(displayable->width, displayable->height),
                    displayTimelineUs);
            }
            // This path displays a non-baked frame.
            m_lastFrameOdtApplied = false;
            displaySeekFrameConformed(displayImage, displayTimelineUs, SeekDisplayMode::Default,
                                      DisplayPurpose::Playback);
        }
        presented();
    }

    return true;
}


AVFrame *VideoPlayer::ensureSwFrame(AVFrame *frame, SeekPerfSample *sample)
{
    if (!frame)
        return nullptr;
    if (m_hwPixFmt == AV_PIX_FMT_NONE || frame->format != m_hwPixFmt)
        return frame;
    if (!m_swFrame)
        return nullptr;

    av_frame_unref(m_swFrame);
    QPointer<VideoPlayer> alive(this);
    observeV1(v1Event(V1TestPoint::BeforeTransfer));
    if (!alive) return nullptr;
    if (sample) ++sample->transfers;
    const auto &transfer = m_v1Options.transferFrame;
    if ((transfer ? transfer(m_swFrame, frame, 0) : av_hwframe_transfer_data(m_swFrame, frame, 0)) < 0) {
        qWarning() << "av_hwframe_transfer_data failed";
        return nullptr;
    }
    if (av_frame_copy_props(m_swFrame, frame) < 0) return nullptr;
    m_swFrame->pts = frame->pts;
    m_swFrame->best_effort_timestamp = frame->best_effort_timestamp;
    return m_swFrame;
}

QImage VideoPlayer::seekFrameToImage(const AVFrame *frame)
{
    // CPU consumers of an async seek must see the same RGB rounding and
    // matrix as a software decode. Repack downloaded 4:2:0 without changing
    // sample depth before using the planar decoder's normal RGB path.
    if (m_hwPixFmt != AV_PIX_FMT_D3D11
        || (frame->format != AV_PIX_FMT_NV12 && frame->format != AV_PIX_FMT_P010))
        return frameToImage(frame);

    playback::V1Frame planar;
    planar.frame.reset(av_frame_alloc());
    auto *dst = planar.frame.get();
    if (!dst) return {};
    dst->width = frame->width;
    dst->height = frame->height;
    dst->format = frame->format == AV_PIX_FMT_NV12 ? AV_PIX_FMT_YUV420P : AV_PIX_FMT_YUV420P10;
    if (av_frame_get_buffer(dst, 32) < 0) return {};
    auto *unpack = sws_getContext(frame->width, frame->height, AVPixelFormat(frame->format),
                                  dst->width, dst->height, AVPixelFormat(dst->format),
                                  SWS_POINT | SWS_BITEXACT, nullptr, nullptr, nullptr);
    if (!unpack) return {};
    const int rows = sws_scale(unpack, frame->data, frame->linesize, 0, frame->height,
                               dst->data, dst->linesize);
    sws_freeContext(unpack);
    return rows == dst->height ? frameToImage(dst) : QImage{};
}

QImage VideoPlayer::frameToImage(const AVFrame *frame)
{
    if (!frame || frame->width <= 0 || frame->height <= 0) {
        qWarning() << "frameToImage: invalid frame";
        return {};
    }

    const bool hdr = primaryWantsRgba64();
    const bool hasAlpha = pixelFormatHasAlpha(
        static_cast<AVPixelFormat>(frame->format));
    const AVPixelFormat dstPixFmt = hdr ? AV_PIX_FMT_RGBA64LE
        : hasAlpha ? AV_PIX_FMT_RGBA : AV_PIX_FMT_RGB24;
    // Phase 1e proxy: optionally downscale during sws_scale so the
    // destination QImage is 1/N each axis. Compose draws this small
    // image at full canvas dst rect with nearest sampling.
    const int proxy = playbackProxyDivisor();
    const int dstW = qMax(2, frame->width  / proxy);
    const int dstH = qMax(2, frame->height / proxy);

    if (m_seedGen && m_relay->preview.source && frame == m_frame) {
        auto preview = std::exchange(m_relay->preview, {});
        // Holding the SW clone prevents plane address reuse. A skip, a
        // changed preview setting or a late task takes the usual path.
        if (!hdr && m_hwPixFmt == AV_PIX_FMT_D3D11 && m_v1Enabled
            && frame->format == AV_PIX_FMT_NV12 && frame->data[0] == preview.source->data[0]
            && frame->data[1] == preview.source->data[1] && proxy == preview.divisor
            && preview.image.isFinished() && preview.image.resultCount() > 0) {
            const auto rgb = preview.image.result();
            if (!rgb.isNull() && rgb.size() == QSize(dstW, dstH)) {
                if (m_perfTick.active) m_perfTick.decodeDivisor = proxy;
                return rgb;
            }
        }
    }

    const QImage image = m_swsBuffer.scaleFrameToQImagePadded(
        m_swsCtx, frame, QSize(dstW, dstH), dstPixFmt,
        !hdr && m_hwPixFmt == AV_PIX_FMT_D3D11 && (frame == m_swFrame || m_v1Enabled));
    if (image.isNull()) {
        qWarning() << "frameToImage: padded sws_scale failed";
        return {};
    }
    if (m_perfTick.active)
        m_perfTick.decodeDivisor = proxy;
    return image;
}

AVRational VideoPlayer::streamFrameRate() const
{
    return m_v1Rate;
}

void VideoPlayer::updateStreamFrameRate()
{
    const auto rate = streamFrameRate();
    m_deadline.setClipBoundaryRate(rate.num, rate.den);
    m_frameDurationUs = qMax<int64_t>(1, av_rescale_q(1, av_inv_q(rate), AV_TIME_BASE_Q));
}

int64_t VideoPlayer::streamTimestampForPosition(int64_t positionUs) const
{
    if (!m_formatCtx || m_videoStreamIndex < 0)
        return positionUs;

    int64_t timestamp = av_rescale_q(positionUs, AV_TIME_BASE_Q, m_v1TimeBase);
    if (m_v1Start != AV_NOPTS_VALUE)
        timestamp += m_v1Start;
    return timestamp;
}

int64_t VideoPlayer::positionFromStreamTimestamp(int64_t timestamp) const
{
    if (!m_formatCtx || m_videoStreamIndex < 0)
        return timestamp;

    if (m_v1Start != AV_NOPTS_VALUE)
        timestamp -= m_v1Start;
    return av_rescale_q(timestamp, m_v1TimeBase, AV_TIME_BASE_Q);
}

int VideoPlayer::sliderPositionForUs(int64_t positionUs) const
{
    const int64_t positionMs = qMax<int64_t>(0, positionUs / 1000);
    return static_cast<int>(qMin<int64_t>(positionMs, std::numeric_limits<int>::max()));
}

double VideoPlayer::streamDisplayAspectRatio() const
{
    if (m_v1Epoch || asyncSeekBusy()) return m_displayAspectRatio;
    if (!m_formatCtx || !m_codecCtx || m_videoStreamIndex < 0 || m_v1Height <= 0)
        return 0.0;

    AVStream *stream = m_formatCtx->streams[m_videoStreamIndex];
    AVRational sampleAspect = av_guess_sample_aspect_ratio(m_formatCtx, stream, nullptr);
    if (sampleAspect.num <= 0 || sampleAspect.den <= 0)
        sampleAspect = stream->sample_aspect_ratio;
    if (sampleAspect.num <= 0 || sampleAspect.den <= 0)
        sampleAspect = m_codecCtx->sample_aspect_ratio;

    double aspectRatio = static_cast<double>(m_v1Width) / m_v1Height;
    if (sampleAspect.num > 0 && sampleAspect.den > 0)
        aspectRatio *= av_q2d(sampleAspect);

    return (aspectRatio > 0.0 && std::isfinite(aspectRatio)) ? aspectRatio : 0.0;
}

double VideoPlayer::effectiveDisplayAspectRatio() const
{
    if (m_projectOutputSize.isValid() && m_projectOutputSize.height() > 0)
        return static_cast<double>(m_projectOutputSize.width()) / m_projectOutputSize.height();

    if (m_displayAspectRatio > 0.0 && std::isfinite(m_displayAspectRatio))
        return m_displayAspectRatio;

    if (!m_currentFrameImage.isNull() && m_currentFrameImage.height() > 0)
        return static_cast<double>(m_currentFrameImage.width()) / m_currentFrameImage.height();

    return 0.0;
}

QSize VideoPlayer::fittedDisplaySize(const QSize &bounds) const
{
    if (!bounds.isValid())
        return QSize(1, 1);

    const double aspectRatio = effectiveDisplayAspectRatio();
    if (!(aspectRatio > 0.0) || !std::isfinite(aspectRatio))
        return bounds;

    int targetWidth = bounds.width();
    int targetHeight = qRound(targetWidth / aspectRatio);
    if (targetHeight > bounds.height()) {
        targetHeight = bounds.height();
        targetWidth = qRound(targetHeight * aspectRatio);
    }

    return QSize(qMax(1, targetWidth), qMax(1, targetHeight));
}

bool VideoPlayer::refreshPreviewClipCpuComposite(bool settingsChanged)
{
    int cpuTarget = -1;
    const bool cpuStack = activePreviewClipCpuStack(m_timelinePositionUs, &cpuTarget);
    // US-2400: compose the playhead's frame, not the one a seek left behind.
    if (cpuStack) {
        QPointer<VideoPlayer> alive(this);
        const auto synced = syncDecoderToPlayheadIfBehind(/*consumerDecodeFollows=*/false);
        if (!alive || m_v1Invalid || (synced >= 0 && (m_v1Read == playback::V1PollKind::Error
            || m_v1Read == playback::V1PollKind::WouldBlock))) return true;
    }
    if ((!cpuStack && !settingsChanged) || m_lastV1RawFrame.isNull()) {
        return false;
    }

    const Timeline *timeline = previewTimeline();
    if (!timeline && !settingsChanged)
        return false;

    const QVector<int> activeEntries = findActiveEntriesAt(m_timelinePositionUs);
    QVector<DecodedLayer> layers;
    layers.reserve(activeEntries.size());
    QVector<ActivePreviewAdjustmentClip> adjustments;
    adjustments.reserve(activeEntries.size());
    bool targetPrepared = false;

    for (int entryIndex : activeEntries) {
        if (entryIndex < 0 || entryIndex >= m_sequence.size())
            continue;
        const PlaybackEntry &entry = m_sequence.at(entryIndex);
        if (appendPreviewAdjustmentClip(
                timeline, entry, m_timelinePositionUs, &adjustments)) {
            continue;
        }

        DecodedLayer layer;
        if (isNullObjectEntry(entry)) {
            layer.isFresh = true;
        } else if (entryIndex == m_activeEntry) {
            const QSize sourceSize =
                (m_codecCtx && m_v1Width > 0 && m_v1Height > 0)
                ? QSize(m_v1Width, m_v1Height)
                : m_lastV1RawFrame.size();
            const double sourceSeconds = static_cast<double>(
                entryLocalPositionUs(entryIndex, m_timelinePositionUs))
                / AV_TIME_BASE;
            bool clipFxApplied = false;
            layer.rgb = preparePreviewClipFrame(
                m_lastV1RawFrame, entry, entryIndex, sourceSeconds,
                sourceSize, m_timelinePositionUs, &clipFxApplied);
            layer.isFresh = true;
            targetPrepared = entryIndex == cpuTarget && clipFxApplied;
        } else {
            if (!harvestOverlayLayer(entry, entryIndex, &layer))
                continue;
            if (entryIndex == cpuTarget && !layer.rgb.isNull())
                targetPrepared = true;
        }

        layer.colorMeta = entry.colorMeta;
        applyLayerMotionOpacity(
            timeline, entry, m_timelinePositionUs, entry.opacity, &layer);
        populateLayerMetadata(timeline, entry, entryIndex, &layer);
        layers.append(layer);
    }

    if ((!targetPrepared && !settingsChanged) || layers.isEmpty())
        return false;

    std::stable_sort(
        layers.begin(), layers.end(), clipstack::layerPaintOrderLess);
    if (veditor::parentingEnabledFromEnv())
        resolveDecodedLayerParentSources(layers, timeline, m_timelinePositionUs);

    QSize canvasSize = m_projectOutputSize.isValid()
        ? m_projectOutputSize : QSize(m_canvasWidth, m_canvasHeight);
    if (canvasSize.isEmpty())
        canvasSize = m_lastSourceFrame.size();
    if (canvasSize.isEmpty())
        return false;
    if (m_parentAdmissionObservation)
        recordParentAdmissionForTest("cpu-composite", layers, canvasSize);

    // US-2203: with other layers every keyed layer (US-2301: any track) is
    // stabilized here, before the fit.
    const bool v1StabBaked = warpV1ForCpuComposite(layers);
    for (DecodedLayer &layer : layers) {
        layer.rgb = snsfit::maybeFit(
            layer.rgb, layer.fitContain, layer.fitCover, canvasSize);
    }

    const bool trackMattePresent = settingsChanged && hasDecodedTrackMatte(layers);
    QImage canvas;
    if (settingsChanged && (adjustments.isEmpty() || trackMattePresent)
        && !hasDecodedSpecialBlend(layers)) {
        canvas = tryGpuComposeLayers(layers, canvasSize);
    }
    if (!canvas.isNull()) {
        if (!adjustments.isEmpty())
            canvas = applyPreviewAdjustmentClipsAfterMatte(canvas, adjustments);
        if (m_glPreview)
            setCompositeBakedModeForDisplay(true);
        displayFrame(canvas, false, m_timelinePositionUs, v1StabBaked);
        return true;
    }

    canvas = QImage(canvasSize, QImage::Format_ARGB32_Premultiplied);
    if (canvas.isNull())
        return false;
    canvas.fill(Qt::black);
    if (adjustments.isEmpty())
        composeMultiTrackFrameInto(canvas, layers);
    else
        composePreviewFrameWithAdjustmentClips(canvas, layers, adjustments);

    if (m_glPreview)
        setCompositeBakedModeForDisplay(true);
    m_lastFrameOdtApplied = false;
    displayFrame(canvas, false, m_timelinePositionUs, v1StabBaked);
    return true;
}

bool VideoPlayer::hasCurrentInteropFrame() const
{
    if (m_displayEvent.stage && m_displayEvent.serial == m_serial) {
        const auto *f = m_displayFrame.frame ? m_displayFrame.frame.get() : m_frame;
        return m_displayEvent.hardware && f && f->hw_frames_ctx && f->data[0]
            && m_displayEvent.identity == SeekJob::identity(f);
    }
    if (m_displayFrame.frame && m_rawFrameStale) return true;
    return m_frame && m_frame->format == AV_PIX_FMT_D3D11 && m_hwPixFmt == AV_PIX_FMT_D3D11
        && m_frame->data[0] && m_frame->hw_frames_ctx && m_frame->hw_frames_ctx->data
        && !m_v1Invalid && m_gpuDecodedUs == m_lastDecodedFramePtsUs
        && m_gpuCursor == m_v1Key && m_currentPositionUs == m_gpuSourceUs
        && (m_frame->best_effort_timestamp != AV_NOPTS_VALUE
            ? m_frame->best_effort_timestamp : m_frame->pts) == m_gpuTimestamp;
}

QImage VideoPlayer::currentPreviewPixels()
{
    if (m_rawFrameStale) {
        if (!hasCurrentInteropFrame() || !materializeInteropFrame()) return {};
    }
    return m_currentFrameImage;
}

bool VideoPlayer::materializeInteropFrame()
{
    if (seekFault(SeekFault::Materialize)) return false;
    auto *sw = ensureSwFrame(m_displayFrame.frame ? m_displayFrame.frame.get() : m_frame);
    if (!sw) return false;
    const auto image = m_displayEvent.stage ? seekFrameToImage(sw) : frameToImage(sw);
    if (image.isNull()) return false;
    m_currentFrameImage = m_lastSourceFrame = m_lastV1RawFrame = image;
    // Consumers can read these pixels while a frameComposited notification is still pending.
    m_rawFrameStale = false;
    return true;
}

void VideoPlayer::refreshDisplayedFrame()
{
    if (m_delivering || m_target) return;
    QPointer<VideoPlayer> alive(this);
    if (asyncSeekBusy()) {
        invalidatePlayStart();
        revokeAsync();
        if (!alive) return;
        m_pendingSeekMs = -1;
        m_seekTimer->stop();
        if (m_rawFrameStale && currentPreviewPixels().isNull()) return;
        if (!m_lastSourceFrame.isNull()) {
            ++m_serial;
            m_displayEvent.serial = m_serial;
            const auto displayUs = m_displayTarget ? m_displayTarget->timeline :
                (sequenceActive() ? m_timelinePositionUs : m_currentPositionUs);
            displayFrame(m_lastSourceFrame, m_lastSourceFrameHasBakedText, displayUs, m_lastSourceFrameV1StabBaked);
        }
        return;
    }
    if ((m_v1Enabled || m_rawFrameStale) && (m_playbackTickInProgress || m_v1Exclusive)) {
        m_v1DeferredRedraw = true;
        return;
    }
    const bool wake = m_v1Ticket != 0;
    const auto resume = qScopeGuard([&] { if (alive && wake && !m_v1Ticket) armV1Retry(); });
    const V1Lease exclusive(this);
    undotrace::log("refresh:enter");
    if (m_rawFrameStale) {
        if (!hasCurrentInteropFrame()) {
            m_rawFrameStale = false;
            m_frameCompositedStale = false;
            if (m_codecCtx && !m_seekInProgress)
                seekInternal(m_currentPositionUs, true, true);
            return;
        }
        if (!materializeInteropFrame()) return;
    }
    // Use the raw source cache, NOT m_currentFrameImage — the latter is
    // already composited, so re-running composeFrameWithOverlays on it
    // would burn the overlays in twice (visible as duplicated text when
    // an existing overlay is selected and setTextOverlays re-pushes).
    if (m_lastSourceFrame.isNull())
        return;

    // A paused effect-dialog preview has no playback tick to rebuild V2+
    // layers. Recompose before any early return whenever an active stack has
    // forced clip-local CPU FX, including FilmGrain and sibling-Echo frames.
    if (refreshPreviewClipCpuComposite())
        return;

    // US-2302: in a nested-sequence SSOT interval a frame the CPU preview
    // composed above (no baked text) goes back to the SSOT once that preview
    // is gone.
    if (!m_lastSourceFrameHasBakedText
        && displayNestedSequenceFrameAt(previewTimeline(), m_timelinePositionUs))
        return;

    if (m_lastSourceFrameHasBakedText) {
        const Timeline *previewTimeline = this->previewTimeline();
        QSize renderSize = m_projectOutputSize.isValid()
            ? m_projectOutputSize
            : QSize(m_canvasWidth, m_canvasHeight);
        if (renderSize.isEmpty())
            renderSize = m_lastSourceFrame.size();
        if (previewTimeline && !renderSize.isEmpty()) {
            const auto [refreshed, ssotPath] = renderPreviewFrameCached(
                previewTimeline, m_timelinePositionUs, renderSize);
            if (!refreshed.isNull()) {
                if (m_perfTick.active) {
                    m_perfTick.path = ssotPath;
                    m_perfTick.canvasDivisor = 1;
                }
                m_lastFrameOdtApplied = false;
                m_lastFrameTransitionsApplied = true;
                displayFrame(refreshed, true, m_timelinePositionUs, true);
                return;
            }
        }
        // If the authoritative timeline cannot be rendered, preserve the
        // last valid nested frame without burning the new overlay list into
        // it a second time.
        m_lastFrameOdtApplied = false;
        m_lastFrameTransitionsApplied = true;
        displayFrame(m_lastSourceFrame, true, m_timelinePositionUs,
                     m_lastSourceFrameV1StabBaked);
        return;
    }
    undotrace::log("refresh:conform");
    if (sequenceActive()
        && !m_lastV1RawFrame.isNull()
        && m_activeEntry >= 0
        && m_activeEntry < m_sequence.size()) {
        const QVector<int> activeIdxs = findActiveEntriesAt(m_timelinePositionUs);
        const auto &e = m_sequence[m_activeEntry];
        if (!hasOverlayActive(activeIdxs) && e.sourceTrack == 0) {
            const Timeline *previewTimeline = this->previewTimeline();
            const QSize sourceSize =
                (m_codecCtx && m_v1Width > 0 && m_v1Height > 0)
                    ? QSize(m_v1Width, m_v1Height)
                    : m_lastV1RawFrame.size();
            const double sourceSec =
                static_cast<double>(
                    entryLocalPositionUs(m_activeEntry, m_timelinePositionUs))
                / AV_TIME_BASE;
            bool clipFxApplied = false;
            const QImage prepared = preparePreviewClipFrame(
                m_lastV1RawFrame, e, m_activeEntry, sourceSec, sourceSize,
                m_timelinePositionUs, &clipFxApplied);

            if (m_projectOutputSize.isValid()) {
                QImage canvas(m_projectOutputSize,
                              QImage::Format_ARGB32_Premultiplied);
                if (!canvas.isNull()) {
                    canvas.fill(Qt::black);
                    DecodedLayer layer;
                    layer.rgb = prepared;
                    layer.isFresh = true;
                    layer.colorMeta = e.colorMeta;
                    applyLayerMotionOpacity(
                        previewTimeline, e, m_timelinePositionUs, e.opacity,
                        &layer);
                    populateLayerMetadata(
                        previewTimeline, e, m_activeEntry, &layer);
                    {
                        double insetFw = 1.0, insetFh = 1.0;
                        if (layer.fitContain && !layer.fitCover) {
                            snsfit::containContentInset(
                                layer.rgb.size(), m_projectOutputSize,
                                insetFw, insetFh);
                        }
                        if (m_glPreview)
                            m_glPreview->setVideoContentInset(insetFw, insetFh);
                    }
                    layer.rgb = snsfit::maybeFit(
                        layer.rgb, layer.fitContain, layer.fitCover,
                        m_projectOutputSize);
                    QVector<DecodedLayer> singleLayer;
                    singleLayer.append(layer);
                    composeMultiTrackFrameInto(canvas, singleLayer);
                    if (m_glPreview)
                        setCompositeBakedModeForDisplay(true);
                    m_lastFrameOdtApplied = false;
                    displayFrame(canvas, false, m_timelinePositionUs, clipFxApplied);
                    return;
                }
            }

            // Without a project canvas the normal raw-frame path is retained.
            // A clip-local CPU stack is already complete and
            // composeFrameWithOverlays intentionally skips it.
            if (clipFxApplied) {
                m_lastFrameOdtApplied = false;
                displayFrame(prepared, false, m_timelinePositionUs, true);  // US-2204
                return;
            }
        }
    }
    // Phase 1e Win #9 — m_lastSourceFrame may hold a canvas-proxy
    // smaller image cached during multi-track playback (when
    // m_textOverlays was empty at compose time, the canvas was sized
    // to the decoded layer res). composeFrameWithOverlays paints text
    // at pixel coordinates on the source — a smaller cached image
    // would shift those positions after GL bilinear upscale to the
    // widget viewport. When text overlays are now present and the
    // cache is undersized, scale it up to full canvas dims so text
    // lands where the user expects (the prior multi-track tick's
    // composited pixels survive the upscale; only resolution drops).
    // Skipped for size-matched frames: single-track playback,
    // PLAYBACK_PROXY=1, or text-overlay-active multi-track which
    // already forced full-res via the gate at handlePlaybackTick.
    if (!m_textOverlays.isEmpty()
        && m_canvasWidth  > 0
        && m_canvasHeight > 0
        && (m_lastSourceFrame.width()  != m_canvasWidth
            || m_lastSourceFrame.height() != m_canvasHeight)) {
        m_lastSourceFrame = m_lastSourceFrame.scaled(
            m_canvasWidth, m_canvasHeight,
            Qt::IgnoreAspectRatio, Qt::FastTransformation);
    }
    // This path displays a non-baked frame.
    m_lastFrameOdtApplied = false;
    undotrace::log("refresh:fallthrough");
    displayFrame(m_lastSourceFrame, false,
                 resolvedDisplayTimelineUsec(-1), m_lastSourceFrameV1StabBaked);
}

void VideoPlayer::showTimelineSkim(const QImage &image)
{
    if (m_playing || image.isNull()) return;
    if (!m_timelineSkimDisplay) {
        m_timelineSkimDisplay = new QLabel(this);
        m_timelineSkimDisplay->setObjectName(QStringLiteral("timelineSkimPreview"));
        m_timelineSkimDisplay->setAttribute(Qt::WA_TransparentForMouseEvents);
        m_timelineSkimDisplay->setAlignment(Qt::AlignCenter);
        m_timelineSkimDisplay->setStyleSheet(QStringLiteral("background: black;"));
    }
    m_timelineSkimImage = image;
    QWidget *surface = m_useGL && m_glPreview ? static_cast<QWidget *>(m_glPreview) : m_videoDisplay;
    m_timelineSkimDisplay->setGeometry(QRect(surface->mapTo(this, QPoint()), surface->size()));
    m_timelineSkimDisplay->setPixmap(QPixmap::fromImage(image.scaled(
        m_timelineSkimDisplay->size(), Qt::KeepAspectRatio, Qt::SmoothTransformation)));
    m_timelineSkimDisplay->show();
    m_timelineSkimDisplay->raise();
}

void VideoPlayer::clearTimelineSkim()
{
    // Reveal the still-live playhead surface without seeking or recompositing.
    if (m_timelineSkimDisplay) m_timelineSkimDisplay->hide();
    m_timelineSkimImage = QImage();
}

void VideoPlayer::resizeEvent(QResizeEvent *event)
{
    QWidget::resizeEvent(event);
    if (!m_timelineSkimImage.isNull()) showTimelineSkim(m_timelineSkimImage);
    if (m_regionPickerOverlay && m_glPreview) {
        QStackedWidget *stack = qobject_cast<QStackedWidget *>(m_glPreview->parentWidget());
        m_regionPickerOverlay->setGeometry(stack ? stack->geometry() : m_glPreview->geometry());
    }
    if (m_wbEyedropperOverlay && m_glPreview) {
        QStackedWidget *stack = qobject_cast<QStackedWidget *>(m_glPreview->parentWidget());
        m_wbEyedropperOverlay->setGeometry(stack ? stack->geometry() : m_glPreview->geometry());
    }
    refreshDisplayedFrame();
}

void VideoPlayer::recordTickTrace(qint64 workNs)
{
    if (!tickTraceEnabled())
        return;
    m_tickTraceWorkNs += workNs;
    if (++m_tickTraceCount < 30)
        return;
    qInfo().nospace()
        << "[tick] ticks=" << m_tickTraceCount
        << " workMs=" << nsToMs(m_tickTraceWorkNs)
        << " decodeMs=" << nsToMs(m_tickTraceDecodeNs)
        << " composeMs=" << nsToMs(m_tickTraceComposeNs);
    m_tickTraceCount = 0;
    m_tickTraceWorkNs = 0;
    m_tickTraceDecodeNs = 0;
    m_tickTraceComposeNs = 0;
}

void VideoPlayer::updateAdaptiveQuality()
{
    // ADAPTIVE-1: 直近 tick の合成ウォール時間とフレーム予算を policy に相談し、
    // 次 tick で使うキャンバス縮小係数 (m_adaptiveCanvasDivisor) と
    // 品質 tier (m_adaptiveQualityTier) を決める。書き出し経路には一切触れない。
    if (!m_adaptivePreviewEnabled) {
        m_adaptiveCanvasDivisor = 1;
        m_adaptiveQualityTier = 0;
        return;
    }

    playback::PlaybackMetrics metrics;
    metrics.trackCount = m_sequence.size();
    metrics.activeClipCount =
        findActiveEntriesAt(m_timelinePositionUs).size();
    metrics.lastFrameRenderMs = m_lastTickRenderMs;
    const int64_t baseFrameUs =
        (m_frameDurationUs > 0) ? m_frameDurationUs : (AV_TIME_BASE / 30);
    const double absSpeed = qMax(0.25, std::abs(m_playbackSpeed));
    // フレーム予算 = 1 フレーム間隔 (ms)。倍速再生時は予算も縮む。
    metrics.targetFrameMs =
        qMax(1.0, (static_cast<double>(baseFrameUs) / 1000.0) / absSpeed);
    metrics.isPlaying = m_playing;
    // プロキシ候補判定: 再生用プレビュープロキシ divisor (環境設定
    // / シークバー左のプロキシボタン m_proxyDivisor) のいずれかが等倍 (1) 以外なら
    // 「プロキシ的な縮小が利用可能」と見なす。ProxyManager のグローバルトグル状態は
    // ここでは参照せず、VideoPlayer 内で確定している縮小設定だけで判定する
    // (依存を最小化し、判定が外部状態に左右されないようにするため)。
    metrics.proxyAvailable = (playbackProxyDivisor() > 1) || (m_proxyDivisor > 1);

    const playback::PlaybackQualityDecision d = m_qualityPolicy.decide(metrics);

    // scaleFactor (1.0 / 0.5 / minScale=0.25) を整数キャンバス縮小係数へ。
    // 1.0→1, 0.5→2, それ未満→4。最低 1px は canvasW/H 側で qMax 済み。
    int divisor = 1;
    if (d.scaleFactor >= 0.99)      divisor = 1;
    else if (d.scaleFactor >= 0.49) divisor = 2;
    else                            divisor = 4;
    m_adaptiveCanvasDivisor = divisor;
    // qualityTier はキャッシュキーの一部。同一プレイヘッドでも tier が違えば別物。
    m_adaptiveQualityTier = divisor;
}

playback::PlaybackPerfPolicy::Canvas
VideoPlayer::playbackCanvasConditions(const DecodedLayer &layer) const
{
    playback::PlaybackPerfPolicy::Canvas c;
    c.playback = m_playing && !m_seekInProgress && m_pendingSeekMs < 0 && m_playbackSpeed > 0;
    c.text = !m_textOverlays.isEmpty() || m_textToolActive;
    c.matte = layer.matteType != TrackMatteType::None || !layer.matteSourceClipId.isEmpty();
    c.hdr = m_hdrInfo.isHdr || m_hdrInfo.bitDepth > 8 || layer.colorMeta.isHdr
        || layer.colorMeta.bitDepth > 8 || tlrcompose16::isRgba64Format(layer.rgb.format());
    c.pixelDependent = layer.fitContain || layer.fitCover || !layer.layerStyle.isIdentity()
        || !layer.parentClipId.isEmpty() || layer.parentHit || layer.isNullObject
        || layer.videoScale != 1 || layer.videoDx != 0 || layer.videoDy != 0
        || layer.rotation2DDegrees != 0 || layer.isVfxFootage
        || m_acesPipeline.enabled || m_stillCompareGlBypassActive || stillCompareActive() || m_onionSkin.enabled
        || m_exposureAidMode != exposureaid::AidMode::None
        || m_safeZonePlatform != safezone::Platform::None || m_regionPickerActive
        || m_wbEyedropperActive || !m_fullPreviewEffects.isEmpty()
        || !m_previewEffects.isEmpty() || !m_gpuPreviewEffects.isEmpty()
        || m_previewGlowEnabled || m_previewBloomEnabled || m_previewChromAbEnabled
        || m_previewLightWrapEnabled || m_previewSharpen || m_previewBlur || m_previewLens
        || m_previewRot3DX || m_previewRot3DY || m_previewRot3DZ
        || (m_glPreview && m_glPreview->hasPlaybackProcessing());
    if (layer.sequenceIdx >= 0 && layer.sequenceIdx < m_sequence.size()) {
        const auto &entry = m_sequence.at(layer.sequenceIdx);
        c.pixelDependent |= !entry.stabilizerKeyframes.isEmpty()
            || entry.leadInType != TransitionType::None || entry.trailOutType != TransitionType::None
            || timeline_nesting::isSequenceClipFilePath(entry.filePath);
        const Timeline *timeline = previewTimeline();
        const auto *clip = clipForPlaybackEntry(timeline, entry);
        if (timeline && !clip)
            c.pixelDependent = true;
        if (clip) {
            c.text |= clip->textManager.count() > 0;
            c.pixelDependent |= clip->isAdjustment || clip->isSequenceReference()
                || !clip->shapes.isEmpty() || clip->is3DLayer || !clip->layer3D.isDefault()
                || !clip->text3DConfig.isEmpty()
                || !clip->brushData.isEmpty() || !clip->nodeGraphJson.isEmpty()
                || clip->motionBlurEnabled || clipanim::hasAnyDynamicTransform(*clip)
                || !clip->speedRamp.isIdentity() || !clip->expressions.isEmpty()
                || clip->wiggle.enabled || clip->autoOrientEnabled || clip->autoOrientToCamera
                || !clip->keyframes.tracks().isEmpty() || !clip->keyframes.stringTracks().isEmpty()
                || !clip->effects.isEmpty() || !clip->stabilizerKeyframes.isEmpty()
                || clip->hasMask() || clip->hasPuppetPins() || clip->hasMeshWarp()
                || clip->hasLut() || !clip->colorCorrection.isDefault()
                || !clip->cameraRaw.isDefault() || clip->colorCurves.hasCurves()
                || clip->hslSecondary.isActive() || clip->hasTimeRemap() || clip->reversed;
        }
    }
    return c;
}

bool VideoPlayer::canPresentDirect(const DecodedLayer &layer, QSize target, int activeCount) const
{
    if (!m_codecCtx || !m_frameGeometryValid || m_activeEntry < 0
        || m_activeEntry >= m_sequence.size() || layer.sequenceIdx != m_activeEntry
        || !layer.isFresh || layer.rgb.cacheKey() != m_lastV1RawFrame.cacheKey())
        return false;
    const auto &entry = m_sequence.at(m_activeEntry);
    playback::PlaybackPerfPolicy::Direct d;
    d.canvas = playbackCanvasConditions(layer);
    d.source = QSize(m_v1Width, m_v1Height);
    d.decoded = layer.rgb.size();
    d.output = m_projectOutputSize;
    d.target = target;
    d.activeCount = activeCount;
    d.forward = entry.speed > 0
        && (m_activeEntry >= m_speedRamps.size() || m_speedRamps.at(m_activeEntry).isIdentity());
    d.primaryV1 = layer.sourceTrack == 0;
    d.opaqueRgb = layer.rgb.format() == QImage::Format_RGB888 && !layer.rgb.hasAlphaChannel();
    d.squarePixels = d.source.height() > 0
        && qFuzzyCompare(m_displayAspectRatio, double(d.source.width()) / d.source.height());
    d.identity = layer.opacity == 1 && layer.blendMode == BlendMode::Normal
        && layer.videoScale == 1 && layer.videoDx == 0 && layer.videoDy == 0
        && layer.rotation2DDegrees == 0 && layer.parentClipId.isEmpty();
    d.transition = entry.leadInType != TransitionType::None || entry.trailOutType != TransitionType::None;
    d.keyed = !entry.stabilizerKeyframes.isEmpty();
    d.effects = !layer.colorMeta.isDefault() || hasClipLocalCpuFxAt(m_timelinePositionUs);
    d.fitContain = layer.fitContain;
    d.fitCover = layer.fitCover;
    return playback::PlaybackPerfPolicy::canDirect(d);
}

bool VideoPlayer::prepareCpuCanvas(const QSize &size)
{
    constexpr auto format = QImage::Format_ARGB32_Premultiplied;
    const auto reusable = [&](const QImage &image) {
        return image.size() == size && image.format() == format && image.isDetached();
    };
    if (!reusable(m_canvasBase)) {
        // Keep the last displayed buffer for the next tick, when display
        // consumers may have released it even with caching disabled.
        m_canvasBase.swap(m_canvasSpare);
        if (!reusable(m_canvasBase))
            m_canvasBase = QImage(size, format);
    }
    return !m_canvasBase.isNull();
}

void VideoPlayer::cachePreviewComposite(const QImage &composed, bool v1StabBaked,
                                        QImage *recycledOut)
{
    if (!m_adaptivePreviewEnabled || composed.isNull())
        return;
    playback::CompositeFrameKey key;
    key.timelineRevision = m_timelineRevision;
    key.timeMs       = m_timelinePositionUs / 1000;
    key.width        = composed.width();
    key.height       = composed.height();
    key.qualityTier  = m_adaptiveQualityTier;
    key.useProxy     = (m_proxyDivisor > 1) || (playbackProxyDivisor() > 1);
    m_frameCache.put(key, composed, v1StabBaked, recycledOut);
}

void VideoPlayer::handlePlaybackTick()
{
    QPointer<VideoPlayer> alive(this);
    if (!asyncSeekBusy() && m_playing) seekTrace(SeekPoint::PlaybackTick);
    if (!alive || asyncSeekBusy()) return;
    if (!m_playing)
        return;

    if (m_v1Enabled && (m_v1Invalid || m_v1Exclusive || m_seekInProgress || m_playbackTickInProgress))
        return;
    if (m_displayEvent.stage == 2 && m_displayEvent.hardware && m_glPreview
        && m_glPreview->m_onVideoDraw && m_displayEvent.generation == m_asyncGen) {
        const auto generation = m_asyncGen;
        SeekRelay::drawPending(m_glPreview);
        if (!alive || generation != m_asyncGen || !m_playing || asyncSeekBusy()) return;
    }
    const auto redraw = qScopeGuard([this, alive] {
        if (alive && m_v1DeferredRedraw) {
            m_v1DeferredRedraw = false;
            refreshDisplayedFrame();
        }
    });
    const PlayerFlagRollback tickInProgress(this, m_playbackTickInProgress, true);
    if (m_stats) {
        m_perfTick = {};
        m_perfTick.active = true;
        m_perfTick.start = m_perfTick.mark = perfNowNs();
    }
    const auto finishStats = qScopeGuard([this, alive] { if (alive) finishPerfTick(); });
    const int previousSkips = m_skippedThisTick;
    const auto previousPresentation = m_lastPresentedMonoNs;
    const int previousEntry = m_monotonicEntry;
    const bool postSeek = m_postSeekResyncRequested;
    m_monotonicEntry = -1;
    m_skippedThisTick = 0;
    bool waiting = false;
    const auto finishSync = qScopeGuard([this, alive, &waiting] {
        if (!alive || waiting) return;
        m_v1Acquire = {};
        m_avSync.finishTick(m_skippedThisTick, m_lastPresentedMonoNs >= 0);
    });
    // A gap or failed decode must never reuse the preceding presentation.
    m_lastPresentedMonoNs = -1;

    m_lastFrameOdtApplied = false;

    // ADAPTIVE-1: 直前 tick の合成時間に基づき今 tick のプレビュー品質を確定する。
    // policy はヒステリシス付きなので毎 tick で振動しない。停止/シーク時は
    // updateAdaptiveQuality を呼ばず (この関数は再生 tick からのみ)、停止経路は
    // policy.reset() 相当 (m_lastTickRenderMs を 0 に戻すのは stop()/seek 側) に委ねる。
    updateAdaptiveQuality();
    // 今 tick の合成ウォール時間を実測するタイマー。displayFrame までを測る。
    QElapsedTimer adaptiveRenderTimer;
    adaptiveRenderTimer.start();
    auto recordAdaptiveRenderTime = [&]() {
        m_lastTickRenderMs = static_cast<double>(adaptiveRenderTimer.nsecsElapsed())
                             / 1000000.0;
    };

    QElapsedTimer tickTimer;
    const bool traceTick = tickTraceEnabled();
    const bool traceStall = stallTraceEnabled();
    qint64 sectionMark = 0;
    if (traceTick || traceStall)
        tickTimer.start();
    auto reportStallIfSlow = [&]() {
        if (!traceStall || !tickTimer.isValid()) return;
        const qint64 elapsedMs = tickTimer.nsecsElapsed() / 1000000LL;
        if (elapsedMs >= kStallThresholdTickMs) {
            qWarning().noquote()
                << QStringLiteral("[stall>=%1ms] tick %2ms tlUs=%3 activeEntry=%4")
                       .arg(kStallThresholdTickMs)
                       .arg(elapsedMs)
                       .arg(m_timelinePositionUs)
                       .arg(m_activeEntry);
        }
    };

    // Feed the slot manager's distance-from-playhead eviction heuristic.
    // Without this every slot looks equidistant from a stale playhead at
    // 0, so eviction degenerates to "drop the slot with the largest
    // clipStartSec" regardless of what's actually playing.
    m_slotManager.setPlayheadPosition(
        static_cast<double>(m_timelinePositionUs) / static_cast<double>(AV_TIME_BASE));

    // Sweep the eviction grace pool first so any decoder whose graceTtl
    // dropped to 0 last tick is freed before we touch the pool again. Safe
    // here because no decode loop has started this tick.
    tickEvictionGracePool();
    if (!alive) return;

    // Post-seek resync: clear firstFrameDecoded on every V2+ pool decoder
    // so harvestOverlayLayer drops into its long catch-up path on the very
    // next call, instead of trusting stale lastFrameRgb from before the
    // seek. Cheap — sets a bool, doesn't free anything.
    if (m_postSeekResyncRequested) {
        for (auto it = m_trackDecoders.begin(); it != m_trackDecoders.end(); ++it) {
            if (it.value())
                it.value()->firstFrameDecoded = false;
        }
        m_postSeekResyncRequested = false;
    }

    // Phase 1e Win #16 (Iteration 9) — boundary preroll. When the playhead
    // is within kPrerollUs of the active entry's timelineEnd, ask
    // acquireDecoderForClip to open + slot-allocate the NEXT same-track
    // entry's TrackDecoder. The reachedEntryEnd → advanceToEntry path then
    // finds a warm decoder via tryPromotePoolDecoderTo and skips the
    // 60-200 ms loadFile stall. De-duped by m_prerolledEntryIdx; reset
    // whenever the prerolled entry has rotated into the active slot.
    static const bool kPrerollDisabled =
        qEnvironmentVariableIntValue("VEDITOR_BOUNDARY_PREROLL_DISABLE") != 0;
    if (!kPrerollDisabled && sequenceActive()
        && m_activeEntry >= 0 && m_activeEntry < m_sequence.size()) {
        if (m_prerolledEntryIdx == m_activeEntry) {
            m_prerolledEntryIdx = -1;
        }
        constexpr int64_t kPrerollUs = 1'000'000LL; // 1.0 s
        const auto &active = m_sequence[m_activeEntry];
        const int64_t activeEndUs = static_cast<int64_t>(active.timelineEnd * AV_TIME_BASE);
        if (m_timelinePositionUs >= activeEndUs - kPrerollUs) {
            // Track-aware next-entry search so boundary preroll doesn't
            // accidentally warm up an unrelated V2/V3 layer that happens
            // to sort after the active entry in m_sequence's flat order.
            const double eps = 1e-3;
            int prerollIdx = -1;
            for (int i = 0; i < m_sequence.size(); ++i) {
                if (i == m_activeEntry) continue;
                const auto &e = m_sequence[i];
                if (e.sourceTrack != active.sourceTrack) continue;
                if (e.timelineStart >= active.timelineEnd - eps) {
                    if (prerollIdx < 0
                        || m_sequence[prerollIdx].timelineStart > e.timelineStart) {
                        prerollIdx = i;
                    }
                }
            }
            if (prerollIdx >= 0 && prerollIdx != m_prerolledEntryIdx) {
                const auto &nextE = m_sequence[prerollIdx];
                TrackDecoder *warm = acquireDecoderForClip(nextE);
                if (warm) {
                    qInfo() << "VideoPlayer: boundary preroll entry"
                            << prerollIdx << "file=" << nextE.filePath
                            << "tlPos=" << m_timelinePositionUs;
                    m_prerolledEntryIdx = prerollIdx;
                }
            }
        }
    }

    // Decide upfront whether the V1 frame for this tick will be composited
    // with V2+ overlays. When yes, presentDecodedFrame caches the V1 frame
    // into m_lastSourceFrame but skips displayFrame so the compositor step
    // below can blend the overlays before pushing the final image.
    const Timeline *previewTimeline = this->previewTimeline();
    const QVector<int> activeForComposite = findActiveEntriesAt(m_timelinePositionUs);
    // A gap seek has already shown black and selected the upcoming entry.
    // Hold that image until the cut, then present clipIn exactly once.
    if (m_v1Epoch && (timelineDrivenEntry() || m_playbackSpeed <= 0
        || (sequenceActive() && activeForComposite.isEmpty()))) preserveV1();
    if (!alive) return;
    if (m_playbackSpeed > 0 && activeForComposite.isEmpty() && sequenceActive()) {
        const int next = findActiveEntryAt(m_timelinePositionUs);
        if (next >= 0 && m_sequence[next].timelineStart > m_timelinePositionUs / 1e6) {
            const auto start = firstUsAtOrAfter(m_sequence[next].timelineStart);
            const auto step = m_deadline.timelineStepUs(m_playbackSpeed);
            if (m_timelinePositionUs + step < start) {
                m_timelinePositionUs += step;
                forceTimelineUiToCurrent();
            } else {
                if (!advanceToEntry(next, /*snapToEntryStart=*/true)) {
                    if (alive) pause();
                    return;
                }
            }
            if (!alive) return;
            scheduleNextFrame();
            return;
        }
    }
    const bool nestedSequenceActive =
        m_playbackSpeed >= 0.0
        && sequenceActive()
        && nestedSequencePreviewActive(previewTimeline, m_timelinePositionUs);
    const bool forceProjectOutputComposite =
        m_projectOutputSize.isValid() && !activeForComposite.isEmpty();
    const bool willComposite = m_playbackSpeed >= 0.0
                               && sequenceActive()
                               && !m_seekInProgress
                               && (hasOverlayActive(activeForComposite)
                                   || forceProjectOutputComposite
                                   || nestedSequenceActive);
    m_deferDisplayThisTick = willComposite;

    // When leaving the compositor path, restore the active entry's
    // OBS-style transform on the GL viewport. The compositor switches the
    // GL viewport to "composite-baked" mode (skipping its own scale apply)
    // so the canvas-final composite isn't transformed again — but a
    // non-composite tick ships the raw frame straight to GL, so the
    // viewport has to carry the entry's scale/dx/dy or the user's pan /
    // zoom snaps off the moment the overlay ends.
    if (m_lastTickWasComposite && !willComposite && m_glPreview
        && m_activeEntry >= 0 && m_activeEntry < m_sequence.size()) {
        const auto &v1e = m_sequence[m_activeEntry];
        // V3 sprint fix — push the EDIT TARGET's transform when one is set so
        // the preview drag handle reflects (and edits) the user-selected layer.
        // Falls back to m_activeEntry (V1) when no explicit edit target is held.
        const int displayIdx = (m_editTargetEntry >= 0
                                && m_editTargetEntry < m_sequence.size())
                               ? m_editTargetEntry
                               : m_activeEntry;
        const auto &targetE = m_sequence[displayIdx];
        m_glPreview->setVideoSourceTransform(targetE.videoScale, targetE.videoDx, targetE.videoDy);
        setCompositeBakedModeForDisplay(false);
        (void)v1e; // retained for adjacent compose path; intentionally unused here
    }
    m_lastTickWasComposite = willComposite;

    // Phase 1e Win #6 — parallel V1 + V2 decode.
    // Hoist V2+ overlay catch-up onto a worker thread so it overlaps with
    // V1's main-thread decodeNextFrame call below. acquireDecoderForClip
    // touches main-only state (m_trackDecoders, m_slotManager) so it must
    // run here, not inside the worker. The decode itself only mutates the
    // per-decoder TrackDecoder, which the threading contract on
    // runOverlayDecodeForDecoder already permits.
    static const bool prefetchV2Enabled =
        qEnvironmentVariableIntValue("VEDITOR_PREFETCH_V2_DISABLE") == 0;
    // MAJOR-1 mutual-exclusion gate: read VEDITOR_THREADED_POOL_DISABLE here too so
    // we can suppress this prefetch when the compositor branch's threadedPool
    // path will fan out the same V2 jobs via blockingMap. Without the gate,
    // 2+ overlays would be decoded twice per tick (worker prefetch + Pass 2
    // blockingMap), consuming an extra frame from each pool decoder.
    // V3 sprint — opt-out default-ON: V2+V3 等 2+ overlay の blockingMap
    // N-way fan-out を default で発火させる。VEDITOR_THREADED_POOL_DISABLE=1
    // で legacy serial path (非並列) に戻れる。
    // BREAKING: legacy `VEDITOR_THREADED_POOL=0` (旧 default-OFF と同等を
    // 望んでいた user) は今後無視される。代わりに VEDITOR_THREADED_POOL_DISABLE=1
    // を設定する必要あり。
    static const bool s_prefetchGateThreadedPoolEnabled =
        qEnvironmentVariableIntValue("VEDITOR_THREADED_POOL_DISABLE") == 0;
    struct V2PrefetchJob {
        TrackDecoder *d = nullptr;
        qint64 expectedFileLocalUs = 0;
        qint64 clipInUs = 0;
        qint64 clipOutUs = 0;
        bool reversed = false;
    };
    QVector<V2PrefetchJob> v2PrefetchJobs;
    QFuture<void> v2PrefetchFuture;
    if (prefetchV2Enabled && willComposite && !nestedSequenceActive
        && m_playbackSpeed >= 0.0) {
        // Still at the pre-decode position with the same sequence.
        for (int idx : activeForComposite) {
            if (idx < 0 || idx >= m_sequence.size())
                continue;
            if (idx == m_activeEntry)
                continue;  // V1 main path handles itself.
            const auto &e = m_sequence[idx];
            if (isAdjustmentEntry(previewTimeline, e))
                continue;
            if (e.sourceTrack <= 0)
                continue;  // Only V2+ overlays go through pool path.
            TrackDecoder *d = acquireDecoderForClip(e);
            if (!d)
                continue;
            V2PrefetchJob job;
            job.d = d;
            job.expectedFileLocalUs = decodableSourcePositionUs(
                previewTimeline, e, m_timelinePositionUs,
                entryLocalPositionUs(idx, m_timelinePositionUs),
                d->frameDurationUs, &m_reverseStates);
            job.clipInUs  = static_cast<int64_t>(e.clipIn  * AV_TIME_BASE);
            job.clipOutUs = static_cast<int64_t>(e.clipOut * AV_TIME_BASE);
            job.reversed = playbackEntryIsReversed(
                previewTimeline, e, &m_reverseStates);
            v2PrefetchJobs.append(job);
        }
        // MAJOR-1: when 2+ V2 overlays are active AND threadedPool gate is on
        // (default), the compositor branch's threadedPool path (Pass 2 blockingMap)
        // will N-way fan-out the same decoders. Skip prefetch in that case to
        // avoid double-decoding. Win #6 prefetch is the "1 V2 overlay"
        // complement to that legacy parallel fan-out.
        const bool threadedPoolWillFire =
            s_prefetchGateThreadedPoolEnabled && v2PrefetchJobs.size() >= 2;
        if (!v2PrefetchJobs.isEmpty() && !threadedPoolWillFire) {
            // MAJOR-4: a single QtConcurrent worker iterates the jobs serially.
            // This is intentional — for 1 overlay it overlaps neatly with the
            // V1 main-thread decodeNextFrame below. The N-way fan-out for 2+
            // overlays is the threadedPool branch's blockingMap; the gate
            // above ensures these two paths never both fire on the same tick.
            v2PrefetchFuture = QtConcurrent::run([this, jobs = v2PrefetchJobs]() mutable {
                for (V2PrefetchJob &j : jobs) {
                    runOverlayDecodeForDecoder(j.d, j.expectedFileLocalUs,
                                               j.clipInUs, j.clipOutUs,
                                               j.reversed);
                }
            });
        }
    }

    const auto waitForV2Prefetch = [&](const char *site) {
        if (!v2PrefetchFuture.isStarted())
            return;
        QElapsedTimer waitTimer;
        if (stallTraceEnabled())
            waitTimer.start();
        const auto previousStage = m_perfTick.stage;
        changePerfStage(PerfStage::Decode);
        v2PrefetchFuture.waitForFinished();
        changePerfStage(previousStage);
        if (stallTraceEnabled() && waitTimer.isValid()) {
            const qint64 elapsedMs = waitTimer.elapsed();
            if (elapsedMs >= kStallThresholdWaitMs) {
                qWarning().noquote()
                    << QStringLiteral("[stall>=%1ms] v2PrefetchFuture.waitForFinished %2ms site=%3")
                           .arg(kStallThresholdWaitMs)
                           .arg(elapsedMs)
                           .arg(QString::fromLatin1(site));
            }
        }
    };

    bool advanced = false;
    bool forwardDecode = false;
    bool decoderEof = false;
    if (m_playbackSpeed >= 0.0) {
        const bool activeReversed = sequenceActive()
            && m_activeEntry >= 0 && m_activeEntry < m_sequence.size()
            && playbackEntryIsReversed(previewTimeline,
                                       m_sequence[m_activeEntry],
                                       &m_reverseStates);
        const bool reverseTimelineDriven = activeReversed
            || timelineHasActiveReversedSequenceReference(
                previewTimeline, m_timelinePositionUs);
        playback::CatchupPath path;
        path.timelineDriven = timelineDrivenEntry();
        path.composite = willComposite;
        path.nested = nestedSequenceActive;
        if (path.timelineDriven) {
            // FFmpeg's normal decoder loop streams forward. A reversed clip
            // instead advances only the timeline clock and precisely seeks to
            // the shared decreasing source-time mapping for each display tick.
            // This keeps preview semantics identical to renderFrameAt.
            if (traceTick)
                sectionMark = tickTimer.nsecsElapsed();
            const int64_t deltaUs = m_deadline.timelineStepUs(m_playbackSpeed);
            const int64_t entryEndUs = qRound64(
                m_sequence[m_activeEntry].timelineEnd * AV_TIME_BASE);
            const int64_t targetTimelineUs = qMin(
                entryEndUs, m_timelinePositionUs + deltaUs);
            const int64_t previousTimelineUs = m_timelinePositionUs;
            m_timelinePositionUs = targetTimelineUs;
            if (reverseTimelineDriven) {
                const int64_t targetSourceUs = decodableSourcePositionUs(
                    previewTimeline, m_sequence[m_activeEntry], targetTimelineUs,
                    entryLocalPositionUs(m_activeEntry, targetTimelineUs),
                    m_frameDurationUs, &m_reverseStates);
                // seekInternal publishes positionChanged before returning.
                advanced = seekInternal(targetSourceUs, true, true);
                if (!alive) return;
                if (m_v1Invalid) m_timelinePositionUs = previousTimelineUs;
            } else {
                // Shape clips have no decoder. Advance the timeline clock and
                // let the compositor below obtain the frame from renderFrameAt.
                advanced = targetTimelineUs > previousTimelineUs;
            }
            if (!m_v1Invalid) forceTimelineUiToCurrent();
            if (!alive) return;
            if (traceTick)
                m_tickTraceDecodeNs += tickTimer.nsecsElapsed() - sectionMark;
        } else {
            if (traceTick)
                sectionMark = tickTimer.nsecsElapsed();
            changePerfStage(PerfStage::Decode);
            const bool interop = interopEligible(sequenceActive() ? m_timelinePositionUs : m_currentPositionUs);
            if (nestedSequenceActive || interop) {
                if (m_v1Epoch) preserveV1();
            } else {
                admitV1();
            }
            if (!alive) return;
            m_v1Read = playback::V1PollKind::Inactive;
            const int64_t syncedUs = m_v1Acquire.synced ? m_v1Acquire.syncTarget
                : syncDecoderToPlayheadIfBehind(true, true);
            if (!alive) return;
            QElapsedTimer decodeTimer;
            if (traceStall)
                decodeTimer.start();
            const PlayerFlagRollback inlineMode(this, m_inlineInterop,
                interop && !m_v1Prefix.size() && !m_lookahead && !m_boundaryFrame.frame);
            const auto previousPts = m_lastDecodedFramePtsUs;
            const auto previousTimeline = m_timelinePositionUs;
            const int entry = m_activeEntry;
            const bool singleV1 = m_avSync.mode() == playback::AvSyncMode::Full && m_mixer
                && sequenceActive() && entry >= 0 && entry < m_sequence.size()
                && m_sequence[entry].sourceTrack == 0 && previousPts >= 0
                && activeForComposite.size() == 1 && activeForComposite.front() == entry;
            path.resyncing = syncedUs >= 0 || m_decoderSyncing || m_unreachedSyncUs >= 0
                || postSeek || m_seekInProgress || m_pendingSeekMs >= 0;
            path.monotonicPresentation = previousEntry == entry;
            if (m_v1Invalid || m_v1Read == playback::V1PollKind::WouldBlock
                || m_v1Read == playback::V1PollKind::Error || m_v1Read == playback::V1PollKind::EndOfStream)
                decoderEof = m_v1Eof;
            else if (singleV1 && path.allowsSkip() && previousPts == m_currentPositionUs
                && fileLocalToTimelineUs(entry, previousPts) == previousTimeline)
                advanced = decodeCatchupFrame(&decoderEof);
            else
                advanced = decodeNextFrame(true, &decoderEof, nullptr, true);
            if (!alive) return;
            if (m_v1Read == playback::V1PollKind::WouldBlock || m_v1Invalid) {
                waitForV2Prefetch("V1-acquisition");
                m_deferDisplayThisTick = false;
                changePerfStage(PerfStage::Other);
                if (m_v1Invalid) return;
                waiting = true;
                m_monotonicEntry = previousEntry;
                m_lastPresentedMonoNs = previousPresentation;
                m_postSeekResyncRequested = postSeek;
                m_skippedThisTick = previousSkips;
                observeV1(v1Event(V1TestPoint::WouldBlock));
                armV1Retry();
                return;
            }
            forwardDecode = advanced && m_activeEntry == entry;
            if (singleV1 && !path.resyncing && !willComposite && !nestedSequenceActive
                && advanced && m_activeEntry == entry && m_lastPresentedMonoNs >= 0
                && m_lastDecodedFramePtsUs > previousPts && m_timelinePositionUs > previousTimeline
                && m_lastPresentedTimelineUs == m_timelinePositionUs)
                m_monotonicEntry = entry;
            if (!advanced && syncedUs >= 0 && m_v1Read != playback::V1PollKind::Error)
                rememberUnreachedDecoderSync(syncedUs);
            if (traceTick)
                m_tickTraceDecodeNs += tickTimer.nsecsElapsed() - sectionMark;
            if (traceStall && decodeTimer.isValid()) {
                const qint64 elapsedMs = decodeTimer.elapsed();
                if (elapsedMs >= kStallThresholdWaitMs) {
                    qWarning().noquote()
                        << QStringLiteral("[stall>=%1ms] decodeNextFrame(V1) %2ms tlUs=%3 entry=%4")
                               .arg(kStallThresholdWaitMs)
                               .arg(elapsedMs)
                               .arg(m_timelinePositionUs)
                               .arg(m_activeEntry);
                }
            }
        }
    } else {
        const int64_t stepUs = qMax<int64_t>(1, m_frameDurationUs);
        const int64_t targetUs = qMax<int64_t>(0, m_currentPositionUs - stepUs);
        if (traceTick)
            sectionMark = tickTimer.nsecsElapsed();
        advanced = seekInternal(targetUs, true, true);
        if (!alive) return;
        if (traceTick)
            m_tickTraceDecodeNs += tickTimer.nsecsElapsed() - sectionMark;
    }
    changePerfStage(PerfStage::Other);
    // Always clear the flag so any subsequent displayFrame call (boundary
    // jump, seekInternal in reverse, etc.) is unguarded.
    m_deferDisplayThisTick = false;

    if (m_v1Invalid) {
        waitForV2Prefetch("failed-seek");
        return;
    }

    // Compositor step: paint V2+ overlays on top of the cached V1 frame and
    // push to the GLPreview. Only runs forward, in sequence mode, when not
    // in a preview seek. V1-only timelines short-circuit via hasOverlayActive
    // (overlays.isEmpty -> displayFrame is bypassed entirely on the legacy
    // path because m_deferDisplayThisTick was false above).
    bool servedByNestedSequenceSsot = false;
    // Wave 45 (US-2404 tick-1 crossing baked mode): re-evaluate whether the
    // post-decode playhead is still inside an SSOT interval. When tick 1
    // crosses out of an SSOT interval, fall through to the non-SSOT path
    // immediately so compositeBakedMode clears on tick 1 instead of tick 2.
    const bool nestedSequenceActiveNow = nestedSequenceActive
        && nestedSequencePreviewActive(previewTimeline, m_timelinePositionUs);
    if (advanced && willComposite && nestedSequenceActiveNow && previewTimeline) {
        waitForV2Prefetch("nested-sequence-ssot");
        changePerfStage(PerfStage::Compose);
        QSize renderSize = m_projectOutputSize.isValid()
            ? m_projectOutputSize
            : QSize(m_canvasWidth, m_canvasHeight);
        if (renderSize.isEmpty() && !m_lastV1RawFrame.isNull())
            renderSize = m_lastV1RawFrame.size();
        if (!renderSize.isEmpty()) {
            const auto [ssotFrame, ssotPath] =
                renderPreviewFrameCached(previewTimeline,
                                         m_timelinePositionUs,
                                         renderSize);
            if (!ssotFrame.isNull()) {
                if (m_perfTick.active) {
                    m_perfTick.path = ssotPath;
                    m_perfTick.canvasDivisor = 1;
                }
                if (m_glPreview)
                    setCompositeBakedModeForDisplay(true);
                // US-2203: renderFrameAt has stabilized V1.
                cachePreviewComposite(ssotFrame, true);
                m_lastFrameTransitionsApplied = true;
                displayFrame(ssotFrame, true, m_timelinePositionUs, true);
                if (!alive) return;
                servedByNestedSequenceSsot = true;
            }
        }
    }
    if (!servedByNestedSequenceSsot && advanced && nestedSequenceActive
        && !nestedSequenceActiveNow
        && !hasOverlayActive(findActiveEntriesAt(m_timelinePositionUs))
        && !m_lastV1RawFrame.isNull()) {
        // Exited SSOT into a plain V1-only frame on tick 1: release baked mode
        // and present the deferred raw V1 frame immediately.
        if (m_glPreview) {
            setCompositeBakedModeForDisplay(false);
            if (m_activeEntry >= 0 && m_activeEntry < m_sequence.size()) {
                const auto &e = m_sequence[m_activeEntry];
                m_glPreview->setVideoSourceTransform(e.videoScale, e.videoDx, e.videoDy);
            }
        }
        changePerfStage(PerfStage::Compose);
        displayFrame(m_lastV1RawFrame, false, m_timelinePositionUs, false);
        if (!alive) return;
        servedByNestedSequenceSsot = true;
    }
    if (!servedByNestedSequenceSsot
        && advanced && willComposite && !m_lastV1RawFrame.isNull()) {
        // Phase 1e Win #6: wait for V2 prefetch to finish before the
        // compositor branch reads pool-decoder state.
        waitForV2Prefetch("compositor-entry");
        changePerfStage(PerfStage::Compose);
        // ADAPTIVE-1: 合成キャッシュ参照。同一 (timelineRevision, playhead, size,
        // tier, useProxy) の最終合成が既にあれば再合成 (overlay decode + compose) を
        // スキップし、キャッシュ画像を 1 回だけ displayFrame する。prefetch-wait は
        // 上で既に通過済みなのでワーカー寿命は tick 内に収まる。再生中は playhead が
        // 毎 tick 進むため通常 miss (= decode/compose を従来どおり実行); ポーズ中の
        // 再 tick や同一位置反復でのみ hit する純最適化。displayFrame 発火回数は不変
        // (この tick も最大 1 frame)。テキストオーバーレイ時は合成解像度が等倍なので
        // size キーもそれに合わせる。
        // Resolve the existing multi-track raster once for both lookup and composition.
        // Text placement is in project pixels. Other layers retain the adaptive GPU/CPU tier.
        using Policy = playback::PlaybackPerfPolicy;
        const Policy::Canvas conditions{true, !m_textOverlays.isEmpty()};
        const QSize output = m_projectOutputSize.isValid()
            ? m_projectOutputSize : QSize(m_canvasWidth, m_canvasHeight);
        const auto [canvasSize, canvasProxy] = Policy::canvas(
            output, conditions, canvasProxyDivisor(), m_adaptiveCanvasDivisor);
        bool servedFromCache = false;
        if (m_adaptivePreviewEnabled) {
            playback::CompositeFrameKey hitKey;
            hitKey.timelineRevision = m_timelineRevision;
            hitKey.timeMs       = m_timelinePositionUs / 1000;
            hitKey.width        = canvasSize.width();
            hitKey.height       = canvasSize.height();
            hitKey.qualityTier  = m_adaptiveQualityTier;
            hitKey.useProxy     = (m_proxyDivisor > 1) || (playbackProxyDivisor() > 1);
            QImage cached;
            bool cachedV1StabBaked = false;
            if (m_frameCache.tryGet(hitKey, cached, &cachedV1StabBaked)
                && !cached.isNull()
                && cached.size() == QSize(hitKey.width, hitKey.height)) {
                if (m_glPreview)
                    setCompositeBakedModeForDisplay(true);
                // Cache hits can re-serve ODT-baked frames; without a cached baked flag, paused same-playhead hits can double-apply ACES.
                if (m_perfTick.active) {
                    m_perfTick.path = PerfPath::Cache;
                    m_perfTick.canvasDivisor = canvasProxy;
                }
                displayFrame(cached, false, m_timelinePositionUs, cachedV1StabBaked);
                if (!alive) return;
                servedFromCache = true;
            }
        }
      if (!servedFromCache) {
        const QVector<int> activeIdxs = findActiveEntriesAt(m_timelinePositionUs);
        // GL viewport's setVideoSourceTransform is normally driven by the
        // active entry's videoScale/Dx/Dy in advanceToEntry. When we hand
        // GL a composed canvas-final image we have to (a) bake the
        // entry's transform into the canvas via a base layer, and (b)
        // reset GL viewport to identity so it doesn't apply the same
        // transform a second time on top of the already-baked composite.
        // Build the layer list. The legacy decoder owns whichever entry is
        // currently m_activeEntry (sorted V1-first, so usually V1 — but in
        // a V1-gap V2-active section it can be V2). All other active
        // entries come from the pool via harvestOverlayLayer.
        if (traceTick)
            sectionMark = tickTimer.nsecsElapsed();
        QVector<DecodedLayer> layers;
        layers.reserve(activeIdxs.size());
        QVector<ActivePreviewAdjustmentClip> activeAdjustments;
        activeAdjustments.reserve(activeIdxs.size());
        bool overlayPresent = false;

        // VEDITOR_THREADED_POOL_DISABLE (Phase 1e Sprint US-3, default-on per
        // V3 sprint flip): when 2+ non-V1 overlays are active this tick, fan
        // out their decode steps onto QtConcurrent worker threads so they run
        // in parallel instead of serializing on the main thread. Single-
        // overlay ticks short-circuit to Win #6's prefetch path or the legacy
        // serial path when prefetch is disabled.
        // V3 sprint — opt-out default-ON. See gate at top of handlePlaybackTick
        // for envvar rationale. Both statics read the same VEDITOR_THREADED_POOL_DISABLE
        // so the prefetch path and the compositor path agree on whether
        // threadedPool will fire.
        static const bool threadedPool =
            qEnvironmentVariableIntValue("VEDITOR_THREADED_POOL_DISABLE") == 0;
        int nonV1Count = 0;
        if (threadedPool) {
            for (int idx : activeIdxs) {
                if (idx >= 0 && idx < m_sequence.size() && idx != m_activeEntry
                    && !isAdjustmentEntry(previewTimeline, m_sequence.at(idx)))
                    ++nonV1Count;
            }
        }

        // Phase 1e occlusion culling: V1 is drawn last (on top) under the
        // descending V_max -> V1 sort (V1-wins stacking), so when V1 is fully
        // opaque AND fills the canvas (scale=1, dx=dy=0) every V2+ overlay
        // underneath it is invisible.
        // Skip the V2+ decode loop entirely in that case — it dominates the
        // multi-track stutter cost (decodeMs ~1685ms / 30 ticks).
        // Default ON because the cull is logically conservative: the math
        // matches what compose+blend would have produced (V2 invisible
        // pixels). VEDITOR_OCCLUSION_CULL=0 opts back into the legacy
        // always-decode path for diff-testing.
        static const bool occlusionCull = []() {
            const QByteArray v = qgetenv("VEDITOR_OCCLUSION_CULL");
            return v.isEmpty() ? true : (v != "0");
        }();
        bool v1FullyCoversCanvas = false;
        if (occlusionCull && m_activeEntry >= 0
            && m_activeEntry < m_sequence.size()) {
            const auto &v1e = m_sequence[m_activeEntry];
            v1FullyCoversCanvas = qFuzzyCompare(v1e.opacity, 1.0)
                && qFuzzyCompare(v1e.videoScale, 1.0)
                && qFuzzyIsNull(v1e.videoDx)
                && qFuzzyIsNull(v1e.videoDy)
                && v1e.sourceTrack == 0;
        }
        // One-shot diagnostic so user (and log readers) can confirm
        // whether the cull engaged for this project, and if not, why.
        // Reset on each project load via setSequence so multi-project
        // sessions emit one [cull] line per project.
        if (occlusionCull && !m_loggedCullState && m_activeEntry >= 0
            && m_activeEntry < m_sequence.size()) {
            const auto &v1e = m_sequence[m_activeEntry];
            qInfo() << "[cull] occlusion cull check: v1FullyCovers="
                    << v1FullyCoversCanvas
                    << "v1Track=" << v1e.sourceTrack
                    << "v1Opacity=" << v1e.opacity
                    << "v1Scale=" << v1e.videoScale
                    << "v1Dx=" << v1e.videoDx
                    << "v1Dy=" << v1e.videoDy
                    << "activeIdxs=" << activeIdxs.size();
            m_loggedCullState = true;
        }

        if (threadedPool && nonV1Count >= 2) {
            struct OverlayJob {
                TrackDecoder *d = nullptr;
                int seqIdx = -1;
                qint64 expectedFileLocalUs = 0;
                qint64 clipInUs = 0;
                qint64 clipOutUs = 0;
                bool reversed = false;
                bool decodedOk = false;
            };
            QVector<OverlayJob> overlayJobs;
            overlayJobs.reserve(nonV1Count);
            // Defense-in-depth: assert TrackDecoder uniqueness across this
            // tick's parallel jobs. acquireDecoderForClip is keyed on
            // (filePath, clipIn, sourceTrack, sourceClipIndex) and active
            // sequence indices are distinct, so this set should never see
            // a duplicate today — but if a future change to the slot pool
            // ever returned the same decoder for two acquire calls, the
            // worker fan-out would race on d->swsCtx. Skipping a duplicate
            // here turns that future bug into a deterministic missed
            // overlay instead of a heisenbug.
            QSet<TrackDecoder*> seenDecoders;
            // Pass 1 (main thread): acquire decoders, build V1 layer.
            for (int idx : activeIdxs) {
                if (idx < 0 || idx >= m_sequence.size())
                    continue;
                // v1FullyCoversCanvas occlusion-cull removed: export always
                // composites V2+ over V1 regardless of V1 opacity/scale, so
                // skipping overlay decode here created a preview≠export
                // divergence on opaque V1 + PiP/title overlay scenes.
                // (nonV1Count==0 means only V1 is active; idx!=m_activeEntry
                // is then always false so the old skip never fired then
                // anyway — no perf regression from removing it here.)
                const auto &e = m_sequence[idx];
                if (appendPreviewAdjustmentClip(
                        previewTimeline, e, m_timelinePositionUs, &activeAdjustments)) {
                    if (e.sourceTrack > 0)
                        overlayPresent = true;
                    continue;
                }
                if (isNullObjectEntry(e)) {
                    DecodedLayer layer;
                    layer.colorMeta = e.colorMeta;
                    applyLayerMotionOpacity(previewTimeline,
                                            e, m_timelinePositionUs, e.opacity, &layer);
                    populateLayerMetadata(previewTimeline,
                                          e, idx, &layer);
                    layers.append(layer);
                    if (e.sourceTrack > 0)
                        overlayPresent = true;
                    continue;
                }
                if (idx == m_activeEntry) {
                    if (m_lastV1RawFrame.isNull())
                        continue;
                    DecodedLayer layer;
                    const QSize sourceSize =
                        (m_codecCtx && m_v1Width > 0 && m_v1Height > 0)
                            ? QSize(m_v1Width, m_v1Height)
                            : m_lastV1RawFrame.size();
                    const double sourceSec =
                        static_cast<double>(
                            entryLocalPositionUs(idx, m_timelinePositionUs))
                        / AV_TIME_BASE;
                    layer.rgb = preparePreviewClipFrame(
                        m_lastV1RawFrame, e, idx, sourceSec, sourceSize,
                        m_timelinePositionUs);
                    layer.isFresh = true;
                    layer.colorMeta = e.colorMeta;
                    applyLayerMotionOpacity(previewTimeline,
                                            e, m_timelinePositionUs, e.opacity, &layer);
                    populateLayerMetadata(previewTimeline,
                                          e, idx, &layer);
                    layers.append(layer);
                    if (e.sourceTrack > 0)
                        overlayPresent = true;
                    continue;
                }
                TrackDecoder *d = acquireDecoderForClip(e);
                if (!d)
                    continue;
                if (seenDecoders.contains(d))
                    continue; // duplicate decoder across overlays — skip to keep workers race-free
                seenDecoders.insert(d);
                OverlayJob job;
                job.d = d;
                job.seqIdx = idx;
                job.expectedFileLocalUs = decodableSourcePositionUs(
                    previewTimeline, e, m_timelinePositionUs,
                    entryLocalPositionUs(idx, m_timelinePositionUs),
                    d->frameDurationUs, &m_reverseStates);
                job.clipInUs = static_cast<int64_t>(e.clipIn * AV_TIME_BASE);
                job.clipOutUs = static_cast<int64_t>(e.clipOut * AV_TIME_BASE);
                job.reversed = playbackEntryIsReversed(
                    previewTimeline, e, &m_reverseStates);
                overlayJobs.append(job);
            }
            // Pass 2 (workers): parallel decode. Each job touches only its
            // own TrackDecoder so there is no shared mutable state across
            // workers — see runOverlayDecodeForDecoder contract.
            if (!overlayJobs.isEmpty()) {
                QElapsedTimer mapTimer;
                if (stallTraceEnabled())
                    mapTimer.start();
                changePerfStage(PerfStage::Decode);
                QtConcurrent::blockingMap(overlayJobs, [this](OverlayJob &job) {
                    job.decodedOk = runOverlayDecodeForDecoder(
                        job.d, job.expectedFileLocalUs,
                        job.clipInUs, job.clipOutUs, job.reversed);
                });
                changePerfStage(PerfStage::Compose);
                if (stallTraceEnabled() && mapTimer.isValid()) {
                    const qint64 elapsedMs = mapTimer.elapsed();
                    if (elapsedMs >= kStallThresholdWaitMs) {
                        qWarning().noquote()
                            << QStringLiteral("[stall>=%1ms] blockingMap %2ms jobs=%3")
                                   .arg(kStallThresholdWaitMs)
                                   .arg(elapsedMs)
                                   .arg(overlayJobs.size());
                    }
                }
            }
            // Pass 3 (main thread): finalize layers + grace-pool fallback.
            for (const OverlayJob &job : overlayJobs) {
                if (job.seqIdx < 0 || job.seqIdx >= m_sequence.size())
                    continue;
                const auto &e = m_sequence[job.seqIdx];
                DecodedLayer layer;
                if (!finalizeOverlayFromDecoder(e, job.seqIdx, job.d,
                                                 job.decodedOk, &layer))
                    continue;
                layers.append(layer);
                if (e.sourceTrack > 0)
                    overlayPresent = true;
            }
        } else {
            for (int idx : activeIdxs) {
                if (idx < 0 || idx >= m_sequence.size())
                    continue;
                // v1FullyCoversCanvas occlusion-cull removed (same reasoning
                // as parallel path above): export always composites V2+, so
                // this skip was a preview≠export divergence on opaque V1 +
                // overlay scenes.
                const auto &e = m_sequence[idx];
                if (appendPreviewAdjustmentClip(
                        previewTimeline, e, m_timelinePositionUs, &activeAdjustments)) {
                    if (e.sourceTrack > 0)
                        overlayPresent = true;
                    continue;
                }
                DecodedLayer layer;
                if (isNullObjectEntry(e)) {
                    layer.isFresh = true;
                } else if (idx == m_activeEntry) {
                    if (m_lastV1RawFrame.isNull())
                        continue;
                    const QSize sourceSize =
                        (m_codecCtx && m_v1Width > 0 && m_v1Height > 0)
                            ? QSize(m_v1Width, m_v1Height)
                            : m_lastV1RawFrame.size();
                    const double sourceSec =
                        static_cast<double>(
                            entryLocalPositionUs(idx, m_timelinePositionUs))
                        / AV_TIME_BASE;
                    layer.rgb = preparePreviewClipFrame(
                        m_lastV1RawFrame, e, idx, sourceSec, sourceSize,
                        m_timelinePositionUs);
                    layer.isFresh = true;
                } else {
                    if (!harvestOverlayLayer(e, idx, &layer))
                        continue;
                }
                layer.colorMeta = e.colorMeta;
                applyLayerMotionOpacity(previewTimeline,
                                        e, m_timelinePositionUs, e.opacity, &layer);
                populateLayerMetadata(previewTimeline,
                                      e, idx, &layer);
                layers.append(layer);
                if (e.sourceTrack > 0)
                    overlayPresent = true;
            }
        }
        // Export-matching paint order (V1-wins stacking, PlaybackTypes.h:34):
        // V1 (sourceTrack 0) paints LAST so it ends up ON TOP; higher tracks
        // (V2, V3, …) paint UNDERNEATH it — DESCENDING by sourceTrack so the
        // highest track is drawn first (backmost) and V1 last (frontmost).
        // This mirrors renderFrameAt (TimelineFrameRenderer.cpp matte-free
        // branch paints overlays first then V1 base last), so an opaque V1
        // occludes V2 in preview exactly as in export.
        // stable_sort: deterministic tie-break for same-sourceTrack clips
        // (preserves input order for equal keys); behaviour-identical to sort
        // for the common distinct-track case.
        // clipstack::layerPaintOrderLess is a named free function (declared
        // in VideoPlayer.h, namespace clipstack) so the S3-STACK predicate
        // sub-assertion in main.cpp exercises the SAME comparator — a
        // re-inversion breaks the selftest.
        std::stable_sort(layers.begin(), layers.end(), clipstack::layerPaintOrderLess);
        if (veditor::parentingEnabledFromEnv())
            resolveDecodedLayerParentSources(layers, previewTimeline,
                                             m_timelinePositionUs);
        if (m_parentAdmissionObservation)
            recordParentAdmissionForTest("multi-track", layers, canvasSize);

        // Check the post-decode active set, including entries that failed to harvest.
        const bool direct = forwardDecode && layers.size() == 1 && activeIdxs.size() == 1
            && activeIdxs.front() == m_activeEntry && activeAdjustments.isEmpty()
            && !nestedSequenceActiveNow && canPresentDirect(layers.front(), canvasSize, activeIdxs.size());
        // The raw RGB is pixel-equivalent to a baked canvas only in this case.
        // Preserve the edit transform, and keep raw images out of the composite LRU.
        const bool v1StabBaked = !direct && warpV1ForCpuComposite(layers);
        if (!direct) {
            for (DecodedLayer &L : layers) {
                double insetFw = 1.0, insetFh = 1.0;
                if (L.fitContain && !L.fitCover)
                    snsfit::containContentInset(L.rgb.size(), m_projectOutputSize, insetFw, insetFh);
                if (m_glPreview)
                    m_glPreview->setVideoContentInset(insetFw, insetFh);
                L.rgb = snsfit::maybeFit(L.rgb, L.fitContain, L.fitCover, m_projectOutputSize);
            }
        }
        const bool layerStylePresent =
            std::any_of(layers.cbegin(), layers.cend(),
                        [](const DecodedLayer &L) {
                            return !L.layerStyle.isIdentity();
                        });
        const bool needsComposite = overlayPresent || m_projectOutputSize.isValid()
                                    || layerStylePresent;
        QImage composed;
        bool usedCpuCanvas = false;
        if (direct) {
            composed = layers.front().rgb;
            if (m_glPreview)
                m_glPreview->setVideoContentInset(1, 1);
            if (m_perfTick.active) {
                m_perfTick.path = PerfPath::Direct;
                m_perfTick.canvasDivisor = canvasProxy;
            }
            if (traceTick)
                m_tickTraceDecodeNs += tickTimer.nsecsElapsed() - sectionMark;
        } else if (needsComposite) {
            if (traceTick) {
                m_tickTraceDecodeNs += tickTimer.nsecsElapsed() - sectionMark;
                sectionMark = tickTimer.nsecsElapsed();
            }
            // Try GPU at the same adaptive resolution before touching CPU buffers.
            const bool adjustmentClipPresent = !activeAdjustments.isEmpty();
            const bool trackMattePresent = hasDecodedTrackMatte(layers);
            const bool canTryGpuComposite =
                (!adjustmentClipPresent || trackMattePresent)
                && !hasDecodedSpecialBlend(layers);
            if (canTryGpuComposite)
                composed = tryGpuComposeLayers(layers, canvasSize);
            if (m_perfTick.active) {
                m_perfTick.path = composed.isNull() ? PerfPath::CPU : PerfPath::GPU;
                m_perfTick.canvasDivisor = canvasProxy;
            }
            if (!composed.isNull()) {
                if (adjustmentClipPresent && trackMattePresent)
                    composed = applyPreviewAdjustmentClipsAfterMatte(composed, activeAdjustments);
            } else if (prepareCpuCanvas(canvasSize)) {
                static const bool inplaceComposeEnabled =
                    qEnvironmentVariableIntValue("VEDITOR_INPLACE_COMPOSE_DISABLE") == 0;
                if (adjustmentClipPresent) {
                    // The adjustment compositor clears to transparent itself.
                    composePreviewFrameWithAdjustmentClips(
                        m_canvasBase, layers, activeAdjustments);
                } else {
                    m_canvasBase.fill(Qt::black);
                    if (inplaceComposeEnabled)
                        composeMultiTrackFrameInto(m_canvasBase, layers);
                    else
                        composed = composeMultiTrackFrame(m_canvasBase, layers);
                }
                usedCpuCanvas = adjustmentClipPresent || inplaceComposeEnabled;
            }
            if (traceTick)
                m_tickTraceComposeNs += tickTimer.nsecsElapsed() - sectionMark;
        }
        if (usedCpuCanvas || !composed.isNull()) {
            // Avoid applying the viewport transform twice. Keep the edit
            // target's transform intact for the drag handles.
            setCompositeBakedModeForDisplay(true);
            const QImage &frame = usedCpuCanvas ? m_canvasBase : composed;
            QImage recycled;
            if (!direct)
                cachePreviewComposite(frame, v1StabBaked, usedCpuCanvas ? &recycled : nullptr);
            if (!recycled.isNull())
                m_canvasSpare = std::move(recycled);
            displayFrame(frame, false, m_timelinePositionUs, v1StabBaked);
            if (!alive) return;
        } else {
            // No overlays survived, or CPU canvas allocation failed.
            // Fall back to the V1-only display, and restore V1's transform
            // on the GL viewport — composite branch puts it in baked mode
            // to keep the transform from being applied twice, but we're
            // back on the raw V1 frame now so V1 has to carry its own
            // transform again or it snaps to identity.
            if (m_glPreview && m_activeEntry >= 0 && m_activeEntry < m_sequence.size()) {
                const auto &v1e = m_sequence[m_activeEntry];
                // V3 sprint fix — push the EDIT TARGET's transform when set
                // so V2/V3 drag-handles edit the right layer. Falls back to
                // V1 (m_activeEntry) when no explicit edit target is held.
                const int displayIdx = (m_editTargetEntry >= 0
                                        && m_editTargetEntry < m_sequence.size())
                                       ? m_editTargetEntry
                                       : m_activeEntry;
                const auto &targetE = m_sequence[displayIdx];
                m_glPreview->setVideoSourceTransform(targetE.videoScale, targetE.videoDx, targetE.videoDy);
                setCompositeBakedModeForDisplay(false);
                (void)v1e;
            }
            if (traceTick && !needsComposite)
                m_tickTraceDecodeNs += tickTimer.nsecsElapsed() - sectionMark;
            if (m_perfTick.active)
                m_perfTick.path = PerfPath::Direct;
            QImage fallbackFrame = m_lastV1RawFrame;
            bool fallbackBaked = false;  // US-2204: clip-local CPU FX stabilized V1
            if (m_activeEntry >= 0 && m_activeEntry < m_sequence.size()) {
                const auto &entry = m_sequence[m_activeEntry];
                const QSize sourceSize =
                    (m_codecCtx && m_v1Width > 0 && m_v1Height > 0)
                        ? QSize(m_v1Width, m_v1Height)
                        : m_lastV1RawFrame.size();
                const double sourceSec =
                    static_cast<double>(
                        entryLocalPositionUs(m_activeEntry, m_timelinePositionUs))
                    / AV_TIME_BASE;
                fallbackFrame = preparePreviewClipFrame(
                    m_lastV1RawFrame, entry, m_activeEntry, sourceSec,
                    sourceSize, m_timelinePositionUs, &fallbackBaked);
            }
            displayFrame(fallbackFrame, false, m_timelinePositionUs, fallbackBaked);
            if (!alive) return;
        }
      } // ADAPTIVE-1: close `if (!servedFromCache)`
    }
    if (!alive) return;
    changePerfStage(PerfStage::Other);

    // Sequence mode: detect when we've crossed the active entry's outPoint or
    // run off the end of the file, and switch to the next entry.
    if (sequenceActive() && m_activeEntry >= 0 && m_activeEntry < m_sequence.size()
        && m_playbackSpeed >= 0.0) {
        const auto &active = m_sequence[m_activeEntry];
        const int64_t entryEndLocalUs = static_cast<int64_t>(active.clipOut * AV_TIME_BASE);
        const int64_t entryEndTimelineUs = qRound64(
            active.timelineEnd * AV_TIME_BASE);
        // The tick after the last frame's hold completes can reach EOF while
        // the playhead still shows that frame's PTS. Map the end of its source
        // interval so speed changes within the frame are included.
        bool finalFrameCoveredEnd = false;
        if (decoderEof) {
            const int64_t endSourceUs = m_deadline.finalFrameEndSourceUs(
                m_currentPositionUs, m_lastDecodedFramePtsUs,
                std::max(m_ptsPeriodNs, m_lastRawFrameDurationNs));
            const int64_t projectedEndTimelineUs = fileLocalToTimelineUs(
                m_activeEntry, endSourceUs);
            finalFrameCoveredEnd = m_deadline.reachesClipEndAtEof(
                decoderEof, projectedEndTimelineUs, entryEndTimelineUs);
        }
        const bool reachedEntryEnd =
            m_atWarmBoundary || finalFrameCoveredEnd || (timelineDrivenEntry()
                ? m_timelinePositionUs >= entryEndTimelineUs
                : m_currentPositionUs >= entryEndLocalUs);
        // NB: previously also triggered on `decodeStopped = !advanced`, but
        // that fires for any transient decode stall (cold open of the new
        // primary after overlay rotation, V2 prefetch worker starving the
        // main decoder, single dropped frame on a heavy 1080p source). The
        // false positives caused (a) cross-track sideways jumps when the
        // sequence was sorted by (timelineStart, trackIdx) and (b) immediate
        // end-of-sequence after rotation while the new primary's decoder
        // was still warming up. Limit to the genuine end-of-clip signal.

        if (reachedEntryEnd) {
            const auto cut = firstUsAtOrAfter(active.timelineEnd);
            const int64_t boundaryUs = (m_atWarmBoundary || finalFrameCoveredEnd)
                ? qMax(m_timelinePositionUs, cut) : m_timelinePositionUs;
            // PiP regression fix: previous code used `nextIdx = m_activeEntry + 1`,
            // which conflated flat sequence index with "next clip on this track".
            // With ParallelTrack mode (V1-V4 stacked at timelineStart=0), +1
            // jumps sideways into a different track's entry — the user saw
            // V1's transient stall load Xマッチ.mp4 (V4 raw 1080p) instead.
            //
            // Two-stage candidate selection:
            //   (1) Prefer the next clip on the SAME sourceTrack at/past the
            //       active entry's timelineEnd (sequential play within track).
            //   (2) If none, rotate primary to the OTHER sourceTrack overlay
            //       that is still alive at the current timeline position with
            //       the largest remaining duration. This keeps PiP playback
            //       going when the V1 primary clip is shorter than overlays
            //       (V2/V3/V4) — without this, V1 ending stopped everything.
            const int activeTrack = active.sourceTrack;
            const double nextTlSec = active.timelineEnd;
            int nextIdx = -1;
            for (int i = 0; i < m_sequence.size(); ++i) {
                if (i == m_activeEntry) continue;
                if (m_sequence[i].sourceTrack != activeTrack) continue;
                if (m_sequence[i].timelineStart >= nextTlSec - 1e-6) {
                    nextIdx = i;
                    break;
                }
            }
            if (nextIdx < 0) {
                const double tlSec = boundaryUs
                                   / static_cast<double>(AV_TIME_BASE);
                // Prefer proxy over raw when rotating primary: raw 1080p+
                // sources block the main decoder thread and cause every
                // overlay's compose tick to stutter (user-reported "V4
                // 再生されて V2 がカクつく"). Picking a proxy primary keeps
                // the legacy decoder light. Among same-class candidates,
                // pick the longest-remaining timelineEnd.
                // Proxy detection uses ProxyManager::proxyDir() so custom
                // storage (`D:/proxies/...`) is honored — substring match
                // on `/.veditor/proxies/` would silently false-negative
                // there and degrade to longest-remaining-only (regressing
                // V4 raw → primary). Both forward and back slash variants
                // are checked to defend against QDir::toNativeSeparators
                // ever leaking native paths into m_sequence.
                const QString proxyRoot = ProxyManager::proxyDir();
                const auto isProxyPath = [&proxyRoot](const QString &p) {
                    return p.startsWith(proxyRoot + QChar('/'))
                        || p.startsWith(proxyRoot + QChar('\\'));
                };
                double bestEnd = active.timelineEnd;
                bool bestIsProxy = false;
                bool bestSet = false;
                for (int i = 0; i < m_sequence.size(); ++i) {
                    if (i == m_activeEntry) continue;
                    const auto &e = m_sequence[i];
                    // Fix L (c): boundary inclusive on the upper bound. The
                    // earlier `e.timelineEnd > tlSec + 1e-6` check disqualified
                    // entries whose timelineEnd exactly equaled tlSec (= the
                    // active entry's timelineEnd at reachedEntryEnd time),
                    // which excluded the legitimate next-clip whose own
                    // timelineStart equals tlSec. Loosening to `>=` keeps the
                    // same lower-bound semantics while covering the boundary
                    // case the empirical 110238 log exposed (entry 1 テスト
                    // [0,7540] vs tlSec=7540 → entry 3 参加型 [7540,14372]).
                    if (!(e.timelineStart <= tlSec + 1e-6
                          && e.timelineEnd >= tlSec + 1e-6))
                        continue;
                    const bool isProxy = isProxyPath(e.filePath);
                    bool prefer = false;
                    if (!bestSet) {
                        prefer = true;
                    } else if (isProxy && !bestIsProxy) {
                        prefer = true;            // proxy class always wins
                    } else if (isProxy == bestIsProxy
                               && e.timelineEnd > bestEnd) {
                        prefer = true;            // tie → longer remaining
                    }
                    if (prefer) {
                        nextIdx = i;
                        bestEnd = e.timelineEnd;
                        bestIsProxy = isProxy;
                        bestSet = true;
                    }
                }
            }
            // self-rotation guard: refuse to re-load the same active entry,
            // which would otherwise re-trigger AudioMixer::seekTo + sink
            // stop/start every tick during the new primary's cold-open
            // window and produce audible clicks.
            if (nextIdx == m_activeEntry)
                nextIdx = -1;
            if (nextIdx >= 0 && nextIdx < m_sequence.size()) {
                const auto &nextE = m_sequence[nextIdx];
                const bool isOverlayRotation =
                    (nextE.sourceTrack != active.sourceTrack);
                // Boundary advances can promote/reseek pool decoders. Fence
                // the tick-local V2 worker before touching that pool so the
                // decoder wrapper and FFmpeg contexts cannot be moved/deleted
                // while the worker still holds them.
                waitForV2Prefetch("boundary-advance");
                QElapsedTimer advTimer;
                if (stallTraceEnabled())
                    advTimer.start();
                // Overlay rotation: keep the current timeline position and
                // let seekToTimelineUs pick the new primary — findActiveEntryAt
                // skips the just-ended active entry and picks the next alive
                // overlay. Sequential same-track advance goes through
                // advanceToEntry which seeks to the next clip's clipIn.
                const bool entersGap = !isOverlayRotation && nextE.timelineStart > cut / 1e6
                    && isTimelinePositionInGap(cut);
                const bool continuousBoundary = std::abs(m_playbackSpeed - 1.0) < 1e-6;
                // The tick is in Other here, so the gap seek closes its own decode interval.
                const bool advanced = isOverlayRotation || entersGap
                    ? seekToTimelineUs(entersGap ? cut : boundaryUs, /*precise=*/true, continuousBoundary)
                    : advanceToEntry(nextIdx);
                if (!alive || m_v1Invalid) return;
                if (stallTraceEnabled() && advTimer.isValid()) {
                    const qint64 elapsedMs = advTimer.elapsed();
                    if (elapsedMs >= kStallThresholdWaitMs) {
                        qWarning().noquote()
                            << QStringLiteral("[stall>=%1ms] advance(%2) %3ms next=%4")
                                   .arg(kStallThresholdWaitMs)
                                   .arg(isOverlayRotation ? "rotate" : "seq")
                                   .arg(elapsedMs)
                                   .arg(nextIdx);
                    }
                }
                if (advanced) {
                    if (isOverlayRotation || entersGap)
                        updateStreamFrameRate();
                    recordAdaptiveRenderTime();
                    if (traceTick)
                        recordTickTrace(tickTimer.nsecsElapsed());
                    reportStallIfSlow();
                    scheduleNextFrame();
                    return;
                }
            } else {
                // End of sequence.
                waitForV2Prefetch("boundary-end");
                m_timelinePositionUs = m_sequenceDurationUs;
                m_currentPositionUs = entryEndLocalUs;
                const auto tickGen = m_startGeneration;
                updatePositionUi();
                // A direct slot can pause, seek or restart; its request outlives this tick.
                if (!alive || m_startGeneration != tickGen || !m_playing) return;
                if (traceTick)
                    recordTickTrace(tickTimer.nsecsElapsed());
                reportStallIfSlow();
                const uint64_t pausesBefore = m_pauses;
                pause();
                if (alive && m_pauses == pausesBefore + 1 && !m_playing && !hasPendingPlayStart() && m_mixer)
                    m_mixer->stop();
                return;
            }
        }
    }

    // ADAPTIVE-1: 今 tick の合成ウォール時間 (decode+compose+display) を記録し、
    // 次 tick の updateAdaptiveQuality() が品質ラダー判定に使う。早期 return する
    // 経路 (end-of-sequence で pause→return する分岐) は再生停止なので測定不要
    // (停止後は updateAdaptiveQuality が呼ばれず、stop()/play() が状態を整える)。
    recordAdaptiveRenderTime();

    // Phase 1e Win #6 — safety-net: every exit path of handlePlaybackTick MUST
    // pass through this wait so worker lifetime is bounded by the tick.
    // Compositor branch already waits internally at its entry; this catches
    // paths where willComposite=true but compositor was skipped (advanced=false
    // or lastV1RawFrame became null mid-tick), AND any future early-return
    // inserted into handlePlaybackTick. Do NOT add a return between the
    // prefetch dispatch and this wait without porting the wait to the new
    // return site.
    waitForV2Prefetch("tick-exit");
    Q_ASSERT(!v2PrefetchFuture.isStarted() || v2PrefetchFuture.isFinished());

    if (!advanced) {
        // Iteration 11 — walking playhead. User-stated invariant
        // 「ユーザーが止めない限りシークバー及びヘッドが進み続ける」: only
        // explicit user pause should stop forward motion. In sequence
        // mode the decoder can transiently fail to deliver a frame
        // (cold-open after hot-swap miss, slot-manager eviction race,
        // proxy retry, etc.); the previous auto-pause here turned every
        // such transient stall into a hard stop. Walking the playhead by
        // one frame interval keeps the seekbar visually advancing while
        // the decoder catches up — the next tick either decodes
        // successfully (presentDecodedFrame overwrites m_timelinePositionUs
        // with the actual decoded PTS) or walks again. Single-file (legacy)
        // mode keeps the original auto-pause because a decode failure
        // there is a real end-of-file event, not a transient.
        static const bool kWalkingPlayheadDisabled =
            qEnvironmentVariableIntValue("VEDITOR_WALKING_PLAYHEAD_DISABLE") != 0;
        // NIT-1 (architect): forward-only. Reverse playback's transient
        // stall would otherwise snap the playhead toward 0 instead of
        // continuing backward. Reverse falls through to the legacy pause
        // (rare path).
        if (!kWalkingPlayheadDisabled && sequenceActive() && m_playbackSpeed >= 0.0) {
            observeV1(v1Event(V1TestPoint::Walk));
            const int64_t deltaUs = m_deadline.timelineStepUs(m_playbackSpeed);
            const int64_t maxUs = m_sequenceDurationUs > 0
                ? m_sequenceDurationUs : (m_timelinePositionUs + deltaUs);
            // NIT-2 (architect, CRITICAL): updatePositionUi recomputes
            // m_timelinePositionUs = fileLocalToTimelineUs(m_activeEntry,
            // m_currentPositionUs), so a timeline-only walk is silently
            // overwritten and the seekbar never advances. Walk
            // m_currentPositionUs by the same delta — overshoot past the
            // active entry's clipOut is fine: the next tick's
            // reachedEntryEnd path will retry advanceToEntry (which may
            // hot-swap successfully now that more time has passed).
            // presentDecodedFrame overwrites m_currentPositionUs with the
            // real PTS once the decoder catches up, healing any drift.
            m_timelinePositionUs = qBound<int64_t>(
                0, m_timelinePositionUs + deltaUs, maxUs);
            m_currentPositionUs += deltaUs;
            forceTimelineUiToCurrent();
            if (!alive) return;
            // Throttled diagnostic — a sustained stall would otherwise
            // flood the log at 60 Hz.
            static QElapsedTimer walkLogThrottle;
            if (!walkLogThrottle.isValid() || walkLogThrottle.elapsed() >= 1000) {
                qInfo() << "VideoPlayer: walking playhead (decoder behind) tlPos="
                        << m_timelinePositionUs << "deltaUs=" << deltaUs;
                walkLogThrottle.start();
            }
            if (traceTick) recordTickTrace(tickTimer.nsecsElapsed());
            reportStallIfSlow();
            m_lastPresentedMonoNs = -1;
            scheduleNextFrame(/*walking=*/true);
            return;
        }
        const auto tickGen = m_startGeneration;
        if (m_playbackSpeed >= 0.0 && m_durationUs > 0) {
            m_currentPositionUs = m_durationUs;
            updatePositionUi();
            if (!alive || m_startGeneration != tickGen || !m_playing) return;
        }
        if (traceTick)
            recordTickTrace(tickTimer.nsecsElapsed());
        reportStallIfSlow();
        const uint64_t pausesBefore = m_pauses;
        pause();
        const auto current = [&] {
            return alive && m_pauses == pausesBefore + 1 && !m_playing && !hasPendingPlayStart();
        };
        if (current() && m_mixer) {
            observeV1(v1Event(V1TestPoint::MixerStop));
            if (current()) m_mixer->stop();
        }
        return;
    }

    // Audio is paced internally by AudioMixer's master clock — no per-tick
    // reposition is needed during natural playback. Cross-entry boundaries
    // and seeks are handled separately via m_mixer->seekTo from the
    // seekToTimelineUs / advanceToEntry call sites.

    if (traceTick)
        recordTickTrace(tickTimer.nsecsElapsed());
    reportStallIfSlow();
    scheduleNextFrame();
}

// ---- Per-clip decoder pool ---------------------------------------------------
//
// The active sequence entry (m_activeEntry) is owned by the legacy decoder
// (m_formatCtx/m_codecCtx/...). Every other active entry — V1 included when
// the legacy decoder is sitting on V2 because V2 starts earlier on the
// timeline — comes through this pool. The pool keeps overlay clips' own
// AVFormatContext / AVCodecContext open across short cuts without re-opening
// the file every time the playhead crosses a clip boundary, while
// DecoderSlotManager bounds the number of concurrent HW-decoder sessions on
// the GPU.
//
// Lifecycle invariant (US-2 contract):
//   - Acquire returns a TrackDecoder for the requested entry; refresh path
//     for already-open clips, eviction-with-grace path otherwise.
//   - Eviction does NOT immediately tear down the displaced decoder; it
//     drops to m_evictionGracePool with graceTtlTicks=4 so a stale
//     reference held inside decodeNextFrame / presentDecodedFrame survives
//     long enough to finish its current frame.
//   - tickEvictionGracePool runs from a deferred / next-tick context only
//     (US-3 wiring) — never from inside the decode loop.

VideoPlayer::TrackDecoder *VideoPlayer::acquireDecoderForClip(const PlaybackEntry &entry)
{
    // The active sequence entry (m_activeEntry) is owned by the legacy
    // decoder; the layer-construction loop in handlePlaybackTick gates
    // that case before calling here. Every other active entry — including
    // V1 entries that aren't the active one (Scenario: V2 starts earlier
    // than V1 so m_sequence sorts V2 first; m_activeEntry tracks V2 even
    // while V1 overlaps) — goes through the pool so V1 can still paint
    // last in V1-wins ordering.
    if (isNullObjectEntry(entry))
        return nullptr;

    const TrackKey key{entry.filePath, qRound64(entry.clipIn * 1000.0),
                       entry.sourceTrack, entry.sourceClipIndex};

    // DecoderSlotManager indexes by a single int. Hash the TrackKey down to
    // a 32-bit slot id — qHash gives us a path/clipIn-stable identifier
    // that survives clip reorders (unlike the previous (track<<16 | index)
    // packing which shifted with sourceClipIndex). Hash collisions are
    // possible but vanishingly rare for the small handful of overlay clips
    // we run concurrently; the worst case is one decoder being evicted a
    // little earlier than ideal.
    const int slotClipId = static_cast<int>(qHash(key));

    DecoderSlotManager::SlotRequest req;
    req.clipId = slotClipId;
    // Slot manager treats trackIdx==0 as "the protected V1 slot — never
    // evict". Pool entries are by construction NOT m_activeEntry (the
    // layer-construction loop gates that case), so a V1 entry that lands
    // in the pool is just another overlay layer, not the main timeline
    // video. Map V1's 0 → 1 so the protection logic doesn't pin a pool
    // slot indefinitely; the legacy decoder still owns the primary V1
    // instance when V1 IS m_activeEntry.
    req.trackIdx = (entry.sourceTrack == 0) ? 1 : entry.sourceTrack;
    req.clipStartSec = entry.timelineStart;

    int evictedClipId = -1;
    if (!m_slotManager.requestSlot(req, &evictedClipId)) {
        // Every slot is held by V1 clips — caller must skip rendering this
        // V2+ layer this tick. Should be rare since V1 is single-decoder.
        return nullptr;
    }

    if (evictedClipId != -1) {
        // Look the evicted slot up in the reverse map instead of
        // re-hashing every TrackKey and comparing the hash — re-hash
        // compare evicts the wrong decoder on any hash collision (same
        // int packing for two different keys).
        auto kit = m_slotIdToKey.find(evictedClipId);
        if (kit != m_slotIdToKey.end()) {
            const TrackKey evictedKey = kit.value();
            m_slotIdToKey.erase(kit);
            auto dit = m_trackDecoders.find(evictedKey);
            if (dit != m_trackDecoders.end()) {
                TrackDecoder *evicted = dit.value();
                m_trackDecoders.erase(dit);
                if (evicted) {
                    evicted->graceTtlTicks = 4;
                    m_evictionGracePool.append(evicted);
                }
            }
        }
    }

    // Refresh path: slot manager refreshed an existing entry. Return the
    // already-open decoder unchanged.
    if (auto it = m_trackDecoders.find(key); it != m_trackDecoders.end())
        return it.value();

    // No existing decoder for this (file, clipIn, track) — open one.
    TrackDecoder *fresh = openTrackDecoder(entry);
    if (!fresh) {
        // Open failed: free the slot we just claimed so a future retry can
        // succeed. Pool stays consistent.
        m_slotManager.releaseSlot(slotClipId);
        return nullptr;
    }
    m_trackDecoders.insert(key, fresh);
    m_slotIdToKey.insert(slotClipId, key);
    return fresh;
}

void VideoPlayer::releaseDecoderForClip(const TrackKey &key)
{
    auto it = m_trackDecoders.find(key);
    if (it == m_trackDecoders.end())
        return;
    TrackDecoder *d = it.value();
    m_trackDecoders.erase(it);

    const int slotClipId = static_cast<int>(qHash(key));
    m_slotManager.releaseSlot(slotClipId);
    m_slotIdToKey.remove(slotClipId);

    // Synchronous teardown is OK here: callers reach this path from
    // setSequence reconciliation or explicit clip removal — never from
    // inside decodeNextFrame / presentDecodedFrame.
    if (d) {
        closeTrackDecoder(d);
        delete d;
    }
}

void VideoPlayer::clearAllPoolDecoders()
{
    QPointer<VideoPlayer> alive(this);
    for (auto it = m_trackDecoders.begin(); it != m_trackDecoders.end(); ++it) {
        TrackDecoder *d = std::exchange(it.value(), nullptr);
        if (!d)
            continue;
        closeTrackDecoder(d);
        delete d;
        if (!alive) return;
    }
    m_trackDecoders.clear();
    m_slotIdToKey.clear();

    for (TrackDecoder *&slot : m_evictionGracePool) {
        auto *d = std::exchange(slot, nullptr);
        if (!d)
            continue;
        closeTrackDecoder(d);
        delete d;
        if (!alive) return;
    }
    m_evictionGracePool.clear();

    m_slotManager.clear();
}

void VideoPlayer::tickEvictionGracePool()
{
    QPointer<VideoPlayer> alive(this);
    // Walk in reverse so removal indices stay valid.
    for (int i = m_evictionGracePool.size() - 1; i >= 0; --i) {
        TrackDecoder *d = m_evictionGracePool[i];
        if (!d) {
            m_evictionGracePool.removeAt(i);
            continue;
        }
        if (d->graceTtlTicks > 0)
            --d->graceTtlTicks;
        if (d->graceTtlTicks <= 0) {
            m_evictionGracePool.removeAt(i);
            closeTrackDecoder(d);
            delete d;
            if (!alive) return;
        }
    }
}

VideoPlayer::TrackDecoder *VideoPlayer::openTrackDecoder(const PlaybackEntry &entry)
{
    // Phase 1e Win #10 stall trace — wall-time around the cold open
    // (avformat_open_input + avformat_find_stream_info on the source
    // file). On a 4h sparse-keyframe H.264 source this can take 1-3
    // seconds and runs synchronously on the main thread, fitting the
    // user-reported "数秒" intermittent stall pattern at clip
    // boundaries. Default off.
    QElapsedTimer stallTimer;
    if (stallTraceEnabled())
        stallTimer.start();
    ensureGpuCompositeFlag();
    auto *d = new TrackDecoder();
    d->wantRgba64Overlay =
        hdroverlay::wantRgba64(m_hdr16OverlayEnabled, entry.colorMeta.isHdr);
    d->sourceClipIndex = entry.sourceClipIndex;
    d->sourceTrack = entry.sourceTrack;
    d->filePath = entry.filePath;
    d->clipIn = entry.clipIn;

    const QByteArray pathUtf8 = entry.filePath.toUtf8();
    if (m_asyncEnabled) {
        d->interrupt = std::make_unique<InterruptBinding>();
        d->interrupt->install(d->formatCtx);
    }
    if (avformat_open_input(&d->formatCtx, pathUtf8.constData(), nullptr, nullptr) != 0) {
        qWarning() << "openTrackDecoder: avformat_open_input failed for" << entry.filePath;
        closeTrackDecoder(d);
        delete d;
        return nullptr;
    }
    if (avformat_find_stream_info(d->formatCtx, nullptr) < 0) {
        qWarning() << "openTrackDecoder: avformat_find_stream_info failed for" << entry.filePath;
        closeTrackDecoder(d);
        delete d;
        return nullptr;
    }

    d->videoStreamIndex = av_find_best_stream(d->formatCtx, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    if (d->videoStreamIndex < 0) {
        qWarning() << "openTrackDecoder: no video stream in" << entry.filePath;
        closeTrackDecoder(d);
        delete d;
        return nullptr;
    }

    if (!m_v1Options.forceSoftware && !m_sharedPoolHwDeviceCtx) {
        AVBufferRef *fresh = nullptr;
        if (av_hwdevice_ctx_create(&fresh, AV_HWDEVICE_TYPE_D3D11VA, nullptr, nullptr, 0) >= 0) {
            m_sharedPoolHwDeviceCtx = fresh;
        }
    }
    d->codecCtx = openPreviewDecoder(d->formatCtx, d->videoStreamIndex, m_sharedPoolHwDeviceCtx,
                                     d->hwPixFmt, nullptr);
    if (!d->codecCtx) {
        qWarning() << "openTrackDecoder: avcodec_open2 failed for" << entry.filePath;
        closeTrackDecoder(d);
        delete d;
        return nullptr;
    }

    d->packet = av_packet_alloc();
    d->frame = av_frame_alloc();
    d->swFrame = av_frame_alloc();
    if (!d->packet || !d->frame || !d->swFrame) {
        qWarning() << "openTrackDecoder: frame/packet alloc failed";
        closeTrackDecoder(d);
        delete d;
        return nullptr;
    }

    // Duration / frame timing. Mirror loadFile's resolution order so the
    // numbers downstream code expects line up.
    if (d->formatCtx->duration > 0) {
        d->durationUs = d->formatCtx->duration;
    } else {
        AVStream *stream = d->formatCtx->streams[d->videoStreamIndex];
        if (stream->duration > 0)
            d->durationUs = av_rescale_q(stream->duration, stream->time_base, AV_TIME_BASE_Q);
    }

    AVStream *vs = d->formatCtx->streams[d->videoStreamIndex];
    AVRational fr = vs->avg_frame_rate;
    if (fr.num <= 0 || fr.den <= 0)
        fr = vs->r_frame_rate;
    if (fr.num > 0 && fr.den > 0)
        d->frameDurationUs = av_rescale_q(1, AVRational{fr.den, fr.num}, AV_TIME_BASE_Q);
    if (d->frameDurationUs <= 0)
        d->frameDurationUs = AV_TIME_BASE / 30;

    if (vs->codecpar->width > 0 && vs->codecpar->height > 0) {
        AVRational sar = vs->sample_aspect_ratio;
        double sarVal = (sar.num > 0 && sar.den > 0)
            ? static_cast<double>(sar.num) / sar.den : 1.0;
        d->displayAspect = (static_cast<double>(vs->codecpar->width) * sarVal)
            / static_cast<double>(vs->codecpar->height);
    }

    // Seek to the entry's clipIn so the first decoded frame is meaningful.
    // Pool decoders are demand-decoded by US-3 wiring, but seeding the seek
    // here means the first decoded packet won't be from t=0 of the source
    // file when clipIn > 0.
    const int64_t clipInUs = static_cast<int64_t>(entry.clipIn * AV_TIME_BASE);
    if (clipInUs > 0) {
        av_seek_frame(d->formatCtx, -1, clipInUs, AVSEEK_FLAG_BACKWARD);
        avcodec_flush_buffers(d->codecCtx);
    }
    d->currentPositionUs = clipInUs;

    // performPendingSeek() may have already set m_postSeekResyncRequested
    // before this fresh decoder existed. The flag is cleared on the next
    // handlePlaybackTick — any decoder opened in that window would
    // otherwise miss the firstFrameDecoded reset and skip its catch-up
    // loop on the very first harvest. Mirror the flag here so the new
    // decoder is treated like every other pool decoder.
    if (m_postSeekResyncRequested) {
        d->firstFrameDecoded = false;
    }

    // V3 sprint diagnostic — codec / HW path log so we can spot AV1 SW
    // fallback or other non-HW pool decoders when the user reports stutter
    // on a specific overlay track.
    qInfo() << "[pool] openTrackDecoder"
            << "filePath=" << entry.filePath
            << "codec=" << avcodec_get_name(d->codecCtx->codec_id)
            << "width=" << d->codecCtx->width
            << "height=" << d->codecCtx->height
            << "hwPixFmt=" << (d->hwPixFmt != AV_PIX_FMT_NONE
                               ? av_get_pix_fmt_name(d->hwPixFmt) : "SW")
            << "sourceTrack=" << entry.sourceTrack;

    if (stallTraceEnabled() && stallTimer.isValid()) {
        const qint64 elapsedMs = stallTimer.elapsed();
        if (elapsedMs >= kStallThresholdOpenMs) {
            qWarning().noquote() << QStringLiteral("[stall>=%1ms] openTrackDecoder %2ms file=%3 track=%4")
                                        .arg(kStallThresholdOpenMs)
                                        .arg(elapsedMs)
                                        .arg(entry.filePath)
                                        .arg(entry.sourceTrack);
        }
    }
    return d;
}

void VideoPlayer::closeTrackDecoder(TrackDecoder *d)
{
    if (!d)
        return;
    // sws first since it doesn't depend on codec lifetime.
    d->swsBuffer.reset();
    if (d->swsCtx) {
        sws_freeContext(d->swsCtx);
        d->swsCtx = nullptr;
    }
    if (d->frame)
        av_frame_free(&d->frame);
    if (d->swFrame)
        av_frame_free(&d->swFrame);
    if (d->packet)
        av_packet_free(&d->packet);
    if (d->codecCtx)
        closeV1Codec(d->codecCtx, d->binding);
    if (d->formatCtx)
        avformat_close_input(&d->formatCtx);
    // m_sharedPoolHwDeviceCtx is intentionally NOT touched here. Each pool
    // decoder holds its own av_buffer_ref'd handle through codecCtx; freeing
    // the codec context above already drops that ref. The shared device
    // itself stays alive until ~VideoPlayer.
    d->hwPixFmt = AV_PIX_FMT_NONE;
    d->videoStreamIndex = -1;
    d->firstFrameDecoded = false;
    d->lastFrameRgb = QImage();
    d->lastFramePresentedTimelineUs = -1;
    // Caller owns the heap allocation — closeTrackDecoder only does state
    // cleanup so it can be called from openTrackDecoder's failure path
    // before the pointer is even handed to the caller.
}


// ---- Phase 1d software compositor ------------------------------------------
//
// composeMultiTrackFrame paints the supplied layer stack onto the canvas in
// vector order using QPainter::CompositionMode_SourceOver against an
// ARGB32_Premultiplied canvas. The caller (handlePlaybackTick) sorts layers
// DESCENDING by sourceTrack (clipstack::layerPaintOrderLess), so the highest
// track is painted first (backmost) and V1 last (frontmost) — V1-wins
// stacking per PlaybackTypes.h:34. Each layer's videoScale/videoDx/videoDy
// follows the OBS-style transform convention used elsewhere in the player:
// dx/dy in canvas-relative 0..1 units, scale around the canvas center.
//
// V1-only timeline regression safety: when overlayLayers is empty we return
// v1Frame unchanged so the legacy displayFrame path (composeFrameWithOverlays
// for text + GLPreview push) sees the exact same QImage it always saw.

QImage VideoPlayer::composeMultiTrackFrame(const QImage &v1Frame,
                                           const QVector<DecodedLayer> &overlayLayers) const
{
    if (v1Frame.isNull() || overlayLayers.isEmpty())
        return v1Frame;

    // Write canvas-relative dst rects directly (no translate/scale stack)
    // so the geometry matches GLPreview's setVideoSourceTransform 1:1.
    // dx/dy are normalized canvas units (0..1); positive dy moves the
    // layer DOWN visually. QImage Y is top-down so a larger cy paints
    // further down the canvas — and in paintGL positive dy decreases
    // viewportY, which on an OpenGL Y-up framebuffer puts the rendered
    // region nearer the bottom of the screen. Both pipelines therefore
    // agree on the user-facing dy direction with `cy = h/2 + dy * h`.
    // We fill the entire canvas rect with the (scaled) layer image so a
    // 100% opaque base layer paints over the canvas just like GL does.
    QImage composed = v1Frame.convertToFormat(QImage::Format_ARGB32_Premultiplied);
    QPainter p(&composed);
    p.setCompositionMode(QPainter::CompositionMode_SourceOver);

    // Per-layer placement now goes through the clipgeom SSOT so live preview
    // geometry (translate -> rotate -> scale, normalized dx/dy, canvas-center
    // anchor) is byte-identical to every export path — and rotation is no
    // longer dropped. Nearest-neighbor sampling (smooth=false) is retained
    // for live perf: software bilinear is ~5-10x more expensive at 1080p+ and
    // was the dominant contributor to the multi-track "video heavy"
    // regression. The sampling-only difference vs. the smooth export is
    // absorbed by the PARITY S3 MSE tolerance; the geometry is exact.
    const bool kSmooth = false;
    const QSize canvas(composed.width(), composed.height());
    const QVector<clipgeom::ClipTransform> effectiveTransforms =
        veditor::parentingEnabledFromEnv()
            ? effectiveLayerTransforms(overlayLayers, canvas)
            : QVector<clipgeom::ClipTransform>{};
    for (int pass = 0; pass < 2; ++pass) {
        const bool specialBlendPass = pass == 1;
        for (int i = 0; i < overlayLayers.size(); ++i) {
            const DecodedLayer &L = overlayLayers[i];
            if (L.isNullObject || L.rgb.isNull() || L.opacity <= 0.001)
                continue;
            if ((L.blendMode != BlendMode::Normal) != specialBlendPass)
                continue;
            const clipgeom::ClipTransform t = effectiveTransforms.isEmpty()
                ? transformForLayer(L)
                : effectiveTransforms.value(i, transformForLayer(L));
            QImage placed = clipgeom::renderLayer(
                L.rgb, t, canvas, kSmooth);
            if (!L.layerStyle.isIdentity())
                placed = layerstyle::apply(placed, L.layerStyle);
            if (specialBlendPass) {
                p.end();
                composed = LayerCompositor::blendImages(
                    composed, placed, L.blendMode,
                    qBound(0.0, L.opacity, 1.0))
                    .convertToFormat(QImage::Format_ARGB32_Premultiplied);
                p.begin(&composed);
                p.setCompositionMode(QPainter::CompositionMode_SourceOver);
            } else {
                p.setOpacity(qBound(0.0, L.opacity, 1.0));
                p.drawImage(0, 0, placed);
            }
        }
    }
    p.end();
    return composed;
}

// Test-only forwarder (declared public in VideoPlayer.h). Repackages
// primitive overlay params into the private DecodedLayer struct and calls
// the REAL composeMultiTrackFrame above so the PARITY S3 selftest measures
// the genuine authoritative compositor. No compositing math is duplicated.
QImage VideoPlayer::composeMultiTrackFrameForTest(
    const QImage &v1Frame,
    const QVector<QImage> &overlayRgb,
    const QVector<double> &overlayOpacity,
    const QVector<double> &overlayScale,
    const QVector<double> &overlayDx,
    const QVector<double> &overlayDy,
    const QVector<double> &overlayRotationDeg,
    const QVector<LayerStyle> &overlayStyle) const
{
    QVector<DecodedLayer> layers;
    layers.reserve(overlayRgb.size());
    for (int i = 0; i < overlayRgb.size(); ++i) {
        DecodedLayer L;
        L.rgb              = overlayRgb.value(i);
        L.opacity          = overlayOpacity.value(i, 1.0);
        L.videoScale       = overlayScale.value(i, 1.0);
        L.videoDx          = overlayDx.value(i, 0.0);
        L.videoDy          = overlayDy.value(i, 0.0);
        L.rotation2DDegrees = overlayRotationDeg.value(i, 0.0);
        L.layerStyle       = overlayStyle.value(i, LayerStyle{});
        layers.append(L);
    }
    return composeMultiTrackFrame(v1Frame, layers);
}

// Phase 1e Win #7 — in-place variant. Same paint logic as
// composeMultiTrackFrame but avoids the convertToFormat indirection that
// shallow-shares with v1Frame and forces QPainter to detach (~0.5-1 ms /
// 1080p tick for the alloc + memcpy of the implicit copy). Caller passes
// a pre-filled canvas (typically m_canvasBase set to Qt::black) that is
// already in ARGB32_Premultiplied. The QPainter binds the caller's
// buffer directly, so when refcount == 1 there is no detach. Geometry
// rules and SourceOver/SmoothPixmapTransform settings match the legacy
// path 1:1 to keep visual output identical.
void VideoPlayer::composeMultiTrackFrameInto(QImage &canvas,
                                              const QVector<DecodedLayer> &overlayLayers) const
{
    if (canvas.isNull() || overlayLayers.isEmpty())
        return;
    // Caller's contract: canvas is ARGB32_Premultiplied. Painting into
    // any other format would silently degrade overlay alpha behaviour,
    // so guard with a debug assert and fast-bail in release.
    Q_ASSERT(canvas.format() == QImage::Format_ARGB32_Premultiplied);
    if (canvas.format() != QImage::Format_ARGB32_Premultiplied)
        return;
    QPainter p(&canvas);
    p.setCompositionMode(QPainter::CompositionMode_SourceOver);

    // Same clipgeom SSOT placement as composeMultiTrackFrame (geometry exact,
    // rotation included); smooth=false preserved from the legacy live-preview
    // setting for perf — the sampling-only delta vs. export is inside S3's
    // MSE tolerance.
    const bool kSmooth = false;
    const QSize cs(canvas.width(), canvas.height());
    const QVector<clipgeom::ClipTransform> effectiveTransforms =
        veditor::parentingEnabledFromEnv()
            ? effectiveLayerTransforms(overlayLayers, cs)
            : QVector<clipgeom::ClipTransform>{};
    for (int pass = 0; pass < 2; ++pass) {
        const bool specialBlendPass = pass == 1;
        for (int i = 0; i < overlayLayers.size(); ++i) {
            const DecodedLayer &L = overlayLayers[i];
            if (L.isNullObject || L.rgb.isNull() || L.opacity <= 0.001)
                continue;
            if ((L.blendMode != BlendMode::Normal) != specialBlendPass)
                continue;
            const clipgeom::ClipTransform t = effectiveTransforms.isEmpty()
                ? transformForLayer(L)
                : effectiveTransforms.value(i, transformForLayer(L));
            QImage placed = clipgeom::renderLayer(
                L.rgb, t, cs, kSmooth);
            if (!L.layerStyle.isIdentity())
                placed = layerstyle::apply(placed, L.layerStyle);
            if (specialBlendPass) {
                p.end();
                canvas = LayerCompositor::blendImages(
                    canvas, placed, L.blendMode,
                    qBound(0.0, L.opacity, 1.0))
                    .convertToFormat(QImage::Format_ARGB32_Premultiplied);
                p.begin(&canvas);
                p.setCompositionMode(QPainter::CompositionMode_SourceOver);
            } else {
                p.setOpacity(qBound(0.0, L.opacity, 1.0));
                p.drawImage(0, 0, placed);
            }
        }
    }
    p.end();
}

void VideoPlayer::reloadGpuCompositeSettings()
{
    // A frame or position signal can arrive while the tick still owns pool
    // pointers. Defer teardown until the GUI thread has left the decode path.
    if (m_playbackTickInProgress || m_seekInProgress) {
        QTimer::singleShot(0, this, &VideoPlayer::reloadGpuCompositeSettings);
        return;
    }

    m_gpuCompositeChecked = false;
    ensureGpuCompositeFlag();
    QPointer<VideoPlayer> alive(this);
    clearAllPoolDecoders();
    if (!alive) return;
    m_prerolledEntryIdx = -1;
    m_frameCache.clear();

    emit gpuCompositeSettingsChanged();
    if (!alive) return;

    // Playback picks up the new settings on its next tick. While paused,
    // rebuild the current multi-track frame without stepping the playhead.
    if (m_playing || m_pendingSeekMs >= 0
        || !sequenceActive() || m_lastV1RawFrame.isNull()
        || !hasOverlayActive(findActiveEntriesAt(m_timelinePositionUs))
        || nestedSequencePreviewActive(previewTimeline(), m_timelinePositionUs))
        return;

    if (tlrcompose16::isRgba64Format(m_lastV1RawFrame.format()) != primaryWantsRgba64()) {
        const PlayerFlagRollback quiet(this, m_suppressUiUpdates, true);
        if (!seekInternal(m_currentPositionUs, false, true, /*decodeWithoutDisplay=*/true) || !alive)
            return;
    }
    refreshPreviewClipCpuComposite(/*settingsChanged=*/true);
}

bool VideoPlayer::primaryWantsRgba64()
{
    const int entryIndex = m_presentTarget ? m_presentTarget->entry : m_activeEntry;
    // Stream HDR has always used RGBA64 in the primary decoder. Live HDR16
    // also honours HDR clip metadata, including a manual source override.
    if (m_hdrInfo.isHdr)
        return true;
    ensureGpuCompositeFlag();
    return entryIndex >= 0 && entryIndex < m_sequence.size()
        && hdroverlay::wantRgba64(m_hdr16OverlayEnabled,
                                 m_sequence.at(entryIndex).colorMeta.isHdr);
}

void VideoPlayer::ensureGpuCompositeFlag()
{
    if (m_gpuCompositeChecked)
        return;
    m_gpuCompositeChecked = true;
    QSettings settings;
    m_gpuCompositeEnabled = gpucomposite::effectiveEnabled(settings);
    const bool hdr16Setting = m_gpuCompositeEnabled && hdr16live::settingEnabled(settings);
    const auto resolveHdr16Flag = [hdr16Setting](const char *envName) {
        return resolveGpuCompositeEnabled(qEnvironmentVariableIsSet(envName),
                                          qgetenv(envName), hdr16Setting);
    };
    m_hdr16OverlayEnabled = resolveHdr16Flag("VEDITOR_HDR_OVERLAY");
    m_hdr16Export16Enabled = resolveHdr16Flag("VEDITOR_HDR_EXPORT16");
    m_hdr16Matte16Enabled = resolveHdr16Flag("VEDITOR_HDR_MATTE16");
    if (m_gpuCompositeEnabled)
        qInfo() << "[gpu-composite] enabled (preview multi-track GPU compositing ON)";
}

// STAGE3-GPU: GPU 合成を試みる。対象外 (flag OFF / 単一トラック / GL 不可) や
// 失敗時は null QImage を返し、呼び出し側は従来 CPU 経路へフォールバックする。
// displayFrame は一切呼ばない (表示は呼び出し側の共通 1 箇所が担う)。
// canvas は CPU 経路と同じ適応縮小後サイズ。layers は CPU 経路と同じ
// (V1 base + overlays、paint order ソート済) DecodedLayer 群。
QImage VideoPlayer::tryGpuComposeLayers(const QVector<DecodedLayer> &layers,
                                        QSize canvas)
{
    m_lastFrameOdtApplied = false;
    ensureGpuCompositeFlag();
    if (!m_gpuCompositeEnabled)
        return QImage();
    // 多トラックのみ対象 (overlay が無いと CPU 経路と同じ単層描画で意味が無い)。
    if (layers.size() < 2 || canvas.isEmpty())
        return QImage();

    // STAGE4B: ライブ・トラックマット (フラグ ON 時のみ到達)。
    //   - マット無しシーン: 従来 Stage3 の高速経路をビット同一で維持 (matteType
    //     を None に固定し、null/透明レイヤーは事前スキップ)。共通ホットパス。
    //   - マット有りシーン: GpuLayerInput を sorted layers と 1:1 に構築する
    //     (事前スキップ禁止)。composite() は内部で gpucomposite::isLayerComposited
    //     により描画対象外を弾くが、マット SOURCE レイヤーは画像 (alpha/luma) が
    //     消費されるため inputs に必ず残す必要があり、かつ matteSourceIndex は
    //     composite() が走査する vector のインデックスでなければならない
    //     (INDEX-SPACE 安全性)。よって 1:1 構築でインデックスを末端まで保つ。
    //   GL 不可時や GPU 合成失敗時は null を返す。再生時も一時停止中も、
    //   呼び出し側はトラックマットを適用しない CPU 合成へフォールバックする。
    const bool hasMatte = std::any_of(
        layers.cbegin(), layers.cend(),
        [](const DecodedLayer &L) { return L.matteType != TrackMatteType::None; });
    if (std::any_of(layers.cbegin(), layers.cend(),
                    [](const DecodedLayer &L) {
                        return !L.layerStyle.isIdentity();
                    })) {
        return QImage();
    }
    const QVector<clipgeom::ClipTransform> effectiveTransforms =
        veditor::parentingEnabledFromEnv()
            ? effectiveLayerTransforms(layers, canvas)
            : QVector<clipgeom::ClipTransform>{};

    if (!m_gpuCompositor)
        m_gpuCompositor = std::make_unique<GpuLayerCompositor>();
    if (!m_gpuCompositor->isAvailable())
        return QImage();  // GL 不可 → CPU フォールバック

    // GpuLayerInput を構築する順序 (order) を決める。
    //   - マット無し: 受領順 (paintOrder 降順) のまま (Stage3 とビット同一)。
    //   - マット有り: V1-FIRST (sourceTrack 昇順) に並べ替える【C1 修正】。
    // 理由: matteSourceIndex の検証規則 (index 0 == V1 base、srcIdx>0 && srcIdx!=i
    // のみ採用) は export 経路 (TimelineFrameRenderer の renderLayers = V1 先頭・
    // track 昇順) と同一の index 空間を前提とする。受領した layers は paintOrder 用に
    // sourceTrack 降順 (V1 が末尾) へソート済みのため、そのまま 1:1 で詰めると index 0
    // が最上位トラックになり、正当なマット源 (通常は被マット層より上のトラック) が
    // srcIdx==0 で誤って弾かれてマットが黙って無効化される。composite() は内部で
    // gpucomposite::paintOrder により描画順を再導出するので inputs の並びは出力順に
    // 影響せず index 空間のみを決める。よってマット時のみ V1 先頭昇順へ整列し、export
    // と index 規約を一致させる (preview≡export を担保)。
    QVector<int> order;
    order.reserve(layers.size());
    for (int i = 0; i < layers.size(); ++i)
        order.append(i);
    if (hasMatte) {
        std::stable_sort(order.begin(), order.end(),
                         [&](int a, int b) {
                             // V1 (sourceTrack 0) を先頭へ。安定ソートで同一トラックの
                             // 相対順は保持 (実際は tick あたり 1 トラック 1 クリップ)。
                             return layers.at(a).sourceTrack < layers.at(b).sourceTrack;
                         });
    }

    // CPU の composeMultiTrackFrameInto が渡すのと同じ layers を GpuLayerInput に
    // 詰める。フィールドは DecodedLayer → gpucomposite::LayerDesc に 1:1 写像。
    QVector<GpuLayerInput> inputs;
    inputs.reserve(layers.size());
    for (int oi = 0; oi < order.size(); ++oi) {
        const int layerIdx = order.at(oi);
        const DecodedLayer &L = layers.at(layerIdx);
        // マット無し経路のみ事前スキップ (Stage3 とビット同一)。マット有り経路は
        // インデックス整合のため 1:1 構築し、スキップ判定は composite() 内部に委ねる。
        if (!hasMatte && (L.isNullObject || L.rgb.isNull() || L.opacity <= 0.001))
            continue;  // CPU 経路と同じスキップ条件
        const clipgeom::ClipTransform t = effectiveTransforms.isEmpty()
            ? transformForLayer(L)
            : effectiveTransforms.value(layerIdx, transformForLayer(L));
        GpuLayerInput in;
        in.image = L.rgb;
        in.colorMeta = L.colorMeta;
        in.desc.sourceTrack        = L.sourceTrack;
        in.desc.srcSize            = L.rgb.size();
        in.desc.opacity            = L.opacity;
        in.desc.videoScale         = t.videoScale;
        in.desc.videoDx            = t.videoDx;
        in.desc.videoDy            = t.videoDy;
        in.desc.rotation2DDegrees  = t.rotationDeg;
        in.desc.visible            = !L.isNullObject;
        in.desc.matteSourceIndex   = -1;  // 既定 matte-free; マット有り経路で後段解決
        // TrackMatteType ordinal == gpucomposite::MatteType ordinal
        // (0=None,1=Alpha,2=AlphaInverted,3=Luma/Luminance,4=LumaInverted)。
        // マット無し経路では常に None (ビット同一性のため明示固定)。
        in.desc.matteType = hasMatte
            ? static_cast<gpucomposite::MatteType>(static_cast<int>(L.matteType))
            : gpucomposite::MatteType::None;
        inputs.append(in);
    }
    if (inputs.size() < 2)
        return QImage();  // スキップ後に多トラック条件を満たさない → CPU 経路

    // STAGE4B: マット有り経路のみ、各レイヤーの matteSourceClipId を inputs ベクトル
    // 内のインデックスへ解決する。マット時は事前スキップ無しで inputs は order と 1:1
    // (V1 先頭昇順) なので、i 番目の input は layers.at(order.at(i)) に対応する。
    // clipId は trackMatteClipKey(sourceTrack, sourceClipIndex)。sourceClipIndex は
    // m_sequence[sequenceIdx] から取得 (範囲ガード)。解決規則は export 経路
    // (TimelineFrameRenderer) と同一: srcIdx>0 && srcIdx!=i のみ採用。
    if (hasMatte) {
        clipstack::resolveLiveMatteSources(
            inputs.size(),
            [&](int i) -> QString {  // clipIdOf
                const DecodedLayer &L = layers.at(order.at(i));
                const int sq = L.sequenceIdx;
                if (sq < 0 || sq >= m_sequence.size())
                    return QString();  // 範囲外 → 解決不能 (map に載らず srcIdx=-1)
                return trackMatteClipKey(L.sourceTrack, m_sequence.at(sq).sourceClipIndex);
            },
            [&](int i) -> QString {  // matteSrcClipIdOf
                return layers.at(order.at(i)).matteSourceClipId;
            },
            [&](int i) -> bool {     // hasMatteOf
                return layers.at(order.at(i)).matteType != TrackMatteType::None;
            },
            [&](int idx, int srcIdx) {  // setMatteSrcIndex
                inputs[idx].desc.matteSourceIndex = srcIdx;
            });
    }

    // GpuLayerCompositor::composite は内部で gpucomposite::paintOrder により
    // sourceTrack 降順 (V1-wins) に並べ替えるので、CPU 側の stable_sort と
    // 同じ V1-frontmost スタッキングになる。空 QImage は GL 失敗のシグナル。
    const bool allRgba64 = std::all_of(
        inputs.cbegin(), inputs.cend(),
        [](const GpuLayerInput& in) {
            return tlrcompose16::isRgba64Format(in.image.format());
        });
    const bool preview16 = hdrexport16::preview16Applicable(
        m_hdr16Export16Enabled, hasMatte, static_cast<int>(inputs.size()), allRgba64);
    const bool matte16 = hdrmatte16::matte16Applicable(
        m_hdr16Matte16Enabled, hasMatte, static_cast<int>(inputs.size()), allRgba64);
    const bool odtEnabled = (preview16 || matte16) && clipodt::enabledFromEnv();
    const bool idtEnabled = (preview16 || matte16) && clipidt::enabledFromEnv();
    const bool gpuIdtEnabled = idtEnabled && !odtEnabled && idtgpu::enabledFromEnv();
    if (preview16) {
        aces::ColorSpace v1OutputSpace = aces::ColorSpace::sRGB;
        if (odtEnabled || idtEnabled) {
            int v1Index = 0;
            for (int i = 1; i < inputs.size(); ++i) {
                if (inputs.at(i).desc.sourceTrack < inputs.at(v1Index).desc.sourceTrack)
                    v1Index = i;
            }
            v1OutputSpace = clipcolor::acesSpaceFor(inputs.at(v1Index).colorMeta);
        }

        // Story2: IDT-only (ODT OFF) で VEDITOR_HDR_IDT_GPU が ON なら、CPU の
        // toUnifiedSpace フルフレーム変換を省き、GPU フラグメントシェーダ
        // (composite16Idt) に per-fragment IDT を行わせる。outSpace は
        // composite16Idt が内部で V1 (最小 sourceTrack) から導出し v1OutputSpace と
        // 一致する。GL 失敗時は下の既存 CPU conv 経路へフォールスルー。
        // ODT ON 時はこの分岐を踏まず従来の toLinearWorking+applyOdt16 を維持。
        if (gpuIdtEnabled) {
            QImage outIdt = m_gpuCompositor->composite16Idt(inputs, canvas);
            if (!outIdt.isNull() && outIdt.size() == canvas) {
                const QImage out8 = hdrcomposite::to8bit(outIdt);
                if (!out8.isNull() && out8.size() == canvas)
                    return out8;
            }
        }

        const QVector<GpuLayerInput>* composite16Inputs = &inputs;
        QVector<GpuLayerInput> conv;
        if (odtEnabled || idtEnabled) {
            conv = inputs;
            for (int i = 0; i < conv.size(); ++i) {
                if (odtEnabled) {
                    conv[i].image = clipcolor::toLinearWorking(inputs.at(i).image,
                                                               inputs.at(i).colorMeta);
                } else {
                    conv[i].image = clipcolor::toUnifiedSpace(inputs.at(i).image,
                                                              inputs.at(i).colorMeta,
                                                              v1OutputSpace);
                }
            }
            composite16Inputs = &conv;
        }

        QImage out16 = m_gpuCompositor->composite16(*composite16Inputs, canvas);
        if (!out16.isNull() && out16.size() == canvas) {
            if (odtEnabled) {
                out16 = clipodt::applyOdt16(
                    out16, clipodt::OdtParams{v1OutputSpace, true});
            }
            const QImage out8 = hdrcomposite::to8bit(out16);
            if (!out8.isNull() && out8.size() == canvas) {
                if (odtEnabled)
                    m_lastFrameOdtApplied = true;
                return out8;
            }
        }
    }
    if (matte16) {
        aces::ColorSpace v1OutputSpace = aces::ColorSpace::sRGB;
        if (odtEnabled || idtEnabled) {
            int v1Index = 0;
            for (int i = 1; i < inputs.size(); ++i) {
                if (inputs.at(i).desc.sourceTrack < inputs.at(v1Index).desc.sourceTrack)
                    v1Index = i;
            }
            v1OutputSpace = clipcolor::acesSpaceFor(inputs.at(v1Index).colorMeta);
        }

        // Stage9b: IDT-only matte preview can skip CPU toUnifiedSpace by using
        // per-fragment IDT on both the matte'd source and the matte source before
        // luma extraction. ODT ON is excluded to avoid double-application.
        if (gpuIdtEnabled) {
            QImage out = m_gpuCompositor->composite16IdtMatte(inputs, canvas);
            if (!out.isNull() && out.size() == canvas) {
                const QImage out8 = hdrcomposite::to8bit(out);
                if (!out8.isNull() && out8.size() == canvas)
                    return out8;
            }
        }

        QVector<GpuLayerInput> conv = inputs;
        for (int i = 0; i < conv.size(); ++i) {
            if (odtEnabled) {
                conv[i].image = clipcolor::toLinearWorking(inputs.at(i).image,
                                                           inputs.at(i).colorMeta);
            } else if (idtEnabled) {
                conv[i].image = clipcolor::toUnifiedSpace(inputs.at(i).image,
                                                          inputs.at(i).colorMeta,
                                                          v1OutputSpace);
            }
        }

        if (odtEnabled) {
            QSet<int> encoded;
            for (int i = 0; i < conv.size(); ++i) {
                const gpucomposite::MatteType mt = conv.at(i).desc.matteType;
                const bool usesLuma =
                    mt == gpucomposite::MatteType::Luminance ||
                    mt == gpucomposite::MatteType::LuminanceInverted;
                const int k = conv.at(i).desc.matteSourceIndex;
                if (usesLuma && k >= 0 && k < conv.size() && !encoded.contains(k)) {
                    conv[k].image = clipodt::applyOdt16(
                        conv.at(k).image,
                        clipodt::OdtParams{v1OutputSpace, false});
                    encoded.insert(k);
                }
            }
        }

        QImage out16 = m_gpuCompositor->composite16Matte(conv, canvas);
        if (!out16.isNull() && out16.size() == canvas) {
            if (odtEnabled) {
                out16 = clipodt::applyOdt16(
                    out16, clipodt::OdtParams{v1OutputSpace, true});
            }
            const QImage out8 = hdrcomposite::to8bit(out16);
            if (!out8.isNull() && out8.size() == canvas) {
                if (odtEnabled)
                    m_lastFrameOdtApplied = true;
                return out8;
            }
        }
    }
    QImage out = m_gpuCompositor->composite(inputs, canvas);
    if (out.isNull() || out.size() != canvas)
        return QImage();  // 合成失敗 → CPU フォールバック
    return out;
}

// decodePoolFrame is decodeNextFrame's V2+ twin: same FFmpeg loop logic but
// runs against a TrackDecoder* instead of the legacy m_formatCtx/m_codecCtx
// pair. It does NOT call displayFrame — the compositor in handlePlaybackTick
// owns the display step. On success the pool decoder's lastFrameRgb /
// currentPositionUs / firstFrameDecoded are updated; on failure (EOF) the
// caller falls back to the previous lastFrameRgb so the overlay stays sticky
// instead of going black at clip ends.
bool VideoPlayer::decodePoolFrame(TrackDecoder *d, bool ensureRgb)
{
    if (!d || !d->formatCtx || !d->codecCtx || !d->packet || !d->frame)
        return false;

    d->conversionFailed = false;
    const auto receiveFrame = [d, ensureRgb]() -> bool {
        // avcodec_receive_frame doesn't always reset the frame before
        // writing — leftover side-data buffers from a prior frame can
        // leak the HW-frame ref it overwrites. Explicit unref makes the
        // contract symmetric with av_read_frame / av_packet_unref.
        av_frame_unref(d->frame);
        const int receiveResult = avcodec_receive_frame(d->codecCtx, d->frame);
        if (receiveResult != 0)
            return false;

        // Compute file-local position in microseconds. We do NOT commit
        // it to d->currentPositionUs here — see the bottom of the lambda.
        // The commit is gated on sws_scale success so any failure path
        // between here and there leaves currentPositionUs at its pre-call
        // value; otherwise a HW-transfer or sws_scale hiccup advances the
        // anchor past the real frame and harvest's drift gate stops being
        // able to detect that the decoder is stuck.
        AVStream *stream = d->formatCtx->streams[d->videoStreamIndex];
        const int64_t bestEffortTimestamp =
            (d->frame->best_effort_timestamp != AV_NOPTS_VALUE)
                ? d->frame->best_effort_timestamp
                : d->frame->pts;
        int64_t positionUs = d->currentPositionUs;
        if (bestEffortTimestamp != AV_NOPTS_VALUE) {
            int64_t ts = bestEffortTimestamp;
            if (stream->start_time != AV_NOPTS_VALUE)
                ts -= stream->start_time;
            positionUs = av_rescale_q(ts, stream->time_base, AV_TIME_BASE_Q);
        } else if (d->frameDurationUs > 0) {
            positionUs += d->frameDurationUs;
        }
        positionUs = qMax<int64_t>(0, positionUs);
        if (d->durationUs > 0)
            positionUs = qMin(positionUs, d->durationUs);

        // Fast path for catch-up intermediates: the caller has told us
        // this frame won't be displayed, so just advance the position
        // anchor and skip the HW->SW transfer (~5-8 ms) and sws_scale
        // (~3-5 ms). The decoder state is now at this PTS; the next
        // receive_frame produces the next frame as usual.
        if (!ensureRgb) {
            d->currentPositionUs = positionUs;
            d->firstFrameDecoded = true;
            return true;
        }

        // HW->SW transfer if the decoder is on D3D11VA.
        // A conversion error must not turn into a sticky EOF frame.
        d->conversionFailed = true;
        AVFrame *displayable = d->frame;
        if (d->hwPixFmt != AV_PIX_FMT_NONE && d->frame->format == d->hwPixFmt) {
            if (!d->swFrame)
                return false;
            av_frame_unref(d->swFrame);
            if (av_hwframe_transfer_data(d->swFrame, d->frame, 0) < 0) {
                qWarning() << "decodePoolFrame: av_hwframe_transfer_data failed";
                return false;
            }
            d->swFrame->pts = d->frame->pts;
            d->swFrame->best_effort_timestamp = d->frame->best_effort_timestamp;
            displayable = d->swFrame;
        }

        if (!displayable || displayable->width <= 0 || displayable->height <= 0)
            return false;

        // HDR Stage4: RGBA64 container only — transfer curve is NOT tone-mapped here (F1).
        const bool wantHdr = d->wantRgba64Overlay;
        const bool hasAlpha = pixelFormatHasAlpha(
            static_cast<AVPixelFormat>(displayable->format));
        const AVPixelFormat dstPixFmt = wantHdr ? AV_PIX_FMT_RGBA64LE
            : hasAlpha ? AV_PIX_FMT_RGBA : AV_PIX_FMT_RGB24;
        const int proxy = playbackProxyDivisor();
        const int dstW = qMax(2, displayable->width  / proxy);
        const int dstH = qMax(2, displayable->height / proxy);

        const QImage image = d->swsBuffer.scaleFrameToQImagePadded(
            d->swsCtx, displayable, QSize(dstW, dstH), dstPixFmt);
        if (image.isNull())
            return false;
        d->conversionFailed = false;

        // Commit position + frame only after the full pipeline succeeded.
        d->currentPositionUs = positionUs;
        d->lastFrameRgb = image;
        d->firstFrameDecoded = true;
        return true;
    };

    if (receiveFrame())
        return true;

    while (!d->conversionFailed && av_read_frame(d->formatCtx, d->packet) >= 0) {
        if (d->packet->stream_index != d->videoStreamIndex) {
            av_packet_unref(d->packet);
            continue;
        }
        const int sendResult = avcodec_send_packet(d->codecCtx, d->packet);
        av_packet_unref(d->packet);
        if (sendResult < 0)
            continue;
        if (receiveFrame())
            return true;
    }

    if (!d->conversionFailed && avcodec_send_packet(d->codecCtx, nullptr) >= 0 && receiveFrame())
        return true;

    return false;
}

// Parallelizable decode-only step (Phase 1e Sprint US-3). Touches ONLY the
// per-decoder TrackDecoder state, so multiple instances may run on QtConcurrent
// worker threads when threadedPool gate is on (default) + 2+ overlays are active.
//
// Threading contract for callers:
//   - FFmpeg per-context calls (av_seek_frame, avcodec_send_packet/receive_frame,
//     av_hwframe_transfer_data, sws_scale, sws_getCachedContext) are thread-safe
//     when each thread uses its own AVFormatContext / AVCodecContext / SwsContext
//     — which is the case here because TrackDecoder owns those contexts privately.
//   - The shared D3D11 device context (m_sharedPoolHwDeviceCtx) is created at
//     decoder open and read-only thereafter; FFmpeg's d3d11va hwaccel sets
//     D3D11_CREATE_DEVICE_VIDEO_SUPPORT so multi-threaded video-context access
//     is officially supported.
//   - If hw_device_ctx ever becomes mutable from this hot path, revisit the
//     parallel contract.
bool VideoPlayer::runOverlayDecodeForDecoder(TrackDecoder *d,
                                              qint64 expectedFileLocalUs,
                                              qint64 clipInUs,
                                              qint64 clipOutUs,
                                              bool reverseSourceOrder)
{
    if (!d)
        return false;

    const int64_t halfFrame = qMax<int64_t>(1, d->frameDurationUs / 2);
    const auto originalPosition = d->currentPositionUs;
    const int64_t drift = expectedFileLocalUs - d->currentPositionUs;

    // Case B: large drift (rewind / non-1x speed mismatch / post-seek). Re-seek.
    if (reverseSourceOrder
        || (d->firstFrameDecoded
            && (drift < -halfFrame * 2
                || drift > d->frameDurationUs * 4))) {
        const int64_t targetUs = qBound<qint64>(clipInUs, expectedFileLocalUs, clipOutUs);
        av_seek_frame(d->formatCtx, -1, targetUs, AVSEEK_FLAG_BACKWARD);
        avcodec_flush_buffers(d->codecCtx);
        d->currentPositionUs = targetUs;
    }

    // Catch-up loop. Intermediate frames skip HW transfer + sws_scale
    // because they're not displayed; only the frame that lands at/past
    // the target needs RGB. This roughly halves overlay decode wall
    // time when V2 is more than 1 frame behind the playhead.
    int catchupCap = d->firstFrameDecoded ? 4 : 8;
    bool ok = false;
    while (catchupCap-- > 0) {
        const bool nearTarget = (d->currentPositionUs + halfFrame * 2 >= expectedFileLocalUs);
        const bool wantRgb = nearTarget || (catchupCap == 0);
        ok = decodePoolFrame(d, wantRgb);
        if (!ok)
            break;
        if (d->currentPositionUs + halfFrame >= expectedFileLocalUs) {
            if (!wantRgb) {
                // We landed at target with a no-RGB decode; one more
                // pass to refresh d->lastFrameRgb for display.
                ok = decodePoolFrame(d, true);
            }
            break;
        }
    }
    if (d->conversionFailed) {
        d->currentPositionUs = originalPosition;
        d->firstFrameDecoded = false;
        d->lastFrameRgb = {};
        return false;
    }
    return ok;
}

// Main-thread finalize: builds DecodedLayer fields from the decoder, falling
// back to m_evictionGracePool when the decoder produced nothing. Walks the
// grace pool, which is main-thread state — must NOT run from a worker.
bool VideoPlayer::finalizeOverlayFromDecoder(const PlaybackEntry &e, int seqIdx,
                                              TrackDecoder *d, bool decodedOk,
                                              DecodedLayer *out) const
{
    if (!out || !d || d->conversionFailed)
        return false;

    QSize sourceSize;
    if (!d->lastFrameRgb.isNull()) {
        out->rgb     = d->lastFrameRgb;
        out->isFresh = decodedOk;
        if (d->codecCtx && d->codecCtx->width > 0 && d->codecCtx->height > 0)
            sourceSize = QSize(d->codecCtx->width, d->codecCtx->height);
    } else {
        // Fresh decoder with no successful decode yet — try the eviction
        // grace pool for the same identity. Match the TrackKey contract
        // exactly: sourceTrack + sourceClipIndex + qRound64(clipIn*1000)
        // + filePath. Using qFuzzyCompare on raw doubles here would
        // re-introduce the hash/equality skew that breaks QHash's contract.
        const qint64 eClipMs = qRound64(e.clipIn * 1000.0);
        for (TrackDecoder *g : m_evictionGracePool) {
            if (!g)
                continue;
            if (g->sourceTrack == e.sourceTrack
                && g->sourceClipIndex == e.sourceClipIndex
                && qRound64(g->clipIn * 1000.0) == eClipMs
                && g->filePath == e.filePath
                && !g->lastFrameRgb.isNull()) {
                out->rgb     = g->lastFrameRgb;
                out->isFresh = false;
                if (g->codecCtx && g->codecCtx->width > 0 && g->codecCtx->height > 0)
                    sourceSize = QSize(g->codecCtx->width, g->codecCtx->height);
                break;
            }
        }
        if (out->rgb.isNull())
            return false;
    }

    if (sourceSize.width() <= 0 || sourceSize.height() <= 0)
        sourceSize = out->rgb.size();
    const Timeline *previewTimeline = this->previewTimeline();
    if (seqIdx >= 0 && seqIdx < m_sequence.size()) {
        const double sourceSec =
            static_cast<double>(entryLocalPositionUs(seqIdx, m_timelinePositionUs))
            / AV_TIME_BASE;
        out->rgb = preparePreviewClipFrame(
            out->rgb, e, seqIdx, sourceSec, sourceSize,
            m_timelinePositionUs);
    }

    out->colorMeta          = e.colorMeta;
    applyLayerMotionOpacity(previewTimeline, e, m_timelinePositionUs, e.opacity, out);
    populateLayerMetadata(previewTimeline, e, seqIdx, out);
    return true;
}

bool VideoPlayer::harvestOverlayLayer(const PlaybackEntry &e, int seqIdx, DecodedLayer *out)
{
    if (!out)
        return false;

    if (!m_transitionNeighbourForTest.isNull()) {
        out->rgb = m_transitionNeighbourForTest;
        return true;
    }

    if (e.leadInType != TransitionType::None || e.trailOutType != TransitionType::None) {
        const QImage still = tlrender::readTransitionStillFrame(e.filePath);
        if (!still.isNull()) {
            const double sourceSec =
                static_cast<double>(entryLocalPositionUs(seqIdx, m_timelinePositionUs))
                / AV_TIME_BASE;
            out->rgb = preparePreviewClipFrame(
                still, e, seqIdx, sourceSec, still.size(), m_timelinePositionUs);
            out->colorMeta = e.colorMeta;
            applyLayerMotionOpacity(previewTimeline(), e, m_timelinePositionUs, e.opacity, out);
            populateLayerMetadata(previewTimeline(), e, seqIdx, out);
            return true;
        }
    }

    TrackDecoder *d = acquireDecoderForClip(e);
    if (!d)
        return false;

    const Timeline *previewTimeline = this->previewTimeline();
    const int64_t expectedFileLocalUs = decodableSourcePositionUs(
        previewTimeline, e, m_timelinePositionUs,
        entryLocalPositionUs(seqIdx, m_timelinePositionUs),
        d->frameDurationUs, &m_reverseStates);
    const int64_t halfFrame = qMax<int64_t>(d->frameDurationUs / 2, 1);
    const bool reversed = playbackEntryIsReversed(
        previewTimeline, e, &m_reverseStates);
    bool ok = true;
    // Phase 1e Win #6: skip catch-up entirely when a worker prefetch already
    // brought the decoder current. Without this, the parallel-path optimization
    // would still re-enter the decode loop on the main thread and decode an
    // extra frame past the playhead. firstFrameDecoded gates against fresh
    // decoders that have no usable lastFrameRgb yet.
    if (!reversed && d->firstFrameDecoded
        && !d->lastFrameRgb.isNull()
        && d->currentPositionUs + halfFrame >= expectedFileLocalUs) {
        // Already current — no decode needed; just finalize.
    } else {
        const int64_t clipInUs  = static_cast<int64_t>(e.clipIn  * AV_TIME_BASE);
        const int64_t clipOutUs = static_cast<int64_t>(e.clipOut * AV_TIME_BASE);
        const auto previousStage = m_perfTick.stage;
        changePerfStage(PerfStage::Decode);
        ok = runOverlayDecodeForDecoder(
            d, expectedFileLocalUs, clipInUs, clipOutUs, reversed);
        changePerfStage(previousStage);
    }
    const bool finalized = finalizeOverlayFromDecoder(e, seqIdx, d, ok, out);
    if (finalized)
        out->colorMeta = e.colorMeta;
    return finalized;
}

bool VideoPlayer::hasOverlayActive(const QVector<int> &activeIdxs) const
{
    for (int idx : activeIdxs) {
        if (idx >= 0 && idx < m_sequence.size() && m_sequence[idx].sourceTrack > 0)
            return true;
    }
    return false;
}

// V3 sprint — Timeline で V2/V3 clip を選択したときに preview drag handle が
// 編集する layer を切り替える。再生 source の m_activeEntry には触れない。
void VideoPlayer::setEditTargetByClip(int sourceTrack, int sourceClipIndex)
{
    const int oldTarget = m_editTargetEntry;

    // Push transform to GLPreview whenever edit target changes (paused or not).
    auto pushTransform = [&]() {
        const bool hasExplicitTarget = (m_editTargetEntry >= 0
                                         && m_editTargetEntry < m_sequence.size());
        const int displayIdx = hasExplicitTarget
                               ? m_editTargetEntry
                               : m_activeEntry;
        if (displayIdx >= 0 && displayIdx < m_sequence.size() && m_glPreview) {
            const auto &targetE = m_sequence[displayIdx];
            m_glPreview->setVideoSourceTransform(targetE.videoScale,
                                                  targetE.videoDx,
                                                  targetE.videoDy);
            // V3 sprint NIT — arm handle gate ONLY for explicit Timeline-driven
            // selection (m_editTargetEntry >= 0). Active-entry fallback keeps
            // the legacy "click preview to arm" UX for V1 so handles don't
            // appear unprompted on project load.
            if (hasExplicitTarget) {
                m_glPreview->setVideoTransformSelected(true);
            }
        } else if (m_glPreview) {
            // No valid index at all — clear the gate so stale handles vanish.
            m_glPreview->setVideoTransformSelected(false);
        }
    };

    if (sourceTrack < 0 || sourceClipIndex < 0) {
        m_editTargetEntry = -1;
        if (oldTarget != m_editTargetEntry) {
            qInfo() << "[edit-target] cleared (was seq=" << oldTarget << ")";
            pushTransform();
        }
        return;
    }
    for (int i = 0; i < m_sequence.size(); ++i) {
        const auto &e = m_sequence[i];
        if (e.sourceTrack == sourceTrack && e.sourceClipIndex == sourceClipIndex) {
            m_editTargetEntry = i;
            if (oldTarget != m_editTargetEntry) {
                qInfo() << "[edit-target] set seq=" << i
                        << "track=" << sourceTrack
                        << "clip=" << sourceClipIndex
                        << "(was seq=" << oldTarget << ")";
                pushTransform();
            }
            return;
        }
    }
    // No matching entry — fall back to follow active.
    m_editTargetEntry = -1;
    if (oldTarget != m_editTargetEntry) {
        qInfo() << "[edit-target] no match for track=" << sourceTrack
                << "clip=" << sourceClipIndex << "(was seq=" << oldTarget << ")";
        pushTransform();
    }
}
