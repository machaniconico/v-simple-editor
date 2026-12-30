#pragma once

#include <QWidget>
#include <QPointer>
#include "ThumbnailCache.h"
#include <QScrollArea>
#include <QLabel>
#include <QSlider>
#include <QHBoxLayout>
#include <QVBoxLayout>
#include <QMouseEvent>
#include <QPainter>
#include <QFileInfo>
#include <QVector>
#include <QHash>
#include <QSet>
#include <QMutex>
#include <QMenu>
#include <QElapsedTimer>
#include <QColor>
#include <QString>
#include <QStringList>
#include <QJsonObject>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <optional>
#include <memory>
#include <utility>
#include "VideoEffect.h"
#include "Keyframe.h"
#include "DynamicZoom.h"
#include "WaveformGenerator.h"
#include "MusicRemix.h"
#include "TextManager.h"
#include "PlaybackTypes.h"
#include "Overlay.h"
#include "TrackMatteKey.h"
#include "RotoClipEntry.h"
#include "SnapEngine.h"
#include "MarkerData.h"
#include "SpeedRampData.h"
#include "LayerStyle.h"
#include "LayerCompositor.h"
#include "color/ClipColor.h"
#include "color/CameraRawDevelop.h"
#include "AdjustmentLayer.h"
#include "MotionStabilizer.h"
#include "Camera3D.h"
#include "MotionSectionWidget.h"
#include "MaskSystem.h"      // S7: per-clip mask container (additive seam)
#include "MotionTracker.h"   // S7: per-clip tracker data animating the mask
#include "TimeRemap.h"
#include "ShapeLayer.h"
#include "WarpDistortion.h"
#include "WiggleTransform.h"
#include "ClipExpressionBindings.h"

// Shared timeline/source bounds after borrowing transition handles.
struct OverlapInterval {
    double timelineStart = 0.0, timelineEnd = 0.0;
    double clipIn = 0.0, clipOut = 0.0, speed = 1.0;
    TransitionType leadInType = TransitionType::None;
    TransitionType trailOutType = TransitionType::None;
    double leadInDuration = 0.0, trailOutDuration = 0.0;
    TransitionAlignment trailOutAlignment = TransitionAlignment::Center;
    TransitionEasing leadInEasing = TransitionEasing::Linear;
    TransitionEasing trailOutEasing = TransitionEasing::Linear;
    double softness = 0.0;
    double borderWidth = 0.0;
    QColor borderColor = Qt::white;
    int clipIdx = -1;
};

// Where Timeline::addClip drops a freshly-imported clip. Persisted via
// QSettings('VSimpleEditor','Preferences')/importPlacement; the MainWindow
// preference menu toggles between the two values.
enum class ImportPlacement {
    ParallelTrack = 0,      // Premiere-style: first empty V/A track (V2, V3, ...)
    AppendToFirstTrack = 1  // Append to the end of V1/A1 as a continuous sequence
};

// Persisted via QSettings('VSimpleEditor','Preferences')/autoProxyMode.
// Decides whether Timeline::addClip auto-enqueues proxy generation for
// heavy sources (AV1 or QHD+). VEDITOR_AUTO_PROXY_DISABLE=1 still acts as
// a global kill switch regardless of the value chosen here.
enum class AutoProxyMode {
    Disabled = 0,         // Never auto-generate; user runs ツール → プロキシ管理 manually
    MultiTrackOnly = 1,   // Default: only when the clip lands on V2 or later
    Always = 2            // Generate on every heavy import regardless of track
};

enum class TrackKind {
    Video,
    Audio
};

enum class ClipLabel {
    None,
    Red,
    Orange,
    Yellow,
    Green,
    Cyan,
    Blue,
    Purple,
    Pink
};

QColor clipLabelColor(ClipLabel label);
QString clipLabelName(ClipLabel label);
ClipLabel clipLabelFromString(const QString &value);
QString clipLabelToString(ClipLabel label);

class AudioMixer;
class UndoManager;
class Timeline;
namespace audiokf { struct ExprAudioEnv; class EnvelopeCache; }
class PlayheadOverlay;
class TextStripWidget;
struct TimelineState;
class MarkerManager;
class MarkerLane;  // 16px-tall lane painting Marker triangles above the time ruler
class QDragEnterEvent;
class QDragMoveEvent;
class QDragLeaveEvent;
class QDropEvent;
class QPainter;
class QMimeData;
class QTimer;

// TR-3: トリム種別。実体は src/TrimOps.h。TrimOps.h は ClipInfo のために
// この Timeline.h を #include するので、ここで逆 include すると循環参照に
// なる。enum class は前方宣言できないため namespace + enum 種別だけを
// 前方宣言し、シグネチャに使う (Timeline.cpp 側で TrimOps.h を実 include)。
namespace trimops { enum class TrimType; }
namespace caption { class Track; }

namespace timeline_nesting {
QString sequenceClipFilePath(const QString &sequenceId);
bool isSequenceClipFilePath(const QString &filePath);
QString sequenceIdFromClipFilePath(const QString &filePath);
QString sequenceStoreParentKey();
QString encodeSequenceStoreObject(const QJsonObject &store);
QJsonObject decodeSequenceStoreObject(const QString &encoded);
}

enum class AudioChannelMode {
    Stereo = 0,
    FillLeft = 1,
    FillRight = 2,
    Swap = 3,
    Mono = 4
};

struct AudioChannelModePlaybackBinding {
    qint64 clipInMs = 0;
    int sourceTrack = 0;
    int sourceClipIndex = -1;
    AudioChannelMode mode = AudioChannelMode::Stereo;
};

struct AudioReversedPlaybackBinding {
    PlaybackEntry entry;
    bool reversed = false;
};

using VideoReversedPlaybackBinding = AudioReversedPlaybackBinding;

void setAudioChannelModePlaybackBindings(const QVector<AudioChannelModePlaybackBinding> &bindings);
AudioChannelMode audioChannelModeForPlaybackEntry(const PlaybackEntry &entry);
void setAudioReversedPlaybackBindings(
    const QVector<AudioReversedPlaybackBinding> &bindings);
QVector<bool> audioReversedFlagsForPlaybackEntries(
    const QVector<PlaybackEntry> &entries);
void setVideoReversedPlaybackBindings(
    const QVector<VideoReversedPlaybackBinding> &bindings);
bool videoReversedForPlaybackEntry(const PlaybackEntry &entry);
void applyAudioChannelModeToInterleavedStereoS16(int16_t *samples,
                                                int frameCount,
                                                AudioChannelMode mode);
QString exportAudioChannelPanFilterForMode(AudioChannelMode mode);
QString buildExportAudioMixEntryFilterChain(int inputIndex,
                                            const QString &clipIn,
                                            const QString &clipOut,
                                            int delayMs,
                                            const QString &volumeExpression,
                                            AudioChannelMode mode,
                                            bool reversed = false,
                                            double speed = 1.0,
                                            TransitionType leadInType = TransitionType::None,
                                            double leadInDuration = 0.0,
                                            TransitionType trailOutType = TransitionType::None,
                                            double trailOutDuration = 0.0,
                                            double rampFactor = 1.0,
                                            double timelineLength = 0.0);

// DSP boundary: PreFx ends at [prefxN], PostFx reads [N:a] and ends at [aN].
// Gain, fades and timeline silence must only be applied after track DSP.
// A forward entry with rampFactor f != 1 (audioexport::exportAudioRampFactor) and a
// timelineLength T > 0 reads min(span, T * f) source seconds, resamples them by f with
// the pitch (asetrate, as the preview mixer's resample) and is padded / cut to T.
QString buildExportAudioMixEntryPreFxFilterChain(int inputIndex,
    const QString &clipIn, const QString &clipOut, AudioChannelMode mode,
    bool reversed = false, double speed = 1.0,
    double rampFactor = 1.0, double timelineLength = 0.0);
// The length the trail fade is placed against: (clipOut - clipIn) / speed, or with the
// PreFx resample stage (rampFactor f != 1, T > 0) min(T, (clipOut - clipIn) / f).
double exportAudioMixEntryClipDuration(double clipIn, double clipOut, double speed,
    bool reversed = false, double rampFactor = 1.0, double timelineLength = 0.0);
QString buildExportAudioMixEntryPostFxFilterChain(int inputIndex,
    int delayMs, const QString &volumeExpression, double clipDuration,
    TransitionType leadInType = TransitionType::None, double leadInDuration = 0.0,
    TransitionType trailOutType = TransitionType::None, double trailOutDuration = 0.0,
    bool fixedPointFades = false);

struct ClipInfo {
    QString filePath;
    QString displayName;
    // SHAPE-CLIP: non-empty means this is a generated, media-less shape clip.
    // Empty is the legacy/default state and is omitted from project JSON.
    QVector<Shape> shapes;
    // EPIC-7/NEST-1: empty for normal media clips. When populated, this clip
    // is a timeline reference to a named sequence stored in Timeline's
    // sequence model; filePath uses a veditor://sequence/<id> URI only as a
    // human/debug-friendly sentinel and is not decoded as media.
    QString sequenceRefId;
    double duration;
    double inPoint = 0.0;
    double outPoint = 0.0;
    double leadInSec = 0.0; // leading gap before the clip on the timeline, grows on left-trim to keep the right edge fixed
    double speed = 1.0;   // 0.25x - 4.0x
    bool reversed = false; // OFF by default; fold the resolved source time around inPoint + outPoint
    double volume = 1.0;  // 0.0 - 4.0 (0=mute, 1=normal, 4=max boost)
    double pan = 0.0;     // -1.0..+1.0 balance pan (-1=L, 0=center, +1=R)
    // US-1110 per-clip 4-band EQ. Off by default; saved as "clipEq" only when
    // clipEqEnabled. Nested sequences take the child's EQ when it is on,
    // otherwise the parent's (child first, never both in series).
    trackfx::EqSettings clipEq;
    bool clipEqEnabled = false;
    AudioChannelMode audioChannelMode = AudioChannelMode::Stereo;
    // Pro-NLE "rubber band" volume automation. Each point is (clip-local
    // seconds, gain). Empty vector = static `volume` for the whole clip.
    // Sorted by .time; AudioMixer evaluates via linear interpolation.
    QVector<AudioGainPoint> volumeEnvelope;
    // Non-zero → clip is linked with every other clip that shares the same
    // linkGroup. Linked clips are selected together, dragged together, and
    // deleted together so V/A stays in AV sync. 0 = unlinked / standalone.
    int linkGroup = 0;

    // Editing-only clip colour. None is the legacy/default appearance and has
    // no effect on preview or export rendering.
    ClipLabel label = ClipLabel::None;

    // US-T35 per-clip OBS-style video source transform. scale=1.0, dx=dy=0
    // is identity (no transform). dx/dy are offsets in fractions of the
    // letterbox width/height, scale is uniform.
    double videoScale = 1.0;
    double videoDx = 0.0;
    double videoDy = 0.0;
    double rotation2DDegrees = 0.0;
    bool is3DLayer = false;
    Layer3DTransform layer3D;
    LayerMaterial material;
    bool motionBlurEnabled = false;
    bool autoOrientEnabled = false;
    // US-1509: orient a 3D layer towards the project camera (effective only with
    // is3DLayer and a trueProjection camera; camera3d::effectiveLayer3DAt).
    bool autoOrientToCamera = false;
    // US-1504: per-clip wiggle / handheld-camera jitter, evaluated on top of the
    // keyframed transform by clipanim::applyDynamicOverlay (disabled by default).
    wiggle::WiggleParams wiggle;
    // US-1505: per-clip expression bindings (propPath -> code), evaluated by
    // clipanim::applyDynamicOverlay after autoOrient and before the wiggle (empty by default).
    exprbind::ClipExpressionBindings expressions;
    // US-1912: seconds added to the clip-local time of the wiggle and of the expression
    // `time` variable, so both continue across a split: TimelineTrack::splitClipAt adds the
    // cut to the right half (cumulative), a trim leaves it. Other clip-local data is shifted
    // by the split instead. 0 = none.
    double dynamicTimeOffsetSec = 0.0;
    // US-1706: the clip's 3D extruded text (Text3DLayer::toJson()) and brush animation
    // (BrushAnimation::toJson()), formerly the "track:clip" keyed MainWindow sidecars.
    // Empty = none. A split leaves both on the left half only.
    QJsonObject text3DConfig;
    QJsonObject brushData;
    // Wave 47: optional per-clip procedural NodeGraph (NodeGraph::toJson()).
    // Empty = strict no-op (existing clips stay byte-identical).
    QJsonObject nodeGraphJson;
    // Wave 48: non-destructive Camera RAW linear develop parameters.
    // isDefault() == true => strict no-op in gradeClipNativeFrame and omitted from JSON.
    cameraraw::CameraRawParams cameraRaw;

    // Future multi-track compositing groundwork. 1.0 = opaque (current
    // V1-wins behaviour). <1.0 values are placeholders until the layered
    // compositor lands in a follow-up iteration.
    double opacity = 1.0;
    bool visible = true;
    bool isAdjustment = false; // effect-only clip; applies its stack to lower composited layers

    // VFX-C: a footage-library clip is a real video clip with two small
    // source-side controls. The existing LayerCompositor blend modes remain
    // the single compositing implementation; defaults keep normal clips
    // byte-identical to their previous path.
    bool isVfxFootage = false;
    BlendMode blendMode = BlendMode::Normal;
    double vfxIntensity = 1.0;
    int vfxBlackLevel = 16;

    // SNS vertical fit: when true and the project output aspect differs from
    // this clip's native frame, export/previews may pre-contain the frame into
    // a transparent same-aspect intermediate canvas before clipgeom placement.
    bool fitContain = false;
    bool fitCover = false;

    // HDR Stage1: per-clip input color metadata. Default SDR is deliberately
    // inert and is omitted from project JSON to preserve old files byte-for-byte.
    clipcolor::ColorMeta colorMeta;

    // Photoshop/AE-style layer style applied to the rendered clip layer after
    // placement and before compositing. Default identity is strict OFF and is
    // omitted from project JSON to keep the render/serialization hot path inert.
    LayerStyle layerStyle;

    // Phase 3: Color correction, effects, keyframes
    ColorCorrection colorCorrection;
    // COLOR-4: per-clip RGB/Luma curves. Empty/default identity is OFF and is
    // omitted from project JSON so clips with no curves stay byte-identical.
    ClipCurveData colorCurves;
    // COLOR-6: per-clip HSL secondary qualifier. Default disabled state is
    // OFF and omitted from project JSON; renderFrameAt mirrors GLPreview's
    // HSL mask + secondary LGG math before the primary grade.
    HslSecondaryGrade hslSecondary;
    QVector<WarpPin> puppetPins; // UV positions; radius / shorter frame side. Empty = disabled.
    bool hasPuppetPins() const
    {
        return !isAdjustment && !puppetPins.isEmpty() && !puppetpin::disabledForTesting.load();
    }
    // Source-relative coordinates; (1, 1) is the source width/height.
    MeshGrid meshWarp;
    bool hasMeshWarp() const;
    QVector<VideoEffect> effects;
    KeyframeManager keyframes;

    // S4 (NLE-parity SSOT): per-clip 3D-LUT reference. The GPU preview's LUT
    // (GLPreview::setLut, src/GLPreview.cpp:3229) is a single global texture,
    // but renderFrameAt must grade every clip independently so an export
    // pixel-matches the preview when a graded clip is on screen. There was no
    // per-clip LUT storage anywhere (verified: zero ClipInfo / Timeline /
    // ProjectFile references), so this is the minimal purely-additive seam:
    // both members default to "no LUT" (empty path) and are read ONLY by the
    // SSOT renderer + the S4 selftest — no existing code path changes.
    QString lutFilePath;          // empty == no LUT on this clip
    double  lutIntensity = 1.0;   // 0.0 = original, 1.0 = full LUT (matches
                                  // GLPreview uLutIntensity / LutData::intensity)

    // True when this clip carries a 3D LUT to apply. Mirrors the
    // ColorCorrection::isDefault() gating idiom Exporter uses
    // (src/Exporter.cpp:473-474) so the SSOT renderer can cheaply skip
    // un-graded clips and stay byte-identical to S2/S3.
    bool hasLut() const { return !lutFilePath.isEmpty(); }

    // S7 (NLE-parity SSOT): per-clip compositing mask + the motion-tracker
    // data that animates it. This is the SAME minimal purely-additive seam
    // pattern as the S4 lutFilePath member above: there was NO per-clip mask
    // storage anywhere (verified — zero ClipInfo / Timeline / ProjectFile
    // references to a per-clip MaskSystem), and the GPU preview's US-EF-2
    // "Power Window" is a single GLOBAL grade-localisation uniform set
    // (GLPreview::setMask, src/GLPreview.cpp:3427), not a per-clip alpha
    // matte. But renderFrameAt must apply each clip's genuine AE/Premiere-
    // style compositing mask (MaskSystem::applyMask — multiplies the layer's
    // alpha) independently so an export pixel-matches a masked clip. Both
    // members default to "no mask" (empty MaskSystem / empty TrackingResult)
    // and are read ONLY by the SSOT renderer + the S7 selftest. ProjectFile
    // clipToJson/clipFromJson never touch them (exactly like lutFilePath),
    // so on-disk project serialisation is byte-identical.
    MaskSystem    maskSystem;        // empty masks() == no mask on this clip
    TrackingResult maskTrackingData; // empty == static mask (no animation)

    // True when this clip carries at least one mask. Mirrors the hasLut()
    // gating idiom so the SSOT renderer can cheaply skip un-masked clips
    // and stay byte-identical to S2..S6.
    bool hasMask() const { return !maskSystem.masks().isEmpty(); }

    // Phase 5: Waveform
    WaveformData waveform;

    // Edge-attached transitions. leadIn renders at the start of this clip
    // (e.g., FadeIn from black, or CrossDissolve from the previous clip);
    // trailOut renders at the end (FadeOut to black, or CrossDissolve to
    // the next clip). type=None means no transition on that edge.
    Transition leadIn;
    Transition trailOut;

    // Phase 6: Enhanced text overlays
    TextManager textManager;

    // Per-clip variable-speed curve. Default = identity (single keyframe at
    // 0us, speed 1.0). When non-identity, consumers (VideoPlayer / AudioMixer)
    // must walk the curve via timelineToSourceUs to map timeline ticks to
    // source PTS. Consumer wiring is deferred — see SpeedRampData.h header
    // comment for the integration sites.
    speedramp::SpeedRamp speedRamp = speedramp::SpeedRamp::identity();
    bool atempoEnabled = false;

    // Per-clip time-remap curve. Empty keys == OFF/identity. Freeze Frame uses
    // the existing one-key constant behavior on the split hold segment.
    timeremap::TimeRemapCurve timeRemapCurve;
    bool hasTimeRemap() const { return !timeRemapCurve.keys.isEmpty(); }

    // US-INT-4: per-frame stabilization transform keyframes baked by the
    // 編集 > スタビライズ slot. Empty = identity (no stabilization). GLPreview
    // looks up the active source-time via std::lower_bound and applies the
    // INVERSE 2D affine, composed with the user 3D-rotate matrix.
    QVector<StabilizerKeyframe> stabilizerKeyframes;
    // US-2202: the frame size the keyframes were analysed at (the unit of their
    // dx / dy); invalid for files saved before it was recorded. The preview
    // builds the matrix from it, since it may decode a smaller proxy.
    QSize stabilizerSourceSize;

    // US-307: absent for ordinary clips; persistence retains one level only.
    std::shared_ptr<ClipInfo> renderInPlaceOriginal;
    // The roto entry the bake removed from the timeline; decompose puts it back
    // under the clip's key. Null when the original had no roto.
    std::shared_ptr<RotoClipEntry> renderInPlaceOriginalRoto;

    // US-1118 stable clip identity. Minted by TimelineTrack::ensureUid when a
    // clip enters a track (add / insert / setClips), fresh for paste clones and
    // the right half of a split. Saved as "uid" only when non-empty; never
    // affects rendering, and ProjectDiff ignores it.
    QString uid;
    // US-1201 primary-storyline connection: uid of the V1 anchor clip (empty =
    // not connected) and this clip's start minus the anchor's start in timeline
    // seconds (may be negative). Saved only when anchorUid is non-empty; never
    // affects rendering, and ProjectDiff ignores both.
    QString anchorUid;
    double anchorOffsetSec = 0.0;

    double effectiveDuration() const {
        double out = (outPoint > 0.0) ? outPoint : duration;
        return (out - inPoint) / speed;
    }

    // Shared preview/export source-time mapping. Existing speed, speed-ramp,
    // or time-remap mapping is resolved first; reverse playback then folds
    // that source position around the clip's trimmed in/out interval.
    double sourceSecondAtLocalTime(double localSec) const;
    double localSecondAtSourceTime(double sourceSec) const;
    bool sourceTimeRunsBackwardAtLocalTime(double localSec) const;

    bool isSequenceReference() const {
        return !sequenceRefId.isEmpty()
            || timeline_nesting::isSequenceClipFilePath(filePath);
    }
};

enum class AudioFadeEdge {
    In,
    Out
};

namespace audioxfade {

// Pure clip-vector mutation helpers shared by Timeline's undo-aware API and
// the QApplication-free audio-xfade selftest.
bool applyCrossfade(QVector<ClipInfo> &clips, int clipIndexA,
                    double durationSec, QString *errorOut = nullptr);
bool applyFade(QVector<ClipInfo> &clips, int clipIndex,
               AudioFadeEdge edge, double durationSec,
               QString *errorOut = nullptr);

} // namespace audioxfade

struct TimelineSequence {
    QString id;
    QString name;
    QVector<QVector<ClipInfo>> videoTracks;
    QVector<QVector<ClipInfo>> audioTracks;
    QVector<EnhancedTextOverlay> generatedCaptionOverlays;
    // Wave 35: per-sequence resolution & FPS override (0 = inherit project config).
    int width = 0;
    int height = 0;
    double fps = 0.0;

    bool hasCustomSettings() const { return width > 0 && height > 0 && fps > 0.0; }

    double duration() const {
        auto tracksDuration = [](const QVector<QVector<ClipInfo>> &tracks) {
            double maxEnd = 0.0;
            for (const auto &track : tracks) {
                double t = 0.0;
                for (const ClipInfo &clip : track)
                    t += qMax(0.0, clip.leadInSec) + clip.effectiveDuration();
                maxEnd = qMax(maxEnd, t);
            }
            return maxEnd;
        };
        return qMax(tracksDuration(videoTracks), tracksDuration(audioTracks));
    }
};

// ProjectData normally receives its clip matrices through allVideoTracks() /
// allAudioTracks().  Keep the matching track-flag snapshot attached to those
// values so the existing MainWindow save/load call sites do not need a second,
// separately ordered transfer step.  It is metadata for ProjectFile only and
// remains implicitly usable anywhere a QVector<QVector<ClipInfo>> is expected.
struct ProjectTrackClips : public QVector<QVector<ClipInfo>> {
    using Base = QVector<QVector<ClipInfo>>;
    using Base::Base;

    ProjectTrackClips() = default;
    ProjectTrackClips(const Base &clips) : Base(clips) {}
    ProjectTrackClips(Base &&clips) : Base(std::move(clips)) {}

    ProjectTrackClips &operator=(const Base &clips) {
        Base::operator=(clips);
        trackFlagsSnapshot = QJsonObject{};
        return *this;
    }
    ProjectTrackClips &operator=(Base &&clips) {
        Base::operator=(std::move(clips));
        trackFlagsSnapshot = QJsonObject{};
        return *this;
    }
    ProjectTrackClips &operator=(std::initializer_list<QVector<ClipInfo>> clips) {
        Base::operator=(clips);
        trackFlagsSnapshot = QJsonObject{};
        return *this;
    }

    QJsonObject trackFlagsSnapshot;
};

enum class DragMode {
    None,
    TrimLeft,
    TrimRight,
    MoveClip,
    TransitionLeadInResize,
    TransitionTrailOutResize
};

// TM-8: intrinsic track-matte wiring carried BY the Timeline so the SSOT
// renderFrameAt (src/TimelineFrameRenderer.cpp) no longer reaches into a
// live MainWindow off the worker thread for matte data. This mirrors the
// 2 fields the consumer actually reads (matteType + matteSourceClipId);
// it is deliberately NOT ProjectFile.h's TrackMatteClipEntry because
// ProjectFile.h #includes Timeline.h (a cycle would form). TrackMatteType
// is already visible here via the existing MaskSystem.h include above.
struct TimelineTrackMatteEntry {
    TrackMatteType matteType = TrackMatteType::None;
    QString matteSourceClipId;   // "trackIdx:clipIdx" of the matte source clip
};

class TimelineTrack : public QWidget
{
    Q_OBJECT

public:
    explicit TimelineTrack(QWidget *parent = nullptr);
    struct FilmstripTile { QRect rect; int imageIndex; };
    QVector<FilmstripTile> filmstripTilesForTest(int clipIndex) const;
    quint64 filmstripBranchCountForTest() const { return m_filmstripBranchCount; }
    quint64 paintCountForTest() const { return m_paintCount; }
    quint64 duplicateUidRepairCountForTest() const { return m_duplicateUidRepairCount; }
    // US-1118: mint a fresh uid when the clip has none (an existing uid is kept).
    static void ensureUid(ClipInfo &clip);
    quint64 filmstripDrawCountForTest() const { return m_filmstripDrawCount; }
    static int filmstripTileCount(int width, int thumbnailWidth);
    static int filmstripImageIndex(double sourceSeconds, double mediaDuration, int count = 8);


    QString customName; // 空なら V1 / A1 などの既定名
    QColor color; // 無効なら既定色

    void addClip(const ClipInfo &clip);
    void insertClip(int index, const ClipInfo &clip);
    void removeClip(int index);
    void moveClip(int fromIndex, int toIndex);
    void splitClipAt(int index, double localSeconds, bool notify = true);
    // TR-3: 純粋エンジン trimops::applyTrim を clip[clipIndex] に適用する。
    // 成功時は split/insert と同じ後処理 (updateMinimumWidth/update/emit
    // modified) を行い true を返す。失敗 (不正 index / 境界違反) 時は
    // m_clips 不変で false を返し、errorOut に日本語の理由を書き込む。
    bool applyTrim(int clipIndex, trimops::TrimType type, double deltaSec,
                   QString *errorOut = nullptr);
    int clipCount() const { return m_clips.size(); }
    const QVector<ClipInfo> &clips() const { return m_clips; }
    void setClips(const QVector<ClipInfo> &clips);

    void setSelectedClip(int index);
    void toggleClipSelection(int index);
    void clearClipSelection();
    void moveSelectedClipsGroup(int targetIndex);
    int selectedClip() const { return m_selectedClips.isEmpty() ? -1 : m_selectedClips.last(); }
    const QList<int> &selectedClips() const { return m_selectedClips; }
    bool isClipSelected(int index) const { return m_selectedClips.contains(index); }
    // US-1203: reassigns the selection without selectionChanged, so no linked
    // selection sync runs (storyline placement takes clips out and puts them back).
    void restoreClipSelection(const QList<int> &indices) { m_selectedClips = indices; update(); }

    int clipAtX(int x) const;
    double xToSeconds(int x) const;
    int secondsToX(double seconds) const;
    int clipStartX(int index) const;

    // Remove clip[index] and push its freed time (leadInSec + effectiveDur)
    // into clip[index+1]'s leadInSec so downstream clips keep their absolute
    // timeline positions. Used by cross-track drag.
    void removeClipPreservingDownstream(int index, bool notify = true);
    // Insert clip at (index), with a specific leadInSec, then subtract the
    // inserted clip's footprint from clip[index+1]'s leadInSec so downstream
    // clips don't slide right. Caller must have verified the plan fits.
    void insertClipPreservingDownstream(int index, const ClipInfo &clip, double leadInSec);

    // SM-3: ソースモニター3点編集の実行口。純粋エンジン threepoint:: の計算結果を
    // 既存の split/remove/insert プリミティブで適用する。
    // Insert = 既存クリップを右へ押し出して timelineStartSec に割り込む (ripple)。
    void insertClip3Point(double timelineStartSec, const ClipInfo &clip);
    // Overwrite = [T, T+L) を上書きし、跨ぐクリップを分割・収まるクリップを削除して
    // 新クリップを T 開始に配置する。
    void overwriteClip3Point(double timelineStartSec, const ClipInfo &clip);

    // TB-3: タイムラインの時間範囲 [startSec, endSec) をリップル削除する。
    // 範囲境界で splitClipAt して跨ぐクリップを分割し、範囲内に完全に収まる
    // クリップを削除した後、後続クリップ全体を削除長ぶん左へ詰める (ripple)。
    // 文字起こし駆動編集 (textedit::deletionRanges) の各削除区間を適用する口。
    // 空 / 範囲外 / startSec>=endSec は安全に no-op。既存の点/挿入/上書き挙動は
    // 壊さず、insertClip3Point/overwriteClip3Point と同じプリミティブを再利用する。
    // 戻り値はトラック内容または leadInSec が実際に変わったか。
    bool rippleDeleteTimeRange(double startSec, double endSec, bool notify = true);

    struct DropPlan {
        bool valid = false;
        int insertIdx = -1;
        double newLeadIn = 0.0;
        double nextLeadInDelta = 0.0;
    };
    // US-1403: ignoreIndexes (null: none) are planned as if they were not on the
    // track (their span is free, insertIdx counts only the other clips).
    DropPlan planDrop(double dropTime, double clipDuration,
                      const QSet<int> *ignoreIndexes = nullptr) const;
    // US-1403: a member of the dropped clip's link group taken off the drop
    // track (index: its position there before anything moved).
    struct DetachedClip {
        int index = -1;
        ClipInfo clip;
    };

    void setSnapEnabled(bool enabled) { m_snapEnabled = enabled; }
    bool snapEnabled() const { return m_snapEnabled; }
    void setPixelsPerSecond(double pps);
    double pixelsPerSecond() const { return m_pixelsPerSecond; }
    void setRowHeight(int h);
    int rowHeight() const { return m_rowHeight; }
    void setMuted(bool muted) { m_muted = muted; update(); }
    bool isMuted() const { return m_muted; }
    void setSolo(bool solo) { m_solo = solo; update(); }
    bool isSolo() const { return m_solo; }
    void setHidden(bool hidden);
    bool isHidden() const { return m_hidden; }

    static constexpr int SNAP_THRESHOLD = 8;

    // Edit lock. When locked, mousePressEvent early-returns before entering
    // any drag/trim/split mode and cross-track drops into this track are
    // rejected. The lock is a pure editing guard — playback is unaffected.
    void setLocked(bool locked) { m_locked = locked; update(); }
    bool isLocked() const { return m_locked; }

    // Marks this widget as an audio row so the volume-envelope overlay
    // (rubber band + draggable points) is only drawn / hit-tested on
    // audio tracks. Set by Timeline at track-creation time.
    void setIsAudioTrack(bool isAudio) { m_isAudioTrack = isAudio; update(); }
    bool isAudioTrack() const { return m_isAudioTrack; }

    // Global toggle for the per-clip volume envelope edit mode. When ON,
    // audio rows draw the envelope and accept Alt+click / drag / Alt+right
    // to add / move / remove points. The flag is process-wide so a single
    // menu action in MainWindow flips every audio track at once.
    static void setEnvelopeEditMode(bool on);
    static bool envelopeEditMode();

    // Quietly mutate a clip's leadInSec (and optionally its next clip's
    // leadInSec) during a drag coordinated at the Timeline level. Does NOT
    // emit modified(); the drag owner batches a single save-undo on release.
    void applyDragMove(int clipIdx, double leadIn, double nextLeadIn);

    // US-705: linked trim (TrimLeft / TrimRight on a linkGroup member).
    // Timeline answers linkedTrimStarted synchronously with the delta range
    // [lo, hi] (timeline seconds) every member can take; the drag then clamps
    // to it and Timeline applies the same delta to every member.
    void setLinkedTrimBounds(double lo, double hi);
    // Timeline calls this from linkedTrimStarted when a member's track is
    // locked: the press then starts no trim at all.
    void rejectLinkedTrim();
    // Quietly set one member's trimmed edge. Left edge: edgePoint = inPoint,
    // gapLeadIn = this clip's leadInSec. Right edge: edgePoint = outPoint,
    // gapLeadIn = next clip's leadInSec (-1 = no next clip). No modified().
    // US-1305: a left edge may also set the next clip's leadInSec
    // (nextLeadIn, -1 = leave it).
    void applyLinkedTrim(int clipIdx, bool leftEdge, double edgePoint, double gapLeadIn,
                         double nextLeadIn = -1.0);

    void setTimeline(Timeline *t) { m_timeline = t; }

    // Selftest seam: Qt 6 resolves QDropEvent::source() only through an active
    // QDrag, so a synthetic drop has no source. dropEvent falls back to this
    // track when source() is null. Production never sets it (nullptr).
    static void setSelftestDropSource(TimelineTrack *src);

    // The one cross-track clip move (application/x-vse-clip payload from src,
    // pos in this track's coordinates): move, clipMovedAcrossTracks, the
    // linked-partner crossTrackDropped and one undo point. dropEvent and the
    // new-track drop bands (toNewTrack, US-1117) both call it. Returns false
    // with nothing changed when the payload, the source or the slot is invalid.
    bool acceptClipDrop(const QMimeData *mime, const QPoint &pos, TimelineTrack *src,
                        bool toNewTrack = false);
    // Whether clip (from src) dropped at dropTime may land here: the plain slot,
    // or (US-1403) a slot held only by its own link group when that group can move
    // to another unlocked track (groupIndexesOut: those members). Never mutates.
    // acceptClipDrop and dragMoveEvent (the indicator) both use it.
    bool dropEligible(const ClipInfo &clip, double dropTime, TimelineTrack *src, bool toNewTrack,
                      QSet<int> *groupIndexesOut = nullptr) const;
    // Selftest read of the drop indicator's valid flag.
    bool dropIndicatorValid() const { return m_dropIndicatorValid; }
    // US-1202: the clip being moved by an in-track MoveClip drag and how far its
    // start has travelled from the press (seconds). False when no such drag.
    bool moveDragInfo(int *clipIndex, double *deltaSec) const;
    // US-1202: whether a media-file (text/uri-list) drop may land here, i.e.
    // storyline mode is on and this is an unlocked V2+ / audio track.
    bool acceptsMediaDrop() const;
    // Whether an in-track MoveClip drag at y (this track's coordinates) turns
    // into a cross-track QDrag: CROSS_TRACK_DRAG_THRESHOLD px outside the row,
    // or, on the last track of its kind, anywhere over that kind's new-track
    // band (US-1117), which starts within the threshold.
    bool promotesCrossTrackDrag(int y) const;

signals:
    void clipClicked(int index);
    void clipEffectsBadgeClicked(int clipIndex);
    void selectionChanged(int primaryIndex, bool additive);
    // Selected indices moved because a clip was inserted in front of them (the
    // selection stays on the same clips); no linked selection sync follows.
    void selectionShifted(int primaryIndex);
    void emptyAreaClicked();
    void marqueeDragged(QPoint startGlobal, QPoint endGlobal, bool additive, bool finished);
    void clipMoved(int fromIndex, int toIndex);
    void modified();
    // Fired only at the end of a discrete user interaction (drag, trim,
    // transition handle resize, envelope point edit). Timeline listens and
    // calls saveUndoState(description) so Ctrl+Z reverts the WHOLE
    // interaction, not the previous explicit-action snapshot. Distinct
    // from `modified()` (which is a fan-out for any pixel change and
    // would push hundreds of undo entries during a single drag).
    void interactionCompleted(QString description);
    void seekRequested(double seconds);
    void rowHeightChanged(int newHeight);
    void clipContextMenuRequested(int clipIndex, const QPoint &globalPos);
    void gapContextMenuRequested(double timeSec, const QPoint &globalPos);
    void linkedDragStarted(int clipIndex);
    void linkedDragDelta(int clipIndex, double deltaSec);
    void linkedDragCancelled();
    void linkedTrimStarted(int clipIndex, bool leftEdge);
    void linkedTrimDelta(int clipIndex, bool leftEdge, double deltaSec);
    void linkedTrimFinished();
    void linkedTrimCancelled();
    // US-1313: src is the track the dropped clip came from (null: unknown, the
    // dropped clip's own-kind link partners then stay where they are).
    void crossTrackDropped(int clipIndex, int linkGroup, double dropTime, TimelineTrack *src = nullptr);
    // Emitted by dropEvent after every cross-track move (linked or not) and
    // before crossTrackDropped, so Timeline remaps the clip-keyed carriers.
    void clipMovedAcrossTracks(TimelineTrack *src, int srcIdx, int destIdx);
    // US-1403: in place of clipMovedAcrossTracks + crossTrackDropped when the
    // slot was held by members of the dropped clip's link group: they were taken
    // off this track (detached) after `before` was taken and before the clip
    // moved, so Timeline moves them with the group and remaps the carriers once.
    void sameGroupCrossTrackDropped(int clipIndex, int linkGroup, double dropTime, TimelineTrack *src,
                                    const TrackClipSnapshot &before,
                                    const QVector<TimelineTrack::DetachedClip> &detached);
    // US-1214: splitClipAt split the clip with uid leftUid at its local second
    // splitLocalSec; the right piece got rightUid.
    void clipSplit(const QString &leftUid, const QString &rightUid, double splitLocalSec);
    void effectDropped(const QString &entryId, int clipIndex);

protected:
    void paintEvent(QPaintEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void leaveEvent(QEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void dragEnterEvent(QDragEnterEvent *event) override;
    void dragMoveEvent(QDragMoveEvent *event) override;
    void dragLeaveEvent(QDragLeaveEvent *event) override;
    void dropEvent(QDropEvent *event) override;

private:
    friend class Timeline;
    bool event(QEvent *event) override;
    bool hitsEffectPill(int index, const QPoint &pos) const;
    QString transitionTipAt(int index, const QPoint &pos, bool &handle) const;
    // US-1505: every write of m_clips (other than setClips) goes through here; it
    // advances the owning Timeline's clip generation (Timeline::audioClipGeneration).
    QVector<ClipInfo> &mutableClips();
    void updateMinimumWidth();
    int snapToEdge(int x) const;
    bool tryHitTrimEdge(QMouseEvent *ev, int clipIndex, const QRectF &clipRect);
    bool tryHitTransitionDragHandle(QMouseEvent *ev, int clipIndex, const QRectF &clipRect);
    bool tryHitEnvelopeKeyframe(QMouseEvent *ev, int clipIndex);
    bool tryHitTransitionBadge(QMouseEvent *ev, int clipIndex);
    void handleBodyClick(QMouseEvent *ev, int clipIndex);

    void paintFilmstrip(QPainter &painter, int clipIndex, const QRect &clipRect,
                        const QRect &visibleRect);
    quint64 m_paintCount = 0;
    quint64 m_filmstripDrawCount = 0;
    quint64 m_filmstripBranchCount = 0;
    quint64 m_duplicateUidRepairCount = 0;
    QHash<int, QVector<FilmstripTile>> m_filmstripTiles;
    QVector<ClipInfo> m_clips;
    QList<int> m_selectedClips;
    DragMode m_dragMode = DragMode::None;
    int m_dragClipIndex = -1;
    int m_dragStartX = 0;
    double m_dragOriginalValue = 0.0;
    double m_dragOriginalLeadIn = 0.0;
    // Captured at the start of a transition badge handle drag so we can
    // compute new duration = original + (delta px / pps) without drift.
    double m_dragOriginalTransitionDuration = 0.0;
    // leadInSec of the clip RIGHT AFTER the dragged one, captured at drag
    // start. Used to compensate its gap during a MoveClip drag so downstream
    // clips don't slide when the user repositions a single clip. -1 = no next.
    double m_dragOriginalLeadInNext = -1.0;
    // US-1203: the unclamped (snapped) delta of the current MoveClip drag; a
    // storyline-mode release on V1 moves the clip by it.
    double m_dragRawDeltaSec = 0.0;
    // Screen-X of the dragged clip's left edge at drag start, used for snap.
    int m_dragOriginalClipStartX = 0;
    // US-705: Alt held at trim press = trim only the grabbed clip (fixed for
    // the whole drag). m_linkedTrimActive is set by setLinkedTrimBounds.
    bool m_trimSoloLink = false;
    bool m_linkedTrimActive = false;
    bool m_linkedTrimRejected = false;
    double m_linkedTrimLo = 0.0;
    double m_linkedTrimHi = 0.0;
    bool m_snapEnabled = true;
    int m_dropTargetIndex = -1;

    bool m_marqueeCandidate = false;
    bool m_marqueeActive = false;
    bool m_marqueeAdditive = false;
    bool m_marqueeClearOnClick = true;
    QPoint m_marqueeStartGlobal;
    double m_pixelsPerSecond = 10.0;
    bool m_muted = false;
    bool m_locked = false;
    bool m_solo = false;
    bool m_hidden = false;
    bool m_isAudioTrack = false;
    // Volume-envelope drag state. -1 = no drag in progress.
    int m_envelopeDragClipIdx = -1;
    int m_envelopeDragPointIdx = -1;
    int m_rowHeight = 50; // adjustable per-track via setRowHeight
    bool m_resizingHeight = false;
    int m_resizeStartY = 0;
    int m_resizeStartHeight = 0;
    // Cross-track drop preview state. -1 = no indicator. When >=0 this is
    // the widget-local x where the dropped clip's left edge would land.
    int m_dropIndicatorX = -1;
    bool m_dropIndicatorValid = false;
    static constexpr int TRIM_HANDLE_WIDTH = 6;
    static constexpr int RESIZE_HANDLE_HEIGHT = 6;
    static constexpr int CROSS_TRACK_DRAG_THRESHOLD = 10;
    Timeline *m_timeline = nullptr;
};

class Timeline : public QWidget
{
    Q_OBJECT

public:
    explicit Timeline(QWidget *parent = nullptr);
    void setSkimmingEnabled(bool enabled);
    bool skimmingEnabled() const { return m_skimmingEnabled; }
    void setSkimmingPlaybackActive(bool playing);
    void hoverSkim(TimelineTrack *track, const QPoint &pos);
    void clearSkim();
    void setFilmstripEnabled(bool enabled);
    bool filmstripEnabled() const { return m_filmstripEnabled; }
    void setFilmstripCache(ThumbnailCache *cache);
    ThumbnailCache *filmstripCache() const { return m_filmstripCache.data(); }


    struct MediaImportResult {
        int videoTrackIndex = -1;
        int videoClipIndex = -1;
        int audioTrackIndex = -1;
        int audioClipIndex = -1;
        double videoStartSec = 0.0;
        double audioStartSec = 0.0;
        double durationSec = 0.0;
    };

    struct MoveClipResult {
        bool moved = false;
        int trackIndex = -1;
        int clipIndex = -1;
        double actualStartSec = 0.0;
        QString reason;
    };

    struct MatchFrameResult {
        QString filePath;
        double sourceSec = 0.0;
        int trackIndex = -1;
        int clipIndex = -1;
    };

    // GUI のファイル追加と MCP の非対話取り込みが共有する入口。
    // requestedTrackIndex / requestedStartSec が -1 のときは既存の GUI 配置規則を使う。
    // kind: LinkedPair は従来どおり V/A の対で置く (GUI 既定)。Auto はファイルの
    // ストリーム構成で決め、映像の無いファイル (BGM / ナレーション) は音声トラック
    // だけへ置く。VideoOnly / AudioOnly は片側だけ置く。
    // 開けないファイル (動画/音声ストリームが無い) は false + err。
    enum class ImportMediaKind { LinkedPair, Auto, VideoOnly, AudioOnly };
    bool importMedia(const QString &filePath,
                     int requestedTrackIndex = -1,
                     double requestedStartSec = -1.0,
                     MediaImportResult *result = nullptr,
                     QString *err = nullptr,
                     ImportMediaKind kind = ImportMediaKind::LinkedPair,
                     const QString &anchorUid = QString());
    void addClip(const QString &filePath);
    void splitAtPlayhead();
    void moveSelectedClipToPlayhead(bool tail);
    void selectClipsWithSameLabel();
    void setLinkedSelectionEnabled(bool enabled) { m_linkedSelectionEnabled = enabled; }
    bool linkedSelectionEnabled() const { return m_linkedSelectionEnabled; }
    // US-605: reuse AV link identity without changing existing edit semantics.
    // Linked-selection OFF suppresses selection propagation only; linked drag
    // and trim retain AV behavior. Multi-member cross-track drops are Wave 8.
    struct GroupClipTarget { bool audio; int trackIndex; int clipIndex; };
    QVector<GroupClipTarget> selectedGroupClipTargets() const;
    bool canGroupClips(const QVector<GroupClipTarget> &clips, QString *error = nullptr) const;
    bool setClipGrouping(const QVector<GroupClipTarget> &clips, bool grouped,
                         QString *error = nullptr);
    enum class LayerArrangement { Left, HorizontalCenter, Right, Top, VerticalCenter, Bottom,
                                  DistributeHorizontal, DistributeVertical };
    QVector<GroupClipTarget> selectedArrangementTargets() const;
    bool canArrangeSelectedLayers(LayerArrangement arrangement) const;
    bool arrangeSelectedLayers(LayerArrangement arrangement);
    void selectAllClips();
    void selectClipsFromPlayhead(bool forward);
    void bladeAllTracksAtPlayhead();
    // Wave 36: all-track blade ripple-cut before/after playhead (closes gap across unlocked tracks, 1 Undo).
    bool rippleTrimBeforePlayhead();
    bool rippleTrimAfterPlayhead();
    // Wave 36: ripple-insert a clip at timeSec on the target track, splitting any
    // straddling clip and shifting downstream clips right by clip.effectiveDuration() (1 Undo).
    bool rippleInsertClipAtTime(bool audio, int trackIndex, const ClipInfo &clip,
                                double timeSec, QString *errorOut = nullptr);
    void duplicateSelectedClips();
    void nudgeSelectedClips(int frames);
    void closeAllGaps();
    void setNudgeFrameRate(double fps);
    // ---- index 指定の編集 (MCP / スクリプト経路) ----
    // GUI 経路と同じ「snapshot -> 変更 -> remap -> saveUndoState」の順序を
    // 内部で守る。選択状態には依存しない。失敗時は *err を埋めて false を返し、
    // タイムラインを一切変更しない (undo エントリも積まない)。
    // audio=false なら video トラック、true なら audio トラックの trackIndex。
    bool splitClipByIndex(bool audio, int trackIndex, int clipIndex,
                          double timelineSeconds, QString *err);
    bool deleteClipByIndex(bool audio, int trackIndex, int clipIndex,
                           bool ripple, QString *err);
    bool moveClipByIndex(bool audio, int trackIndex, int clipIndex,
                         double newStartSec, double *settledStartSec, QString *err);
    bool moveClipByIndex(bool audio, int trackIndex, int clipIndex,
                         double newStartSec, int newTrackIndex,
                         MoveClipResult *result, QString *err);
    // applyToLinked=true のとき、同じ linkGroup のクリップ (対になる V/A) にも同じ
    // 値を設定する (speed のように実尺が変わるプロパティの同期用)。1 操作 = 1 Undo。
    bool setClipPropertyByIndex(bool audio, int trackIndex, int clipIndex,
                                const QString &property, double value, QString *err,
                                bool applyToLinked = false);
    bool setClipReversed(TrackKind kind, int trackIndex, int clipIndex,
                         bool reversed, bool applyToLinked = true);
    bool setClipAutoOrientEnabled(TrackKind kind, int trackIndex, int clipIndex,
                                  bool enabled);
    // US-1509: orient-towards-camera of video clip (trackIndex, clipIndex); one undo point
    // when the value changes; false when the clip does not exist or its track is locked.
    bool setClipAutoOrientToCamera(int trackIndex, int clipIndex, bool enabled);
    // US-1504: the wiggle of video clip (trackIndex, clipIndex). One undo point when the
    // value differs from the current one (toJson() compared), none otherwise; false when
    // the clip does not exist or its track is locked.
    bool setClipWiggle(int trackIndex, int clipIndex, const wiggle::WiggleParams &params);
    // US-1505: the expression bindings of video clip (trackIndex, clipIndex), with the
    // same undo rule as setClipWiggle (toJson() compared).
    bool setClipExpressions(int trackIndex, int clipIndex,
                            const exprbind::ClipExpressionBindings &bindings);
    // US-1706: the 3D text config / brush data of video clip (trackIndex, clipIndex)
    // (empty = none), with the same undo rule as setClipWiggle (JSON compared).
    bool setClipText3DConfig(int trackIndex, int clipIndex, const QJsonObject &config);
    bool setClipBrushData(int trackIndex, int clipIndex, const QJsonObject &brushData);
    // US-1505: the audio-level snapshot expressions read (audioLevel()). The one read
    // point: on the UI thread, a snapshot older than audioClipGeneration() (or none)
    // is rebuilt first through the rebuild hook; any other thread (the export render
    // threads) only atomic_loads the current one. Null = audio level 0 (no hook: a
    // file-backed export Timeline, or nothing published yet).
    std::shared_ptr<const audiokf::ExprAudioEnv> expressionAudioEnvForRead() const;
    // The audioLevel() sampler of clip (timeline start clipStartSec) built from
    // expressionAudioEnvForRead() (empty when there is no snapshot).
    std::function<double(double)> expressionAudioLevelSampler(const ClipInfo &clip,
                                                              double clipStartSec) const;
    // US-1709: a new snapshot of this Timeline's audio tracks (clips by value, cache,
    // the current clip generation), on the thread that edits this Timeline. MainWindow's rebuild and the Timeline
    // a file-based render job loads (RenderQueue::resolveTimeline) publish it.
    std::shared_ptr<const audiokf::ExprAudioEnv> buildExpressionAudioEnv(
        std::shared_ptr<audiokf::EnvelopeCache> cache) const;
    // Publishes a snapshot (std::atomic_store); MainWindow's rebuild calls it.
    void setExpressionAudioEnv(std::shared_ptr<const audiokf::ExprAudioEnv> env);
    // The rebuild MainWindow registers (UI thread). Called only by
    // expressionAudioEnvForRead() and ensureExpressionAudioEnvCurrent().
    void setExpressionAudioEnvRebuildHook(std::function<void()> hook);
    // UI thread: rebuilds the snapshot now when it is older than the clip generation
    // (RenderQueue::startNextJob, before a job starts rendering).
    void ensureExpressionAudioEnvCurrent();
    // Monotonic per-Timeline counter: +1 on every clip-list write of any track
    // (TimelineTrack::mutableClips / setClips), track add / remove / move and
    // restoreState. Read on the UI thread only.
    quint64 audioClipGeneration() const { return m_clipGeneration; }
    // Includes visibility and pending sequence edits before the debounce fires.
    quint64 previewSequenceGeneration() const { return m_previewSequenceGeneration; }
    // Selftest entry to the private unlinkClipGroup.
    void unlinkClipGroupForTest(int linkGroup) { unlinkClipGroup(linkGroup); }
    // タイムライン時刻からソース時刻を引く。選択中の動画トラックを優先し、
    // 該当しなければ V1 を検索する。ClipInfo の共通 speed/reverse/remap 写像を使う。
    bool matchFrame(double timelineSec, MatchFrameResult *result,
                    QString *errorOut = nullptr) const;
    // US-307: replace one video clip atomically, preserving carrier indices.
    bool replaceRenderedClip(int trackIndex, int clipIndex, const ClipInfo &clip,
                             const QString &description);
    // 素材だけを差し替え、トリム・配置・エフェクト等は維持する。新素材が短い場合は
    // 収まる長さまで短縮し、messageOut に警告を返す。成功時は Undo 1 回。
    bool replaceClipMedia(TrackKind kind, int trackIndex, int clipIndex,
                          const QString &newPath,
                          const QString &newDisplayName,
                          double newSourceDurationSec,
                          QString *messageOut = nullptr);
    // 参照切れメディアの一括再リンク。filePath と lutFilePath を active / nested
    // sequence 全体で置換し、マット・親子 carrier を維持したまま 1 Undo にまとめる。
    bool relinkMediaPaths(const QHash<QString, QString> &oldToNew,
                          QString *errorOut = nullptr,
                          const std::function<bool(
                              const QHash<QString, QString> &)> &relinkSidecars = {});
    bool setClipEnabled(TrackKind kind, int trackIndex, int clipIndex, bool enabled);
    bool setClipLabel(TrackKind kind, int trackIndex, int clipIndex, ClipLabel label);
    bool selectClipByIndex(bool audio, int trackIndex, int clipIndex, QString *err);
    void clearSelection();
    bool freezeFrameAtPlayhead(TimelineTrack *track = nullptr, int clipIndex = -1);
    // US-1203: in storyline mode a delete also closes the V1 gap it leaves (V1
    // only); leaveGap (the lift action) keeps the HEAD delete in either mode.
    void deleteSelectedClip(bool leaveGap = false);
    void rippleDeleteSelectedClip();
    bool closeGapAt(TimelineTrack *track, double timeSec);
    bool hasSelection() const;
    bool hasAnySelection() const;

    // Copy / Paste
    void copySelectedClip();
    void pasteClip();
    bool hasClipboard() const { return m_clipboard.has_value(); }

    // Undo / Redo
    void undo();
    void redo();
    bool canUndo() const;
    bool canRedo() const;
    // True while restoreState (undo / redo / history jump) is running.
    bool isRestoringState() const { return m_restoringState; }
    // True while createSequence switches to the new sequence: its undo point covers the switch.
    bool isSwitchingInsideUndoPoint() const { return m_switchingInsideUndoPoint; }
    // External index owners participate in the same undo transaction.
    void setExternalTrackStateHooks(std::function<QJsonObject()> collect,
                                    std::function<void(const QJsonObject&)> apply);
    // Call once before a compound edit that changes tracks without recording undo.
    void captureExternalTrackStateForCompoundEdit();
    // Bus routing undo carrier: currentState() stores provider() in
    // TimelineState::audioBusRouting and restoreState() hands a non-empty one to
    // applier() on every undo / redo. MainWindow keeps the routing SSOT.
    void setBusRoutingBridge(std::function<QJsonObject()> provider,
                             std::function<void(const QJsonObject&)> applier);
    // US-1302: position-keyed sidecar carrier: currentState() stores collect() in
    // TimelineState::sidecarState and restoreState() hands a non-empty one to
    // apply() on every undo / redo, before the clips are replaced (apply reads
    // the clips it leaves). MainWindow keeps the sidecars.
    void setSidecarStateHooks(std::function<QJsonObject()> collect,
                              std::function<void(const QJsonObject&)> apply);
    // US-1302: changes on every track removal / move / add (and is restored with
    // the state), so equal values mean the track indices name the same tracks.
    quint64 trackStructureRevision() const { return m_trackStructureRevision; }
    // Catch-all for edits that record no undo point (matte dialog, bus panel):
    // folds currentState() into the current undo entry and drops the redo stack.
    void absorbIntoCurrentUndoPoint();
    // MCP の各変更ツールが、検証済みの 1 操作を正確な説明で記録するための入口。
    // US-1201: every undo point goes through here (or absorbIntoCurrentUndoPoint):
    // reconcileConnectedClips() runs first, then the post-edit state is saved and
    // the connection baseline is taken.
    // Synchronous timeline edits only. Defer history until the callback succeeds.
    bool runAtomicEdit(const QString &label, const std::function<bool()> &edit);
    void saveUndoState(const QString &description, const QVector<Marker> &addedMarkers = {},
                   const QVector<Marker> &removedMarkers = {});
    // US-2216: an undo burst (video drag / motion) keeps the state its last write left and takes
    // its point later. captureUndoSnapshot() is that state (pending key remap emitted, no
    // reconcile); saveUndoSnapshot() pushes it as a point without reconcile and without
    // aboutToSaveUndoState, so the push cannot re-enter the flush that calls it.
    TimelineState captureUndoSnapshot();
    void saveUndoSnapshot(const TimelineState &snapshot, const QString &label);

    // US-1201 primary-storyline connections. connectClip gives every member of
    // the target's link group the same anchorUid (a clip on videoTracks()[0])
    // and an offset taken from the current positions; V1 clips cannot connect.
    // One undo point each. False with *err set (state unchanged) on rejection.
    bool connectClip(TrackKind kind, int trackIndex, int clipIndex,
                     const QString &anchorUid, QString *err = nullptr);
    bool disconnectClip(TrackKind kind, int trackIndex, int clipIndex,
                        QString *err = nullptr);
    // US-1202: connect the clip (and its link group) to the V1 clip overlapping
    // its start, else the V1 clip just before it; rejected with *err when
    // there is none. One undo point, 「主ストーリーラインに接続」.
    bool connectToStoryline(TrackKind kind, int trackIndex, int clipIndex,
                            QString *err = nullptr);
    // US-1202: holds the flag only (no UI, save or undo here; US-1203 adds
    // those). While true, a media file or a clip dropped on V2+ / A tracks is
    // connected to the V1 clip under the drop. Default false.
    // US-1203: the magnetic primary storyline. While true, inserts (a clip
    // dropped on V1, paste, 3-point insert), deletes, in-V1 moves and ripple
    // trims change V1 only and keep it gap-free; the linked audio of a V1 clip
    // follows it (implicit connection, reconcile). Not part of TimelineState.
    void setStorylineMode(bool on) { m_storylineMode = on; }
    bool storylineMode() const { return m_storylineMode; }
    // US-1203: sets every leadInSec of `track` to 0 (no undo point). False when
    // nothing changed or the track is locked.
    bool closeGapsOnTrack(TimelineTrack *track);
    // US-1203 storyline entries for TimelineTrack (no undo point of their own).
    // Inserts `clip` into V1 at the insert point for timelineSec (the end of the
    // clip it falls in), pushing V1 only; returns the index, *landedSec its start.
    int storylineInsertClip(TimelineTrack *v1, double timelineSec, const ClipInfo &clip,
                            double *landedSec = nullptr);
    // Takes V1 clip clipIndex out and inserts it at its start + deltaSec (an
    // in-V1 drag released in storyline mode); false when the order and the
    // positions did not change.
    bool storylineMoveClip(TimelineTrack *v1, int clipIndex, double deltaSec);
    // US-1202 media drop entry: TimelineTrack::dropEvent hands a text/uri-list
    // drop on a V2+ / A track here while storylineMode() is on. Imports the file
    // at dropTimeSec on that track, connected to the V1 clip under the drop
    // (a V1 drop is a storyline insert at the drop point with its audio placed via
    // storylineAudioSlot; locked tracks are refused with 「ロック中のトラックには配置できません」,
    // no free audio track with 「音声を置ける空きトラックがありません」, and mode-off
    // drops are refused, all with *err; a drop with no V1 clip under it is imported
    // unconnected).
    bool dropMediaOnTrack(TimelineTrack *track, const QString &filePath,
                          double dropTimeSec, QString *err = nullptr);
    // Connect a clip a cross-track drop just placed (storyline mode, V2+ / A);
    // no undo point of its own (the drop's interactionCompleted takes it).
    void autoConnectDroppedClip(TimelineTrack *track, int clipIndex);
    // US-1202 overlay: connection lines and badges for every connected clip,
    // plus the follow preview while a V1 clip is dragged. Draws nothing when no
    // clip is connected. `painter` is in m_tracksWidget coordinates.
    void paintConnections(QPainter &painter) const;
    void updateConnectionOverlay();
    // US-1408 offline badge. m_offlinePaths caches path -> missing and paint only
    // reads it. setOfflinePaths() replaces the whole cache (every current clip path
    // is judged: in `missing` = true, otherwise false). refreshOfflinePathsForUnknown()
    // judges only clip paths the cache has not seen (undo / redo, sequence switch).
    // Empty, null-object and nested-sequence paths are never badged.
    void setOfflinePaths(const QStringList &missing);
    void refreshOfflinePathsForUnknown();
    bool isPathOffline(const QString &path) const { return m_offlinePaths.value(path, false); }
    int offlineClipCount() const;
    // Read-only probes for selftests: cached keys and the number of paths judged
    // by refreshOfflinePathsForUnknown() so far.
    QStringList offlineCachedPaths() const { return m_offlinePaths.keys(); }
    int offlineProbeCount() const { return m_offlineProbeCount; }
    // Non-modal connection warnings (detached connections). MainWindow shows the
    // newest in the status bar on connectionWarningsChanged; selftests and MCP
    // drain them with takeConnectionWarnings.
    QStringList connectionWarnings() const { return m_connectionWarnings; }
    QStringList takeConnectionWarnings();
    // US-1214 test seam: true stops the reconcile from re-deriving the offset
    // of a connected clip whose uid is new (design r4 §6-4 (3)); its stored
    // offset then places it. Selftests only; default false.
    void setRederiveDisabledForTest(bool disabled) { m_rederiveDisabledForTest = disabled; }

    // Snap
    void setSnapEnabled(bool enabled);
    bool snapEnabled() const;
    qint64 findSnapTarget(qint64 candidateUs, int *outScreenX) const;
    void triggerSnapLine(int screenX);
    int snapLineX() const;
    int snapLineAlpha() const;

    // SnapEngine
    SnapEngine &snapEngine() { return m_snapEngine; }
    const SnapEngine &snapEngine() const { return m_snapEngine; }

    // Track access for SnapEngine collection
    const QVector<TimelineTrack *> &videoTracks() const { return m_videoTracks; }
    const QVector<TimelineTrack *> &audioTracks() const { return m_audioTracks; }
    // US-1313 / US-1403: the track a link-group member on tracks[memberTrack]
    // moves to when a clip of the same kind is dropped from tracks[dragSourceIdx]
    // onto tracks[destIdx]: the same offset, clamped at 0; it stays (returns
    // memberTrack) with an unknown source, into the storyline, or when either
    // track is locked. Shared by handleCrossTrackLinkedDrop and acceptClipDrop.
    static int sameKindLinkTarget(const QVector<TimelineTrack *> &tracks, int memberTrack, int destIdx,
                                  int dragSourceIdx, bool intoStoryline);

    // EPIC-7/NEST-1: multiple named sequences in a project. The active
    // sequence remains mirrored into the legacy video/audio track arrays so
    // single-sequence projects and old readers stay compatible.
    QVector<TimelineSequence> sequences() const;
    // UI/API snapshot includes the implicit root without enabling nesting.
    QVector<TimelineSequence> sequenceList() const;
    bool renameSequence(const QString &id, const QString &name);
    // Wave 35: per-sequence resolution & FPS settings. Pass (0, 0, 0.0) to clear
    // custom settings and inherit the project config. Records 1 Undo step.
    bool setSequenceSettings(const QString &sequenceId, int width, int height, double fps);
    bool createSequenceWithSettings(const QString &name, int width, int height, double fps);
    void effectiveSequenceSettings(const QString &sequenceId,
                                   int &widthOut, int &heightOut, double &fpsOut) const;
    void activeSequenceEffectiveSettings(int &widthOut, int &heightOut, double &fpsOut) const;
    bool createSequence(const QString &name);
    // Atomically create, populate and activate a sequence (one undo entry).
    // Generic interchange import entry: accepts offline ClipInfo paths without probing.
    // Undo restores the previously active sequence and the entire sequence store.
    bool createSequence(const QString &name, const QVector<QVector<ClipInfo>> &videoTracks,
                        const QVector<QVector<ClipInfo>> &audioTracks);
    // Also stores a per-sequence resolution / fps override and can add project markers
    // in the same undo step. (0, 0, 0.0) inherits the project config.
    bool createSequence(const QString &name, const QVector<QVector<ClipInfo>> &videoTracks,
                        const QVector<QVector<ClipInfo>> &audioTracks,
                        int width, int height, double fps,
                        const QVector<Marker> &markers = {});
    bool createSequenceFromClip(const ClipInfo &clip);
    bool createSequenceFromMedia(const QString &filePath, const QString &displayName = QString());
    double projectFrameRate() const { return m_projectFrameRate; }
    // US-1504: the project canvas set by setProjectOutputConfig (EvalEnv.canvas).
    QSize projectOutputSize() const { return QSize(m_projectWidth, m_projectHeight); }
    QString activeSequenceId() const { return m_activeSequenceId; }
    void setSequences(const QVector<TimelineSequence> &sequences,
                      const QString &activeSequenceId = QString());
    bool addSequence(const TimelineSequence &sequence);
    bool setActiveSequence(const QString &sequenceId);
    // US-2005: the roto / matte / parent sidecars of the sequences that are not
    // active, parked by setActiveSequence and restoreState (never in the store).
    // US-2110: the adjustment layers are parked with them.
    struct SequenceSidecars {
        QHash<QString, RotoClipEntry> roto;
        QHash<QString, TimelineTrackMatteEntry> matte;
        QHash<QString, QString> parent;
        QVector<AdjustmentLayer> adjustments;
    };
    QHash<QString, SequenceSidecars> parkedSidecarsBySequence() const { return m_parkedSidecarsBySequence; }
    // Replaces the table (project load); the active sequence's entry is dropped.
    void setParkedSidecarsBySequence(QHash<QString, SequenceSidecars> parked);
    ClipInfo makeSequenceClip(const QString &sequenceId,
                              const QString &displayName = QString()) const;
    bool addSequenceClip(const QString &sequenceId, int videoTrackIndex = 0);

    // Marker integration
    void setMarkerManager(MarkerManager *mm) { m_markerManager = mm; }
    MarkerManager *markerManager() const { return m_markerManager; }

    // --- Timeline markers (Premiere Pro / DaVinci Resolve parity) ---
    // Independent of the legacy MarkerManager/SnapEngine pipeline. Owns a
    // monotonic id counter so ids survive save/load and can be referenced
    // from a future markers-panel UI without churn. Spec acceptance #1-4.
    int addMarker(qint64 timelineUs, const QString &label,
                  QColor color = QColor(QStringLiteral("#ff5050")));

    // PV-B: クリップ操作の公開エントリ(クリップ右クリックメニューと
    // プレビュー右クリックメニューで共有する SSOT)。
    void applySnsFitToClip(TimelineTrack *track, int clipIndex,
                           bool contain, bool cover, const QString &undoLabel);
    void applySilenceCutToClip(TimelineTrack *track, int clipIndex);
    void applyBeatMarkersToClip(TimelineTrack *track, int clipIndex);
    // Beat-boundary music remix. Plan times are local timeline seconds in the
    // selected audio clip. The optional ripple flag keeps the existing
    // downstream clips fixed when false (the default).
    bool applyMusicRemix(int trackIndex, int clipIndex,
                         const remix::Plan &plan, bool ripple = false,
                         QString *errorOut = nullptr);
    // Replace one audio clip's gain automation with a dialogue-leveler
    // envelope. Times are clip-local timeline seconds; one call is one undo.
    bool applyDialogueLevel(int trackIndex, int clipIndex,
                            const QVector<AudioGainPoint> &envelope,
                            QString *errorOut = nullptr);
    // 再生ヘッド直下の V1 クリップを解決(見つかれば true)。
    bool clipUnderPlayhead(TimelineTrack *&outTrack, int &outClipIndex) const;
    bool removeMarker(int id);
    bool updateMarker(int id, const Marker &updated);
    // MK-1: turn a point marker into a span (duration) marker, or back to a
    // point (durationUs == 0). Premiere "duration marker" parity. Finds the
    // marker by id, writes durationUs, repaints the lane and emits
    // markersChanged(). No-op if no marker with that id exists.
    void setMarkerDuration(int markerId, qint64 durationUs);
    Marker markerById(int id) const;
    const QVector<Marker> &markers() const { return m_markersData; }
    QVector<Marker> markersInRange(qint64 startUs, qint64 endUs) const;
    int nextMarkerAfter(qint64 timelineUs) const;   // returns id, -1 if none
    int prevMarkerBefore(qint64 timelineUs) const;  // returns id, -1 if none
    // Replace the entire marker list (used on project load). Resets the
    // monotonic id counter to max(existing ids)+1 so new markers don't
    // collide with serialized ids.
    void setMarkers(const QVector<Marker> &markers);

    // --- Adjustment layers (Premiere/Photoshop parity) ---
    // Stored unsorted; ordering is dictated by the layer's `trackIndex`
    // and stack position which composeAdjustmentLayersAt() resolves at
    // render time. Mutations emit adjustmentLayersChanged() so future
    // panel UI re-syncs without manual hooks.
    int addAdjustmentLayer(const AdjustmentLayer &layer);   // returns id
    bool removeAdjustmentLayer(int id);
    bool updateAdjustmentLayer(int id, const AdjustmentLayer &layer);
    const QVector<AdjustmentLayer> &adjustmentLayers() const { return m_adjustmentLayers; }
    AdjustmentLayer adjustmentLayerById(int id) const;
    // Replace the entire adjustment layer list (used on project load).
    // Resets the monotonic id counter to max(existing ids)+1.
    void setAdjustmentLayers(const QVector<AdjustmentLayer> &layers);

    // AudioMixer integration for undo/restore of track gains
    void setAudioMixer(AudioMixer *mixer) { m_audioMixer = mixer; }
    AudioMixer *audioMixer() const { return m_audioMixer; }

    // Zoom
    void zoomIn();
    void zoomOut();
    void zoomToFitSequence();
    bool zoomToSelection();
    // Rows are zero-based: V1..Vn followed by A1..An (including excluded rows).
    void selectClipsInRange(double startSec, double endSec, int firstRow, int lastRow, bool additive);
    void setZoomLevel(double pixelsPerSecond);

    // I/O markers
    void markIn();
    void markOut();
    double markedIn() const { return m_markIn; }
    double markedOut() const { return m_markOut; }
    bool hasMarkedRange() const { return m_markIn >= 0 && m_markOut > m_markIn; }

    // Multi-track
    void addVideoTrack(bool recordUndo = true);
    // Insert a VFX footage clip at the current playhead on an upper video
    // track. Empty upper tracks are preferred; a new upper track is created
    // when the playhead is occupied everywhere.
    bool insertVfxFootageAtPlayhead(const ClipInfo &clip,
                                    int *trackIndex = nullptr,
                                    int *clipIndex = nullptr);
    void addAudioTrack(bool recordUndo = true);
    // New Project: drop the tracks past the construction-time counts, last first, with no
    // undo point (the caller replaces the whole project right after).
    static constexpr int kDefaultVideoTracks = 1;
    static constexpr int kDefaultAudioTracks = 1;
    void resetTracksToDefault();
    bool removeTrack(bool audio, int index, QString *err = nullptr);
    bool requestRemoveTrack(bool audio, int index);
    int activeVideoTrackIndex() const { return m_activeVideoTrackIndex >= 0
        ? m_activeVideoTrackIndex : 0; }
    bool moveTrack(bool audio, int from, int to, QString *err = nullptr);
    // Force every audio row to repaint. Used after global UI state changes
    // (e.g. the volume-envelope edit-mode toggle) so the overlay flips
    // visibility on every track at once.
    void repaintAudioTracks();
    // Pro-NLE-style auto-ducking. Treats every clip on `voiceTrackIdx` as
    // a "voice" range and writes a per-clip volumeEnvelope on every OTHER
    // audio track that overlaps the range so the BGM dips by `duckGain`
    // (linear) for the duration of each voice clip, ramping in/out over
    // attack/release seconds. Silently no-ops if voiceTrackIdx is out of
    // range or that track has no clips.
    void applyDuckingFromTrack(int voiceTrackIdx,
                               double duckGain = 0.25,
                               double attackSec = 0.20,
                               double releaseSec = 0.40);
    int videoTrackCount() const { return m_videoTracks.size(); }
    int audioTrackCount() const { return m_audioTracks.size(); }
    // MCP ツールが index 指定で操作するために追加。該当しない index は nullptr。
    TimelineTrack *trackAt(bool audio, int index) const {
        const auto &tracks = audio ? m_audioTracks : m_videoTracks;
        return index >= 0 && index < tracks.size() ? tracks.at(index) : nullptr;
    }
    bool setTrackLocked(TrackKind kind, int trackIndex, bool locked);
    bool setTrackCustomName(bool audio, int idx, const QString &name, QString *err = nullptr);
    bool setTrackColor(bool audio, int idx, const QColor &color, QString *err = nullptr);
    bool setTrackAppearance(bool audio, int idx, const QString &name, const QColor &color,
                            QString *err = nullptr);
    QJsonObject trackFlagsToJson() const;
    void applyTrackFlagsFromJson(const QJsonObject &flags);

    // Track row height (applied to all tracks AND their header widgets)
    void setTrackHeight(int h);
    int trackHeight() const { return m_trackHeight; }
    void increaseTrackHeight();
    void decreaseTrackHeight();

    // Clip speed & volume
    void setClipSpeed(double speed);
    void setClipVolume(double volume, bool recordUndo = true);
    void setClipPan(double pan, bool recordUndo = true);
    // US-1110: per-clip EQ of audio track audioTrackIdx (0 = A1), clip clipIdx.
    // Addressed by the audio clip itself, not by the V1 selection.
    void setClipEq(int audioTrackIdx, int clipIdx, bool enabled,
                   const trackfx::EqSettings &eq, bool recordUndo = true);

    // Per-clip speed-ramp (variable speed curve). Operates on V1 by clip
    // index. Returns the identity ramp for invalid indices so callers can
    // safely query without bounds-checking. setSpeedRamp re-emits the
    // playback sequences so VideoPlayer / AudioMixer pull the new ramp on
    // their next pass.
    const speedramp::SpeedRamp &speedRamp(int clipIndex) const;
    void setSpeedRamp(int clipIndex, const speedramp::SpeedRamp &ramp);

    // Phase 3: Color correction, effects, keyframes
    void setClipColorCorrection(const ColorCorrection &cc);
    void setClipColorCorrection(int trackIdx, int clipIdx,
                                const ColorCorrection &cc);
    bool setClipLut(int trackIdx, int clipIdx, const QString &lutFilePath,
                    double intensity, QString *err = nullptr);
    void setClipLayerStyle(const LayerStyle &style);
    void setClipLayerStyle(int trackIdx, int clipIdx, const LayerStyle &style);
    void setClipLayerMaterial(const LayerMaterial &material);
    void setClipLayerMaterial(int trackIdx, int clipIdx,
                              const LayerMaterial &material,
                              bool recordUndo = false);
    // Normalized pins; preview is temporary, set records one undo entry.
    void setClipPuppetPins(int trackIdx, int clipIdx, const QVector<WarpPin> &pins);
    void previewClipPuppetPins(int trackIdx, int clipIdx, const QVector<WarpPin> &pins);
    // Normalized source mesh; one undo entry per changed grid.
    void setClipMeshWarp(int trackIdx, int clipIdx, const MeshGrid &grid);
    void previewClipMeshWarp(int trackIdx, int clipIdx, const MeshGrid &grid);
    void resetClipMeshWarp(int trackIdx, int clipIdx, int rows, int cols);
    // Shape-clip UI edits shapes[0]. Live changes do not create undo entries.
    void setClipShapeModifiers(int trackIdx, int clipIdx,
                               const ShapeModifiers &modifiers, bool recordUndo);
    // Attach a transition to the currently selected clip. FadeIn writes to
    // the clip's leadIn slot (start-of-clip); every other type writes to
    // trailOut (end-of-clip / boundary to next clip).
    void applyTransitionToSelected(const Transition &t);
    // Reset both leadIn and trailOut on the selected clip back to None.
    void clearTransitionsOnSelected();
    void setClipEffects(const QVector<VideoEffect> &effects);
    void setClipEffectsAndKeyframes(int trackIdx, int clipIdx,
                                    const QVector<VideoEffect> &effects,
                                    const KeyframeManager &km);
    void setClipKeyframes(const KeyframeManager &km);
    bool setClipKeyframes(TrackKind kind, int trackIndex, int clipIndex,
                          const KeyframeManager &km);
    bool applyDynamicZoom(TrackKind kind, int trackIndex, int clipIndex,
                          const dynzoom::Rect& start, const dynzoom::Rect& end,
                          dynzoom::Easing easing);
    ColorCorrection clipColorCorrection() const;
    LayerStyle clipLayerStyle() const;
    LayerStyle clipLayerStyle(int trackIdx, int clipIdx) const;
    LayerMaterial clipLayerMaterial() const;
    LayerMaterial clipLayerMaterial(int trackIdx, int clipIdx) const;
    QVector<VideoEffect> clipEffects() const;
    KeyframeManager clipKeyframes() const;
    double selectedClipDuration() const;
    // Index of the selected clip on V1 (delegates to m_videoTrack); -1 if none.
    int selectedVideoClipIndex() const;

    // SM-3: アクティブ動画トラック (先頭 V1) へ委譲する 3点編集ラッパー。
    // ソースモニターから組み立てた ClipInfo を timelineStartSec に Insert / Overwrite で
    // 配置し、saveUndoState で 1 操作 = 1 Undo にまとめる。
    bool insertClip3PointActive(double timelineStartSec, const ClipInfo &clip);
    bool overwriteClip3PointActive(double timelineStartSec, const ClipInfo &clip);

    // Insert a five-second media-less shape clip on the selected video track
    // at the current playhead. Returns false when no usable track/shape exists.
    // The complete mutation is recorded as exactly one undo operation.
    bool insertShapeClipAtPlayhead(const ClipInfo &clip);

    // TB-3: アクティブ動画トラック (m_activeVideoTrackIndex、無ければ先頭 V1) の
    // タイムライン時間範囲 [startSec, endSec) をリップル削除する薄いラッパー。
    // 文字起こし駆動編集ダイアログが複数の削除区間を適用する際は、インデックス/
    // 時刻ズレを避けるため呼び出し側が降順 (後ろの区間から) で呼ぶ前提でよいが、
    // 単一区間の正しさはここで保証する。1 操作 = 1 Undo (saveUndoState)。
    void rippleDeleteTimeRangeActive(double startSec, double endSec);

    // TR-3: アクティブ動画トラックの現在選択中クリップへ trimops の
    // トリムを適用する薄いラッパー。Roll は選択クリップとその次クリップの編集点
    // として扱う。成功時は 1 操作 = 1 Undo (saveUndoState) でまとめ true を返す。
    // 選択無し / 動画トラック無し / 境界違反なら false + errorOut に日本語理由。
    bool applyTrimActive(trimops::TrimType type, double deltaSec,
                         QString *errorOut = nullptr);

    // track の clip[clipIndex] へトリムを適用し、同じ linkGroup を持つ他トラックの
    // クリップ (V/A リンク) にも同じ種別・同じ delta を適用する。片方が境界違反なら
    // 両方とも変更前に戻して false + errorOut。undo は積まない (呼び出し側の責務)。
    bool applyTrimLinked(TimelineTrack *track, int clipIndex,
                         trimops::TrimType type, double deltaSec,
                         QString *errorOut = nullptr);

    // Audio
    void addAudioFile(const QString &filePath);
    void insertAudioClipAtPlayhead(const QString &wavPath, int trackIdx = 2);
    bool replaceAudioClipMedia(int trackIdx, int clipIdx,
                               const QString &wavPath);
    void toggleMuteTrack(int audioTrackIndex);
    void toggleSoloTrack(int audioTrackIndex);
    void normalizeAudioClipPeak(int trackIdx, int clipIdx);
    // Audio-only transition APIs. Crossfade requires adjacent clips A/B and
    // writes the same CrossDissolve duration to A.trailOut and B.leadIn.
    // Fade changes only the requested edge of the requested clip. Each
    // successful call records exactly one undo state.
    bool applyAudioCrossfade(int trackIndex, int clipIndexA,
                             double durationSec,
                             QString *errorOut = nullptr);
    bool applyAudioFade(int trackIndex, int clipIndex,
                        AudioFadeEdge edge, double durationSec,
                        QString *errorOut = nullptr);

    void setPlayheadPosition(double seconds);
    // Chase mode — re-centres the viewport on the playhead when it leaves
    // the central 50% comfort band. Called automatically from
    // setPlayheadPosition while the user isn't dragging the playhead bar
    // (drag has its own pinning behaviour in resolvePlayheadDragX).
    void ensurePlayheadVisible();
    double playheadPosition() const { return m_playheadPos; }
    double totalDuration() const;
    const QVector<ClipInfo> &videoClips() const {
        static const QVector<ClipInfo> kEmpty;
        if (m_videoTracks.isEmpty() || !m_videoTracks.first())
            return kEmpty;
        return m_videoTracks.first()->clips();
    }
    // US-INT-4: V1-only stabilizer keyframe accessors. Returns empty for
    // out-of-range indices. setClipStabilizerKeyframes overwrites the
    // existing vector (the slot calls clear-then-write semantics).
    const QVector<StabilizerKeyframe> &clipStabilizerKeyframesAt(int clipIndex) const {
        static const QVector<StabilizerKeyframe> kEmpty;
        const auto &clips = videoClips();
        if (clipIndex < 0 || clipIndex >= clips.size())
            return kEmpty;
        return clips[clipIndex].stabilizerKeyframes;
    }
    // US-2202: `sourceSize` = the size the keys were analysed at.
    void setClipStabilizerKeyframes(int clipIndex, const QVector<StabilizerKeyframe> &kfs,
                                    const QSize &sourceSize = QSize());
    // Add a text overlay to V1's first clip, writing back via setClips so
    // the mutation actually persists. Used by MainWindow's Adobe-style text
    // tool. Returns true if an overlay was added.
    bool addTextOverlayToFirstVideoClip(const EnhancedTextOverlay &overlay);
    // [startSec, endSec) と重なる V1 の全クリップへ同じオーバーレイを追加する。
    // レンダラはその時刻にアクティブなクリップのオーバーレイだけを焼き込むため、
    // 区間をまたぐテキストは各クリップに持たせる。追加したクリップ index を返す
    // (重なるクリップが無ければ空で、何も変更しない)。1 操作 = 1 Undo。
    QVector<int> addTextOverlayToVideoClipsInRange(const EnhancedTextOverlay &overlay,
                                                   double startSec, double endSec);
    // Atomically replace only generated single-word captions on every V1
    // clip. Incoming times remain absolute timeline seconds so the active
    // clip renderer sees the same caption set across clip boundaries.
    bool applySingleWordCaptionOverlays(
        const QVector<EnhancedTextOverlay> &overlays,
        QString *errorMessage = nullptr);
    const QVector<EnhancedTextOverlay> &generatedCaptionOverlays() const {
        return m_generatedCaptionOverlays;
    }
    void restoreGeneratedCaptionOverlays(
        const QVector<EnhancedTextOverlay> &overlays) {
        m_generatedCaptionOverlays = overlays;
    }
    // Ordinary authored overlays (legacy V1 clip-0 owner) followed by the
    // project-level generated-caption set. Indices match the text-strip and
    // preview editing APIs below.
    QVector<EnhancedTextOverlay> timelineTextOverlays() const;
    // Convert source-media ASR timestamps into absolute V1 timeline time,
    // honoring trim in-points, clip speed, gaps and invertible time remaps.
    bool mapSourceCaptionTrackToTimeline(
        const caption::Track &sourceTrack,
        const QString &sourcePath,
        caption::Track *mappedTrack,
        QString *errorMessage = nullptr) const;
    // Update the text of an existing overlay on V1's first clip. Used by
    // click-to-edit when the user edits an existing overlay in place.
    bool updateTextOverlayText(int overlayIndex, const QString &newText);
    // Rewrite an existing overlay's rect (center-based normalized x/y,
    // normalized width/height). Returns false if the index is invalid.
    bool updateTextOverlayRect(int overlayIndex, double x, double y, double width, double height);
    // Apply a fully-mutated overlay (e.g. from TrackerLink) back into the
    // clip's TextManager without requiring a const_cast at the call site.
    bool applyTrackingToOverlay(int overlayIndex, const EnhancedTextOverlay &updated);
    // US-T35 update a V-track clip's per-clip video source transform.
    // trackIdx 0 = V1, 1 = V2, ... ; clipIdx is the clip position within
    // that track. Triggers sequenceChanged so VideoPlayer re-pulls the
    // new transform on the next advanceToEntry.
    bool setClipVideoTransform(int trackIdx, int clipIdx,
                               double scale, double dx, double dy);
    void setClipMotion(int trackIdx, int clipIdx,
                       const effectctrl::MotionState &motion);
    // Update an existing overlay's start/end time. Called from the timeline
    // text strip when the user drags an overlay's edge handle.
    bool updateTextOverlayTime(int overlayIndex, double startTime, double endTime,
                               bool createUndo = true);

    UndoManager *undoManager() const { return m_undoManager; }

    // Timeline 側のプロジェクト出力ジオメトリ複製を最新に保つ。currentState() が
    // undo スナップショットへ捕捉できるよう、MainWindow がプロジェクト設定変更時
    // (applyProjectConfig / プロジェクト読込)に呼ぶ。
    void setProjectOutputConfig(int width, int height, bool explicitOutput, double fps = 0.0);

    // Project-level Light3D state is carried by Timeline so every
    // renderFrameAt consumer (preview/export/smart-render fallback/nested
    // sequence) evaluates the same immutable-at-render snapshot.
    void setProjectCamera(const Camera3D &camera) { m_projectCamera = camera; }
    void setProjectCamera(const Camera3DState &camera) { setProjectCamera(Camera3D{camera}); }
    Camera3DState projectCamera() const { return m_projectCamera.camera(); }
    Camera3DState projectCameraAt(double sec) const {
        return m_projectCamera.hasAnimation() ? m_projectCamera.getCameraAt(sec)
                                              : m_projectCamera.camera();
    }

    void setProjectLights(const QVector<Light3D> &lights) { m_projectLights = lights; }
    QVector<Light3D> projectLights() const { return m_projectLights; }
    void setProjectLightViewPosition(const QVector3D &position) {
        m_projectLightViewPosition = position;
    }
    QVector3D projectLightViewPosition() const { return m_projectLightViewPosition; }

    void setClipParentEntries(const QHash<QString, QString> &entries);
    void setClipParent(const QString& childKey, const QString& parentKey);
    void clearClipParent(const QString& childKey);
    QHash<QString,QString> clipParentEntries() const;

    // Multi-clip playback: flatten all video tracks into a sorted, gap-aware
    // schedule with topmost-track-wins resolution (Premiere V1/V2 semantics).
    QVector<PlaybackEntry> computePlaybackSequence() const;
    QVector<QVector<OverlapInterval>> videoOverlapIntervals() const;
    static void applyOverlapTransitionsToIntervals(
        QVector<OverlapInterval> &intervals,
        const std::function<double(const OverlapInterval &)> &trailAvailable,
        const std::function<double(const OverlapInterval &)> &leadAvailable);
    QVector<PlaybackEntry> computeAudioPlaybackSequence() const;
    static void setAudioOverlapEnabledForTest(bool enabled);
    static int audioOverlapCallCountForTest();

    // Re-emit sequenceChanged / audioSequenceChanged with the current clip
    // graph. Called when an external source (proxy generation, proxy mode
    // toggle) changes the path resolution rules without altering the clip
    // structure itself, so VideoPlayer's setSequence wiring picks up the
    // new resolved paths.
    void refreshPlaybackSequence();

    // Project save/load support
    ProjectTrackClips allVideoTracks() const;
    ProjectTrackClips allAudioTracks() const;
    void restoreFromProject(const QVector<QVector<ClipInfo>> &videoTracks,
                            const QVector<QVector<ClipInfo>> &audioTracks,
                            double playhead, double markIn, double markOut, int zoom);
    void restoreFromProject(const ProjectTrackClips &videoTracks,
                            const ProjectTrackClips &audioTracks,
                            double playhead, double markIn, double markOut, int zoom);

    // TM-8: track-matte wiring. Timeline is the SSOT of the matte carrier
    // (MainWindow keeps no copy): MainWindow::configureTrackMatte and project
    // load write it here, as does RenderQueue::resolveTimeline after
    // rebuilding a parentless Timeline from a loaded project. Keyed by
    // "trackIdx:clipIdx" (== MainWindow::brushClipId ==
    // tlrender::renderClipId). renderFrameAt reads ONLY this — never a live
    // MainWindow off the worker thread (kills the C2 data race + C1
    // edit≠export divergence on the queue/file export path).
    void setTrackMatteEntries(const QHash<QString, TimelineTrackMatteEntry> &entries);
    // RM-3: return BY VALUE (a cheap Qt copy-on-write snapshot), NOT a
    // const reference. The RenderQueue worker thread reads this while the
    // GUI thread may call setTrackMatteEntries(); handing back a reference
    // let a reader observe a half-reassigned QHash (data race). A value
    // return atomically detaches a stable snapshot for the reader.
    QHash<QString, TimelineTrackMatteEntry> trackMatteEntries() const;
    // MainWindow's direct track->setClips edits use this one catch-all after
    // taking a pre-mutation snapshot. It updates roto, matte, and parents.
    void remapCarriersAfterExternalMutation(const TrackClipSnapshot &before);
    void setRotoEntries(const QHash<QString, RotoClipEntry> &entries);
    QHash<QString, RotoClipEntry> rotoEntries() const;
    void remapRotoEntriesAfterMutation(const TrackClipSnapshot &before);
    // US-1303: the clip keys ("t:i") one mutation changed. A key in oldToNew
    // moves, a key in dropped is gone, any other key stays. Identity pairs are
    // removed before the signal.
    struct ClipKeyRemap {
        QHash<QString, QString> oldToNew;
        QSet<QString> dropped;
        bool operator==(const ClipKeyRemap &o) const
        { return oldToNew == o.oldToNew && dropped == o.dropped; }
    };
    // The one emit point of clipKeysRemapped, called by the aligned roto remap,
    // remapCarriersByUid, remapCarriersAfterCrossTrackMove and the clipMoved
    // reorder (never by the TrackMatteKey helpers). A repeat of the last remap
    // on the same post-mutation clips (the paired helper sites) is not emitted.
    // Inside a ClipKeyRemapBatch it is composed and emitted when the batch closes.
    void notifyClipKeysRemapped(ClipKeyRemap remap);
    // Explicit cross-track carrier remaps on this Timeline (selftest): calls of
    // remapCarriersAfterCrossTrackMove, plus one per linked drop that moves a
    // video member (handleCrossTrackLinkedDrop's by-uid remap).
    quint64 crossTrackMoveRemapCountForTest() const { return m_crossTrackMoveRemapCount; }
    // US-1306: next link-group number that no V / A clip of the current
    // sequence uses (m_nextLinkGroup is not advanced by load / import).
    int allocateLinkGroup();
signals:
    void skimPreviewRequested(const QImage &image);
    void skimPreviewCleared();
    void trackIndicesRemapped(bool audio, QVector<int> oldToNew);
    // US-1303: once per mutation that changes video clip keys (not for undo /
    // redo or load, which keep the keys valid for the restored layout).
    void clipKeysRemapped(const Timeline::ClipKeyRemap &remap);
    void trackStateRestored();
    // US-2216: at the top of saveUndoState, before the edit's own point is taken, so a
    // pending burst point lands first with the state the burst left. US-2308: also at the top
    // of absorbIntoCurrentUndoPoint, right before it reads or replaces the current point.
    void aboutToSaveUndoState();
    // US-1408: at the success return of importMedia() (every GUI / MCP / drop
    // import) and of createSequence(name, tracks, tracks) with clips (GUI / MCP
    // EDL and FCPXML); MainWindow refreshes the offline cache.
    void mediaImported();
    void renderInPlaceRequested(int trackIndex, int clipIndex);
    void clipSelected(int index);
    void clipboardChanged();
    // V3 sprint — track-aware overload. emitted alongside the int-only
    // signal so MainWindow can drop its playhead heuristic and resolve
    // the (sourceTrack, sourceClipIndex) directly.
    void clipEffectsBadgeClicked(int clipIndex);
    void clipSelectedOnTrack(int trackIdx, int clipIdx);
    void effectDropped(int trackIdx, int clipIdx, const QString &entryId);
    void scrubPositionChanged(double seconds);
    void positionChanged(double seconds);
    void sequenceChanged(const QVector<PlaybackEntry> &entries);
    void sequencesChanged();
    // Wave 35: emitted when a sequence's per-sequence resolution/FPS changes.
    void sequenceSettingsChanged(const QString &sequenceId, int width, int height, double fps);
    // US-2005: once per switch of the active sequence (setActiveSequence outside a
    // restore, or the end of a restoreState that lands in another sequence).
    void activeSequenceChanged(const QString &oldId, const QString &newId);
    void audioSequenceChanged(const QVector<PlaybackEntry> &entries);
    // restoreState が、プロジェクト出力ジオメトリを持つ undo/redo スナップショットを
    // 復元したときに発火。MainWindow が canvas + 出力サイズを再適用し、SNS プリセット
    // のリサイズを undo した後にプレビューが縦伸びしないようにする。
    void projectOutputConfigRestored(int width, int height, bool explicitOutput);
    // Per-track audio state updates that don't fit cleanly into the
    // PlaybackEntry struct. AudioMixer applies them via setTrackSolo on
    // receipt; mute and per-clip volume already ride on PlaybackEntry.
    void trackSoloChanged(int trackIdx, bool solo);
    // A user track mute / solo / lock / hide toggle (header buttons,
    // toggleMuteTrack, toggleSoloTrack). Once per toggle. These flags are not
    // undo state, so MainWindow marks the project dirty from this signal.
    void trackFlagsChanged();
    // Last statement of restoreState, still inside the restoring scope.
    void restoreStateFinished();
    // Fired when the user drags a text overlay's edge handle on the
    // timeline text strip so MainWindow can resync the right-panel
    // 開始時間 / 表示時間 spinboxes and re-push the preview overlays.
    void textOverlayTimeChanged(int overlayIndex, double startTime, double endTime);
    // Right-click → "カスタム..." / "ビデオエフェクト..." / "色補正..." in the
    // clip context menu. Timeline doesn't own the dialogs themselves, so it
    // signals up to MainWindow which holds the existing entry points
    // (addTransition / videoEffects / colorCorrection).
    void transitionDialogRequested();
    void videoEffectsDialogRequested();
    void colorCorrectionRequested();
    void replaceClipRequested(TrackKind kind, int trackIndex, int clipIndex);
    // US-1110: audio clip context menu "クリップ EQ…" (audio track index, clip index).
    void audioClipEqRequested(int trackIdx, int clipIndex);
    void clipParentDialogRequested();
    void nullObjectRequested();
    // Emitted from applyTransitionToSelected when the requested duration
    // could not be honored against the available source handles. Carries
    // the asked vs effective duration in seconds so MainWindow can show
    // a status message ("クロスディゾルブを 1.0s → 0.4s に短縮").
    void transitionShortened(QString transitionTypeName,
                             double askedSec, double effectiveSec);
    void statusMessageRequested(const QString &message, int timeoutMs);
    // US-1201: new entries were appended to connectionWarnings().
    void connectionWarningsChanged();
    // Spec-conformant marker signals. markersChanged fires on every
    // addMarker/removeMarker/updateMarker/setMarkers mutation; markerClicked
    // fires from MarkerLane when the user clicks the body of a marker
    // triangle (future story will route this to an edit dialog).
    void markersChanged();
    void markerClicked(int id);
    // Fires on every addAdjustmentLayer / removeAdjustmentLayer /
    // updateAdjustmentLayer / setAdjustmentLayers mutation. Future
    // GLPreview composite + panel UI subscribe here.
    void adjustmentLayersChanged();

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

private slots:
    void onTrackClipClicked(int index);
    void onTrackModified();
    void onPlayheadAutoScrollTick();

private:
    void commitTrackMatteEntries(QHash<QString, TimelineTrackMatteEntry> next);
    void remapTrackMatteLocked(const TrackClipSnapshot &before);
    void commitRotoEntries(QHash<QString, RotoClipEntry> next, bool clearMemo);
    ClipInfo copyClipForPaste(const ClipInfo &source, QHash<int, int> &groups);
    double m_nudgeFrameRate = 30.0;
    bool m_nudgeBatchActive = false;
    TimelineTrack *primaryErgoTrack() const;
    void selectClipsForErgo(int direction, ClipLabel label = ClipLabel::None); // 0: all, +1: forward, -1: backward
    QVector<PlaybackEntry> computePlaybackSequenceImpl(
        QVector<QVector<OverlapInterval>> *overlapIntervals) const;
    struct TimeRangeSec {
        double startSec = 0.0;
        double endSec = 0.0;
    };

    void setupUI();
    void remapTrackIndices(bool audio, const QVector<int> &oldToNew);
    std::function<QJsonObject()> m_collectExternalTrackState;
    std::function<void(const QJsonObject&)> m_applyExternalTrackState;
    std::function<QJsonObject()> m_busRoutingProvider;
    std::function<void(const QJsonObject&)> m_busRoutingApplier;
    std::function<QJsonObject()> m_sidecarStateCollector;
    std::function<void(const QJsonObject&)> m_sidecarStateApplier;
    void captureExternalTrackState();
    // US-1505: see audioClipGeneration(); TimelineTrack advances it (noteClipsChanged).
    friend class TimelineTrack;
    void requestWaveform(const ClipInfo &clip);
    void generateNextWaveform();
    QSet<QString> m_waveformPaths;
    QStringList m_waveformQueue;
    bool m_waveformBusy = false;

    void noteClipsChanged() { ++m_clipGeneration; ++m_previewSequenceGeneration; }
    quint64 m_previewSequenceGeneration = 0;
    quint64 m_clipGeneration = 0;
    std::shared_ptr<const audiokf::ExprAudioEnv> m_exprAudioEnv;
    std::function<void()> m_exprAudioEnvRebuildHook;
    quint64 m_trackStructureRevision = 0;
    quint64 m_nextTrackStructureRevision = 0;
    bool m_restoringState = false;
    bool m_switchingInsideUndoPoint = false;
    void removeTrackInternal(bool audio, int index);
public:
    void restoreState(const TimelineState &state);
    TimelineState currentState() const;
private:
    void syncPlayheadOverlay();
    void updateInfoLabel();
    void updateSelectionSummary(const TimelineTrack *track, int clipIndex);
    void ensureSequenceFitsViewport();
    QWidget *createTrackHeader(TimelineTrack *track, const QString &name, bool isAudioRow);
    void syncTrackHeaderFlags(TimelineTrack *track);
    void notifyMutationsChanged();
    void wireTrackSelection(TimelineTrack *track);
    void clearAllSelections();
    QVector<TimeRangeSec> selectedClipTimeRanges() const;
    bool gapTimeRangeAt(TimelineTrack *track, double timeSec, TimeRangeSec *outRange) const;
    bool applyRippleDeleteTimeRangesToAllTracks(QVector<TimeRangeSec> ranges,
                                                const QString &undoLabel, bool skipLocked = false);
    void showGapContextMenu(TimelineTrack *track, double timeSec, const QPoint &globalPos);
    void captureZoomAnchor();
    void clearZoomAnchor();
    TimelineSequence currentSequenceSnapshot(const QString &id,
                                             const QString &name) const;
    void upsertSequenceSnapshot(const TimelineSequence &sequence);
    void syncActiveSequenceFromCurrentTracks();
    TimelineSequence *sequenceById(const QString &sequenceId);
    const TimelineSequence *sequenceById(const QString &sequenceId) const;
    // Coalesces sequenceChanged + audioSequenceChanged emissions across
    // rapid mutations (drag-scrub, batch import, linked-drag stream). Each
    // call restarts a 50 ms single-shot timer; on timeout both signals fire
    // once with the latest computed sequences. Without this, every mouse-
    // move during a clip drag emitted sequenceChanged synchronously, and
    // the downstream AudioMixer::seekTo + QAudioSink stop/restart per
    // emission accumulated multi-second main-thread blocking.
    void scheduleEmitSequenceChanged();
    void emitSequenceChangedNow();

    QVector<TimelineTrack*> m_videoTracks;
    QVector<TimelineTrack*> m_audioTracks;
    QVector<EnhancedTextOverlay> m_generatedCaptionOverlays;
    TimelineTrack *m_videoTrack = nullptr; // alias for m_videoTracks[0]
    TimelineTrack *m_audioTrack = nullptr; // alias for m_audioTracks[0]
    int m_activeVideoTrackIndex = -1; // last video row that originated selection
    // TM-8: track-matte wiring carried by the Timeline (see
    // setTrackMatteEntries). Keyed by "trackIdx:clipIdx".
    mutable QMutex m_trackMatteMutex;
    QHash<QString, TimelineTrackMatteEntry> m_trackMatteEntries;
    mutable QMutex m_rotoMutex;
    QHash<QString, RotoClipEntry> m_rotoEntries;
    TrackClipSnapshot m_rotoRemapMemoAfter;
    bool m_rotoRemapMemoValid = false;
    // US-1303: the last emitted remap with the clips after it. Cleared with the
    // roto memo, by restoreState and by clearReconcileBaseline (load, sequence
    // switch), so the same edit after an undo is announced again.
    struct LastKeyRemap {
        TrackClipSnapshot after;
        ClipKeyRemap remap;
    };
    std::optional<LastKeyRemap> m_lastKeyRemap;
    // US-1320: while a batch is open, notifyClipKeysRemapped composes each remap into
    // the pending one; the outermost batch emits the composition once (one user edit
    // whose own remap and the reconcile's remap must leave as one emit).
    class ClipKeyRemapBatch {
    public:
        explicit ClipKeyRemapBatch(Timeline *timeline) : m_timeline(timeline)
        { ++m_timeline->m_keyRemapBatchDepth; }
        ~ClipKeyRemapBatch();
        ClipKeyRemapBatch(const ClipKeyRemapBatch &) = delete;
        ClipKeyRemapBatch &operator=(const ClipKeyRemapBatch &) = delete;
    private:
        Timeline *m_timeline;
    };
    int m_keyRemapBatchDepth = 0;
    ClipKeyRemap m_pendingKeyRemap;
    // Emits the pending batch remap now (saveUndoState, so the undo point's sidecars
    // carry the new keys); the batch then closes with nothing left to emit.
    void flushPendingKeyRemap();
    // Explicit cross-track carrier remaps (selftest counter, see the getter).
    quint64 m_crossTrackMoveRemapCount = 0;
    QHash<QString, QString> m_clipParentEntries;
    QHash<QString, SequenceSidecars> m_parkedSidecarsBySequence;
    // US-2110: the sequence whose live adjustment layers a restore last took from the
    // state; its later non-structural restores keep following the state. Any live edit
    // or switch outside restoreState clears it.
    QString m_adjustmentsFollowStateIn;
    QVector<TimelineSequence> m_sequences;
    QString m_activeSequenceId;
    bool m_sequenceModelEnabled = false;
    // US-1201 connection reconcile. The baseline belongs to the active sequence
    // and is taken after saveUndoState / absorb / restoreState; clear / load /
    // sequence switch / create leave it empty (sequenceId empty).
    struct AnchorSignature {
        double startSec = 0.0;
        double inPoint = 0.0;
        double outPoint = 0.0;
        double speed = 1.0;
        bool reversed = false;
        bool rampIdentity = true;
        bool remapEmpty = true;
        // US-1214: a new source (bake / decompose) has no common source frame.
        QString filePath;
        bool linear() const { return !reversed && rampIdentity && remapEmpty && speed > 0.0; }
        bool sameAs(const AnchorSignature &o) const;
        static AnchorSignature of(const ClipInfo &clip, double startSec);
    };
    struct ConnectionBaselineEntry {
        TrackKind kind = TrackKind::Video;
        int track = -1;
        double startSec = 0.0;
        QString anchorUid;
        double anchorOffsetSec = 0.0;
        bool anchorFound = false;
        AnchorSignature anchorSig;
    };
    struct ReconcileBaseline {
        QString sequenceId;
        // Key: "v:" / "a:" + track index + ":" + clip uid (linked V/A, and
        // clips on different tracks, may share a uid).
        QHash<QString, ConnectionBaselineEntry> clips;
        // US-1203: "a:" + audio track + ":" + uid of the linked audio of a V1
        // clip -> its implicit anchor (followed only in storyline mode).
        struct StorylineLink {
            QString anchorUid;
            int linkGroup = 0;
            double startSec = 0.0;
            double anchorStartSec = 0.0;
        };
        QHash<QString, StorylineLink> storylineLinks;
    };
    ReconcileBaseline m_reconcileBaseline;
    // uid -> the deleted anchor-local spans [start, end) (timeline seconds from
    // the clip start), recorded only by the Timeline-level delete functions;
    // taken and cleared by every reconcile.
    QHash<QString, QVector<QPair<double, double>>> m_pendingDeletedUids;
    // US-1214: V1 splits in order (TimelineTrack::clipSplit, silence cut).
    // splitLocalSec is the left piece's local second (before the split).
    struct SplitRecord {
        QString leftUid;
        QString rightUid;
        double splitLocalSec = 0.0;
    };
    QVector<SplitRecord> m_pendingSplits;
    // US-1214: splits on the other tracks (connected clips), in order, per track:
    // the lineage of a right piece back to the clip the baseline knew.
    QHash<const TimelineTrack *, QVector<SplitRecord>> m_pendingClipSplits;
    // US-1214: anchor-local spans a silence cut removed; their connections detach.
    struct DetachedSpan {
        QString anchorUid;
        double localStart = 0.0;
        double localEnd = 0.0;
    };
    QVector<DetachedSpan> m_pendingDetachedSpans;
    bool m_rederiveDisabledForTest = false;
    QStringList m_connectionWarnings;
    QHash<QString, bool> m_offlinePaths;
    int m_offlineProbeCount = 0;
    bool m_reconcilingConnections = false;
    bool m_storylineMode = false;
    QWidget *m_connectionOverlay = nullptr;
    // Applies the connection without an undo point (connectClip adds it).
    bool applyConnection(TrackKind kind, int trackIndex, int clipIndex,
                         const QString &anchorUid, QString *err);
    // The V1 clip overlapping startSec; with allowPreceding, else the last V1 clip before it.
    QString storylineAnchorAt(double startSec, double *anchorStartSec,
                             bool allowPreceding) const;
    // US-1407: the V1 clip a media drop at startSec connects to (none for a V1 drop,
    // which is a storyline insert). Shared by dropMediaOnTrack / dropMediaOnNewTrack.
    QString dropAnchorUid(bool audio, int trackIndex, double startSec) const;
    QString reconcileSequenceKey() const;
    bool hasConnectedClips() const;
    void renameAnchorReferences(const QString &fromUid, const QString &toUid);
    void reconcileConnectedClips();
    // US-1203: moves the linked audio of V1 clips that moved after the baseline
    // (storyline mode only); true when a clip moved. Called by reconcile and by
    // the storyline inserts before they place new linked audio. extraReserved
    // (audio track -> uid -> count) keeps those uids off those tracks too.
    bool followStorylineLinks(const QHash<int, QHash<QString, int>> &extraReserved = {});
    // US-1203: the first unlocked audio track from fromTrack up with room for
    // `clip` at startSec (not holding its uid, nor reserving it in reservedUids:
    // audio track -> uid -> pending count); null when none.
    TimelineTrack *storylineAudioSlot(int fromTrack, const ClipInfo &clip, double startSec,
                                      TimelineTrack::DropPlan *plan,
                                      const QHash<int, QHash<QString, int>> *reservedUids = nullptr) const;
    void captureReconcileBaseline();
    void clearReconcileBaseline();
    void appendConnectionWarning(const QString &message);
    QScrollArea *m_scrollArea;
    QWidget *m_tracksWidget;
    QVBoxLayout *m_tracksLayout;
    QWidget *m_headerColumn = nullptr;
    QVBoxLayout *m_headerLayout = nullptr;
    QHash<TimelineTrack *, QWidget *> m_trackHeaders;
    static constexpr int kHeaderColumnWidth = 130;
    PlayheadOverlay *m_playheadOverlay = nullptr;
    class TimeRuler *m_timeRuler = nullptr;
    TextStripWidget *m_textStrip = nullptr;
    QWidget *m_textStripHeader = nullptr;
    QWidget *m_magnetArea = nullptr;
    QWidget *m_vaSeparator = nullptr;
    QWidget *m_vaSeparatorHeader = nullptr;
    // Header-column rows mirroring the new-track drop bands (US-1117): the
    // V/A boundary row (band spacer + separator) and the audio band spacer.
    QWidget *m_vaBoundaryHeader = nullptr;
    QWidget *m_newAudioTrackDropZoneHeader = nullptr;
    int m_textStripCustomHeight = 0;  // 0 = follows m_trackHeight
    void refreshTextStrip();
    void beginTextOverlayTimeEdit();
    void finishTextOverlayTimeEdit();
    bool m_textOverlayTimeEditActive = false;
    bool m_textOverlayTimeEditChanged = false;
    QLabel *m_infoLabel;
    QLabel *m_selectionSummaryLabel = nullptr;
    QSlider *m_zoomSlider = nullptr;
    double m_playheadPos = 0.0;
    // プロジェクト出力ジオメトリの複製 (SSOT は MainWindow::m_projectConfig)。
    // currentState() で undo スナップショットへ捕捉する。
    // 既定は ProjectConfig の既定サイズ(1920x1080, 非明示出力)に合わせる。これにより
    // undo スナップショットが projectWidth=-1 を持たない不変条件を保証し、SNS プリセット
    // 適用前にサイズ同期(applyProjectConfig)を通らなかった経路でも、undo で元の
    // プロジェクトサイズへ正しく戻れる(restoreState の projectWidth>0 ガード)。
    // explicit=false のため addClip の auto-contain 判定(m_projectExplicitOutput ゲート)
    // は不変。
    double m_projectFrameRate = 30.0;
    int m_projectWidth = 1920;
    int m_projectHeight = 1080;
    bool m_projectExplicitOutput = false;
    // Project-level 3D lighting snapshot consumed by the render SSOT. The
    // MainWindow owns the editing UI; RenderQueue receives these plain values
    // through Timeline so worker renders never dereference MainWindow.
    Camera3D m_projectCamera;
    QVector<Light3D> m_projectLights;
    QVector3D m_projectLightViewPosition = QVector3D();
    double m_markIn = -1.0;
    double m_markOut = -1.0;
    bool m_skimmingEnabled = false;
    bool m_skimmingPlaybackActive = false;
    bool m_skimVisible = false;
    QPointer<TimelineTrack> m_skimTrack;
    QPoint m_skimPos;
    bool m_filmstripEnabled = false;
    QPointer<ThumbnailCache> m_filmstripCache;
    QMetaObject::Connection m_filmstripReadyConnection;
    double m_zoomLevel = 10.0; // pixels per second (double so we can go sub-1 for long clips)
    int m_trackHeight = 50; // default row height for new and existing tracks
    // Viewport-X of the playhead captured at the start of a zoom drag. While
    // set (>= 0), setZoomLevel pins the playhead to this viewport column so
    // the user zooms into the frame they were looking at, not the left edge.
    int m_zoomAnchorViewportX = -1;

    // Playhead drag auto-scroll: while the user drags the playhead bar past
    // the central 70% of the visible viewport (i.e., into the outer 15% on
    // either side), the bar visually pins at the boundary and the timeline
    // auto-scrolls under it instead of letting the bar travel offscreen.
    QTimer *m_playheadAutoScrollTimer = nullptr;
    int m_playheadDragViewportX = 0;
    bool m_playheadDragging = false;
    bool m_playheadDragMoved = false;

    bool m_inAtomicEdit = false;
    UndoManager *m_undoManager;
    std::optional<ClipInfo> m_clipboard;
    // US-1203: the copied clip's linked audio and its offset from the copied
    // clip's start; only a storyline-mode paste places them.
    QVector<QPair<ClipInfo, double>> m_clipboardLinkedAudio;
    // Monotonic counter for generating new linkGroup IDs. Zero is reserved
    // for "unlinked" so the next usable id is 1.
    int m_nextLinkGroup = 1;
    bool m_linkedSelectionEnabled = true;
    int m_activeAudioTrackIndex = -1;
    // Re-entrancy guard so propagating a selection to linked clips doesn't
    // bounce back through the selectionChanged signals and recurse forever.
    bool m_inLinkedSelectionSync = false;

    // Snapshot of every linked partner's leadInSec state at the start of a
    // MoveClip drag. Timeline applies the globally-clamped drag delta to
    // every partner (including the source clip) each frame so the V/A pair
    // stays locked together, without letting one partner drift past its
    // neighbor while another clamps short.
    struct LinkedDragPartner {
        TimelineTrack *track = nullptr;
        int clipIdx = -1;
        double origLeadIn = 0.0;
        double origLeadInNext = -1.0; // -1 = no next clip
    };
    QVector<LinkedDragPartner> m_linkedDragPartners;
    // US-1203: the current linked drag started on V1. In storyline mode a drag
    // started elsewhere may not move a V1 partner (V1 changes by reorder only).
    bool m_linkedDragSourceIsV1 = false;

    // US-705: every linkGroup member (source included) captured at the start
    // of a TrimLeft / TrimRight drag. Timeline applies one shared delta.
    struct LinkedTrimPartner {
        TimelineTrack *track = nullptr;
        int clipIdx = -1;
        double speed = 1.0;
        double origIn = 0.0;
        double origOut = 0.0;
        double origLeadIn = 0.0;
        double origLeadInNext = -1.0; // -1 = no next clip
        // US-1305: the next clip is linked audio of a later V1 clip (storyline).
        bool nextFollowsV1 = false;
        // US-1305: the first clip after those followers (-1 = none). Its
        // leadInSec is compensated so its absolute start stays.
        int holdIdx = -1;
        double holdOrigLeadIn = 0.0;
    };
    QVector<LinkedTrimPartner> m_linkedTrimPartners;
    bool m_linkedTrimLeftEdge = false;
    // US-1305: storyline mode and the group has a V1 member: V1 ripples.
    bool m_linkedTrimStoryline = false;

    // Single-shot debouncer for sequenceChanged + audioSequenceChanged.
    // Owned by Qt object tree; created in the ctor.
    QTimer *m_emitSequenceTimer = nullptr;

    void onTrackSelectionChanged(int primaryIndex, bool additive);
    void showClipContextMenu(TimelineTrack *track, int clipIndex, const QPoint &globalPos);
    void unlinkClipGroup(int linkGroup);
    void relinkClipAt(TimelineTrack *track, int clipIndex);
    void cutSelectedClip();
    void captureLinkedDragPartners(TimelineTrack *source, int clipIdx);
    void applyLinkedDragDelta(double rawDeltaSec);
    void revertLinkedDragPartners();
    void clearLinkedDragState();
    void captureLinkedTrimPartners(TimelineTrack *source, int clipIdx, bool leftEdge);
    void applyLinkedTrimDelta(double deltaSec);
    // US-1313: moves every other member of linkGroup after the clip at
    // droppedIdx of destTrack (from dragSource) moved; one by-uid carrier remap.
    // US-1403: with sameGroupBefore / detached (sameGroupCrossTrackDropped), the
    // snapshot is the caller's (taken before any clip moved) and the detached
    // members of destTrack move too.
    void handleCrossTrackLinkedDrop(TimelineTrack *destTrack, int linkGroup, double dropTime,
                                    int droppedIdx = -1, TimelineTrack *dragSource = nullptr,
                                    const TrackClipSnapshot *sameGroupBefore = nullptr,
                                    const QVector<TimelineTrack::DetachedClip> *detached = nullptr);
    // US-1117: a clip dropped on a new-track band creates V(n+1) / A(n+1) and
    // moves it there through TimelineTrack::acceptClipDrop (one undo point).
    // Only a timeline clip of the band's kind is accepted.
    friend class TimelineNewTrackDropZone;
    bool dropClipOnNewTrack(bool audio, const QMimeData *mime, const QPoint &pos,
                            TimelineTrack *src);
    // US-1407: storyline mode on, a single local media file dropped on a new-track
    // band creates V(n+1) / A(n+1) and imports there (one undo point). A video band
    // takes a file with a video stream, an audio band a file with an audio stream
    // (audio only); anything else is refused with *err and no track is left behind.
    bool dropMediaOnNewTrack(bool audio, const QString &filePath, double dropTimeSec,
                             QString *err = nullptr);
    // Explicit index map for one clip moved between tracks by dropEvent
    // (the linked members moved by handleCrossTrackLinkedDrop take
    // remapCarriersByUid instead):
    // (srcT, srcIdx) -> (destT, destIdx), (srcT, i > srcIdx) -> i-1,
    // (destT, i >= destIdx) -> i+1. Track indices are video-track indices or
    // -1 for an audio track (not keyed). Applies to the roto, clip-parent and
    // matte carriers (the matte source key takes the same map).
    void remapCarriersAfterCrossTrackMove(int srcTrackIdx, int srcIdx,
                                          int destTrackIdx, int destIdx);

    // Snap line visual feedback
    int m_snapLineX = -1;
    QElapsedTimer m_snapLineFadeTimer;
    static constexpr int kSnapLineFadeMs = 200;

    // SnapEngine — collects targets once per drag start, binary-search per tick
    SnapEngine m_snapEngine;

    // MarkerManager pointer — set by MainWindow for snap integration
    MarkerManager *m_markerManager = nullptr;

    // AudioMixer pointer — set by MainWindow for undo/restore of track gains
    AudioMixer *m_audioMixer = nullptr;

    // --- Timeline markers (Premiere Pro / DaVinci Resolve parity) ---
    // Markers are kept sorted by timelineUs so binary navigation in
    // nextMarkerAfter / prevMarkerBefore stays O(log N). The id counter is
    // monotonic and resets on setMarkers() to max(loaded ids)+1.
    QVector<Marker> m_markersData;
    int m_nextMarkerId = 1;
    MarkerLane *m_markerLane = nullptr;
    void replaceMarkers(const QVector<Marker> &markers, bool resetIds);

    // --- Adjustment layers (Premiere/Photoshop parity) ---
    // Storage is order-of-insertion; trackIndex + stack position are
    // resolved by composeAdjustmentLayersAt() at render time. Id counter
    // resets on setAdjustmentLayers() to max(loaded ids)+1.
    QVector<AdjustmentLayer> m_adjustmentLayers;
    int m_nextAdjustmentLayerId = 1;
};

class PlayheadOverlay : public QWidget
{
    Q_OBJECT

public:
    explicit PlayheadOverlay(QWidget *parent = nullptr);
    void setPlayheadX(int x);

protected:
    void paintEvent(QPaintEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;

signals:
    void playheadMoved(int x);
    void playheadReleased(int x);

private:
    int m_playheadX = 0;
    bool m_positionUpdatedDuringEmit = false;
    bool m_dragging = false;
};

class TimeRuler : public QWidget
{
    Q_OBJECT

public:
    explicit TimeRuler(QWidget *parent = nullptr);
    void setPixelsPerSecond(double pps);
    double pixelsPerSecond() const { return m_pixelsPerSecond; }

protected:
    void paintEvent(QPaintEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;

signals:
    void zoomChanged(double newPixelsPerSecond);
    void zoomDragStarted();
    void zoomDragEnded();

private:
    double m_pixelsPerSecond = 10.0;
    bool m_dragging = false;
    int m_dragStartX = 0;
    double m_dragStartPps = 10.0;
};

// 16px-tall strip painted above the time ruler. Draws each Timeline marker
// as an 8x8 downward-pointing triangle at its time-mapped X. Hover shows a
// QToolTip with `label\nH:MM:SS.mmm`; left-click on a marker emits
// Timeline::markerClicked(id). The lane mirrors the timeline content
// width + scroll offset so marker positions track ruler tick positions
// exactly. No per-marker QObject overhead — every marker is a value in
// QVector<Marker>, so ~100 markers stays a single paint call.
class MarkerLane : public QWidget
{
    Q_OBJECT

public:
    explicit MarkerLane(Timeline *timeline, QWidget *parent = nullptr);

public slots:
    void setPixelsPerSecond(double pps);
    // Content x-offset to subtract when drawing. Mirrors the horizontal
    // scrollbar value of the timeline scroll area so markers align with
    // clip x-coordinates while the user pans.
    void setScrollOffset(int offsetX);

signals:
    void markerClicked(int id);

protected:
    void paintEvent(QPaintEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    bool event(QEvent *event) override;  // for QHelpEvent / QToolTip

private:
    int markerScreenX(qint64 timelineUs) const;
    int hitTestMarker(const QPoint &pos) const;  // returns marker id, -1 on miss

    Timeline *m_timeline = nullptr;
    double m_pixelsPerSecond = 10.0;
    int m_scrollOffset = 0;
    static constexpr int kLaneHeight = 16;
    static constexpr int kTriangleSize = 8;
    static constexpr int kHitPad = 3;  // padding around triangle for hit-test
};
