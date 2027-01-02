cmake_minimum_required(VERSION 3.20)
project(v-simple-editor VERSION 0.14.0 LANGUAGES CXX)

set(VEDITOR_EDITION "classic" CACHE STRING "Build edition: classic (H.264/HEVC) | modern (+ AV1)")
set_property(CACHE VEDITOR_EDITION PROPERTY STRINGS classic modern)
message(STATUS "VEDITOR_EDITION = ${VEDITOR_EDITION}")
option(VEDITOR_PLANAR_TRACKER_SELFTEST "Enable the planar tracker synthetic self-test helper" OFF)
option(VEDITOR_EFFECT_PARAM_SCHEMA_SELFTEST "Enable the effect param schema round-trip self-test" OFF)
option(VEDITOR_BRUSH_SELFTEST "Enable the brush animation synthetic self-test helper" OFF)
option(VEDITOR_SNSPACK_SELFTEST "Enable the SNS pack synthetic self-test" OFF)
option(VEDITOR_NODEGRAPH_SELFTEST "Enable the node graph synthetic self-test" OFF)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
set(CMAKE_AUTOUIC ON)

# Qt6
find_package(Qt6 REQUIRED COMPONENTS Widgets Gui Multimedia MultimediaWidgets OpenGL OpenGLWidgets Network Concurrent Test)

# Sprint 16 / US-AFF-1: SVG rasterization for affinity::vector::loadSvg().
# Optional: when not present, AffinityVectorImporter.cpp returns a null QImage
# and the rest of the build still succeeds (the .cpp uses __has_include guards).
find_package(Qt6 QUIET COMPONENTS Svg)
find_package(Qt6 QUIET COMPONENTS Pdf)
find_package(Qt6 QUIET COMPONENTS GuiPrivate)

# Sprint 16 / US-BLE-1: optional FBX/Alembic mesh import via libassimp.
# When unavailable, BlenderMeshImporter.cpp falls back to OBJ/glTF only.
find_package(assimp QUIET)

# FFmpeg — find headers and libraries (works with vcpkg on all platforms)
find_path(FFMPEG_INCLUDE_DIR libavformat/avformat.h)
find_library(AVFORMAT_LIBRARY avformat)
find_library(AVCODEC_LIBRARY avcodec)
find_library(AVUTIL_LIBRARY avutil)
find_library(SWSCALE_LIBRARY swscale)
find_library(SWRESAMPLE_LIBRARY swresample)
find_library(AVFILTER_LIBRARY avfilter)

if(NOT AVFORMAT_LIBRARY)
    message(FATAL_ERROR "FFmpeg not found. Install via: vcpkg install ffmpeg")
endif()

set(APP_EXECUTABLE_TYPE "")
set(APP_RESOURCES "")
set(V1_PREFETCH_SELFTEST src/selftests/v1_decode_prefetch_selftest.cpp)
if(WIN32)
    set(APP_EXECUTABLE_TYPE WIN32)
    set(APP_RESOURCES resources/app-icon.rc)
    set(V1_PREFETCH_SELFTEST src/selftests/v1_decode_prefetch_windows.cpp)
endif()

add_executable(${PROJECT_NAME} ${APP_EXECUTABLE_TYPE}
    # PRD-B ④ — libavcore shared helpers (Probe + Encode + Concat + Decode + VideoFilterGraph).
    src/libavcore/Probe.h
    src/libavcore/Probe.cpp
    src/libavcore/Encode.h
    src/libavcore/Encode.cpp
    src/libavcore/Concat.h
    src/libavcore/Concat.cpp
    src/libavcore/FrameGrab.h
    src/libavcore/FrameGrab.cpp
    src/libavcore/Decode.h
    src/libavcore/Decode.cpp
    src/libavcore/VideoFilterGraph.h
    src/libavcore/VideoFilterGraph.cpp
    src/libavcore/AudioExtract.h
    src/libavcore/AudioExtract.cpp

    # PRD-MCP: MCP (Model Context Protocol) サーバのプロトコル層。
    # トランスポート非依存 / GUI 非依存 — HTTP と stdio ブリッジの両方が使う。
    src/mcp/McpProtocol.h
    src/mcp/McpProtocol.cpp
    src/mcp/McpEditPrompts.h
    src/mcp/McpEditPrompts.cpp
    src/mcp/McpToolRegistry.h
    src/mcp/McpToolRegistry.cpp
    src/mcp/McpHttpServer.h
    src/mcp/McpHttpServer.cpp
    src/mcp/McpEditorTools.h
    src/mcp/McpEditorTools.cpp
    src/mcp/McpStdioBridge.h
    src/mcp/McpStdioBridge.cpp
    src/mcp/McpConnectionInfoDialog.h
    src/mcp/McpConnectionInfoDialog.cpp
    src/AiChatDock.h
    src/ai/AiEditPresets.h
    src/ai/AiEditPresets.cpp
    src/ai/AssetSearchService.h
    src/ai/AssetSearchService.cpp
    src/ai/AssetSearchSettingsDialog.h
    src/ai/AssetSearchSettingsDialog.cpp
    src/ai/EditStyleManagerDialog.h
    src/ai/EditStyleManagerDialog.cpp
    src/AiChatDock.cpp

    # PRD-SPLIT-MAIN-1: selftest registry (table + dispatch helpers).
    src/selftests/SelftestRegistry.h
    src/selftests/SelftestRegistry.cpp
    src/selftests/roto_selftest.cpp
    src/selftests/audio_fixture_selftest.cpp
    src/selftests/render_fixture_selftest.cpp

    # PRD-PHASE5B-OAUTH-MOCK-HARNESS: localhost OAuth/upload mock server for e2e selftests.
    src/selftests/oauth_mock_server.h
    src/selftests/oauth_mock_server.cpp
    src/selftests/oauth_refresh_e2e_selftest.cpp
    src/selftests/cred_audit_log_selftest.cpp

    # PRD-SPLIT-MAIN-2 Phase 1: preset selftests (moved from src/main.cpp).
    src/selftests/preset_selftests.cpp

    # PRD-SPLIT-MAIN-2 Phase 2: parity + track-matte selftests (moved from src/main.cpp).
    src/selftests/parity_matte_selftests.cpp
    src/selftests/keyframe_copy_selftest.cpp
    src/selftests/keyframe_anim_parity_selftest.cpp
    src/selftests/KeyframeLoopSelftest.cpp
    src/selftests/MotionPresetSelftest.cpp
    src/selftests/motion_blur_parity_selftest.cpp
    src/selftests/MotionBlurP2Selftest.cpp
    src/selftests/effect_keyframe_parity_selftest.cpp
    src/selftests/safe_leavecolor_selftest.cpp
    src/selftests/keyers_selftest.cpp
    src/selftests/effect_mask_selftest.cpp
    src/selftests/EffectPresetSelftest.cpp
    src/selftests/EffectLibrarySelftest.cpp
    src/selftests/VfxFootageSelftest.cpp
    src/selftests/VfxGeneratorsSelftest.cpp
    src/selftests/effect_timing_selftest.cpp
    src/selftests/bezier_easing_selftest.cpp
    src/selftests/blend_images_selftest.cpp
    src/selftests/EasingPresetsSelftest.cpp
    src/selftests/SpatialPathSelftest.cpp
    src/selftests/SmartRenderSelftest.cpp
    src/selftests/LoudnessExportWireSelftest.cpp
    src/selftests/legacy_kf_selftest.cpp
    src/selftests/loudness_auto_selftest.cpp
    src/selftests/loudness_persist_selftest.cpp
    src/selftests/FrameExportSelftest.cpp
    src/selftests/FrameClipboardSelftest.cpp
    src/selftests/seq_from_clip_selftest.cpp
    src/selftests/sequence_dock_selftest.cpp
    src/selftests/NestSequenceSelftest.cpp
    src/selftests/PrecomposeE2ESelftest.cpp
    src/selftests/BatchExportE2ESelftest.cpp
    src/selftests/AdjustmentLayerSelftest.cpp
    src/selftests/ClipMaskSelftest.cpp
    src/selftests/DeflickerSelftest.cpp
    src/selftests/ObjectRemovalSelftest.cpp
    src/selftests/Light3DSelftest.cpp
    src/selftests/camera3d_selftest.cpp
    src/selftests/camtrack_solve_selftest.cpp
    src/selftests/camtrack_ui_selftest.cpp
    src/selftests/camera_solve_selftest.cpp
    src/selftests/camsolve_probe_selftest.cpp
    src/selftests/feature_tracker_selftest.cpp
    src/selftests/gate_tally_selftest.cpp
    src/selftests/sfm_two_view_selftest.cpp
    src/selftests/solve_points_selftest.cpp
    src/selftests/bundle_adjust_selftest.cpp
    src/selftests/VoiceIsolationSelftest.cpp
    src/selftests/noise_print_selftest.cpp
    src/selftests/GradeLggSerializationSelftest.cpp
    src/selftests/color_warper_selftest.cpp
    src/selftests/warp_fx_selftest.cpp
    src/selftests/watchdog_selftest.cpp
    src/selftests/offset_wheel_selftest.cpp
    src/selftests/GradeLogWheelSelftest.cpp
    src/selftests/GradeKeyframeSelftest.cpp
    src/selftests/grade_keyframe_ext_selftest.cpp
    src/selftests/GradeWheelWiringSelftest.cpp
    src/selftests/MediaPoolDragSelftest.cpp
    src/selftests/TextSpacingSelftest.cpp
    src/selftests/VersionedSaveSelftest.cpp
    src/selftests/project_diff_selftest.cpp
    src/selftests/tcburn_selftest.cpp
    src/selftests/dynzoom_selftest.cpp

    # PRD-SPLIT-MAIN-3 Phase 3-A: libavcore-backed selftests (moved from src/main.cpp).
    src/selftests/libavcore_selftests.cpp

    # PRD-SPLIT-MAIN-3 Phase 3-B: effects selftests (moved from src/main.cpp).
    src/selftests/effects_selftests.cpp
    src/selftests/Text3dPreviewSelftest.cpp
    src/selftests/text3d_export_selftest.cpp
    src/selftests/extrude_mesh_selftest.cpp
    src/selftests/brush_export_selftest.cpp
    src/selftests/AeFxBlurSelftest.cpp
    src/selftests/AeFxColorSelftest.cpp
    src/selftests/AeFxColor2Selftest.cpp
    src/selftests/log_to_rec709_selftest.cpp
    src/selftests/psd_import_selftest.cpp
    src/selftests/lut_import_selftest.cpp
    src/selftests/lut_gl_selftest.cpp
    src/selftests/lens_distort_selftest.cpp
    src/selftests/AeFxDistortSelftest.cpp
    src/selftests/AeFxDistort2Selftest.cpp
    src/selftests/AeFxGenerateSelftest.cpp
    src/selftests/AeFxStylizeSelftest.cpp
    src/selftests/puppet_pin_selftest.cpp
    src/selftests/mesh_warp_selftest.cpp
    src/selftests/special_composite_selftest.cpp
    src/selftests/stabilizer_export_selftest.cpp
    src/selftests/ramp_export_selftest.cpp
    src/selftests/filejob_parity_selftest.cpp
    src/selftests/clip_sidecar_selftest.cpp
    src/selftests/surface_tool_selftest.cpp
    src/selftests/rolling_shutter_selftest.cpp
    src/selftests/fxgrain_echo_selftest.cpp

    # PRD-SPLIT-MAIN-3 Phase 3-C: Sprint 11-22 サービス selftests (moved from src/main.cpp).
    src/selftests/sprint_selftests.cpp

    # PRD-SPLIT-MAIN-3 Phase 3-D: misc selftests (moved from src/main.cpp, final phase).
    src/selftests/misc_selftests.cpp

    src/main.cpp
    src/util/CrashHandler.cpp
    src/util/HangDump.cpp
    src/util/Logger.cpp
    src/util/RcPause.h
    src/DynamicZoom.h
    src/DynamicZoom.cpp
    src/DynamicZoomDialog.h
    src/DynamicZoomDialog.cpp
    src/MainWindow.cpp
    src/ContextMenuOrder.h
    src/ContextMenuOrder.cpp
    src/VideoPlayer.cpp
    src/Timeline.cpp
    src/TimelineClipBadges.h
    src/TimelineClipBadges.cpp
    src/Timecode.cpp
    src/Timecode.h
    src/SnapEngine.cpp
    src/ProjectSettings.cpp
    src/SequenceSettingsDialog.h
    src/SequenceSettingsDialog.cpp
    src/ExportDialog.cpp
    src/ExportUserPresets.h
    src/ExportUserPresets.cpp
    src/ExportRange.h
    src/ExportRange.cpp
    src/Exporter.cpp
    src/TimecodeBurnIn.h
    src/TimecodeBurnIn.cpp
    src/TimecodeBurnInDialog.h
    src/TimecodeBurnInDialog.cpp
    src/FrameDiff.cpp
    src/FrameExport.h
    src/SequenceExport.cpp
    src/SequenceExport.h
    src/ExrSequenceWriter.cpp
    src/ExrSequenceWriter.h
    src/FrameExport.cpp
    src/FrameClipboard.h
    src/FrameClipboard.cpp
    src/TimelineFrameRenderer.cpp
    src/SmartRender.h
    src/SmartRender.cpp
    src/TextOverlayBake.h
    src/TextOverlayBake.cpp
    src/TrackMatteBake.h
    src/TrackMatteBake.cpp
    src/ClipGeometry.h
    src/ClipGeometry.cpp
    src/mask/ClipMask.h
    src/mask/ClipMask.cpp
    src/LayerStyle.h
    src/LayerStyle.cpp
    src/clipanim/ClipAnim.h
    src/clipanim/ClipAnim.cpp
    src/TrackMatteKey.h
    src/RotoClipEntry.h
    src/RotoApply.h
    src/RotoApply.cpp
    src/TrackMatteKey.cpp
    src/CodecDetector.cpp
    src/UndoTrace.h
    src/UndoTrace.cpp
    src/VersionedSave.h
    src/VersionedSave.cpp
    src/ProjectDiff.h
    src/ProjectDiff.cpp
    src/ProjectDiffDialog.h
    src/ProjectDiffDialog.cpp
    src/UndoManager.cpp
    src/Overlay.cpp
    src/OverlayDialogs.cpp
    src/AutoColor.h
    src/AutoColor.cpp
    src/VideoEffect.cpp
    src/VideoEffectRef.h
    src/VideoEffectRef.cpp
    src/PerfBench.h
    src/PerfBench.cpp
    src/PerformanceProfile.h
    src/PerformanceProfile.cpp
    src/WbPick.h
    src/WbPick.cpp
    src/FractalNoise.h
    src/FractalNoise.cpp
    src/EffectParamSchema.h
    src/EffectParamSchema.cpp
    src/VideoEffectDialogs.cpp
    src/ColorGradingPanel.cpp
    src/HueSatWarpWidget.h
    src/HueSatWarpWidget.cpp
    src/ColorWheelWidget.cpp
    src/CredentialDialog.cpp
    src/CredentialVault.h
    src/CredentialVault.cpp
    src/CredentialAuditLog.h
    src/CredentialAuditLog.cpp
    src/PremiereXmlExporter.h
    src/PremiereXmlExporter.cpp
    src/YtdlpDownloadDialog.h
    src/YtdlpDownloadDialog.cpp
    src/YtdlpDownloader.h
    src/YtdlpDownloader.cpp
    src/YoutubeChapterGen.h
    src/YoutubeChapterGen.cpp
    src/selftests/ytdlp_downloader_selftest.cpp
    src/selftests/premiere_xml_selftest.cpp
    src/selftests/youtube_chapter_selftest.cpp
    src/selftests/auto_clip_gen_selftest.cpp
    src/selftests/command_search_selftest.cpp
    src/selftests/import_ingest_selftest.cpp
    src/selftests/keyword_bins_selftest.cpp
    src/selftests/media_pool_selftest.cpp
    src/selftests/media_pool_rating_selftest.cpp
    src/selftests/three_point_edit_selftest.cpp
    src/selftests/trim_ops_selftest.cpp
    src/CommandSearch.h
    src/CommandSearch.cpp
    src/MediaPool.h
    src/MediaPool.cpp
    src/MediaPoolDock.cpp
    src/ThumbnailCache.h
    src/ThumbnailCache.cpp
    src/selftests/clip_filmstrip_selftest.cpp
    src/selftests/media_pool_thumbs_selftest.cpp
    # SM (ソースモニター3点編集): 純粋エンジン + ドック (SM-2 で本体実装)。
    src/ThreePointEdit.h
    src/ThreePointEdit.cpp
    # TR (トリムツール): Ripple/Roll/Slip/Slide の純粋計算エンジン。
    src/TrimOps.h
    src/TrimOps.cpp
    # AB (オーディオバス): Fairlight 風バス/サブミックス/AUXセンドの純粋エンジン。
    src/AudioBusRouting.h
    src/AudioBusRouting.cpp
    src/audio/AutoDucking.h
    src/audio/AutoDucking.cpp
    src/playback/AudioPan.h
    src/playback/smartrender_flag.h
    src/SilenceCut.cpp
    src/BeatDetect.cpp
    src/MusicRemix.cpp
    src/MusicRemixDialog.cpp
    src/DialogueLeveler.cpp
    src/DialogueLevelerDialog.cpp
    src/AudioBusPanel.cpp
    src/selftests/audio_bus_selftest.cpp
    src/selftests/audio_trackfx_selftest.cpp
    src/selftests/audio_xfade_selftest.cpp
    src/selftests/morph_cut_selftest.cpp
    src/selftests/transition_export_selftest.cpp
    src/selftests/transition_params_selftest.cpp
    src/selftests/AutoDuckingSelftest.cpp
    src/selftests/AudioChannelMapSelftest.cpp
    src/selftests/StereoPanSelftest.cpp
    src/selftests/ExportRangeSelftest.cpp
    src/selftests/CapcutCaptionSelftest.cpp
    src/selftests/AutoColorSelftest.cpp
    src/selftests/LayerStyleSelftest.cpp
    src/selftests/LayerStyleUiSelftest.cpp
    src/selftests/RightclickPausePrefSelftest.cpp
    src/selftests/context_menu_order_selftest.cpp
    src/selftests/multiband_comp_selftest.cpp
    src/selftests/sequence_settings_selftest.cpp
    src/selftests/blade_mcp_ripple_selftest.cpp
    src/selftests/speed_ramp_audio_selftest.cpp
    src/selftests/ssot_decode_cache_selftest.cpp
    src/selftests/av_sync_playback_selftest.cpp
    ${V1_PREFETCH_SELFTEST}
    src/selftests/audio_audible_clock_selftest.cpp
    src/selftests/playback_deadline_selftest.cpp
    src/selftests/playback_stats_selftest.cpp
    src/selftests/audio_preroll_policy_selftest.cpp
    src/selftests/audio_preroll_selftest.cpp
    src/selftests/playback_perf_policy_selftest.cpp
    src/selftests/playback_perf_preview_selftest.cpp
    src/selftests/playback_perf_hud_selftest.cpp
    src/selftests/ramp_playback_sync_selftest.cpp
    src/selftests/streaming_auth_harness_selftest.cpp
    src/selftests/wave46_carryover_selftest.cpp
    src/selftests/wave47_pro_integration_selftest.cpp
    src/color/CameraRawDevelop.cpp
    src/color/CameraRawDevelop.h
    src/color/ProRawFormatBridge.cpp
    src/color/ProRawFormatBridge.h
    src/audio/VoiceIsolationDsp.cpp
    src/audio/VoiceIsolationDsp.h
    src/audio/SpatialAudio714.cpp
    src/audio/SpatialAudio714.h
    src/ai/TranscriptTextEditor.cpp
    src/ai/TranscriptTextEditor.h
    src/ai/TranscriptEditorDialog.cpp
    src/ai/TranscriptEditorDialog.h
    src/ai/LocalAiRuntimeBridge.cpp
    src/ai/LocalAiRuntimeBridge.h
    src/BlenderVfxRoundtrip.cpp
    src/BlenderVfxRoundtrip.h
    src/BlenderRoundtripDialog.cpp
    src/BlenderRoundtripDialog.h
    src/animation/CelAnimationEngine.cpp
    src/animation/CelAnimationEngine.h
    src/animation/CelAnimationDialog.cpp
    src/animation/CelAnimationDialog.h
    src/collab/ReviewCommentExchange.cpp
    src/collab/ReviewCommentExchange.h
    src/collab/ReviewCommentDialog.cpp
    src/collab/ReviewCommentDialog.h
    src/templates/MotionTemplateLibrary.cpp
    src/templates/MotionTemplateLibrary.h
    src/templates/MotionTemplateBrowserDialog.cpp
    src/templates/MotionTemplateBrowserDialog.h
    src/CameraRawPanel.cpp
    src/CameraRawPanel.h
    src/selftests/camera_raw_selftest.cpp
    src/SurroundPanner.cpp
    src/SurroundPanner.h
    src/SurroundMeterLimiter.cpp
    src/SurroundMeterLimiter.h
    src/ProjectHealthAuditor.cpp
    src/ProjectHealthAuditor.h
    src/ProjectHealthDialog.cpp
    src/ProjectHealthDialog.h
    src/HardwareController.cpp
    src/HardwareController.h
    src/selftests/surround_controller_selftest.cpp
    src/ExternalPluginHost.cpp
    src/ExternalPluginHost.h
    src/ExternalPluginChain.cpp
    src/ExternalPluginChain.h
    src/SurroundPannerDialog.cpp
    src/SurroundPannerDialog.h
    src/HardwareControllerDialog.cpp
    src/HardwareControllerDialog.h
    src/NativeControllerInput.cpp
    src/NativeControllerInput.h
    src/ExternalPluginHostDialog.cpp
    src/ExternalPluginHostDialog.h
    src/selftests/external_plugin_host_selftest.cpp
    src/selftests/wave51_gui_integration_selftest.cpp
    src/selftests/wave52_surround_production_selftest.cpp
    src/selftests/wave53_native_controller_selftest.cpp
    src/selftests/wave54_external_plugin_chains_selftest.cpp
    src/selftests/wave55_export_hid_parity_selftest.cpp
    src/gpu/GpuShaderPipeline.cpp
    src/gpu/GpuShaderPipeline.h
    src/gpu/GpuSmartRenderCache.cpp
    src/gpu/GpuSmartRenderCache.h
    src/gpu/SmartCacheDialog.cpp
    src/gpu/SmartCacheDialog.h
    src/selftests/wave56_gpu_shader_pipeline_selftest.cpp
    src/plugins/OfxFullHost.cpp
    src/plugins/OfxFullHost.h
    src/selftests/wave57_ofx_full_host_selftest.cpp
    src/plugins/Vst3ComHost.cpp
    src/plugins/Vst3ComHost.h
    src/plugins/OutOfProcessPluginScanner.cpp
    src/plugins/OutOfProcessPluginScanner.h
    src/selftests/wave58_vst3_com_host_selftest.cpp
    src/color/BayerDngDecoder.cpp
    src/color/BayerDngDecoder.h
    src/selftests/wave59_bayer_dng_stress_selftest.cpp
    src/selftests/wave60_gpu_fx_production_selftest.cpp
    src/selftests/wave61_dng_timeline_render_selftest.cpp
    src/selftests/wave62_plugin_gui_full_selftest.cpp
    src/selftests/wave63_mcp_pro_tools_selftest.cpp
    src/selftests/wave64_parser_fuzz_hardening_selftest.cpp
    src/selftests/wave65_undo_4k_audit_selftest.cpp
    src/selftests/wave66_gpu_lut_production_selftest.cpp
    src/selftests/wave67_surround_meter_limiter_selftest.cpp
    src/selftests/wave68_shortcut_conflict_audit_selftest.cpp
    src/selftests/wave69_shortcut_dialog_ui_selftest.cpp
    src/selftests/wave70_mcp_diagnostics_tools_selftest.cpp
    src/selftests/wave71_dng_asshot_bitdepth_selftest.cpp
    src/selftests/wave72_mainwindow_shortcut_zero_conflict_selftest.cpp
    src/selftests/wave73_camera_raw_panel_asshot_selftest.cpp
    src/selftests/wave74_project_health_audit_selftest.cpp
    src/selftests/wave75_gpu_fused_raw_lut_selftest.cpp
    src/selftests/wave76_project_health_dialog_selftest.cpp
    src/selftests/wave77_surround_bs1770_lufs_selftest.cpp
    src/selftests/wave78_dng_gpu_e2e_selftest.cpp
    src/selftests/wave79_mainwindow_health_menu_selftest.cpp
    src/selftests/wave80_real_hw_probe_selftest.cpp
    src/selftests/wave81_gpu_settings_toggle_selftest.cpp
    src/selftests/wave82_surround_lufs_ui_selftest.cpp
    src/selftests/wave84_oop_plugin_scanner_selftest.cpp
    src/selftests/wave85_gpu_playback_cache_selftest.cpp
    src/selftests/wave86_pro_raw_bridge_selftest.cpp
    src/selftests/wave87_ai_voice_transcript_selftest.cpp
    src/selftests/wave88_spatial_audio_714_selftest.cpp
    src/selftests/wave89_collab_mogrt_pack_selftest.cpp
    src/selftests/wave90_final_parity_e2e_selftest.cpp
    src/selftests/wave91_pro_gui_panels_selftest.cpp
    src/selftests/wave92_smart_cache_ui_selftest.cpp
    src/selftests/wave93_local_ai_bridge_selftest.cpp
    src/selftests/wave94_blender_roundtrip_selftest.cpp
    src/selftests/wave95_cel_animation_selftest.cpp
    src/StreamingAuthHarness.h
    src/StreamingAuthHarness.cpp
    src/selftests/platform_loudness_selftest.cpp
    src/selftests/wave25_parity_selftest.cpp
    src/selftests/ext_generator_selftest.cpp
    src/selftests/competitor_gap_selftest.cpp
    src/selftests/competitor_gap_p1_selftest.cpp
    src/selftests/competitor_gap_p2_selftest.cpp
    src/selftests/radeon_amf_selftest.cpp
    src/selftests/amd_gpu_support_selftest.cpp
    src/selftests/d3d11_interop_blit_selftest.cpp
    src/selftests/seek_perf_interop_selftest.cpp
    src/selftests/async_seek_phase5b_selftest.cpp
    src/selftests/near_frame_seek_phase5c2_selftest.cpp
    src/selftests/qrhi_preview_selftest.cpp
    src/selftests/puppet_arap_selftest.cpp
    src/selftests/puppet_phase3_selftest.cpp
    src/selftests/WbEyedropperSelftest.cpp
    src/selftests/SubtitleCpsSelftest.cpp
    src/selftests/RgbParadeSelftest.cpp
    src/selftests/LumetriScopesAsyncSelftest.cpp
    src/selftests/atempo_resolve_selftest.cpp
    src/selftests/silence_cut_selftest.cpp
    src/selftests/beat_detect_selftest.cpp
    src/selftests/music_remix_selftest.cpp
    src/selftests/whisper_guide_selftest.cpp
    src/selftests/deesser_selftest.cpp
    src/selftests/dialogue_leveler_selftest.cpp
    src/selftests/safe_zone_selftest.cpp
    src/selftests/flip_solid_selftest.cpp
    src/selftests/shape_clip_selftest.cpp
    src/selftests/StillCompareSelftest.cpp
    src/selftests/onion_skin_selftests.cpp
    src/SafeZone.h
    src/SafeZone.cpp
    src/StillCompare.h
    src/StillCompare.cpp
    src/StillStore.h
    src/StillStore.cpp
    src/SequenceListDock.h
    src/SequenceListDock.cpp
    src/StillGalleryDock.h
    src/StillGalleryDock.cpp
    src/OnionSkin.h
    src/OnionSkin.cpp
    src/selftests/subtitle_karaoke_selftest.cpp
    src/selftests/autosave_selftest.cpp
    src/selftests/subtitle_import_selftest.cpp
    # SP (スペクトル編集): iZotope RX 風 STFT/iSTFT 純粋エンジン + スペクトログラム UI。
    src/SpectralEngine.h
    src/SpectralEngine.cpp
    src/VoiceIsolation.h
    src/VoiceIsolation.cpp
    src/VoiceIsolationDialog.h
    src/VoiceIsolationDialog.cpp
    src/NoisePrint.h
    src/NoisePrint.cpp
    src/NoisePrintDialog.h
    src/NoisePrintDialog.cpp
    src/SpectrogramWidget.cpp
    src/SpectralEditDialog.cpp
    src/selftests/spectral_edit_selftest.cpp
    # AC (ACES シーンリファード色管理): 自前行列 ACES 中核変換 + 色管理 Dialog。
    src/AcesColor.h
    src/AcesColor.cpp
    src/ColorManagementDialog.cpp
    src/selftests/aces_color_selftest.cpp
    # DV (Dolby Vision): PQ ST.2084 + 動的メタデータモデル + Dolby Vision XML 生成 + Dialog。
    src/DolbyVisionMetadata.h
    src/DolbyVisionMetadata.cpp
    src/color/DvTimelineBuilder.h
    src/color/DvTimelineBuilder.cpp
    src/DolbyVisionDialog.cpp
    src/selftests/dolby_vision_selftest.cpp
    src/selftests/dv_timeline_selftest.cpp
    # CC (放送 CC): CEA-608/708 + SCC サイドカー純粋エンジン + 編集 Dialog。
    src/BroadcastCaption.h
    src/BroadcastCaption.cpp
    src/BroadcastCaptionDialog.cpp
    src/selftests/broadcast_caption_selftest.cpp
    # AM (AutoMatte): グリーンバック不要の自動マッティング純粋エンジン + 編集 Dialog。
    src/AutoMatte.h
    src/AutoMatte.cpp
    src/AutoMatteDialog.cpp
    src/selftests/auto_matte_selftest.cpp
    # DF (Deflicker): deterministic temporal luminance/RGB/band correction + dialog.
    src/Deflicker.h
    src/Deflicker.cpp
    src/DeflickerDialog.h
    src/DeflickerDialog.cpp
    # OR (ObjectRemoval): temporal median + deterministic spatial inpaint.
    src/ObjectRemoval.h
    src/ObjectRemoval.cpp
    src/ObjectRemovalDialog.h
    src/ObjectRemovalDialog.cpp
    # ED (EDL エクスポート): CMX3600 EDL の純粋書き出しエンジン (放送/Avid/DaVinci 互換)。
    src/EdlExport.h
    src/EdlExport.cpp
    src/OtioExport.h
    src/OtioExport.cpp
    src/EdlImport.h
    src/EdlImport.cpp
    src/FcpxmlImport.h
    src/FcpxmlImport.cpp
    src/ArchiveUtils.h
    src/ArchiveUtils.cpp
    src/XmemlImport.h
    src/XmemlImport.cpp
    src/NativeNleImport.h
    src/NativeNleImport.cpp
    src/UncProbe.cpp
    src/selftests/export_pro_selftest.cpp
    src/selftests/img_sequence_selftest.cpp
    src/selftests/exr_writer_selftest.cpp
    src/selftests/export_alpha_selftest.cpp
    src/selftests/export_cfg_selftest.cpp
    src/selftests/sub_movtext_selftest.cpp
    src/selftests/export_meta_selftest.cpp
    src/selftests/export_presets_selftest.cpp
    src/selftests/edl_export_selftest.cpp
    src/selftests/otio_export_selftest.cpp
    src/selftests/edl_import_selftest.cpp
    src/selftests/fcpxml_import_selftest.cpp
    src/selftests/xmeml_import_selftest.cpp
    src/selftests/playback_speed_ui_selftest.cpp
    # Phase 1 (P1-1〜P1-7) R3 独立受け入れテスト (実装より先にロックする)。
    src/selftests/phase1_effects_parity_selftest.cpp
    src/selftests/phase1_proxy_selftest.cpp
    # Phase 2 (P2-1〜P2-5) R3 独立受け入れテスト。
    src/selftests/phase2_effects_selftest.cpp
    src/selftests/phase2_proxy_selftest.cpp
    src/selftests/phase2_export_selftest.cpp
    src/selftests/phase3_cache_playback_selftest.cpp
    src/selftests/phase3_gpu_chain_selftest.cpp
    src/selftests/phase3_hw_profile_selftest.cpp
    # WS (ワークスペース): 名前付きドックレイアウトの純粋モデル (Premiere/Resolve 相当)。
    src/WorkspaceManager.h
    src/WorkspaceManager.cpp
    src/selftests/workspace_selftest.cpp
    src/selftests/ui_ux_selftest.cpp
    # TB (テキストベース編集): 文字起こし駆動編集の純粋エンジン (Premiere/Descript 相当)。
    src/TextBasedEdit.h
    src/TextBasedEdit.cpp
    src/TextBasedEditDialog.cpp
    src/selftests/text_based_edit_selftest.cpp
    # PPTX (スライド書き出し): OOXML パートツリー + store-ZIP の純粋エンジン。
    src/PptxExport.h
    src/PptxExport.cpp
    src/PptxExportDialog.cpp
    src/selftests/pptx_export_selftest.cpp
    # ASC CDL (.cc/.ccc/.cdl 書き出し): ASC CDL v1.01 SOP/Sat の純粋エンジン。
    src/colorexport/AscCdlExport.h
    src/colorexport/AscCdlExport.cpp
    src/color/ClipColor.h
    src/color/ClipColor.cpp
    src/color/ClipColorTransform.h
    src/color/ClipColorTransform.cpp
    src/color/ClipOdt.h
    src/color/ClipOdt.cpp
    src/color/SwsColorParams.h
    src/color/SwsColorParams.cpp
    src/AscCdlExportDialog.h
    src/AscCdlExportDialog.cpp
    src/selftests/asc_cdl_export_selftest.cpp
    src/selftests/clip_color_selftest.cpp
    src/selftests/ClipCurvesSelftest.cpp
    src/selftests/HslSecondarySelftest.cpp
    src/selftests/ClipLutSelftest.cpp
    src/selftests/ColorMatchApplySelftest.cpp
    src/selftests/reverse_clip_selftest.cpp
    src/selftests/clip_idt_selftest.cpp
    src/selftests/clip_odt_selftest.cpp
    src/selftests/sws_color_selftest.cpp
    # Playback quality/cache (マルチトラック再生強化): CompositeFrameCache + PlaybackQualityPolicy。
    src/playback/AvSyncController.h
    src/playback/AvSyncController.cpp
    src/playback/AudibleClockTracker.h
    src/playback/AudibleClockTracker.cpp
    src/playback/PlaybackDeadlineScheduler.h
    src/playback/PlaybackDeadlineScheduler.cpp
    src/playback/V1DecodePrefetcher.h
    src/playback/V1DecodePrefetcher.cpp
    src/playback/AudioPrerollPolicy.h
    src/playback/PlaybackPerfPolicy.h
    src/playback/PlaybackSwsBuffer.h
    src/playback/PlaybackStatsTracker.h
    src/playback/PlaybackStatsTracker.cpp
    src/playback/CompositeFrameCache.h
    src/playback/CompositeFrameCache.cpp
    src/playback/PlaybackQualityPolicy.h
    src/playback/PlaybackQualityPolicy.cpp
    src/playback/SnsFit.h
    src/playback/SnsFit.cpp
    src/playback/SsotDecodeCache.h
    src/playback/SsotDecodeCache.cpp
    src/selftests/composite_frame_cache_selftests.cpp
    src/selftests/playback_quality_policy_selftests.cpp
    src/selftests/sns_fit_selftest.cpp
    src/selftests/clip_enable_selftest.cpp
    src/selftests/clip_eq_selftest.cpp
    src/selftests/clip_uid_selftest.cpp
    src/selftests/connected_clip_selftest.cpp
    src/selftests/clip_parent_parity_selftest.cpp
    src/selftests/parent_gate_selftest.cpp
    src/selftests/video_player_parent_selftest.cpp
    src/playback/AutoProxyPolicy.h
    src/playback/AutoProxyPolicy.cpp
    src/selftests/auto_proxy_policy_selftests.cpp
    # EA (露出/フォーカス確認エイド): False Color / Zebra / Focus Peaking のプレビュー専用純粋エンジン。
    src/ExposureAids.h
    src/ExposureAids.cpp
    src/selftests/exposure_aids_selftests.cpp
    # GPU compositor math (Stage 1 dormant pure engine + headless selftest)。
    src/selftests/gpu_composite_flag_selftest.cpp
    src/playback/GpuCompositeMath.h
    src/playback/GpuCompositeMath.cpp
    src/selftests/gpu_composite_math_selftests.cpp
    # HDR 16-bit compositor math (dormant pure reference engine + headless selftest)。
    src/playback/HdrCompositeMath.h
    src/playback/HdrCompositeMath.cpp
    src/selftests/hdr_composite_math_selftests.cpp
    src/playback/hdrexport16_flag.h
    src/playback/motionblur_flag.h
    src/playback/hdroverlay_flag.h
    src/playback/clipidt_flag.h
    src/playback/idtgpu_flag.h
    src/playback/dvxml_flag.h
    src/playback/TlrCompose16.h
    src/playback/TlrCompose16.cpp
    # Stage10: ingest-time ColorMeta auto-populate (flag) + pixfmt bit-depth helper
    src/playback/hdringest_flag.h
    src/playback/PixFmtDepth.h
    src/playback/PixFmtDepth.cpp
    src/playback/HdrIngestProbe.cpp
    src/selftests/hdr_export16_selftest.cpp
    src/selftests/hdr_ingest_colormeta_selftest.cpp
    src/selftests/hdr_overlay_policy_selftest.cpp
    src/selftests/preview16_policy_selftest.cpp
    # Stage7: 16-bit RGBA64 track-matte compositor + parity selftest
    src/playback/hdrmatte16_flag.h
    src/playback/swsmatrix_flag.h
    src/playback/TrackMatteCompose16.h
    src/playback/TrackMatteCompose16.cpp
    src/selftests/matte16_parity_selftests.cpp
    # GPU layer compositor (Stage 2 offscreen-FBO compositor + GPU/CPU parity selftest)。
    src/playback/GpuLayerCompositor.h
    src/playback/GpuLayerCompositor.cpp
    src/selftests/gpu_composite_parity_selftests.cpp
    # Stage8: GPU 16-bit track-matte (composite16Matte) + parity
    src/selftests/gpu_composite_parity16_matte_selftest.cpp
    # Stage9: GPU IDT matte parity shares the GPU IDT parity translation unit
    src/selftests/gpu_idt_parity_selftest.cpp
    # GPU RGBA16 (16-bit HDR) compositor parity selftest (Stage4C HDR-2: composite16 vs HdrCompositeMath oracle)。
    src/selftests/hdr_composite_parity_selftests.cpp
    # Live track-matte index resolver (STAGE4B data plumbing + headless selftest)。
    src/playback/LiveMatteResolve.h
    src/playback/LiveMatteResolve.cpp
    src/selftests/live_matte_resolve_selftests.cpp
    src/selftests/matte_ssot_selftest.cpp
    src/selftests/matte_export_selftest.cpp
    src/selftests/render_notify_selftest.cpp
    src/SourceMonitorDock.cpp
    src/MarkerPanelDock.cpp
    src/CommandPaletteDialog.h
    src/CommandPaletteDialog.cpp
    src/CredentialStore.cpp
    src/EffectControlsPanel.h
    src/EffectControlsPanel.cpp
    src/GraphEditorPanel.h
    src/GraphEditorPanel.cpp
    src/selftests/GraphEditorSelftest.cpp
    src/selftests/RippleDeleteSelftest.cpp
    src/selftests/track_manage_selftest.cpp
    src/selftests/track_ops_selftest.cpp
    src/selftests/align_distribute_selftest.cpp
    src/selftests/clip_group_selftest.cpp
    src/selftests/linked_trim_selftest.cpp
    src/selftests/timeline_ergo_selftest.cpp
    src/selftests/timeline_skim_selftest.cpp
    src/selftests/FreezeFrameSelftest.cpp
    src/MotionSectionWidget.h
    src/MotionSectionWidget.cpp
    src/MotionPreset.h
    src/MotionPreset.cpp
    src/EffectRowWidget.h
    src/EffectRowWidget.cpp
    src/EffectKeyframeNavBar.h
    src/EffectKeyframeNavBar.cpp
    src/EffectKeyframeToggle.h
    src/EffectKeyframeToggle.cpp
    src/EffectControlsToolbar.h
    src/EffectControlsToolbar.cpp
    src/EffectClipboard.h
    src/EffectClipboard.cpp
    src/PasteAttributesDialog.h
    src/PasteAttributesDialog.cpp
    src/CurveEditor.cpp
    src/HueVsSatEditor.cpp
    src/HueVsSatEditor.h
    src/Keyframe.cpp
    src/EffectPlugin.cpp
    src/PluginManifest.cpp
    src/HDRTransfer.cpp
    src/AIUpscale.cpp
    src/FrameInterpolator.cpp
    src/ProjectFile.cpp
    src/JsonNumberClamp.h
    src/JsonNumberClamp.cpp
    src/MediaPaths.h
    src/MediaPaths.cpp
    src/MediaRelinkDialog.h
    src/MediaRelinkDialog.cpp
    src/ProjectCollector.cpp
    src/ProjectCollector.h
    src/ProjectCollectorDialog.h
    src/ProjectCollectorDialog.cpp
    src/SceneCutScanner.h
    src/SceneCutScanner.cpp
    src/SceneCutDialog.h
    src/SceneCutDialog.cpp
    src/AudioClipEditor.h
    src/AudioClipEditor.cpp
    src/AudioDucking.h
    src/AudioDucking.cpp
    src/AudioDuckingDialog.h
    src/AudioDuckingDialog.cpp
    src/GLPreview.cpp
    src/D3D11Bridge.cpp
    src/playback/D3D11Nv12Blitter.h
    src/playback/D3D11Nv12Blitter.cpp
    src/ShaderEffect.cpp
    src/WaveformGenerator.cpp
    src/AutoEdit.cpp
    src/ThemeManager.cpp
    src/MultiCam.cpp
    src/MultiCamDialog.cpp
    src/MultiCamDialog.h
    src/TextManager.cpp
    src/TitlePresetDialog.cpp
    src/GradientStopBar.cpp
    src/EffectPreset.cpp
    src/EffectLibraryModel.h
    src/EffectLibraryModel.cpp
    src/EffectLibraryPanel.h
    src/EffectLibraryPanel.cpp
    src/VfxFootageLibrary.h
    src/VfxFootageLibrary.cpp
    src/SubtitleGenerator.cpp
    src/SubtitleKaraoke.h
    src/SubtitleKaraoke.cpp
    src/SubtitleTrackRenderer.h
    src/SubtitleTrackRenderer.cpp
    src/MagneticTimeline.h
    src/MagneticTimeline.cpp
    src/CaptionTrack.h
    src/CaptionTrack.cpp
    src/CaptionCps.h
    src/CaptionStyle.h
    src/CaptionStyle.cpp
    src/CaptionOverlayBuilder.h
    src/CaptionOverlayBuilder.cpp
    src/SubtitleIO.h
    src/SubtitleIO.cpp
    src/CaptionEditorDialog.h
    src/CaptionEditorDialog.cpp
    src/TranscriptHighlighter.h
    src/TranscriptHighlighter.cpp
    src/TranscriptHighlightDialog.h
    src/TranscriptHighlightDialog.cpp
    src/SpeechRecognizer.h
    src/SpeechRecognizer.cpp
    src/WhisperTranscriber.h
    src/WhisperTranscriber.cpp
    src/selftests/WhisperWordTimingSelftest.cpp
    src/selftests/CaptionOverlayBuilderSelftest.cpp
    src/selftests/caption_edit_selftest.cpp
    src/WhisperTranscribeDialog.h
    src/WhisperTranscribeDialog.cpp
    src/selftests/whisper_transcribe_selftest.cpp
    src/selftests/transcript_highlighter_selftest.cpp
    src/selftests/transcript_highlighter_offline_selftest.cpp
    src/selftests/media_relink_selftest.cpp
    src/selftests/unsaved_prompt_selftest.cpp
    src/selftests/project_persist_selftest.cpp
    src/selftests/reduce_project_selftest.cpp
    src/selftests/mcp_selftest.cpp
    src/MotionTracker.cpp
    src/MotionTrackerDialog.h
    src/MotionTrackerDialog.cpp
    src/MotionStabilizer.cpp
    src/StabilizerWarp.cpp
    src/TrackerLink.cpp
    src/TrackerPreset.h
    src/TrackerPreset.cpp
    src/PlanarTrackerPreset.h
    src/PlanarTrackerPreset.cpp
    src/PlanarTrackerPresetRegistry.h
    src/PlanarTrackerPresetRegistry.cpp
    src/TrackerPresetRegistry.h
    src/TrackerPresetRegistry.cpp
    src/NoiseReduction.cpp
    src/ResourceGuide.cpp
    src/AutoSave.cpp
    src/ProxyManager.cpp
    src/ProxyTranscoder.h
    src/ProxyTranscoder.cpp
    src/ProxyProgressDialog.cpp
    src/ProxyManagementDialog.cpp
    src/DecoderSlotManager.cpp
    src/AudioTrackFx.h
    src/AudioTrackFx.cpp
    src/AudioMixer.cpp
    src/AudioExportMix.cpp
    src/PlanarTracker.cpp
    src/FeatureTracker.cpp
    src/FeatureTracker.h
    src/BundleAdjustment.cpp
    src/BundleAdjustment.h
    src/PlanarTracker.h
    src/PlanarTrackerDialog.cpp
    src/PlanarTrackerDialog.h
    src/ColorMatchAnalyzer.cpp
    src/ColorMatchAnalyzer.h
    src/ColorMatchLutGenerator.cpp
    src/ColorMatchLutGenerator.h
    src/SurfaceTool.cpp
    src/SurfaceTool.h
    src/PuppetPinTool.cpp
    src/PuppetPinTool.h
    src/MeshEditTool.cpp
    src/MeshEditTool.h
    src/EqualizerPanel.cpp
    src/EqualizerPanel.h
    src/DeEsserPanel.cpp
    src/DeEsserPanel.h
    src/MultibandCompressorPanel.cpp
    src/MultibandCompressorPanel.h
    src/CompressorPanel.cpp
    src/CompressorPanel.h
    src/ReverbPanel.cpp
    src/ReverbPanel.h
    src/LoudnessPanel.cpp
    src/LoudnessPanel.h
    src/LoudnessAnalyzer.h
    src/LoudnessAnalyzer.cpp
    src/LoudnessPresets.h
    src/LoudnessPresets.cpp
    src/ExternalGenerator.h
    src/ExternalGenerator.cpp
    src/ExternalGeneratorEdge.h
    src/ExternalGeneratorEdge.cpp
    src/DuplicateFrameDetector.h
    src/DuplicateFrameDetector.cpp
    src/OtioImport.h
    src/OtioImport.cpp
    src/ClipRoles.h
    src/ClipRoles.cpp
    src/PowerBinStore.h
    src/PowerBinStore.cpp
    src/TimelineIndexDock.h
    src/TimelineIndexDock.cpp
    src/GradeVersions.h
    src/GradeVersions.cpp
    src/CreatorTools.h
    src/CreatorTools.cpp
    src/SubclipStore.h
    src/SubclipStore.cpp
    src/TimelineMinimap.h
    src/TimelineMinimap.cpp
    src/CreativeEffects.h
    src/CreativeEffects.cpp
    src/AeProTools.h
    src/AeProTools.cpp
    src/LottiePlayer.h
    src/LottiePlayer.cpp
    src/PitchShifter.h
    src/PitchShifter.cpp
    src/MogrtTemplate.h
    src/MogrtTemplate.cpp
    src/AafExchange.h
    src/AafExchange.cpp
    src/GpuVendorSupport.h
    src/GpuVendorSupport.cpp
    src/QrhiPreviewWidget.h
    src/QrhiPreviewWidget.cpp
    src/PuppetEngine.h
    src/PuppetEngine.cpp
    src/NoiseReductionPanel.cpp
    src/NoiseReductionPanel.h
    src/AudioMeterWidget.cpp
    src/AudioMeterWidget.h
    src/AudioMixerDock.cpp
    src/AudioMixerDock.h
    src/selftests/mixer_dock_selftest.cpp
    src/selftests/aux_send_selftest.cpp
    src/SpectrumAnalyzerDock.cpp
    src/SpectrumAnalyzerDock.h
    src/selftests/spectrum_selftest.cpp
    src/HistoryDockWidget.cpp
    src/HistoryDockWidget.h
    src/LutImporter.cpp
    src/TimelineMarker.cpp
    src/AdjustmentLayer.cpp
    src/AdjustmentLayer.h
    src/VideoStabilizer.cpp
    src/SpeedRamp.cpp
    src/SpeedRampData.cpp
    src/SpeedRampData.h
    src/RenderInPlace.h
    src/RenderInPlace.cpp
    src/selftests/render_in_place_selftest.cpp
    src/RenderQueue.cpp
    src/RenderQueueDialog.cpp
    src/RenderQueueDialog.h
    src/AudioEQ.cpp
    src/AspectReframer.h
    src/AspectReframer.cpp
    src/ScreenRecorder.cpp
    src/VoiceOverRecorder.h
    src/VoiceOverRecorder.cpp
    src/VoiceOverDialog.h
    src/VoiceOverDialog.cpp
    src/AIHighlight.cpp
    src/AutoClipGenerator.h
    src/AutoClipGenerator.cpp
    src/AutoClipDialog.h
    src/AutoClipDialog.cpp
    src/AIMask.h
    src/AIMask.cpp
    src/AIMaskDialog.h
    src/AIMaskDialog.cpp
    src/SceneDetector.cpp
    src/LayerCompositor.cpp
    src/Light3D.h
    src/Light3D.cpp
    src/TransformAnimator.cpp
    src/MaskSystem.cpp
    src/ParticleSystem.cpp
    src/ParticleEffectDialog.h
    src/ParticleEffectDialog.cpp
    src/VfxGenerators.h
    src/VfxGenerators.cpp
    src/VfxGeneratorDialog.h
    src/VfxGeneratorDialog.cpp
    src/TextAnimator.cpp
    src/VfxControlsPanel.h
    src/VfxControlsPanel.cpp
    src/VariableFontAxis.h
    src/VariableFontAxis.cpp
    src/MographText.h
    src/MographText.cpp
    src/TextMaskReveal.h
    src/TextMaskReveal.cpp
    src/PathText.h
    src/PathText.cpp
    src/Text3DLayer.h
    src/Text3DLayer.cpp
    src/ExtrudedMesh.h
    src/ExtrudedMesh.cpp
    src/SoftRaster3D.h
    src/SoftRaster3D.cpp
    src/ClipExpressionBindings.h
    src/ClipExpressionBindings.cpp
    src/WiggleTransform.h
    src/WiggleTransform.cpp
    src/Text3DExtrusionDialog.h
    src/Text3DExtrusionDialog.cpp
    src/ExpressionBindingDialog.h
    src/ExpressionBindingDialog.cpp
    src/CameraMotionDialog.h
    src/CameraMotionDialog.cpp
    src/Light3DDialog.h
    src/Light3DDialog.cpp
    src/TextPathWarp.h
    src/TextPathWarp.cpp
    src/BrushAnimation.h
    src/BrushAnimation.cpp
    src/BrushAnimationDialog.h
    src/BrushAnimationDialog.cpp
    src/SmartReframe.h
    src/SmartReframe.cpp
    src/SmartReframeDialog.h
    src/SmartReframeDialog.cpp
    src/ShapeLayer.cpp
    src/ShapeModifierDialog.h
    src/ShapeModifierDialog.cpp
    src/Camera3D.cpp
    src/CameraSolver.h
    src/CameraSolver.cpp
    src/TwoViewGeometry.h
    src/TwoViewGeometry.cpp
    src/AudioKeyframes.h
    src/AudioKeyframes.cpp
    src/selftests/audio_keyframes_selftest.cpp
    src/Expression.cpp
    src/Rotoscope.cpp
    src/RotoAutoTrace.h
    src/RotoAutoTrace.cpp
    src/RotoTracking.h
    src/RotoTracking.cpp
    src/OpticalFlow.h
    src/OpticalFlow.cpp
    src/TimeRemap.h
    src/TimeRemap.cpp
    src/RotoBrushTool.h
    src/RotoBrushTool.cpp
    src/RotoToolsDialog.h
    src/RotoToolsDialog.cpp
    src/TimeRemapDialog.h
    src/TimeRemapDialog.cpp
    src/FavoritesEditDialog.h
    src/FavoritesEditDialog.cpp
    src/WarpDistortion.cpp
    src/NodeGraph.h
    src/NodeGraph.cpp
    src/NodeEvaluator.h
    src/NodeEvaluator.cpp
    src/NodeLibrary.h
    src/NodeLibrary.cpp
    src/NodePropertiesPanel.h
    src/NodePropertiesPanel.cpp
    src/NodeCanvasWidget.h
    src/NodeCanvasWidget.cpp
    src/LayerNodeBridge.h
    src/LayerNodeBridge.cpp
    src/RecentFiles.cpp
    src/ShortcutCustomizeDialog.cpp
    src/ShortcutCustomizeDialog.h

    src/ShortcutManager.cpp
    src/ShortcutManager.h
    src/SocialPreset.h
    src/SocialPreset.cpp
    src/SocialExportDialog.h
    src/SocialExportDialog.cpp
    src/VSTHost.cpp
    src/NetworkRender.cpp
    src/RemotionExport.cpp
    src/PythonScript.cpp
    src/LumetriScopes.cpp
    src/SplashScreen.h
    src/WelcomeWidget.h
    src/FeatureGuideDialog.h
    src/FeatureGuideDialog.cpp
    src/HDRSettingsDialog.h
    src/HDRSettingsDialog.cpp
    src/HDRTransfer.h
    src/AIUpscale.h
    src/FrameInterpolator.h
    src/PluginManifest.h
    src/AIProcessingDialog.h
    src/AIProcessingDialog.cpp
    src/PluginBrowserDialog.h
    src/PluginBrowserDialog.cpp
    src/BlenderBpyBridge.h
    src/BlenderBpyBridge.cpp
    src/BlenderExrReader.h
    src/BlenderExrReader.cpp

    # Sprint 16 — Mobile export pack (US-MOB-1 / US-MOB-2)
    src/MobileDeviceProfile.h
    src/MobileDeviceProfile.cpp
    src/MobileCodecConstraints.h
    src/MobileCodecConstraints.cpp
    src/MobilePreset.h
    src/MobilePreset.cpp
    src/MobileRotate.h
    src/MobileRotate.cpp
    src/MobileExportDialog.h
    src/MobileExportDialog.cpp

    # Sprint 16 — OBS recording importer (US-OBS-1)
    src/ObsScanner.h
    src/ObsScanner.cpp
    src/ObsProfile.h
    src/ObsProfile.cpp
    src/ObsLayout.h
    src/ObsLayout.cpp

    # Sprint 16 — Affinity Photo / Designer / Publisher importers (US-AFF-1)
    src/AffinityPsdImporter.h
    src/AffinityPsdImporter.cpp
    src/AffinityVectorImporter.h
    src/AffinityVectorImporter.cpp

    # Sprint 16 — Blender mesh importer (US-BLE-1)
    src/BlenderMeshImporter.h
    src/BlenderMeshImporter.cpp

    # Sprint 16 — Unified import hub (US-INT-1)
    src/ImportHubDialog.h
    src/ImportHubDialog.cpp
    src/ImportIngest.h
    src/ImportIngest.cpp

    # Sprint 18 — Collaboration (US-COL-1 / US-COL-2 / US-COL-4)
    src/CollaborationModel.h
    src/CollaborationModel.cpp
    src/CommentsDockWidget.h
    src/CommentsDockWidget.cpp
    src/CollabHistoryLog.h
    src/CollabHistoryLog.cpp
    src/CollabHistoryDialog.h
    src/CollabHistoryDialog.cpp

    # Sprint 18 — Collaboration project share (US-COL-3)
    src/CollabProjectShare.h
    src/CollabProjectShare.cpp

    # Sprint 17 — YouTube upload pipeline (US-YT-1 .. US-YT-4)
    src/YoutubeOAuth.h
    src/YoutubeOAuth.cpp
    src/YoutubeUploadClient.h
    src/YoutubeUploadClient.cpp
    src/YoutubeUploadManager.h
    src/YoutubeUploadManager.cpp
    src/YoutubeUploadDialog.h
    src/YoutubeUploadDialog.cpp

    # Sprint 19 — Auto color matching dialog (US-CMA-3)
    src/ColorMatchDialog.h
    src/ColorMatchDialog.cpp

    # Sprint 20 — Platform delivery / editorial interchange / smart edit / cloud render
    src/VimeoOAuth.h
    src/VimeoOAuth.cpp
    src/VimeoUploadClient.h
    src/VimeoUploadClient.cpp
    src/VimeoUploadManager.h
    src/VimeoUploadManager.cpp
    src/VimeoUploadDialog.h
    src/VimeoUploadDialog.cpp
    src/TwitchStreamConfig.h
    src/TwitchStreamConfig.cpp
    src/TwitchStreamDialog.h
    src/TwitchStreamDialog.cpp
    src/FrameIoImporter.h
    src/FrameIoImporter.cpp
    src/DavinciResolveXmlExporter.h
    src/DavinciResolveXmlExporter.cpp
    src/FcpxmlExporter.h
    src/FcpxmlExporter.cpp
    src/SmartEditAssistant.h
    src/SmartEditAssistant.cpp
    src/SmartEditDialog.h
    src/SmartEditDialog.cpp
    src/CloudRenderClient.h
    src/CloudRenderClient.cpp
    src/CloudRenderDialog.h
    src/CloudRenderDialog.cpp

    # Sprint 21 — X(Twitter)/Instagram delivery, project templates, loudness, HDR, multicam, batch export
    src/XVideoUpload.h
    src/XVideoUpload.cpp
    src/XVideoDialog.h
    src/XVideoDialog.cpp
    src/InstagramPublish.h
    src/InstagramPublish.cpp
    src/InstagramPublishDialog.h
    src/InstagramPublishDialog.cpp
    src/ProjectTemplate.h
    src/ProjectTemplate.cpp
    src/ProjectTemplateDialog.h
    src/ProjectTemplateDialog.cpp
    src/LoudnessMaster.h
    src/LoudnessMaster.cpp
    src/LoudnessMasterDialog.h
    src/LoudnessMasterDialog.cpp
    src/HdrGrading.h
    src/HdrGrading.cpp
    src/HdrGradingDialog.h
    src/HdrGradingDialog.cpp
    src/MultiCamSync.h
    src/MultiCamSync.cpp
    src/BatchExportQueue.h
    src/BatchExportQueue.cpp
    src/BatchExportDialog.h
    src/BatchExportDialog.cpp

    # Sprint 22 — chroma-key refine, audio restoration, animated export, easing editor, subtitle translate, lower-thirds, watermark
    src/ChromaKeyRefine.h
    src/ChromaKeyRefine.cpp
    src/ChromaKeyRefineDialog.h
    src/ChromaKeyRefineDialog.cpp
    src/AudioRestoration.h
    src/AudioRestoration.cpp
    src/AudioRestorationDialog.h
    src/AudioRestorationDialog.cpp
    src/AnimatedExport.h
    src/AnimatedExport.cpp
    src/AnimatedExportDialog.h
    src/AnimatedExportDialog.cpp
    src/EasingCurveModel.h
    src/EasingCurveModel.cpp
    src/EasingCurveEditorDialog.h
    src/EasingCurveEditorDialog.cpp
    src/SubtitleTranslator.h
    src/SubtitleTranslator.cpp
    src/SubtitleTranslatorDialog.h
    src/SubtitleTranslatorDialog.cpp
    src/LowerThirdTemplates.h
    src/LowerThirdTemplates.cpp
    src/LowerThirdDialog.h
    src/LowerThirdDialog.cpp
    src/WatermarkOverlay.h
    src/WatermarkOverlay.cpp
    src/WatermarkDialog.h
    src/WatermarkDialog.cpp

    resources/resources.qrc
    ${APP_RESOURCES}
)

target_include_directories(${PROJECT_NAME} PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${FFMPEG_INCLUDE_DIR}
)

if(MSVC)
    target_compile_options(${PROJECT_NAME} PRIVATE
        # MainWindow.cpp already sits near the COFF section limit; /Zi pushes it
        # over (error C1128), so /bigobj is required for every configuration.
        /bigobj
        $<$<CONFIG:Release>:/Zi>
        $<$<CONFIG:Release>:/FS>
    )
    target_link_options(${PROJECT_NAME} PRIVATE
        # Reserve (not commit) an 8 MiB main-thread stack instead of MSVC's 1 MiB
        # default: the very large tool-registration functions (e.g. MCP write
        # tools) and deep selftest frames overflowed it (C00000FD). Linux/macOS
        # main threads already get ~8 MiB.
        /STACK:8388608
        $<$<CONFIG:Release>:/DEBUG>
        $<$<CONFIG:Release>:/OPT:REF>
        $<$<CONFIG:Release>:/OPT:ICF>
    )
endif()

target_link_libraries(${PROJECT_NAME} PRIVATE
    Qt6::Widgets
    Qt6::Gui
    Qt6::Multimedia
    Qt6::MultimediaWidgets
    Qt6::OpenGL
    Qt6::OpenGLWidgets
    Qt6::Network
    Qt6::Concurrent
    Qt6::Test
    ${AVFORMAT_LIBRARY}
    ${AVCODEC_LIBRARY}
    ${AVUTIL_LIBRARY}
    ${SWSCALE_LIBRARY}
    ${SWRESAMPLE_LIBRARY}
    ${AVFILTER_LIBRARY}
)

# Sprint 16 / US-AFF-1 / US-BLE-1: optional Qt6::Svg / Qt6::Pdf / assimp links.
# All three are guarded so the build works whether or not they are installed.
if(TARGET Qt6::Svg)
    target_link_libraries(${PROJECT_NAME} PRIVATE Qt6::Svg)
    target_compile_definitions(${PROJECT_NAME} PRIVATE VEDITOR_HAVE_QT_SVG=1)
endif()
if(TARGET Qt6::Pdf)
    target_link_libraries(${PROJECT_NAME} PRIVATE Qt6::Pdf)
    target_compile_definitions(${PROJECT_NAME} PRIVATE VEDITOR_HAVE_QT_PDF=1)
endif()
if(TARGET Qt6::GuiPrivate)
    target_link_libraries(${PROJECT_NAME} PRIVATE Qt6::GuiPrivate)
    target_compile_definitions(${PROJECT_NAME} PRIVATE VEDITOR_HAVE_QRHI=1)
endif()
if(TARGET assimp::assimp)
    target_link_libraries(${PROJECT_NAME} PRIVATE assimp::assimp)
    target_compile_definitions(${PROJECT_NAME} PRIVATE VEDITOR_HAVE_ASSIMP=1)
endif()

if(WIN32)
    # opengl32 — needed for wglGetCurrentDC and the WGL_NV_DX_interop2 entry
    # points (Phase 1e). Qt6::OpenGL is the Qt wrapper, not the system GL.
    target_link_libraries(${PROJECT_NAME} PRIVATE dbghelp psapi opengl32 advapi32 winmm d3d11 d3dcompiler dxgi)
endif()

target_compile_definitions(${PROJECT_NAME} PRIVATE
    APP_VERSION="${PROJECT_VERSION}"
    VEDITOR_EDITION="${VEDITOR_EDITION}"
    VEDITOR_LIBAVCORE_WITH_QIMAGE=1
    $<$<BOOL:${VEDITOR_PLANAR_TRACKER_SELFTEST}>:VEDITOR_PLANAR_TRACKER_SELFTEST=1>
    $<$<BOOL:${VEDITOR_EFFECT_PARAM_SCHEMA_SELFTEST}>:VEDITOR_EFFECT_PARAM_SCHEMA_SELFTEST=1>
    $<$<BOOL:${VEDITOR_BRUSH_SELFTEST}>:VEDITOR_BRUSH_SELFTEST=1>
    $<$<BOOL:${VEDITOR_SNSPACK_SELFTEST}>:VEDITOR_SNSPACK_SELFTEST=1>
    $<$<BOOL:${VEDITOR_NODEGRAPH_SELFTEST}>:VEDITOR_NODEGRAPH_SELFTEST=1>
    $<$<STREQUAL:${VEDITOR_EDITION},modern>:VEDITOR_AV1=1>
)
