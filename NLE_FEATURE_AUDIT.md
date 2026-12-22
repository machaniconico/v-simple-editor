# NLE Feature Audit — v-simple-editor

_Audit date: 2026-06-02 (updated 2026-12-22) · 110 features classified · status independently spot-verified against source._

> **2026-12-22 改訂サマリー（GPU FX Phase 12、HDR16 ライブ合成、MCP Phase 3、ステータスバー）**:
> 初回監査（2026-06-02）以降に以下のギャップが解消・昇格済みです:
> - **REAL / WIRED 昇格**: `audiorestore`（`libavcore::MediaDecoder` 実ファイル I/O + STFT オーバーラップ加算スペクトル減算 + 原子的 WAV 保存）、`loudness`（コンテナデコード対応）、`animexport`（RIFF `VP8X`/`ANIM`/`ANMF` アニメーション WebP + 内蔵 VP8L フォールバック）、`multicam`（`MultiCamDialog` 音声クロス相関同期結線）、`colormatch`（選択クリップへの LUT 自動適用）、`import` / `blender`（画像・メッシュ・EXR 先頭フレームのタイムライン取込結線）。
> - **ステータスバー**: ACES のボタンから `ColorManagementDialog` を開き、有効時はアクセント表示。GPU / HDR16 バッジは有効設定を表示し、既存の「再生」「ツール」メニューと同じ 3 つのトグルを提供。環境変数による上書きもバッジに反映。
> - **GPU FX 59/59（単フレーム対象の 100%）と GPU トランジション 17 種**: `GpuShaderPipeline` の D3D11 経路に Phase 11 のジオメトリ・ワープ・カラー 10 種、Phase 12 のノイズ・プロシージャル 5 種を追加。対応するトランジションではフェザー・ボーダーを調整できる。対象外の入力や GPU で実行できない場合は CPU にフォールバック。`gpu-chain-parity` の 41 ゲートで Grade + FX チェーン、トランジション、RGBA64 精度と Phase 11/12 のパリティ・4K タイミングを検証。
> - **HDR16 ライブ合成**: 「再生」メニューと GPU / HDR16 バッジから切り替え。GPU 合成と HDR16 ライブ合成を有効にすると、対応 HDR ソースを V1 / V2 とも RGBA64 で供給。複数の対象 HDR レイヤーを 16-bit で合成し、プレビュー表示時に 8-bit へ変換。SDR 混在時は通常合成へ戻る。切替時はデコードプールとフレームキャッシュを更新し、停止中のプレビューも再合成する。
> - **MCP Phase 3 / AI チャット**: ローカル MCP は 110 ツール。Phase 3 でトランジション一覧・適用、書き出しプリセット一覧、音声ダッキング設定、カラーパイプライン状態を追加。`AiChatDock` の編集可能な日本語レシピは 6 種（無音カット、シネマティック調色、ダイジェスト作成、SNS 縦動画化、BGM 自動ダッキング、トランジション一括適用）。
> - **外部エンジン・音声設定の案内**: 速度ランプの atempo チェックボックス、Whisper CLI の検出・実行ファイル指定・未検出時のサンプル出力案内、字幕翻訳のテスト用 Stub 案内と DeepL / Google Translate の API キー入力を提供。配信系ダイアログにもクレデンシャル案内を追加し、Vimeo の Authenticate を接続。
> - **16-bit HDR ネイティブパイプライン & 4K HW エクスポート高速化**: `SsotDecodeCache` の 10bit+ ソース向けネイティブ 16-bit RGBA64 デコードプール（`hdr-export16` 11/11 PASS）および `R16G16B16A16_UNORM` 16-bit GPU Grade+FX パイプライン（4K 33.5 ms）を実装。さらに `RenderQueue` のインプレース黒合成 RGBA 直渡し、並列帯域 `sws_scale`（バイト一致 RGBA→NV12/YUV420P）、Media Foundation ハードウェア MFT（`hw_encoding=1`, `NVIDIA H.264 Encoder MFT` / 10-bit `hevc_mf` `P010LE`）により 4K 60f E2E エクスポートを **19.2 s (3.12 fps) → 2.02 s (29.66 fps / 9.49x・実時間 1.01x)** へ高速化（`--bench=export4k`）。
> - **未解消（外部依存・ライセンス制約）**: クラウド/SNS 配信の外部クレデンシャル必須項目、Dolby Vision RPU（ライセンス対象外）。

The catalog counts feature rows, including the 11 core subsystems in §3.1b and 16 test-harness entries. Menu actions, MCP tools, individual FX and transition types are counted separately from the feature catalog.

## 1. Summary

Of the 110 catalogued entries, 76 are wired for normal use. The editor exposes opt-in ACES color management, D3D11 GPU FX and transitions, GPU compositing with live track mattes, and 16-bit HDR compositing. The status bar provides access to color management and preview settings. The remaining limits include external credentials for cloud services, external Whisper and translation engines, and partial workflows such as Dolby Vision XML sidecars.

## 2. Tally

| Status | Count | % | Meaning |
|---|---:|---:|---|
| **WIRED** | 76 | 69.1% | Reachable and usable through the normal workflow |
| **MVP** | 7 | 6.4% | Partial implementation or sample output without an external engine |
| **BLOCKED** | 6 | 5.5% | Requires external credentials or a service endpoint |
| **GATED** | 5 | 4.5% | Real, exposed in the UI, and off by default |
| **DORMANT** | 16 | 14.5% | Test harness or reference oracle |
| **TOTAL** | 110 | 100% | |

## 3. By Status

### 3.1 WIRED (65) — usable today

| Feature | Cluster | UI entry (file:line) | Flag / default | Note |
|---|---|---|---|---|
| trackmatte-parity | playback-compositing | MainWindow.cpp:2954 (Composition>トラックマット…) | none / on (export) | CPU SSOT track-matte used by export + CPU preview; real timeline apply. |
| composite-frame-cache | playback-compositing | none (internal) | VEDITOR_ADAPTIVE_PREVIEW_DISABLE / on | LRU composite cache hit in all 3 live tick compose paths. |
| playback-quality-policy | playback-compositing | none (internal) | VEDITOR_ADAPTIVE_PREVIEW_DISABLE / on | Per-tick adaptive canvas divisor under FPS pressure. |
| auto-proxy-policy | playback-compositing | MainWindow.cpp:2475 (Tools>マルチトラック自動プロキシ) | QSettings autoMultitrackProxy / on | Auto-switches heavy multitrack clips to proxy in preview. |
| proxy | playback-compositing / encode-decode-proxy | MainWindow.cpp:2449/2454/2460/2465 (Tools) | env / divisor 2 default | Full proxy gen/manage UI + half-res playback default; in-process. |
| hdr-routing | color-hdr | RenderQueue.cpp:689 via File>HDR出力設定 MainWindow.cpp:1461 | none / on when HDR picked | 3-way 10-bit HEVC routing at export encode time. |
| hdr | color-hdr | MainWindow.cpp:1461 (File>HDR出力設定), 2701 (Tools>HDRグレーディング) | hdrSettings.mode / sdr | Real HDR10/HLG master-display/maxCLL/maxFALL side-data on export. |
| chroma | color-hdr | MainWindow.cpp:2754 (Tools>クロマキー精緻化) | HAVE_CHROMA_KEY_REFINE_DIALOG / present | Reachable chroma-key refinement dialog. |
| asc-cdl-export | color-hdr | MainWindow.cpp:2644 (Tools>ASC CDL 書き出し) | none / on-demand | Lift/Gamma/Gain+sat → .cc/.ccc/.cdl export. |
| exposure-aids | color-hdr | MainWindow.cpp:1689 (View>モニタリング) | none / None default | FalseColor/Zebra/FocusPeaking on display-only copy. |
| tracker-preset | tracking-vfx | MainWindow.cpp:8893 (Edit>モーショントラッカー) | none / on | Preset applied to real motion tracker. |
| planar-preset | tracking-vfx | MainWindow.cpp:2537 (Tools>プラナートラッカー) | none / on | 5 built-in planar presets via dialog. |
| planar | tracking-vfx | MainWindow.cpp:2537 (Tools>プラナートラッカー) | none / on | PlanarTracker engine reachable. |
| planar-tracker | tracking-vfx | MainWindow.cpp:2537 (alias of planar) | none / on | Alias → same dialog/engine. |
| videostab-deshake | tracking-vfx | MainWindow.cpp:2394 (Tools>手ブレ補正) + 1617 (Edit) | none / on | In-process deshake; partial param mapping but core works. |
| vfx | tracking-vfx | MainWindow.cpp:3261 (View>VFX コントロール) | none / off (dock hidden) | Glow/bloom/CA/lightWrap dock toggle. |
| mograph | tracking-vfx | MainWindow.cpp:1842 (Insert>Mographテンプレート) | none / on | Template picker instantiates MographText. |
| animexport | tracking-vfx | MainWindow.cpp:2788 (Tools>アニメGIF・WebP書き出し) | none / on | Animated GIF/WebP export dialog. |
| easing | tracking-vfx | MainWindow.cpp:2796 (Tools>イージングカーブエディタ) | HAVE_EASING_CURVE_EDITOR_DIALOG / present | Real easing-curve editor compiled in. |
| lowerthird | tracking-vfx | MainWindow.cpp:2812 (Tools>ローワーサード) | none / on | Lower-third dialog. |
| watermark | tracking-vfx | MainWindow.cpp:2820 (Tools>ウォーターマーク) | none / on | Watermark dialog. |
| brush | tracking-vfx | MainWindow.cpp:1769 (Insert>ブラシ, shortcut B) | none / on | Brush animation + keyframe track + live preview. |
| nodegraph | tracking-vfx | MainWindow.cpp:3346 (View>ノードコンポジットモード) | none / off (toggle) | Effect-stack ↔ node-graph round-trip (linear chains). |
| media-pool | editing-workflow | MainWindow.cpp:3315 (View) + dock 2841 | none / on | SSOT media pool dock, default left-docked. |
| three-point-edit | editing-workflow | MainWindow.cpp:3326 (View>ソースモニター) | none / on | Real insert/overwrite timeline mutation. |
| trim-ops | editing-workflow | MainWindow.cpp:2134 (トリム menu Q/W/R + slip/slide) | none / on | Real trimops engine via Timeline. |
| text-based-edit | editing-workflow | MainWindow.cpp:2362 (Tools>テキストベース編集) | none / on | Ripple-delete from transcript, tail-first. |
| smartedit | editing-workflow / ai-ml | MainWindow.cpp:2652 (Tools>Smart Edit) | HAVE_SMARTEDIT / present | Silence + scene-change heuristic engine, no stubs. |
| command-search | editing-workflow | MainWindow.cpp:2311/2325 + Ctrl+Shift+P 2331 | none / on | Command palette (cmdsearch::rankMatches). |
| project-preset | editing-workflow | (via tracker dialogs + ProjectFile save/load) | none / on | Tracker state persisted across save/load. |
| projtmpl | editing-workflow | MainWindow.cpp:2685 (Tools>プロジェクトテンプレート) | HAVE_PROJECT_TEMPLATE / present | Real project-template dialog. |
| workspace | editing-workflow | MainWindow.cpp:1679 (View>ワークスペース) | none / on | Dynamic save/switch/delete/reset layouts. |
| shortcut | editing-workflow | MainWindow.cpp:1623 (Prefs>ショートカット設定) | none / on | Custom bindings + Premiere/FCP/DaVinci presets. |
| audio-bus | audio | MainWindow.cpp:3337 (View>オーディオ バス) | none / on | Bus/submix/aux gain in live readData mix. |
| audiomixer | audio | MainWindow.cpp:2014+ (Audio menu DSP) | none / on (core) | Vol/EQ/comp/reverb/NR/bus in live mix. |
| spectral-edit | audio | MainWindow.cpp:2780 (Tools>スペクトル音声修復) | none / on | Self-written radix-2 FFT STFT/iSTFT repair. |
| VEDITOR_HWPERF_AUDIODUCKING | audio | MainWindow.cpp:2021 (Audio>ダッキング設定) | build-time only / on | Misleading name; real sidechain DSP, default-on. |
| edl-export | import-export | MainWindow.cpp:2626 (Tools>EDL CMX3600) | none / on | V1 clips + NTSC drop-frame TC. |
| premiere-xml | import-export | MainWindow.cpp:1422 (File>エクスポート) → combo | none / on | Premiere Pro XML (FCP7) export. |
| fcpxml | import-export | MainWindow.cpp:2618 (Tools>FCPXML 書き出し) | HAVE_FCPXML / present | Real FCPXML build + write. |
| pptx-export | import-export | MainWindow.cpp:2635 (Tools>PowerPoint .pptx) | none / on | OOXML deck from captions + markers. |
| davinci | import-export | MainWindow.cpp:2610 (Tools>DaVinci Resolve XML) | HAVE_DAVINCI_XML / present | FCP7-compatible XML export. |
| affinity | import-export | MainWindow.cpp:1452 (File>取り込みハブ) Affinity tab | HAVE_IMPORT_HUB / present | PSD/SVG/PDF/TIFF layer load. |
| import | import-export | ファイル > 取り込みハブ | HAVE_IMPORT_HUB | Timeline import and image, mesh and EXR still-frame ingest. |
| batchexport | import-export | MainWindow.cpp:2744 (Tools, action_batch_export) | HAVE_BATCH_EXPORT / present | Batch export dialog. |
| textexport | import-export | MainWindow.cpp:1763 (Insert>テキスト書き出し SRT/CSV) | none / on | SRT/CSV overlay export. |
| caption | import-export | MainWindow.cpp:1756 (Insert>字幕エディタ) | none / on | Caption editor, also fed by Whisper. |
| broadcast-cc | import-export | MainWindow.cpp:2728 (Tools, action_broadcast_caption) | none / on | CEA-608/708 .scc export. |
| aihighlight | ai-ml | MainWindow.cpp:2430 (Tools>AI自動ハイライト) | none / on | 3-pass FFmpeg DSP heuristic on worker thread. |
| auto-clip-gen | ai-ml | MainWindow.cpp:2354 (Tools>ハイライトから自動カット) | none / on | Deterministic clip-range planner, offline. |
| mcp-server | ai-ml | ツール > MCP サーバ | Local server | **110 tools** for Claude Code and Codex CLI. Includes clip analysis, storyboard, frame comparison, keyframes, markers, atomic batch edits, transition listing and editing, export presets, ducking, and color-pipeline status. |
| ai-chat-dock | ai-ml | 表示 > AI チャット | Claude Code or Codex CLI | Six editable Japanese recipes, optional timeline context (on by default), per-provider model selection, new sessions, and undo for the most recent AI edit. |
| social | streaming-social | MainWindow.cpp:1433 (File>SNS向けエクスポート) | none / on | Local platform-preset export. |
| snspack | streaming-social | MainWindow.cpp:1433 (= social) | none / on | SNS preset pack driving SocialExportDialog. |
| obs | streaming-social | MainWindow.cpp:1452 (File>取り込みハブ) OBS tab | HAVE_IMPORT_HUB / present | OBS folder scan import. |
| mobile | streaming-social | MainWindow.cpp:1442 (File>モバイル向けエクスポート) | HAVE_MOBILE_EXPORT / present | Local mobile-preset export. |
| youtube-chapter | streaming-social | MainWindow.cpp:2105 (Markers>YouTubeチャプター) | none / on | Chapter text from markers. |
| libavcore-encode | encode-decode-proxy | (internal) Exporter.cpp:203 / RenderQueue.cpp:529 | none / on | In-process HW>SW encoder chain (audio mux NYI). |
| libavcore-decode | encode-decode-proxy | (internal) ProxyManager.cpp:148 etc. | none / on | Fully in-process demux+decode, no subprocess. |
| colormatch | color-hdr | ツール > AI カラーマッチ | HAVE_COLORMATCH | Generates a .cube LUT and can apply it to the selected clip. |
| multicam | editing-workflow | ファイル > マルチカメラ | none | The multicam dialog can align camera sources by audio cross-correlation. |
| audiorestore | audio | ツール > 音声リストア | none | In-process decode, de-click/de-hum, overlap-add STFT noise reduction, and atomic WAV output. |
| loudness | audio | ツール > ラウドネスマスタリング | none | BS.1770-4 measurement, with in-process container decode for file measurement. |
| blender | import-export | ファイル > 取り込みハブ > Blender | VEDITOR_HAVE_ASSIMP (optional formats) | Native OBJ/glTF, optional Assimp for other formats, and mesh still-frame ingest onto the timeline. |
| transcript-highlighter | ai-ml | ツール > 文字起こしからハイライト検出 | Optional provider API key | Offline heuristic is available. Anthropic, OpenAI and Gemini modes use configured credentials. |

### 3.1b WIRED — core subsystems (11)

These core subsystems are accessible through the editor’s menus and docks.

| Feature | UI entry (file:line) | Engine | Note |
|---|---|---|---|
| transitions | Insert>トランジション menu:1777; addTransition:6116 | Timeline::applyTransitionToSelected | Cross-dissolve/wipe etc. applied to selected cut; default-transition apply/edit 1576/1580. |
| undo/redo + history dock | Edit menu:1493/1499; toolbar:3839/3840; dock:3302 | UndoManager / HistoryDockWidget | Full command-history stack + visual history dock. |
| color-grading panel | View dock:2996 | ColorGradingPanel | Wheels→shader:3041, RGB curves→shader:3063, LUT load:3009. Real grade in preview. |
| scopes / waveform | View>スコープ切替:1836 | WaveformGenerator | Lumetri-style waveform/vectorscope monitors. |
| markers (editor) | マーカー menu:2062, Ctrl+M:2064 | timeline markers | The marker feature itself (youtube-chapter only *consumes* markers). |
| title presets | Insert>タイトルプリセット:1795 | title templates | Preset titles inserted onto timeline. |
| keyframe animation core | EffectKeyframeNavBar/Toggle | Keyframe.cpp | Per-effect keyframe tracks + nav bar; underpins brush/mograph/VFX animation. |
| autosave / recovery | MainWindow.cpp:827 | AutoSave | Periodic project autosave + recovery. |
| ai-upscale / frame-interp | Tools:2517 (AI アップスケール/フレーム補間) | AIUpscale.h + FrameInterpolator.h | In-process classical upscale + interpolation (NOT an ML model — heuristic/edge-directed). |
| ai-mask | Tools:2531 (action_aimask_dialog) | AIMask.cpp + AIMaskDialog | Built-in mask engine + optional ExternalPlugin engine path. |
| smart-reframe | Tools:2890 (スマートリフレーム 縦/正方形) | SmartReframe.cpp + AspectReframer | Saliency/motion-weighted auto-reframe to vertical/square; real algorithm, not stub. |

### 3.2 GATED (5) — available as opt-in settings

| Feature | Cluster | UI entry (file:line) | Flag / default | Note |
|---|---|---|---|---|
| live-matte-resolve | playback-compositing | 再生 > GPU合成プレビュー / GPU・HDR16 バッジ | `gpuComposite` / off; `VEDITOR_GPU_COMPOSITE` override | GPU multi-layer preview and live matte resolve require OpenGL. The live CPU fallback omits the GPU matte. |
| aces-color | color-hdr | ツール > カラーマネジメント (ACES) / ACES ボタン | `AcesPipeline.enabled` / false | Project-level preview and export color management. The status button opens the dialog and shows the enabled accent and color-space details on hover. |
| VEDITOR_AUDIO_ATEMPO | audio | 速度ランプ > 音声を速度に追従 | Clip `atempoEnabled` / off; env force-on | Per-clip flag applies to speed-ramp audio, including linked audio. The dialog labels the current pitch behavior as ピッチ未補正. |
| gpu-shader-pipeline | color-hdr / tracking-vfx | ツール > GPU シェーダーパイプライン / GPU・HDR16 バッジ | `gpu/shaderPipelineEnabled` / off; `VEDITOR_GPU_SHADER_PIPE` override | D3D11 RAW, LUT, 59 single-frame FX, and 17 GPU transitions. Unsupported cases use the CPU path. |
| hdr16-live-composite | playback-compositing / color-hdr | 再生 > HDR 16-bit ライブ合成プレビュー / GPU・HDR16 バッジ | `hdr16LiveComposite` / off; GPU compositing and eligible RGBA64 layers required | V1/V2 RGBA64 decode, live 16-bit composition and immediate setting reload. Per-path environment flags take priority. |

### 3.3 MVP (7) — reachable but shallow

| Feature | Cluster | UI entry (file:line) | Flag / default | Note |
|---|---|---|---|---|
| dolby-vision | color-hdr | MainWindow.cpp:2719 (Tools>Dolby Vision メタデータ) | none / off | XML sidecar only; no RPU/pixel grading (Dolby license out of scope). |
| auto-matte | tracking-vfx | MainWindow.cpp:2762 (Tools>自動背景除去/マッティング) | none / on | Deterministic color-distance matte, no ML model. |
| subxlat | import-export | ツール > 字幕翻訳 | `VEDITOR_TRANSLATE_KEY` or dialog API key | Default Stub adds a `[lang]` prefix and identifies the result as a test translation. Google Translate and DeepL provide real translation with a key. Provider choice and optional key saving are supported. |
| whisper-transcribe | ai-ml | ツール > 動画を文字起こし | External `whisper-cli` | Detects the executable and shows its path. When missing, the dialog explains sample transcription, provides setup guidance, and lets the user specify an executable. |
| twitch | streaming-social | MainWindow.cpp:2594 (Tools>Twitch 配信設定) | stream key in dialog | Builds rtmp ffmpeg command to clipboard; no live launch. |
| collab | streaming-social | MainWindow.cpp:2565 (Tools>変更履歴) | HAVE_COLLAB / present | Local history/comments only; no server sync. |
| ytdlp-downloader | streaming-social | MainWindow.cpp:1368 (File>URL から取り込み) | none / on | QProcess wrapper; degrades if yt-dlp.exe absent. |

### 3.4 DORMANT (16) — selftest/oracle only, no UI

| Feature | Cluster | UI entry | Flag | Note |
|---|---|---|---|---|
| gpu-composite-math | playback-compositing | none | VEDITOR_GPU_COMPOSITE_MATH_SELFTEST | 8-bit blend-math parity oracle. |
| gpu-composite-parity | playback-compositing | none | VEDITOR_GPU_COMPOSITE_PARITY_SELFTEST | GPU-vs-CPU SSIM/MAE harness (16/16). |
| hdr-composite-math | playback-compositing | none | VEDITOR_HDR_COMPOSITE_MATH_SELFTEST | 16-bit RGBA64 reference oracle. |
| hdr-composite-parity | playback-compositing | none | VEDITOR_HDR_COMPOSITE_PARITY_SELFTEST | Standalone parity harness for the 16-bit compositor. Live compositing is listed in §3.2. |
| parity | playback-compositing | none | VEDITOR_PARITY_SELFTEST | Synthetic framediff MSE sanity gate. |
| e2e | playback-compositing | none | VEDITOR_E2E_SELFTEST | Headless decode+audio harness; skips if test_assets absent. |
| exportaudit | import-export | none | VEDITOR_EXPORTAUDIT_SELFTEST | Validates single-path export; CLI-only. |
| cred-ttl | streaming-social | none | VEDITOR_CRED_TTL_SELFTEST | Token-TTL infra; selftest entry only. |
| credential-vault | streaming-social | none | VEDITOR_CREDENTIAL_VAULT_SELFTEST | Win Credential Manager tier; named feature has no UI. |
| cred-audit-log | streaming-social | none | VEDITOR_CRED_AUDIT_LOG_SELFTEST | JSONL audit infra; no viewer UI. |
| oauth-mock-e2e | streaming-social | none | VEDITOR_OAUTH_MOCK_SELFTEST | Localhost OAuth mock harness. |
| oauth-refresh-e2e | streaming-social | none | VEDITOR_OAUTH_REFRESH_E2E_SELFTEST | refresh_token e2e test. |
| platform-mock-e2e | streaming-social | none | VEDITOR_PLATFORM_MOCK_SELFTEST | IG/X mock-server test. |
| hwperf | encode-decode-proxy | none | VEDITOR_HWPERF_SELFTEST | Aggregate effects selftest bundle (misnomer). |
| pro | encode-decode-proxy | none | VEDITOR_PRO_SELFTEST | Optical-flow effects selftest (misnomer). |
| proext | encode-decode-proxy | none | VEDITOR_PROEXT_SELFTEST | HDR PQ/HLG transfer-fn math selftest (misnomer). |

### 3.5 BLOCKED (6) — wired but needs external creds/dep

| Feature | Cluster | UI entry (file:line) | Blocker | Note |
|---|---|---|---|---|
| youtube | streaming-social | MainWindow.cpp:2547 (Tools>YouTube アップロード) | Google OAuth creds | Real resumable QNAM upload, needs CLIENT_ID/SECRET. |
| vimeo | streaming-social | ツール > Vimeo 直送 | Vimeo account and API credentials | Authenticate opens the OAuth flow. Upload uses tus. |
| instagram | streaming-social | MainWindow.cpp:2677 (Tools>Instagram Reels) | Meta IG token + user id | Real 2-step Graph API publish. |
| xupload | streaming-social | MainWindow.cpp:2669 (Tools>X 動画投稿) | X_BEARER_TOKEN | Real chunked media upload. |
| frameio | streaming-social | MainWindow.cpp:2602 (Tools>Frame.io コメント取り込み) | Frame.io API token | Real REST asset/comment fetch. |
| cloudrender | streaming-social | MainWindow.cpp:2660 (Tools>クラウドレンダリング) | endpoint + API key | Generic render-farm REST client. |

## 4. Remaining limits

- GPU compositing requires an available OpenGL compositor. HDR16 composition additionally requires compatible RGBA64 layers. Mixed SDR/HDR input uses the standard compositing path. The GPU badge reports effective settings. Individual frames can still use a fallback.
- Cloud and social integrations in §3.5 require external credentials. Subtitle translation needs a DeepL or Google Translate key for real output, and Whisper transcription needs its external engine. Both dialogs explain their sample modes.
- Dolby Vision remains XML sidecar authoring. RPU muxing and Dolby Vision grading are outside the current implementation. Twitch generates a command for the clipboard.

## 5. Regression coverage

| Selftest | Coverage |
|---|---|
| `gpu-chain-parity` | 41 gates covering GPU FX/transition parity, fused chains, RGBA64 precision, and Phase 11/12 timing. |
| `gpu-fallback-robustness` | Compute fallback, including the FP64 capability guard. |
| `wave81-gpu-settings-toggle` | Shared GPU menu actions, effective GPU/HDR16 badge, ACES dialog accept/cancel and accent, setting overrides, and live V1/V2 RGBA64 composition. |
| `aces-color` | ACES color-space conversions and pipeline behavior. |
| `atempo-resolve` | Per-clip audio atempo and environment override. |
| `whisper-guide` / `subxlat` | Whisper CLI resolution, translation preferences, offline Stub behavior, and provider/API-key guidance. |
| `mcp` | Tool registry and edit behavior, including Phase 3 transitions, presets, ducking and color-pipeline status. |
