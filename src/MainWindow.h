#pragma once

#include <QMainWindow>
class MeshEditTool;
class PuppetPinTool;
#include <QMenuBar>
#include <QActionGroup>  // WS-3: ワークスペース切替アクションの排他グループ
#include <QToolBar>
#include <QStatusBar>
#include <QSplitter>
#include <QFileDialog>
#include <QSettings>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QMimeData>
#include <QLabel>
#include <QShowEvent>
#include <QColor>
#include <QImage>
#include <QHash>
#include <QVector>
#include <QPair>
#include <QPointer>
#include <QRectF>
#include <QString>
#include <QStringList>
#include <QProcessEnvironment>
#include <QList>
#include <QJsonDocument>
#include <QJsonObject>
#include "ProjectSettings.h"
#include "Exporter.h"
#include "ProjectFile.h"
#include "CameraSolver.h"
#include "AutoEdit.h"
#include "ThemeManager.h"
#include "MultiCam.h"
#include "SurroundPanner.h"
#include "HardwareController.h"
#include "ExternalPluginHost.h"
#include "color/CameraRawDevelop.h"
#include "WorkspaceManager.h"  // WS-3: 名前付きワークスペース (ドックレイアウト) モデル SSOT
#include "MotionTracker.h"
#include "NoiseReduction.h"
#include "NoisePrint.h"
#include "SubtitleGenerator.h"
#include "EffectPreset.h"
#include "EffectLibraryPanel.h"
#include "ResourceGuide.h"
#include "AutoSave.h"
#include "LutImporter.h"
#include "ProxyManager.h"
#include "playback/AutoProxyPolicy.h"  // マルチトラック自動プロキシ判定エンジン (プレビュー専用)
#include <QSet>
#include <optional>
#include <memory>
#include "PlaybackTypes.h"
#include "VideoStabilizer.h"
#include "SpeedRamp.h"
#include "AudioEQ.h"
#include "AudioMixer.h"
#include "AudioExportMix.h"
#include <vector>
#include "TimelineMarker.h"
#include "RenderQueue.h"
#include "ScreenRecorder.h"
#include "AIHighlight.h"
#include "LayerCompositor.h"
#include "TransformAnimator.h"
#include "MaskSystem.h"
#include "ParticleSystem.h"
#include "Camera3D.h"
#include "Light3D.h"
#include "Expression.h"
#include "ClipExpressionBindings.h"
#include "AudioKeyframes.h"
#include "WiggleTransform.h"
#include "ShapeLayer.h"
#include "TextAnimator.h"
#include "PathText.h"
#include "Text3DLayer.h"
#include "TextPathWarp.h"
#include "TextMaskReveal.h"
#include "VariableFontAxis.h"
#include "MographText.h"
#include "TrackerLink.h"
#include "Rotoscope.h"
#include "WarpDistortion.h"

#include "RecentFiles.h"
#include "ShaderEffect.h"
#include "VSTHost.h"
#include "PythonScript.h"
#include "NetworkRender.h"
#include "RemotionExport.h"
#include "WelcomeWidget.h"
#include "HistoryDockWidget.h"
#include "CommandSearch.h"
#include "SmartReframe.h"
#include "LoudnessAnalyzer.h"
#include "SubtitleTrackRenderer.h"
#include "AudioDucking.h"
#include "ExportDialog.h"          // brings in HDRSettings
#include "AIProcessingDialog.h"    // brings in AIProcessingSettings
#include "MotionTrackerDialog.h"   // US-TP-6: motion tracker preset dialog
#include "TrackerPreset.h"         // US-TP-6: tracker preset apply helper
#include "MediaPool.h"             // MP-5: メディアプール SSOT モデル
#include "MediaPoolDock.h"         // MP-5: メディアプール UI ドック
#include "MarkerPanelDock.h"       // MK-2: マーカー パネル UI ドック
#include "AudioBusRouting.h"       // AB-5: オーディオ バス ルーティング SSOT モデル
#include "AcesColor.h"             // AC-4: ACES カラーマネジメント パイプライン SSOT
#include "DolbyVisionMetadata.h"   // DV-4: Dolby Vision メタデータ SSOT
#include "BroadcastCaption.h"      // CC-4: 放送CC (CEA-608/708) メタデータ SSOT
#include "TimecodeBurnIn.h"
#include "StillStore.h"
#include "StillCompare.h"

class VideoPlayer;
namespace stabwarp { struct StabSample; }
bool shouldSkipAutosaveRecovery(const QStringList &args, const QProcessEnvironment &env);
class Timeline;
class QTimer;
struct TimelineState;
class TimelineTrack;
class SourceMonitorDock;
class StillGalleryDock;
class SequenceListDock;
class AudioBusPanel;
class ExportDialog;
class BrushAnimation;
class RotoToolsDialog;
class TimeRemapDialog;
class FavoritesEditDialog;
class Text3DExtrusionDialog;
class ExpressionBindingDialog;
class CameraMotionDialog;
class Light3DDialog;
class SceneCutDialog;
class AudioDuckingDialog;
class ColorManagementDialog;   // AC-4: ACES カラーマネジメント ダイアログ
class DolbyVisionDialog;       // DV-4: Dolby Vision メタデータ ダイアログ
class BroadcastCaptionDialog;  // CC-4: 放送CC (CEA-608/708) ダイアログ
class ProjectCollectorDialog;
class HDRSettingsDialog;
class TimecodeBurnInDialog;
class AIProcessingDialog;
class PluginBrowserDialog;
class AIMaskDialog;
class PlanarTrackerDialog;
class AudioClipEditor;
class ShortcutCustomizeDialog;
class SocialExportDialog;
class CaptionEditorDialog;
class WhisperTranscribeDialog;
class TranscriptHighlightDialog;
class TextBasedEditDialog;
class PptxExportDialog;   // PPTX (PowerPoint 資料書き出し) ダイアログ
class AscCdlExportDialog; // ASC CDL (.cc/.ccc/.cdl カラー書き出し) ダイアログ
class AutoClipDialog;
class DeflickerDialog;
class ObjectRemovalDialog;
class CommandPaletteDialog;
class MobileExportDialog;
class ImportHubDialog;
class VimeoUploadDialog;
class TwitchStreamDialog;
class CloudRenderDialog;
class CredentialDialog;
class SmartEditDialog;

namespace threepoint {
struct SourceSelection;
}
namespace transcript {
struct CutInterval;
}
namespace mogrtpack {
struct MotionTemplateParams;
}

// US-INT-2: Sprint 21 — platform expansion / mastering / batch export.
class XVideoDialog;
class InstagramPublishDialog;
class ProjectTemplateDialog;
class LoudnessMasterDialog;
class HdrGradingDialog;
class BatchExportDialog;

// US-INT-2: Sprint 22 — keying / restoration / animated export / easing /
// subtitle translation / lower-third / watermark.
class ChromaKeyRefineDialog;
class AudioRestorationDialog;
class AnimatedExportDialog;
class EasingCurveEditorDialog;
class SubtitleTranslatorDialog;
class LowerThirdDialog;
class WatermarkDialog;

// Sprint 17/18/19 — final integration (US-INT-3)
class YoutubeUploadDialog;
class CommentsDockWidget;
class CollabHistoryDialog;
class ColorMatchDialog;

namespace youtube {
namespace oauth   { class AuthClient; }
namespace manager { class Manager; }
}

namespace vimeo {
namespace oauth   { class AuthClient; }
namespace manager { class Manager; }
}

namespace frameio {
namespace importer { class FrameIoImporter; }
}

namespace cloudrender { class Client; }

namespace collab {
struct CommentTrack;
namespace history { class HistoryLog; }
}

namespace shortcut { class ShortcutManager; }

namespace voiceover {
class VoiceOverDialog;
}

namespace effectctrl {
class EffectClipboard;
class EffectControlsPanel;
struct ClipMotion;
}
class PasteAttributesDialog;
class LoudnessPanel;
class QDockWidget;
class SpectrumAnalyzerDock;
class QToolButton;
class AiChatDock;
class NodeCanvasWidget;
class NodePropertiesPanel;
class NodeGraph;
class NodeEvaluator;
class ParticleEffectDialog;
class VfxControlsPanel;

namespace mcp {
class McpToolRegistry;
class McpHttpServer;
class McpEditorTools;
}

// MCP からメニューアクションを実行するときの危険度。
// Safe は即時完了、Blocking はユーザー操作を待つ可能性があり、Quit は
// アプリケーションを終了させるアクションを表す。
enum class FavoritableActionRisk {
    Safe,
    Blocking,
    Quit
};

class ToolGuidePopup;

class MainWindow : public QMainWindow
{
    Q_OBJECT

    // MCP サーバのツール実装。MainWindow の内部状態 (メニューアクション表と
    // Timeline) を読み書きするため friend にしている。GUI スレッド上でしか
    // 呼ばれない (McpHttpServer が GUI スレッドのイベントループで動く)。
    friend class mcp::McpEditorTools;
    friend int runMcpSelftest();
    friend int runExportCfgSelftest();
    friend int runLoudnessAutoSelftest();
    friend struct SeekPerfProbe;
    friend int runSpecialCompositeSelftest();
    friend int runDeEsserSelftest();
    friend int runAudioTrackFxSelftest();
    friend int runRotoSelftest();
    friend int runMatteSsotSelftest();
    friend int runRenderNotifySelftest();
    friend int runClipEqSelftest();
    friend int runMixerDockSelftest();
    friend int runTrackOpsSelftest();
    friend int runConnectedClipSelftest();
    friend int runMediaRelinkSelftest();
    friend int runMainWindowLifecycleSelftest();
    friend int runBrushExportSelftest();
    friend int runGradeKeyframeExtSelftest();
    friend int runKeyframeAnimParitySelftest();
    friend int runUnsavedPromptSelftest();
    friend int runProjectPersistSelftest();
    friend int runStabilizerExportSelftest();
    friend int runRampExportSelftest();
    friend int runPlaybackSpeedUiSelftest();

public:
    explicit MainWindow(QWidget *parent = nullptr);
    ~MainWindow() override;

    // US-2001: the answer of the unsaved-changes prompt.
    enum class UnsavedChangesChoice { Save, Discard, Cancel };
    // Selftest seams (null / false = the HEAD modal or dialog).
    void setUnsavedChangesPromptForTest(std::function<UnsavedChangesChoice()> prompt);
    int unsavedChangesPromptCountForTest() const { return m_unsavedChangesPromptCount; }
    // Replaces QFileDialog::getSaveFileName in saveProjectAs; an empty string cancels.
    void setSaveAsPathProviderForTest(std::function<QString()> provider);
    // Suppresses the QMessageBox::critical of saveProject / saveProjectAs.
    void setSaveFailureDialogSuppressedForTest(bool suppressed);
    // Replaces MediaRelinkDialog when a load prompts for missing media.
    void setMissingMediaResolverForTest(
        std::function<QHash<QString, QString>(const QStringList &)> resolver);

    // Apply a file LUT to the selected video clip with one undo step.
    bool applyLutFileToSelectedClip(const QString &path);
    void clearLutIntensity();

    struct PrecomposeResult {
        bool success = false;
        QString failureReason;
        bool warning = false;
        QString sequenceId;
    };

    // Non-interactive pre-compose entry point used by selftests and other
    // programmatic callers. Returns success=false with failureReason populated
    // instead of showing dialogs.
    PrecomposeResult precomposeSelectionWithName(const QString &name);

    // RenderQueue の音声パススルー (V1 先頭クリップの元ファイル音声を 0 秒から
    // そのまま mux) では正しくならないタイムラインかどうか。true なら書き出し前に
    // ffmpeg で音声ミックス (prepareExportAudioMix) を作る必要がある。
    static bool timelineRequiresExportAudioMix(Timeline *timeline);

public slots:
    // Used by main.cpp when the app is launched with a file argument.
    // Loads the given file as a media clip (same code path as File > Open).
    void testLoadFile(const QString &filePath);

    // Used by main.cpp --play flag: start video playback.
    void testStartPlayback();

    // US-SNS-7: Smart Reframe dialog + analysis
    void openSmartReframe();

    // US-SNS-7: Render subtitle track from existing segments
    void renderSubtitleTrack();

    // US-SNS-7: Measure timeline master loudness from the dock panel.
    void measureLoudness();

    // US-SNS-7: Loudness normalization slot
    void applyLoudnessNormalize(double targetLUFS, double gainDb);

    // AI チャット Dock から MCP サーバを確実に起動するための公開スロット。
    void toggleMcpServer(bool enabled);
    // ステータスバー右端の「LLM に指示を出す」ボタン: MCP サーバを起動し、
    // AI チャット Dock を表示して入力欄にフォーカスを移す (初めての人向けの入口)。
    void openLlmAssistant();

public:
    // Current playhead position in seconds. Used by EffectControlsPanel
    // for keyframe insertion at the current timeline position.
    double currentPlayheadSeconds() const;
    QString projectDirectory() const;
    // Applies the burn-in settings and records a named undo point (the settings ride in
    // the sidecarState); the MCP tool and the dialog both commit through here.
    void commitTimecodeBurnInSettings(const TimecodeBurnInSettings &settings, const QString &label);
    void convertAudioToKeyframes(int trackIndex, int clipIndex);
    // MCP の選択確認とセルフテストが、Timeline 側と同じ追跡値を確認できるようにする。
    int selectedVideoTrackIndex() const { return m_selectedVideoTrackIndex; }
    int selectedVideoClipIndexTracked() const { return m_selectedVideoClipIndexTracked; }

    // Wave 51/52: Pro NLE GUI integration accessors (Camera RAW / 5.1ch / MIDI-HID / OFX-VST3)
    bool applyCameraRawParamsToSelectedClip(const cameraraw::CameraRawParams &params);
    surround::SurroundPanParams surroundPanParams() const { return m_surroundState.paramsForTrack(0); }
    void setSurroundPanParams(const surround::SurroundPanParams &p);
    surround::SurroundProjectState surroundProjectState() const { return m_surroundState; }
    void setSurroundProjectState(const surround::SurroundProjectState &state);
    hwctrl::HardwareControllerRouter *hardwareControllerRouter() { return &m_hwController; }
    extplugin::ExternalPluginHost *externalPluginHost() { return &m_externalPluginHost; }

    // Wave 91/94/95 dialog -> timeline bridges (each records exactly one undo step).
    // Ripple-deletes the transcript cut intervals (timeline seconds) from every
    // unlocked track. Returns the number of merged ranges that removed material.
    int applyTranscriptCuts(const QVector<transcript::CutInterval> &cuts);
    // Renders the motion template at project size / fps to a PNG sequence under
    // generatedMediaDirectory("mogrt") and places it on a free video track at the playhead.
    bool insertMotionTemplate(const mogrtpack::MotionTemplateParams &params);
    // Places a still-frame sequence (1/fps per frame) at the playhead on the first
    // free video track (adding one when needed).
    bool importFrameSequenceAtPlayhead(const QStringList &framePaths, double fps, const QString &label);
    // Folder for media generated by the editor (next to the project, or app data).
    QString generatedMediaDirectory(const QString &subdir) const;

signals:
    void playheadSecondsChanged(double seconds);

private slots:
    void newProject();
    void editProjectSettings();
    void openFile();
    void importVideoFromUrl();
    void saveProject();
    void saveProjectAs();
    void compareSavedProject();
    void openProject();
    void exportVideo();
    void splitClip();
    void deleteClip();
    void rippleDelete();
    void connectSelectionToStoryline();
    void disconnectSelectionFromStoryline();
    void copyClip();
    void pasteClip();
    void undoAction();
    void redoAction();
    void toggleSnap();
    void zoomIn();
    void zoomOut();
    // WS-3: ワークスペース (ドックレイアウト) の保存/切替/削除/メニュー再構築
    void saveCurrentWorkspace();
    void switchWorkspace(const QString &name);
    void deleteWorkspace();
    void rebuildWorkspaceMenu();
    void addVideoTrack();
    void addAudioTrack();
    void markIn();
    void markOut();
    void setClipSpeed();
    void toggleClipReversed(bool reversed);
    void addTextOverlay();
    void manageTextOverlays();
    void exportTextOverlays();
    void importSubtitles();
    void saveTextTemplate();
    void addTransition();
    void applyDefaultTransition();
    void editDefaultTransition();
    void addImageOverlay();
    void addPip();
    void setClipVolume();
    void setClipPan();
    void addBgm();
    void toggleMute();
    void toggleSolo();
    void colorCorrection();
    void autoColorSelectedClip();
    void videoEffects();
    void pluginEffects();
    void trackMotion(); // US-FEAT-D: motion tracking UI
    void editKeyframes();
    void autoSilenceDetect();
    void autoJumpCut();
    void autoSceneDetect();
    void changeTheme();
    void multiCamSetup();
    void multiCamSwitch();
    void motionTrackSetup();
    void audioNoiseDenoise();
    void videoNoiseDenoise();
    void generateSubtitles();
    void applyEffectPreset();
    void saveEffectPreset();
    void manageEffectPresets();
    void addShapeLayer();
    void addSolidLayer();
    void addParticleEffect();
    void addVfxGenerator();
    void addVfxGeneratorForType(int typeIndex);
    void addTextAnimation();
    void addBrushAnimation();
    void editTransformKeyframes();
    void openDynamicZoom();
    void addMask();
    void applyWarpEffect();
    void editExpressions();
    void precomposeSelected();
    void showFeatureGuide();
    void showResourceGuide();
    void stabilizeVideo();
    void openDeflicker();
    void applyLut();
    void loadLutCubeFile();
    void manageLuts();
    void toggleProxyMode();
    void generateProxies();
    // マルチトラック自動プロキシ (プレビュー専用) の有効/無効を切り替える。
    // QSettings("VSimpleEditor","Preferences")/"autoMultitrackProxy" に永続化し、
    // メニュー action とプロキシ設定ダイアログのチェックを同期し、現在の
    // sequence を即再解決して反映する。
    void setAutoMultitrackProxy(bool enabled);
    // Modal dialog driving the seekbar-left proxy button. Lets the user
    // flip ProxyManager's proxy-mode flag and pick the preview divisor
    // from the same place. Replaces the divisor-only cycle handler that
    // used to live inside VideoPlayer.
    void openProxySettings();
    void openLoudnessSettings();
    void openProxyManagement();
    void setSpeedRamp();
    void audioEqualizer();
    void audioEffects();
    void addMarker();
    void showMarkers();
    void exportChapters();
    void renderClipInPlaceDialog(int trackIndex, int clipIndex);
    void openRenderQueue();
    void startScreenRecording();
    void stopScreenRecording();
    void analyzeHighlights();
    void about();

    // Phase 14 slots
    void openRecentFile(const QString &filePath);
    void applyShaderEffect();
    void manageShaderEffects();
    void openVSTPlugins();
    void openScriptConsole();
    void openNetworkRender();
    void exportToRemotion();

    // Effects + audio shortcuts
    void applySharpenEffect();
    void applyMosaicEffect();
    void applyChromaKeyEffect();
    void openMasterCompressor();
    void openAutoDuckSettings();

    // Audio meter context menu handlers
    void onMeterRequestEqPresetMenu(int trackIdx, QPoint globalPos);
    void onMeterRequestCompressorDialog();
    void onMeterRequestAutoDuckDialog();
    void onMeterRequestNormalize(int trackIdx, double gainDb);
    void onMeterRequestNormalizeAll();
    void onMeterRequestResetAllMeters();

    // Consolidation slots — wire panels and dialogs implemented in
    // earlier sprint stories into the menu bar.
    void openEqualizerPanel();
    void openDeEsserPanel();
    void openMultibandCompressorPanel();
    void reseedAudioFxDocks();
    void syncAudioFxDocks();
    void openCompressorPanel();
    void openReverbPanel();
    void openNoiseReductionPanel();
    void openVoiceOverDialog();
    void openTitlePresetDialog();
    void openMultiCamDialog();
    void openCameraRawPanel();
    void openSurroundPannerDialog();
    void openHardwareControllerDialog();
    void openExternalPluginHostDialog();
    void copyEffects();
    void pasteEffects();
    void pasteAttributes();
    // Receives MultiCamDialog::applyToTimeline. Replaces V1 + A1 with the
    // EDL encoded in MultiCamProject::switches (with a confirm prompt when
    // V1 is non-empty). No-op on Cancel; missing-file segments are skipped
    // with a status-bar warning rather than crashing.
    void onMultiCamApplyToTimeline(const MultiCamProject &project);
    void openRenderQueueDialog();
    void openSceneDetector();
    void runMotionStabilizer();
    void addAdjustmentLayerCmd();
    void openSpeedRampDialog();
    void addQuickMarker();
    void addColoredMarker();
    void jumpToNextMarker();
    void jumpToPrevMarker();

    // TR-4: プロ NLE トリムツール (再生ヘッド駆動)。選択クリップの先頭/末尾/
    // 編集点を再生ヘッドへ合わせる Ripple/Roll と、秒入力で行う Slip/Slide。
    // いずれも m_timeline->applyTrimActive(type, delta) に委譲し、結果を
    // ステータスバーに表示する。マウスドラッグのトリムモードは別スコープ。
    void rippleTrimInToPlayhead();
    void rippleTrimOutToPlayhead();
    void rollEditToPlayhead();
    void slipSelectedClip();
    void slideSelectedClip();

    // MK-2: マーカー パネル ドック関連スロット。
    // Timeline のマーカーが増減したら setMarkers() で表示を同期する。
    void refreshMarkerPanel();
    // パネルの行ダブルクリック → 再生ヘッドをその時刻 (マイクロ秒) へ移動。
    void onMarkerPanelJump(qint64 timelineUs);
    // パネルのノート列編集 → Timeline 側マーカーの note を更新。
    void onMarkerPanelNoteEdited(int markerId, const QString &note);
    // パネルの削除ボタン → Timeline からマーカーを削除して再同期。
    void onMarkerPanelDeleteRequested(int markerId);

    // US-AETEXT-12: MainWindow Text menu integration
    void addPathText();
    void addRangeSelector();
    void addWigglySelector();
    void addSourceTextKeyframe();
    void addAnimationPreset();
    void add3DText();
    void addMaskTextReveal();
    void addBendTextWarp();
    void changeTextScope();
    void addVariableFontAxis();
    void addMographTemplate();
    void openRotoToolsDialog();
    void openTimeRemapDialog();
    void configureTrackMatte();
    void configureClipParent();
    void createNullObjectForSelection();
    bool createNullAtSolvePoint(int index);

    // US-3D-11: motion-graphics sprint — 4 new menu actions
    void open3DExtrudedText();
    void editClipExpressionBindings();
    void editClipWiggle();
    void openCameraMotionDialog();
    void openLight3DDialog();

    // US-HW-10: Sprint 9 hardware/perf — 3 new menu actions
    void onSceneCutDetect();
    void onAudioDuckingSettings();
    void onCollectProject();
    // US-1408: File > メディアを再リンク…. refreshOfflineBadges() replaces the
    // Timeline's offline cache from a populateProjectData() + missingFiles() pass.
    void relinkMediaFromMenu();
    void refreshOfflineBadges();

    // US-EXT-10: Sprint 10 pro extensions — 3 new menu actions
    void onHDRSettings();
    void onTimecodeBurnInSettings();
    void onAIProcessing();
    void onPluginBrowser();

    // US-WF-D: Sprint 11 workflow — 3 new menu actions
    void openAIMaskDialog();
    void openAudioClipEditorDialog();
    // US-1111: edits the EQ of audio clip (audioTrackIdx, clipIdx) itself; volume / pan hidden.
    void openAudioClipEditorDialog(int audioTrackIdx, int clipIdx);
    void runMagneticTimelineDemo();

    // US-PT-B: Sprint 15 — Planar (4-corner) tracker dialog
    void openPlanarTrackerDialog();
    void applyCameraSolve(const camsolve::CameraSolveApplied& applied);

    // US-TP-6: PRD-TP — モーショントラッカー preset 適用ダイアログ
    void showMotionTrackerDialog();

    // US-SC-B: Sprint 12 — ショートカット設定ダイアログ
    void openShortcutCustomizeDialog();
    void onShowCredentialDialog();

    // US-SC2-B: Sprint 13 — SNS 向けエクスポートダイアログ
    void openSocialExportDialog();

    // US-CAP-B: Sprint 14 — 字幕エディタダイアログ
    void openCaptionEditorDialog();
    // Phase 6 Wave 2 (US-6B-4): 動画→Whisper 文字起こし Dialog を開く
    void openWhisperTranscribeDialog();
    // Phase 6 Wave 3 (US-6C-4): 文字起こしからハイライト検出 Dialog を開く
    void openTranscriptHighlightDialog();
    // Phase 6 Wave 4 (US-6D-4): ハイライトから自動カット Dialog を開く
    void openAutoClipDialog();
    // TB-4: テキストベース編集 Dialog を開く。文字起こし結果を一覧表示し、
    // 削除対象に選んだセグメントの区間をタイムラインからリップル削除する。
    void openTextBasedEdit();
    // PPTX: PowerPoint 資料書き出し Dialog を開く。文字起こし / マーカー / タイトルから
    // pptxexport::Deck を組み立て、.pptx を書き出す (生成は純粋エンジンに委譲)。
    void openPptxExport();
    void exportAscCdl();   // ASC CDL (.cc/.ccc/.cdl) 書き出しダイアログを開く
    // US-CP-4: コマンドパレット (Ctrl+Shift+P) を開く。全メニュー QAction を
    // index 化し、CommandPaletteDialog で検索・実行する。
    void openCommandPalette();

    // MP-5: メディアプールへファイルを取り込む (QFileDialog 複数選択 → MediaAsset 化)
    void importToMediaPool();
    // MP-5: メディアプールの素材ダブルクリックでタイムラインに取り込む
    void onMediaPoolAssetActivated(const QString &filePath);

    // SM-5: ソースモニター + 3点編集。メディアプールのダブルクリックは
    // 直接タイムラインへ取り込まず、いったんソースモニターへロードして
    // マークイン/アウト → 挿入/上書きの 3 点編集ワークフローに乗せる。
    void openInSourceMonitor(const QString &filePath,
                             double positionSec = 0.0);
    // 再生ヘッド直下の素材をソースモニターで同じフレーム位置に開く。
    void matchFrame();
    // 選択クリップを、メディアプールで選択中の素材へ置き換える。
    void replaceSelectedClipFromMediaPool();
    // ソースモニターの「挿入 (Insert)」押下。選択範囲を検証して
    // insertClip3PointActive で再生ヘッド位置へリップル挿入する。
    void onSourceInsertRequested(const threepoint::SourceSelection &sel);
    // ソースモニターの「上書き (Overwrite)」押下。選択範囲を検証して
    // overwriteClip3PointActive で再生ヘッド位置から上書きする。
    void onSourceOverwriteRequested(const threepoint::SourceSelection &sel);

    // AB-5: オーディオ バス パネルでルーティングが変更されたとき。SSOT である
    // m_audioBusRouting を AudioMixer::setBusRouting で反映する。
    void onAudioBusRoutingChanged();

    // US-INT-1: Sprint 16 — モバイルデバイス向けエクスポートダイアログ
    void onMobileExport();

    // US-INT-1: Sprint 16 — 外部ツール取り込みハブ (OBS/Affinity/Blender)
    void onImportHub();

    // US-INT-3: Sprint 17/18/19 — final integration menu slots.
    void onYoutubeUpload();   // Sprint 17 (US-YT-4): YouTube アップロード dialog
    void onCommentsPanel();   // Sprint 18 (US-COL-2): comment dock widget
    void onCollabHistory();   // Sprint 18 (US-COL-4): version history dialog
    void onColorMatch();      // Sprint 19 (US-CMA-3): auto color match dialog

    // US-INT-2: Sprint 20 — platform integration / export / smart-edit / cloud render.
    void openVimeoUploadDialog();
    void openTwitchStreamDialog();
    void openFrameIoImportDialog();
    void openDavinciExportDialog();
    void openFcpxmlExportDialog();
    // ED-3: CMX3600 EDL 書き出し。V1 クリップ列を edl::fromClips → toCmx3600 で
    // *.edl テキストへ直列化する純粋エンジン経由のエクスポート。
    void exportEdl();
    void openSmartEditDialog();
    void openCloudRenderDialog();

    // US-INT-2: Sprint 21 — platform expansion / mastering / batch export.
    void openXVideoDialog();
    void openInstagramDialog();
    void openProjectTemplateDialog();
    void openLoudnessDialog();
    void openHdrDialog();
    void openBatchExportDialog();

    // US-INT-2: Sprint 22 — keying / restoration / animated export / easing /
    // subtitle translation / lower-third / watermark.
    void openChromaKeyDialog();
    void openAudioRestoreDialog();
    void openVoiceIsolationDialog();
    void openAnimExportDialog();
    void openEasingEditorDialog();
    void openSubtitleTranslatorDialog();
    void openLowerThirdDialog();
    void openWatermarkDialog();

    // SP-4: スペクトル音声修復 (iZotope RX 風オフライン処理)。
    void openSpectralRepair();

    // AC-4: ACES カラーマネジメント設定ダイアログを開く。SSOT である
    // m_acesPipeline を編集し、OK で確定する (永続化は project save/load 経由)。
    void openColorManagement();

    // DV-4: Dolby Vision メタデータ設定ダイアログを開く。SSOT である
    // m_dolbyVision を編集し、OK で確定する (永続化は project save/load 経由)。
    // ダイアログの「XML をエクスポート...」から DV XML をファイル書き出しする。
    void openDolbyVision();

    // CC-4: 放送用クローズドキャプション (CEA-608/708) 設定ダイアログを開く。
    // SSOT である m_broadcastCaption を編集し、OK で確定する (永続化は
    // project save/load 経由)。既存字幕があれば cue 源として充填し、ダイアログの
    // 「SCC をエクスポート...」から SCC サイドカーをファイル書き出しする。
    void openBroadcastCaption();

    // AM-4: 自動背景除去 / マッティング ダイアログを開く。現在の選択クリップから
    // 1 フレームを取得 (取れなければ QFileDialog で画像を開く) して
    // AutoMatteDialog へ渡し、適用されたら生成マット (透過 PNG) / 合成結果を
    // ファイルへ書き出してステータスバーへ通知する。
    // TODO: クリップエフェクトとしての毎フレーム適用は次段スコープ。
    void openAutoMatte();
    // OR-4: 選択中クリップのマスクを使った決定論的なオブジェクト除去。
    // 連番 PNG を TimelineSequence として取り込み、新規クリップにする。
    void openObjectRemoval();

    // User-customizable "お気に入り" menu — opens FavoritesEditDialog, then
    // persists the chosen action ids to QSettings and rebuilds the menu.
    void editFavorites();
    void showMcpConnectionInfo();

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;
    void dragEnterEvent(QDragEnterEvent *event) override;
    void dropEvent(QDropEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    void closeEvent(QCloseEvent *event) override;
    void changeEvent(QEvent *event) override;
    void showEvent(QShowEvent *event) override;

private:
    enum class ExportEntry { Normal, MobileBatch };
    // Returns the job unprepared: the normal / mobile callers run prepareExportJobAsync next.
    // When projectLoudnessGainDb is given it receives job.loudnessGainDb as it was BEFORE
    // measurement (what RenderQueue::setLoudnessGainDb must keep receiving).
    RenderJob buildExportRenderJob(const ExportConfig &config, ExportEntry entry,
                                   double *projectLoudnessGainDb = nullptr);
    // Normal / mobile export: runs loudnessauto::prepareJobAsync behind an indeterminate
    // progress dialog (objectName "loudnessPrepareProgress", Cancel) and then calls next with
    // the prepared job. A cancelled preparation removes the job's temp files and never calls
    // next. autoLoudness OFF calls next at once without a dialog.
    void prepareExportJobAsync(RenderJob job, std::function<void(RenderJob)> next);
    // exportVideo after its dialog: builds the job, prepares it (prepareExportJobAsync) and
    // hands it to queueNormalExport, which finalizes the audio and adds it to the shared queue.
    void submitNormalExport(const ExportConfig &exportCfg);
    void queueNormalExport(RenderJob job, const ExportConfig &exportCfg, double projectLoudnessGainDb);
    noiseprint::NoisePrint m_noisePrint;
    QPointer<TimelineTrack> m_noisePrintMenuTrack;
    int m_noisePrintMenuClip = -1;
    bool noisePrintRange(TimelineTrack *track, int clipIndex, double *start, double *end) const;
    void processNoisePrint(TimelineTrack *track, int clipIndex, bool captureOnly);
    void updateAnimatedHslCache(const QVector<PlaybackEntry> &entries);
    void pushAnimatedHslPreview(double seconds);
    QVector<PlaybackEntry> m_animatedHslEntries;
    bool m_hasAnyAnimatedHsl = false;
    bool m_animatedHslCacheDirty = true;
    quint64 m_animatedHslSequenceGen = 0;
    struct HslPreviewCounts {
        int rebuilds = 0;
        int scans = 0;
        int evaluations = 0;
        int writes = 0;
    };
    HslPreviewCounts *m_hslPreviewCountsForTest = nullptr;
    bool m_animatedHslPreview = false;
    HslSecondaryGrade m_lastAppliedAnimatedHsl;
    bool m_hasLastAppliedAnimatedHsl = false;
    void setupMenuBar();
    // Beginner-friendly Japanese hover help for menu items. Iterates
    // m_menuHelpEntries and either sets each QAction's tooltip to its
    // description (enabled) or clears it (disabled). Persisted via
    // QSettings("VSimpleEditor","Preferences") key "showMenuHints".
    void applyMenuHelpTooltips(bool enabled);
    // Rebuilds the dynamic part of the お気に入り menu from the persisted
    // QSettings("VSimpleEditor","Preferences")/favoriteActions id list.
    // For each known id, adds a fresh lightweight proxy QAction that mirrors
    // the original action's icon/text and forwards trigger() to it. Always
    // re-appends a separator + the 「お気に入りを編集...」 action at the bottom.
    void rebuildFavoritesMenu();
    void setupToolBar();
    // US-CP-4: menuBar() の全トップメニューを再帰的に辿り、実行可能な QAction
    // (separator/サブメニュー親を除く) を cmdsearch::CommandEntry に変換して返す。
    // 同時に m_commandActions を id→QAction で再構築する。
    QVector<cmdsearch::CommandEntry> buildCommandEntries();
    void setupUI();
    void setupRecentFiles();
    void setupStatusBarWidgets();
    void updateGpuStatusBadge();
    // ステータスバー左下の再生速度ボタン。
    void updatePlaybackSpeedIndicator(double speed);
    void showPlaybackSpeedMenu();
    void saveWindowState();
    void restoreWindowPreferences();
    void restoreWindowState();
    // WS-3: m_workspaces (toJson) を QSettings に永続化 / 起動時に復元する。
    void saveWorkspacesToSettings();
    void loadWorkspacesFromSettings();
    void restoreStartupWorkspace();
    void updateWorkspaceSelection();
    void applyDefaultWorkspacePreset(const QString &name);
    void showWelcomeScreen();
    void hideWelcomeScreen();
    void loadMediaFile(const QString &filePath, bool addToTimeline, const QString &statusPrefix);
    bool saveProjectToPath(const QString &filePath, QString *errorMessage = nullptr);
    bool openProjectFromPath(const QString &filePath,
                             QString *errorMessage = nullptr,
                             bool promptForMissingMedia = true);
    void updateStatusInfo();
    void updateAcesUiState();
    void updateEditActions();
    // 字幕エディタを生成のみ (表示しない)。MCP の add_caption / apply_captions 用。
    CaptionEditorDialog *ensureCaptionEditorDialog();
    // 字幕エディタが保持する caption::Track を V1 の1語字幕 overlay として適用する。
    // 成功で true、*appliedCount に overlay 数。失敗時は *err に日本語メッセージ。
    bool applyCaptionEditorTrackToTimeline(QString *err, int *appliedCount);
    void applyProjectConfig(const ProjectConfig &config);
    void applyTimecodeBurnInSettings(
        const TimecodeBurnInSettings &settings);
    void syncProjectLightingToTimeline();
    // 書き出し用の音声ミックス (.m4a) を temp に作り、そのパスを返す。ミックスが
    // 不要 (パススルーで正しい) なら空文字列。失敗時は *error に日本語メッセージ。
    // GUI の exportVideo と MCP の export_video が同じ経路で使う。
    QString prepareExportAudioMix(QString *error, int audioKbps = 192);
    // exportVideo's step between buildExportRenderJob and addJob: makes the OFF-side audio
    // mix and attaches it to the job. On failure it removes every temp file the job holds
    // (including those prepareJob made) and returns false with *error set.
    bool finalizeExportJobAudio(RenderJob &job, const ExportConfig &config, QString *error);
    QString m_exportAudioMixErrorForTest; // selftest: non-empty forces a mix failure
    int exportAudioMixCallCountForTest = 0; // selftest: prepareExportAudioMix calls
    // 共有 RenderQueue (通常 / モバイル / MCP export_video) の唯一の生成点。
    RenderQueue *ensureRenderQueue();
    int renderCompleteNotificationCountForTest = 0; // selftest: shown completion notifications
    // Normal / mobile export progress dialog (objectName "exportProgressDialog") for the
    // shared queue's job `jobUuid` only: other jobs' progress / completion are ignored and
    // Cancel calls RenderQueue::cancelJob(jobUuid). onFinished runs once that job ends.
    void showExportProgressDialog(const QString &jobUuid, const QString &label,
        const QString &cancelText, const std::function<void(bool, const QString &)> &onFinished);
    QHash<QString, int> m_progressDialogUpdatesForTest; // selftest: dialog progress updates per job
    int progressDialogUpdateCountForTest(const QString &jobUuid) const
    { return m_progressDialogUpdatesForTest.value(jobUuid); }
    bool exportAudioOnly(const ExportConfig &config, QString *error);
    void updateTitle();
    void populateProjectData(ProjectData &data);
    void stopMeshEditTool();
    void stopPuppetPinTool();
    void applyLoadedProjectData(const ProjectData &data, const QString &filePath);
    // US-2001: the project's dirty state. Clean = the undo entry that was last
    // saved is on top and no edit outside undo happened since (m_dirtyOutsideUndo).
    void markProjectClean();
    // An edit outside undo; ignored while an undo restores or track indices remap.
    void markProjectDirty();
    void syncDirtyFromUndo();
    // Asks to save / discard / cancel when the project is modified. true = go on.
    bool maybeSaveChanges();
    void resetProject(const ProjectConfig &config);
    bool restoreFromAutosaveJson(const QString &json);
    void applyEditedProjectConfig(const ProjectConfig &newConfig);
    bool relinkMediaPaths(const QHash<QString, QString> &oldToNew,
                          QString *errorOut = nullptr);
    bool relinkMediaSidecars(const QHash<QString, QString> &oldToNew);
    void captureMediaRelinkSidecarsAtCurrentUndoIndex();
    void handleMediaRelinkHistoryChanged();
    // Audio FX dock undo (US-911): the one gesture -> saveUndoState hook of the
    // five docks, and the restore of a history entry's dock-edited FX.
    template <typename Panel>
    void connectAudioFxDockUndo(Panel *panel, const QString &tag);
    void restoreAudioFxUndoState(const QJsonObject &audioFx);
    QJsonObject collectExternalTrackState() const;
    void applyExternalTrackState(const QJsonObject &state);
    void remapExternalTrackIndices(bool audio, const QVector<int> &oldToNew);
    // US-1302: the position-keyed sidecars ("t:i": timeRemap) follow
    // Timeline::clipKeysRemapped and, through Timeline::setSidecarStateHooks,
    // every undo / redo. US-1706: the 3D text and the brush are on the clips;
    // the live brush cache drops the keys a remap moves or drops.
    void rekeyPositionKeyedSidecars(const Timeline::ClipKeyRemap &remap);
    QJsonObject collectSidecarState();
    void applySidecarState(const QJsonObject &state);
    void parkSidecars(const QString &key, const QString &uid);
    // US-1401: a dialog's accepted value for clip key `clipId` (nullopt removes it):
    // one undo point when it differs from the current one (toJson() compared), none
    // otherwise.
    void commitTimeRemapEntry(const QString &clipId, const timeremap::TimeRemapCurve &curve);
    void commitText3DConfig(const QString &clipId, const std::optional<QJsonObject> &config);
    // US-1302: the value a dropped key held, kept by the clip's "track|uid"
    // until a restore brings that clip back.
    struct ParkedSidecars {
        std::optional<TimeRemapClipEntry> timeRemap;
    };
    QHash<QString, ParkedSidecars> m_parkedSidecarsByUid;
    // Key -> uid of the placement the last collect / apply saw, rekeyed with the
    // sidecars; a dropped key's clip is already gone when the remap arrives.
    QHash<QString, QString> m_sidecarClipUidByKey;
    // US-2005: the time-remap entries of the sequences that are not active, parked
    // on Timeline::activeSequenceChanged by the same rule as Timeline's sidecars.
    // A restore that crosses sequences keeps the live entries it replaced and the
    // state's sequence id here until the switch signal (or restoreStateFinished).
    void onActiveSequenceChanged(const QString &oldId, const QString &newId);
    void syncActiveSequenceConfigToPreview();
    QHash<QString, QHash<QString, TimeRemapClipEntry>> m_timeRemapEntriesBySequence;
    QHash<QString, TimeRemapClipEntry> m_restoreLeavingTimeRemaps;
    QString m_restoreStateSequenceId;
    bool m_hasRestoreLeaving = false;
    void collectAudioState(ProjectData &data);
    void applyAudioState(const ProjectData &data);
    // US-2216: the drag / motion undo bursts. Each write stores the state it left (captured
    // after the write) and numbers the burst by its first write; the point is taken from
    // that state, in capture order, by the one commit routine the timers and the flush share.
    void captureUndoBurst(QTimer *timer);
    void commitUndoBurst(QTimer *timer);
    void flushPendingUndoPoints();
    QHash<QTimer *, std::shared_ptr<TimelineState>> m_undoBurstSnapshots;
    quint64 m_undoBurstSeq = 0;
    bool m_flushingUndoBursts = false;
    bool m_promptForMissingMedia = true;
    bool m_dirtyOutsideUndo = false;
    bool m_syncingDirtyFromUndo = false;
    bool m_remappingTrackIndices = false;
    std::function<QHash<QString, QString>(const QStringList &)> m_missingMediaResolver;
    std::function<UnsavedChangesChoice()> m_unsavedChangesPrompt;
    int m_unsavedChangesPromptCount = 0;
    std::function<QString()> m_saveAsPathProvider;
    bool m_saveFailureDialogSuppressed = false;
    static QString brushClipId(int trackIdx, int clipIdx);
    static QString particleClipKey(const ClipInfo &clip);
    bool selectedVideoClipRef(int &trackIdx, int &clipIdx, ClipInfo *clip = nullptr) const;
    bool selectedClipRef(TrackKind &kind, int &trackIdx, int &clipIdx,
                         ClipInfo *clip = nullptr) const;
    void replaceClipFromMediaPool(TrackKind kind, int trackIdx, int clipIdx);
    double clipTimelineStartSeconds(int trackIdx, int clipIdx) const;
    double clipSourceTimeAtPlayheadSeconds(int trackIdx, int clipIdx, const ClipInfo &clip) const;
    QImage decodeClipFrameAtSourceTime(const ClipInfo &clip, double sourceTimeSeconds) const;
    QImage decodeClipFrameByIndex(const ClipInfo &clip, int sourceFrameIndex, double sourceFps) const;
    void refreshSpecialClipPreview();
    void refreshEffectLibraryPreview();
    void applyStillCompareConfig();
    void applyEffectLibraryEntry(const QString &entryId,
                                 int trackIdx = -1, int clipIdx = -1);
    void addEffectLibraryKeyframe(const QString &entryId,
                                  const QString &paramName);
    void saveEffectLibraryPreset();
    void renameEffectLibraryPreset(const QString &entryId);
    void deleteEffectLibraryPreset(const QString &entryId);

    // プレビュー用 sequence のプロキシ解決を 1 箇所に集約する (プレビュー専用)。
    // 手動 isProxyMode と マルチトラック自動プロキシ (多トラック かつ
    // 重コーデック/高解像度) の両方をここで適用する。自動判定は各 PlaybackEntry を
    // playback::AutoProxyClip に変換し playback::AutoProxyPolicy::decide で行い、
    // metadata は非同期 probe キャッシュから読み、UI スレッドでは同期 probe しない。
    // plan.useProxyFor の原本パスは proxy mode に関係なく差し替え、plan.generateFor は
    // generateAllProxies で非ブロック生成キューに積む (Ready/Generating/今セッションで
    // 要求済みは二重起動しない)。audio 側は再判定せず映像側の useSet を使う。
    // 各エントリは高々 1 回だけ差し替え (二重変換防止)。
    // 書き出し経路には一切影響しない (export 用 sequence はこの関数を通らない)。
    // entries は in-place で書き換える。
    void resolvePreviewProxies(QVector<PlaybackEntry> &entries, bool allowAutoPlanning);
    void queueAutoProxyProbe(const QString &filePath);

    // US-1906: `*drewBrush` = the composite built at this time holds the brushes.
    // US-2111: `*v1Stab` = the stabilizer sample its V1 layer was warped with,
    // `*v1StabSourceSize` = that layer's decoded frame size (the unit of dx / dy) and
    // `*v1StabClipId` = brushClipId of the V1 clip it was sampled from.
    bool specialPreviewNeedsCpu(qint64 timelineUs) const;
    QImage buildSpecialClipComposite(double timelineSeconds, bool *drewBrush = nullptr,
                                     stabwarp::StabSample *v1Stab = nullptr,
                                     QSize *v1StabSourceSize = nullptr,
                                     QString *v1StabClipId = nullptr) const;
    QImage applyStoredRotoData(const QString &clipId, const QImage &frame, int sourceFrameIndex) const;
    // roto carrier (Timeline::rotoEntries) の唯一の書き手。空 entry なら削除し、
    // 1 回の saveUndoState で 1 undo にする。
    void storeRotoEntry(const QString &clipId, const RotoClipEntry &entry);
    void clearLiveBrushAnimations();
    BrushAnimation *materializeBrushAnimation(const QString &clipId);
    void syncBrushAnimationPreviewForClip(int trackIdx, int clipIdx);
    void updateBrushPreviewProgress(double timelineSec);
    void refreshSolvePointOverlay(double timelineSec);
    // selftest: the clipId syncBrushAnimationPreviewForClip last bound (empty once cleared).
    QString m_brushPreviewClipIdForTest;
    QString brushPreviewClipIdForTest() const { return m_brushPreviewClipIdForTest; }
    void applyVfxProjectState(const ProjectVfxState &state);

    VideoPlayer *m_player;
    Timeline *m_timeline;

    // マルチトラック自動プロキシ (プレビュー専用)。QSettings
    // "autoMultitrackProxy" 連動フラグ (既定 ON)。OFF のとき
    // resolvePreviewProxies は自動判定をスキップし従来挙動 (手動 isProxyMode のみ) に戻る。
    bool m_autoMultitrackProxy = true;
    // 非同期 metadata probe の結果キャッシュ (原本パス→判定用 clip 情報)。
    // resolvePreviewProxies から同期 probe しないためのプレビュー専用キャッシュ。
    QHash<QString, playback::AutoProxyClip> m_autoProxyProbeCache;
    QSet<QString> m_autoProxyProbePending;
    // 映像 sequence 側で最後に判定した「自動プロキシを使う原本パス」集合。
    // audio sequence 側は再 probe/generate せず、この集合だけを参照して差し替える。
    QSet<QString> m_autoProxyUseSet;
    // 今セッションで generateProxy を要求済みの原本パス。sequence 再発行のたびに
    // 再キューしないためのガード (Ready 化後は useProxyFor に回るため二重生成は
    // 起きないが、生成中の連続再発行に備える)。
    QSet<QString> m_autoProxyRequested;
    bool m_autoProxyRefreshPending = false;
    // メニュー「マルチトラック自動プロキシ」のトグル action。プロキシ設定
    // ダイアログのチェックと setAutoMultitrackProxy 経由で双方向同期する。
    QAction *m_autoMultitrackProxyAction = nullptr;
    QMetaObject::Connection m_generateProxiesAllReadyConnection;
    QMetaObject::Connection m_generateProxiesProgressConnection;

    class ProxyProgressDialog *m_proxyDialog = nullptr;
    class ColorGradingPanel *m_colorGradingPanel = nullptr;
    effectctrl::EffectControlsPanel *m_effectControlsPanel = nullptr;
    EffectLibraryPanel *m_effectLibraryPanel = nullptr;
    VfxControlsPanel *m_vfxControlsPanel = nullptr;
    QImage m_lastCompositedFrame;
    ProjectConfig m_projectConfig;
    ProjectConfig m_baseProjectConfig;
    QVector<OverlayItem> m_projectOverlays;
    QHash<QString, ParticleEmitterConfig> m_particleClipConfigs;
    struct MediaRelinkSidecarState {
        QVector<OverlayItem> overlays;
        QHash<QString, ParticleEmitterConfig> particleClipConfigs;
        QJsonObject audioFx; // audiofxui::undoState of the mixer at this entry
    };
    QVector<MediaRelinkSidecarState> m_mediaRelinkSidecarHistory;
    // US-2220: the sidecars of each pending undo burst, captured with its snapshot.
    QHash<QTimer *, MediaRelinkSidecarState> m_undoBurstSidecars;
    quint64 m_mediaRelinkObservedSaveSerial = 0;
    bool m_offlineRefreshQueued = false; // US-1408: coalesces mediaImported refreshes
    int m_mediaRelinkObservedUndoIndex = -1;
    // US-1706: the preview's cache of the clips' brushes (ClipInfo::brushData), keyed
    // "t:i"; an entry is reused only while the clip there still has the data it was built from.
    struct LiveBrushAnimation {
        BrushAnimation *animation = nullptr;
        QJsonObject brushData;
    };
    QHash<QString, LiveBrushAnimation> m_liveBrushAnimations;
    QHash<QString, TimeRemapClipEntry> m_timeRemapClipEntries;
    // US-1505: publishes Timeline's expression audio-level snapshot (its rebuild hook).
    void rebuildExpressionAudioEnv();
    std::shared_ptr<audiokf::EnvelopeCache> m_audioEnvelopeCache =
        std::make_shared<audiokf::EnvelopeCache>();
    Camera3D m_projectCamera;                                 // single per-project camera
    QJsonObject m_projectCameraUndoSlot;
    int m_projectCameraUndoTimelineDepth = -1;
    quint64 m_projectCameraUndoSaveSerial = 0;
    QVector<Light3D> m_projectLights;                         // project-level 3D lights
    QPointer<Light3DDialog> m_light3DDialog;
    QPointer<PuppetPinTool> m_puppetPinTool;
    QPointer<QAction> m_puppetPinAction;
    QPointer<MeshEditTool> m_meshEditTool;
    QPointer<QAction> m_meshEditAction;
    int m_selectedVideoTrackIndex = -1;
    int m_selectedVideoClipIndexTracked = -1;

    // US-HW-10: project-level audio ducking state, persisted via ProjectFile.
    QJsonObject duckingSettings() const;
    bool applyAudioDucking(int voice, const QSet<int> &targets, const DuckingParams &params,
                           QString *message);
    DuckingParams m_duckingParams;
    bool          m_duckingEnabled = false;

    // US-EXT-10: project-level HDR + AI processing state, persisted via
    // ProjectFile. HDRSettings is defined in ExportDialog.h; AIProcessingSettings
    // is defined in AIProcessingDialog.h.
    HDRSettings           m_hdrSettings;
    AIProcessingSettings  m_aiSettings;
    TimecodeBurnInSettings m_tcBurnIn;

    // US-AETEXT-12: AE text feature objects
    QVector<PathText *> m_pathTexts;
    QVector<Text3DLayer *> m_text3DLayers;
    QVector<TextMaskReveal *> m_textMaskReveals;
    QVector<TextPathWarp *> m_textPathWarps;
    QVector<VariableFontAxis *> m_variableFontAxes;
    QVector<MographText *> m_mographTexts;

    QAction *m_trackMotionAction = nullptr; // US-FEAT-D: motion tracking UI
    class QSlider *m_lutIntensitySlider = nullptr; // LUT intensity slider (0..100)
    QAction *m_solvePointOverlayAction = nullptr;  // US-1817: checkable, default off
    QAction *m_zoomToFitSequenceAction = nullptr;
    QAction *m_zoomToSelectionAction = nullptr;
    QAction *m_jumpTimecodeAction = nullptr;
    QAction *m_moveClipHeadAction = nullptr;
    QAction *m_moveClipTailAction = nullptr;
    QAction *m_selectSameLabelAction = nullptr;
    QAction *m_selectAllClipsAction = nullptr;
    QAction *m_selectForwardAction = nullptr;
    QAction *m_selectBackwardAction = nullptr;
    QAction *m_bladeAllAction = nullptr;
    QAction *m_rippleTrimBeforeAction = nullptr;
    QAction *m_rippleTrimAfterAction = nullptr;
    QAction *m_liftAction = nullptr;
    QAction *m_duplicateAction = nullptr;
    QAction *m_nudgeLeftAction = nullptr;
    QAction *m_nudgeRightAction = nullptr;
    QAction *m_nudgeLeft10Action = nullptr;
    QAction *m_nudgeRight10Action = nullptr;
    QAction *m_closeAllGapsAction = nullptr;

    QAction *m_splitAction;
    QAction *m_deleteAction;
    QAction *m_rippleDeleteAction;
    QAction *m_connectToStorylineAction = nullptr;
    QAction *m_disconnectFromStorylineAction = nullptr;
    QAction *m_storylineModeAction = nullptr;  // US-1203: checkable, default off
    QAction *m_copyAction;
    QAction *m_copyCurrentFrameAction = nullptr;
    QAction *m_pasteAction;
    QAction *m_copyEffectsAction = nullptr;
    QAction *m_pasteEffectsAction = nullptr;
    QAction *m_pasteAttributesAction = nullptr;
    QAction *m_undoAction;
    QAction *m_redoAction;
    QAction *m_snapAction;
    QAction *m_reverseClipAction = nullptr;
    QAction *m_colorManagementAction = nullptr;
    Exporter *m_exporter;
    QString m_projectFilePath; // current .veditor file
    int m_lastSaveImportHubMoved = 0; // US-1506: ImportHub files moved by the last save
    MultiCamSession *m_multiCam = nullptr;
    MotionTracker *m_motionTracker = nullptr;
    NoiseReduction *m_noiseReduction = nullptr;
    SubtitleGenerator *m_subtitleGen = nullptr;
    AutoSave *m_autoSave = nullptr;
    VideoStabilizer *m_stabilizer = nullptr;
    SpeedRamp *m_speedRamp = nullptr;
    AudioEQProcessor *m_audioEQ = nullptr;
    MarkerManager m_markerManager;
    RenderQueue *m_renderQueue = nullptr;
    QHash<QString, bool> m_renderNotifyTerminal; // uuid -> failed, latest jobsChanged snapshot
    QSet<QString> m_renderNotifyReported;        // uuids already counted by a notification
    ScreenRecorder *m_screenRecorder = nullptr;
    AIHighlight *m_aiHighlight = nullptr;
    // Phase 6 Wave 4 (US-6D-4): 直近の文字起こしハイライト検出結果。
    // openTranscriptHighlightDialog() の detect 成功時に保存し、
    // openAutoClipDialog() で自動カット範囲の計算ソースに使う。
    QVector<Highlight> m_lastHighlights;

    // US-SNS-7: SNS pack members
    SmartReframe m_smartReframe;
    QVector<SubtitleSegment> m_subtitleSegments;
    SubtitleStyle m_subtitleStyle;
    LoudnessPanel *m_loudnessPanel = nullptr;
    QDockWidget *m_loudnessDock = nullptr;
    bool m_loudnessMeasureRunning = false;

    // WS-3: ワークスペース (名前付きドックレイアウト)。m_workspaces が SSOT、
    // m_workspaceMenu が「表示」配下のサブメニュー (rebuildWorkspaceMenu で動的再構築)。
    workspace::WorkspaceManager m_workspaces;
    bool m_initialDockRestorePending = true;
    QMenu *m_workspaceMenu = nullptr;
    QToolBar *m_workspaceBar = nullptr;
    bool m_showToolbarTooltips = true;
    QAction *m_showToolGuidesAction = nullptr;
    ToolGuidePopup *m_toolGuidePopup = nullptr;
    QActionGroup *m_workspaceActionGroup = nullptr;  // 切替アクションの排他グループ

    // MP-5: メディアプール (NLE のビン/素材管理)。m_mediaPool が SSOT モデル、
    // m_mediaPoolDock が左ドックの UI。プロジェクト保存/読込で ProjectData
    // 経由に永続化する。
    mediapool::MediaPool m_mediaPool;
    MediaPoolDock *m_mediaPoolDock = nullptr;

    // MK-2: マーカー パネル ドック (右側)。Timeline を所有せず、markersChanged
    // を受けて setMarkers() で内容を同期するビュー。
    MarkerPanelDock *m_markerPanelDock = nullptr;

    // SM-5: ソースモニター ドック (右側)。素材を VideoPlayer でプレビューし、
    // マークイン/アウト後に insertRequested/overwriteRequested で 3 点編集する。
    SourceMonitorDock *m_sourceMonitorDock = nullptr;

    // STILLS-WIPE: AppData のスチル一覧と、その表示専用比較状態。
    stillstore::StillStore m_stillStore;
    StillGalleryDock *m_stillGalleryDock = nullptr;
    SequenceListDock *m_sequenceListDock = nullptr;
    stillcompare::Config m_stillCompare;
    QString m_activeStillId;
    QAction *m_stillCompareAction = nullptr;

    // AB-5: オーディオ バス パネル ドック (右側)。m_audioBusRouting が SSOT で、
    // パネルはそれをポインタで指すビュー。routingChanged を受けて AudioMixer へ
    // setBusRouting で反映し、プロジェクト保存/読込で ProjectData::audioBusRouting
    // 経由に永続化する。
    AudioBusPanel *m_audioBusPanel = nullptr;
    audiobus::AudioBusRouting m_audioBusRouting;

    // AC-4: ACES カラーマネジメント パイプライン設定の SSOT。
    // ColorManagementDialog で編集し、プロジェクト保存/読込で
    // ProjectData::acesPipeline 経由に永続化する。
    // TODO: レンダーパイプライン (プレビュー/エクスポート) への ACES 適用は後続。
    aces::AcesPipeline m_acesPipeline;

    // DV-4: Dolby Vision メタデータの SSOT。DolbyVisionDialog で編集し、
    // プロジェクト保存/読込で ProjectData::dolbyVision 経由に永続化する。
    dolbyvision::DolbyVisionMetadata m_dolbyVision;

    // CC-4: 放送用クローズドキャプション (CEA-608/708) の SSOT。
    // BroadcastCaptionDialog で編集し、プロジェクト保存/読込で
    // ProjectData::broadcastCaption 経由に永続化する。
    broadcastcc::BroadcastCaptionDoc m_broadcastCaption;

    QDockWidget *m_vfxControlsDock = nullptr;

    // Phase 14
    RecentFilesManager *m_recentFilesManager = nullptr;
    RecentFilesMenu *m_recentFilesMenu = nullptr;
    ScriptEngine *m_scriptEngine = nullptr;
    ScriptManager m_scriptManager;
    NetworkRenderServer m_networkRenderServer;

    // UI/UX (Phase 14b)
    QSplitter *m_mainSplitter = nullptr;
    WelcomeWidget *m_welcomeWidget = nullptr;
    QLabel *m_statusResolution = nullptr;
    QLabel *m_statusFps = nullptr;
    QLabel *m_statusDuration = nullptr;
    QLabel *m_statusTheme = nullptr;
    QToolButton *m_statusAces = nullptr;
    QToolButton *m_statusGpu = nullptr;
    bool m_hasContent = false;
    bool m_autoSaveStarted = false;

    // Text tool mode + right-side property panel (Adobe-style text tool).
    // m_previewSplitter wraps [m_player | m_toolPropertyStack] horizontally
    // and is the widget inserted into m_mainSplitter's top half.
    QSplitter *m_previewSplitter = nullptr;
    class QStackedWidget *m_toolPropertyStack = nullptr;
    QAction *m_textToolAction = nullptr;
    bool m_textToolActive = false;
    class QLineEdit *m_textToolLineEdit = nullptr;
    class QSpinBox *m_textToolSizeSpin = nullptr;
    class QPushButton *m_textToolColorButton = nullptr;
    class QDoubleSpinBox *m_textToolStartSpin = nullptr;
    class QDoubleSpinBox *m_textToolEndSpin = nullptr;
    QColor m_textToolColor;
    class QCheckBox *m_textToolGradientCheck = nullptr;
    class QPushButton *m_textToolGradientStartBtn = nullptr;
    class QPushButton *m_textToolGradientEndBtn = nullptr;
    class QDoubleSpinBox *m_textToolGradientAngleSpin = nullptr;
    class QComboBox *m_textToolGradientTypeCombo = nullptr;
    class QDoubleSpinBox *m_textToolGradientMidSpin = nullptr;
    class QCheckBox *m_textToolGradientReverseCheck = nullptr;
    QColor m_textToolGradientStart;
    QColor m_textToolGradientEnd;
    // Illustrator-style multi-stop gradient editor and per-stop controls.
    class GradientStopBar *m_textToolStopBar = nullptr;
    class QPushButton *m_textToolStopColorBtn = nullptr;
    class QDoubleSpinBox *m_textToolStopOpacitySpin = nullptr;
    class QDoubleSpinBox *m_textToolStopPosSpin = nullptr;
    class QPushButton *m_textToolGradientPresetSaveBtn = nullptr;
    class QPushButton *m_textToolGradientPresetLoadBtn = nullptr;
    class QCheckBox *m_textToolOutlineCheck = nullptr;
    class QPushButton *m_textToolOutlineColorBtn = nullptr;
    class QSpinBox *m_textToolOutlineWidthSpin = nullptr;
    QColor m_textToolOutlineColor;
    // Last drag rectangle on the preview in normalized 0.0–1.0 widget-relative
    // coordinates; populated by VideoPlayer::textRectRequested and consumed by
    // the 適用 button.
    QRectF m_textToolPendingRect;
    bool m_textToolHasPendingRect = false;

    void setupToolPropertyPanel();
    void onTextToolToggled(bool checked);
    void onTextRectRequested(const QRectF &normalizedRect);
    void onTextInlineCommitted(const QString &text, const QRectF &normalizedRect);
    void onTextOverlayEditCommitted(int overlayIndex, const QString &newText);
    void applyTextToolOverlay();
    void pushTextToolStyleToPreview();

    // Audio meters dock
    QDockWidget *m_audioMetersDock = nullptr;
    QDockWidget *m_audioMixerDock = nullptr;
    SpectrumAnalyzerDock *m_spectrumAnalyzerDock = nullptr;
    QList<QMetaObject::Connection> m_meterConnections;
    QList<class AudioMeterWidget *> m_audioMeterWidgets;
    class AudioMeterWidget *m_masterMeter = nullptr;
    void rebuildAudioMeters();

    // History dock
    HistoryDockWidget *m_historyDock = nullptr;
    QAction *m_vfxControlsAction = nullptr;

    // Beginner-friendly hover help: pairs of (menu action, Japanese
    // explanation). Populated in setupMenuBar() as each action is created;
    // applied/cleared by applyMenuHelpTooltips() and toggled via the
    // "メニューの説明を表示" preference.
    QVector<QPair<QAction *, QString>> m_menuHelpEntries;

    // US-CP-4: コマンドパレットの id→QAction マップ。openCommandPalette() の
    // たびに buildCommandEntries() で再構築され、commandTriggered(id) を受けて
    // 対応する QAction を trigger() する。
    QHash<QString, QAction *> m_commandActions;

    // User-customizable "お気に入り" menu support.
    // FavoritableAction::id は menuKey とメニュー内 index の文字列
    // (例: "file.0", "edit.1") で、翻訳後の表示文字列からは生成しない。
    // そのため UI 文言の変更ではお気に入り設定を維持できるが、メニュー途中への
    // アクション挿入では後続 ID がずれる。label = エディタに表示する現在の文言、
    // menuPath = ダイアログでグループ化する親メニュー名、action = 実体の QAction
    // (お気に入りメニューに追加する proxy はこれへ trigger() を転送) である。
    // setupMenuBar() で m_menuHelpEntries と同時に構築する。
    struct FavoritableAction {
        QString id;
        QString label;
        QString menuPath;
        QAction *action = nullptr;
        FavoritableActionRisk risk = FavoritableActionRisk::Safe;
    };
    QVector<FavoritableAction> m_favoritableActions;
    QMenu *m_favoritesMenu = nullptr;
    QAction *m_editFavoritesAction = nullptr;

    // Consolidation: docks for the per-track audio panels (EQ /
    // Compressor / Reverb / Noise Reduction). Created on first use and
    // re-used on subsequent menu invocations so toggling the action
    // shows/hides the same dock.
    QDockWidget *m_equalizerDock = nullptr;
    QDockWidget *m_deesserDock = nullptr;
    QDockWidget *m_multibandCompDock = nullptr;
    QDockWidget *m_compressorDock = nullptr;
    QDockWidget *m_reverbDock = nullptr;
    QDockWidget *m_noiseReductionDock = nullptr;

    // Modeless render queue dialog — kept alive between invocations so
    // running jobs persist when the user closes the window.
    class RenderQueueDialog *m_renderQueueDialog = nullptr;

    // US-WF-D: Sprint 11 workflow dialogs — kept alive between invocations.
    // m_aiMaskDialog hosts AIMask preview & generate UI; m_audioClipEditorDialog
    // is a lightweight QDialog wrapper around an AudioClipEditor widget.
    class AIMaskDialog *m_aiMaskDialog = nullptr;
    class QDialog *m_audioClipEditorDialog = nullptr;
    void showAudioClipEditorDialog(int eqTrackIdx, int clipIdx, bool volumePanEditable,
                                   qint64 durationMs, double volume, double pan);
    // US-1111: the clip the editor's EQ panel writes to (uid on the sequence it was opened on).
    QString m_clipEqTargetUid;
    QString m_clipEqTargetSeqId;
    bool resolveClipEqTarget(int &track, int &clip, bool *foreignSequence = nullptr) const;
    void syncAudioClipEditorEq(bool projectReplaced = false);
    QPointer<CredentialDialog> m_credentialDialog = nullptr;

    // US-PT-B: Sprint 15 — Planar (4-corner) tracker dialog, kept alive between invocations.
    PlanarTrackerDialog *m_planarTrackerDialog = nullptr;

    // PRD-PROJECT-PRESET US-PP-4: tracker dialog state persistence across project save/load.
    MotionTrackerProjectState  m_motionTrackerState;
    PlanarTrackerProjectState  m_planarTrackerState;

    // US-SC-B: Sprint 12 — ショートカット管理 (preset/カスタムバインド)。
    // m_shortcutManager は registerAction で登録した QAction* の弱参照を保ち、
    // m_shortcutCustomizeDialog はモードレスダイアログとして再利用する。
    shortcut::ShortcutManager *m_shortcutManager = nullptr;
    ShortcutCustomizeDialog *m_shortcutCustomizeDialog = nullptr;
    void registerCoreShortcuts();

    // US-SC2-B: Sprint 13 — SNS 向けエクスポートダイアログ (modeless, 再利用)
    SocialExportDialog *m_socialExportDialog = nullptr;

    // US-CAP-B: Sprint 14 — 字幕エディタダイアログ (modeless, 再利用)
    CaptionEditorDialog *m_captionEditorDialog = nullptr;

    // US-INT-1: Sprint 16 — モバイルエクスポート / 取り込みハブ (modeless, 再利用)
    MobileExportDialog *m_mobileExportDialog = nullptr;
    ImportHubDialog *m_importHubDialog = nullptr;

    // US-INT-3: Sprint 17/18/19 — final integration members (modeless, 再利用 / lazy-create)
    YoutubeUploadDialog          *m_youtubeUploadDialog = nullptr;
    CommentsDockWidget           *m_commentsDock        = nullptr;
    CollabHistoryDialog          *m_collabHistoryDialog = nullptr;
    ColorMatchDialog             *m_colorMatchDialog    = nullptr;
    youtube::oauth::AuthClient   *m_youtubeOAuth        = nullptr;
    youtube::manager::Manager    *m_youtubeManager      = nullptr;
    collab::CommentTrack         *m_commentTrack        = nullptr;
    collab::history::HistoryLog  *m_collabHistoryLog    = nullptr;

    // US-INT-2: Sprint 20 — platform expansion / export / smart-edit / cloud render.
    VimeoUploadDialog                  *m_vimeoUploadDialog;
    TwitchStreamDialog                 *m_twitchStreamDialog;
    frameio::importer::FrameIoImporter *m_frameIoImporter;
    cloudrender::Client                *m_cloudRenderClient;
    CloudRenderDialog                  *m_cloudRenderDialog;
    SmartEditDialog                    *m_smartEditDialog;
    vimeo::oauth::AuthClient           *m_vimeoOAuth;
    vimeo::manager::Manager            *m_vimeoManager;

    // US-INT-2: Sprint 21 — platform expansion / mastering / batch export.
    XVideoDialog                       *m_xVideoDialog;
    InstagramPublishDialog             *m_instagramDialog;
    ProjectTemplateDialog              *m_projectTemplateDialog;
    LoudnessMasterDialog               *m_loudnessDialog;
    HdrGradingDialog                   *m_hdrDialog;
    BatchExportDialog                  *m_batchExportDialog;

    // US-INT-2: Sprint 22 — keying / restoration / animated export / easing /
    // subtitle translation / lower-third / watermark.
    ChromaKeyRefineDialog              *m_chromaKeyDialog;
    AudioRestorationDialog             *m_audioRestoreDialog;
    AnimatedExportDialog               *m_animExportDialog;
    EasingCurveEditorDialog            *m_easingEditorDialog;
    SubtitleTranslatorDialog           *m_subtitleTranslatorDialog;
    LowerThirdDialog                   *m_lowerThirdDialog;
    WatermarkDialog                    *m_watermarkDialog;

    // Voice-over recording
    voiceover::VoiceOverDialog *m_voiceOverDialog = nullptr;

    // US-NODE-9: Node compositing mode
    NodeGraph *m_activeNodeGraph = nullptr;
    NodeCanvasWidget *m_nodeCanvas = nullptr;
    NodePropertiesPanel *m_nodePropsPanel = nullptr;
    QDockWidget *m_nodeCanvasDock = nullptr;
    QDockWidget *m_nodePropsDock = nullptr;
    NodeEvaluator *m_nodeEvaluator = nullptr;
    bool m_nodeModeActive = false;
    QString m_nodeModeClipId;

    QAction *m_nodeModeAction = nullptr;

    // PRD-MCP: HTTP サーバとツール実装は遅延生成する。MainWindow.h では
    // 前方宣言だけにして、MCP ヘッダの変更による再コンパイルを広げない。
    mcp::McpToolRegistry *m_mcpRegistry = nullptr;
    mcp::McpHttpServer *m_mcpServer = nullptr;
    mcp::McpEditorTools *m_mcpTools = nullptr;
    QAction *m_mcpToggleAction = nullptr;
    QAction *m_mcpConnectionInfoAction = nullptr;
    // --mcp-serve でのその場限りの起動中だけ true。QSettings の
    // mcpAutoStart を書き換えないためのガード。
    bool m_mcpSuppressAutoStartPersist = false;
    AiChatDock *m_aiChatDock = nullptr;
    QAction *m_aiChatAction = nullptr;              // 表示 > AI チャット
    QAction *m_llmAssistantToggleAction = nullptr;  // 表示 > 「LLM に指示を出す」ボタンを表示
    QToolButton *m_llmAssistantButton = nullptr;    // ステータスバー右端の入口
    QToolButton *m_statusSpeedButton = nullptr;     // ステータスバー左下の再生速度

    void ensureMcpServerComponents();

    void setupNodeCompositingDocks();
    void toggleNodeCompositingMode(bool on);
    void onNodeGraphChanged();
    void onNodeSelected(int id);

    // Wave 51/52: Pro NLE engine state owned by MainWindow
    void setupHardwareController();
    surround::SurroundProjectState m_surroundState;
    hwctrl::HardwareControllerRouter m_hwController;
    extplugin::ExternalPluginHost m_externalPluginHost;
};

class QComboBox;
class EqualizerPanel;

// Shared by the four audio panels and their headless regression gate.
namespace audiofxui {
void suppressEqualizerSelectionWrites(EqualizerPanel *panel);
void buildAudioTrackList(int audioTrackCount, QStringList &names,
                        QList<int> &ids, bool includeMaster = true);
void setTrackComboItems(QComboBox *combo, const QStringList &names,
                       const QList<int> &ids);
// Undo-relevant FX of the mixer: per-track chains + master EQ / DeEsser
// ("chains" / "masterChain"), with the DeEsser listen monitor cleared.
QJsonObject undoState(AudioMixer *mixer);
}

// Bytes -> parse result of the mask Bezier payload (base64 of the JSON in a clip name), the
// gradient preset file and the saved workspaces, through jsonclamp::parseWithClampFallback.
namespace plainjson {
QJsonDocument parseMaskBezierPayload(const QByteArray &base64Payload);
QJsonObject parseGradientPreset(const QByteArray &bytes);
// False (out untouched) when the text is not a JSON object.
bool parseWorkspaces(const QString &json, workspace::WorkspaceManager &out);
}
