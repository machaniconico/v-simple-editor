#pragma once

#include <QStringList>
#include <QWidget>
#include <QPointer>
#include <QLabel>
#include <QImage>
#include <QColor>
#include "playback/PlaybackSwsBuffer.h"
#include "playback/PlaybackPerfPolicy.h"
#include <QPushButton>
#include <QSlider>
#include <QTimer>
#include <QElapsedTimer>
#include <QHBoxLayout>
#include <QVBoxLayout>
#include "AudioMixer.h"
#include "ClipGeometry.h"  // US-910: clipgeom::ClipTransform in ParentAdmissionRecord
#include "SpeedRampData.h"
#include <QVector>
#include <QHash>
#include <QRectF>
#include <functional>
#include <list>
#include "VideoEffect.h"
#include "PlaybackTypes.h"
#include "color/ClipColor.h"
#include "MaskSystem.h"  // STAGE4B: TrackMatteType for DecodedLayer matte fields
#include "TextManager.h"
#include "DecoderSlotManager.h"
#include "AcesColor.h"  // AR-2: ACES シーンリファード色管理パイプライン (SSOT は MainWindow)
#include "ExposureAids.h"  // EXP-AID: 露出/フォーカス確認エイド (プレビュー表示専用)
#include "SafeZone.h"      // SAFE-ZONE: SNS セーフゾーンオーバーレイ (プレビュー表示専用)
#include "OnionSkin.h"     // ONION-SKIN: 前後フレーム半透明オーバーレイ (プレビュー表示専用)
#include "StillCompare.h"  // STILLS-WIPE: 保存スチル比較 (プレビュー表示専用)
#include "playback/PlaybackDeadlineScheduler.h"
#include "playback/V1DecodePrefetcher.h"
#include "playback/PlaybackStatsTracker.h"
#include "playback/AvSyncController.h"
#include "playback/CompositeFrameCache.h"     // ADAPTIVE-1: 合成フレーム LRU キャッシュ
#include "playback/PlaybackQualityPolicy.h"   // ADAPTIVE-1: 再生品質ヒステリシスポリシー
#include "playback/GpuLayerCompositor.h"      // STAGE3-GPU: マルチトラック GPU 合成 (既定 OFF)
#include <memory>                             // STAGE3-GPU: m_gpuCompositor 遅延生成用

// Identifies a per-clip decoder in the V2+ pool. Keyed on
// (filePath, clipInMs, sourceTrack, sourceClipIndex) so:
//   - the key stays stable across Timeline::sequenceChanged re-emits;
//   - importing the same file with the same trim onto the same track
//     twice does NOT collide (each ClipInfo carries its own
//     sourceClipIndex, so two distinct clips own two distinct decoders
//     instead of stealing each other's slot);
//   - clipIn is quantized to 1ms (qint64) so operator== and qHash use
//     IDENTICAL bucketing — qFuzzyCompare on raw doubles can compare
//     equal while int(x*1000) hashes to neighbouring buckets, which
//     would silently break QHash's contract.
// The pool holds whatever entry is NOT m_activeEntry. The active entry
// (typically V1, but V2 in V2-earlier scenarios) stays on the legacy
// single-decoder path (m_formatCtx/m_codecCtx); every other active
// entry — V1 included when V2 owns the legacy decoder — comes from
// the pool so V1-wins paint order can layer it on top.
struct TrackKey {
    QString filePath;
    qint64 clipInMs = 0;        // qRound64(clipIn * 1000.0) — 1ms precision
    int sourceTrack = 0;
    int sourceClipIndex = -1;   // disambiguates same file+trim+track on different clips
    bool operator==(const TrackKey &other) const noexcept
    {
        return sourceTrack == other.sourceTrack
            && sourceClipIndex == other.sourceClipIndex
            && clipInMs == other.clipInMs
            && filePath == other.filePath;
    }
};

inline uint qHash(const TrackKey &k, uint seed = 0) noexcept
{
    return qHash(k.filePath, seed)
         ^ qHash(k.sourceTrack, seed + 0x9e3779b9u)
         ^ qHash(k.clipInMs, seed + 0x517cc1b7u)
         ^ qHash(k.sourceClipIndex, seed + 0x85ebca6bu);
}

struct ReversePlaybackKey {
    TrackKey trackKey;
    qint64 timelineStartUs = 0;
    bool operator==(const ReversePlaybackKey &other) const noexcept
    {
        return trackKey == other.trackKey
            && timelineStartUs == other.timelineStartUs;
    }
};

inline uint qHash(const ReversePlaybackKey &k, uint seed = 0) noexcept
{
    return qHash(k.trackKey, seed)
         ^ qHash(k.timelineStartUs, seed + 0x27d4eb2du);
}

class Timeline;
class GLPreview;
class QResizeEvent;
struct ClipInfo;

namespace videopreview {
const ClipInfo *clipForPlaybackEntry(const Timeline *timeline, const PlaybackEntry &entry);
// The GL preview implements only a small effect subset. If an enabled stack
// contains anything outside that subset (or a timed effect), the complete
// ordered stack must run on the clip before mask/transform/composition.
bool stackRequiresClipLocalCpu(const QVector<VideoEffect> &effects,
                               bool gpuAvailable = true);
// Canvas-level transient preview may only apply stacks that are NOT defined to
// run clip-locally. During sequence playback a clip-local stack is either
// already baked per clip (clipFxHandledPerClip) or belongs to a clip that is
// not visible at the current time, so applying it to the composited canvas
// would leak FX onto sibling tracks. Single-file playback keeps the legacy
// canvas semantics.
bool shouldApplyCanvasPreviewStack(const QVector<VideoEffect> &evaluated,
                                   bool gpuAvailable,
                                   bool clipFxHandledPerClip,
                                   bool sequencePlayback);
// Pure clip-local preview seam used before layer transform/composition. It is
// public so headless parity tests can exercise the production VideoPlayer
// ordering without constructing QWidget/QApplication state.
QImage prepareEchoClipForComposite(
    const QImage &source, const ClipInfo &clip, double clipLocalSeconds,
    double sourceSeconds,
    const std::function<QImage(double, double)> &frameProvider,
    const QVector<Mask> &masks);
// US-2203: V1's layer stabilized for a CPU composite with other layers: `entry`'s
// stabilizer keys at `sourceUs` (source time), dx / dy in pixels of
// `entry.stabilizerSourceSize`, through stabwarp::applyForExport.
QImage warpV1LayerForPreview(const QImage &v1, const PlaybackEntry &entry, qint64 sourceUs);
}

extern "C" {
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libavutil/hwcontext.h>
#include <libavutil/pixdesc.h>
#include <libswscale/swscale.h>
}

void setPlaybackProxyDivisorPreference(int div);

class VideoPlayer : public QWidget
{
    Q_OBJECT

public:
    // Multi-track decoder slot ceiling. The LRU manager (DecoderSlotManager)
    // evicts the slot whose clip is furthest from the playhead when this is
    // exceeded; V1 (track 0) is protected so the main video never gets bumped.
    static constexpr int MAX_ACTIVE_DECODERS = 4;

    struct SeekPerfSample {
        quint64 requestId = 0;
        bool precise = false, timeline = false, fileSwitch = false, eofRetry = false;
        bool interopUsed = false;
        qint64 requestedUs = -1, sourceUs = -1, decodedUs = AV_NOPTS_VALUE;
        QString result = QStringLiteral("failed"), route = QStringLiteral("none");
        int seekCalls = 0, frames = 0, transfers = 0, conversions = 0;
        // Negative denotes a stage that was never entered.
        qint64 seekNs = -1, decodeNs = -1, imageNs = -1, displayNs = -1, totalNs = -1;
        quint64 generation = 0;
        qint64 ingressNs = -1, returnedNs = -1, dispatchNs = -1;
        qint64 keyEnqueueNs = -1, keySubmitNs = -1, finalEnqueueNs = -1, finalSubmitNs = -1;
        qint64 warmNs = -1;
        int warmTransfers = 0, failureCode = 0;
        QString failureOperation;
    };
    SeekPerfSample lastSeekPerf() const { return m_lastSeekPerf; }
    QImage currentPreviewPixels();

    explicit VideoPlayer(QWidget *parent = nullptr);
    ~VideoPlayer();

    void loadFile(const QString &filePath);
    void reloadGpuCompositeSettings();
    // Replace the active playback schedule with a multi-clip sequence. When
    // non-empty, seek/playback are interpreted in timeline-space and files are
    // switched automatically at clip boundaries. Empty argument falls back to
    // single-file mode (current loaded file is left intact).
    void setSequence(const QVector<PlaybackEntry> &entries,
                     const QVector<bool> &reversedFlags = {});
    // Parallel speed-ramp array for the video sequence. Must be called
    // after setSequence with the same index alignment. Identity ramps are
    // the default so callers may omit this call for non-ramped sequences.
    void setSpeedRamps(const QVector<speedramp::SpeedRamp> &ramps);
    // Wave 40 (S0-2 (b)): instantaneous effective source-per-timeline speed of
    // `entryIdx` at `timelineUs`, combining uniform entry speed and SpeedRamp
    // clamped to [SpeedRamp::kMinSpeed, SpeedRamp::kMaxSpeed].
    double effectiveClipSourceSpeedAt(int entryIdx, int64_t timelineUs) const;
    // Audio-side schedule routed to AudioMixer. The mixer owns its own
    // FFmpeg decoder pool + ring buffers and mixes every active entry into
    // a single QAudioSink output, so unlinked J-cut/L-cut clips and stacked
    // A2/A3/... tracks all sound simultaneously.
    void setAudioSequence(const QVector<PlaybackEntry> &entries,
                          const QVector<bool> &reversedFlags = {});
    bool gpuCompositeEnabled() { ensureGpuCompositeFlag(); return m_gpuCompositeEnabled; }
    bool hdr16LiveCompositeEnabled() {
        return gpuCompositeEnabled() && m_hdr16OverlayEnabled && m_hdr16Export16Enabled;
    }
    AudioMixer *audioMixer() { return m_mixer; }
    void setMuted(bool muted);
    bool isMuted() const { return m_muted; }
    void setCanvasSize(int width, int height);
    void setProjectOutputSize(const QSize &size);
    QSize projectOutputSize() const { return m_projectOutputSize; }
    void setColorCorrection(const ColorCorrection &cc);
    // AR-2: ACES シーンリファード色管理。MainWindow の SSOT (m_acesPipeline) を
    // プレビューへ反映する。enabled=true のときのみ displayFrame の最終合成結果へ
    // aces::applyPipelineToImage を適用し、enabled=false なら一切呼ばず従来出力と
    // ビット同一を維持する (回帰ゼロ)。セット時に表示中フレームを即再描画する。
    void setAcesPipeline(const aces::AcesPipeline &pipeline);
    // EXP-AID: 露出/フォーカス確認エイド (フォルスカラー / ゼブラ / フォーカスピーキング)。
    // これは「画面確認専用」のオーバーレイで、displayFrame が GL / ラベルへ渡す直前に
    // 表示用 QImage の一時コピーへのみ適用する。m_currentFrameImage・frameComposited
    // のペイロード・合成キャッシュ (cachePreviewComposite) には素のフレームが入るので
    // 汚染しない。書き出し (renderFrameAt / TimelineFrameRenderer / RenderQueue /
    // Exporter) には一切関与せず、エイドは書き出し画には焼き込まれない。
    // mode == None (既定) のときは一切呼ばず従来パスとビット同一。set 時に表示中
    // フレームを即再描画する。
    void setExposureAidMode(exposureaid::AidMode mode);
    void setExposureAidConfig(const exposureaid::AidConfig &cfg);
    void setSafeZonePlatform(safezone::Platform p);  // SAFE-ZONE
    void setOnionSkinConfig(const onionskin::Config &cfg);
    void setStillCompare(const stillcompare::Config &cfg);
    QImage applyStillCompareForDisplay(const QImage &image,
                                       qint64 displayTimelineUsec,
                                       bool externalPreview = false);
    // US-1106: special composites (roto / matte / time-remap / mesh warp ...)
    // already carry every clip grade and alpha, so GL must not grade them
    // again (baked mode + GL effects bypass). Both entries below go through
    // the same presentation stage as displayFrame. The paused displayFrame
    // pulls the composite from the provider; displaySpecialComposite pushes
    // one (refreshSpecialClipPreview / applyStillCompareConfig). The baked
    // state ends at the next ordinary displayFrame.
    using SpecialCompositeProvider = std::function<QImage(qint64 timelineUsec)>;
    void setSpecialCompositeProvider(SpecialCompositeProvider provider,
                                     std::function<bool(qint64)> needsCpu = {});
    void displaySpecialComposite(const QImage &frame);
    void setPreviewEffectsPack(float sharpen, float blur, float lens);
    void setPreviewGlow(bool enabled, float threshold, float radius, float intensity);
    void setPreviewBloom(bool enabled, float threshold, float intensity, float spread);
    void setPreviewChromaticAberration(bool enabled, float amount, float radialFalloff);
    void setPreviewLightWrap(bool enabled, float amount, float radius);
    void setPreviewRotation3D(float xDeg, float yDeg, float zDeg,
                              float perspectiveDist);
    onionskin::Config onionSkinConfig() const { return m_onionSkin; }
    // PV-C: プレビュー表示の長辺上限(px)。0=無制限。display専用(書き出し非変更)。
    void setPreviewMaxLongSide(int px);
    int previewMaxLongSide() const { return m_previewMaxLongSide; }
    exposureaid::AidMode exposureAidMode() const { return m_exposureAidMode; }
    safezone::Platform safeZonePlatform() const { return m_safeZonePlatform; }
    // Transient effect stack applied on top of every composed frame (live dialog preview).
    // Empty vector disables the path. Does not mutate timeline state.
    // live=true keeps CPU effects active during playback (committed state).
    // live=false (default) is pause-only — used during dialog editing so
    // heavy per-frame work doesn't stutter slider drags.
    void setPreviewEffects(const QVector<VideoEffect> &effects, bool live = false);
    void setGpuEffectsEnabled(bool enabled);
    bool isGLAccelerated() const { return m_useGL; }
    void setGLAcceleration(bool enabled);

    // Read-only accessor used by MainWindow when retargeting the sequence
    // (proxy generation finished, proxy mode toggled). Wrapping the swap in
    // pause/play stops the mixer and the frame timer from
    // running through the loadFile reset, which previously surfaced as a
    // visible rewind + speed-up when the path resolution changed underneath
    // an active playback.
    bool isPlaying() const { return m_playing; }
    bool hasPendingPlayStart() const;

    // Temporary thumbnail display; the playhead frame and decoder stay untouched.
    void showTimelineSkim(const QImage &image);
    void clearTimelineSkim();

    // Iteration 15 — preview-maximize state. MainWindow listens for
    // previewMaximizeChanged and hides/shows the timeline accordingly.
    bool isPreviewMaximized() const { return m_previewMaximized; }

    // Current playhead in timeline microseconds. MainWindow calls this
    // before refreshPlaybackSequence so it can re-seek the player to the
    // same position once the path resolution settles, instead of relying
    // on setSequence's clamped restoration which drifts back to the head
    // when the new entries trigger a fresh decoder open.
    int64_t timelinePositionUs() const { return m_timelinePositionUs; }
    bool hasActiveSequence() const { return sequenceActive(); }

    // Proxy preview divisor (1 = full, 2 = half, 4 = quarter, 8 = eighth)
    // exposed so the proxy settings dialog (opened from the seekbar-left
    // button) can read and update it without touching VideoPlayer's
    // internals directly.
    int proxyDivisor() const { return m_proxyDivisor; }
    void setProxyDivisor(int divisor);
    void applyPlaybackQualityChanged();
    void setScopesVisible(bool visible);
    GLPreview *glPreview() const { return m_glPreview; }
    // Phase 1e — returns the ID3D11Device* the FFmpeg HW context owns so
    // GLPreview can hand it to wglDXOpenDeviceNV. nullptr when no D3D11VA
    // device is currently active. Opaque void* keeps d3d11.h out of headers.
    void *sharedD3D11Device() const noexcept;

    struct HdrInfo {
        bool isHdr = false;
        AVColorPrimaries primaries = AVCOL_PRI_UNSPECIFIED;
        AVColorTransferCharacteristic trc = AVCOL_TRC_UNSPECIFIED;
        AVColorSpace colorspace = AVCOL_SPC_UNSPECIFIED;
        int bitDepth = 8;
    };
    const HdrInfo &hdrInfo() const { return m_hdrInfo; }
    bool isHdrSource() const { return m_hdrInfo.isHdr; }
    // Text tool mode — flips the preview cursor to Qt::IBeamCursor and
    // enables the drag-to-rect capture inside GLPreview. When a drag
    // finishes, GLPreview emits textRectRequested (re-emitted here) with
    // the normalized 0.0–1.0 rect in widget-relative coordinates.
    void setTextToolActive(bool active);
    // Clear the persisted text-tool marquee drawn on the preview. Call
    // after the user commits text so the marquee disappears.
    void clearTextToolRect();
    // Forward the in-place text style (font + color) to GLPreview so the
    // live-typed text matches what will be committed via applyTextToolOverlay.
    void setTextToolStyle(const QFont &font, const QColor &color);
    // US-T39 snap-to-frame strength passthrough.
    void setSnapStrength(double pixels);
    // Rebuild the hit list GLPreview uses for click-to-edit on existing
    // rendered overlays. MainWindow calls this after every setTextOverlays.
    void refreshTextOverlayHits();
    // Query / force-commit the preview's in-place edit session. Used by
    // MainWindow's 適用 button to pull the text typed directly on the
    // preview (instead of reading a stale QLineEdit value).
    bool isTextToolEditing() const;
    QString currentTextToolInputText() const;
    void commitCurrentTextToolEdit();
    // Replace the set of text overlays composited on top of the video
    // during displayFrame. MainWindow rebuilds and pushes this list after
    // every text-tool commit so the preview picks up the new overlay.
    void setTextOverlays(const QVector<EnhancedTextOverlay> &overlays);
    // Hide overlay `index` during compose so its committed render doesn't
    // show behind the GLPreview inline edit layer (-1 = none). Re-composes
    // the cached source frame so the change is visible while paused.
    void setHiddenTextOverlayIndex(int index);
    // US-WIRE-3: region picker for motion tracking. The user drags a
    // rectangle on the preview; the callback receives the mapped rect
    // in source-frame pixel coordinates.
    void enterRegionPickerMode(std::function<void(QRect)> callback);
    void exitRegionPickerMode();
    bool isRegionPickerActive() const { return m_regionPickerActive; }
    // US-EF-2: Mask Animation drawing. Reuses the same overlay infrastructure
    // as enterRegionPickerMode but the callback receives a normalized
    // QRectF in [0..1] vTexCoord-space — derived by mapping the source-frame
    // pixel rect against the codec's frame size. Suitable for feeding back
    // into ColorGradingPanel::setMaskRect or GLPreview::setMask directly.
    void enterMaskEditMode(std::function<void(QRectF)> callback);
    void exitMaskEditMode();
    void enterWbEyedropperMode(std::function<void(QColor)> callback);
    void exitWbEyedropperMode();
    bool isWbEyedropperActive() const { return m_wbEyedropperActive; }

    // Test-only seam for the PARITY S3 selftest (src/main.cpp
    // runParitySelftest). composeMultiTrackFrame + the DecodedLayer struct
    // are private; this thin public forwarder builds DecodedLayer entries
    // from primitive overlay params and invokes the REAL private
    // composeMultiTrackFrame so the selftest's reference is the genuine
    // authoritative compositor (not a copy) without exposing private types.
    // Production code must keep using composeMultiTrackFrame directly.
    QImage composeMultiTrackFrameForTest(
        const QImage &v1Frame,
        const QVector<QImage> &overlayRgb,
        const QVector<double> &overlayOpacity,
        const QVector<double> &overlayScale,
        const QVector<double> &overlayDx,
        const QVector<double> &overlayDy,
        const QVector<double> &overlayRotationDeg = {},
        const QVector<LayerStyle> &overlayStyle = {}) const;
    // Headless two-track seam for CPU-only FX routing. This executes the same
    // stack-routing and clip-local preparation helpers as live VideoPlayer,
    // but needs no QWidget/QApplication and is therefore safe for selftests.
    static QImage composeCpuPreviewForTest(
        const QImage &v1Source, const ClipInfo &v1Clip,
        const std::function<QImage(double, double)> &v1FrameProvider,
        const QImage &v2Source, const ClipInfo &v2Clip,
        const std::function<QImage(double, double)> &v2FrameProvider,
        double clipLocalSeconds, double sourceSeconds, QSize canvasSize);
    static QImage displayFrameForTest(const QImage &composed,
        const QImage &neighbourLayer, const QVector<PlaybackEntry> &sequence,
        int activeEntry, qint64 timelineUsec, bool transitionsAlreadyApplied = false);
    // Test-only seam for grade-keyframe GPU-preview wiring.
    bool pushActiveClipColorCorrectionToGlPreviewForTest(qint64 timelineUsec);
    // US-2302 test seam: decodes the decoder's next frame (consuming it, without
    // displaying it) and returns its source time in microseconds, -1 at EOF / on
    // failure. Tells where a seek or a frame step left the decoder.
    qint64 nextDecodedSourceUsForTest();
    // US-2400 test seams (no GL): the reprojections updatePositionUi rejected as
    // stale, the syncs syncDecoderToPlayheadIfBehind made (a seek or a decode),
    // and the syncs its guard (c3) = past the file's end / (c4) = a target it
    // could not reach before (`guard` 3 or 4) did not make.
    int staleReprojectionRejectsForTest() const { return m_staleReprojectionRejects; }
    int decoderSyncsForTest() const { return m_decoderSyncs; }
    int decoderSyncGuardSkipsForTest(int guard) const
    {
        return guard == 3 ? m_decoderSyncPastEndSkips : m_decoderSyncUnreachedSkips;
    }

    // US-910 PARENT-OBS test seam (video-player-parent selftest). While ON,
    // each resolveDecodedLayerParentSources call in the two real layer
    // admission paths ("cpu-composite" = refreshPreviewClipCpuComposite,
    // "multi-track" = handlePlaybackTick compositor) appends one record per
    // admitted layer. OFF (default) records nothing; turning it ON or OFF
    // clears the records. Observation only: the composite is not changed.
    struct ParentAdmissionRecord {
        QString path;              // "cpu-composite" / "multi-track"
        quint64 resolveSerial = 0; // groups the layers of one resolve call
        qint64 timelineUs = 0;
        QSize canvas;              // canvas the effective transforms use
        int adaptiveCanvasDivisor = 1; // m_adaptiveCanvasDivisor at record time
        int layerIndex = -1;       // index in the resolved layer vector
        int sourceTrack = -1;
        int sourceClipIndex = -1;
        QString parentClipId;
        int parentSourceIndex = -1;
        bool parentHit = false;        // US-1005: parentLayerAt result used
        bool parentHitDecodable = false;
        double parentLocalSeconds = 0.0;
        double parentSourceSeconds = 0.0;
        clipgeom::ClipTransform localTransform;
        clipgeom::ClipTransform effectiveTransform;
    };
    void setParentAdmissionObservationForTest(bool enabled);
    QVector<ParentAdmissionRecord> parentAdmissionRecordsForTest() const;

    // NOTE: the genuine text baker is now the free function
    // textbake::bakeOverlays (src/TextOverlayBake.h), extracted verbatim from
    // composeFrameWithOverlays so the SSOT renderer's worker-thread export
    // path can bake text WITHOUT constructing a VideoPlayer (a QWidget) off
    // the GUI thread. composeFrameWithOverlays delegates to it; the S6 parity
    // selftest calls it directly. The old composeFrameWithOverlaysForTest
    // QWidget seam was removed (it forced off-GUI-thread QWidget construction
    // in the export path — Qt undefined behaviour).

    double playbackSpeed() const { return m_playbackSpeed; }

public slots:
    void play();
    void pause();
    void stop();
    void seek(int positionMs);
    void previewSeek(int positionMs);
    void setPlaybackSpeed(double speed);
    void speedUp();    // L key
    void speedDown();  // J key
    void togglePlay(); // K key
    // Step one frame while paused (no-op during playback).
    void stepForward();
    void stepBackward();
    // Iteration 15 — preview-maximize toggle. Forwarded to MainWindow via
    // previewMaximizeChanged so the timeline can hide/show accordingly.
    void setPreviewMaximized(bool maximized);
    // V3 sprint — Timeline 上で V2/V3 clip を選択したときに preview の drag
    // handle が選択 layer を target にするための edit target setter。
    // sourceTrack, sourceClipIndex から m_sequence を逆引きして該当 seqIdx
    // を計算し m_editTargetEntry に設定する。-1, -1 で follow active に戻す。
    void setEditTargetByClip(int sourceTrack, int sourceClipIndex);

signals:
    void positionChanged(double positionSeconds);
    void durationChanged(double durationSeconds);
    void stateChanged(bool playing);
    void playbackSpeedChanged(double speed);
    void gpuCompositeSettingsChanged();
    // Emitted whenever the composited preview image is refreshed. Hot path
    // (called from each frame tick), so consumers must rate-limit if they
    // do non-trivial work — e.g. LumetriScopes throttles to ~10 fps.
    void frameComposited(const QImage &frame);
    // Synchronous GL uniform updates after display bypasses have been resolved.
    void aboutToDisplayGlFrame(qint64 timelineUsec);
    // Emitted when the user clicks the seekbar-left proxy button. MainWindow
    // owns the settings dialog so it can drive both the file-level proxy
    // mode (ProxyManager) and the preview divisor (VideoPlayer) through
    // the same affordance.
    void proxySettingsRequested();
    void textRectRequested(const QRectF &normalizedRect);
    void textInlineCommitted(const QString &text, const QRectF &normalizedRect);
    void textOverlayEditCommitted(int overlayIndex, const QString &newText);
    void textOverlayRectChanged(int overlayIndex, const QRectF &normalizedRect);
    // US-T35 the active playback entry's per-clip video transform was
    // changed by the user dragging the preview. trackIdx/clipIdx identify
    // the source ClipInfo so MainWindow can persist to the timeline.
    void videoSourceTransformChanged(int trackIdx, int clipIdx,
                                     double scale, double dx, double dy);
    // Iteration 15 — emitted when the user clicks the maximize button or
    // when MainWindow's Esc shortcut calls setPreviewMaximized(false).
    void previewMaximizeChanged(bool maximized);
    // PV-B — プレビュー上で右クリックされた(グローバル座標)。MainWindow が
    // 受けて表示トグル+現クリップ操作メニューを構築する。
    void previewContextMenuRequested(const QPoint &globalPos);

protected:
    void resizeEvent(QResizeEvent *event) override;

private:
    QSize fittedDisplaySize(const QSize &bounds) const;
    double effectiveDisplayAspectRatio() const;
    double streamDisplayAspectRatio() const;
    void refreshDisplayedFrame();
    bool refreshPreviewClipCpuComposite(bool settingsChanged = false);
    void setupUI();
    void loadFileInternal(const QString &filePath);
    void resetDecoder();
    void restartPlaybackDeadline();
    friend int runAvSyncPlaybackSelftest();
    friend int runV1DecodePrefetchSelftest();
    friend int runAsyncSeekPhase5bSelftest();
    friend struct NearFrameSeekPhase5c2Probe;
    enum class V1TestTick { Regular, Retry, PendingSeekWindow };
    using V1TestPoint = playback::V1TracePoint;
    using V1TestEvent = playback::V1TraceEvent;
    enum class AsyncSeekTestState { Idle, Pending, Retiring, Seeking, Delivering, Warming };
    enum class AsyncSeekTestOp { None, Seek, Flush, Read, Send, Receive, Transfer, CopyProps, Retry };
    enum class AsyncSeekTestPoint {
        Revoke, Acquire, Acknowledge, Dispatch, BeforeCall, EnterCall, ExitCall,
        ResetCursor, Consume, Selected, Enqueue, Drop, BeforeSubmit, Submit, Draw, Failed, Cancelled,
        WarmReserve, SeedPush, SeedAdopt, SeedPop, SeedTerminal, SeedDiscard, FirstReadyTimeout,
        Pause, Preserve, MixerPause, MixerSeek, MixerStop, Preroll, PrerollDone, MixerPlay,
        PlayAccepted, Deadline, PlaybackTick, SeekInternal, Conversion, Upload, Blit,
        Register, Unregister, DeviceOpen, DeviceClose, FrameRetain, FrameRelease,
        FfmpegLock, DeviceLock, WglLock, QueueLock, Wait, Veto, PoolExhausted, PoolRetry, CodecClose,
        NearRouteVeto, ForwardAttempt, DecodedOutput, ForwardOutput, ForwardFallback,
        BeforeAcknowledge, PositionPublish, FrameSignal, PlaybackPresented, PoolAdmission,
        CacheInsert, CacheHit, CacheEvict, CacheInvalidate, CacheReject, CacheRelease
    };
    enum class NearFrameRoute { None, Prefix, Forward, Cache };
    enum class NearFrameReason {
        None, Ingress, Admission, Window, Epoch, Dirty, CursorKey, Unacknowledged, Terminal,
        Boundary, Lookahead, Drain, NoProof, RoundedAnchor, Watermark, ExactKey, Radius, BeforeTarget,
        Eof, Recoverable, Fatal, MissingPts, NonIncreasingPts, NewGop, Overshoot,
        OutputBudget, CallBudget, TimeBudget, Pool, Presentation, CacheReference,
        Hardware, Backing, Opaque, Extent, Overflow, Oversize, Allocation
    };
    struct AsyncSeekTestEvent {
        AsyncSeekTestPoint point;
        AsyncSeekTestOp operation = AsyncSeekTestOp::None;
        playback::V1CursorKey cursor{};
        std::uint64_t generation = 0, serial = 0, epoch = 0, sentinel = 0;
        std::int64_t ptsUs = AV_NOPTS_VALUE, positionUs = -1, timeNs = -1, durationNs = -1;
        int stage = 0, code = 0; // Stage 0 denotes work outside the seek presentations.
        playback::V1ErrorStage errorStage{};
        // Frame buffer/slice or lock identity, as applicable.
        std::uintptr_t identity = 0;
        const void* packetIdentity = nullptr;
        const void* bindingIdentity = nullptr;
        bool hardware = false, warm = false, precise = false, busy = false, drain = false;
        bool guiHeld = false;
        NearFrameRoute nearRoute = NearFrameRoute::None;
        NearFrameReason nearReason = NearFrameReason::None;
        std::uint64_t consumerGeneration = 0, requestId = 0;
        bool lockHeld = false, cursorDirty = false;
    };
    enum class AsyncSeekTestFault {
        Admission, CursorAdapter, Flush, EnsureSwFrame, FrameToImage, Present, Materialize,
        SeedWorkerBusy, SeedOversize, SeedWorkerKey, SeedEpochExhausted, WarmAdmission, InlineConsumer,
        InteropVeto, InteropSetup, InteropRegister,
        InteropBlit, DeviceStatus, PoolHeadroom, PoolCapacity, MappingIdentity, DecoderIdentity,
        RetainCommittedDisplay, NearCacheReference
    };
    struct V1TestOptions {
        std::size_t capacity = 3;
        int uiRetryMs = 2;
        std::chrono::milliseconds workerRetry{2};
        bool manualTimers = false;
        bool forceSoftware = false;
        std::function<std::int64_t()> nowNs;
        std::function<playback::AudibleClockSnapshot(std::int64_t)> audibleClockAt;
        std::function<void(const V1TestEvent&)> observe;
        std::function<void(const playback::V1CancelToken&)> beforeWorkerDecode;
        std::function<AVFrame*()> allocFrame;
        std::function<int(AVFormatContext*, AVPacket*)> readFrame;
        std::function<int(AVCodecContext*, const AVPacket*)> sendPacket;
        std::function<int(AVCodecContext*, AVFrame*)> receiveFrame;
        std::function<int(AVFrame*, const AVFrame*, int)> transferFrame;
        std::function<int(AVFrame*, const AVFrame*)> copyFrameProps;
        std::function<int(AVFormatContext*, int, std::int64_t, int)> seekFrame;
        std::function<std::optional<AVPixelFormat>(const AVCodecContext*)> formatForBinding;
        std::function<int(AVCodecContext*)> flushBuffers;
        bool asyncSeekOptIn = false;
        bool manualSeekDispatch = false, manualSeekDelivery = false;
        std::uint64_t initialAsyncSeekGeneration = 0;
        std::function<void(const AsyncSeekTestEvent&)> observeAsyncSeek;
        // An unset override uses the normal result of the operation.
        std::function<std::optional<int>(AsyncSeekTestFault)> asyncSeekFault;
        std::function<void(std::function<void(AudioMixer::PrerollResult)>)> asyncSeekPreroll;
        std::size_t forwardOutputPreincrement = 0, forwardCallPreincrement = 0;
        std::function<std::int64_t()> forwardNowNs;
        std::function<std::uint64_t(const AVFrame*)> nearFrameSentinel;
    };
    struct V1TestSnapshot {
        playback::V1DecodeState state;
        std::optional<playback::V1Epoch> activeEpoch;
        playback::V1CursorKey cursor;
        std::size_t queued, reserved, handedBack;
        bool terminal, decoderEof, playing, pendingSeek, seekInProgress, cursorUsable;
        bool pendingPacket, demuxEof, drainAccepted, hasLookahead;
        bool retryArmed, regularTimerArmed;
        std::uint64_t retryTicket, deadlineToken;
        std::int64_t deadlineNs, lastSyncAdjustNs, sourceUs, timelineUs, unreachedSyncUs;
        int activeEntry, skippedThisTick, presentationWidth, presentationHeight;
        AsyncSeekTestState asyncSeekState = AsyncSeekTestState::Idle;
        bool asyncSeekBusy = false, asyncCursorDirty = false, playStartPending = false;
        std::uint64_t asyncSeekGeneration = 0, displaySerial = 0;
        std::size_t pendingAsyncRequests = 0, stagePayloads = 0, guiHwRefs = 0, workerHwRefs = 0;
    };

    VideoPlayer(QWidget* parent, const V1TestOptions& options);
    V1TestSnapshot v1SnapshotForTest() const;
    bool waitForV1ReadyForTest(playback::V1Epoch epoch, std::size_t minQueued,
                              bool requireTerminal, std::chrono::milliseconds watchdog);
    void driveV1TickForTest(V1TestTick kind, std::uint64_t ticket = 0);
    bool deliverAsyncSeekForTest(std::uint64_t generation, int stage);
    bool expireAsyncSeekFirstReadyForTest();

    struct NearFrameTestSnapshot {
        std::size_t records = 0, chargedBytes = 0, cacheHwRefs = 0;
        std::uint64_t inserts = 0, hits = 0, evictions = 0, invalidations = 0;
        std::uint64_t rejects = 0, releases = 0;
        QVector<std::uint64_t> prefix;
        bool terminal = false, boundary = false, lookahead = false;
        std::uint64_t seedGeneration = 0, epoch = 0;
        std::int64_t watermarkUs = AV_NOPTS_VALUE;
        std::int64_t framePeriodUs = 0, windowUs = 0, toleranceUs = 0;
    };
    enum class NearFrameTestInput {
        EofTerminal, ErrorTerminal, BoundaryFrame, SeedKeyMismatch, SeedEpochMismatch,
        PrefixMissingPts, PrefixNonIncreasingPts, PrefixErrorItem, Lookahead, Draining,
        MissingIndex, RoundedAnchor, SuppressNextWarm, DelayFirstReady, ReleaseFirstReady, DecoderReset,
        StreamChange, DeviceRebind, ProxyReplacement, FormatDiscontinuity, ContentRevision,
        DisableAsync, ExhaustGeneration, SyntheticPool, PoolExhaustion
    };
    NearFrameTestSnapshot nearFrameSnapshotForTest() const;
    bool setNearFrameInputForTest(NearFrameTestInput input);
    bool setNearFrameScriptTimingForTest(AVRational timeBase, std::int64_t start);
    NearFrameReason insertNearFrameForTest(qint64 timelineUs, const AVFrame *frame);
    void seekPreciseUsForTest(qint64 positionUs);
    void forceNextSeekCanonicalForTest();

    const V1TestOptions m_v1Options;
    const bool m_v1Enabled;
    std::unique_ptr<playback::V1DecodePrefetcher> m_v1Worker;
    playback::V1FfmpegCursor m_v1Pump;
    playback::V1Handoff m_v1Prefix;
    playback::V1CursorKey m_v1Key{};
    std::optional<playback::V1Epoch> m_v1Epoch;
    std::uint64_t m_v1Instance = 0;
    bool m_v1Invalid = false, m_v1Reported = false, m_v1Eof = false;
    bool m_v1Exclusive = false, m_v1DeferredRedraw = false;
    // A direct slot may destroy the player during a transport signal.
    class V1Lease {
    public:
        explicit V1Lease(VideoPlayer* player);
        ~V1Lease();
        V1Lease(const V1Lease&) = delete;
    private:
        QPointer<VideoPlayer> player;
        bool previous;
    };
    playback::V1PollKind m_v1Read = playback::V1PollKind::Inactive;
    AVRational m_v1Rate{30, 1}, m_v1TimeBase{0, 1};
    AVRational m_v1StreamSar{0, 1};
    int64_t m_v1Start = AV_NOPTS_VALUE;
    int m_v1Width = 0, m_v1Height = 0;
    struct V1Metadata {
        int width = 0, height = 0;
        std::uint64_t sentinel = 0, epoch = 0;
    } m_v1Current, m_v1Ahead;
    using FormatBinding = std::unique_ptr<AVPixelFormat>;
    FormatBinding m_v1Binding;
    AVCodecContext *openPreviewDecoder(AVFormatContext *format, int stream, AVBufferRef *device,
                                       AVPixelFormat &hwFormat, FormatBinding *binding);
    void bindV1Format(AVCodecContext*, AVPixelFormat, FormatBinding&);
    void closeV1Codec(AVCodecContext*&, FormatBinding&);
    void snapshotV1Stream();
    void resetV1Cursor(bool newDecoder);
    void discardV1();
    void preserveV1();
    void admitV1();
    bool seekV1(int64_t timestamp, bool tail, SeekPerfSample *sample);
    playback::V1PollResult pollV1(bool probe, bool recovery = false);
    bool readV1(bool displayFrame, bool* decoderEof, AVFrame* raw);
    void reportV1Error(const playback::V1DecodeError& error);
    V1TestEvent v1Event(V1TestPoint) const;
    void observeV1(V1TestEvent) const;
    int64_t v1Now() const;
    playback::AudibleClockSnapshot v1Clock(int64_t now) const;

    struct V1Timing {
        int64_t sourceUs, timestamp;
        double periodNs, durationNs = 0;
    };
    V1Timing nextV1Timing(const AVFrame*, V1Timing previous, double& deltaNs) const;
    using SeekPoint = AsyncSeekTestPoint;
    using SeekOp = AsyncSeekTestOp;
    using SeekEvent = AsyncSeekTestEvent;
    using SeekFault = AsyncSeekTestFault;
    struct SeekJob;
    struct SeekRelay;
    struct InterruptBinding {
        AVIOInterruptCB previous{};
        const playback::V1CancelToken *active = nullptr;
        void install(AVFormatContext *&);
    };
    std::unique_ptr<InterruptBinding> m_interrupt;
    struct SeekTarget {
        QString file;
        int stream = -1, entry = -1;
        std::uint64_t decoder = 0, mapping = 0;
        qint64 request = 0, source = 0, timeline = 0, sourceIn = 0, out = INT64_MAX;
        bool precise = false;
        std::uint64_t epoch = 0;
        bool sameClip(const SeekTarget& other) const {
            return epoch == other.epoch && decoder == other.decoder && mapping == other.mapping
                && entry == other.entry && stream == other.stream && file == other.file
                && sourceIn == other.sourceIn && out == other.out;
        }
    };
    using Reason = NearFrameReason;
    using Route = NearFrameRoute;
    struct CachedSelection {
        SeekTarget target;
        playback::V1Frame image;
        V1Timing timing;
        std::size_t bytes;
    };
    using History = std::list<CachedSelection>;
    History m_history;
    NearFrameTestSnapshot m_nearStats;
    std::uint64_t m_contentEpoch = 1, m_seedEpoch = 0;
    playback::V1CursorKey m_seedKey{};
    V1Timing m_watermark{0, AV_NOPTS_VALUE, 0};
    int64_t m_gopOrigin = AV_NOPTS_VALUE;
    Reason m_ingressVeto = Reason::None;
    bool m_cacheDirty = false, m_recoveringCache = false;
    bool m_forceCanonical = false, m_skipWarm = false, m_holdReady = false;
    bool m_syntheticPool = false, m_exhaustPool = false, m_missingIndex = false;
    std::optional<int64_t> m_testNextSync;
    std::optional<std::pair<AVRational, int64_t>> m_scriptTiming;
    qint64 forwardWindow() const;
    qint64 seekTolerance() const;
    void invalidateHistory();
    void cacheEvent(SeekPoint, qint64, Reason = Reason::None) const;
    void releaseRecord(History::iterator, bool);
    History::iterator cached(const SeekTarget&);
    Reason remember(const SeekTarget&, const AVFrame*, V1Timing, std::uint64_t, bool);
    Reason proveForward(const SeekTarget&, SeekJob&) const;
    bool tryLocal(const std::shared_ptr<SeekJob>&, Route, const playback::V1Frame&, V1Timing, std::size_t);
    bool stepLocal(qint64, Route);
    void seekPreciseUs(qint64);
    bool m_asyncEnabled = false, m_asyncDirty = false, m_asyncPlay = false;
    int m_hwReserve = 0;
    playback::V1Frame m_boundaryFrame;
    bool m_atWarmBoundary = false, m_waitingForEpoch = false;
    std::shared_ptr<playback::V1Handoff> m_retiringPrefix;
    void returnFirstReservation();
    void finishFirstReservation();
    bool m_asyncInline = false, m_asyncDeviceFailed = false;
    playback::V1Frame *m_inDelivery = nullptr;
    std::shared_ptr<void> *m_deliveryRef = nullptr;
    bool m_delivering = false, m_asyncCommitted = false, m_firstReadyExpired = false;
    std::uint64_t m_asyncGen = 0, m_mapping = 0, m_serial = 0, m_seedGen = 0;
    std::uint64_t m_committedSerial = 0;
    qint64 m_firstReadyAt = -1, m_ingressNs = -1, m_returnedNs = -1, m_keySubmitNs = -1;
    bool m_audioHeld = false;
    std::optional<SeekTarget> m_target, m_satisfied;
    std::shared_ptr<SeekJob> m_job;
    std::weak_ptr<SeekJob> m_retiringSeek;
    std::unique_ptr<SeekRelay> m_relay;
    playback::V1Frame m_displayFrame, m_backupFrame;
    SeekEvent m_backupEvent{SeekPoint::Submit};
    std::optional<SeekTarget> m_displayTarget, m_backupTarget;
    std::shared_ptr<void> m_displayRef;
    SeekEvent m_displayEvent{SeekPoint::Submit};
    QImage m_backupRaw, m_backupSource, m_backupImage;
    bool m_backupText = false, m_backupStab = false;
    const SeekTarget *m_presentTarget = nullptr;
    bool asyncSeekBusy() const;
    std::optional<int> seekFault(SeekFault) const;
    void seekTrace(SeekPoint, int64_t position = -1) const;
    std::optional<SeekTarget> resolveAsync(qint64, bool) const;
    bool beginAsync(qint64 us, bool precise); // false once a callback superseded it
    bool dispatchAsync(Route arrow = Route::None);
    void revokeAsync();
    void asyncBarrier(bool keepSeed = false);
    void discardSeed(bool retiring = false);
    bool recoverAsync();
    void asyncWake();
    bool deliverAsync(std::uint64_t, int);
    void completeAsync();
    void waitFirstReady();
    void resumeAsync();
    void traceDraw(SeekEvent);
    void publishPosition(int64_t displayUs, int64_t totalUs);
    static V1Timing frameTiming(const AVFrame*, V1Timing, double&, AVRational, int64_t,
                                int64_t, int64_t, const playback::PlaybackDeadlineScheduler&);
    struct V1Acquisition {
        std::optional<V1Timing> timing;
        std::optional<playback::AudibleClockSnapshot> audio;
        int64_t start = 0, syncTarget = -1;
        int syncFrames = 0;
        bool synced = false;
    } m_v1Acquire;
    bool m_v1Regular = false;
    std::uint64_t m_v1Ticket = 0, m_v1Generation = 0, m_v1Deadline = 0;
    playback::V1CursorKey m_v1RetryKey{};
    void invalidateV1Retry();
    void armV1Retry();
    void playbackTimeout(std::uint64_t ticket);

    friend int runPlaybackPerfHudSelftest();
    friend int runPlaybackPerfPreviewSelftest();
    static int exchangeProxyForTest(int value);
    using PerfPath = playback::PlaybackStatsTracker::PathKind;
    enum class PerfStage { Other, Decode, Compose };
    struct PerfTick {
        bool active = false;
        PerfStage stage = PerfStage::Other;
        int64_t start = 0, mark = 0, decode = -1, compose = -1;
        PerfPath path = PerfPath::Direct;
        int decodeDivisor = 0, canvasDivisor = 1;
        QSize size;
    };
    std::unique_ptr<playback::PlaybackStatsTracker> m_stats;
    PerfTick m_perfTick;
    QLabel *m_submitHud = nullptr;
    uint64_t m_perfClockReads = 0, m_perfAudioReads = 0, m_perfRefreshes = 0;
    int64_t perfNowNs();
    void resetPerfSession();
    void changePerfStage(PerfStage stage);
    void finishPerfTick();
    void refreshPerfHud(int64_t now);
    void recordPerfPresentation(qint64 timelineUs);
    void recordPerfAudioIfInvalid();
    void recordPresentation(int64_t timelineUs);
    void scheduleNextFrame(bool walking = false);
    bool timelineDrivenEntry() const;
    void performPendingSeek();
    void updatePositionUi(double previousPeriodNs = 0, double incomingPtsDeltaNs = 0);
    bool pushActiveClipColorCorrectionToGlPreview();
    // Like updatePositionUi() but does NOT reproject m_timelinePositionUs
    // from m_currentPositionUs. Used by stepForward/Backward when they need
    // the seekbar / time label / positionChanged signal to honour the
    // already-set m_timelinePositionUs verbatim (sequence-mode reprojection
    // would otherwise snap the playhead back to the active entry's
    // file-local PTS, undoing the step).
    void forceTimelineUiToCurrent();
    enum class SeekDisplayMode { Default, Timeline };
    // decodeWithoutDisplay (US-2302): with displayFrame false, still decode to the
    // target (and refresh the frame cache) without presenting the frame.
    bool seekInternal(int64_t positionUs, bool displayFrame, bool precise,
                      bool decodeWithoutDisplay = false,
                      SeekDisplayMode mode = SeekDisplayMode::Default,
                      SeekPerfSample *sample = nullptr, bool allowInterop = false);
    bool decodeNextFrame(bool displayFrame, bool *decoderEof = nullptr, AVFrame *raw = nullptr, bool streaming = false);
    bool decodeCatchupFrame(bool *decoderEof);
    bool presentDecodedFrame(AVFrame *frame, bool displayFrame);
    // US-2400: where the nested-sequence SSOT shows the frame and the decoder is
    // only the clock, decodes (without displaying) the decoder up to the
    // playhead's source time when it was left behind it (a seek that did not
    // decode, a preview seek). Returns the source target it synced to, -1 when
    // it did nothing.
    // A tick/frame step decodes once more after syncing; a CPU redraw uses
    // the cached frame directly and must reach the first frame at-or-after target.
    int64_t syncDecoderToPlayheadIfBehind(bool consumerDecodeFollows, bool streaming = false);
    void rememberUnreachedDecoderSync(int64_t targetUs);
    friend struct InteropProbe;
    friend struct SeekPerfProbe;
    bool interopEligible(qint64 timelineUs, bool seek = false, bool p010 = false,
                         QStringList *vetoes = nullptr, const SeekTarget *target = nullptr) const;
    bool submitInteropFrame(AVFrame *frame, qint64 pts, qint64 logicalUs, bool seek, const SeekEvent *event = nullptr);
    qint64 m_gpuDecodedUs = AV_NOPTS_VALUE;
    bool hasCurrentInteropFrame() const;
    bool materializeInteropFrame();
    bool m_interopRejectedForDecoder = false;
    bool m_scopesVisible = false;
    QStringList *m_seekInteropVetoes = nullptr; // Optional selftest capture.
    bool m_inlineInterop = false;
    bool m_rawFrameStale = false;
    bool m_frameCompositedStale = false;
    playback::V1CursorKey m_gpuCursor{};
    qint64 m_gpuSourceUs = -1, m_gpuTimestamp = -1;
    QImage seekFrameToImage(const AVFrame *frame);
    QImage frameToImage(const AVFrame *frame);
    AVFrame *ensureSwFrame(AVFrame *frame, SeekPerfSample *sample = nullptr);
    AVRational streamFrameRate() const;
    void updateStreamFrameRate();
    int64_t streamTimestampForPosition(int64_t positionUs) const;
    int64_t positionFromStreamTimestamp(int64_t timestamp) const;
    int sliderPositionForUs(int64_t positionUs) const;
    void handlePlaybackTick();
    void updatePlayButton();
    void updateTimeLabel(int64_t displayUs, int64_t totalUs);
    // `overlaysAlreadyBaked` is used only by the nested-sequence SSOT path:
    // tlrender::renderFrameAt has already applied the parent timeline's text,
    // so composing m_textOverlays again would darken/double every caption.
    // US-2203: `v1StabBaked`: the stabilizer of every layer that carries keys is
    // already in `image` (a CPU composite with other layers, clip-local CPU FX or
    // renderFrameAt; US-2301: on any track), so the GL warps nothing.
    void displayFrame(const QImage &image, bool overlaysAlreadyBaked,
                      qint64 displayTimelineUsec, bool v1StabBaked);
    enum class DisplayPurpose { Seek, Playback };
    void displaySeekFrameConformed(const QImage &v1Image,
                                   qint64 displayTimelineUsec,
                                   SeekDisplayMode mode, DisplayPurpose purpose);

    // Sequence helpers (Phase A/B). When m_sequence is empty, the player runs
    // in single-file legacy mode and these are unused.
    bool sequenceActive() const { return !m_sequence.isEmpty(); }
    int findActiveEntryAt(int64_t timelineUs) const;
    // Multi-track: every sequence index whose [timelineStart, timelineEnd)
    // contains timelineUs. Returned in source order (same as m_sequence),
    // which is sorted (timelineStart asc, sourceTrack asc) — so V1 sits at
    // the front, V2/V3/... follow. Empty if no entry is active at timelineUs
    // (no edge-case fallback to first/last; the composite path treats an
    // empty result as "no frame to draw").
    QVector<int> findActiveEntriesAt(int64_t timelineUs) const;
    bool isTimelinePositionInGap(int64_t timelineUs) const;
    int64_t entryLocalPositionUs(int entryIdx, int64_t timelineUs) const;
    int64_t fileLocalToTimelineUs(int entryIdx, int64_t fileLocalUs) const;
    bool displayNestedSequenceFrameAt(const Timeline *timeline,
                                      int64_t timelineUs);
    bool seekToTimelineUs(int64_t timelineUs, bool precise, bool continuousBoundary = false,
                          SeekPerfSample *sample = nullptr);
    bool advanceToEntry(int newEntryIdx, bool snapToEntryStart = false);
    // Phase 1e Win #16 (Iteration 9) — Premiere Pro-style decoder hot-swap.
    // When `m_sequence[newEntryIdx]` already has a warm TrackDecoder in
    // m_trackDecoders (typically prerolled by handlePlaybackTick before the
    // boundary), move its formatCtx/codecCtx/frame/swFrame/packet straight
    // into the legacy V1 primary slots and demote the old primary into the
    // eviction grace pool. Result: no avformat_open_input / find_stream_info
    // / avcodec_open2 on the main thread → boundary cross becomes a sub-ms
    // pointer swap instead of the previous 60-200 ms loadFile stall.
    // Returns true on a successful swap (caller must skip its loadFile),
    // false when no warm pool decoder is available (caller falls back to
    // legacy loadFile). Opt-out via VEDITOR_HOTSWAP_DISABLE=1.
    bool tryPromotePoolDecoderTo(int newEntryIdx);
    void applySequenceSliderRange();
    int sliderTimelinePosition(int64_t timelineUs) const;

    // ---- Per-clip decoder pool ----------------------------------------------
    // The legacy single decoder (m_formatCtx/m_codecCtx/m_frame/...) owns
    // m_activeEntry's frames. Every other active entry opens its own
    // TrackDecoder lazily on demand — V1 included when V2 starts earlier
    // on the timeline so the legacy decoder is sitting on V2.
    struct TrackDecoder {
        int sourceClipIndex = -1;
        int sourceTrack = 0;
        QString filePath;
        // Source-file clip-in seconds. Cached so the eviction grace pool
        // can match decoders by stable identity (filePath + clipIn +
        // sourceTrack) across clip reorders without going through the
        // sequence index, which can shift independently.
        double clipIn = 0.0;
        AVFormatContext *formatCtx = nullptr;
        std::unique_ptr<InterruptBinding> interrupt;
        AVCodecContext *codecCtx = nullptr;
        SwsContext *swsCtx = nullptr;
        playback::PlaybackSwsBuffer swsBuffer;
        bool conversionFailed = false;
        AVFrame *frame = nullptr;
        AVFrame *swFrame = nullptr;
        AVPacket *packet = nullptr;
        int videoStreamIndex = -1;
        FormatBinding binding;
        AVPixelFormat hwPixFmt = AV_PIX_FMT_NONE;
        int64_t durationUs = 0;
        int64_t frameDurationUs = 0;
        double displayAspect = 0.0;
        int64_t currentPositionUs = 0;
        QImage lastFrameRgb;
        int64_t lastFramePresentedTimelineUs = -1;
        bool firstFrameDecoded = false;
        // HDR Stage4: write-once in openTrackDecoder from clip HDR metadata
        // and VEDITOR_HDR_OVERLAY. Default false keeps the RGB888 path.
        bool wantRgba64Overlay = false;
        // > 0 means this decoder has been moved into the eviction grace
        // pool. Decremented per playback tick; reaches 0 → safe to free
        // (deferred outside decode loop).
        int graceTtlTicks = 0;
    };

    TrackDecoder *acquireDecoderForClip(const PlaybackEntry &entry);
    void releaseDecoderForClip(const TrackKey &key);

public:
    // ---- Phase 1d software compositor ---------------------------------------
    // One overlay layer harvested from a V2+ TrackDecoder for the current
    // tick. composeMultiTrackFrame paints these on top of the V1 frame in
    // m_sequence order (V1 base + V2/V3/... above), with isFresh=false
    // entries falling back to the previous decoded frame from the eviction
    // grace pool when a re-seek hasn't caught up yet.
    //
    // Public so that clipstack::layerPaintOrderLess (the sort comparator
    // extracted for testability) can be declared as a free function below
    // (inside namespace clipstack) and used in the S3-STACK predicate
    // sub-assertion in src/main.cpp without exposing the full private
    // compositor surface.
    struct DecodedLayer {
        QImage rgb;
        double opacity = 1.0;
        bool isVfxFootage = false;
        BlendMode blendMode = BlendMode::Normal;
        double vfxIntensity = 1.0;
        int vfxBlackLevel = 16;
        clipcolor::ColorMeta colorMeta;
        double videoScale = 1.0;
        double videoDx = 0.0;
        double videoDy = 0.0;
        double rotation2DDegrees = 0.0;
        int sourceTrack = 0;
        int sourceClipIndex = -1;
        int sequenceIdx = -1;
        LayerStyle layerStyle;
        bool fitContain = false;
        bool fitCover = false;
        bool isFresh = true;
        bool isNullObject = false;
        // STAGE4B (live GPU track-matte): consumed by tryGpuComposeLayers when
        // VEDITOR_GPU_COMPOSITE is ON and GL is available (else matte-free).
        // matteType + matteSourceClipId are copied from the PlaybackEntry; the
        // matteSourceClipId is the trackMatteClipKey ("trackIdx:clipIdx") of the
        // matte SOURCE clip. matteSourceIndex is the RESOLVED index into the
        // final composite() inputs vector, computed by
        // clipstack::resolveLiveMatteSources (-1 == composite normally / no
        // matte). Default values == today's matte-free live preview.
        TrackMatteType matteType = TrackMatteType::None;
        QString matteSourceClipId;
        int matteSourceIndex = -1;
        QString parentClipId;
        int parentSourceIndex = -1;
        // US-1005: tlrender::parentLayerAt(parent candidate) that decided the
        // adoption in resolveDecodedLayerParentSources (parentHit false =
        // nullopt / not evaluated). Adopted only when hit && decodable.
        bool parentHit = false;
        bool parentHitDecodable = false;
        double parentLocalSeconds = 0.0;
        double parentSourceSeconds = 0.0;
    };
    // US-2202: composes `layers` onto a copy of `canvasBase` with the private
    // compositor and presents it on THIS player (its GLPreview), with `seq` /
    // `activeEntry` / `tlUs` as the playback state; returns the composed canvas.
    // Call it the way production does: a black ARGB32_Premultiplied canvas and V1
    // as a layer whose sequenceIdx is `activeEntry`.
    QImage composeAndPresentForTest(const QImage &canvasBase,
                                    const QVector<DecodedLayer> &layers,
                                    const QVector<PlaybackEntry> &seq, int activeEntry,
                                    qint64 tlUs);
    friend int runGradeKeyframeExtSelftest();
    // US-2203 G10 (f) drives the nested-sequence SSOT present
    // (displayNestedSequenceFrameAt) on its own player.
    friend int runStabilizerExportSelftest();

private:
    void recordParentAdmissionForTest(const char *path,
                                      const QVector<DecodedLayer> &layers,
                                      QSize canvas);
    bool m_parentAdmissionObservation = false;
    quint64 m_parentAdmissionSerial = 0;
    QVector<ParentAdmissionRecord> m_parentAdmissionRecords;

    QImage composeMultiTrackFrame(const QImage &v1Frame,
                                  const QVector<DecodedLayer> &overlayLayers) const;
    // Phase 1e Win #7 — in-place variant. Caller pre-fills `canvas` (typically
    // m_canvasBase with Qt::black) and we paint overlays into it without going
    // through convertToFormat shallow-share + QPainter detach. Saves the
    // ~8MB alloc + memcpy that the legacy composeMultiTrackFrame triggers
    // every tick at 1080p. Caller MUST guarantee:
    //   - canvas.format() == ARGB32_Premultiplied
    //   - canvas owned solely by caller at entry (refcount == 1 ideally; if
    //     >1 QPainter still detaches but the ROI lift goes back to legacy)
    void composeMultiTrackFrameInto(QImage &canvas,
                                    const QVector<DecodedLayer> &overlayLayers) const;
    bool harvestOverlayLayer(const PlaybackEntry &entry, int seqIdx, DecodedLayer *out);
    // Phase 1e Sprint US-3: parallelizable decode-only step. ONLY touches
    // the per-decoder TrackDecoder state — no pool / sequence / Qt object
    // access — so it is safe to invoke from a QtConcurrent worker thread.
    bool runOverlayDecodeForDecoder(TrackDecoder *d, qint64 expectedFileLocalUs,
                                    qint64 clipInUs, qint64 clipOutUs,
                                    bool reverseSourceOrder);
    // Main-thread post-processing: builds DecodedLayer fields from the
    // decoder's lastFrameRgb, falling back to the eviction grace pool when
    // the decoder produced nothing.
    bool finalizeOverlayFromDecoder(const PlaybackEntry &entry, int seqIdx,
                                    TrackDecoder *d, bool decodedOk,
                                    DecodedLayer *out) const;
    // ensureRgb=false skips av_hwframe_transfer_data + sws_scale and only
    // advances d->currentPositionUs. Used by harvestOverlayLayer's catch-up
    // loop on intermediate frames the user will never see — saves ~6-12 ms
    // per skipped frame at 1080p HEVC, which dominated the multi-track
    // tick budget before this was introduced.
    bool decodePoolFrame(TrackDecoder *d, bool ensureRgb = true);
    bool hasOverlayActive(const QVector<int> &activeIdxs) const;
    // Tear down every active V2+ decoder + every grace-pool decoder.
    // Called from the destructor and from setSequence() reconciliation
    // when the clip set genuinely changed (US-3 will refine this).
    void clearAllPoolDecoders();
    // Decrement grace TTLs and free any TrackDecoder that hits zero.
    // MUST NOT be called from inside decodeNextFrame / presentDecodedFrame
    // / handlePlaybackTick — call only from a deferred QTimer::singleShot
    // or at the start of the next tick.
    void tickEvictionGracePool();
    TrackDecoder *openTrackDecoder(const PlaybackEntry &entry);
    void closeTrackDecoder(TrackDecoder *d);

    QLabel *m_timelineSkimDisplay = nullptr;
    QImage m_timelineSkimImage;
    QLabel *m_videoDisplay;
    GLPreview *m_glPreview = nullptr;
    bool m_useGL = true;
    QPushButton *m_proxyButton = nullptr;
    QPushButton *m_stepBackButton = nullptr;
    QPushButton *m_stepFwdButton = nullptr;
    // Doubles as the pause button: clicked is wired to togglePlay() and
    // updatePlayButton() flips its glyph between ▶ and ⏸ depending on
    // m_playing.
    QPushButton *m_playButton;
    QPushButton *m_stopButton;
    QPushButton *m_maximizeButton = nullptr; // Iteration 15
    QSlider *m_seekBar;
    QLabel *m_timeLabel;
    bool m_previewMaximized = false; // Iteration 15
    QTimer *m_playbackTimer = nullptr;
    QTimer *m_seekTimer = nullptr;
    AudioMixer *m_mixer = nullptr;
    bool m_muted = false;

    AVFormatContext *m_formatCtx = nullptr;
    AVCodecContext *m_codecCtx = nullptr;
    SwsContext *m_swsCtx = nullptr;
    playback::PlaybackSwsBuffer m_swsBuffer;
    bool m_frameGeometryValid = false;
    AVFrame *m_frame = nullptr;
    AVFrame *m_lookahead = nullptr; // uncommitted successor, consumed before the next packet
    AVFrame *m_swFrame = nullptr;
    AVPacket *m_packet = nullptr;
    AVBufferRef *m_hwDeviceCtx = nullptr;
    AVPixelFormat m_hwPixFmt = AV_PIX_FMT_NONE;
    HdrInfo m_hdrInfo;
    int m_videoStreamIndex = -1;
    bool m_playing = false;
    uint64_t m_startGeneration = 0;
    uint64_t m_pauses = 0; // pause() calls. Internal seeks also advance m_startGeneration.
    bool m_retryPlayStart = false;
    void invalidatePlayStart();
    void queuePlayStartRetry();
    void startPlayback(bool bypassDebounce);
    void finishPlayStart(uint64_t generation);
    int64_t m_durationUs = 0;
    int64_t m_currentPositionUs = 0;
    int64_t m_frameDurationUs = 0;
    double m_displayAspectRatio = 0.0;
    bool m_loggedCullState = false;
    playback::PlaybackDeadlineScheduler m_deadline;
    playback::AvSyncController m_avSync;
    int m_skippedThisTick = 0;
    int m_monotonicEntry = -1;
    int64_t m_lastPresentedMonoNs = -1;
    int64_t m_lastPresentedTimelineUs = -1;
    uint64_t m_timerToken = 0;
    double m_ptsPeriodNs = 0;
    double m_lastRawFrameDurationNs = 0;
    int64_t m_lastFrameTimestamp = AV_NOPTS_VALUE;
    int64_t m_lastDecodedFramePtsUs = AV_NOPTS_VALUE;
    bool m_stillImage = false;
    // Phase 1e Win #12 — Fix J: per-call play() debounce. The playback
    // tick's !advanced safety-net calls pause() +
    // m_mixer->stop() the moment a tick can't decode/advance, which can fire
    // on the very first tick after play() during a cold-open. The UI sees
    // m_playing flip false→true→false and the user's single click can land
    // a re-play() callback while AudioMixer is still mid-stop/start. Empirical
    // log veditor_20260501_091710.log @ 09:20:18-19 captured 4 such play()
    // entries within 934 ms, each producing a sink Stopped→Active→Suspended→
    // Stopped cycle on the main thread (≈10 ms each), accumulating a 10.7 s
    // paintGL gap (#5600→#5700 at 09:20:14→09:20:24). Collapsing close-spaced
    // play() calls to one within a 200 ms window stops the cascade without
    // affecting deliberate user pause→play sequences (≥250 ms reaction).
    // Opt-out via VEDITOR_PLAY_DEBOUNCE_DISABLE=1 for empirical comparisons.
    QElapsedTimer m_lastPlayCallTimer;
    // Phase 1e Win #15 — Fix M: last-frame retention across same-tick clip
    // switches. advanceToEntry's loadFile call funnels into resetDecoder,
    // which historically nuked m_lastV1RawFrame and m_currentFrameImage
    // (VideoPlayer.cpp:1600 / :1643). The 60-145 ms window between the
    // clear and the next clip's first decoded frame paints a black/empty
    // GLPreview — visible as a flash at every entry boundary. When this
    // flag is set across a planned advanceToEntry/seekToTimelineUs hand-
    // off, resetDecoder skips those two clears so the previous clip's
    // last frame stays on screen until the new file's first frame
    // displaces it. Industry-standard cut behaviour (Premiere/DaVinci);
    // also gives the pending transition pipeline a frame to fade out
    // from instead of black. Opt-out via
    // VEDITOR_LAST_FRAME_RETENTION_DISABLE=1.
    bool m_retainLastFrameAcrossLoad = false;
    int m_canvasWidth = 1920;
    int m_canvasHeight = 1080;
    QSize m_projectOutputSize;
    bool m_pendingSizeRefresh = false;
    double m_playbackSpeed = 1.0;
    QImage m_currentFrameImage;
    int m_pendingSeekMs = -1, m_pendingSubMs = 0;
    bool m_pendingSeekPrecise = false;
    bool m_seekInProgress = false;
    bool m_suppressUiUpdates = false; // guard against intermediate slider flashes during cross-file seeks
    // Phase 1d compositor: when true, presentDecodedFrame caches the V1
    // frame into m_lastSourceFrame but skips displayFrame so the compositor
    // step in handlePlaybackTick can blend overlays on top before pushing
    // the final image to the GLPreview.
    bool m_deferDisplayThisTick = false;
    // US-2400 decoder sync state: (s1) the pts of the last frame the decoder
    // delivered (-1 = unknown after a flush), (s2) the source target a sync could
    // not reach for this file and entry (-1 = none).
    int64_t m_deliveredPtsUs = -1;
    int64_t m_unreachedSyncUs = -1;
    int m_unreachedSyncEntry = -1;
    QString m_unreachedSyncFile;
    // Reprojection-window recovery may rewind once at a given entry/playhead.
    // Keep this across same-file flushes; clear on file/entry changes.
    int64_t m_lastWindowSyncPlayheadUs = -1;
    int m_lastWindowSyncEntry = -1;
    bool m_decoderSyncing = false;
    int m_staleReprojectionRejects = 0;
    int m_decoderSyncs = 0;
    int m_decoderSyncPastEndSkips = 0;
    int m_decoderSyncUnreachedSkips = 0;
    // Tracks whether the previous tick took the compositor path. The
    // compositor forces the GL viewport to identity (1,0,0) so the active
    // entry's transform isn't applied twice on top of an already-baked
    // composite. The next non-composite tick has to undo that — push the
    // entry's own scale/dx/dy back into the GL viewport before
    // displayFrame ships the raw V1 frame, otherwise V1 snaps to identity
    // the moment the overlay ends.
    bool m_lastTickWasComposite = false;
    // After preview/seek completes the V2+ pool decoders may still hold
    // stale lastFrameRgb / currentPositionUs values. This flag asks the
    // next handlePlaybackTick to re-seed them by clearing firstFrameDecoded
    // so harvestOverlayLayer falls into its catch-up loop.
    bool m_postSeekResyncRequested = false;
    int m_lastDragMs = -1;
    int m_audioResyncTickCount = 0;
    qint64 m_audioUnmuteToken = 0;
    bool m_audioUnmuteScheduled = false;

    // Multi-clip sequence state. m_currentPositionUs remains FILE-LOCAL (so
    // the existing decoder loop is untouched); m_timelinePositionUs tracks the
    // resolved timeline position when sequence mode is active.
    QVector<PlaybackEntry> m_sequence;
    QImage m_transitionNeighbourForTest;
    // Last reverse state per resolved playback entry. PlaybackEntry itself
    // intentionally stays unchanged, so this side table lets setSequence()
    // detect a reverse toggle and refresh a paused preview at the same
    // playhead instead of treating the update as structurally identical.
    QHash<ReversePlaybackKey, bool> m_reverseStates;
    int m_activeEntry = -1;
    // Phase 1e Win #16 (Iteration 9) — boundary preroll de-dup. Set to the
    // sequence index of the entry we last asked acquireDecoderForClip to
    // warm up; cleared whenever m_activeEntry advances so the next entry's
    // preroll fires fresh. Without this, every playback tick within the
    // 1000 ms preroll window would re-call acquireDecoderForClip, which
    // re-hashes + slot-manager-refreshes 60 times a second and pollutes
    // the [pool] log. Opt-out via VEDITOR_BOUNDARY_PREROLL_DISABLE=1.
    int m_prerolledEntryIdx = -1;
    // Tracks the empty -> non-empty transition so setAudioSequence only
    // seeks the AudioMixer the first time a schedule arrives. The full
    // entry list is owned by the mixer; mirroring it here would just be
    // dead state.
    bool m_audioSequenceHadEntries = false;
    QVector<speedramp::SpeedRamp> m_speedRamps;  // parallel to m_sequence
    int64_t m_timelinePositionUs = 0;
    int64_t m_sequenceDurationUs = 0;
    QString m_loadedFilePath;
    bool m_textToolActive = false;
    // US-WIRE-3: region picker for motion tracking
    bool m_regionPickerActive = false;
    std::function<void(QRect)> m_regionPickerCallback;
    QWidget *m_regionPickerOverlay = nullptr;
    bool m_wbEyedropperActive = false;
    std::function<void(QColor)> m_wbEyedropperCallback;
    QWidget *m_wbEyedropperOverlay = nullptr;
    QVector<EnhancedTextOverlay> m_textOverlays;
    // Cached raw source of the most recent frame. Needed so
    // setHiddenTextOverlayIndex can re-compose while paused (the cached
    // m_currentFrameImage is already composited and can't be re-filtered).
    QImage m_lastSourceFrame;
    // True only when m_lastSourceFrame came from tlrender::renderFrameAt's
    // nested-sequence SSOT path and therefore already contains top-level
    // text. A paused overlay edit must re-render that timeline frame instead
    // of treating this cache as a raw image.
    bool m_lastSourceFrameHasBakedText = false;
    // US-2203: whether the keyed layers' stabilizer (US-2301: every track) is baked
    // into m_lastSourceFrame. displayFrame sets it and the raw frame writers
    // (VideoPlayer.cpp ~5530, ~5651) clear it to false, so a re-present of a baked
    // frame does not warp it again on the GL.
    bool m_lastSourceFrameV1StabBaked = false;
    // Phase 1d compositor base: a never-composed copy of the latest V1
    // frame. m_lastSourceFrame may end up holding the post-composite image
    // through displayFrame's caching path; the compositor reads this
    // dedicated field instead so multi-track ticks never paint overlays
    // on top of a previously-composited frame.
    QImage m_lastV1RawFrame;
    // GUI thread only. Display/cache consumers may still share either buffer.
    QImage m_canvasBase;
    QImage m_canvasSpare;
    playback::PlaybackPerfPolicy::Canvas playbackCanvasConditions(const DecodedLayer &layer) const;
    bool canPresentDirect(const DecodedLayer &layer, QSize target, int activeCount) const;
    bool prepareCpuCanvas(const QSize &size);
    // Overlay index to skip during compose (-1 = none), toggled by
    // GLPreview edit-started/ended signals.
    int m_hiddenTextOverlayIndex = -1;
    // Live-preview effect stack driven by the Video Effects dialog. Applied
    // on top of every composed frame while the dialog is open; empty in the
    // default/committed state.
    QVector<VideoEffect> m_previewEffects;
    // Original ordered stack before GPU/CPU partitioning. If any enabled
    // GPU-unsupported FX forces clip-local CPU preview, this stack preserves
    // GPU-capable effects and their order instead of splitting/reordering it.
    QVector<VideoEffect> m_fullPreviewEffects;
    QVector<VideoEffect> m_gpuPreviewEffects;
    bool m_previewEffectsLive = false;
    bool m_gpuEffectsEnabled = true;
    bool m_clipCpuDisabledGlGrade = false;
    // US-1106: set only by presentDisplay (true when the last GL upload was a
    // special composite), cleared by setCompositeBakedModeForDisplay.
    bool m_lastDisplayWasSpecial = false;
    SpecialCompositeProvider m_specialCompositeProvider;
    std::function<bool(qint64)> m_specialNeedsCpu;
    SeekPerfSample m_lastSeekPerf;
    quint64 m_seekRequestId = 0;
    bool m_inSpecialCompositeProvider = false;
    // Preview proxy divisor (1=Full, 2=1/2, 4=1/4, 8=1/8). Applied only when
    // CPU-path effects are active during playback, so heavy Sharpen/Mosaic/
    // ChromaKey stay smooth. Persisted via QSettings "proxyDivisor".
    int m_proxyDivisor = 1;
    // V3 sprint — Timeline clipSelected で更新する drag-edit target。
    // -1 = follow m_activeEntry (legacy)。 >= 0 = explicit sequence index。
    // 再生用の m_activeEntry とは独立。setSequence でリセット。
    int m_editTargetEntry = -1;

    // AR-2: ACES 色管理パイプライン (MainWindow SSOT のコピー)。既定 enabled=false。
    // displayFrame は enabled=true のときだけ最終合成結果へ適用するので、既定状態では
    // 既存のプレビュー出力とビット同一 (回帰ゼロ)。
    aces::AcesPipeline m_acesPipeline;
    bool m_lastFrameOdtApplied{false};
    // Consumed by displayFrame: renderFrameAt already applied transitions.
    bool m_lastFrameTransitionsApplied{false};

    // EXP-AID: 露出/フォーカス確認エイド。既定 None なので displayFrame は apply を
    // 一切呼ばず従来出力とビット同一 (性能無影響・回帰ゼロ)。None 以外のときだけ
    // displayFrame 内の 1 箇所で表示用 QImage の一時コピーへ適用する (キャッシュ /
    // 保持フレーム / 書き出しには非適用)。
    exposureaid::AidMode m_exposureAidMode = exposureaid::AidMode::None;
    safezone::Platform m_safeZonePlatform = safezone::Platform::None;  // SAFE-ZONE
    onionskin::Config m_onionSkin;  // ONION-SKIN: display-only、既定 OFF。
    stillcompare::Config m_stillCompare;  // STILLS-WIPE: display-only、既定 OFF。
    const Timeline *m_stillCompareGlTimeline = nullptr;
    bool m_stillCompareGlBypassActive = false;
    // Keep the mode required by the normal preview path while comparison
    // forces GL into baked mode for the display-only composite.
    bool m_stillCompareNormalCompositeBakedMode = false;
    float m_previewSharpen = 0.0f;
    float m_previewBlur = 0.0f;
    float m_previewLens = 0.0f;
    bool m_previewGlowEnabled = false;
    float m_previewGlowThreshold = 0.8f;
    float m_previewGlowRadius = 0.0f;
    float m_previewGlowIntensity = 0.0f;
    bool m_previewBloomEnabled = false;
    float m_previewBloomThreshold = 0.8f;
    float m_previewBloomIntensity = 0.0f;
    float m_previewBloomSpread = 0.0f;
    bool m_previewChromAbEnabled = false;
    float m_previewChromAbAmount = 0.0f;
    float m_previewChromAbFalloff = 2.0f;
    bool m_previewLightWrapEnabled = false;
    float m_previewLightWrapAmount = 0.0f;
    float m_previewLightWrapRadius = 0.0f;
    float m_previewRot3DX = 0.0f;
    float m_previewRot3DY = 0.0f;
    float m_previewRot3DZ = 0.0f;
    float m_previewPerspectiveDist = 2.0f;
    int m_previewMaxLongSide = 0;  // PV-C: 0=無制限。display専用の長辺上限。
    exposureaid::AidConfig m_exposureAidConfig;

    // ---- ADAPTIVE-1: アダプティブプレビュー (品質ポリシー + 合成キャッシュ) --------
    // プレビュー再生パス専用。書き出し (RenderQueue / Exporter / renderFrameAt) は
    // 一切経由しないので、編集↔書き出しピクセル一致 (SSOT) は不変。
    //
    // m_qualityPolicy: 直近 tick の合成ウォール時間とフレーム予算を比べ、ヒステリシス
    //   付きで 1.0 → 0.5 → minScale の品質ラダーを上下する。停止時は reset() で 1.0。
    // m_frameCache: (timelineRevision, timeMs, w, h, tier, useProxy) をキーに最終
    //   合成 QImage を LRU 保持。同一プレイヘッド・同一編集状態での再描画
    //   (停止フリッカー修正で残った previewSeek 再描画 / リサイズ再描画) を
    //   再合成なしで返すための純キャッシュ。再生 tick の displayFrame 発火回数は
    //   増やさない (cache hit でも 1 tick = 最大 1 displayFrame を厳守)。
    // m_timelineRevision: 編集 / undo / クリップ変更で単調増加。setSequence で ++ し
    //   invalidateRevision を呼んで古い世代のキャッシュを破棄する。
    // m_lastTickRenderMs: 直近 tick の合成ウォール時間 (ms)。次 tick の policy 入力。
    // m_adaptiveCanvasDivisor: policy が返した scaleFactor 由来の追加キャンバス縮小
    //   係数 (1 / 2 / 4)。既存 canvasProxyDivisor() に乗算して合成解像度を下げる。
    // m_adaptivePreviewEnabled: 既定 ON。VEDITOR_ADAPTIVE_PREVIEW_DISABLE=1 で OFF
    //   (scaleFactor 強制 1.0 + キャッシュバイパス)。
    playback::PlaybackQualityPolicy m_qualityPolicy;
    playback::CompositeFrameCache   m_frameCache;
    quint64 m_timelineRevision = 1;
    double  m_lastTickRenderMs = 0.0;
    int     m_adaptiveCanvasDivisor = 1;
    bool    m_adaptivePreviewEnabled = true;
    // 直近の cache 採用 tier (qualityTier キー用)。scaleFactor を整数化したもの。
    int     m_adaptiveQualityTier = 0;
    // ADAPTIVE-1: tick 冒頭で policy に相談し m_adaptiveCanvasDivisor /
    // m_adaptiveQualityTier を更新する。停止/シーク経路では呼ばず policy.reset() を使う。
    void updateAdaptiveQuality();
    // ADAPTIVE-1: 合成済みプレビューフレームを現在の (timelineRevision, playhead,
    // size, tier) キーでキャッシュへ put する純ヘルパー。displayFrame は呼ばない。
    // m_adaptivePreviewEnabled=false 時は no-op。
    void cachePreviewComposite(const QImage &composed, bool v1StabBaked,
                               QImage *recycledOut = nullptr);

    // GUI-thread live composite settings, refreshed by the playback menu.
    bool m_gpuCompositeChecked = false;
    bool m_gpuCompositeEnabled = false;
    bool m_hdr16OverlayEnabled = false;
    bool m_hdr16Export16Enabled = false;
    bool m_hdr16Matte16Enabled = false;
    bool m_playbackTickInProgress = false;
    std::unique_ptr<GpuLayerCompositor> m_gpuCompositor;
    void ensureGpuCompositeFlag();
    bool primaryWantsRgba64();
    friend int runWave81GpuSettingsToggleSelftest();
    // GPU 合成を試みる純ヘルパー。成功時に canvas-final な合成 QImage を返す。
    // 失敗 / 非対象 (flag OFF / 単一トラック / GL 不可) のときは null QImage を返し、
    // 呼び出し側は従来 CPU 経路へフォールバックする。displayFrame は呼ばない。
    QImage tryGpuComposeLayers(const QVector<DecodedLayer> &layers, QSize canvas);

    // ---- Per-clip decoder pool state (V2+ only) -----------------------------
    // Active V2+ decoders, keyed on TrackKey. V1 never lives here — it
    // stays on m_formatCtx/m_codecCtx.
    QHash<TrackKey, TrackDecoder*> m_trackDecoders;
    // Reverse lookup from DecoderSlotManager's int slotClipId back to the
    // TrackKey that originally claimed the slot. Without this, eviction
    // had to walk m_trackDecoders comparing qHash(it.key()) to
    // evictedClipId — a hash collision would surface the wrong decoder.
    // Maintained alongside m_trackDecoders insert/erase.
    QHash<int, TrackKey> m_slotIdToKey;
    // Bounded grace pool for evicted decoders. Each entry counts down
    // graceTtlTicks per playback tick; when it reaches 0 the decoder
    // is freed. Capped at 4 entries — newer evictions push older ones
    // straight to closeTrackDecoder.
    QVector<TrackDecoder*> m_evictionGracePool;
    DecoderSlotManager m_slotManager;
    // Shared HW device context used by every pool decoder. Created lazily
    // on the first openTrackDecoder() call. Kept distinct from the legacy
    // V1 m_hwDeviceCtx so V1 regression risk stays at zero.
    AVBufferRef *m_sharedPoolHwDeviceCtx = nullptr;
    AVPixelFormat m_sharedPoolHwPixFmt = AV_PIX_FMT_NONE;

    // Return a new QImage with any active text overlays drawn on top.
    // Active = startTime <= now < (endTime > 0 ? endTime : infinity),
    // using the current timeline seconds. Returns the source image
    // unmodified when the overlay list is empty.
    QImage composeFrameWithOverlays(const QImage &source,
                                    bool textAlreadyBaked = false) const;
    const Timeline *previewTimeline() const;
    qint64 resolvedDisplayTimelineUsec(qint64 requestedUsec) const;
    bool stillCompareActive() const;
    QImage stillCompareDisplaySource(const QImage &fallback,
                                     qint64 displayTimelineUsec) const;
    QImage compositeStillCompare(const QImage &display) const;
    QImage finalizeDisplayLocalCopy(QImage display) const;
    QImage bakeTextOverlaysForDisplay(const QImage &source, qint64 timelineUsec) const;
    QImage finishSpecialComposite(const QImage &frame, qint64 timelineUsec) const;
    void presentDisplay(const QImage &composed, qint64 timelineUsec, const QImage &special,
                        bool v1StabBaked);
    void pushV1StabilizerToGl(const PlaybackEntry &entry, bool special, bool v1StabBaked);
    // US-2301: the source time entry `entryIdx`'s stabilizer is sampled at, the
    // position its decoder used (entryLocalPositionUs), on any track.
    qint64 v1StabilizerSourceUs(int entryIdx) const;
    // US-2203 / US-2301: when `layers` holds a layer besides the active entry's
    // (sequenceIdx != m_activeEntry), stabilizes every layer that carries keys in
    // place, each at its own source time, and returns true; the canvas is never
    // warped. A frame with clip-local CPU FX (already stabilized) returns true too.
    // A lone layer (or no active entry) is left to the GL and returns false.
    bool warpV1ForCpuComposite(QVector<DecodedLayer> &layers) const;
    void setCompositeBakedModeForDisplay(bool baked);
    void endSpecialDisplayLatch();
    void beginStillCompareGlBypass();
    void applyStillCompareGlBypass();
    void restoreStillCompareGlState();
    void restorePreviewPostEffects();
    bool updateGlEffectsForBakedDisplay(qint64 timelineUsec);
    int previewEffectTargetEntryIndex(const Timeline *timeline) const;
    bool activePreviewClipCpuStack(qint64 timelineUsec,
                                   int *targetEntryIndex = nullptr) const;
    bool hasClipLocalCpuFxAt(qint64 timelineUsec) const;
    // When any active stack requires CPU, every clip takes the CPU SSOT before
    // its mask and transform. Effect-free frames keep the historical path.
    QImage preparePreviewClipFrame(const QImage &source,
                                   const PlaybackEntry &entry,
                                   int entryIndex,
                                   double sourceSeconds,
                                   QSize sourceSize,
                                   qint64 timelineUsec,
                                   bool *clipFxApplied = nullptr) const;

    // VEDITOR_TICK_TRACE accumulators (Phase 1e Sprint US-1). Populated only
    // when tickTraceEnabled() is true; flushed and reset every 30 ticks.
    qint64 m_tickTraceWorkNs = 0;
    qint64 m_tickTraceDecodeNs = 0;
    qint64 m_tickTraceComposeNs = 0;
    int m_tickTraceCount = 0;
    void recordTickTrace(qint64 workNs);
};

// Free comparator used by the production sort (std::stable_sort in
// handlePlaybackTick) AND directly exercised by the S3-STACK predicate
// sub-assertion in src/main.cpp. Extracted from the inline lambda so a
// re-inversion of the comparator breaks the selftest loudly.
// Contract (V1-wins stacking, PlaybackTypes.h:34): V1 (sourceTrack==0) sorts
// AFTER higher tracks, so the compositor paints the highest track first
// (backmost) and V1 LAST (frontmost, ON TOP) — descending order matches
// renderFrameAt / trackmatte::composite / buildSpecialClipComposite.
// Wrapped in namespace clipstack to avoid GLOBAL-namespace ODR/symbol
// pollution; all call sites must qualify as clipstack::layerPaintOrderLess.
namespace clipstack {
bool layerPaintOrderLess(const VideoPlayer::DecodedLayer &a,
                         const VideoPlayer::DecodedLayer &b);
} // namespace clipstack
