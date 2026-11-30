# V Simple Editor

**Simple UI, Full-Featured Video Editor**

A professional video editing application built from scratch with C++17, Qt6, and FFmpeg. Designed with a clean, intuitive interface while packing advanced features like After Effects-style compositing, AI-powered editing tools, and GPU-accelerated preview.

---

## Features (90+ functions across 13 phases)

### Core Editing
- Video import & decoding (MP4, MKV, MOV, WebM, FLV)
- Multi-track timeline with drag & drop
- Cut, split, trim at playhead
- Copy / paste / ripple delete / duplicate (Ctrl+D) / lift
- Select all / select forward・backward from playhead / blade all tracks at playhead (Ctrl+Shift+K)
- Frame nudge (Alt+←/→ = 1 frame, Alt+Shift+←/→ = 10 frames) / close all gaps (only gaps common to every unlocked track)
- Track name & color (track header context menu, MCP `set_track_property`)
- Track remove / reorder with full undo, including track-matte, parenting, adjustment-layer, mixer and bus references (track header context menu, Track menu, MCP `add_track` / `remove_track` / `move_track`)
- Marquee (rubber-band) clip selection, zoom to sequence / selection, go to timecode (`Ctrl+Shift+J`)
- Move clip head / tail to playhead, select clips by label, linked-selection toggle
- Sequence list dock (switch / create / rename, MCP `get_sequences` / `set_active_sequence`)
- Clip filmstrip thumbnails on the timeline (off by default) and media-pool thumbnails with hover skimming
- Media pool ratings (favorite / rejected / 1-5 stars), filters (all / favorites / exclude rejected / unused), rename, show in Explorer
- Keyword collections (auto-generated virtual bins from clip tags, media-pool asset context menu "Edit Keywords…") and SmartBin creation/editing with name/tag/name-query/type conditions (media-pool bin-tree context menu "Create Smart Bin…")
- Clip enable/disable toggle (excludes a clip from preview and export, MCP `set_clip_enabled`)
- Clip grouping across tracks (linked select / move / trim / delete, MCP `group_clips` / `ungroup_clips`)
- Linked clips (AV pairs / clip groups) now trim together on edge drag; Alt+drag trims only the grabbed clip (behaviour change in Wave 8; trim-menu operations such as ripple / roll / slip / slide keep applying to linked partners on other tracks, and are rolled back if a partner fails)
- Align (6 directions) and distribute (horizontal / vertical) selected clips (Composition menu)
- Keyframe copy & paste across parameters and clips (Graph Editor, playhead-relative shift)
- Timeline hover skimming (off by default)
- New sequence from a selected clip (media-pool asset context menu "New Sequence from This Clip"; video (+audio) clips are placed at V1 (+A1) head, audio-only clips at A1 head)
- Unused-media removal (media-pool bin-tree context menu "Remove Unused Media…") now also checks LUT / image-overlay / particle-config references, not only the existing provider list; the existing "Unused" filter shares the same check (defect fix: previously narrower)
- CMX3600 EDL / FCPXML import into a new sequence (MCP `import_edl` / `import_fcpxml`)
  - Wave 8: FCPXML connected clips (anchored child asset-clips) are placed into lanes (lane 0 first, then by |lane|, up to 2 video and 2 audio tracks); audio-only assets go to audio tracks
  - Wave 9: FCPXML connected clips inside a `<gap>` are imported (anchored on the gap), J-cut connected clips that start before their parent are imported (the part before 0 s is trimmed with the warning 「接続クリップをタイムライン 0 で切り詰めました: <name> / <ref>」; a clip that lies entirely before 0 s is not imported and is skipped with 「クリップの値が不正です (接続位置): <name> / <ref>」), each descendant of a parent whose time range is invalid (duration 0, or an invalid offset / start) is skipped with its own warning, and a spine with no asset-clips yields an empty sequence plus a warning instead of an error. FCPXML clips keep the source length only when the `<asset>` declares a `duration` and its `start` is 0 (an asset with a non-zero `start` may allow the right edge to extend `start` seconds less than the source end; to be confirmed in Wave 10) (otherwise the used range is the limit, as before), and EDL clips only when the media file is found and the probed length is positive; the right edge of an imported EDL clip can be extended only when the probed length is longer than its used range (otherwise the previous value is kept); for an EDL dissolve of positive length, the outgoing clip can always be extended by the dissolve handle (dissolve length x speed) regardless of the media; growth beyond the handle up to the source length is possible only when the file is found and the probed length is positive and longer than the handle-inclusive length.
  - Wave 13: FCPXML import has no track limit (every lane gets its own track) and reads spine transitions (edge cross-dissolves / fades), compound clips (`ref-clip` as nested sequences), multicam clips (`mc-clip` flattened to the active angle) and `clip` / `sync-clip` containers; connected clips become primary-storyline connections; FCPXML export writes upper video tracks as lanes and connections as connected clips (the transition timing and the `mc-clip` attributes are unconfirmed against a real Final Cut Pro file, see 「FCPXML 読み込みの対応表」)
  - Wave 21: an FCPXML whose elements nest deeper than 128 levels fails with 「FCPXML の入れ子が深すぎます (上限 128 段)」, and UNC media (`\\server\share\...`, `file://host/...`) is imported as an offline placeholder (`offline-<ref>`) with a warning; map the NAS to a drive letter and export the FCPXML again (see 「Wave 21 の変更」, US-2101); since Wave 22 (US-2211) each UNC share is probed once after the import (3 s overall) and the files that exist are relinked automatically, so only shares that do not answer stay offline placeholders (see 「Wave 22 の変更」)
- Undo / redo (unlimited history)
- Wave 11: a cross-track clip drop, including the linked partner and a track created for it, is one undo step ("クリップをトラック間移動"); roto, parent links and track mattes follow clips through cross-track drag, link drops and range ripple (transcript edit)
- Wave 12: dropping a clip onto the new-track band (a permanent 10 px row after the last video track / the last audio track) creates the track and moves the clip there as one undo step ("クリップを新しいトラックへ移動"; the linked partner follows onto the other kind's track with the same number, created if it does not exist); a clip of the other kind and media-bin drops are ignored (US-1117, `roto` selftest, 44 gates)
- Wave 12: every clip carries a stable `uid` (minted at insert, load, paste and split; a colliding uid is re-minted, also after decompose) that project diffs ignore, and roto, parent links and track mattes are keyed on it first, so pasted clones keep their own entries and a reorder across a preceding clip no longer drops them (US-1118 / US-1119, `clip-uid` selftest 5 gates, `matte-ssot` 13 gates)
- Wave 12 (undo): matte settings and the bus panel's bus assignment / gain / mute / solo / name edits push no undo point of their own; they are absorbed into the current undo point (an absorbed edit discards redo), so undoing the next edit no longer loses a matte; assigning a bus from the mixer strip combo is its own undo point ("トラックのバスを変更", 1 Ctrl+Z) (US-1107)
- Wave 13: a clip can be connected to a V1 clip and follows it (Edit menu / context menu 「主ストーリーラインに接続」 / 「接続を解除」, MCP `connect_clip` / `disconnect_clip`); the opt-in 「主ストーリーライン (マグネティック)」 mode (`timeline.storyline_mode`, default OFF) ripples V1 only and keeps it gap-free
- Snap to grid & playhead
- Timeline zoom
- J/K/L shuttle playback
- In/Out mark points
- Clip speed adjustment

### Text & Overlays
- Multiple text overlays with rich text editing
- 12 animation types (fade, slide, typewriter, bounce, etc.)
- Drop shadow & double outline
- Drag move / resize / rotate on canvas
- SRT/VTT subtitle import (Wave 21: the caption editor and subtitle translator imports decode the bytes as BOM, then strict UTF-8, then Shift_JIS, then the system code page, and a 「字幕の取り込み」 dialog reports a fallback, skipped blocks or a missing WEBVTT header; the menu 「字幕をインポート (SRT/VTT)...」 still reads UTF-8 only; see the US-2104 entry in 「Wave 21 の変更」)
- Ruby / furigana support
- Template save & load
- AI-powered subtitle generation (Whisper)
- Caption editor split / merge: split a caption at a chosen time ("分割" with "分割位置 (ms)") and merge two adjacent captions of the same speaker ("結合"), backed by the pure helpers `caption::splitClip` / `caption::mergeClips` and the `caption-edit` selftest (6 gates)

### Transitions & Effects
- 45 transition types (crossfade, wipe, slide, zoom, light leak, morph cut, etc.), rendered identically in preview and export
- Image overlay & Picture-in-Picture
- 9 video effects (blur, sharpen, sepia, negative, etc.)
- Color correction (10 parameters: brightness, contrast, saturation, hue, temperature, tint, gamma, highlights, shadows, exposure)
- LUT import (.cube format + 4 built-in LUTs), applied from the Effects menu to the selected clip and honoured by export (defect fix: menu LUT used to affect preview only)
- Log-range color wheels (Shadow / Midtone / Highlight) and still store with wipe compare
- Color warper (12 x 3 hue / saturation mesh, CPU and GPU parity)
- Camera Log → Rec.709 (S-Log3 / LogC3 / V-Log / Cineon, exposure offset, gamma 2.4 / linear / Rec.709 OETF output)
- Luma key / color key (CPU-only, alpha survives through export; place last in the stack)
- Broadcast safe (Rec.709 legal / full-range limiter) and Leave Color (keep one hue, desaturate the rest), both CPU-only so preview matches export
- Offset color wheel (printer-light style, CPU/GPU parity, MCP `set_color_correction` `offsetR`/`offsetG`/`offsetB`)
- Per-effect mask (Bezier path with 3+ points and feather; brush strokes are not supported and are discarded)
- Flip / Flop, solid color layer insertion, and 5 parametric warps (wave / ripple / spherize / fisheye / pinch)
- Effect stacking with keyframe animation (5 interpolation modes)
- Plugin system (5 built-in: Glow, Emboss, Posterize, Edge Detect, Color Shift)
- Effect preset library (8 built-in + custom save)
- GPU shader effects (17 effects: chromatic aberration, halftone, duotone, gaussian blur, radial blur, tilt shift, barrel distortion, water ripple, pixelate, glitch, film grain, vignette, CRT retro, sketch, oil paint, gradient map, directional blur)

### Audio
- Per-clip volume control
- BGM / audio file import
- Mute / solo per track
- Audio waveform display
- 5-band equalizer with presets
- 7 audio effects
- Audio noise reduction (afftdn)
- VST3 / AudioUnit plugin support
- Explicit audio transitions (constant-power crossfade / fade in / fade out) with true clip overlap (Center / Start / End at cut)
- Dialogue leveler (automatic speech loudness leveling to a target LUFS)
- Music remix (beat-aware BGM re-timing to a target duration)
- Per-track 4-band EQ / compressor / reverb / noise reduction as a shared DSP module, applied to export as well as playback (defect fix: projects using track FX now export the processed sound)
- Master bus EQ (post-mix, off by default) and correct panel-to-engine track mapping (defect fix: A1's FX used to land on another track)
- Track FX and master EQ are saved in the project and cleared when switching projects (defect fix: settings used to leak between projects)
- De-esser (dynamic sibilance suppression) added to the track FX chain, off by default
- Channel-strip audio mixer dock (faders + meters, hidden by default; defect fix: fader/normalize track gain now reaches export even without track FX)
- Master-bus spectrum analyzer dock ("スペクトラムアナライザ", View menu, hidden by default): 2048-point FFT of the 48 kHz master mix, display only; the source combo picks the master mix ("マスター") or one track after its FX and before its fader (US-1116); the PCM tap is written by one epilogue in `readData` (decoder stalls and normal blocks merge before it, nothing is written while paused) and copies nothing while no dock is subscribed; with no signal the display decays to the floor at 12 dB/s (`spectrum` selftest, 8 gates)
- Legacy 3-band EQ migration (Audio > Track EQ > A<n> > "4 バンド EQ へ移行"): a representable legacy EQ moves into the 4-band track EQ as one undo step ("EQ を 4 バンドへ移行"); explicit action only, projects are never converted on load, and the result is approximate (PCM differs by at most 2 LSB in the fixture)
- De-esser listen follows its own track through track delete / add / move and their undo / redo (Wave 11)
- Wave 12: per-clip 4-band EQ (right-click an audio clip > "クリップ EQ…" opens the audio clip editor's EQ panel; one widget operation = one undo step, "クリップ EQ を変更"; off by default, nested clips follow child-first-else-parent), applied in playback (float one-pass per entry) and in the export mix (US-1110 / US-1111 / US-1126, `clip-eq` selftest 6 gates, `audio-fixture` variant h)
- Wave 12: per-track pan and fader gain are saved in the project as `audioMixer.trackMix` (written only when some track has a gain other than 1.0 or a pan other than 0; the array then lists every track) and applied to playback and export; the mixer strips gain a pan slider and a bus-assignment combo ("マスター" + bus names; undo "トラックのパンを変更" / "トラックのバスを変更"); a clip pan other than 0 without track FX now exports through the DSP path so the pan is applied (export exception; a project saved with a fader gain other than 1.0 now keeps that gain after reload, where it used to return to 1) (US-1114 / US-1115, `mixer-dock` selftest 13 gates, `audio-fixture` variants i / j)
- Wave 12: AUX sends - the audio bus panel's "センド" table sets a level (dB, -60 dB or lower removes it) and pre/post-fader per track and bus (undo "AUX センドを変更"); playback mixes the sends in, and the export mix now applies the bus assignment, bus gain / mute / solo and the sends (export exception; the send is a parallel add without the bus FX; track solo was not applied to export until Wave 13 (US-1209 applies it; track mute already was)) (US-1122 / US-1123, `aux-send` selftest 3 gates, `audio-fixture` variants k / l / m)
- Wave 12 (export audio): an export whose V1 is empty but which has video on an upper track gets an audio track on every entry point (normal / mobile / MCP `export_video` / batch with auto loudness ON or OFF): silent when there is no audio clip, mixed when there is; the one exception is a batch task with auto loudness ON and no audio clip, which is still rejected as silent (the existing limit below; only batch OFF writes the silent track) (export exception; projects with V1 clips and projects without any video are unchanged) (US-1109, `mcp` G188-emptyV1 re-pinned)
- Wave 12 (auto loudness): the audio mix and the loudness measurement run off the GUI thread for normal / mobile exports (progress dialog "音声を準備しています…" with cancel) and for MCP `export_video` with `autoLoudness=true` (`get_export_status` answers while preparing, G189); the mix is split into a GUI-side plan and a timeline-free executor in `AudioExportMix` (US-1104 / US-1105 / US-1127, `loudness-auto` selftest 15 gates). Batch export stays synchronous
- Manual loudness-normalization gain and normalizer amount are now saved in the project (defect fix: previously reset on reopen)
- Automatic loudness normalization on export (off by default; -14 LUFS streaming / -23 LUFS broadcast presets or custom target; also applied in the batch export queue through saved user presets (Wave 8). Applied to MCP `export_video` since Wave 10 through the optional `autoLoudness` / `targetLufs` arguments; when they are omitted the specified user preset's setting is followed, so an existing MCP call that uses an auto-loudness-ON user preset via `preset=` now produces normalized audio without adding any argument (Wave 10 behavior change; pass `autoLoudness=false` explicitly to keep the old output). Not applied to RenderInPlace or manual additions in the render-queue dialog). The saved manual gain above is now actually applied at export time (defect fix: a Windows file-handle issue in the post-process step used to prevent the replacement from taking effect). Wave 11 (behavior change, GUI normal / mobile export only): with auto loudness ON an empty audio sequence now exports silence instead of the V1 source audio, and a failed PCM mix (including a failed silent mix) rejects the job instead of exporting unnormalized
- Wave 9: the batch export queue now exports the timeline audio mix (multi-track, track FX, gain, fades) for tasks of the current project when auto loudness is off and the timeline has audible audio (the source-file audio is kept when the timeline length is 0 or it has no clip with audio; if every track is muted the mix is silent); the export dialog's audio bitrate is honored on the AAC re-encode path; image-sequence export disables the auto-loudness checkbox; the EQ / compressor / reverb / noise-reduction docks follow project load and track add / remove like the de-esser dock

### AI & Automation
- Silence detection
- Auto jump cut
- Scene change detection
- Motion tracking (NCC template matching)
- Video stabilization (vidstab 2-pass)
- AI auto-highlight reel generation
- Whisper subtitle generation (SRT/VTT/overlay)

### Compositing (After Effects-style)
- Layer compositor with 13 blend modes
- Transform animations (7 presets)
- Mask & track mattes (the matte data is owned by `Timeline` like roto; since Wave 11 mattes follow cross-track drag, link drops and range ripple (transcript edit), while setting a matte is still not an undo step)
- Particle system (7 presets)
- 3D camera (dolly, pan, orbit, zoom) with optional true perspective projection (look-at, roll, layer rotation)
- 3D camera solve from planar tracks (homography decomposition, no external solver)
- Two-view relative pose (normalized 8-point + RANSAC + essential decomposition) and linear triangulation (numeric core)
- Multi-frame feature tracking (Planar Tracker dialog's "Feature Tracking (3D)" section): KLT tracking → two-view pose chaining → bundle adjustment solves camera position/look-at keyframes directly from the UI (Levenberg-Marquardt, Schur-complement solver by default, up to 60 frames x 800 points). Frame range is specified in 0-based source frames, and the default start/end auto-fill from the clip's trimmed in/out (clamped to the 60-frame window); applied keyframes correctly convert to timeline time honoring the clip's trim/speed/reverse; not applicable to speed-ramped or time-remapped clips
- Mesh warp per clip with on-preview grid handles (Composition menu, off by default, CPU path so preview matches export)
- Puppet pin: interactive mesh deformation via draggable pins on the preview (Composition menu, off by default, CPU path so preview matches export)
- Expression engine (wiggle, noise, ease, `audioLevel()` from linked audio); since Wave 16 wiggle and expressions are stored in the clip and applied in exports
- Convert audio to keyframes (RMS envelope → opacity / scale / rotation / position)
- Shape layers (8 primitives) as timeline clips, with Repeater / Trim Paths / Round Corners / ZigZag / Wiggle Path / Pucker & Bloat / Twist / Offset Path modifiers (Wiggle Path varies over clip time when its wiggles-per-second setting is above 0)
- Auto-orient along motion path; orient towards the project camera for 3D layers (context menu "カメラへ自動的に向ける", off by default, true-perspective camera only)
- Text animator (15 types)
- Tracker link (motion track to effect)
- Parent layers (a child follows its parent's transform): since Wave 11 the preview adopts a parent with the same `parentLayerAt` rule as export, so a disabled parent or the incoming clip of a transition overlap is no longer followed by the preview
- Pre-compose / nesting
- Rotoscope (path interpolation; since Wave 10 roto is reflected in every export path and in RenderInPlace, follows clip edits and is part of undo; Wave 11: roto alpha survives the grade stage and non-geometric FX in the CPU preview and export, and RenderInPlace of a reversed clip with time remap / speed ramp, or with handles that extend past the source range, matches the timeline frame (in-source handles: Wave 12 below)); Wave 12: RenderInPlace keeps the original roto entry as `renderInPlaceOriginalRoto` so "元のクリップに戻す" (decompose) restores it (US-1102, `roto` selftest, 44 gates), a reversed bake with in-bounds handles or at a bake fps above the stream fps now aligns the tail frame and roto index with the timeline and holds the last frame past the media end (US-1103, export exception for those bakes only), and the GPU preview (GLPreview) shows Echo / rolling-shutter special composites through one baked-mode entry so roto alpha and the grade are not applied twice (preview only, US-1106, `special-composite` selftest 7 gates)
- Warp & distortion (9 effects)

### Export & Workflow
- 13 export presets (YouTube, Twitter, Instagram, TikTok, 4K, ProRes, etc.)
- Hardware encoding (NVENC / QSV / AMF auto-detect)
- Codec auto-detection
- Project save/load (.veditor JSON format)
- Auto-save & crash recovery
- Proxy editing (low-res preview, full-res export)
- Render queue (batch export); cancel the selected job (a pending job is removed from the list) or stop the whole queue
- Export-complete notification ("環境設定" > "書き出し完了を通知する", off by default): when the render queue finishes, the status bar shows the job and failure counts, the window flashes and a beep sounds; the batch export queue and RenderInPlace are not covered (`render-notify` selftest, 7 gates)
- Wave 12 (render queue): export progress is filtered by job uuid and cancelling in the progress dialog cancels only that job (the whole shared queue used to stop), each job snapshots the ACES pipeline when it is added (US-1108); the render-queue dialog now shares the main queue instead of owning one, so its jobs count in the export-complete notification and carry an explicit ACES pipeline and `loudnessGainDb` (export exception: only a dialog export with project ACES enabled changes) (US-1125, `render-notify` selftest 7 gates)
- Rate control: bitrate or CRF quality mode (H.264 / H.265 / VP9 0..51, AV1 0..63 with software AV1 fallback)
- Audio-only export (m4a / wav / mp3, PCM intermediate mix)
- User export presets (save / delete current settings, resolved by name from MCP `export_video`; since Wave 10 a preset with auto loudness ON also normalizes the audio of `export_video` when `autoLoudness` is omitted, behavior change)
- Alpha export on ProRes 4444 / 4444 XQ or VP9 (yuva420p) (`keepAlpha`, off by default; transparent areas stay transparent in the output)
- Image-sequence export (PNG / TIFF, GUI export dialog only); Wave 13: EXR (display-referred or scene-linear) when the bundled avcodec has the exr encoder
- Export metadata embedding (title / author / copyright / comment, MCP `export_video` `metadata`)
- Subtitle export mode: none / burn-in / mov_text embedded stream / both (MP4 / MOV only, GUI export dialog only)
- Screen recorder (cross-platform)
- Speed ramp (variable speed with easing)
- Timeline markers & YouTube chapter export
- Multi-camera editing (audio-correlation sync + per-angle offset trim + camera switch)
- Offline media detection & batch relink (project collect follows the same path list); the File menu "メディアを再リンク…" opens the relink dialog at any time, and offline video / audio clips on the timeline carry a badge (clips 40 px wide or narrower show only the (オフライン) suffix on the name) (overlay images, particles and nested contents count in the relink list but get no badge)
- ImportHub-generated media is stored in <project name>_assets/importhub/ next to the project (moved there on the first save)
- 4 themes (Dark / Light / Midnight / Ocean)

### Scripting & Integration
- Python scripting engine (embedded or process mode)
- Script console with syntax highlighting
- Remotion export (React video framework)
- Network rendering (distributed, TCP-based)
- Free resource guide (7 categories, 40+ sites)

---

## MCP 連携 (LLM からタイムラインを操作する)

V Simple Editor には、LLM からローカルのエディタを操作するための MCP サーバが内蔵されています。会話で「このクリップを分割して、不要な方を削除して」のように指示すると、Claude Code や Codex CLI が MCP ツールを呼び出し、エディタのタイムラインが編集されます。

### なぜサブスク枠で動くのか

API キー方式でモデルを呼び出すと、通常は API の従量課金になります。一方、Claude Code などの CLI はログイン済みのサブスクリプション枠で利用できます。そこで、エディタ自身が localhost の MCP サーバになり、考えて指示を出す側をログイン済みの Claude Code / Codex CLI が担う構造にしています。エディタが API キーを使ってモデルを直接呼び出す構成ではありません。

### MCP サーバの起動

1. エディタで **ツール > MCP サーバ > MCP サーバを有効にする** を選びます。
2. サーバは `127.0.0.1` のみにバインドし、既定ポート `8765`（使用中なら `+1` し、最大 20 回試行）で起動します。
3. 認証は Bearer トークンです。`Authorization: Bearer <token>` ヘッダー、または URL の `?token=<token>` を使います。
4. MCP は protocolVersion `2025-06-18` の Streamable HTTP で、POST 1 回に対して JSON レスポンスを返します。

トークンは QSettings の `VSimpleEditor/Preferences/mcpToken` に保存され、次回起動後も同じ値が使われます。`VEDITOR_MCP_TOKEN` と `VEDITOR_MCP_PORT` を設定すると、それぞれトークンとポートを上書きできます。起動オプション `--mcp-serve` を使うと、その起動中だけサーバを有効にでき、保存設定は変更しません。

### Claude Code から使う

1. 上記のメニューでサーバを起動し、**接続情報...** から mcp.json の内容をコピーします。
2. それを `veditor-mcp.json` として保存します（`<token>` は実際のトークンに置き換えます）。
3. 次のように起動します。

   ```sh
   claude --mcp-config veditor-mcp.json --strict-mcp-config
   ```

実際に動作する設定例:

```json
{"mcpServers":{"veditor":{"type":"http","url":"http://127.0.0.1:8765/mcp","headers":{"Authorization":"Bearer <token>"}}}}
```

### Codex CLI から使う

エディタを起動した状態で、Codex CLI の `config.toml`（通常は `~/.codex/config.toml`）に stdio ブリッジを登録します。`<token>` と必要なら実行ファイルのパスを置き換えてください。

```toml
[mcp_servers.veditor]
command = "v-simple-editor.exe"
args = ["--mcp-stdio", "--port", "8765"]
env = { VEDITOR_MCP_TOKEN = "<token>" }
# 非対話 (codex exec) でツール呼び出しが自動拒否されないようにする
default_tools_approval_mode = "approve"
```

このブリッジは stdin/stdout の「1 行 1 JSON-RPC」を localhost の HTTP MCP サーバへ中継します。HTTP/ネットワークのエラーはプロセスを落とさず、`-32603` と次のメッセージを返します: `invalid token`（HTTP 401、トークン不一致）、`editor did not respond in time`（リクエストタイムアウト）、`editor not running`（接続拒否）、`unexpected editor response`（その他の HTTP/ネットワークエラー）。ポートを変更した場合は `--port` も合わせて変更してください。

`--token <token>` を args に渡す形も受け付けますが、プロセス一覧からトークンが見えるためブリッジは stderr に警告を出します。`VEDITOR_MCP_TOKEN` が設定されている場合はそちらが優先されます。ブリッジの HTTP リクエストのタイムアウトは `VEDITOR_MCP_TIMEOUT_MS`（1000 以上のミリ秒）で変更できます。

### エディタ内 AI チャット

一番簡単な入口は画面右下（ステータスバー右端）の **「LLM に指示を出す」** ボタンです。押すと MCP サーバの起動と AI チャット Dock の表示をまとめて行い、入力欄にフォーカスが移ります（不要なら **表示 > 「LLM に指示を出す」ボタンを表示** のチェックを外すと隠せます。設定は保存されます）。**表示 > AI チャット** で AI チャット Dock を直接開くこともできます。Dock の下部 (送信ボタンの下) には MCP サーバの状態（待受ポート）、最後に接続してきたクライアント（`initialize` の clientInfo: Claude Code / Codex など）、選択中の CLI の検出状況とモデル名が常に表示され、隣の **「接続 / 切断」** ボタンでサーバを起動・停止できます。CLI の選択で **Claude Code** と **Codex CLI** を切り替えられます。Codex は `codex exec --json` を stdio ブリッジ（このエディタ自身の `--mcp-stdio`）付きで起動し、会話継続は `codex exec resume <thread_id>`、モデル名は `~/.codex/config.toml` の `model` を表示します（コマンド名は QSettings の `aiChatCodexCommand`、既定 `codex`）。Codex は MCP ツール呼び出しごとに承認を求め、非対話実行では自動拒否（`user cancelled MCP tool call`）されるため、このサーバに限り `-c mcp_servers.veditor.default_tools_approval_mode='approve'` を渡して自動承認にしています（シェルコマンドの sandbox は `read-only` のまま）。`~/.codex/config.toml` に手で登録する場合も同じキーを付けてください。Dock は `claude` CLI を headless で `-p --output-format stream-json --verbose --mcp-config <一時json> --strict-mcp-config [--resume <sessionId>] --allowedTools mcp__veditor` のオプション付きで起動し、MCP 設定を一時ファイルで渡して `veditor` のツールだけを許可します。プロンプトは argv ではなく stdin で渡します。会話継続時は前回の `session_id` を `--resume <sessionId>` で指定します（`--allowedTools` の直前）。子プロセスの環境から `ANTHROPIC_API_KEY` と `ANTHROPIC_AUTH_TOKEN` を除去するため、ログイン済みの Claude Pro / Max のサブスク枠で動作します。使用する CLI 名は QSettings の `aiChatCommand` で変更できます。

`claude` が PATH に無い場合は、先に次を実行してください。

```sh
npm i -g @anthropic-ai/claude-code
```

### 安全性

MCP の変更系ツールは確認ダイアログを出さず、原則として自動承認されます。ただし `run_command` は `list_commands` が返す危険度（safe / blocking / quit）で分類され、blocking（モーダルダイアログ）のコマンドは `allowBlocking:true` を渡さない限り拒否され、quit のコマンドは MCP から常に実行できません。編集前に Undo 状態を 1 回だけ保存するため、通常は LLM の 1 操作を **Ctrl+Z 1 回**で戻せます。`run_command` は各メニューアクションが自分で Undo を積むため、MCP 側では二重に積みません。`add_caption` は字幕エディタ側の状態を変更するため Ctrl+Z の対象外です。タイムラインへ反映するには `apply_captions` を呼びます（こちらは Ctrl+Z で戻せますが、戻るのはタイムライン側だけです）。トークンは他人に渡さないでください。サーバは `127.0.0.1` にのみバインドされるため、LAN 上の別の端末からは接続できません。

### MCP ツール

| 名前 | 何をするか | Undo |
|---|---|---|
| `get_project_info` | プロジェクト情報を読み取る (`hasUnsavedChanges` = 未保存の変更があるか。この項目は従来からあり、Wave 20 から値は新しい未保存の定義に従います。未保存の定義は「Wave 20 の変更」) | なし |
| `get_timeline` | タイムラインを読み取る。各クリップの `leadIn` / `trailOut` は `{type, durationSec, alignment, easing, softness, borderWidth, borderColor}`、`overlap` は隣接クリップとのトランジションで実際に重なる秒数 `{leadInSec, trailOutSec}` を返す。各クリップに `colorCorrection`（28 項目の色補正値）と `lut`（`{filePath, intensity}`）、各トラックに `name` / `color`（`#rrggbb`、未設定は空文字）も返る（いずれも既存フィールドと `required` は不変）。Wave 13 から、接続中のクリップには `anchorUid` / `anchorOffsetSec` も返る (接続の無いクリップは従来どおり)。Wave 17 から、各クリップに任意の `autoOrientToCamera` も返る。Wave 18 から、3D レイヤーのクリップに任意の `worldX` / `worldY` (0 のときは省略) も返る | なし |
| `get_frame` | 指定時刻の合成フレームを PNG で返す（既定 640px 以下・1MB 以内） | なし |
| `get_captions` | 字幕を読み取る | なし |
| `get_export_status` | `export_video` ジョブの状態・進捗を返す | なし |
| `compare_project` | `filePath` の保存済み `.veditor` と現在のタイムラインを構造比較し、`{ok, changes:[{type, path, before, after}], summary:{added, removed, moved, trimmed, changed}}` を返す（読み取り専用）。`type` は `Added` / `Removed` / `Moved` / `Trimmed` / `PropertyChanged` / `EffectsChanged` / `TransitionChanged` / `TrackFlagChanged`。数値の微小差（eps 以内）は同一とみなす | なし |
| `list_commands` | メニュー直下のお気に入り登録可能なアクションを一覧する（サブメニュー内の項目は含まない）。ID は `<メニューキー>.<メニュー内の通し番号>`（例: `file.11`, `tools.41`）で、表示文言の変更では変わらないが、メニューの途中にアクションが追加されると後続の番号がずれる（位置依存）ため、実行前に `list_commands` で id を確認する。`query` 省略時は全件（約 230 件・JSON で約 60KB）を返すので通常は `query` で id / 表示名 / メニュー名を部分一致フィルタする。各項目に `risk`（safe / blocking / quit）と `enabled` を返す | なし |
| `run_command` | `list_commands` のアクションを ID で実行する（`allowBlocking` は既定 false。応答の `undoRecorded` で Ctrl+Z / `undo` の対象になったか確認できる） | アクション依存（MCP 側では追加しない） |
| `export_video` | タイムラインを動画へ非同期で書き出し、`jobId` を返す。音声はトリム・分割・並べ替え・音量・ミュートを反映したタイムラインのミックスを ffmpeg で作ってから多重化する（`audioCodec` / `audioBitrate` 省略時は aac / 192 kbps）。`rateControl`（`bitrate` / `crf`、既定 bitrate）と `crf`（-1 = 未指定、通常 0..51、AV1 は 0..63）で品質ベースのレート制御を選べる（CRF 指定時にハードウェア AV1 が使えない環境ではソフトウェア AV1 へフォールバック）。`audioOnly: true` は音声だけを `outputPath` の拡張子（m4a / wav / mp3）に合わせたコーデックで同期書き出しし、`jobId` の代わりに `{ok, outputPath, warnings}` を返す（映像系の引数は無視して `warnings` に列挙）。Wave 10 から `autoLoudness`（boolean）/ `targetLufs`（number、-70..-1）で自動ラウドネス正規化を指定でき、省略時は `preset` の設定に従う（下の説明を参照。挙動変更） | なし |
| `import_media` | ダイアログなしで素材を指定トラックへ取り込む（`kind` 既定 `auto`: 映像があれば V/A の組、無いファイル（BGM・ナレーション）は音声トラックだけ。`video` / `audio` で片側だけ。開けないファイルはエラー）。ロック中のトラックを指定するとエラー「ロック中のトラックには配置できません」、自動配置はロック中のトラックを飛ばす (Wave 14。US-1306) | あり |
| `save_project` | プロジェクトを指定パスへ保存する（ダイアログなし。拡張子は GUI と同じ `.veditor` を推奨） | なし |
| `open_project` | 指定パスのプロジェクトを読み込む (未保存確認なし。MCP 経由は従来どおり確認を出さず、事前に `get_project_info` の `hasUnsavedChanges` を読めます) | なし |
| `select_clip` | 指定クリップを選択する（`kind` / `trackIndex` 省略時は video / 0） | なし |
| `clear_selection` | 選択をすべて解除する | なし |
| `split_clip` | クリップを分割する。接続先のクリップを分割すると、接続中の各クリップは位置を変えずに左右どちらかの片に付け替えられる (Wave 13) | あり |
| `delete_clip` | クリップを削除する。主ストーリーラインの接続先 (V1) を削除すると、接続クリップも連動して削除される (Wave 13。ロック中のトラックの接続クリップと、削除される区間の外にはみ出した接続クリップは削除せず接続を解除して警告) | あり |
| `connect_clip` | 指定クリップ (と linkGroup が同じクリップ) を V1 のクリップ (`anchorClipIndex`。`anchorTrackIndex` は 0 のみ) に接続する。接続したクリップは接続先の移動・トリム・速度変更に追従する。`get_timeline` の各クリップに接続中は `anchorUid` / `anchorOffsetSec` が付く。応答は `{ok, anchorUid, anchorOffsetSec, warnings}` | あり |
| `disconnect_clip` | 指定クリップ (と linkGroup が同じクリップ) の V1 への接続を解除する (位置は変わらない)。接続されていないクリップはエラー。応答は `{ok, warnings}` | あり |
| `move_clip` | クリップを移動する（`newTrackIndex` で別トラックへ。既定プロジェクトは V1/A1 の 1 段なので、先に `run_command` の「ビデオトラックを追加」を実行する。存在しないトラックを指定するとエラー文でそのコマンド id を案内する。V1 のクリップに接続クリップがあるときは、接続クリップも一緒に動く (Wave 13)） | あり |
| `set_clip_property` | クリップのプロパティ（volume / opacity / speed / pan / videoScale / reversed / autoOrient / autoOrientToCamera / is3DLayer / worldX / worldY）を変更する。`volume` は 0..4 (Wave 19 から。従来は 0..2)。`speed` と `reversed` はリンクした音声クリップにも同時に適用される。`autoOrient`（boolean）はモーションパスの進行方向へクリップを自動回転させる（`get_timeline` の各クリップに `autoOrient` が返る）。`autoOrientToCamera`（boolean、映像クリップのみ）は 3D レイヤーをプロジェクトのカメラへ向ける（`is3DLayer` が有効で、カメラが trueProjection のときだけ効く。`autoOrient` のパス進行方向の回転とは別機能で、`get_timeline` の各クリップに任意項目 `autoOrientToCamera` が返る）。`is3DLayer`（boolean、映像クリップのみ）は 3D レイヤーの ON / OFF で、false にすると positionZ / rotationX / rotationY / rotationZ は 0 に消える（Ctrl+Z / `undo` で戻る）。応答には変更後の `is3DLayer` も含まれる。`worldX` / `worldY` (number、±10000、映像クリップのみ) は 3D レイヤーの射影前のワールド X / Y (キャンバス px) で、プロジェクトカメラ (trueProjection) のときだけ効き、`is3DLayer` が false のクリップは拒否する (Wave 18。`get_timeline` の各クリップに 0 以外のとき `worldX` / `worldY` が返る。1 回の set は undo 1 段)。音声クリップとロック中のトラックはエラー | あり |
| `set_clip_wiggle` | `trackIndex` / `clipIndex` の映像クリップへ wiggle（揺れ）を設定する。`wiggle` は `{positionFrequency, positionAmplitude:{x,y}, rotationFrequency, rotationAmplitudeDeg, scaleFrequency, scaleAmplitude, seed, octaves, enabled}` で、省略したキーは既定値に戻る（全置換）。未知のキーはエラー、`octaves` は 1..6 に丸める。応答は `{ok, wiggle}`。音声クリップとロック中のトラックはエラー | あり |
| `set_clip_expression` | 映像クリップの `propPath`（`transform.position.x` など式を付けられる正規パス）に式 `code` を設定する。`propPath` が未知ならエラー、`code` が空文字・空白だけならそのプロパティの式を解除する。応答は `{ok, propPath, cleared, expressions}`。音声クリップとロック中のトラックはエラー | あり |
| `get_clip_dynamics` | 映像クリップの `{is3DLayer, autoOrientToCamera, wiggle, expressions}` を返す（読み取り専用。`expressions` は propPath から式コードへの対応）。音声クリップはエラー | なし |
| `trim_clip` | edge=in は開始位置を保ったまま timeSec 時点の内容を新しい先頭にし、以降が (timeSec−開始) だけ左へ詰まる（RippleIn）。edge=out は末尾を timeSec にし後続が詰まる（RippleOut）。kind は video のみだが、同じ linkGroup の音声クリップも同じ量だけトリムされる（ripple 既定 true） | あり |
| `set_transition` | `kind` 既定 `video`: V1 のクリップにトランジションを設定する（FadeIn は先頭、その他は末尾、None で解除）。`type` には `MorphCut`（オプティカルフローで A/B を変形しながらつなぐモーフカット）も指定できる。ビデオトランジションはプレビューだけでなく書き出しにも反映される。`kind:"audio"` では指定音声トラック（`trackIndex`）のクリップにコンスタントパワーの音声トランジションを設定する。音声で使える `type` は `CrossDissolve`（隣接クリップとのクロスフェード）/ `FadeIn` / `FadeOut` のみで、None を含む他の type はエラー。`durationSec` は 0.1..5.0（既定 0.5）。音声側の変更は映像へミラーしない。`alignment`（`Center` / `Start` / `End`、既定 Center）と `easing`（`Linear` / `EaseIn` / `EaseOut` / `EaseInOut`、既定 Linear）は映像・音声どちらでも指定できる。`softness`（0..1）/ `borderWidth`（0..50 px）/ `borderColor`（`#RRGGBB`）はワイプ・バーンドア・アイリス・クロックワイプ系だけに効き、他の type では無視して `warning` を返す | あり |
| `add_text_overlay` | V1 にテキスト／テロップを追加する（時刻は秒、位置は 0..1。区間と重なる全クリップに付くのでクリップ境界をまたいでも表示される） | あり |
| `add_caption` | 字幕エディタの一覧に 1 件追加する（タイムラインへは `apply_captions` で反映） | なし（Ctrl+Z 対象外） |
| `apply_captions` | 字幕エディタの字幕を V1 の 1 語字幕オーバーレイとしてタイムラインへ適用する（既存の生成済み 1 語字幕は置き換え） | あり（タイムライン側のみ。字幕エディタの一覧は戻らない） |
| `remove_caption` | 字幕エディタの一覧から `index`（`get_captions` の `captions[].index`）の字幕を 1 件削除する | なし（Ctrl+Z 対象外） |
| `clear_captions` | 字幕エディタの一覧を空にする | なし（Ctrl+Z 対象外） |
| `set_playhead` | 再生ヘッドを移動する | なし |
| `undo` | 直前の編集を元に戻す | なし |
| `redo` | 元に戻した編集をやり直す | なし |
| `set_track_locked` | 指定トラックの編集ロックを設定する。ロック中は `split_clip` / `delete_clip` / `move_clip` などのクリップ編集を拒否する | あり (ロック変更は 1 回。Wave 21 で変更。US-2106) |
| `set_track_property` | 指定トラック (`kind` / `trackIndex` 必須) の `name`(空文字で既定に戻す)/ `color`(`#RRGGBB`、空文字で解除)/ `muted` / `solo` / `hidden` を設定する。応答は `{ok, track:{index, name, color, locked, muted, solo, hidden}, undoRecorded}` | 名前・色はまとめて 1 回 (`undoRecorded`)。muted / solo / hidden も同じ呼び出しで 1 回 (Wave 21 で変更。「トラック設定 (MCP)」。フラグだけの変更でも `undoRecorded` は true) |
| `set_clip_label` | クリップのラベルカラーを設定する（`none` / `red` / `orange` / `yellow` / `green` / `cyan` / `blue` / `purple` / `pink`）。`kind` / `trackIndex` 省略時は video / 0 | あり |
| `set_project_option` | プロジェクト全体の設定を変更する。現在は `option=timecodeBurnIn` のみ受け付け、プレビューと以後の書き出しへ即時反映する。成功した呼び出しは 1 回の undo 点 (「タイムコード焼き込み (MCP)」) になる | undo 点「タイムコード焼き込み (MCP)」を積む (Ctrl+Z で戻せて、保存点まで戻せば未保存が消える)。Wave 21 までは undo の対象外で、明示的に未保存にしていた |
| `dynamic_zoom` | 指定動画クリップへダイナミックズームを適用し、位置とスケールに開始・終了キーフレームを生成する。`preset`（zoomIn / zoomOut / panLeft / panRight / panUp / panDown）か `start` / `end`（cx / cy / w の正規化座標）のどちらか一方を指定する（両方指定はエラー）。枠は常にキャンバスのアスペクト比に固定され、`h` を指定しても無視して warning を返す | あり |
| `match_frame` | 再生ヘッド位置（または `timeSec`）の動画クリップを、speed・逆再生・リマップを反映したソース時刻でソースモニターに開く | なし |
| `replace_clip` | 指定クリップの素材を `filePath` のメディアへ置き換える。位置・inPoint・長さを可能な限り維持し、同じ linkGroup の音声も新素材に音声があれば置き換える。新素材が短い場合は warning を返す | あり |
| `render_in_place` | 指定した映像クリップ (`trackIndex` / `clipIndex`、`kind` は `video` のみ)の効果・変形を新規メディアへ焼き込み、そのクリップを差し替える (`codec` は `h264` / `prores`、`handlesSec` 0..5 で前後の余白秒)。同じ linkGroup の音声クリップも同時に焼き込む。応答は `{ok, outputPath, replaced, linkedAudioReplaced}`。重ね合わせトランジション付き・クロマキー付きのクリップは拒否する。Wave 10: roto を持つクリップは `codec` にかかわらずアルファ付き ProRes 4444 (.mov) で焼き込み、元クリップの roto は外れる (undo で戻る。Wave 12 からは `decompose_render_in_place` でも戻る)。Wave 18: ブラシを持つクリップも `codec` にかかわらずアルファ付き ProRes 4444 (.mov) で焼き込み、差し替えクリップにブラシは残らない (`decompose_render_in_place` / undo で戻る。RenderInPlace.cpp:474-477) | あり (映像・音声まとめて 1 回) |
| `decompose_render_in_place` | `render_in_place` で差し替えたクリップ (`trackIndex` / `clipIndex`)を効果・変形つきの元のクリップに戻す (リンク音声も同時)。Wave 10: render_in_place で外れた roto は undo で戻る。Wave 12 からは分解でも元の roto が復元される (1 undo) | あり |
| `set_color_correction` | 映像クリップ（`clipIndex` 必須、`kind` / `trackIndex` 省略時は video / 0）の色補正を `values` で部分更新する（brightness / contrast / saturation / temperature / tint / highlights / shadows は -100..100、hue は -180..180、gamma は 0.1..3、exposure は -3..3、liftR/G/B と gainR/G/B は -2..2、gammaR/G/B は log2 で -6.64..4、logShadow/Mid/High の R/G/B は -1..1）。`reset: true` は既定値へ戻してから `values` を適用する。不正な項目があれば何も変えずにエラー。`hueSatWarp` は無視して `warning` を返す。応答は `{ok, colorCorrection, warning?}` | あり（1 回） |
| `apply_lut` | 映像クリップに `.cube` などの LUT ファイル（`filePath`、存在しないとエラー）を `intensity`（0..1、既定 1）で適用する。`filePath` を空文字にすると解除。応答は `{ok, lut:{filePath, intensity}}` | あり（適用・解除それぞれ 1 回。同じ値の再設定は積まない） |
| `relink_media` | 見つからないメディア / LUT のパスを `mapping`（`[{from, to}]`、1 件以上）で一括再リンクする。`to` が全て実在するファイルのときだけ変更し、リンクした映像・音声、パーティクル設定やオーバーレイの参照、ネストしたシーケンスまで 1 回の Undo で更新する。存在しないファイルを指定すると「ファイルが見つかりません」のエラーで何も変更しない。応答は `{"ok":true,"relinked":N}` | あり |
| `music_remix` | 音声クリップ（`kind` は `audio` のみ）をビート境界のセグメントで再構成し、`targetSec`（0 より大きく 86400 以下）の尺へ自動調整する。継ぎ目にはコンスタントパワーのクロスフェードが付く。ビートが 2 個未満の素材は変更せずエラー。応答に `resultDuration` と `segmentCount` を返す | あり |
| `dialogue_level` | 音声クリップ（`kind` は `audio` のみ）の短時間ラウドネスを解析し、会話音量を `targetLufs`（既定 -18）へ平準化する音量エンベロープを生成する。応答に `pointCount` / `measuredLufsMin` / `measuredLufsMax` を返す | あり |
| `get_sequences` | プロジェクト内の全シーケンスを列挙する（`{ok, sequences:[{id, name, active}]}`）。引数なし | なし |
| `set_active_sequence` | `id` のシーケンスへ切り替える。存在しない `id` はエラー | なし (Ctrl+Z 対象外。Wave 21 から、切り替えるとプロジェクトが未保存になる。MainWindow::onActiveSequenceChanged が markProjectDirty を呼ぶ) |
| `add_track` | `kind`（`video` / `audio`）のトラックを末尾に追加する | あり（1 回） |
| `remove_track` | `kind` / `trackIndex`（0 始まり）のトラックを削除する。載っているクリップも消え、トラックマット / 親子付け / 調整レイヤー / ミキサー / バス送りの参照も付け替わる。最後の 1 本とロック中は拒否 | あり（1 回で本数も中身も復元） |
| `move_track` | `kind` / `trackIndex` のトラックを `newTrackIndex` へ移動する。範囲外はエラー | あり（1 回） |
| `set_clip_enabled` | 映像・音声クリップの有効状態を `enabled` で切り替える。Null Object は対象外 | あり |
| `group_clips` | 別々のトラックのクリップをグループ化する。`clips`（`{kind, trackIndex, clipIndex}` の配列、2 件以上）を指定する。応答は `{ok, linkGroup, undoRecorded}` | あり |
| `ungroup_clips` | 指定クリップのグループを解除する。`clips`（配列、1 件以上） | あり |
| `import_edl` | `filePath` の CMX3600 EDL をプロジェクトの FPS で新規シーケンスへ読み込む。未解決素材はオフラインになる。応答は `{ok, activeId, resolvedFiles, unresolvedFiles, warnings}` | あり（1 回） |
| `import_fcpxml` | `filePath` の FCPXML の spine 直下 asset-clip と、アンカーの子要素の接続クリップを lane に取り込み、新規シーケンスへ読み込む。lane は 0 を先頭に番号の絶対値が小さい順に並べ、飛び番を詰めて 1 lane 1 トラックで取り込む (トラック数の上限なし。Wave 13)。音声専用 asset-clip は音声トラックに置く。gap の子の接続クリップと親より前に始まる接続クリップ (J カット。0 秒より前に全体が出るものは「クリップの値が不正です (接続位置): …」で読み飛ばし、一部だけ出るものは「接続クリップをタイムライン 0 で切り詰めました: …」の警告で切り詰める) も取り込み、接続クリップを持つ親の時刻範囲が不正 (duration が 0、または offset / start の計算が不正) な場合は、その親とその接続クリップを警告付きで読み飛ばす。asset-clip が 0 本の spine は空のシーケンス + 警告。FCPXML では <asset> に duration があれば素材の全長を保持する (asset の start が 0 でなくても同じ。無ければ使用範囲まで)。Wave 13 から transition は前後のクリップの両縁のクロスディゾルブ (先頭・末尾はフェード)、複合クリップ (ref-clip) はネストシーケンス、マルチカム (mc-clip) は有効アングルに平坦化、clip / sync-clip は子を平坦化して取り込み、接続クリップは主ストーリーラインへの接続 (anchorUid / anchorOffsetSec) として取り込む (transition の時刻配置と mc-clip の属性は実機未確認)。それ以外の要素は読み飛ばして警告に積む。未解決素材はオフラインになる (Wave 21 から、要素の入れ子が 128 段を超えると「FCPXML の入れ子が深すぎます (上限 128 段)」で失敗し、UNC の素材はオフライン素材の placeholder になる。UNC は NAS をドライブ文字に割り当ててから FCPXML を書き出し直す)。応答は `{ok, activeId, resolvedFiles, unresolvedFiles, sequences, warnings}` (`sequences` は取り込んだ入れ子シーケンスの ID) | あり (1 回) |

`export_video` には書き出しプリセット名を渡す `preset`（組み込み → ユーザープリセットの順に解決。他の引数を併記するとそちらが優先）と、ProRes 4444 / 4444 XQ または VP9（yuva420p）でアルファを保持する `keepAlpha` / `proresProfile` があります（`keepAlpha` は `videoCodec` が `prores` かつ `proresProfile` が 4 または 5、または `videoCodec` が VP9 系のときだけ受理）。`metadata`（`title` / `author` / `copyright` / `comment` の各文字列、いずれも省略可）を指定すると、非空の項目だけが書き出しファイルへメタデータとして埋め込まれます。連番静止画書き出し・字幕の mov_text 埋め込みは書き出しダイアログの機能で、`export_video` の引数には含まれず、MCP 経由の書き出しには適用されません。

Wave 10 から `export_video` は自動ラウドネス正規化の任意引数 `autoLoudness`(boolean)と `targetLufs`(number、-70..-1、LUFS)を受け付けます (ツールの追加はなく、`outputSchema` / `required` も変わりません)。解決順は「明示した引数 > `preset` で指定したプリセットの値 > OFF(`targetLufs` は -14)」です。**挙動変更: `autoLoudness` を省略したときは指定プリセットの `autoLoudness` / `targetLufs` に従います。自動ラウドネスが ON のユーザープリセットを `preset=` で使っている既存の MCP 呼び出しは、引数を足さなくても書き出しの音量が正規化されるようになり、従来と出力音量が変わります。従来どおりにするには `autoLoudness=false` を明示してください。** 引数を省略し、プリセットも無い (または OFF のプリセット)ときは従来と同じです。`targetLufs` だけを指定して解決後の `autoLoudness` が OFF のときは、値の検証だけを行い正規化はしません。`autoLoudness=true` の明示と `audioOnly=true` の併用はエラーです。`audioOnly=true` は、ON のプリセットを指定して引数を省略した場合も自動ラウドネスを行いません (Wave 10 の挙動変更。従来はプリセットの ON に従って測定していました。GUI の音声のみ書き出しは変わりません)。測定は Wave 12 から GUI スレッドの外で実行され、`autoLoudness=true` の準備中も `get_export_status` は応答します (status は `queued`。`autoLoudness=false` の経路は従来どおり同期です)。測定に失敗した (無音・音声なしなど)場合は正規化をスキップして 0 dB のゲインで書き出しを続け、ジョブは完了します。ジョブが `failed` になるのは、音声ミックスを作れない・変換できないときだけです。`audioBitrate`(kbps、既定 192)は、192 以外のとき書き出し前に作る音声ミックス (AAC)のビットレートにも反映されます。なお RenderInPlace とレンダーキューダイアログからの手動追加には、自動ラウドネスは適用しません (設計)。

MCP サーバの自己テストは `--selftest=mcp` または `VEDITOR_MCP_SELFTEST=1` で実行できます (実装: `src/selftests/mcp_selftest.cpp`、ゲート G1..G208。ツール数は 61。Wave 22 は G208 を足しました (タイムコード焼き込みの undo。US-2210)。Wave 21 は G207 を足しました (MCP 編集の undo)。US-2107)。Wave 19 は MCP ツールを 4 本追加しました (`get_clip_text3d` / `set_clip_text3d` / `get_clip_brush` / `set_clip_brush`、ツール数 61。`set_clip_property` の `volume` の範囲は 0..4 になり、既存ツールの `required` は不変。selftest の拡張は G201..G206 です。US-1911 / US-1901)。Wave 18 は MCP ツールを足さず (57 ツール)、`set_clip_property` に `worldX` / `worldY` (±10000、3D レイヤーのみ、プロジェクトカメラ (trueProjection) でのみ効く) を足し、`get_timeline` の各クリップに任意の `worldX` / `worldY` (0 のときは返さない) を返します (既存ツールの `required` は不変。selftest の拡張は G200 です。US-1815)。Wave 17 は MCP ツールを 3 本追加しました (`set_clip_wiggle` / `set_clip_expression` / `get_clip_dynamics`、ツール数 57)。`set_clip_property` に `autoOrientToCamera` / `is3DLayer` を足し、`get_timeline` の各クリップに任意の `autoOrientToCamera` を返します (既存ツールの `required` は不変)。selftest の拡張は G195..G199 です。Wave 13 は MCP ツールを 2 本追加しました (`connect_clip` / `disconnect_clip`、ツール数 54)。selftest の拡張は G190..G192 です。Wave 14 は MCP ツールを追加せず (ツール数 54)、`import_media` のロックの G193 と、V1 にクリップが無い書き出しの G194 を足しました。Wave 12 も MCP ツールの追加はなく (ツール数 52)、`export_video` の入力スキーマ・説明文・引数 (`autoLoudness` / `targetLufs`) と省略時の規則は変わりません。selftest の拡張は G189 (autoLoudness=true の準備中でも get_export_status が応答する) と G188-emptyV1 の期待値の反転 (V1 が空で上位に映像があるとき無音または混ざった音声トラックが付く) だけです。Wave 8 では MCP ツールの追加はありません (ツール数 52 / ゲート G1..G177 のまま)。Wave 10 でも MCP ツールの追加はなく (ツール数 52)、`export_video` の任意引数 `autoLoudness` / `targetLufs` の追加と、selftest の拡張 (G178..G187) だけです。Wave 11 の変更に MCP ツールの追加はなく (ツール数 52)、既存ツールの入力スキーマ・説明文も変わりません。selftest の拡張は G188 (自動ラウドネス ON で音声ミックスの作成に失敗したとき export_video のジョブを拒否する) と、G182 への音声シーケンスが空のプロジェクトのサブケース (無音ミックス 1 回) の追加です。

Wave 19 で追加した MCP ツール 4 本 (ツール数 61。表の見方は上の MCP ツール表と同じ。引数の `required` は `clipIndex` と、set の `text3d` / `brush` だけです):

| 名前 | 何をするか | Undo |
|---|---|---|
| `get_clip_text3d` | 映像クリップの 3D テキスト設定を `{text3d, present}` で返す（読み取り専用。未設定なら `text3d` は `{}` で `present=false`）。`clipIndex` が必須で、`kind` は video のみ、`trackIndex` は既定 0。音声クリップはエラー (Wave 19) | なし |
| `set_clip_text3d` | 映像クリップの 3D テキスト設定を全置換する。`clipIndex` と `text3d` が必須。`text3d` は Text3DLayer の JSON で、`{}` で解除。64 KiB 超・未知のトップレベルキーは拒否。`extrudeBevelSegments` は整数 0..8、`extrudeDepth` は 0..5、`extrudeBevelDepth` / `extrudeBevelWidth` は 0..1 の範囲外と、有効なベベル (段数 > 0 かつ ベベル深さ > 0 かつ 2 x ベベル深さ - 押し出し深さが正) があるときは、ベベルの段数が 40000 超、または文字数との積が 1000000 超になる設定と、その場合の extrudeDepth 0 を丸めずに拒否 (積の検査は MCP だけ。条件の全体は下の set_clip_text3d の項を参照)。押し出しメッシュを作る入口 (buildExtrudedMesh) は Wave 20 から、範囲を丸め、段数が 40000 超ならベベル無し、頂点が 200 万を超える場合は (Wave 23 から) 段数を 1 ずつ減らして入る最大の段数で描き、1 でも入らなければベベル無しで描きます (拒否はしません)。正規化後が保存値と等しければ `changed=false`。応答は `{ok, changed, text3d, present}`。ロック中のトラックと音声クリップはエラー (Wave 19) | あり |
| `get_clip_brush` | 映像クリップのブラシアニメ設定を `{brush, present}` で返す（読み取り専用。未設定なら `brush` は `{}` で `present=false`）。`clipIndex` が必須。音声クリップはエラー (Wave 19) | なし |
| `set_clip_brush` | 映像クリップのブラシアニメを全置換し、描画に使う `brush_progress` のキーフレームも置く。`clipIndex` と `brush` が必須で、`brush` はオブジェクトか `null`（`null` / `{}` で解除し `brush_progress` も消す。配列・文字列・数値・真偽値は拒否）。`fontSize` / `progress` は受理して無視する。`revealDurationSec`（任意、0.001 以上）を渡したときだけ `brush_progress` を {0:0, D:1} に置き換え、省略時は既存の reveal を保つ（track が無いか空のときだけ {0:1}）。`revealDurationSec` と解除の組は拒否。応答は `{ok, changed, brush, present}`。undo 1 段。ロック中のトラックと音声クリップはエラー (Wave 19) | あり |

ゲートを持つ selftest（`GateTally` を使うもの）は、最後に `N PASS, M FAIL, K SKIP` の 3 語書式のサマリ行を標準エラー出力へ出します。`SKIP` は環境依存で検証できなかったゲート（エンコーダ無し、Debug ビルドなど）で、未検証を意味します（終了コードは FAIL の数なので、SKIP だけなら 0 になります）。`VEDITOR_SELFTEST_TIMEOUT_SEC`（秒、既定 900、0 で無効）を超えると `summary: TIMEOUT after <N>s (selftest=<name>)` を出して終了コード 124 で打ち切られます。`--selftest=all` の対象は `VEDITOR_ALL_SELFTEST_FILTER`（カンマ区切り）で絞れ、未知または空の項目は終了コード 2 になります。MCP サーバの待受ポートは `VEDITOR_MCP_PORT` で指定でき、使い切ると警告が出ます。

---

## Supported Formats

| Codec | Decode | Encode |
|-------|--------|--------|
| H.264 (x264) | Yes | Yes |
| H.265 (HEVC) | Yes | Yes |
| AV1 | Yes | Yes (SVT-AV1) |
| ProRes | Yes | Yes |
| VP9 | Yes | Yes |

| Container | Support |
|-----------|---------|
| MP4 | Yes |
| MKV | Yes |
| MOV | Yes |
| WebM | Yes |
| FLV | Yes |

---

## Platforms

| Platform | Status |
|----------|--------|
| **Windows** | Primary |
| **macOS** | Supported |
| **Linux** | Supported |

---

## Build

### Prerequisites

- CMake 3.20+
- C++17 compiler (MSVC 2019+, GCC 11+, Clang 14+)
- Qt6 (Widgets, Gui, Multimedia, MultimediaWidgets, OpenGL, OpenGLWidgets, Network)
- FFmpeg 5+ (libavformat, libavcodec, libavutil, libswscale, libswresample, libavfilter)
- pkg-config
- Python 3.8+ (optional, for scripting extension)

### Windows (One-Click Setup)

`setup.bat` が必要なツールを **すべて自動でインストール** します。手動での事前準備は不要です。

```bash
# GitHub から取得（git clone または ZIP ダウンロード）
git clone https://github.com/machaniconico/v-simple-editor.git
cd v-simple-editor

# 右クリック → 「管理者として実行」で setup.bat を起動
setup.bat
```

> **Note:** 自動インストールには **管理者権限** が必要です。`setup.bat` を右クリック →「管理者として実行」してください。winget (Windows 10 1809+ / 11 に標準搭載) を使って不足ツールを自動導入します。

`setup.bat` が行うこと：
- **Git** の自動インストール（未インストールの場合）
- **CMake** の自動インストール（未インストールの場合）
- **Visual Studio 2022 Build Tools** + C++ ワークロードの自動インストール（未インストールの場合）
- **vcpkg** の自動インストール（C:\vcpkg）
- **Qt6, FFmpeg, pkgconf** のインストール（初回は30-60分）
- CMake configure & Release ビルド
- DLL 配置 & FFmpeg CLI ツールのコピー
- **Python** のインストール（任意 — スクリプト拡張機能用）
- **Whisper** のインストール（任意 — AI字幕生成用）
- 完了後にアプリを起動するか確認

手動でビルドする場合：
```bash
cmake -B build -S . -DCMAKE_TOOLCHAIN_FILE=C:/vcpkg/scripts/buildsystems/vcpkg.cmake
cmake --build build --config Release
```

### macOS (Homebrew)

```bash
brew install cmake qt@6 ffmpeg pkg-config python@3

cmake -B build -S .
cmake --build build
```

### Linux (apt)

```bash
sudo apt install cmake g++ pkg-config \
    qt6-base-dev qt6-multimedia-dev libqt6opengl6-dev \
    libavformat-dev libavcodec-dev libavutil-dev \
    libswscale-dev libswresample-dev libavfilter-dev \
    python3-dev

cmake -B build -S .
cmake --build build
```

---

## Keyboard Shortcuts

| Action | Shortcut |
|--------|----------|
| New Project | `Ctrl+N` |
| Open File | `Ctrl+O` |
| Save Project | `Ctrl+S` |
| Export | `Ctrl+E` |
| Undo / Redo | `Ctrl+Z` / `Ctrl+Shift+Z` |
| Copy / Paste | `Ctrl+C` / `Ctrl+V` |
| Duplicate / Select All | `Ctrl+D` / `Ctrl+A` |
| Blade All Tracks at Playhead | `Ctrl+Shift+K` |
| Go to Timecode | `Ctrl+Shift+J` |
| Nudge 1 / 10 frames | `Alt+←/→` / `Alt+Shift+←/→` |
| Split at Playhead | `S` |
| Delete / Ripple Delete | `Del` / `Shift+Del` |
| Toggle Snap | `N` |
| Zoom In / Out | `Ctrl+=` / `Ctrl+-` |
| Play / Pause | `K` |
| Reverse / Forward | `J` / `L` |
| Mark In / Out | `I` / `O` |
| Add Text | `T` |
| Toggle Mute | `M` |
| Add Marker | `Ctrl+M` |
| Color Correction | `Ctrl+G` |
| Keyframes | `Ctrl+K` |
| Render Queue | `Ctrl+Shift+R` |
| Resource Guide | `F1` |

All shortcuts are customizable via Edit > Keyboard Shortcuts.

---

## Testing

Selftests are wired into the executable itself, dispatched via a single
`kArgvSelftests[]` table in `src/selftests/SelftestRegistry.cpp` (SSOT, 288 entries, one of them `planar-preset` under `#ifdef HAVE_PLANARTRACKER_PRESET`; `--selftest=help` prints 289 because it also lists `credential-store`, which is handled in `src/main.cpp`). Four entry
points cover the routing matrix:

```bash
# 1. enumerate (compact, one line each + env name)
./build_win/Release/v-simple-editor.exe --selftest=list

# 2. detailed help (per-entry description + env name + usage header)
./build_win/Release/v-simple-editor.exe --selftest=help

# 3. run a single selftest
./build_win/Release/v-simple-editor.exe --selftest=tracker-preset
./build_win/Release/v-simple-editor.exe --selftest=parity
./build_win/Release/v-simple-editor.exe --selftest=trackmatte-parity

# 4. CI-friendly full sweep (runs every entry; exit code = failed count)
./build_win/Release/v-simple-editor.exe --selftest=all
```

Each `--selftest=<name>` also has a parallel env-gate (`VEDITOR_<NAME>_SELFTEST=1`)
that runs the same function — useful for legacy CI / dev setups that already
script env vars:

```bash
VEDITOR_TRACKER_PRESET_SELFTEST=1 ./build_win/Release/v-simple-editor.exe
VEDITOR_ALL_SELFTEST=1 ./build_win/Release/v-simple-editor.exe   # full sweep
```

Typos / stale selftest names exit 2 with a friendly stderr message instead
of silently launching the GUI:

```bash
$ ./build_win/Release/v-simple-editor.exe --selftest=unknown-foo
[ERROR] unknown selftest: --selftest=unknown-foo
Run with --selftest=list to see available selftests.
$ echo $?
2
```

Since Wave 9 (US-800) every selftest that uses `GateTally` is cross-checked against the
`(N gates)` figure in its registry description: a mismatch prints
`FAIL gate-count: declared N, ran M (selftest=<name>)` and exits non-zero, and the
`--selftest=all` sweep ends with a `gate-count summary: verified V, mismatch W, unverified U,
no-declaration D` line. New in Wave 9: `--selftest=parent-gate` (7 gates; the shared
`tlrender::parentLayerAt` rule) and `gate-count-probe` (internal helper for the gate-tally
selftest, 2 gates, not meant to be run on its own). Gate counts for other selftests are in
the registry descriptions (`grep -oE '\([0-9]+ gates\)' src/selftests/SelftestRegistry.cpp`).

Since Wave 21 `scripts/selftest_offscreen.ps1` runs every suite alone under `QT_QPA_PLATFORM=offscreen` and prints a table (suite, exit code, PASS / FAIL / SKIP lines, seconds; a line is counted when it starts with PASS / FAIL / SKIP after any number of bracketed prefixes such as `[INFO] [x] ` (since Wave 22, US-2212; in Wave 21 only lines that started with the word itself were counted, so a suite that prints `[INFO] [x] PASS` showed 0), and the 269-PASS classification comes from the exit code and each suite's summary, not from this column; reference only, not an acceptance result): `--selftest=all` could not be used there in Wave 21 because `clip-lut` aborted on a GL texture without a context (since Wave 22 `clip-lut` skips gate 10 without a GL context; the table stays a reference only). Parameters: `-ExePath` (default `build\Release\v-simple-editor.exe`), `-OutDir` (default `.omc\state\offscreen`), `-Filter` (comma-separated suite names; empty runs every plain suite), `-TimeoutSec` (10-86400, default 300) and `-McpPort` (a value above 0 is set as `VEDITOR_MCP_PORT`). `VEDITOR_OTIO_SELFTEST_KEEP=<dir>` (unset or empty keeps nothing) makes `--selftest=otio-export` keep its three temporary `.otio` files in `<dir>` (created if missing; a failed write prints one `[INFO]` line on stderr, no gate) for `scripts/otio_validate.py <dir>` (a folder or a `*.otio` pattern is expanded by the script, because PowerShell does not expand `*` for native commands).

Adding a new selftest = one line in `kArgvSelftests[]`: argv-switch name +
`VEDITOR_<NAME>_SELFTEST` env var + function pointer + QApplication-required
flag + 1-line description. Both argv-switch and env-gate routing are wired
automatically.

---

## Continuous Integration

`.github/workflows/selftest.yml` — a Windows MSVC smoke workflow on GitHub
Actions. Currently `workflow_dispatch` (manual trigger only); auto trigger
on push / pull_request gets enabled once the first green run pins the
vcpkg + Qt provisioning costs.

Steps (build + light smoke, ~15-30 min on a fresh runner):

1. checkout
2. MSVC x64 dev env
3. vcpkg install ffmpeg:x64-windows
4. Qt 6.7.0 install (qtmultimedia / qtsvg / qtimageformats)
5. cmake configure + Release build
6. smoke: `--selftest=list` / `--selftest=tracker-preset` / `--selftest=hdr-routing`
7. guard: `--selftest=unknown-foo` exits 2

Heavy entries (`--selftest=all` sweep with parity / e2e / libavcore-encode)
need real footage assets and stronger DLL surface than the runner ships;
a separate workflow will follow.

---

## Architecture — SSOT modules

A few critical SSOTs (single source of truth) keep preview and export
byte-equivalent and the selftest dispatch coherent:

| SSOT | Location | Purpose |
|---|---|---|
| `tlrender::renderFrameAt` | `src/tlrender/` | Timeline → QImage rendering, every export path goes through here |
| `trackmatte::composite` | `src/trackmatte/` | Track matte (4 types) compositing, premul ARGB32 + QPainter SourceOver, byte-equivalent to matte-free path |
| `clipgeom` | `src/clipgeom.h/cpp` | Clip geometry (scale/translate/rotation) anchored at layer center |
| `libavcore` | `src/libavcore/` | In-process FFmpeg integration (Decode / Encode / Probe / VideoFilterGraph / Concat) replacing per-call ffmpeg.exe subprocess |
| `kArgvSelftests` | `src/selftests/SelftestRegistry.cpp` | Selftest dispatch table (279 entries × 5 fields: name / envVar / fn / needsQApp / description) |

Architecture rationale: preview ≠ export was historically the #1 NLE
parity bug source. The three rendering SSOTs (`tlrender` / `trackmatte` /
`clipgeom`) collapse preview and every export path into the same call
graph; the `PARITY` selftest (`--selftest=parity` S1-S11) enforces it.

---

## Project Structure

```
v-simple-editor/
├── CMakeLists.txt
├── setup.bat                    # Windows env setup
├── .github/workflows/
│   └── selftest.yml             # CI smoke (draft, workflow_dispatch)
├── resources/
│   ├── resources.qrc            # Qt resource file
│   └── icons/                   # App icons
├── scripts/
│   ├── realfootage_parity.sh    # Real-footage selftest harness
│   ├── otio_validate.py         # Read .otio files with opentimelineio and print the tree (Wave 21)
│   └── selftest_offscreen.ps1   # Run every selftest suite alone under QT_QPA_PLATFORM=offscreen, print a table (Wave 21)
└── src/
    ├── main.cpp                 # Entry point
    ├── selftests/               # SelftestRegistry.{h,cpp} dispatcher + per-feature *Selftest.cpp files
    ├── libavcore/               # In-process FFmpeg (Decode/Encode/Probe/VideoFilterGraph/Concat)
    ├── MainWindow.h/cpp         # Main application window
    ├── VideoPlayer.h/cpp        # Video decode & preview
    ├── Timeline.h/cpp           # Multi-track timeline
    ├── ProjectSettings.h/cpp    # Project configuration
    ├── ProjectFile.h/cpp        # .veditor save/load + tracker preset persistence
    ├── ExportDialog.h/cpp       # Export settings UI
    ├── Exporter.h/cpp           # FFmpeg encoding (in-process via libavcore)
    ├── CodecDetector.h/cpp      # HW codec detection
    ├── UndoManager.h/cpp        # Undo/redo stack
    ├── GLPreview.h/cpp          # OpenGL 3.3 GPU preview
    ├── TrackerPreset.h/cpp           # Motion tracker preset (7 built-in)
    ├── TrackerPresetRegistry.h/cpp   # Motion preset registry (QSettings)
    ├── MotionTrackerDialog.h/cpp     # Motion tracker dialog + preset UI
    ├── PlanarTrackerPreset.h/cpp     # Planar tracker preset (5 built-in)
    ├── PlanarTrackerPresetRegistry.h/cpp
    ├── PlanarTrackerDialog.h/cpp     # Planar tracker dialog + preset UI
    ├── ThemeManager.h/cpp       # UI themes
    ├── Overlay.h/cpp            # Video overlays
    ├── TextManager.h/cpp        # Text/telop system
    ├── TextInteractive.h/cpp    # On-canvas text editing
    ├── TextAnimator.h/cpp       # 15 text animations
    ├── VideoEffect.h/cpp        # Effect processing
    ├── VideoEffectDialogs.h/cpp # Effect parameter UI
    ├── Keyframe.h/cpp           # Keyframe animation
    ├── EffectPlugin.h/cpp       # Plugin architecture
    ├── EffectPreset.h/cpp       # Preset management
    ├── ShaderEffect.h/cpp       # GPU shader effects
    ├── AutoEdit.h/cpp           # AI auto-editing
    ├── AutoSave.h/cpp           # Auto-save & recovery
    ├── WaveformGenerator.h/cpp  # Audio waveform
    ├── MultiCam.h/cpp           # Multi-camera editing
    ├── MotionTracker.h/cpp      # Motion tracking
    ├── TrackerLink.h/cpp        # Tracker to effect link
    ├── NoiseReduction.h/cpp     # Audio/video denoise
    ├── SubtitleGenerator.h/cpp  # Whisper subtitles
    ├── LutImporter.h/cpp        # LUT import
    ├── VideoStabilizer.h/cpp    # Stabilization
    ├── SpeedRamp.h/cpp          # Variable speed
    ├── AudioEQ.h/cpp            # EQ & audio effects
    ├── TimelineMarker.h/cpp     # Markers & chapters
    ├── ProxyManager.h/cpp       # Proxy workflow
    ├── RenderQueue.h/cpp        # Batch rendering
    ├── ScreenRecorder.h/cpp     # Screen capture
    ├── AIHighlight.h/cpp        # AI highlight reel
    ├── LayerCompositor.h/cpp    # Layer compositing
    ├── TransformAnimator.h/cpp  # Transform animations
    ├── MaskSystem.h/cpp         # Masks & mattes
    ├── ParticleSystem.h/cpp     # Particle effects
    ├── Camera3D.h/cpp           # 3D camera
    ├── Expression.h/cpp         # Expression engine
    ├── ShapeLayer.h/cpp         # Shape primitives
    ├── Precompose.h/cpp         # Pre-compose/nesting
    ├── Rotoscope.h/cpp          # Rotoscoping
    ├── WarpDistortion.h/cpp     # Warp effects
    ├── VSTHost.h/cpp            # VST3/AU plugins
    ├── PythonScript.h/cpp       # Python scripting
    ├── ShortcutEditor.h/cpp     # Shortcut customization
    ├── RecentFiles.h/cpp        # Recent file history
    ├── NetworkRender.h/cpp      # Distributed rendering
    └── RemotionExport.h/cpp     # Remotion integration
```

---

## Roadmap

- [x] Phase 1: Video load, preview, timeline, cut, export (13 presets)
- [x] Phase 2: Multi-track, transitions, text overlay, PiP, audio (17 features)
- [x] Phase 3: Color grading, effects, keyframes, plugins (14 features)
- [x] Phase 4: Project save/load, OpenGL GPU preview (4 features)
- [x] Phase 5: Waveform, AI auto-edit, themes, multi-camera (4 features)
- [x] Phase 6: Advanced text/telop system (9 features)
- [x] Phase 7: Motion tracking, noise reduction, Whisper subtitles, presets (5 features)
- [x] Phase 8: Auto-save, proxy editing, render queue (3 features)
- [x] Phase 9: LUT, stabilizer, speed ramp, screen recorder (4 features)
- [x] Phase 10: Audio EQ, markers, AI highlight (3 features)
- [x] Phase 11: AE compositing - layers, transforms, masks, particles (4 features)
- [x] Phase 12: Motion graphics - 3D camera, expressions, shapes, text animator (4 features)
- [x] Phase 13: Advanced compositing - tracker link, pre-compose, rotoscope, warp (4 features)
- [x] Phase 14: Polish & extensibility - shortcuts, recent files, icon, GPU shaders, VST/AU, Python scripting, network render, Remotion export
- [x] Sprint 15-22: External tool import (OBS / Affinity / Blender), mobile export (iOS / Android), platform pipelines (YouTube OAuth, Vimeo, Twitch, Frame.io, DaVinci, FCPXML), AI smart-edit, cloud render, X / Instagram upload, batch export, loudness (BS.1770), HDR routing, multi-cam, chroma key, audio restoration, animated GIF / WebP, easing, subtitle translation, lower-third, watermark
- [x] NLE Parity SSOT: `tlrender::renderFrameAt` (every export path) + `trackmatte::composite` (4 matte types) + `clipgeom` (transform parity)
- [x] PRD-B series: `libavcore` in-process FFmpeg migration (h264_mf 8-bit / HDR10 subprocess fallback)
- [x] Tracker Preset system: Motion / Planar with Registry + Dialog UX + ProjectFile persistence
- [x] Selftest argv-switch SSOT: `kArgvSelftests[]` 279-entry table in `src/selftests/SelftestRegistry.cpp`, `--selftest=<name>` + `VEDITOR_*_SELFTEST` + `--selftest={list,help,all}` + unknown-name guard
- [x] CI workflow draft (`.github/workflows/selftest.yml`, `workflow_dispatch` only)
- [x] Wave 6 (17 stories): menu LUT export fix, marquee / zoom / timecode jump, clip-edge & label selection, track FX mapping fix + master EQ, track FX persistence fix, export user presets, ProRes 4444 alpha export, media-pool thumbnails, clip filmstrip, sequence dock, broadcast safe / leave color, mesh warp, track remove / reorder, bundle adjustment
- [x] Wave 7 (24 stories, US-600..623): clip enable/disable, loudness-gain project persistence, keyword bins, sequence-from-clip, unused-media removal scope extension, clip grouping, align/distribute, keyframe copy/paste, timeline hover skim, per-effect mask, offset wheel, puppet pin, VP9 alpha export, image-sequence export, export metadata, mov_text subtitle embedding, EDL/FCPXML import, de-esser, audio mixer dock (track-gain export fix), automatic loudness normalization on export, multi-frame camera tracking with keyframe application, bundle adjustment Schur-complement solver
- [x] Wave 8 (US-700..718): per-entry selftest watchdog and PASS / FAIL / SKIP gate tally, shared export job mapping, audio export byte-compare fixture, linked edge-drag trim (Alt = one side), align/distribute through the rendered transform, surface / mesh / puppet pin tools through the clip transform, special-composite preview parity, legacy keyframe dialog `grade.*` migration and hue / gamma / highlights / shadows keyframes, FCPXML connected clips and audio lanes, batch export queue auto loudness, user preset round-trip, camera-tracking backend tag and UI polish, de-esser dock (live-apply). No MCP tools added (52 tools, G1..G177)
- [x] Wave 9 (US-800..810): selftest gate-count auto cross-check, auto loudness prepared inside the shared export job builder, batch export queue exports the timeline audio mix, export audio bitrate honored on AAC intermediates and temp-file cleanup unified in `RenderQueue`, shared parent-layer rule (`parentLayerAt`) for the renderer / align-distribute / surface tools, EQ / compressor / reverb / noise-reduction docks follow project changes, FCPXML gap children / J-cuts / empty spines, imported clips keep the source length only under the conditions above (FCPXML: `<asset>` has a `duration`; EDL: media found and probed length longer than the used range), saved queues keep the project path instead of a temporary audio file. No MCP tools added
- [x] Wave 10 (US-900..915): selftest hygiene (mcp moved to the gate tally, `objectName` lookups, light3d latch, non-flat audio EQ fixture, watchdog minidump + text stack), rotoscope data moved into `Timeline` / `ProjectFile` / undo and reflected in every export path and in RenderInPlace (existing roto projects export differently), roto follows clip edits and the main-clip cross-track drag, MCP `export_video` `autoLoudness` / `targetLufs` (omitted = follow the preset; behavior change for auto-loudness-ON user presets), VideoPlayer parent admission observed against `parentLayerAt` (`video-player-parent` selftest, divergences kept as limitations), audio dock gestures are undoable, the selftest hang root cause (self-deadlock in the Qt message handlers) fixed. No MCP tools added (52 tools, G1..G187)
- [x] Wave 11 (US-1000..1020): selftest hygiene (gate-tally operand details, light3d, watchdog dump cleanup, mcp compound gate values), GUI auto loudness caught in `prepareJob` (empty audio sequence = silence, mix failure = rejected job), RenderInPlace of reversed clips matches the timeline frame, roto alpha survives the grade stage and non-geometric FX, VideoPlayer parent adoption decided by `parentLayerAt`, cross-track drop is undoable and link partners follow, track-matte data moved into `Timeline` (follows cross-track drag, link drops and range ripple), de-esser listen follows its track, caption split / merge, export-complete notification (off by default), master-bus spectrum analyzer dock, legacy EQ to 4-band migration. No MCP tools added (52 tools, G1..G188)
- [x] Wave 12 (US-1100..1127; US-1112 / US-1113 EXR image-sequence export were sent to Wave 13 because the bundled avcodec had no exr encoder, and shipped there): selftest hygiene (stale `(N gates)` corrections, matte-export E2E selftest), empty-V1 exports get an audio track, matte and bus-assignment edits absorbed into undo, GPU special composite through one baked-mode entry, export audio mix split into plan / executor with an asynchronous auto-loudness preparation (GUI, mobile, MCP) and cancel, job-uuid queue isolation and a shared render-queue dialog, reversed-bake tail alignment, RenderInPlace roto restored on decompose, per-clip uid keys for roto / parent / matte, per-clip 4-band EQ, new-track drop band, per-track pan and gain (`trackMix`), strip pan / bus controls, AUX sends with bus gain / mute / solo in export, tap-source spectrum analyzer. No MCP tools added (52 tools, G1..G189)
- [x] Wave 13 (US-1200..1221): selftest hygiene (type-only `findChild` lookups named, the autosave recovery dialog suppressed under selftests), connected clips (a clip follows a V1 anchor; Edit menu / context menu / MCP `connect_clip` and `disconnect_clip`) and an opt-in magnetic primary-storyline mode (`timeline.storyline_mode`, default OFF), FCPXML import without a track limit with transition / compound clip / multicam / clip / sync-clip support and FCPXML export of lanes and connected clips, track solo in the export mix, mobile and render-queue-dialog exports through the timeline audio mix, keyer alpha carried through later effects on opaque sources, EXR image-sequence export (display-referred or scene-linear, only when the exr encoder is available). Two MCP tools added (54 tools, G1..G192)
- [x] Wave 14 (US-1300..1321): selftest hygiene (the real multicam-apply and precompose dialogs are driven by closing the modal prompts), alpha carried through the geometric effects DisplacementMap / LensDistortion (LensDistortion edge transparent only for alpha media), storyline mode V1 media drop as insert and ripple edge trims / nudges (RippleOut double shift fixed), import refused on locked tracks with partner tracks created only after validation, FCPXML asset-clips with audio as linked A/V pairs and multicam audio sources / connected mc-clips / container durations, link groups of three or more clips moved together on cross-track drops, one clip-key remap per mutation that rekeys the five position-keyed sidecars (undo / redo included), render-queue audio trimmed to the job start, export of timelines whose visible V1 holds no clip.
- [x] Wave 15 (US-1400..1421): three-point insert / overwrite rekey the roto, matte, parent and sidecar carriers and are refused on a locked V1, time-remap / 3D-text / expression / wiggle dialog commits are undo points carried by value, saved-project render-queue and batch exports apply time-remap and freeze-frame (export exception), clip uids duplicated across video tracks are repaired on load, reversed (uniform speed) clips keep the source frames of both halves when split, cross-track drops onto a same-link-group member's position, media-bin / file drops on the new-track band in storyline mode, a File-menu relink entry with offline badges, the ImportHub preview PNG deleted when the import is refused, Round Corners / ZigZag / static Wiggle Path shape modifiers. No MCP tools added (54 tools, G1..G194)
- [x] Wave 16 (US-1500..1521): gate tally for mainwindow-lifecycle / media-relink, splitting a speed-ramped / time-remapped clip keeps the source span and duration of both halves (ramp halves outside 0.1x..10x become a time-remap curve; export exception), wiggle and expressions carried in the clip itself and applied by every export path (export exception), Wiggle Path varying over clip time, Offset Path / Pucker & Bloat / Twist shape modifiers, ImportHub-generated media stored next to the project and moved there on the first save, a render-queue "cancel selected job" button (the stop button renamed to stop the whole queue), batch tasks with an unresolved preset name fail, orient-towards-camera for 3D layers under the project camera, an FCPXML duplicate-uid repair gate. No MCP tools added (54 tools, G1..G194)
- [x] Wave 17 (US-1700..1722; US-1702 was deferred to Wave 18, and the camera-solve point cloud / 3D null candidate was moved to Wave 18 with only the US-1716 measurement shipped): gate tally for camera3d / shape-clip / render-in-place and the remaining suites (gate-count summary), 3D text and brush animations carried in the clip itself (copy / duplicate / paste keep them) and drawn by every export path (export exception), one shared clip layer source function for V1 / overlays / transition neighbours, file-based render jobs get the project camera and the real `audioLevel()` envelope (export exceptions; the first decode is started ahead for `audioLevel()` expressions), V1-only clips keep their effective opacity in the single-layer export shortcut (export exception), Light3D rotation order Rz*Ry*Rx (export exception), the preview camera time resolved through the owning video player, brush progress following the playhead in the preview, MCP `set_clip_wiggle` / `set_clip_expression` / `get_clip_dynamics` and `autoOrientToCamera` / `is3DLayer` on `set_clip_property`, a camera-solve geometry probe (measurement only). Three MCP tools added (57 tools, G1..G199)
- [x] Wave 18 (US-1800..1821): gate-count hygiene (log-to-rec709 declares 8, camtrack-ui scratch tally kept out of the suite tally, smart-render G100 renumbered to G28), smart render no longer stream-copies clips with brush strokes (bytes only, pixels identical; export exception), render-in-place bakes the brush into the material before the grade (export exception), the render-in-place temporary timeline uses the project fps, the special-composite preview stacks V1 frontmost when no matte is active and draws every clip's brush at the source stage while paused, a split keeps the 3D text and brush on both halves and shifts the right half's keyframes / effect windows / volume envelope / 3D text time by the cut, the reference-centred scaled camera-solve mapping with the analysed focal length written to the Fov track and a scale field in the tracker dialog (export exception for new feature solves), pre-projection world x/y for true-projection 3D layers (UI, timeline, graph editor, MCP), the solved point cloud carried in the camera JSON and shown as a preview-only overlay, a hidden 3D null created at a clicked solve point, a zero-byte-parent characterisation pin. No MCP tools added (57 tools, G1..G200); new suite solve-points (8 gates)
- [x] Wave 19 (US-1900..1921; no story was deferred): auto-ducking apply attenuates a clip's existing envelope points under the ducking curve (floored by the curve and capped at the clip volume even outside the ducking window, authored same-instant steps kept, envelopes load with a stable sort, the suite reports through GateTally with 21 gates), the clip gain ceiling is 4.0 for the preview, the export, MCP and the clip volume controls (export exception; the rubber band display stayed 0..2 until Wave 20), render-in-place rebases text overlays by prefix minus the clip's timeline start, drops overlays that end before the clip and bakes overlays only for first-track clips (export exception; US-1702 option (a) stays refused), the paused special-composite preview carries each clip's effective blend (VFX footage only) and decides its route from the clips active at the playhead, with a held-brush mark that means the composite drew the brushes, the camera focal-length spin accepts 1..100000 and shows the horizontal field of view with a plausibility warning in the tracker dialog, 3D keyframes (position z, rotation x / y / z, world x / y) are evaluated by the export (export exception, only with is3DLayer on) and by the paused GL preview, the 3D preview with the project camera off is flat like the export, four MCP tools (get / set_clip_text3d, get / set_clip_brush; 61 tools, G1..G206) with the extrusion limits enforced at the MCP entry only, a persisted dynamic time offset so a split continues the wiggle phase and the expression time, and a zero-byte parent is not decodable in parentLayerAt. Not done in Wave 19 (Wave 20): echo of brush / 3D text, brush during playback, adjustment layers on the special path, child 3D follow, stabilizer local time, audit C1 / H1-H4, MOGRT, load-time extrusion limits
- [x] Wave 20 (US-2000..2012; no story was deferred; MCP tools unchanged at 61, G1..G206): timeline markers and adjustment layers are saved in the project file (the file-backed render queue applies saved adjustment layers; export exception), an unsaved-changes prompt with a clean-undo-entry dirty rule and a New Project that really resets, per-clip time-remap and stabilizer persistence with per-sequence parking of the roto / matte / parent / remap sidecars, PSD / LUT / extrusion input limits (the extrusion clamp is an export exception), audio rubber band display 0..4, the expression dialog's dynamic offset, echo / rolling-shutter past samples that carry the clip's brush (export exception), no brush preview while the playhead is outside the selected clip, and an OpenTimelineIO .otio export from the Tools menu (OTIO import, AAF and MOGRT are not implemented; the stabilizer in the export followed in Wave 21)
- [x] Wave 21 (US-2100..2113; no story was deferred; MCP tools unchanged at 61, G1..G207): PSD / FCPXML / LUT / project-file input limits (PSD layer-name cap, FCPXML nesting 128 and UNC media as offline placeholders, project numerics and version bands; the numeric bands and the persisted mask tracking are an export exception), a 1D LUT whose last interval is interpolated and `DOMAIN_MIN` / `DOMAIN_MAX` applied (export exception; the GL preview gets them through a resampled grid), subtitle import decoding by BOM / UTF-8 / Shift_JIS / system with a warning dialog, atomic autosave with UTC names and a status-bar failure message, a 12-item (14-key) subtitle style that the file-backed render queue now keeps (export exception), undoable track mute / solo / lock / hide, an unsaved project after a sequence switch, MCP edits that return to clean on undo, more edits that mark the project unsaved, New Project back to the default tracks, per-sequence adjustment layers (export exception), the V1 stabilizer applied on export and on the special-composite preview (export exception; until Wave 22 the ordinary preview warped the whole composite), nested sequences rendered with their own parked sidecars (export exception), the brush preview choosing the same clips as export inside a transition, and the `otio_validate.py` and `selftest_offscreen.ps1` development scripts. New suites subtitle-import (6 gates), autosave (5) and stabilizer-export (6)
- [x] Wave 22 (US-2200..2216 except US-2205, plus the cumulative review US-2220 and these docs US-2221; US-2205 (stabilizer on upper tracks and nested sequences) was sent to Wave 23; MCP tools unchanged at 61, G1..G208): GL preview LUTs sampled at texel centres with the DOMAIN remap in the shader and a full-resolution 1D LUT texture (preview only; a 1D LUT wider than `GL_MAX_TEXTURE_SIZE` is resampled), the stabilizer preview built from the analysed source size (`stabilizerSourceSize`, an optional key) and applied to the V1 layer only, before clip-local CPU FX and per echo sample, the special composite graded with adjustment clips and layers like export, legacy time-remap tables of non-active sequences completed at load (the only export exception, US-2207), Open Project / autosave restore / recent files / drop starting from the default tracks, BOM-less UTF-16 / 1-3 digit milliseconds / tab arrows in SRT / VTT import, an undoable timecode burn-in (every MCP edit returns to clean on undo), automatic UNC relinking after an FCPXML import (3 s overall deadline), out-of-range JSON numbers clamped on load with a positioned error for unreadable files, undo bursts flushed in write order, and offscreen / GL selftest hygiene. New suite lut-gl (6 gates); stabilizer-export 6 -> 12, special-composite 20 -> 22, project-persist 11 -> 14, unsaved-prompt 12 -> 14, subtitle-import 6 -> 9, fcpxml-import 42 -> 43, mcp 207 -> 208, nest-sequence declares 14. OTIO loading in DaVinci Resolve and Premiere Pro is not verified (only `scripts/otio_validate.py` results are).
- [x] Wave 23 (US-2300..2310, plus the cumulative review US-2320 and these docs US-2321; no story was deferred; MCP tools unchanged at 61, G1..G208): every keyed layer is stabilized in export, the special composite and the timeline-renderer preview, including a nested child at its own source time and upper tracks (export exception US-2300; the normal preview follows with the entry's decode clock, US-2301; planar tracker analysis now reads the stabilized frame), paused seeks, frame steps and entry changes on a nested sequence or shape clip are drawn by the timeline renderer (US-2302; +94 / +112 ms light, +348 / +446 ms at 33 Mbps), a matte frame applies the effective VFX blend after the Normal layers at 8 bit (export exception US-2303) and at 16 bit with hdrmatte16 (export exception US-2304), nested sidecar parity pinned (US-2305), ProjectFile save / load share one JSON body (US-2306, bytes unchanged), out-of-range numbers are clamped in sequence stores, collaboration import and template metadata (US-2307), an undo-point absorb first commits the open drag / motion burst (US-2308), blendImages runs in bands above 256x256 (US-2309, output unchanged), and a long 3D text reduces the bevel step by step under the vertex budget (export exception US-2310); declared and sent to Wave 24: the playhead stall after a paused seek on a shape / hidden clip interval (A8), the preview-resolution SSOT (A7), the export not applying a video speed ramp (W23-E), the 16 bit blend without a matte (W23-F); OTIO loading in Resolve / Premiere stays unverified.
- [x] Wave 24 (US-2400..2408, plus the cumulative review US-2420 and these docs US-2421; no story was deferred; MCP tools unchanged at 61, G1..G208): SSOT intervals sync a behind decoder before playback ticks, frame steps and clip-local CPU FX composites (US-2400; fixes the ~0.9 s playback stall and stale CPU FX frame after paused seeks), top-level video speed ramps are mapped in export, the special composite and SSOT preview from the preview entry's borrowed interval origin with the tail held (export exception US-2401; time remap still wins, nested clips unchanged, handles-0 render-in-place now bakes with the ramp), forward top-level clip export audio resamples with pitch by a constant ramp when atempo is on and leaves passthrough (export exception US-2402; non-constant ramps warn and stay 1x), frame steps reaching an entry boundary land on the next entry's first frame and align SSOT playheads to the frame grid (US-2403), overlap and play-out SSOT exit states are pinned with G16 (f) shape play-out gated (US-2404, zero production diff), alternating drag / motion undo bursts close the open burst in write order (US-2405), MainWindow's three plaintext JSON readers clamp out-of-range numbers via jsonclamp (US-2406), matte-free blend frames compose at 16 bit with IDT / ODT under `VEDITOR_HDR_EXPORT16` (export exception US-2407), and `scripts/doc_ref_check.py` checks every doc reference with exit 0 (US-2408). New suite ramp-export (8 gates); stabilizer-export 16 -> 19, unsaved-prompt 15 -> 16, project-persist 17 -> 18, matte16-parity 9 -> 10 (285-suite sweep: verified 170, mismatch 0, unverified 115; fixtures IDENTICAL); declared and sent to Wave 25: the ramp > 1 preview tail (B2), transition-borrowed A/V offset (B8 / F45), real-time preview speed on ramped clips (S0-2 (b)), time-remap + ramp divergence (CHANGE 6), uniform-speed export audio (B5 / S0-2 (h)), plain stale CPU FX / previewSeek stall, gap seek, A7 decode cost (S0-4) and `.omc/state/wave25-carryover.md`; OTIO loading in Resolve / Premiere stays unverified.
- [x] Wave 25 (UX + Parity + External Generator): context-aware preview right-click menu with customizable per-target ordering (`context-menu-order` 8 gates), platform LUFS loudness normalization for YouTube / TikTok / X / Podcast / Broadcast with single-clip or all-clips scope (`platform-loudness` 8 gates), Wave 24 carryover parity fixes for ramp > 1 tail hold, time-remap precedence over speed ramp, uniform-speed export audio truncation, and Echo / RollingShutter borrowed-interval ramp mapping (`wave25-parity` 6 gates), plus Remotion-style External Generator clips (`veditor://extgen`, zero binary bloat, Edge Headless CDP & QuickJS plugin SDK, Bake to MP4 with 1-step Undo, `ext-generator` 10 gates).
- [x] Wave 26 (P0 Competitor-Gap 9 features): Duplicate Frame Detection, OpenTimelineIO (`.otio`) Import round-trip in 1 Undo step, Clip Roles & Multi-Stem WAV Export (Dialogue / Music / SFX / Ambience), cross-project Power Bins, Color Grade Local Versions (A/B/C per-clip snapshots), Timeline Index Dialog, Split-Screen Collage templates, Audio Spectrum / Waveform Visualizer (`renderer=audioviz`), and Beat-Synced Auto Cut (`competitor-gap` 10 gates).
- [x] Wave 27 (P1 Competitor-Gap 7 features): Subclips (In/Out markers → reusable subclip library), Timeline Minimap Navigator, Film Halation & Bloom, Posterize Time (1–30 fps step hold), 3D Camera Depth of Field (thin-lens CoC bokeh), Keyframe Speed Graph Editor (cubic-Bezier derivative velocity curve), and Timeline Track Shy Layers (`competitor-gap-p1` 8 gates).
- [x] Wave 28 (P2 Competitor-Gap 4 features): Lottie / Bodymovin vector JSON player (`renderer=lottie`), Audio Pitch Shifter & Voice Changer (WSOLA/OLA + 7 voice presets, WAV bounce + 1-step Undo), Motion Graphics Templates (`.mogrt` ZIP bundle import/export + 5 built-in templates, `renderer=mogrt`), and AAF (OLE2/CFB v3 binary `.aaf`) timeline interchange export/import (`competitor-gap-p2` 8 gates).
- [x] Wave 29 (AMD GPU / Radeon & Ryzen iGPU Phases 1–5): runtime AMF encoder availability probing & 10-bit P010 / AV1 software fallback (`radeon-amf` 18 gates), GPU vendor / RDNA 1–4 architecture classifier, D3D11VA decode capability matrix, `WGL_NV_DX_interop2` circuit breaker with software upload fallback in `GLPreview`, GLSL 330 strictness auditor, non-CUDA AI compute backend selector (`DirectML → Vulkan → ROCm → CPU`), and Tools-menu GPU Diagnostics dialog (`amd-gpu-support` 10 gates), plus `docs/DEPENDENCY_COMPLIANCE.md` and `docs/THIRD_PARTY_NOTICES.md`.
- [x] Wave 30 (Morph Cut verification + Qt6 QRhi Cross-Vendor Preview Backend + Docs): verified existing Optical-Flow Morph Cut (`morph-cut`), added opt-in Qt6 `QRhi` cross-vendor preview backend (`D3D11` / `Vulkan` / `OpenGL` / `Null`, `VEDITOR_PREVIEW_BACKEND`, `src/QrhiPreviewWidget.*`, `qrhi-preview` 8 gates; legacy OpenGL `GLPreview` remains default), and updated README / guides with full `doc_ref_check.py` exit-0 alignment.
- [x] Wave 31 (AE-Grade Animated Mesh Puppet — Phase 1+2): alpha-aware silhouette triangulation (transparent PNGs with configurable `expansionPx` / `density`) plus automatic full-frame grid mesh (opaque videos), Igarashi 2-step ARAP solver (`src/PuppetEngine.*`, zero external deps), 5 pin types (`Position` / `Bend` / `Advanced` / `Starch` / `Overlap` Z-depth premultiplied SrcOver compositing), per-pin keyframe animation & easing curves with auto-key drag, live deformed wireframe overlay in `PuppetPinTool`, `PuppetRigDialog`, SSOT `tlrender::renderFrameAt` parity, 1-step Undo, and `.veditor` JSON persistence (`puppet-arap` 10 gates; legacy `puppet-pin` & `surface-tool` preserved).
- [x] Wave 32 (Animated Mesh Puppet — Phase 3): `Ctrl+Drag` Puppet Sketch real-time trajectory recording with Ramer-Douglas-Peucker simplification & motion trail (`simplifySketchRdp` / `applySketchToPin`, 1-step Undo), per-pin `PinDynamics` Wiggle & `Expression` secondary motion with 1-click Sway Presets (Hair/Ribbon, Breathing, Wind Gust) in `PuppetRigDialog`, and 2 MCP tools (`get_clip_puppet` / `set_clip_puppet`, total 63 MCP tools; `puppet-phase3` 8 gates).
- [x] Wave 33 (Context-Aware Right-Click Menu Expansion — 8 Targets): expanded `ctxmenu::Target` from 4 to 8 customizable targets (`PreviewShape`, `PreviewExternalGenerator`, `TimelineVideoClip`, `TimelineGap` added), added auto hit-test classification for Shape & External Generator (Lottie/MOGRT/HTML/AudioViz) clips, wired ARAP Puppet / Color Versions / Creative FX / Pitch Shift / Role / Gap Marker & Text shortcuts into customizable menus (`context-menu-order` 12 gates).
- [x] Wave 34 (4-Band Phase-Aligned LR4 Multiband Compressor): symmetric 4-band Linkwitz-Riley 4th-order crossover with all-pass phase alignment (`src/AudioTrackFx.*`, 0.03 dB flat magnitude reconstruction), per-band stereo-linked soft-knee compression / makeup / bypass / preview-only solo, global output gain & wet/dry parallel blend, 5 built-in presets, per-track + Master bus SSOT preview & export parity (`src/AudioMixer.*`, `src/AudioExportMix.cpp`, `src/RenderQueueDialog.cpp`), 1-step Undo, `.veditor` persistence, live 30 Hz 4-band GR meter dock UI (`src/MultibandCompressorPanel.*`, `オーディオ → マルチバンドコンプレッサー...`), and 9-gate selftest (`multiband-comp`).
- [x] Wave 35 (Per-Sequence Resolution & FPS Settings): optional per-sequence `width` / `height` / `fps` overrides on `TimelineSequence` (`src/Timeline.{h,cpp}`, `0` = inherit project default for full legacy compatibility), `setSequenceSettings` / `createSequenceWithSettings` / `effectiveSequenceSettings` with 1-step Undo/Redo, sparse `.veditor` JSON persistence, automatic preview canvas / output / export config switching via `MainWindow::syncActiveSequenceConfigToPreview()` (`src/MainWindow.{h,cpp}`, preserving root `m_baseProjectConfig`), `SequenceListDock` right-click `"シーケンス設定（解像度 / FPS）…"` / `"プロジェクト設定に戻す（継承）"` + resolution badge (`src/SequenceListDock.cpp`), and 7-gate selftest (`sequence-settings`; `sequence-dock` & `seq-from-clip` regression verified).
- [x] Wave 36 (Blade Tool & MCP Ripple Editing Enhancements): all-track blade ripple-cut before/after playhead (`Timeline::rippleTrimBeforePlayhead` / `rippleTrimAfterPlayhead`, `Ctrl+Shift+Q` / `Ctrl+Shift+W`, respecting locked tracks, 1-step Undo), `Timeline::rippleInsertClipAtTime` (splits straddling clip and pushes downstream clips right, 1-step Undo), 3 new atomic MCP tools (`ripple_delete_range`, `blade_all_tracks`, `ripple_insert_clip` — total 66 MCP tools in `src/mcp/McpEditorTools.cpp`), and 8-gate selftest (`blade-mcp-ripple`; `mcp` 208/208 regression verified).
- [x] Wave 37 (Variable Speed-Ramp Audio Export & Preview Parity): C++ 4-point Catmull-Rom cubic variable speed-ramp audio resampler (`audioexport::resampleVariableSpeedRamp`, `variableRampSourceTimeSec`, `exportAudioHasVariableRamp` in `src/AudioExportMix.{h,cpp}`) with exact `SpeedRamp::timelineToSourceUs` time-mapping parity and click-free 2 ms cosine source-exhaustion taper, automatic routing through the PCM float track-FX path (`MixPlan::variableRamps`) instead of falling back to 1x passthrough, updated `ramp-export` G8, and 8-gate selftest (`speed-ramp-audio`; `ramp-export` 8/8 & `wave25-parity` 6/6 verified).
- [x] Wave 38 (A7 SSOT Decode Acceleration — Frame Cache & Seek Optimization): two-layer decode accelerator (`playback::SsotDecodeCache` in `src/playback/SsotDecodeCache.{h,cpp}`, wired into `TimelineFrameRenderer.cpp`'s `decodeClipFrameNative`) with a byte-budgeted LRU decoded-frame & PTS-interval cache (default 128 MiB, file-fingerprint invalidation) plus a thread-safe persistent FFmpeg decoder session pool reusing `AVFormatContext` / `AVCodecContext` / `SwsContext` / 64-byte aligned scratch buffers, skipping `av_seek_frame` on sequential forward advances and hold frames, buffering reverse GOP `AVFrame`s, and preserving bit-exact parity (`VEDITOR_SSOT_DECODE_CACHE=0` kill-switch); 8-gate selftest (`ssot-decode-cache`: 5.25x–7.67x speedup on 60-frame `renderFrameAt`, `ramp-export` & `wave25-parity` & `composite-frame-cache` verified).
- [x] Wave 39 (Plain Preview Seek Stall A3, CPU FX Stale Frame CHANGE 3 & Gap Seek G18 d3): enabled `VideoPlayer::syncDecoderToPlayheadIfBehind` on plain forward media intervals (eliminating the ~410 ms `previewSeek` -> `play()` stall), updated `m_lastV1RawFrame` / `m_lastSourceFrame` on plain `seekInternal(..., displayFrame=true)` (fixing stale paused clip-local CPU FX redraws), and added `VideoPlayer::isTimelinePositionInGap` so paused seeks into a gap keep the exact playhead without snapping onto the next clip, display an empty frame matching `tlrender::renderFrameAt`, and land cleanly on the next clip's first frame on `1F->`; promoted plain A3/CHANGE 3 and gap seek d3 to gated checks in `stabilizer-export` (19/19 PASS).
- [x] Wave 40 (Speed-Ramp Real-Time Preview Pacing S0-2 (b) & A/V Speed Clamp SSOT): added `SpeedRamp::clampedEffectiveRamp` / `clampedTimelineToSourceUs` / `clampedSourceToTimelineUs` / `clampedEffectiveSpeedAt` (`src/SpeedRampData.{h,cpp}`) unifying the `[0.1, 10.0]` composed-speed clamp across `ClipInfo::sourceSecondAtLocalTime` (`src/Timeline.cpp`), `audioexport::variableRampSourceTimeSec` (`src/AudioExportMix.cpp`), and `VideoPlayer` (`src/VideoPlayer.{h,cpp}`); updated `VideoPlayer::scheduleNextFrame` to pace source-frame ticks by `effectiveClipSourceSpeedAt` (resolving 1.5x ramp 0.66x wall-clock stall to ~1.0x) and scaled `updatePositionUi` reprojection tolerance for slow-motion ramps (< 1.0x); 6-gate selftest (`ramp-playback-sync` 6/6, `speed-ramp-audio` 8/8, `ramp-export` 8/8, `wave25-parity` 6/6 PASS).
- [x] Wave 41 (16-bit HDR Export Remaining F47 Paths): added a 16-bit RGBA64 + IDT/ODT composition branch for matte-free frames with active adjustment clips (`src/TimelineFrameRenderer.cpp`, zero 8-bit quantization loss on identity adjustments), and routed single-flag `VEDITOR_HDR_MATTE16`+ODT (matte-free) and `VEDITOR_HDR_EXPORT16`+ODT (matte) frames through 16-bit ODT tonemapping; promoted all three F47 legs to gated delta=0 checks in `matte16-parity` (10/10 PASS; `hdr-export16` 8/8 PASS).
- [x] Wave 42 (Editing Tools Speed-Ramp / Time-Remap / Reverse Source-Frame Parity F35 (iii)): delegated `MainWindow::clipSourceTimeAtPlayheadSeconds` (`src/MainWindow.cpp`, shared by Roto, Effect Mask, Auto-Matte, Object Removal, and Deflicker) via `veditorComputeClipSourceTimeAtPlayhead` to `ClipInfo::sourceSecondAtLocalTime` so all five editing tools open the exact same source frame as preview and export on speed-ramped, time-remapped, and reversed clips; verified in `ramp-playback-sync` G7 (7/7 PASS).
- [x] Wave 43 (Streaming Pipeline Real-Authentication Harness — YouTube / Vimeo / Twitch / X / Instagram): added `streaming::auth` preflight verification harness (`src/StreamingAuthHarness.{h,cpp}`) with non-destructive read-only auth probes across all 5 platforms (`VEDITOR_STREAMING_LIVE_AUTH=1` switches to live production endpoints; CI runs strict HTTP 200/401 verification against `OAuthMockServer`), Twitch RTMP stream-key syntax/injection validation + ffmpeg command check, and mandatory secret redaction (`redactSecret`); 8-gate selftest (`streaming-auth-harness` 8/8 PASS; `oauth-refresh-e2e` 10/10 PASS).
- [x] Wave 44 (Linked-Audio Speed Ramp Lookup Fix F14): replaced blind `A1[clipIdx]` overwrite in `MainWindow::openSpeedRampDialog` (`src/MainWindow.cpp`) with `veditorApplySpeedRampToLinkedAudioTracks`, matching `linkGroup > 0` across all audio tracks (or same `filePath` within ±10 ms timeline start when unlinked) so unrelated audio clips are never polluted; verified in `ramp-playback-sync` G8 (8/8 PASS).
- [x] Wave 45 (Preview & Compositing Carryover — US-2404 Tick-1 Baked Mode & ECHO-PAST-FRAME-TEXT): re-evaluated `nestedSequencePreviewActive` after `decodeNextFrame` in `VideoPlayer.cpp` so crossing out of an SSOT interval during playback clears `compositeBakedMode` on tick 1 instead of tick 2 (`stabilizer-export` G19 `!tick1Baked` gated across all 4 rigs, 19/19 PASS), and applied `applyClipText3D(..., sampleLocalSec)` to Echo past-frame samples in `TimelineFrameRenderer.cpp` (strict no-op when `text3DConfig` is empty; `fxgrain-echo` 16/16 & `text3d-export` 10/10 PASS).
- [x] Wave 46 (3D Null Child Tracking & Brush Playback Cache): resolved `CHILD-3D-FOLLOW` in `TimelineFrameRenderer.cpp` by projecting 3D null parents through `camera3d::projectWorldPoint` when `Camera3DState::trueProjection` is active (2D parents bit-exact preserved), and resolved `BRUSH-DURING-PLAYBACK` in `BrushAnimation.{h,cpp}` with a thread-safe 16-entry LRU render cache + auto-invalidation + `renderFrameFast` downsampled playback helper (`wave46-carryover` 6/6, `camera3d`, `brush-export` 18/18 PASS).
- [x] Wave 47 (Pro Module Integration — NodeGraph SSOT, MultiCam Apply & TextBasedEdit Fillers/Reorder): added per-clip `nodeGraphJson` (`Timeline.h`, sparse `.veditor` JSON in `ProjectFile.cpp`) evaluated via built-in `NodeEvaluator` nodes (`Source`/`MediaIn`/`Solid`/`ColorGain`/`Invert`/`Mix`/`Output`) in `TimelineFrameRenderer.cpp` (strict no-op when empty), added 1-step Undo `multicam::applySessionToTimeline` / `applyProjectToTimeline` (`MultiCam.{h,cpp}`), and added JP/EN filler auto-detection (`detectFillerIndices` + UI button in `TextBasedEditDialog`) and segment reordering (`buildReorderedEditPlan`) (`wave47-pro-integration` 8/8, `text-based-edit` 10/10 PASS).
- [x] Wave 48 (Camera RAW Non-Destructive Linear Develop Panel): added `cameraraw::CameraRawParams` & linear develop engine (`src/color/CameraRawDevelop.{h,cpp}`) supporting Rec.709/Linear/LogC3/S-Log3/RedLog3G10 decode, Kelvin/Tint WB, EV/ISO gain, soft-knee highlight recovery, shadow lift, pivot-0.18 contrast, saturation, and native 16-bit `Format_RGBA64` preservation, plus `CameraRawPanel.{h,cpp}`, sparse `.veditor` JSON, SSOT Stage 0 integration in `gradeClipNativeFrame` (strict no-op when default), and 1-step Undo (`camera-raw` 8/8, `matte16-parity` 10/10 PASS).
- [x] Wave 49 (Spatial Audio 5.1ch Surround Panner & Physical Controller MIDI/HID Mapper): added `SurroundPanner.{h,cpp}` (constant-power 2D VBAP 6ch gains, LFE send, divergence, ITU-R BS.775 stereo downmix, `WAVE_FORMAT_EXTENSIBLE` 6ch `0x3F` WAV export) and `HardwareController.{h,cpp}` (MIDI CC/Note + HID Jog/Button action router, Speed Editor / Tangent / Generic MIDI built-in presets, dynamic MIDI Learn, JSON profile persistence) (`surround-controller` 8/8, `audio-bus` 12/12 PASS).
- [x] Wave 50 (External Plugin Host — OpenFX 1.4 & VST3): added `ExternalPluginHost.{h,cpp}` with self-contained OpenFX 1.4 C ABI (`OfxEffectPluginAdapter` bridged into `PluginRegistry`) and VST3 C ABI (`ExternalAudioPluginInstance` with strict bypass), `QLibrary` dynamic loading, recursive `.ofx.bundle` / `.vst3` scanner, bad-binary crash isolation, and persistent JSON blacklist (`external-plugin-host` 8/8, `multiband-comp` 9/9 PASS).
- [x] Wave 51 (Pro NLE MainWindow GUI Integration): wired Wave 48–50 engines into `MainWindow` menus and dialogs — `CameraRawPanel` (`Effects > Camera RAW 現像...` with 1-step Undo & preview seek), `SurroundPannerDialog.{h,cpp}` (`Audio > 5.1ch サラウンドパンナー...` with 2D VBAP pan pad, 6ch gain meters, BS.775 downmix LFE toggle & 6ch WAV export), `HardwareControllerDialog.{h,cpp}` (`Tools > 物理コントローラー設定 (MIDI/HID)...` with built-in presets, MIDI Learn, test dispatch & JSON persistence wired to transport/edit actions), and `ExternalPluginHostDialog.{h,cpp}` (`Tools > 外部プラグイン管理 (OFX / VST3)...` with folder scanner & blacklist UI) (`wave51-gui-integration` 8/8, `camera-raw` 8/8, `surround-controller` 8/8, `external-plugin-host` 8/8 PASS).
- [x] Wave 52 (5.1ch Surround Production Pipeline): added per-track `SurroundProjectState` with sparse `.veditor` JSON persistence (`SurroundPanner.{h,cpp}`, `ProjectFile.{h,cpp}`), real-time ITU-R BS.775 stereo monitoring in `AudioMixer` (strict `(1.0, 1.0)` no-op when default), multi-track 6ch `WAVE_FORMAT_EXTENSIBLE` WAV mixing (`renderMultiTrack51Wav`), per-track switcher & 5.1ch export toggle in `SurroundPannerDialog`, and `audioexport::buildMixPlan` snapshot (`wave52-surround-production` 8/8, `wave51-gui-integration` 8/8, `audio-bus` 12/12 PASS).
- [x] Wave 53 (OS Native MIDI / HID Controller Input): added `NativeControllerInput.{h,cpp}` with Windows WinMM MIDI input (`midiInGetNumDevs`/`midiInOpen`/`midiInStart`, `winmm` linked) & Raw Input HID enumeration (`GetRawInputDeviceList`), deterministic short-MIDI & HID jog/button report parsers, main-thread queued `NativeControllerBridge` wired to `HardwareControllerRouter`, and live device scan/connect UI in `HardwareControllerDialog` (`wave53-native-controller` 8/8, `wave51-gui-integration` 8/8, `surround-controller` 8/8 PASS).
- [x] Wave 54 (External OFX / VST3 Production Chains): added thread-safe `ExternalPluginChain.{h,cpp}` (`ExternalPluginChainManager` SSOT) wiring per-clip OpenFX chains into `TimelineFrameRenderer` (`renderClipLayerSource`), per-track VST3 DSP chains into `AudioMixer` (auto-registered on scan/load, strict no-op when empty), sparse `"externalPlugins"` `.veditor` JSON persistence in `ProjectFile.cpp`, and chain assignment/clear UI in `ExternalPluginHostDialog` (`wave54-external-plugin-chains` 8/8, `external-plugin-host` 8/8, `wave51-gui-integration` 8/8, `multiband-comp` 9/9 PASS).
- [x] Wave 55 (Export Parity, Windows Raw Input HID Listener & CI Smoke Expansion): wired per-track VST3 DSP cascade & 5.1ch BS.775 stereo downmix gains into `AudioExportMix.cpp` (`buildMixPlan` / `executeMixPlan` SSOT parity with live `AudioMixer`), added Windows Raw Input `WM_INPUT` real-time HID listener (`QAbstractNativeEventFilter` + `RegisterRawInputDevices`) to `NativeControllerBridge` & `HardwareControllerDialog`, expanded `.github/workflows/selftest.yml` CI smoke suite with Wave 48–55 gates, and fixed `[[nodiscard]]` warning in `fcpxml_import_selftest.cpp` (full Wave 46–55 10-suite 76/76 gates PASS).
- [x] Wave 56 (Direct3D 11 HLSL GPU Shader Pipeline): added `src/gpu/GpuShaderPipeline.{h,cpp}` compiling real HLSL `cs_5_0` compute shaders (`d3d11`/`d3dcompiler`/`dxgi`, automatic WARP fallback) for Camera RAW linear develop (CPU parity `maxDiff=1`), Lift/Gamma/Gain, hardware `Texture3D` 3D LUT trilinear sampling, multi-layer blend modes (Normal/Multiply/Screen/Overlay/Add), VRAM zero-copy multi-pass chaining, and 4K (3840x2160) throughput benchmark (`wave56-gpu-shader-pipeline` 8/8, `camera-raw` 8/8, `qrhi-preview` 8/8 PASS).
- [x] Wave 57 (OpenFX 1.4 Full-Suite Host): added `src/plugins/OfxFullHost.{h,cpp}` implementing all 5 standard OpenFX 1.4 C ABI suites (`OfxPropertySuiteV1`, `OfxParameterSuiteV1` with varargs, `OfxImageEffectSuiteV1`, `OfxMemorySuiteV1` with leak tracking, `OfxMultiThreadSuiteV1` with real thread pool & recursive mutexes), full OFX lifecycle (`Load`/`Describe`/`DescribeInContext`/`CreateInstance`/`Render`/`DestroyInstance`/`Unload`), and `OfxFullEffectPluginAdapter` bridged to `PluginRegistry` (`wave57-ofx-full-host` 8/8, `external-plugin-host` 8/8 PASS).
- [x] Wave 58 (VST3 COM ABI Host & HWND Plugin GUI Embedding): added `src/plugins/Vst3ComHost.{h,cpp}` implementing clean-room binary-compatible VST3 COM ABI (`FUnknown`, `IPluginFactory`, `IComponent`, `IAudioProcessor`, `IEditController`, `IPlugView`), stereo float32 DSP with strict bypass, normalized parameter automation, `Vst3EditorDialog` native `HWND` container embedding (`isPlatformTypeSupported("HWND")` / `attached` / `removed`), and system `.vst3` bundle discovery (`wave58-vst3-com-host` 8/8, `wave57-ofx-full-host` 8/8 PASS).
- [x] Wave 59 (16-bit Bayer DNG Native Debayer & 4K Stress/Fuzz Resilience): added `src/color/BayerDngDecoder.{h,cpp}` with bounds-checked TIFF/DNG parser & writer, 5x5 Malvar-He-Cutler gradient-corrected 16-bit Bayer demosaicing (`RGGB`/`BGGR`/`GRBG`/`GBRG`, `worstErr16=0`, native `Format_RGBA64` preservation), BlackLevel/WhiteLevel normalization, malformed DNG fuzz guards, 4K 30-frame continuous GPU stress & memory stability test (`avg=12.17ms/frame`, `+7MB` delta), and expanded `.github/workflows/selftest.yml` CI smoke with Wave 56–59 (`wave59-bayer-dng-stress` 8/8, Wave 56–59 + `camera-raw` 40/40 PASS).
- [x] Wave 60 (GPU FX Shaders & Production Renderer GPU RAW Opt-in): extended `src/gpu/GpuShaderPipeline.{h,cpp}` with 2-pass separable Gaussian Blur (`kBlur1DComputeHlsl`), Unsharp Mask Sharpen, and Radial Vignette (`kFxPostComputeHlsl`, 4K Blur+Vignette `23.28ms` on RTX 5090), and wired `VEDITOR_GPU_SHADER_PIPE=1` opt-in GPU Camera RAW into `TimelineFrameRenderer.cpp` (`diff=0` bit-exact parity with CPU, strict no-op when unset) (`wave60-gpu-fx-production` 8/8, `wave56-gpu-shader-pipeline` 8/8, `camera-raw` 8/8 PASS).
- [x] CI green run + auto trigger on push / PR (`.github/workflows/selftest.yml`: `Docs & LF Hygiene (Ubuntu)` + `Windows MSVC Build & Selftest Smoke` Ninja/MSVC + Qt 6.8.3 + FFmpeg 8.1)
- [x] `src/main.cpp` split refactor (selftest functions → `src/selftests/`, dispatcher → SelftestRegistry module)
- [x] CRLF → LF wholesale normalization (per repo-root `.gitattributes`, enforced in CI via `scripts/check_eol.py`)

### Wave 10 で据え置いた制限事項

Wave 24 の変更 (既存プロジェクトにも効くもの。書き出しの結果が変わるものは「書き出し例外」と明記します。書き出し例外は US-2401 / US-2402 / US-2407 の 3 つだけで、ほかはプレビュー・操作の結果・入力・開発用検証 (US-2404 / US-2408) の変更です。US-2400..US-2408 の 9 story を全て実装し、Wave 25 に送った story はありません (deferGroup ramp-export の 2401 / 2402 も両方入っています)。ほかに累積レビュー (US-2420) と、この文書 (US-2421) があります。MCP ツールは 61 本 (G1..G208) のままです):

- 書き出し例外 (US-2401): top-level の映像クリップの速度ランプ (speedRamp) を、tlrender::renderFrameAt (書き出し・SSOT プレビュー・MCP の frame 描画) と一時停止中の特殊合成 (MainWindow::buildSpecialClipComposite) の順方向分岐にも共有の ClipInfo 写像で適用します。トランジションでつないだ速度付きクリップはプレビューと同じく借りた始点 (interval の clipIn) から速度を当てます (clip の頭の絵が δ・speed・(s − 1) 先へずれます。B8)。Echo とローリングシャッター補正の過去サンプルの差分も同じ interval 写像から取ります。速度 > 1 のクリップは素材が尽きた後、書き出しは out 点 (dissolve が借りていれば借りた端) の最後のフレームを保持します (clamp)。変わらないもの (pin): 恒等ランプ (identity)、一様速度 (ramp 無し)、逆再生 + ramp、time remap + ramp (書き出しは time remap が勝ち ramp を無視します。CHANGE 6)、シーケンス参照クリップとネストの中のクリップの ramp (B6。ネストは読解ベースで書き出しに効きません)、handles > 0 の render-in-place (handles 0 の render-in-place は書き出しと同じく ramp 付きで焼く挙動変更: 47/62/77 → 55/77/100)。宣言した制限 (Wave 25 持ち越し): (1) ramp 付きクリップの長さは変わりません。(2) 速度 > 1 で素材が尽きた後の通常プレビューは、素材に余りが無ければ一時停止 seek で直前の seek のフレーム (A#68) が残り再生は 2 tick でクリップ端へ跳び、余りが有れば out 点の先のフレーム (A#175 / A#210)を見せて再生は 1 tick (728 ms) で次クリップへ跳びます (B2、Step 0 S0-2 (c))。(3) 速度付きクリップの実時間プレビュー再生は絵が速くならず playhead の進みが遅くなります (速度 1.5 で 1 秒に約 0.66 秒ぶん。一時停止 seek の絵と書き出しは速度に従います。S0-2 (b))。(4) time remap と速度ランプを両方持つクリップは、書き出しが remap だけに、通常プレビューは速度だけに従います (CHANGE 6)。(5) 映像だけ dissolve でつないだ速度付きクリップは音声とずれる読みです (G7 (e) 実測 av_offset_ms=178、F45。S0-2 (e3) の再生速度遅れとは未分離)。(6) 速度ダイアログは A1 の ramp を V1 と同じ番号のクリップに書きます (F14)。(7) roto / mask / auto-matte / object removal / deflicker の編集ツールが開く素材フレームは速度を見ません (F35 (iii))。(ramp-export 8 gates の G1-G5、stabilizer-export G15)
- 書き出し例外 (US-2402): 順方向の top-level クリップで「音声を速度に追従」(atempo フラグまたは環境変数強制) が ON かつ一定速度の speed ramp を持つとき、書き出し音声をプレビューミキサーと同じく pitch ごと resample してタイムライン長で切り、末尾の fade をカットの手前に置きます (audio passthrough も外します)。変わらないもの (byte 同一): atempo OFF、恒等ランプ、逆再生 (書き出しは atempo で pitch 保持、プレビューは resample)、一様速度 (ramp 無し)、ネストされた entry。一定でない ramp は警告 (qWarning) を出して ramp 無し (1x) で書き出します。宣言した制限 (Wave 25 持ち越し): (1) 書き出し音声が速度に従うのは「音声を速度に追従」が ON のクリップだけで、OFF のクリップと一様な速度のクリップの音声は元の速さ (1x) のままです。一様な速度 2.0 の順方向クリップの書き出し音声は後ろのクリップに 2 s 被ります (S0-2 (h)、B5)。(2) プレビューの音声は一時停止ミキサー (renderPcmForTest) でクリック位置と pitch を確認しましたが、実時間プレビュー再生中の音声同期は未計測です。(3) 速度 > 1 のクリップの音声の fade は素材の終わりに付き、dissolve の借りた handle が尽きると音声は無音になります。(4) 音声の速度係数は [0.1, 10] にクランプされますが映像は未クランプです。(ramp-export 8 gates: G6-G8)
- 書き出し例外 (US-2407。VEDITOR_HDR_EXPORT16 を有効にした書き出しだけ): トラックマットの無いフレームに有効なブレンド層 (VFX 素材の V2 以上) が有る時も、16 bit 経路 (trackmatte16::composeExport、Normal 層を奥から手前へ積み、V1 を最後に置き、その後にブレンド層を昇順) で合成し、ブレンド無しの 16 bit 枝と同じ入力変換 (IDT) と出力トーンマップ (ODT) を当てます。フラグ OFF の 8 bit 経路は byte 同一です。VEDITOR_HDR_EXPORT16 でブレンド層の有るフレームの色が変わる 3 つの場合: (A) SDR の 16 bit 丸め差 (例: (99,101,164) → (100,101,163))、(B) ODT 有効時の linear ブレンド + トーンマップ適用 (例: (117,137,92) → (166,170,144))、(C) IDT 有効時の色空間変換 (例: Rec.2020 ブレンド層の変換)。宣言した制限 (Wave 25 持ち越し): (1) adjustment layer の有るフレームは hdr16 でも 8 bit 経路のままです。(2) F47 の 3 種 (VEDITOR_HDR_MATTE16 のみ + ODT のマット無しフレーム、VEDITOR_HDR_EXPORT16 のみ + ODT のマット有りフレーム、adjustment layer の有るフレーム + ODT) ではトーンマップが掛かりません (S0-7 (g) で 3 種を実証、G10 (d)(e) に記録)。(matte16-parity 10 gates: G10)
- プレビュー変更 / 操作の結果が変わる (US-2400。書き出しは変わりません): 入れ子シーケンス参照・shape clip・非表示 clip を持つプロジェクトの SSOT 区間で、一時停止 seek (または previewSeek) によって復号器が playhead より後ろに残っていたとき、次の順再生 tick・1F→ (stepForward)・有効な clip-local CPU FX の合成の直前に復号器を playhead まで同期します (上限 60 フレーム、EOF と遠方 target の再同期を止める guard (c3)/(c4) 付き。一時停止 seek 自体は変えません)。これにより、Wave 23 の既知の制限 (A8) であった shape / 非表示 clip 区間での一時停止 seek 直後の再生開始の約 0.9 s 停止・1 フレーム戻りと、キーフレーム + 10 フレーム境界での停止、および同区間での clip-local CPU FX 再描画の古いフレームを解消しました。挙動変更・宣言した制限: (1) shape / 非表示 clip 区間の 1F→ の後の playhead が 1 フレーム先になる場合があります (CHANGE 4: G16 (e2) 22f → 23f、shape out 45f → 46f)。(2) plain (非 SSOT) 区間の一時停止 seek の後の clip-local CPU FX 再描画は古いフレームを合成し (CHANGE 3、Wave 25)、plain の非 precise seek (previewSeek) 後の再生開始は約 0.4 s 止まります (A3、Wave 25)。(stabilizer-export 17 gates: G17)
- プレビュー変更 / 操作の結果が変わる (US-2403。書き出しは変わりません): 前の entry の中から entry 境界に達する 1F→ (stepForward) が、plain 経路で古い entry の末尾を越えたまま残る場合も、SSOT 経路で playhead がフレーム格子に揃わず境界の手前に残る場合も、次の entry の先頭フレームと開始 playhead に正しく着地します (SSOT 区間の 1F→ の playhead はフレーム格子に揃います)。Wave 23 の制限「stepForward で entry をまたいだ直後の 1 フレーム前の表示」を解消しました。宣言した制限 (Wave 25 持ち越し): gap への一時停止 seek は次のクリップの先頭フレーム (B#70) を表示して renderFrameAt (空) と食い違い、そこからの 1F→ は B#70 を飛ばして B#71 へ進みます (G18 (d3))。(stabilizer-export 18 gates: G18)
- 検証 pin (US-2404。製品コード変更なし): overlap の中で SSOT 区間から 1F→ で外へ出る時と、SSOT 区間の末尾フレームから一時停止 seek 後に再生で外へ出る時の表示状態が直接 seek と一致することを pin し、G16 (f) の shape play-out 比較を gate に昇格しました (境界をまたぐ最初の再生 tick 1 では baked=1 のままで、tick 2 で baked=0 に戻ります)。(stabilizer-export 19 gates: G19)
- 操作の結果が変わる (US-2405。書き出しは変わりません): ドラッグ変形とモーション変更の undo burst が交互に到着した時、もう一方の種類の生きている burst を先に確定してから新しい burst を始めます。motion → drag → motion の交互操作が書込み順に 3 つの undo 点になり (Wave 23 の交互 burst 制限を解消)、motion → drag → MCP undo では直前の motion 点が取り消されます。(unsaved-prompt 16 gates: G16)
- 操作の結果が変わる / 入力 (US-2406。書き出しは変わりません): MainWindow の平文 fromJson 3 箇所 (クリップ名の mask Bezier payload・gradient プリセット・保存済み workspaces) を jsonclamp::parseWithClampFallback に置き換え、倍精度に収まらない数値リテラル (1e400 / 1e-400 など)を含んでも全体が落ちずに読めるようになりました (範囲内の入力は従来どおり。Wave 23 の平文 fromJson 制限を解消)。(project-persist 18 gates: G18)
- 開発用 (US-2408 / US-2420): 文書内の path:line / path:line-line および段落内継続参照 :line を機械照合する scripts/doc_ref_check.py (scripts/doc_ref_anchors.txt、scripts/doc_ref_allow.txt、--self-test 0 failed) を追加し、README と 2 ガイドの全参照を exit 0 (NO_LITERAL 0 / UNPARSED_COLON_NUMBER 0 / MALFORMED_REF 0) にしました。累積レビュー (US-2420) で C-01 (fixedPointFades の適用条件を ramp 段の有無と一致) と C-02 (同一 entry 内の 1 フレーム未満の後方 seek で m_unreachedSyncUs を解除) を修正し、C-03 (CPU プレビューの Echo / RollingShutter の借りたトランジション区間) と Wave 25 持ち越し一覧を .omc/state/wave25-carryover.md に記録しました。
- 性能項目 A7 (Wave 25 持ち越し): SSOT の一時停止 seek / 1F→ の所要 ms は Wave 23 のままです。Step 0 (S0-4) の実測で、renderFrameAt の ms は 1920x1080 と 960x540 でほぼ同じであり費用は描画解像度でなく復号 (キーフレーム距離の鋸歯) にあると判明したため、プレビュー解像度の SSOT という前提を見直して Wave 25 に送りました。
- OTIO (Wave 21 の US-2012 の書き出しは Wave 24 で変えていません): DaVinci Resolve 18 以降での .otio の直接の読み込みと、Premiere Pro での adapter 経由の読み込みは未検証のままです (外部アプリが手元に無いため)。検証済みなのは scripts/otio_validate.py (opentimelineio) が読めた結果だけです。
- selftest: 新しい suite は ramp-export (8 gates: G1-G5 = US-2401、G6-G8 = US-2402) です。gate 数が増えた suite は stabilizer-export 16 → 19 (G17 = US-2400、G18 = US-2403、G19 = US-2404)、unsaved-prompt 15 → 16 (G16 = US-2405)、project-persist 17 → 18 (G18 = US-2406)、matte16-parity 9 → 10 (G10 = US-2407) です。不変: nest-sequence (16)、connected-clip (45)、brush-export (18)、special-composite (24)、fxgrain-echo (16)、text3d-export (10)、hdr-export16 (8)、matte-export (5)、hdr-composite-math (6)、blend-images (3)、extrude-mesh (7)。全 285 名のフィルタ掃引は verified 170, mismatch 0, unverified 115, no-declaration 0 (FAIL 0、383.5 s)。render-fixture (15) / audio-fixture (23) / persist fixture (3) は基点 c0b7dfd と IDENTICAL (43/43 rc=0) です。
- Wave 24 で行わなかったもの (実装済みではありません。Wave 25 へ送ります): 速度 > 1 のクリップ端のプレビュー挙動 (B2)、トランジション借り原点と映像だけ dissolve の A/V ずれ (B8 / F45)、速度付きクリップの実時間プレビュー再生の遅れと再生中のプレビュー音声同期 (S0-2 (b))、time remap + 速度ランプのプレビューと書き出しの統一 (CHANGE 6)、一様速度 2.0 順方向クリップの書き出し音声 (S0-2 (h)、B5)、音声速度クランプ [0.1, 10] と映像の統一、一定でない ramp の音声・逆再生の音声 pitch 方針・A1 ramp index (F14)・ネストと ramp (B6)・編集ツールの素材フレーム写像 (F35 (iii))・速度 > 1 の fade 位置、F47 の 3 種のトーンマップ未適用、CPU プレビューの Echo / RollingShutter の借り原点 (C-03)、plain 区間の clip-local CPU FX 古いフレーム (CHANGE 3) と非 precise seek 停止 (A3)、gap への seek と 1F→ (G18 (d3))、SSOT 復号の高速化 (A7 / S0-4)、Echo 過去フレームへの 3D テキスト、再生中ブラシ全クリップ描画、ヌルの子の 3D 追従、MOGRT、ジェネレーター / OTIO 読み込み / AAF、clip mask のある特殊合成、未知キー保存保持、Resolve / Premiere での OTIO 読み込み検証 (未検証。検証済みは scripts/otio_validate.py だけ) です。
- Wave 24 で宣言した制限 (一覧): ramp 付きクリップの長さ不変、速度 > 1 の素材尽き後のプレビュー端 (B2)、速度付きクリップの実時間プレビュー再生の速さ (約 0.66x @ 1.5x) と再生中のプレビュー音声未計測、time remap + ramp のプレビュー ≠ 書き出し、一様速度 2.0 順方向クリップの書き出し音声 2 s 被り、一定でない ramp の音声 1x (警告)、A1 ramp の V1 同番号書込み、ネストの ramp 非適用 (読解)、編集ツールが開く素材フレームの ramp 非適用、速度 > 1 の音声 fade 位置と dissolve handle 尽き無音、借りた始点での映像だけ dissolve の A/V ずれ、adjustment layer ありフレームの 8 bit 維持と F47 の 3 種、SSOT 1F→ の playhead +1f 変化 (CHANGE 4)、plain 区間の CPU FX 古いフレームと非 precise seek 0.4 s 停止、gap への seek と 1F→ (G18 (d3))、SSOT 再生の tick 1 での baked=1 (tick 2 で 0)、A7 の ms 据え置き、OTIO の Resolve / Premiere 直接読込未検証、および Wave 22 / 23 から残る制限 (旧ファイル stabilizer 寸法、非 16:9 プロキシ比率、PiP keyed 層のブラシ overlay、通常プレビューの matte 非適用、ライブ GPU matte の blend 非適用、hdrmatte16 + ODT の linear blend、ネスト逆再生と skim ms、1D LUT 再標本化、V1 warp 近似、特殊合成の調整 clip、時刻行無し block の 10-->20 警告、\\.\ デバイスパス、offscreen は参考値) です。

Wave 23 の変更 (既存プロジェクトにも効くもの。書き出しの結果が変わるものは「書き出し例外」と明記します。書き出し例外は US-2300 / US-2303 / US-2304 / US-2310 の 4 つだけで、ほかは保存形式・操作の結果・プレビュー・入力・開発用 selftest の変更です (US-2306 は保存 byte、US-2309 は出力 byte が不変です)。US-2300..US-2310 の 11 story を全て実装し、Wave 24 に送った story はありません。ほかに累積レビュー (US-2320) と、この文書 (US-2321) があります。MCP ツールは 61 本 (G1..G208) のままです):

- 書き出し例外 (US-2300): stabilizer のキー (stabilizerKeyframes) を持つ層は、トラックにも入れ子の深さにも関わらず、tlrender::renderFrameAt と一時停止中の特殊合成 (MainWindow::buildSpecialClipComposite) で安定化されます (stabwarp::applyForExport の V1 / sequenceDepth の guard を外しました)。入れ子の子は、子自身の素材時刻で key を引きます。対象は、書き出し (ライブも書き出しキューも)、特殊合成、renderFrameAt を使う操作 (現在のフレームの書き出し・コピー・静止画の保存・MCP の frame 描画) です。特殊合成のブラシの stabilizer の record は、bound な clip がどのトラックに有ってもその clip から取ります。変わるケースは、V2 以上か入れ子の中の clip に stabilizer のキーを持つプロジェクトだけです (V1 の clip だけにキーを持つプロジェクトと、キーの無いプロジェクトは変わりません。render-fixture は基点 0335b53 の 15 ファイル、audio-fixture は 23 ファイルが IDENTICAL です)。宣言した制限: 変形 (PiP) した keyed な層に bound したブラシの overlay は、層の変形を追わず全画面の座標で warp されます (V1 の変形した keyed 層も同じです)。(stabilizer-export 14 gates: G5 (a)(d) を新しい契約に書き換え、G13-G14)
- プレビュー変更 (US-2300 / US-2301。書き出しは変わりません): US-2300 で、timeline renderer (renderFrameAt) が描くプレビューの 6 経路 (順再生の tick、一時停止の表示、キー変更後の再描画、still-compare の表示、プロジェクトカメラ、onion の過去フレーム) が書き出しと同じ画素 (最大差 0) になり、V2 以上と入れ子の子のキーも効きます。US-2301 で、それ以外の通常のプレビュー (VideoPlayer 自前の warp。一時停止と、単層・多層の再生) でも、キーを持つ全ての層を、その entry の復号が使った時刻 (VideoPlayer::entryLocalPositionUs。逆再生と速度 ramp を見ます) で 1 回だけ warp します。単独の active な層はトラックを問わず GL の uStab、多層は CPU で焼き込みます (US-2300 が V1 に限っていた guard は外しました)。宣言した差: 速度 ramp を持つ keyed な clip では、プレビューは復号器の ramp 後の素材時刻でキーを引き (ramp 1.5 の fixture で x = 52 px)、renderFrameAt (= 書き出し) は動画の速度 ramp を適用しないので ramp 前の時刻で引きます (x = 48 px)。プレビューと書き出しの食い違いは Wave 24 (US-2401 / US-2402) で top-level クリップの書き出しに速度ランプを適用して解消しました (詳細は「Wave 24 の変更」)。(stabilizer-export 15 gates: G15)
- 操作の結果が変わる (US-2300 / US-2303): プラナートラッカーは、キーを持つ上位 track か入れ子の子が映る区間で、安定化済みの frame を解析します (renderFrameAt が解析に渡す絵が書き出しと同じになるため。matte + VFX blend の frame も同じです)。Wave 22 の exe で採った tracking data とは値が変わります (採り直しは自動では行いません)。
- プレビュー変更 / 操作の結果が変わる (US-2302。書き出しは変わりません): 入れ子のシーケンス参照か shape clip が active な区間の、一時停止 seek・frame step (1F→)・entry の境界・シーケンスの変更の後の表示を、timeline renderer (renderFrameAt。書き出しと同じ絵) が描きます (VideoPlayer の nestedSequencePreviewMode 1 本で振り分けます。従来は逆再生の参照だけでした)。子の stabilizer のキー・速度 ramp・time remap が、一時停止中も書き出しと一致します。新しく回した区間の seek は復号器を目標まで進めて表示だけ抜き、SSOT の区間の 1F→ は順再生の tick 1 回と同じ並びで 1 frame 進めるので、次の再生や 1F→ は従来と同じ frame から続きます (復号器の位置は従来と同じです)。active な entry の中で SSOT の区間から外へ出る 1F→ だけは seek します。overlap で SSOT の区間から外へ出る 1F→ は従来どおりです。一時停止中にダイアログの FX のプレビューを出した時は、表示した frame に FX を当てた平坦化の合成で描き (古い frame ではありません)、FX を外すと SSOT の表示に戻ります。代償: 1080p の renderFrameAt が 1 回増えるので、一時停止 seek と 1F→ が重くなります (中央値の増分。light な素材のネスト: seek +93.9 ms (39.9 → 133.8)、1F→ +111.6 ms (7.5 → 119.1)。33 Mbps の素材: seek +348.1 ms、1F→ +445.8 ms。非表示 clip を持つプロジェクトの 1F→: light +219.9 ms、33 Mbps +779.9 ms。どれも基点の試作の増分の 1.5 倍以内です)。この ms は Wave 24 Step 0 (S0-4) で復号が支配的と判明したため Wave 25 に送りました (「Wave 24 の変更」)。逆再生は多層合成をしないので従来のままで、入れ子のサイドカーも子の安定化も効きません。skim (シークバーのドラッグ) は書き出しと同じ絵になります (サイドカーの差 0)。逆再生と skim の ms は測っていません。(stabilizer-export 16 gates: G16。本 Wave の判断 A7 は、利用者の明示判断ではなくオーケストレータ判断 (W23-A2) で推奨案を採りました)
- 既知の制限 (Wave 23 時点の記録。判断 A8): 非表示の clip が 1 つでも有るプロジェクトは、全区間の一時停止 seek を timeline renderer が描きます (従来から)。shape clip は、その clip が active な区間だけです (従来から)。この区間での一時停止 seek 直後の再生開始停止 (約 0.9 s 停止・1 frame 戻り・境界停止) と同区間の clip-local CPU FX 再描画は Wave 24 の US-2400 で解消し、stepForward で entry をまたいだ直後の 1 frame 前の表示は Wave 24 の US-2403 で解消しました (詳細は「Wave 24 の変更」)。(判断 A8 も、利用者の明示判断ではなくオーケストレータ判断 W23-A2 です)
- 書き出し例外 (US-2303): トラックマットの有る frame でも、VFX 素材 (isVfxFootage) の V2 以上の clip の実効ブレンドを効かせます (従来は、マットの有る frame は書き出しも特殊合成もブレンドを捨てて Normal で描いていました)。trackmatte::composite は、Normal の層を従来どおり積んだ後に、ブレンドの層を自分の matte で切ってから昇順に LayerCompositor::blendImages で重ねます (matte は blend の前。利用者決定 B1 (b))。ブレンドの層が無い frame は従来の loop のままです。マット + VFX のブレンドを持つ frame は特殊合成の経路に乗り、ブラシのプレビューにも blend が出ます。書き出しと特殊合成は同じ規則です。呼び手が無い LayerCompositor::compositeFrame の Normal 以外の層も同じ規則になります。変わるケースは、トラックマットと Normal 以外のブレンド (VFX 素材) を同じ frame に持つプロジェクトだけです (render-fixture / audio-fixture は IDENTICAL)。宣言: 既定の通常プレビュー (再生中の CPU 合成) は matte の kernel (trackmatte::composite) を呼ばず、matte の有る frame は書き出しと一致しません (VEDITOR_GPU_COMPOSITE=1 の時は、ブレンドの無い matte frame が GPU 合成に入ります。US-2303 の実測: どちらの設定でも再生 tick の絵は書き出しと最大差 140、VFX Multiply を持つ frame は 153 → 68)。一時停止中の特殊合成だけが書き出しと一致します。(special-composite 24 gates: G18 を書き換え、G23-G24)
- 書き出し例外 (US-2304。hdrmatte16 を有効にした書き出しだけ): 有効なブレンドを gpucomposite::LayerDesc に ordinal で運び、trackmatte16::composeExport が matte + blend の frame の blend を、8 bit の kernel と同じ順序 (matte の後、Normal の層の後に昇順) で、LayerCompositor の channel 式を 16 bit のまま当てます。ブレンドの層が無い frame は従来と byte 同一です。一般的な fixture での 8 bit との差は最大 2/255 (記録値で、判定には使いません)。ODT を有効にした時は linear で blend するので、8 bit の経路と数値が違います (Screen の例で 30/255。宣言で、判定しません)。宣言: matte の無い frame にブレンドの層が有る時は、hdr16 の書き出しでも 8 bit の blendImages で合成します (Wave 23 時点の利用者決定 W23-F。matte の無い frame の 16 bit blend は Wave 24 の US-2407 で VEDITOR_HDR_EXPORT16 下に対応しました)。ライブの GPU の matte プレビューは blend を読みません。(matte16-parity 9 gates: G9)
- 書き出し例外 (US-2310): 長い文字列が押し出しの頂点予算 (200 万) を超えた時、ベベルの段数を 1 ずつ減らして入る最大の段数でベベルを残します (1 でも入らない時だけベベル無し)。警告に縮小を書きます (「bevel segments N -> k」または「no bevel」。既存の警告文の末尾に足します)。従来は頂点予算を超えると、1 段も試さずにベベルを外していました。段数が 40000 を超える設定は従来どおりベベル無しです。変わるケースは、頂点予算を超える長い 3D テキストだけです (render-fixture / audio-fixture には含まれず IDENTICAL)。(extrude-mesh 7 gates: G7 を書き直し)
- 操作の結果が変わる (US-2307): 倍精度に収まらない数値 (1e400 など) の clamp を jsonclamp (src/JsonNumberClamp.cpp) に出し、ProjectFile::parseProjectJson に加えて、シーケンスの store (timeline_nesting::decodeSequenceStoreObject の 4 段)・共同編集の import・テンプレートの metadata の読み込みにも使います。素の parse が失敗した時だけ clamp するので、範囲内の入力は従来と同じです。HEAD では、範囲外の literal を持つ store は空になり、import は拒否され、テンプレートは一覧から消えていました。今は読め、clamp した個数をログに出します (qWarning「jsonclamp: clamped N …」)。clamp 後の値で保存するので、その後の保存の値は clamp 後になります。1e400 と構文の誤りを両方持つ共同編集の import は、構文の誤りの方の文言 (「JSON parse error: …」) で失敗します (従来は数値の誤りの文言でした)。宣言 (Wave 24 で解消): Wave 23 時点で対象外だった MainWindow の 3 箇所の fromJson (mask-bezier・gradient プリセット・workspaces) は Wave 24 の US-2406 で jsonclamp 対応しました。(project-persist 17 gates: G16-G17)
- 操作の結果が変わる (US-2308): Timeline::absorbIntoCurrentUndoPoint が、現在の点を置き換える前に、生きているドラッグ / モーションの undo burst を確定します (先頭で aboutToSaveUndoState を鳴らします)。ドラッグ変形やモーションの直後 300 ms 以内にトラックマットやバスのルーティングを変えても、undo 1 回で drag 前に戻り、burst の点が上書きされません (従来は burst の点が落ちました)。宣言 (Wave 24 で解消): Wave 23 時点の交互の burst (変形 → モーション → 変形) は Wave 24 の US-2405 で書込み順に別々の undo 点になるよう解消しました。(unsaved-prompt 15 gates: G15)
- 保存形式 (US-2306。保存 byte は変わりません): ProjectFile の save / toJsonString と load / fromJsonString が、JSON を組む本体と読む本体を 1 本ずつ共有します (ファイルは字下げ + QSaveFile、文字列は compact のまま)。保存した bytes、エラーの結果、public の署名は同じです (基点の exe との cmp で確認)。(project-persist G15)
- 出力 byte は不変 (US-2309): LayerCompositor::blendImages は、256x256 画素以上の画像で行を帯に割って global の thread pool で並列に当てます (帯は idealThreadCount と高さ / 64 の小さい方。pool が詰まっていても呼び元の thread だけで終えます)。全ての blend mode で直列の loop と byte 同一で、定数 sha で固定します (blend-images 3 gates)。1080p の Multiply で中央値は直列 31.45 ms → 帯並列 5.07 ms、Overlay 系は 59.46 ms → 6.81 ms (24 スレッド)。特殊合成のブレンド 1 レイヤーあたり約 22 ms の CPU ブレンドは、この分短くなります。
- 開発用 (US-2320): brush-export の G14 の期待を、VFX Multiply の clip が matte の有無に関わらず特殊経路を取る製品の挙動に合わせました (製品は変わりません)。Wave 24 の持ち越しは .omc/state/wave24-carryover.md です。
- OTIO (Wave 21 の US-2012 の書き出しは Wave 23 で変えていません): DaVinci Resolve 18 以降での .otio の直接の読み込みと、Premiere Pro での adapter 経由の読み込みは未検証です (外部アプリが手元に無いため)。検証済みなのは、scripts/otio_validate.py (opentimelineio) が読めた結果だけです。
- selftest: 新しい suite は blend-images (3 gates。needsQApplication = false) です。gate 数が増えた suite は、stabilizer-export 12 → 16 (G13-G14 = US-2300、G15 = US-2301、G16 = US-2302。G5 (a)(d) は書き換え)、special-composite 22 → 24 (G23-G24。G18 は書き換え)、matte16-parity 8 → 9 (G9)、nest-sequence 14 → 16 (G15-G16 = ネストのサイドカーの pin。製品は変わりません。US-2305)、project-persist 14 → 17 (G15 = 保存の 1 本化、G16-G17 = 範囲外の数値の clamp)、unsaved-prompt 14 → 15 (G15 = absorb の前の burst) です。extrude-mesh は 7 のまま (G7 を書き直し)。connected-clip (45)、brush-export (18)、TlrCompose16 (8)、precompose-e2e (4)、lut-gl (7)、still-compare (5)、clip-sidecar (21) の gate 数は変わりません。render-fixture は基点 0335b53 の 15 ファイル、audio-fixture は 23 ファイルが IDENTICAL です (この fixture には、stabilizer のキー・シーケンス参照・トラックマットのキー・Normal 以外の blend mode・頂点予算を超える 3D テキストが含まれません)。ネストの子の parked roto / matte / parent のサイドカーは、順再生・一時停止 seek・frame step・再描画のプレビューでも書き出しと同じに効きます (US-2305。逆再生と pushAnimatedHslPreview (色のプレビューの push) は対象外で、サイドカーの食い違いは宣言のままです)。
- Wave 23 で行わなかったもの (Wave 24 の結果: A8 の再生開始停止は US-2400、動画と音声の速度 ramp 書き出し W23-E は US-2401 / US-2402、matte 無しの 16 bit blend W23-F は US-2407 で解消しました。残りは Wave 25 へ送ります): 一時停止 seek / 1F→ の SSOT 描画の高速化 (A7。S0-4 で復号が支配的と判明)、Echo の過去フレームへの 3D テキスト、再生中のブラシの全クリップ描画 (1080p で 1 フレーム約 252.5 ms)、ヌルの子の 3D 追従、MOGRT、ジェネレーター / OTIO の読み込み / AAF、clip mask のある特殊合成、監査の残りの Low (未知のキーを保存で落とす件)、Resolve / Premiere での OTIO の読み込みの検証 (未検証。検証済みは scripts/otio_validate.py だけ) です。
- Wave 23 で宣言した制限 (一覧): 旧ファイルの stabilizer 寸法の近似 (再解析まで)、16:9 以外の素材をプロキシで再生した時の stabilizer の縦横比、変形 (PiP) した keyed 層に bound したブラシの overlay、既定の通常プレビューは matte frame で matte の kernel を呼ばないこと、ライブの GPU の matte プレビューは blend を読まないこと、hdrmatte16 + ODT の blend は linear、matte の無い frame の blend (Wave 24 US-2407 で解消)、交互の undo burst (Wave 24 US-2405 で解消)、利用者ローカルの設定 3 箇所の fromJson (Wave 24 US-2406 で解消)、ネストの逆再生と skim の ms、overlap で SSOT の区間から外へ出る 1F→ と区間の端から再生で外へ出る時の baked mode は正しい (Wave 24 US-2404 で確認)、stepForward の entry 境界の 1 frame 前の表示 (Wave 24 US-2403 で解消)、通常のプレビューの一時停止 seek 358 ms / 1F→ 189 ms (1080p。従来から)、1D LUT の再標本化 (GL_MAX_TEXTURE_SIZE 超のプレビューだけ)、V1 の層を fit / VFX の後に揺らす近似、特殊合成の調整 clip は effects だけ、時刻行の無い block の 10-->20 の警告、\\.\ のデバイスパスは常にオフライン、offscreen は参考値です。

Wave 22 の変更 (既存プロジェクトにも効くもの。書き出しの結果が変わるものは「書き出し例外」と明記します。書き出し例外は US-2207 の 1 つだけで、ほかは保存形式・操作の結果・プレビュー・UI・入力・開発用 selftest の変更です。US-2200..US-2204 と US-2206..US-2216 の 16 story を実装し、US-2205 (上位トラックと入れ子の中の安定化) は実装せず Wave 23 に送り、Wave 23 の US-2300 / US-2301 / US-2302 で実装しました (「Wave 23 の変更」)。ほかに累積レビュー (US-2220) と、この文書 (US-2221) があります。MCP ツールは 61 本 (G1..G208) のままです):

- 書き出し例外 (US-2207): 非アクティブなシーケンスの旧形式の time remap の表 (クリップに inline のカーブが無い旧ファイル) を、読込時に store clip の inline カーブ (timeRemapCurve) へ補完します (ProjectFile::applyLegacyTimeRemapToStores 1 本を load と fromJsonString の末尾で呼びます。書き出しキューが持っていた私的な補完は削除しました)。ライブのタイムラインの書き出しでも旧形式の表が効くようになり、書き出しキューの file job と一致します (Wave 21 では、開いた後に保存しないで行うライブの書き出しには効きませんでした)。変わるケースは、旧形式の time remap の表を持つ非アクティブなシーケンス (入れ子で参照されるものなど) を含む旧ファイルのライブの書き出しだけです。保存形式 (版 2 のまま): そのような旧ファイルは、開いた後の最初の保存で store clip に timeRemapCurve が書かれ、旧形式の表も残ります (旧 exe は新しいキーを無視します)。書き出しキューの file job と、旧形式の表を持たないプロジェクトは変わりません (project-persist 14 gates: G14)。
- プレビュー変更 (US-2200 / US-2201。書き出しは変わりません): GL のプレビューの LUT を書き出し (applyLut) と ±2/255 以内で一致させます。3D LUT は texel 中心 ((c*(N-1)+0.5)/N) で標本化し、DOMAIN_MIN / DOMAIN_MAX は shader が色を domain で変換してから引くので、元の 3D の表をそのまま texture に上げます。1D LUT は全点を N x 1 の RGB32F texture に上げ、チャンネルごとに texel 中心で引きます。Wave 21 の toGpuGrid (1D と非既定 domain の LUT を 3D 格子に畳む処理) と setLutTexture は削除しました。宣言した制限: 1D LUT の点数がその環境の GL_MAX_TEXTURE_SIZE を超えると、プレビューだけその幅に再標本化します (書き出しは全表を使います)。(lut-gl 6 gates: G1-G3 = 3D の texel 中心と DOMAIN、G4-G6 = 1D の全点と再標本化。実 GL が必要。lut-import 12 gates: G12 を書き直し)
- プレビュー変更 (US-2202。書き出しは変わりません): stabilizer の GL の行列と CPU の揺れを、プロキシなどのアップロードした寸法でなく、解析時の source 寸法で作ります。解析時の寸法は ClipInfo の stabilizerSourceSize に持ち (MotionStabilizer::analyzeFile が返す復号寸法)、PlaybackEntry で GL まで運びます。保存形式 (版 2 のまま): キーを持つクリップだけ、プロジェクトに任意のキー stabilizerSourceSize ([幅, 高さ]) を書きます (旧 exe は未知のキーとして無視します)。プロキシで再生しても揺れの量が書き出しと一致し、フレーム寸法が変わった時はその表示の中で行列を作り直すので、変わった直後のフレームから正しい行列です。特殊合成の層とブラシの寸法も同じ寸法を使います。宣言した制限: (1) stabilizerSourceSize を持たない旧ファイルは、クリップを再解析するまで、通常のプレビューも特殊合成も復号した寸法で近似します (書き出しは従来どおり)。(2) プロキシは常に 640x360 なので、16:9 以外の素材をプロキシで再生すると、縦横の移動量の比が書き出しと違います。素材を差し替えると stabilizerSourceSize は消え、再リンクと trim では変わりません。比較表示 (still-compare) を抜けた直後の二重の揺れは、調査の結果 Wave 21 の HEAD では再現しませんでした (コードは変えず、stabilizer-export G9 で固定しています。stabilizer-export 12 gates: G7-G9)。
- プレビュー変更 (US-2203。書き出しは変わりません): 通常のプレビューで V2 以上の層または文字 / 字幕のオーバーレイがある時は、V1 の層 (sequenceIdx が active entry の層) のコピーだけを CPU で安定化し、黒い canvas と上の層は揺らしません (Wave 21 までは、焼き込んだ合成全体を V1 の行列で揺らしていました)。「V1 の安定化は焼き込み済み」という事実は画像と一緒に運び (displayFrame → 最後のソースフレーム → 合成フレームの cache)、GL には CPU で揺らしたフレームの時だけ空のキーを渡します。V1 だけの時は従来どおり GL が書き出しと等価に揺らします。無効化した clip を含むタイムラインなどで通る一括描画 (SSOT) 経路で、キー付きの V1 が二重に揺れていたのも解消しました。宣言: V1 の層を fit / VFX の後に揺らすので、contain / cover の枠は近似です。参考値 (gate にしません): 1920x1080 の V1 の warp (warpClampToEdge、ARGB32_Premultiplied) は 5 回平均 28.4 ms です。(stabilizer-export G10-G11)(Wave 22 の時点です。Wave 23 の US-2301 から、キーを持つ上位の層もそれぞれのキーで安定化します。「Wave 23 の変更」)
- プレビュー変更 (US-2204。書き出しは変わりません): V1 のクリップが clip-local の CPU FX (エコーなど) を持つ時、プレビューも書き出しと同じ安定化 → FX の順にします。Echo は各 sample をその sample 自身のソース時刻の行列で揺らし、この時 GL には空のキーを渡します。Echo は常に clip-local の CPU 経路を通る (gpuPreviewSupportsEffect が除外する) ので、GL 側の Echo は対象外です。(stabilizer-export G12)
- プレビュー変更 (US-2206。書き出しは変わりません): 一時停止中の特殊合成 (ブラシ / マット / ブレンドの表示) にも、書き出しと同じ関数 (tlrender::applyAdjustmentClipsAtTrack と tlrender::applyAdjustmentLayers) と同じ z 順で、調整 clip と調整レイヤーを当てます。マット無しの Normal の重なりはトラックを後ろから 1 本ずつ描き、各トラックの z 位置で調整 clip を当て、global の調整レイヤーを最後に当てます (マットのある時は合成の後に当てます)。特殊合成の表示中は GL の grade が切れているので、grade は CPU で当てます。調整 clip の grade は effects だけです (ClipInfo の colorCorrection の値は、調整 clip では書き出しでも効きません。既存の挙動です)。global の調整レイヤーが有効な時刻は、書き出しと同じく透明域が不透明になります。調整 clip が無いフレームは単一の合成のままです。特殊合成を使うかどうかの判定は変えていません。書き出しは closure を free 関数に委譲しただけで、render-fixture は IDENTICAL です。宣言: clip mask のある特殊合成は従来経路のままです (マット + 実効ブレンドの併用は、当時は従来経路でしたが、Wave 23 の US-2303 から特殊合成が描きます。「Wave 23 の変更」)。(special-composite 22 gates: G21-G22)
- 操作の結果が変わる (US-2208): ファイルを開く・自動保存の復元・最近使ったファイル・.veditor のドロップは、ファイルを適用する前にトラックを既定の本数 (映像 1 本・音声 1 本) に戻してから始めます (MainWindow::applyLoadedProjectData の先頭。ファイルの sidecar が Timeline に入る前です)。前のセッションの余りのトラックは残りません (Wave 21 は新規プロジェクトだけ既定に戻しました)。ファイルにあるトラックの本数・名前・色・mute / solo / lock / hide とトラックごとの sidecar (マットなど) は保たれます。(unsaved-prompt 14 gates: G13)
- 操作の結果が変わる (US-2209): SRT / VTT の取り込みで、(1) BOM 無しの UTF-16 を、1 行目の ASCII の NUL バイトの並びで判定し (厳密な UTF-8 と Shift_JIS の前)、encodingUsed を「UTF-16LE (BOM なし)」または「UTF-16BE (BOM なし)」にして、既存の警告「文字コードを %1 として読みました」を出します (バイト数が奇数なら「。末尾 1 byte を無視しました」を足します)。(2) 時刻の小数部は 1〜3 桁で、右を 0 で詰めます。(3) 時刻行の矢印 (-->) の前後は、空白無し・タブ・全角空白でも構いません。取り込み専用の寛容な解析で、公開の厳密な parseSrtTimestamp と SRT の書き出しは変わりません。宣言: 時刻行が無く、本文に空白無しの矢印だけ (10-->20) がある block は、読み飛ばし警告「N ブロックを読み飛ばしました」に数えます (従来は黙って捨てていました)。メニューの「字幕をインポート (SRT/VTT)...」は従来どおり UTF-8 のみです。(subtitle-import 9 gates: G7-G9)
- 操作の結果が変わる (US-2210): タイムコード焼き込みの設定が undo 点になります。ファイル > タイムコード焼き込み設定… の OK は「タイムコード焼き込み」、MCP の set_project_option (option=timecodeBurnIn) は「タイムコード焼き込み (MCP)」で、undo すると exporter とプレビューの設定が戻ります (既存の sidecarState の undo bridge の projectOptions キー。MainWindow::commitTimecodeBurnInSettings 1 本)。MCP のツールにもダイアログにも明示的な未保存の設定は無くなり (McpEditorTools.cpp の setWindowModified は 0 件)、undo で保存点に戻せば未保存が消えます。これで MCP の編集は全て undo で clean に戻ります (明示的な未保存の残りはありません)。open_project は従来どおり確認しません。(mcp G208)
- 操作の結果が変わる (US-2211): FCPXML の取り込みの後、オフラインの UNC 素材 (offline-<参照> の placeholder) を share ごとに 1 回、UI スレッドの外の専用 pool で確認し、全体で 3 秒の期限内に答えた share の素材を再リンクします。応答した share にあるファイルは正規化した \\server\share\... の実パスに再リンクし、警告を「再リンク: <パス>」に、取り込み完了のダイアログに「再リンク: N 件」を出します。共有は応答するがファイルが無い素材は、通常の欠損素材 (placeholder でなく実パス) として取り込み、警告は「見つかりません: <パス> (共有は応答)」です。応答しない share は従来どおり offline の placeholder で、警告「オフライン素材 (ネットワークパスは確認しません): …」のままです。\\?\UNC\、//server、file://host の形は正規化して確認し、\\.\ のデバイスパスは確認せず常にオフラインです (宣言)。応答しない host の最初の確認は Windows で 20 秒程度かかり得ますが、取り込みは最大 3 秒で戻り、眠っている確認は後続を塞ぎません。取り込み (importer) の結果自体は決定的で、確認は取り込みの後にだけ行います。保存形式の変更: 再リンクした素材の filePath は実パスで保存されます。(fcpxml-import 43 gates: G43)
- 入力 (US-2215): プロジェクトの JSON は ProjectFile::parseProjectJson 1 本で読みます (load と fromJsonString の両方)。倍精度に収まらない数値は、Qt の JSON パーサに渡す前に読込時に clamp します (1e400 は ±DBL_MAX、1e-400 は 0。判定は std::from_chars で locale に依存しません。clamp した個数はログに警告 (qWarning) を出します)。Wave 21 までは 1 つでもあるとファイル全体が読めなかったファイルが開けます (HEAD で開けなかったファイルが開けるだけで、既存の出力は変わりません)。clamp した値は Wave 21 の帯 (speed 1e-7..1e7 など) でさらに矯正されます。読めないファイルは、元のファイルのバイト位置を付けた理由 (errorMessage の「JSON parse error at byte %1: %2」) で開けません。宣言 (Wave 23 の US-2307 で変わりました): 共同編集の共有・テンプレート・sequence store の中の数値は、Wave 23 から素の parse が失敗した時だけ clamp します。MainWindow の 3 箇所の fromJson は対象外のままです。(project-persist 14 gates: G12-G13)
- 操作の結果が変わる (US-2216): ドラッグ変形 (「映像の変形」) と Effect Controls のモーション (「モーションの変更」) の undo 点 (ドラッグを止めて 300 ms 後に確定する burst) は、書込みごとにその時点の Timeline の snapshot を捕まえ (Timeline::captureUndoSnapshot)、burst の確定で Timeline::saveUndoSnapshot が積みます。ほかの編集の saveUndoState の直前に、生きている burst を書込み順に確定します (Timeline::aboutToSaveUndoState)。時間切れの確定と同じ 1 本の commitUndoBurst を通ります。300 ms 以内の続けての編集で、burst の点が落ちたり、2 つの編集が 1 段に混ざったり、重なった 2 本の burst の 2 本目が落ちたりすることは無くなりました (undo 1 段ごとの内容で確かめています)。MCP の undo のような bypass で既に古くなった burst の点は、従来どおり積みません。宣言: (1) 交互の書込み (変形 → モーション → 変形) では、各 burst の点はその burst の最後の snapshot で、最初の書込みの順に並びます。(2) absorbIntoCurrentUndoPoint の吸収の窓は、Wave 23 の US-2308 から、置き換える前に生きている burst を確定します。(unsaved-prompt 14 gates: G14)
- 開発用 (US-2212 / US-2213 / US-2214。製品の挙動は変わりません): selftest::glContextUsable() (SelftestGl.h) を足し、clip-lut は GL の context が無いと gate 10 を skip して異常終了しなくなりました。special-composite は GL を使わない gate 10-13 / 17-20 を GL 無しでも実行し (GL の節だけを守ります)、nest-sequence は「(14 gates)」を宣言して件数を検証できます。offscreen だけの FAIL は、font が解決しない時の text-spacing G2・caption-overlay-builder の check 8・brush-export G4 のテキストのブラシを skip し、camera3d G15 の GL の比較を context の確認の後ろへ移して、閾値を変えずに直しました (caption-overlay-builder の重複した check 番号は 0..18 に直しました)。connected-clip の G26 は snap 線が消えるのを待って安定した窓で判定し、G45 に offset した入れ子の脚を足しました (45 gates のまま)。offscreen の実行は引き続き参考で、合否には使いません (受け入れの証拠は実 GL の windows platform です)。
- OTIO (Wave 21 の US-2012 の書き出しは Wave 22 で変えていません): DaVinci Resolve 18 以降での .otio の直接の読み込みと、Premiere Pro での adapter 経由の読み込みは未検証です (外部アプリが手元に無いため)。検証済みなのは、scripts/otio_validate.py (opentimelineio) が読めた結果だけです。
- selftest: 新しい suite は lut-gl (6 gates) です。gate 数が増えた suite は、stabilizer-export 6 → 12 (G7-G9 = 解析時の寸法、G10-G11 = V1 の層だけ、G12 = FX の順序と Echo)、special-composite 20 → 22 (G21-G22)、project-persist 11 → 14 (G12-G13 = 範囲外の数値と読めない理由、G14 = 旧形式の time remap)、unsaved-prompt 12 → 14 (G13 = 開く時の既定本数、G14 = undo burst)、subtitle-import 6 → 9 (G7-G9)、fcpxml-import 42 → 43 (G43)、mcp 207 → 208 (G208 = タイムコード焼き込みの undo) です。nest-sequence は 14 gates を宣言するようになりました (gate 数は変わりません)。lut-import は 12 のまま (G12 を書き直し)。clip-lut (10)、brush-export (18)、camera3d (17)、connected-clip (45)、clip-sidecar (21)、still-compare (5)、track-ops (32)、autosave (5)、tcburn (9)、gate-tally (14) の gate 数は変わりません。render-fixture は基点 77598aa の 15 ファイル、audio-fixture は 23 ファイルが IDENTICAL です (この fixture には、stabilizer のキー・旧形式の time remap の表・調整レイヤー・UNC の素材が含まれません)。
- Wave 22 で行わなかったもの (当時は実装済みではありませんでした。Wave 23 の結果: 解消したのは、上位トラックと入れ子の中の安定化 (US-2205 → US-2300 / US-2301 / US-2302。当時は書き出しの stabilizer が V1 の層だけに掛かり、入れ子の中は安定化されませんでした)、マット + 実効ブレンドを持つ特殊合成経路 (US-2303 / US-2304。当時はプレビューも書き出しもブレンドを捨てていました)、保存と読み込みの本体の重複 (US-2306)、ブレンドの CPU 負荷 (US-2309)、長い文字列の押し出しの頂点予算 (US-2310)、GL プレビューの入れ子のサイドカー (順再生・一時停止 seek・frame step・再描画は US-2302 / US-2305。逆再生だけ残ります)。残りは Wave 25 へ送ります): Echo の過去フレームへの 3D テキスト、再生中のブラシの全クリップ描画、ヌルの子の 3D 追従、MOGRT、ジェネレーター / OTIO の読み込み / AAF、Resolve / Premiere での OTIO の読み込みの検証 (未検証。検証済みは scripts/otio_validate.py だけ)、clip mask のある特殊合成 (従来経路のままです)。
- Wave 22 で宣言した制限 (一覧): 旧ファイルの stabilizer 寸法の近似 (再解析まで)、16:9 以外の素材をプロキシで再生した時の stabilizer の縦横比、1D LUT の再標本化 (GL_MAX_TEXTURE_SIZE 超のプレビューだけ)、V1 の層を fit / VFX の後に揺らす近似、特殊合成の調整 clip は effects だけ、時刻行の無い block の 10-->20 の警告、\\.\ のデバイスパスは常にオフライン、共有は応答するがファイルが無い素材は通常の欠損素材、範囲外の数値の clamp の対象外 (MainWindow の 3 箇所の fromJson。共同編集の共有・テンプレート・sequence store の中は Wave 23 の US-2307 で解消)、交互の undo burst (absorbIntoCurrentUndoPoint の窓は Wave 23 の US-2308 で解消)、offscreen は参考値です。

Wave 21 の変更 (既存プロジェクトにも効くもの。書き出しの結果が変わるものは「書き出し例外」と明記します。書き出し例外は US-2102 / US-2103 / US-2105 / US-2110 / US-2111 / US-2112 の 6 つだけで、ほかは保存形式・操作の結果・プレビュー・UI・入力上限・新機能の変更です。US-2100..US-2113 の 14 story を実装し、deferOrder で送った story はありません。MCP ツールは 61 本 (G1..G207) のままです):

- 書き出し例外 (US-2102): .cube の 1D LUT は最後の区間 (最後の 2 行の間) も補間し、白が最後の行に届きます。1D LUT を持つ全プロジェクトの白付近の書き出しが変わります (意図した描画変更で、Wave 20 の既知の制限「最後の区間は補間されない」を解消します)。DOMAIN_MIN / DOMAIN_MAX も読み、入力を domain で正規化してから引きます (max が min 以下の domain は拒否します)。非既定の DOMAIN を持つ .cube の書き出しも変わります。3D で既定の domain の LUT は変わりません。プレビュー変更: GL のプレビューは 1D LUT と非既定 domain の LUT を、書き出しと同じサンプラーで標本化した 3D 格子 (toGpuGrid) にして渡します (従来は 1D の表を size の 3 乗の 3D として読み、結果が不定でした)。Wave 22 で変更: GL のプレビューの LUT は texel 中心の補正と DOMAIN の変換を shader で行い、1D LUT は全点を texture に上げます。toGpuGrid の 3D 格子は無くなり、細かい 1D の表と狭い domain の 3D LUT のプレビューのずれも解消しました (「Wave 22 の変更」の US-2200 / US-2201) (lut-import 12 gates: G7 を変更、G8-G12)。
- 入力の上限 (US-2100): PSD (AffinityPsdImporter) の取り込みで、luni (Unicode のレイヤー名) と付加データのブロックの終わりを実ファイルサイズとレイヤー情報の終わりで抑え、Unicode の層名は 65536 文字までにします (超える名前は読まず、層は Pascal 名のままです)。長さを偽った壊れた PSD で巨大なメモリを確保しません (psd-import 7 gates)。
- 入力の上限 (US-2101): NAS など UNC の素材を含む FCPXML は、先に NAS を共有のドライブ文字に割り当ててから FCPXML を書き出し直してください (UNC のままだと、応答する共有は Wave 22 から自動で再リンクされ、応答しない共有はオフライン素材になります。詳細は後述)。FCPXML の要素の入れ子は 128 段までで、超えると「FCPXML の入れ子が深すぎます (上限 128 段)」で読み込みを止めます (従来は 1000 段以上の gap / lane の入れ子でクラッシュしました)。ネットワーク上の素材 (UNC の \\server\share\... と file://host/...。区切りが / や混在の形も同じ。\\?\UNC\ と \\.\ の形もオフライン扱いで、\\?\C:\ はローカル扱い) は取り込みの中では存在を確認せず (応答しない共有では 20 秒以上固まっていました)、オフライン素材 (offline-<参照> の placeholder) として取り込み、警告「オフライン素材 (ネットワークパスは確認しません): <元のパス> → <placeholder>」に元のパスを出します。Wave 22 (US-2211) から、取り込みの後に share ごとに確認して自動で再リンクします (「Wave 22 の変更」)。応答しない share は placeholder のままで、手動で再リンクします。保存形式の変更: 応答しない share の UNC の素材の filePath は placeholder だけが保存され、元のパスは保存ファイルに残りません (警告にだけ出ます)。(fcpxml-import 42 gates: G41 = 2000 段の入れ子、G42 = UNC の 5 形)。
- 書き出し例外 (US-2103): 保存済み・手編集のプロジェクトを読み込むとき、数値を不変条件の帯に収めます (非数・無限・帯の外は既定値か帯の端)。speed は 1e-7..1e7 (EDL が作れる 1.16e-7..8.64e6 を含み、正当な値は変わりません)、fps は 1..1000、幅と高さは 16..32768、volume は 0..4 で、in / out とフェードも有限値にします。不正な数値を持つファイルの書き出しが、この値で行われるようになります (正当な数値のプロジェクトは変わりません)。version が 1..2 の整数でないファイルは、理由付きで開けません。mask tracking の結果はクリップごとに maskTracking として保存します (空なら省略、1 クリップ 262144 領域まで、超えると読み込み時に捨てます)。従来は保存して再読み込みすると tracking が消えて mask が静止しましたが、プレビューも書き出し (書き出しキューの file job を含む) も保存した tracking で動きます。版は 2 のまま、旧ファイルは読め、旧 exe は maskTracking を未知のキーとして落とします。Wave 22 で変更: 1e-400 や 1e400 のように倍精度に収まらない数値は、読込時に 0 / ±DBL_MAX にして読み込めます (「Wave 22 の変更」の US-2215)。(project-persist G8-G9 (最終 11 gates)、clip-sidecar 21 gates: G21)
- 操作の結果が変わる (US-2104): SRT / VTT の取り込みはバイト列として読み、文字コードを BOM (UTF-8 / UTF-16) → 厳密な UTF-8 → Shift_JIS → システムのコードの順に判定します。SRT の取り込みは時刻のミリ秒の区切りに「,」のほか「.」も受け付け (SRT の書き出しと厳密な parseSrtTimestamp は変わりません)、VTT の cue 設定は任意の空白で分けます。字幕ブロックの候補が 1 つ以上あるのに読めたブロックが 1 つも無い取り込みは「字幕ブロックを 1 つも読めませんでした (N ブロック)」で失敗します。候補のブロックが 1 つも無いファイルは、エラー無しで字幕 0 件として読まれます。キャプションエディタと字幕翻訳の取り込みは、BOM 無しで Shift_JIS / システムのコードにfallback した時 (「文字コードを Shift_JIS として読みました」 / 「文字コードを System として読みました」)、ブロックを読み飛ばした時 (「N ブロックを読み飛ばしました」)、VTT に WEBVTT ヘッダが無い時 (「WEBVTT ヘッダがありません」) に、「字幕の取り込み」の情報ダイアログを 1 回出します (BOM 付きの UTF-8 / UTF-16 と、BOM 無しの正しい UTF-8 では、文字コードを理由とする警告は出ません。ブロックの読み飛ばしや WEBVTT ヘッダの欠落による警告は出ます)。Wave 22 で変更: BOM 無しの UTF-16 と、ミリ秒が 1〜3 桁の時刻、矢印 (-->) の前後のタブにも対応しました (「Wave 22 の変更」の US-2209)。メニューの「字幕をインポート (SRT/VTT)...」は従来どおり UTF-8 のみを読みます (subtitle-import 6 gates。Wave 22 で 9 gates)。
- 操作の結果が変わる (US-2105): 自動保存は原子的に書き (QSaveFile。書き終えてから古い物を整理します)、直前に書いた内容か起動時の最新の自動保存と同じなら書きません。ファイル名は project_autosave_utc_<UTC の yyyyMMdd_HHmmss_zzz>_<3 桁の連番>.veditor で、整理と復元は名前順 (最新が最後) で行い、従来のローカル時刻の名前より後ろに並びます。書き込みに失敗するとステータスバーに「自動保存に失敗: <理由>」を 5 秒出します (autosave 5 gates)。
- 書き出し例外 (US-2105): 字幕スタイルは常に 12 項目 (subtitleStyle の 14 キー。font は fontName / fontSize / fontBold の 3 キー) を保存し、足りないキーは構造体の既定値で読みます。従来は保存されなかった box / karaoke / alignment / maxWidth などの項目が、保存したプロジェクトからの書き出し (書き出しキューの file job) で既定に戻っていましたが、保存した設定で焼き込まれます。保存 JSON は全プロジェクトで subtitleStyle が 14 キーになります (描画は変わりません。autosave suite)。
- 操作の結果が変わる (US-2106): トラックの mute / solo / lock / hide の切り替えは、トラックヘッダ・メニュー・ミキサー・MCP のどこからでも 1 回 = undo 1 段 (「トラックをミュート」「トラックをソロ」「トラックをロック」「トラックを非表示」) になり、undo / redo で戻ります (TimelineState の `trackFlagsSnapshot` に入るので、トラックの削除の undo でも戻ります)。まとめる処理は無いので、連打すると 1 回ごとに undo 履歴 (100 件) を 1 件使います。従来は undo の外で、切り替えのたびに明示的に未保存にしていましたが、その接続は無くなり、undo で保存点に戻れば未保存が消えます。MCP の set_track_property は名前・色・再生フラグをまとめて 1 回の undo (フラグだけの変更は「トラック設定 (MCP)」、名前か色の変更はフラグも一緒でも「トラックの名前・色を変更」で、どちらも undo 1 段。フラグだけの変更でも undoRecorded は true)、set_track_locked はロック変更 1 回の undo です (ツールの説明文も「名前・色・再生フラグはまとめて 1 回の Undo」「ロック変更は 1 回の Undo」に変えました。US-406 以来の「フラグは undo しない」を覆します)。アクティブなシーケンスを切り替える (A → B → A も) と未保存になります (従来は未保存扱いにしませんでした。undo / redo が別のシーケンスに着地する場合を除きます)。(unsaved-prompt G7 を変更、G10-G11 (最終 12 gates)。mcp G117 / G160 の期待を変更)
- 操作の結果が変わる (US-2107): MCP の編集は、undo 点を積むツールなら undo で保存点に戻せば未保存が消えます (従来は明示的に未保存にしていて、undo で戻しても確認が出ました)。対象は import_media / add_track / remove_track / move_track / set_track_locked / set_track_property / move_clip / connect_clip / disconnect_clip / replace_clip / relink_media / dynamic_zoom の 12 ツールで、これらのツールは従来から undo 点を積み (set_track_locked と set_track_property は US-2106 のトラックの undo 点)、明示的な未保存の設定を外しました。set_project_option (option=timecodeBurnIn) も、Wave 22 (US-2210) から undo 点「タイムコード焼き込み (MCP)」を積み、undo で保存点に戻せば未保存が消えます (Wave 21 では undo の外の状態として扱い、undo で戻しても未保存が残りました)。open_project は従来どおり未保存の確認をしません。(mcp G207)
- 操作の結果が変わる (US-2108): 未保存になる (undo 点を積むか未保存にする) 操作を足しました。映像ソースのドラッグ変形 (「映像の変形」)、Effect Controls のモーション (「モーションの変更」。どちらもドラッグを止めて 300 ms 後に 1 段)、属性・エフェクトのペースト (「属性のペースト」ほか)、速度ダイアログ、クリップの手ぶれ補正 (「クリップの手ぶれ補正」)、マルチカム EDL の適用 (「マルチカム EDL の適用」)、マスターコンプレッサー、auto-duck、トラック EQ のプリセット / バイパス (オーディオメニューとメーターメニュー)、ラウドネス設定、クリップごとの transform / motion / スタビライザー / レイヤースタイルの setter です。保留中の 300 ms の undo 点は、保存・未保存の確認・undo の直前に確定します。time remap の編集に undo の外のものは無く (US-1401 で undo に入っています)、追加の対応はありません。(unsaved-prompt 12 gates: G12)
- 操作の結果が変わる (US-2109): ファイル > 新規プロジェクト... は、トラックを既定の本数 (映像 1 本・音声 1 本) に戻し、名前・色・mute / solo / lock / hide も既定にします (Timeline::resetTracksToDefault。Wave 20 では前のプロジェクトのトラックが残りました)。プロジェクトを開くときも、Wave 22 (US-2208) からファイルを適用する前にトラックを既定の本数に戻すので、前のプロジェクトの余りのトラックは残りません (「Wave 22 の変更」)。(unsaved-prompt G8)
- 書き出し例外 (US-2110): 調整レイヤーをシーケンスごとに持ちます。シーケンスの切り替えと、切り替えをまたぐ undo で、離れるシーケンスの調整レイヤーを roto / matte / parent のサイドカーと同じく退避して戻し、層の id はシーケンスをまたいでも重ならないようにします。保存では、アクティブでないシーケンスの層をそのシーケンスの項目 (sequences[] の adjustmentLayers。空なら省略) に書き、トップの adjustmentLayers は今のアクティブなシーケンスの物のままです (版は 2 のまま、旧ファイルは読め、旧 exe は新しいキーを落とします)。複数のシーケンスを持つプロジェクトで、アクティブでない側に置いた調整レイヤーを保存して書き出す (書き出しキューの file job、開き直した後の書き出し) と、その層が適用されます (従来は切り替えで別のシーケンスに漏れ、保存はアクティブ側だけでした)。入れ子のシーケンスの中の調整レイヤーは描画しません (project-persist 11 gates: G10-G11)。
- 書き出し例外 (US-2111): V1 に stabilizer のキーを持つクリップの書き出しが安定化されます (従来の書き出しは適用しませんでした)。V1 の層だけを、ブラシの後・FX の前に、書き出し側のソース時刻 (time remap と逆再生を反映) と復号寸法で、端を延ばす (clamp-to-edge) 双一次補間で動かします。Echo とローリングシャッター補正は各 sample の時刻の行列で安定化し、特殊合成経由の書き出しも同じです。V2 以上のトラックと、入れ子のシーケンスの中のクリップは、当時は安定化の対象外でした (Wave 23 の US-2300 / US-2301 / US-2302 で解消。「Wave 23 の変更」)。行列の式は StabilizerWarp (stabwarp::inverseMatrixUv) の 1 か所にあり、GL のプレビューはその 9 値をコピーします。プレビュー変更: 特殊合成 (一時停止中のブラシ / マット / ブレンド) の表示中は、合成全体を GL で揺らす代わりに V1 の層だけを CPU で同じ段階 (ブラシの後・FX の前) に安定化します。キーの無いクリップ、通常のプレビューの行列、V2 以上のキーは変わりません (stabilizer-export 6 gates。Wave 22 で 12 gates)。
- 宣言した差 (US-2111): Wave 22 の前は、プレビューと書き出しの安定化に次の差がありました。(1) V2 以上の層がある時の合成全体の安定化、(2) 特殊合成の表示中との見え方の違い、(3) V1 の CPU 専用 FX の順序、(4) Echo の行列、(5) 寸法が変わった直後のフレーム、(7) プロキシの縮小率の倍の揺れは、Wave 22 で解消しました (US-2202 / US-2203 / US-2204。「Wave 22 の変更」)。(6) 比較表示 (still-compare) を抜けた直後の二重の揺れは、調査の結果 Wave 21 の HEAD では再現しませんでした (stabilizer-export G9 で固定)。上位トラックと入れ子の中が書き出しでもプレビューでも安定化されないことは、Wave 23 で解消しました (US-2300 / US-2301 / US-2302。「Wave 23 の変更」)。残る差は、旧ファイルの寸法の近似、16:9 以外のプロキシ再生、速度 ramp を持つ keyed な clip の時刻 (US-2301) です。
- 書き出し例外 (US-2112): 入れ子のシーケンスの描画が、参照先のシーケンスの退避した roto / matte / parent のサイドカーを使います (ライブの書き出しも書き出しキューの file job も。従来は無視していました)。退避表はフレームごとに 1 回取り込み、file job は time remap の旧形式のエントリ (クリップに inline のカーブが無い旧ファイル) も復元します。サイドカーの無い入れ子は変わりません。制限 (Wave 23 で一部を解消しました): 順再生・一時停止 seek・frame step・再描画のプレビューは、Wave 23 から timeline renderer (SSOT) が描くので入れ子のサイドカーが効きます (US-2302 / US-2305。nest-sequence G15-G16)。逆再生は平坦化した GL のプレビュー (computePlaybackSequence) のままで、入れ子のサイドカーを使いません (PlaybackEntry にシーケンス id が無いため)。旧形式の time remap のエントリは、Wave 22 (US-2207) から開いた時に補完され、ライブの書き出しにも効きます (connected-clip 44 gates: G42-G44)。
- プレビュー変更 (US-2113。書き出しは変わりません): トランジションの重なり区間で、ブラシのプレビュー (GL の progress と一時停止中の特殊合成) が、書き出しと同じ規則 (tlrender::brushActiveClipsAt = 重なり区間と selectClipOnTrack) でそのトラックの有効なクリップを選びます (従来はプレビューと書き出しで食い違うことがありました。brush-export 18 gates: G18)。
- 新機能 (開発用スクリプト): scripts/otio_validate.py <ファイル.otio | フォルダ | * を含むパターン> は、opentimelineio の otio.adapters.read_from_file で .otio を読み、Timeline / Stack / Track と各 child の duration() / range_in_parent / effects、Stack の Marker を表で出します (読めないファイルがあると終了コード 1。フォルダはその *.otio を昇順に読み、* や ? を含む引数はスクリプトが展開します。PowerShell は native コマンドの * を展開しないためです。一致するファイルが無いと終了コード 2)。opentimelineio 0.18.1 での確認 (Wave 21): OTIO 書き出しの 3 ファイル (Stack の 3 本のトラック V2 / V1 / A1、速度 2 のクリップが source_range (24, 48) と LinearTimeWarp (time_scalar 2.0) で duration 48、markers) がすべて読めました。OTIO の time_scalar の公式の記述 (「2.0 means the clip occupies half the time in the parent item」「adjusting the time_scalar does not affect the duration of the item」) と、書き出しの値 (source_range に親の中で占める長さ 48 フレームを入れ、time_scalar 2.0 を付けて duration() は 48) は整合し、現状維持です。素材範囲を 24..72 と読むかは取り込み側次第です。Resolve / Premiere での読み込みは未検証です。V1 が映像トラックの中で最後の Stack child (音声トラックはその後に続く) である点は上の記述のとおりです。KEEP: 環境変数 VEDITOR_OTIO_SELFTEST_KEEP=<フォルダ> を付けて --selftest=otio-export を実行すると、G1 / G4 / G5 の一時 .otio を <フォルダ> に t.otio / s.otio / m.otio として残します (フォルダが無ければ作ります。書けなかった時は stderr に「[INFO] otio-export KEEP write failed: <パス>: <理由>」を 1 行出し、gate は増えません。未設定か空なら何も残さず、gate は増えません。otio-export 9 gates)。
- 新機能 (開発用スクリプト): scripts/selftest_offscreen.ps1 は、QT_QPA_PLATFORM=offscreen で selftest の suite を 1 本ずつ別のプロセスで実行し、suite・終了コード・PASS / FAIL / SKIP の行数・秒数の表 (OutDir の results.tsv。行数は、行頭の [INFO] [x] のような角括弧の前置きをいくつでも飛ばして、PASS / FAIL / SKIP で始まる行を数えます。Wave 21 の時点では行頭がその語の行だけを数えていたので、[INFO] [x] PASS … の形で出す suite (aces-color など) は 0 でした (Wave 22 の US-2212 で変更)) を出します。Wave 21 の時点では、offscreen で clip-lut が GL texture で異常終了するため --selftest=all は使えませんでした (Wave 22 の US-2212 で clip-lut は GL の context が無いと gate 10 を skip するようになりました)。引数は -ExePath (既定 build\Release\v-simple-editor.exe)、-OutDir (既定 .omc\state\offscreen)、-Filter (suite 名をカンマで区切る。空なら plain な suite を全部)、-TimeoutSec (10〜86400、既定 300)、-McpPort (0 より大きいと VEDITOR_MCP_PORT に設定) です。基点 68621db での測定 (279 suite): 269 が PASS、4 が SKIP 付きの PASS、3 が FAIL、3 が終了コード非 0 (うち 1 つは異常終了)。この分類は終了コードと各 suite の最後の集計行によるもので、表の PASS の列からは出していません。この表は参考で、合否には使いません (受け入れの証拠は実 GL の windows プラットフォームでの実行です)。offscreen だけの FAIL の修正は Wave 22 で行いました (「Wave 22 の変更」の開発用の項)。
- selftest: 新しい suite は subtitle-import (6 gates。Wave 22 で 9)、autosave (5)、stabilizer-export (6 gates。Wave 22 で 12) です。gate 数が増えた suite は、psd-import 6 → 7 (G7)、fcpxml-import 40 → 42 (G41-G42)、lut-import 7 → 12 (G7 を変更、G8-G12)、project-persist 7 → 11 (G8-G9 = 数値と version と tracking、G10-G11 = シーケンス別の調整レイヤー)、clip-sidecar 20 → 21 (G21)、unsaved-prompt 9 → 12 (G7 を変更、G8 を assert 化、G10-G11 = シーケンスの切り替えとフラグの undo、G12 = 未保存になる操作)、mcp 206 → 207 (G207 = MCP 編集の undo。G117 / G160 の期待を変更)、connected-clip 41 → 44 (G42-G44)、brush-export 17 → 18 (G18) です。special-composite (20)、nest-sequence、subtitle-karaoke (8)、clip-lut (10)、sequence-dock (4)、audio-xfade (11)、videostab-deshake (7)、roto (48。G48 は既知の SKIP) の gate 数は変わりません。render-fixture は基点 68621db の 15 ファイル、audio-fixture は 23 ファイルがIDENTICAL です (この fixture には、1D LUT / DOMAIN・保存を経由する字幕スタイル・複数シーケンスの調整レイヤー・stabilizer のキー・入れ子のサイドカーが含まれません)。
- Wave 21 で行わなかったもの (当時は実装済みではありませんでした。Wave 22 の結果: 解消したのは、通常のプレビューでの V1 の層だけの安定化 (US-2203)、Open Project の余りのトラックの縮小 (US-2208)、UNC 素材の自動再リンク (US-2211)、プレビューの LUT の texel 補正と細かい 1D LUT / 狭い domain の精度 (US-2200 / US-2201)、BOM 無しの UTF-16 の字幕 (US-2209)、倍精度に収まらない数値で文書全体が読めない件 (US-2215)、offscreen の FAIL の修正 (US-2212 / US-2213)。残りのうち Wave 23 で解消したものは「Wave 23 の変更」と「Wave 22 で行わなかったもの」の項にあります。それでも残るものは Wave 25 へ送ります): GL プレビューの入れ子のサイドカー (逆再生だけ)、Resolve / Premiere での OTIO の読み込みの検証 (手元に無く未検証)、および Wave 20 から持ち越した Echo の過去フレームへの 3D テキスト、再生中のブラシの全クリップ描画、clip mask を持つ特殊合成経路 (調整レイヤーと調整 clip は Wave 22 で、マット + 実効ブレンドは Wave 23 で対応しました)、ヌルの子の 3D 追従、MOGRT、ジェネレーター / OTIO の読み込み / AAF です。

Wave 20 の変更 (既存プロジェクトにも効くもの。書き出しの結果が変わるものは「書き出し例外」と明記します。書き出し例外は US-2000 / US-2006 / US-2010 の 3 つだけで、ほかは保存形式・操作の結果・プレビュー・UI・新機能の変更です。US-2000..US-2012 の 13 story がすべて受け入れ済みで、Wave 21 に持ち越した story はありません。MCP ツールは 61 本 (G1..G206) のままです):

- 書き出し例外 (US-2000): タイムラインのマーカーと調整レイヤーがプロジェクトファイルに保存されます (ProjectData の markers / adjustmentLayers。この 2 つのキーは従来から空配列で書かれていて、空でない値が入るようになりました)。プロジェクトを読み込むたびに、前のプロジェクトのマーカーと調整レイヤーを置き換えます (undo の基準点より前に入れるので、読み込み直後の最初の undo でも消えません)。書き出しの違いは 1 つだけで、ファイルから読み込んで描く経路 (書き出しキューが保存済みプロジェクトを開いて書き出す場合) が、保存された調整レイヤーを適用します (従来は落としていました。project-persist G6)。調整レイヤーを持たないプロジェクトと、ライブのタイムラインの書き出しは変わりません (render-fixture 15 ファイルと audio-fixture 23 ファイルが基点 1ce03c2 と IDENTICAL)。マーカーと調整レイヤーはプロジェクト全体の物で、シーケンスを切り替えても退避されません (調整レイヤーの trackIndex も切替で変わりません)。Wave 21 (US-2110) から、調整レイヤーはシーケンスごとに退避・復元され、マーカーは従来どおりプロジェクト全体の物です (上の Wave 21 の変更の US-2110)。MarkerManager (YouTube チャプター) の一覧は従来どおり保存されません。保存形式の版は 2 のままで、旧ファイルはそのまま読めます (project-persist 7 gates)。
- 操作の結果が変わる (US-2001、書き出し例外ではない): 保存されていない変更があると、「保存されていない変更があります。保存しますか?」 (保存 / 破棄 / キャンセル。MainWindow::maybeSaveChanges) が出ます。出る操作は、ウィンドウを閉じる、新規プロジェクト、プロジェクトを開く (ダイアログ / 最近使ったファイル / ドロップ)、自動保存の復元の 6 つです。「保存」を選んでも保存先の指定を取り消したり保存に失敗したりすると中止になり、「キャンセル」も中止で、元の操作は行われません。MCP の open_project は従来どおり確認なしで読み込みます (get_project_info の hasUnsavedChanges で、読み込む前に未保存かどうかを読めます。unsaved-prompt 9 gates)。
- 未保存の定義 (US-2001): 最後に保存した undo エントリが undo スタックの現在位置に無いか、undo の外の編集があった状態です。undo 履歴が 100 件に達して古い物が落ちた後、undo してから別の編集で分岐した後、直前の編集に吸収された編集も未保存と読みます。undo の外で未保存になる編集は、マーカー / 調整レイヤー、プロジェクト設定ダイアログで何かを変えて OK した時 (何も変えずに OK しても未保存になりません。サイズの変更は undo 側に積まれます)、ダッキング・HDR・AI・ACES・Dolby Vision・放送字幕・planar / motion tracker・カメラモーション・メディアプール取り込み・ラウドネス正規化・smart reframe・storyline 切替・VFX プレビューの各設定とダイアログです (Wave 21 で変更: MCP の編集は undo 点を積むので、undo で保存点に戻せば未保存が消えます。トラックの mute / solo / lock / hide も undo に入りました。Wave 22 で、MCP の set_project_option (timecodeBurnIn) とタイムコード焼き込み設定のダイアログも undo に入りました)。自動保存から復元した直後は未保存です。メディアを再リンクして開いた直後は未保存で、再リンクを「元に戻す」で戻しても保存するまで未保存のままです。シーケンスの切替は、Wave 21 から未保存になります。undo はトラックの mute / solo / lock / hide を戻します (Wave 21 で変更)。履歴ジャンプの途中でタイトルバーの * が一瞬切り替わることがありますが、最終状態は履歴ジャンプの完了時に決まります。
- 新規プロジェクト (US-2001): ファイル > 新規プロジェクト... は、タイムラインのクリップ・ファイルパス・マーカー・調整レイヤー・roto / トラックマット / 親子付け / time remap / 位置 key のサイドカーを空にして、選んだ設定の空のプロジェクトから始めます (従来は前のプロジェクトの内容とファイルパスが残りました)。トラックの本数と track flags (mute / solo / lock / hide) は前のプロジェクトのまま残りました (Wave 21 で変更: 既定の本数と既定の flags に戻ります)。
- 保存形式 (US-2004 / US-2005 / US-2009): クリップごとの time remap 曲線を各クリップの JSON の timeRemapCurve に、スタビライザーのキーフレームを stabilizerKeyframes に書きます (どちらも空なら省略)。アクティブなシーケンスの root の timeRemapClipEntries は従来どおり読み書きし (旧ファイルはそのまま読めます)、root とクリップの両方に値があれば root が勝ちます。アクティブでないシーケンスの time remap はクリップ側のキーで残ります (clip-sidecar G17-G18)。スタビライザーは保存されるようになり、保存して開き直しても残ります。分割では、キーフレームが素材時刻のまま両片に残ります (G19-G20)。さらに、アクティブでない各シーケンスの roto / トラックマット / 親子付け / time remap を、sequences[] の各要素に 4 つの配列 (rotoClipEntries / trackMatteClipEntries / clipParentEntries / timeRemapClipEntries) として保存します (各配列は空ならそのキーごと省略します)。版は 2 のままで、新しいキーは旧ビルドでは読まれません (旧ビルドで開いて再保存すると消えます)。
- シーケンスの切替 (US-2005): 切替のたびに、離れるシーケンスの roto / トラックマット / 親子付け / time remap を、シーケンスの保存領域の外にあるシーケンス別の表へ退避し、切り替え先の物を戻します (従来は退避されず、time remap が別のシーケンスへ移りました)。undo / redo / 履歴ジャンプが別のシーケンスに着地するときも、離れるシーケンスはその時点の live の sidecar を退避し (undo で巻き戻りません)、着地したシーケンスは undo 点に記録された sidecar になります。undo 点が別のシーケンスで記録されたものなら、その sidecar は記録したシーケンスへ退避され、着地したシーケンスは自分の退避分を戻します (履歴ジャンプは 1 回の跨ぎとして数えます)。time remap は着地した undo 点の値になります (time remap の編集はどれも undo 点を作るので (US-1401)、undo で失われる編集はありません。Wave 21 の文書で訂正)。切替の signal (activeSequenceChanged) は 1 回の切替につき 1 回だけです。入れ子のシーケンスの描画は、これらのサイドカーを使いません (connected-clip 38 → 41 gates、G39-G41)。Wave 21 (US-2112) から、書き出し (書き出しキューの file job を含む) では入れ子のシーケンスも自分の退避した roto / matte / parent のサイドカーで描きます。GL プレビューは従来どおり使いません (connected-clip G42-G44)。
- 既知の制限 (US-2009): 書き出しはスタビライザーを適用しません。保存されるようになっても、プレビューと書き出しの不一致は残ります (Wave 21 の US-2111 で V1 の層に、Wave 23 の US-2300 でキーを持つ全ての層 (上位トラックと入れ子の子) に、書き出しの安定化が掛かります。「Wave 21 の変更」「Wave 23 の変更」)。
- 入力の上限 (US-2002): PSD (AffinityPsdImporter) の取り込みで、luni (Unicode のレイヤー名) の文字数をブロックの残りバイト数で抑え、レイヤーの 1 辺を 30000 px までにします (30000 px を超える層は画像なし・サイズ 0 で残し、ほかの層は読みます)。画像を確保できない層は読み飛ばします。壊れた luni / RLE / 巨大な層でクラッシュしたり極端に重くなったりしません (psd-import 6 gates)。既知の制限: luni の長さの検査はファイルが宣言したブロックの終端までで、実ファイルサイズでは抑えません。細工したファイルは約 1 GiB の確保を試みてから読み込みに失敗することがあります。Wave 21 (US-2100) で実ファイルサイズでも抑えるようになり、この制限は解消しました (psd-import G7)。
- 入力の上限 (US-2003): .cube の LUT_3D_SIZE は 2..256、LUT_1D_SIZE は 2..65536 に限ります。範囲外のサイズは行を読む前に拒否し、期待する行数は 64 ビットでも数えます (範囲外の添字アクセスは起きません)。サイズ 1 の LUT は LUT 無しと同じ扱いです (LutData::isValid が size >= 2 を要求します。従来は動作が未定義でした。lut-import 7 gates)。既知の制限: 1D LUT の最後の区間は補間されず (従来のまま)、DOMAIN_MIN / DOMAIN_MAX は適用しません (Wave 21 の US-2102 で解消しました。「Wave 21 の変更」)。
- 書き出し例外 (US-2006): 3D テキストの押し出しは、メッシュを作る入口 (buildExtrudedMesh) で値を丸めます。非有限の値は 0、extrudeDepth は 0..5、extrudeBevelDepth / extrudeBevelWidth は 0..1、extrudeBevelSegments は整数 0..8 です。ベベルの中間段数 ((2 × extrudeBevelDepth − extrudeDepth) × (2 × extrudeBevelSegments + 1) ÷ extrudeDepth) が 40000 を超える場合は、ベベル無しの断面で作ります。断面の点数 × 輪郭の頂点数が 200 万 (頂点予算) を超える場合は、Wave 23 (US-2310) から、段数を 1 ずつ減らして入る最大の段数でベベルを残し (1 でも入らなければベベル無し。警告に「bevel segments N -> k」/「no bevel」)。メッシュのキャッシュキーは丸めた値で作ります。範囲内で上限に触れない設定の書き出しは変わりません (render-fixture / audio-fixture は IDENTICAL)。変わるのは、segments 8 超・depth / bevel が範囲外・非有限・段数 40000 超 (depth 0 を含む)・頂点予算超の設定だけで、丸めるかベベル無しで描きます (extrude-mesh 7 gates)。depth が 0 より大きい範囲でダイアログから届く最悪の段数は depth 0.001 / bevelDepth 1.0 / segments 8 の 33,983 段で 40000 を超えません。depth 0 にベベルを付けた設定は段数が無限大になり、ベベル無しで描きます。長い文字列が頂点予算に当たる時は、Wave 23 から段数を減らして描きます (1 でも入らない時だけベベル無し)。set_clip_text3d (MCP) は同じ上限と段数の式を共有し、範囲外は丸めずに拒否するままです (説明文はコードの条件に合わせて書き直しました)。ディスクから読み込んだプロジェクトにも同じ丸めが掛かるので、細工した押し出し設定でメッシュの生成が止まることはありません。
- 解消 (US-2007。書き出しは変わりません): タイムラインのエンベロープ (rubber band) の表示が 0..2 から 0..4 (audio::kMaxClipGain) になりました。unity (1.0) は縦の中央のままで、0..1 は下半分、1..4 は上半分に区分的な線形で割り当てます (上半分の分解能は従来の 1..2 の 1/3)。2.0 を超える点も丸めずに表示され、ドラッグしても 0..4 の範囲に入ります (clip-sidecar G15)。
- 解消 (US-2008。プレビューだけの変更で、書き出しは変わりません): 式バインドのダイアログ (ExpressionBindingDialog) のプレビューが、クリップの dynamicTimeOffsetSec を標本の時刻に足すようになり、分割した右片でもレンダリングと同じ time で式を評価します (clip-sidecar G16)。式の duration 系が分割で続かないことは従来どおりです。
- 書き出し例外 (US-2010): Echo とローリングシャッター補正の過去サンプルに、そのサンプル時刻のクリップのブラシを、VFX / grade の前に描きます (書き出しのレンダラーと、一時停止中の特殊合成経路のプレビューの 2 つの分岐)。Echo の複製に、その時刻のストロークが現在のフレームと同じ grade で乗ります。grade と VFX は通り、roto は通りません。変わるのは、ブラシを持つクリップに Echo / ローリングシャッター補正を掛けた書き出しと一時停止中のプレビューだけで、ブラシの無いクリップは変わりません (render-fixture 15 ファイルと audio-fixture 23 ファイルが IDENTICAL)。コストは、1 フレームあたり applyClipBrushSource が (1 + 標本数) 回走り、1080p で 1 回あたり約 5 ms です。3D テキストは Echo の過去サンプルに写りません。再生中の VideoPlayer の Echo (VideoPlayer.cpp:4519) は対象外で、再生中のブラシは従来どおり GL オーバーレイの選択クリップだけです (special-composite 18 → 20 gates、G19-G20。brush-export の G2 の Echo の脚は新しい挙動に合わせて期待を書き換え、gate 数 17 は不変)。
- 解消 (US-2011。プレビューだけの変更で、書き出しは変わりません): 一時停止中のブラシのプレビューは、再生ヘッドが選択クリップの外にあるとき (一時停止ブラシ経路と同じ active 判定。V1 は t <= 0 で最初のクリップに寄せ、終端は含みません)、ブラシの progress を 0 にして描かなくなりました (従来は選択クリップのブラシをクランプした局所時刻で、他のクリップのフレームの上に描いていました。brush-export G15)。重なったクリップでは、表示するクリップが書き出しの選び方と違うことがあります。再生中は従来どおり選択クリップのブラシだけです。
- 新機能 (US-2012): ツールメニューの「OTIO 書き出し…」は、アクティブなシーケンスを OpenTimelineIO の .otio JSON (Timeline.1 / Stack.1 / Track.1 / Clip.1 / Gap.1 / ExternalReference.1 / LinearTimeWarp.1 / Marker.2) として書きます (src/OtioExport.cpp)。保存ダイアログの種類は「OpenTimelineIO (*.otio)」です。映像トラックの後に音声トラックを並べ (映像トラックは番号の大きい方から先に書くので、V1 が映像トラックの最後 (Stack の最前面) になり、重なり順が合います。音声トラックがあれば Stack は [V2, V1, A1] の順です。他の NLE では番号が逆になることがあります)、メディアの無いクリップ (シーケンス参照・ヌル・シェイプ・調整レイヤー・3D テキストのみ) は名前付きの Gap.1 にし、非表示の映像トラックは enabled:false で書きます。クリップ前の空き (ClipInfo::leadInSec) は Gap.1、速度は LinearTimeWarp.1 (time_scalar)、マーカーは Stack.1 の markers (Marker.2) に出ます。書かないもの: トランジション、time remap 曲線、入れ子のシーケンス、アクティブでないシーケンス。OTIO の読み込みと AAF は未対応です。外部の OpenTimelineIO ライブラリでの検証は Wave 21 で行いました (「Wave 21 の変更」の scripts/otio_validate.py の項。otio-export 9 gates)。
- selftest: 新しい suite は psd-import (6 gates)、lut-import (7)、extrude-mesh (7)、otio-export (9)、unsaved-prompt (9)、project-persist (7) です。gate 数が増えた suite は、clip-sidecar 14 → 20 (G15 = rubber band、G16 = 式ダイアログ、G17-G18 = クリップの time remap、G19-G20 = スタビライザー)、connected-clip 38 → 41 (G39-G41)、special-composite 18 → 20 (G19-G20)、otio-export 8 → 9 (G9 = 映像トラックの順) です。brush-export は 17 のまま (G15 の対照を再固定し、G2 の Echo の脚の期待を新しい挙動に合わせました)、mcp は 206 のまま (G203 に押し出しの条件を 1 項足しました)。MCP ツールは 61 本 (G1..G206) のままで、get_project_info の hasUnsavedChanges (従来からある項目) は、Wave 20 から上記の未保存の定義に従います。
- Wave 20 で行わなかったもの (実装済みではありません): Echo の過去フレームへの 3D テキスト、再生中のブラシの全クリップ描画、調整レイヤー (と clip mask) のある特殊合成経路、マット + 実効ブレンドの併用、解析点に作った 3D ヌルの子の 3D 追従、ジェネレーター (bars / solid / slate / countdown)・OTIO の読み込み・AAF、監査の Medium (FCPXML の再帰の深さ、AutoSave の非 atomic な書き込み、字幕スタイルの 7 項目、maskTrackingData が保存されない)、監査の Low 全件 (AUDIT-REPORT.md)、スタビライザーの局所時刻。
- Wave 21 の持ち越しにしたもの (Wave 20 の持ち越し。Wave 21 で対応したのは「Wave 21 の変更」の項目で、残りの扱いは「Wave 22 の変更」にあります): 上の「行わなかったもの」のうち、監査の Medium (FCPXML の再帰の深さ = US-2101、AutoSave の非 atomic な書き込み = US-2105、字幕スタイルの 7 項目 = US-2105 で今は 12 項目、maskTrackingData が保存されない = US-2103) と、監査の Low のうち SRT の文字コードと時刻 (US-2104)、.cube の DOMAIN_MIN / MAX (US-2102)、数値の検証と version > 2 の拒否 (US-2103)、UNC の素材パス (US-2101) は Wave 21 で解消しました。Wave 22 で行ったのは offscreen の FAIL の修正で、Wave 23 で解消したのは、保存と読込の本体の複製 (US-2306)、ブレンドの CPU 負荷 (US-2309。1080p の Multiply は直列 31.45 ms → 帯並列 5.07 ms)、長い文字列が押し出しの頂点予算でベベル無しになる件 (US-2310) です。Wave 25 へ送るのは、監査の残りの Low (未知のキーを保存で落とす件) と、その他の未解決の項目 (MOGRT、再生中のブラシ (1080p で 1 フレーム約 252.5 ms)) です。

Wave 19 の変更 (既存プロジェクトにも効くもの。書き出しの結果が変わるものは「書き出し例外」と明記します。書き出し例外は US-1901 / US-1903 / US-1908 の 3 つだけで、ほかは操作の結果・プレビュー・UI・MCP の変更です):

- 書き出し例外 (US-1901): クリップ音量の上限 (静的な volume とエンベロープ点) を、プレビューと同じ 4.0 (+12 dB) に統一しました (audio::kMaxClipGain、PlaybackTypes.h:31)。従来のプレビューは 4.0 まででしたが、書き出しは 2.0 で頭打ちでした (書き出しの静的 volume は AudioExportMix.cpp:52、エンベロープ点は AudioExportMix.cpp:310 が clampClipGain で上限を掛けます)。変わるのは、静的な volume またはエンベロープ点が 2.0 を超えるクリップ (ノーマライズ +12 dB、ネスト 2x2、手編集) の書き出し音量だけで、プレビューと同じ最大 4 倍になります。すべて 2.0 以下のプロジェクトの書き出しは変わりません (render-fixture 15 ファイルと audio-fixture 23 ファイルが基点 5d7b69e と IDENTICAL。clip-sidecar G12)。クリップ音量のスライダー (AudioClipEditor の「音量」) は 0〜400 %、スピンは 0〜4、MainWindow の「Set Clip Volume」ダイアログ (MainWindow.cpp:13425) は 400 % まで、MCP の set_clip_property の volume は 0..4 (4 を超えると「volume out of range [0, 4]」で拒否) で、プレビュー / 書き出し / MCP / 音量ダイアログがすべて 4.0 で一致します。
- 解消 (Wave 20、US-2007): Wave 19 で制限としていたタイムラインのエンベロープ (rubber band) の表示上限 0..2 は、0..4 (audio::kMaxClipGain) になりました。unity (1.0) は縦の中央のままで、1..4 は上半分に区分的な線形で割り当てます。2.0 を超える点も丸めずに表示され、ドラッグしても 0..4 の範囲に入ります (詳細は「Wave 20 の変更」)。
- 操作の結果が変わる (US-1900、書き出し例外ではない): 自動ダッキングを適用 (再適用を含む) したとき、クリップが持っている既存のエンベロープ点がダッキング曲線で下げられ、ダッキングの格子の外にある既存点も、authored (手で置いた) の同時刻の段 (step) も失われません。既存点はダッキングの窓の外でもクリップ音量 (base) を上限にします (例: 音量 1.0 のクリップに 1.5 の authored 点があると、声の無い区間でも 1.0 になります。従来はスパイクとして残りました)。既存点とダッキング点が 1 ms 以内で重なるときだけ 1 点にまとめ (ダッキング側は補間値ではなく自分の raw gain を使うので、再適用のたびに少しずつ沈むことはありません)、同じ出所の点 (authored の同時刻の段) はまとめずに保ちます。エンベロープの読み込みは安定ソートで、同時刻の点の順序が保たれます。結合は mergeDuckingEnvelope (AudioExportMix.cpp:324) です。変わるのは適用した結果だけで、保存済みのプロジェクトと既存の書き出しは変わりません。auto-ducking suite は GateTally で報告する 21 gate になりました (G17-G21)。
- 書き出し例外 (US-1903): render-in-place (焼き込み) のテキスト overlay の時刻を、クリップのタイムライン上の位置に合わせるようにしました。overlay はタイムライン秒で評価されるので、焼き込みの一時タイムラインでは (prefix − クリップの開始位置) だけずらします (RenderInPlace.cpp:393-404)。従来はハンドル分しかずらしておらず、タイムライン 0 以外で始まるクリップの overlay は時刻がずれていました。クリップより前に終わる overlay は落とし (endTime が 0 以下は「終わり無し」と読まれるので、ずらした後の endTime が 0 以下になるものを落とします)、開始が負の overlay は残し、V1 (最初のトラック) 以外のクリップの焼き込みには overlay を載せません (レンダラは最初のトラックの overlay しか描かないため)。変わるのは、タイムライン 0 以外で始まる / クリップより前に終わる overlay を持つクリップ、または V2 以上の overlay を持つクリップの焼き込み結果だけで、overlay の無いクリップと、開始位置 0 の V1 クリップ、render-in-place G1-G12 は変わりません (render-in-place G13、fixture IDENTICAL)。制限 (従来から): 焼き込みの一時タイムラインはクリップの終端で終わるので、クリップ終端を越える overlay の後半は焼き込みで失われます。
- render-in-place の nativeVideoSize 失敗時の outputSize フォールバック (US-1702 案 (a)) は、対象になる素材が無いため、拒否のまま変えません (拒否は render-in-place G14 で固定: 受理されず、メッセージが出て、パスと保存時の連番は変わりません)。
- プレビュー (US-1905。書き出しは変わりません): 一時停止中の特殊合成経路 (ブラシ付きタイムラインのプレビュー) が、各クリップの実効ブレンドモードを持ち込むようになりました。実効ブレンドは VFX 素材 (isVfxFootage) の V2 以上のクリップだけで、V1 は常に Normal、VFX 素材でないクリップのブレンドは書き出しと同じく無視されます。ライティング済みの Normal の重なりのあとに、トラック番号の昇順で書き出し (renderFrameAt) と同じブレンドを掛けるので、VFX 素材のブレンドだけではタイムラインが従来経路に戻らなくなりました。トラックマットの元があるタイムラインで VFX のブレンドが実効のクリップが再生ヘッド時刻にあるときも、Wave 23 から特殊合成の経路に乗ります (マットのあるフレームのブレンドは、Wave 23 から書き出しも特殊合成も効かせます。US-2303)。書き出しとの一致は 8-bit (RGBA8888) のバイト比較で確かめています (special-composite G17-G18、brush-export G14)。1080p の Multiply でブレンド 1 レイヤーあたり約 22 ms の CPU ブレンドが増えます (blendImages は Wave 23 から大きい画像を帯に割って並列に当てるので、この ms は短くなります。US-2309)。
- プレビュー (US-1906。書き出しは変わりません): 一時停止中に特殊合成経路を使うかどうかの判定 (timelineBrushWantsSpecialPath(timeline, timelineSec)、TimelineFrameRenderer.cpp:1914) は、タイムライン全体ではなく再生ヘッド時刻に有効なクリップだけで行います。10 秒以降にだけ調整クリップがあっても 1 秒の時点の経路は変わりません (従来は全体を見て従来経路に倒れていました)。トランジションの窓 (クリップ自身の leadIn / trailOut の窓と、隣のクリップのトランジションが重なる窓) では、トランジションの種類・クリップの種類 (legacy 3D のクリップを含む) にかかわらず従来経路に戻ります (片側だけの FadeIn / FadeOut も同じで、窓の外では特殊合成です)。「ブラシを描いた」印は、特殊合成が実際にブラシを描いたフレームかどうかを意味するようになり、デコードできないフレームをまたいでも保たれ、GL プレビューはこの印だけを読みます (brush-export G15-G17)。再生ヘッド時刻に有効なクリップに親子付け / clip mask / 調整クリップ / シェイプ / シーケンス参照 / 無効クリップ / brush_progress 以外のキーフレーム / fitContain・fitCover / レイヤースタイルがあるときの除外は従来どおりです。
- 制限 (Wave 25 候補): 再生中のプレビューは従来どおり選択クリップのブラシだけです。clip mask のあるフレームの特殊合成は従来経路のままです (マット + 実効ブレンドの併用は Wave 23 から特殊合成が描きます。US-2303。調整レイヤーと調整 clip は、Wave 22 から特殊合成にも書き出しと同じに当たります。US-2206)。一時停止中に再生ヘッドが選択クリップの外にあるときは、Wave 20 (US-2011) からブラシのプレビューを描きません (従来は選択クリップのブラシをクランプした局所時刻で描いていました。「Wave 20 の変更」を参照)。
- UI (US-1907。書き出しは変わりません): カメラモーションダイアログの fov (焦点距離) スピンの範囲を [10, 170] から [1, 100000] に広げ (CameraMotionDialog.cpp:219)、プロジェクトの幅から計算した水平画角を「≈ N° (水平)」と表示します (cameraFovHintLabel、小数 1 桁。CameraMotionDialog.cpp:161-166。既定の 60 px は 1920 幅で「≈ 172.8° (水平)」、2304 px は「≈ 45.2° (水平)」)。位置 / 注視点のスピンは従来どおり ±9999 です。プラナートラッカーのカメラ解析の警告ラベル (cameraFovWarningLabel) は、焦点距離が水平画角 20°〜120° の外のとき「焦点距離 60 px は水平画角 172.8° に相当し、現実的な範囲 (20°〜120°) を外れています。解析結果が不安定になることがあります。」と表示します (PlanarTrackerDialog.cpp:920。camera3d G16、camtrack-ui G13)。
- 書き出し例外 (US-1908) とプレビュー (US-1909): 3D レイヤー (is3DLayer が ON) の位置 Z / 回転 X・Y・Z / ワールド X・Y のキーフレーム (トラック名 motion.position.z / motion.rotation.x|y|z / motion.world.x|y) が、書き出しとプレビューの描画に使われるようになりました (clipanim::layer3DAt、ClipAnim.cpp:712。射影とライトの入力に評価値を渡します)。従来はキーフレームが UI (グラフエディタ) だけで、描画は静的な値でした。変わるのは、is3DLayer が ON で 3D のキーフレームトラックを持つ保存済みプロジェクトの書き出しだけで、3D のキーフレームが無いクリップと、is3DLayer が OFF のクリップ (キーフレームのトラックが残っていても) は変わりません (keyframe-anim-parity G9-G11、fixture IDENTICAL)。is3DLayer を OFF にするとキーフレームは残りますが評価されません。wiggle と式は 3D には掛かりません。「カメラへ自動回転」(autoOrientToCamera) はキーフレームした回転も静的な回転と同じく上書きします。ワールド X / Y のキーフレームの単位は静的な値と同じキャンバス px です。プレビューでは、一時停止中の GL プレビュー (静的な経路とカメラへ自動回転の経路。GLPreview.cpp:159) と特殊合成のライティング入力 (MainWindow.cpp:10159) が評価値を使い、書き出しと一致します (keyframe-anim-parity G12)。モーションセクションの位置 Z / 回転のツールチップは「プロジェクトカメラ (trueProjection) が ON の時だけ描画されます」です (MotionSectionWidget.cpp:108-111)。
- プレビュー (US-1910。書き出しは変わりません): プロジェクトカメラの真の透視投影 (trueProjection) が OFF のとき、3D レイヤーはプレビューでもフラットに描かれます。従来は単一クリップの GL プレビューだけがクリップ単位の透視 (legacy の射影) を掛けていて、複数トラックのプレビューと書き出し (どちらも従来からフラット) と見え方が違いました。位置 Z や Y 回転などの 3D の見え方は、プロジェクトカメラを ON (trueProjection) にしたときだけ出ます。2D の回転は OFF でも効きます (camera3d G17)。legacy の 3D レイヤーのプレビューの見え方が変わるので注意してください。
- MCP にツールを 4 本足しました (57 → 61 ツール。mcp selftest は G1..G206 で G201-G206 が追加。US-1911): `get_clip_text3d` / `set_clip_text3d` (映像クリップの 3D テキスト設定)、`get_clip_brush` / `set_clip_brush` (ブラシアニメ設定)。引数は `kind` (video のみ。省略時 video で、audio は拒否)、`trackIndex` (既定 0)、`clipIndex` (必須) と、set の `text3d` (set_clip_text3d の必須。オブジェクト) / `brush` (set_clip_brush の必須。オブジェクトか null) / `revealDurationSec` (set_clip_brush の任意)。get の応答は `{text3d または brush, present}` (未設定なら {} と present=false)、set の応答は `{ok, changed, text3d または brush, present}` です。set は全置換で、既存の undo 付き setter を通すので 1 回の undo (Ctrl+Z または MCP の undo) で戻り、正規化後の値が保存値と等しければ changed=false で何もしません (undo 点も saveSerial も増えません)。ロック中のトラックでは set を拒否します (get は可)。
- `set_clip_text3d`: `text3d` は Text3DLayer の JSON (text / fontFamily / fontPointSize / perCharRotation / perCharPosition / perCharScale / cameraDistance / rotationAnimAxis / extrudeEnabled / extrudeDepth / extrudeBevelDepth / extrudeBevelWidth / extrudeBevelSegments / frontColor / sideColor / ambient / lightDir / extrudeBaseYaw / extrudeBasePitch / camera / timeOffsetSec) で、`{}` で解除します。未知のトップレベルキー、64 KiB (65536 バイト) を超える入力、オブジェクト以外は拒否します (camera などのネストは検査せず、正規化に任せます)。押し出しの設定は丸めずに拒否します: extrudeBevelSegments は整数 0..8、extrudeDepth は 0..5、extrudeBevelDepth / extrudeBevelWidth は 0..1 の範囲外が拒否で、次の条件をすべて満たすときだけベベルの段数を検査します: extrudeBevelSegments が 1 以上、extrudeBevelDepth が 0 より大きい、かつ span = 2 × extrudeBevelDepth − extrudeDepth が 1e-6 を超える。このとき段数 (span × (2 × extrudeBevelSegments + 1) ÷ extrudeDepth) が 40000 以下で、かつ段数と文字数 (最低 1) の積が 1000000 以下でなければ拒否し、extrudeDepth が 0 なら段数を無限大として拒否します。条件を満たさない組み合わせは段数を検査せず受理します (例: extrudeBevelSegments 0 や extrudeBevelDepth 0 なら extrudeDepth 0 でも受理。範囲検査 0..5 は 0 を許します)。extrudeEnabled の値にかかわらず、既定値を含む実効値で検査します。押し出しメッシュの生成が際限なく回るのを防ぐ入口の検査で、拒否したときはクリップの状態も saveSerial も変わりません (mcp G203)。
- 解消 (Wave 20、US-1920 の既知の制限): 押し出しの上限は、MCP の入口 (set_clip_text3d) に加えて、メッシュを作る入口 (buildExtrudedMesh) でも掛かるようになり、ディスクから読み込んだプロジェクトの細工した押し出し設定も、丸めるかベベル無しで描きます (持ち越し C-01b / C-02b。「Wave 20 の変更」の US-2006)。
- `set_clip_brush`: `brush` は必須で、オブジェクトか null です。null または {} で解除し、brush_progress のキーフレームも消します (配列・文字列・数値・真偽値・`brush` キー無しは拒否)。オブジェクトのキーは text (必須・空不可・256 UTF-16 単位以下) / fontFamily (128 以下) / fontPointSizeF (0 より大きく 512 以下) / fontWeight (整数 1..1000) / fontItalic / fontUnderline / basePositionX / basePositionY / brushWidth (0 より大きく 512 以下) / mode (PerCharacter または PerStroke) で、未知のキーは拒否します。`fontSize` と `progress` は受理して無視します (get の出力をそのまま渡せます)。そのため、保存済みの progress が 0 でないクリップへの最初の set は changed=true になることがあります。`revealDurationSec` は任意で 0.001 以上の有限な数です (設計の「0 より大きい」から、0.001 未満は reveal のキーが 1 ms 以内で合流して成立しないため 0.001 以上に変えています)。渡したときだけ brush_progress を {0:0, D:1} に置き換え (ブラシが D 秒かけて現れます)、省略したときは既存の reveal を保ちます (track が無いか、キーが 0 個のときだけ {0:1} (最初から全表示) を置きます)。解除と revealDurationSec の組み合わせは拒否します。set_clip_brush だけでブラシが描画に使われます (mcp G204-G206)。
- 操作の結果が変わる (US-1912): クリップごとの動的な時間オフセット dynamicTimeOffsetSec (ClipInfo、Timeline.h:279) を持ち、クリップの分割で右片に分割位置 L が足されます (Timeline.cpp:2280)。wiggle の位相と式の変数 time は、クリップ局所時刻にこのオフセットを足した時刻で評価されるので (applyDynamicOverlay、ClipAnim.cpp:739、1 か所)、分割の前後で位相と time が続きます (分割の全経路。もう一度分割すると 1.0 → 1.5 のように加算されます)。式の audioLevel() はクリップ局所時刻のままで、リンク音声のレベルはずれません。オフセットは 0 以外のときだけプロジェクトに "dynamicTimeOffsetSec" として保存され (ProjectFile.cpp:1725)、コピー / 複製と render-in-place の差し替えクリップに引き継がれます (isolated は 0)。続かないもの: 式の duration 系 (ctx.duration は右片自身の長さ) は分割で続きません。ExpressionBindingDialog のプレビューも、Wave 20 (US-2008) からこのオフセットを標本の時刻に足します (分割した右片でもレンダリングと同じ time で評価します。clip-sidecar G16)。スタビライザーの局所時刻は Wave 20〜Wave 24 のいずれでも扱っておらず、Wave 25 以降の候補です。保存済みのプロジェクトはオフセット 0 のまま変わらず、新しい分割だけが対象です (clip-sidecar G13-G14)。
- 修正 (US-1913。書き出しは変わりません): 親素材が 0 バイトのとき、parentLayerAt が decodable=false を返すようになりました (TimelineFrameRenderer.cpp:2401-2404。ヌルオブジェクトとシーケンス参照は従来どおり decodable、ファイルは存在して 1 バイト以上のときだけ decodable)。VideoPlayer は従来から親を採用せず (parentHit = 0、parentHitDecodable = 0、parentSourceIndex = -1)、書き出しも親無しと同じに描いていたので、整列 / サーフェスツール / 親ゲートも「親なし」と同じになり、プレビュー・書き出し・整列が一致します (video-player-parent G11)。
- selftest: gate 数が増えた suite は、auto-ducking 16 → 21 (G17-G21。GateTally で報告)、clip-sidecar 11 → 14 (G12 = ゲイン 4.0、G13-G14 = 動的な時間オフセット)、render-in-place 12 → 14 (G13-G14)、special-composite 16 → 18 (G17-G18)、brush-export 14 → 17 (G14 改、G15-G17)、camera3d 15 → 17 (G16 = 水平画角と妥当性、G17 = legacy 3D のフラット)、camtrack-ui 12 → 13 (G13)、keyframe-anim-parity 8 → 12 (G9-G12)、mcp 200 → 206 (G201-G206)、video-player-parent は 11 のまま (G11 を 0 バイト親の新しい挙動に再固定)。gate-count summary は verified 157 / mismatch 0 / unverified 116 (基点 Wave 18 は verified 156 / mismatch 0 / unverified 117)。
- 解消 (Wave 20): Wave 19 で既知の制限としていた監査項目 C1 (マーカーと調整レイヤーが保存されない)、H1 (未保存の変更が確認なしに破棄される)、H2 (シーケンス切替でトラック:クリップの位置をキーにしたロト / トラックマット / 親子付けのサイドカーが退避されず、タイムリマップが別のシーケンスへ移る)、H3 (PSD の取り込みが壊れたレイヤー情報でクラッシュする)、H4 (LUT のサイズ検証が無く範囲外アクセスする) は、Wave 20 で直しました (「Wave 20 の変更」の US-2000 / US-2001 / US-2005 / US-2002 / US-2003。AUDIT-REPORT.md は未追跡の中間版のままです)。残る制限も同じ節に書いています。
- Wave 19 で対応した、Wave 18 が送ったもの: MCP の 3D テキスト / ブラシのツール (判断 B5)、render-in-place がタイムライン 0 以外で始まるクリップのテキスト overlay を落とす件、ダイアログの fov 確認 UI、wiggle / 式のクリップ単位の局所時刻オフセット、gain > 2 のエンベロープのクランプ統一、ブラシの特殊合成の適格判定の局所化、特殊合成経路の実効ブレンド、3D keyframe の描画評価 (判断 C8)、legacy 3D のプレビューと書き出しの不一致 (プレビューをフラットに)、0 バイト親の parentLayerAt の decodable 判定、auto-ducking の GateTally。Wave 19 で行わなかったもの (実装済みではありません): legacy (真の透視投影 OFF) でのワールド X / Y (判断 C9。legacy 3D はプレビューも書き出しもフラットなので、引き続き無視されます)、プラナー経路の幾何 (旧写像のまま)。
- Wave 20 で対応 / Wave 21 の持ち越しにしたもの (Wave 19 が Wave 20 へ送った一覧): Wave 20 で対応したのは、監査 C1 / H1-H4 (判断 D1)、rubber band の 4.0 上限 (判断 A3)、ExpressionBindingDialog のプレビューの動的オフセット、一時停止中の選択クリップ外のブラシ、ディスクから読み込んだ押し出し設定の上限 (C-01b / C-02b)、Echo の過去フレームへのブラシ (判断 B1 のうちブラシ) です。Wave 21 の持ち越しにしたのは、Echo の過去フレームへの 3D テキスト (echo は今も 3D テキストを写しません)、再生中のブラシの全クリップ描画 (判断 B2。1080p の計測で 1 フレーム約 250 ms かかり、30 fps の 33 ms を大きく超えるため、先に合成の高速化が要ります)、調整レイヤー (と clip mask) のある特殊合成経路 (判断 B3)、マット + 実効ブレンドの併用、ブレンドの CPU 負荷、解析点に作った 3D ヌルの子の 3D 追従 (判断 C3)、MOGRT です。スタビライザーの局所時刻 (判断 D4) は Wave 20 では扱っていません。全体の一覧は「Wave 20 の変更」の末尾の「Wave 21 の持ち越しにしたもの」を参照してください。Wave 21 に持ち越した story はありません (US-2000..US-2012 が Wave 20 で受け入れ済み)。

Wave 18 の変更 (既存プロジェクトにも効くもの。書き出しの結果が変わるものは「書き出し例外」と明記):

- 書き出し例外 (バイトのみ、画素は同一): ブラシ (brushData) を持つクリップをスマートレンダーがストリームコピーせず、再エンコードします (SmartRender.cpp:454 / :482、拒否理由 "clip has brush strokes")。ブラシは brush_progress が 0 より大きいときだけ描かれ (TimelineFrameRenderer.cpp:1874-1882 の applyClipBrushSource)、brush_progress のキーフレームを持つクリップは従来からキーフレーム有りとしてストリームコピーされません。従って、従来ストリームコピーされていたのは進行度 0 (= 描かれない) のブラシだけで、この変更で絵が変わるクリップはなく、出力のバイト列だけが変わります (smart-render G29。US-1801)。
- 書き出し例外: ブラシを持つクリップの RenderInPlace (焼き込み) は、ブラシを roto の後、grade / vfx / fx の前の素材段階で焼き込み画像に描き、差し替えクリップにはブラシを残しません (brushData / brush_progress は焼く側のクリップが持ち、ハンドル分だけ brush_progress のキーをずらします。RenderInPlace.cpp:27-29)。従来は差し替えクリップにブラシを残し、grade 済みの絵の上にブラシが描かれていました。ブラシを持つクリップの焼き込みは、ダイアログや MCP で要求したコーデックによらず、roto と同じ ProRes 4444 (alpha 保持) の .mov になります (RenderInPlace.cpp:474-518。ブラシも roto も無い焼き込みは従来どおり要求したコーデック)。分解 (decompose) で元に戻ります。3D テキストは従来どおり差し替えクリップに残します (RenderInPlace.cpp:45。clip-sidecar G8 / G10 / G11。US-1803)。
- 書き出し例外: Wave 18 以降に「特徴点を追跡」→「カメラを解析」で適用したカメラは、新しい写像で書かれます。基準姿勢 (最初の有効な姿勢) に中心化し、position = S*c + f*(R3 - e3)、fov = f で、点群は w(p) = S*p' - f*e3 で写します (CameraSolver.cpp:302-373)。f は解析の焦点距離をキャンバス px に換算した値で、Fov トラックは定数 f に置き換えます (解析サイズとキャンバスが同じなら解析時のダイアログの fov と同じ値。判断 C2)。S (スケール、px/単位) の既定は f / median(z) を丸めない値で、点群が無ければ f です。トラッカーダイアログの「スケール (px/単位)」欄 (0.001〜1000000、小数 3 桁) で編集でき、編集した値は次の解析に使われます。ただし追跡元の変更や「特徴点を追跡」のやり直しで編集は破棄され、次の解析は既定値に戻ります (「カメラを解析」だけのやり直しでは保たれます)。編集していない既定値が欄の範囲外のときは、欄の上限 / 下限にクランプした値が使われます。基準フレームでは Z = 0 のレイヤーが従来の既定カメラと同じ位置に写り、他のフレームは解析カメラに従うため、そのプロジェクトの既存の 3D レイヤー / 3D テキストの書き出しも変わります。保存済みの解析 (camera JSON に `solveMapping` が無いもの) とプラナートラッカーの「3D カメラを解析」は旧写像のままで、再解析するまで変わりません (判断 C5 / C6)。写像は Camera3D の JSON の `solveMapping` (無いときはキーを書かない) に、点群は中心化後の solver 単位で `solvePoints` (空なら書かない、最大 sfm::kMaxBundlePoints 点) に保存され、プラナー解析と再解析で置き換わります (camtrack-ui G11 / G12、camsolve-probe G2-G5、solve-points G1-G3。US-1810 / US-1811 / US-1816)。
- カメラ解析の注意 (F21): 既定のカメラの fov (焦点距離) 60 px は 1920 幅では約 172 度の画角で、solver の前提としては極端です。本 Wave は幾何を設定された f に対して正しくするだけで、fov の妥当性を確認する UI はありませんでした (Wave 19 で入りました。下の「Wave 19 の変更」の UI。US-1907)。Wave 18 の時点で、カメラモーションダイアログの fov スピンは [10, 170] (Wave 19 から [1, 100000])、位置 / 注視点のスピンは ±9999 にクランプされるため (CameraMotionDialog.cpp:213-219)、範囲外の fov のカメラや、大きな S で位置が ±9999 を超えるカメラをダイアログで開いて書き戻すとクランプされます。焦点距離が 0 以下、または S が非有限か 0 以下の解析は適用されず、カメラと undo は変わりません (ステータスバーに「3D カメラ解析を適用できませんでした（焦点距離またはスケールが不正です）」。MainWindow.cpp:18001-18009)。有効な姿勢が無い解析も適用されず、カメラと undo は変わりませんが、この場合はステータスバーに何も表示されません (MainWindow.cpp:17981-17984。通常は解析ダイアログ側で止まり、適用に進みません)。
- Wave 18 で書き出しの結果が変わるのは、この 4 項目 (ブラシ付きクリップのスマートレンダー (バイトのみ) / ブラシの焼き込み / 新しい解析写像とそのプロジェクトの既存 3D レイヤー / 音量エンベロープの 1 ms 以内の点 (US-1807 の欠陥修正)) だけです。書き出しは従来、1 ms 以内に並ぶ音量エンベロープの点を最小ゲインの 1 点にまとめていましたが、プレビューが読む点をすべて残すようになり (同一時刻 (1e-6 秒以内) に重なる点だけは先頭と末尾を残します)、速いランプや段差は、点の近くで分割した後も含めてプレビューと同じゲインで書き出されます (AudioExportMix.cpp:298 の sortedDedupedEnvelope。従来のまとめ方は自動ダッキングの結合にだけ残っていました。その結合 (mergeDuckingEnvelope、AudioExportMix.cpp:324) は Wave 19 で書き直しました。「Wave 19 の変更」を参照)。render-fixture 15 ファイルと audio-fixture 23 ファイルは基点 f924c62 と IDENTICAL です (US-1820)。fixture には 1 ms 以内に並ぶエンベロープの点がありません (render-fixture の audio.json は volumeEnvelope が空、audio-fixture はエンベロープを置きません)。
- プレビューの特殊合成経路 (buildSpecialClipComposite) は、そのフレームにトラックマットが無いときは V1 を手前に並べ替え、書き出し (renderFrameAt) と同じ重なり順になります (MainWindow.cpp:10248-10255)。マットがあるフレームは従来どおり上位トラックが手前で、並べ替えはフレーム単位で決まります (マット元が終わったフレームでは V1 が手前)。Normal 以外のブレンドと調整レイヤーはこの経路の対象外でした (Wave 19 で変更: VFX 素材の実効ブレンドは対象になりました。調整レイヤーは対象外のままです。「Wave 19 の変更」を参照。Wave 22 で変更: 調整クリップと調整レイヤーも renderFrameAt と同じに効きます (US-2206、special-composite G21-G22)) (special-composite G14-G16。プレビューだけの変更で、書き出しは変わりません。US-1804)。
- 一時停止中のプレビューで、ブラシを持つタイムラインは特殊合成経路を通り、全クリップのブラシを書き出しと同じ素材段階 (roto の後、grade / fx の前) で描き、選択中のクリップのブラシを重ねて描きません (TimelineFrameRenderer.cpp:1914 の timelineBrushWantsSpecialPath、MainWindow.cpp:9777 / :10366)。通る条件は、ブラシを持つクリップがあり、かつタイムラインに Normal 以外のブレンド / 調整クリップ / clip mask / 親子付け (有効時) / シェイプクリップ / シーケンス参照 / 無効クリップ / brush_progress 以外のキーフレーム / fitContain・fitCover / レイヤースタイル / トランジション (leadIn / trailOut) のどれも無いことです。判定はタイムライン全体のクリップで行い、再生ヘッドの時刻に無いクリップも数えていました (Wave 19 で変更: 再生ヘッド時刻に有効なクリップだけで判定します。「Wave 19 の変更」を参照。US-1906)。再生中は従来どおり選択クリップのブラシだけです (判断 B6。書き出しは常に全クリップのブラシ。brush-export G11-G14。プレビューだけの変更で、書き出しは変わりません。US-1805)。
- 制限: 親子付け・シェイプ・シーケンス参照・無効クリップ・ブラシ以外のキーフレーム・fitContain / fitCover・レイヤースタイル・トランジションを含む Timeline は、一時停止プレビューで選択クリップのブラシのみ (書き出しは全ブラシ) です。Normal 以外のブレンド / 調整クリップ / clip mask を含む Timeline も同じです。(Wave 19 で変更: 再生ヘッド時刻に有効なクリップだけで判定し、Normal 以外のブレンドは VFX 素材の実効ブレンドが対象。「Wave 19 の変更」を参照)再生中は常に選択クリップのブラシのみです。判定を再生ヘッド時刻のクリップに限ることは Wave 19 で行いました (「Wave 19 の変更」を参照)。特殊合成を renderFrameAt と同等にすること: 調整クリップと調整レイヤーは Wave 22 で行いました (US-2206)。clip mask は Wave 25 以降の候補です (US-1805)。マット + 実効ブレンドは Wave 23 で行いました (US-2303)。
- 分割の新規則: クリップの分割で右片にも 3D テキストの設定とブラシのデータが残り (従来は左片だけ)、右片のクリップ局所時刻を持つ 4 種 (キーフレーム / string track、エフェクトの時間窓 startSec / endSec、音量エンベロープ volumeEnvelope、3D テキストのアニメ時刻 timeOffsetSec) を分割位置 L (タイムライン秒) だけずらすため、分割後も分割前と同じ見た目・同じ音で再生されます (Timeline.cpp:2156 の TimelineTrack::splitClipAt の 1 か所)。キーフレームは負の時刻の key を残し、エフェクトは endSec - L < 0 なら外し (== 0 は残す)、音量エンベロープは分割位置より前の点を捨て、分割位置から 1e-9 秒以内の点があればそれを時刻 0 の先頭点にし、無ければ分割位置の補間値 (プレビューと同じ audio::evaluateVolumeEnvelope) を先頭点に挿入し (Timeline.cpp:2226-2249、kEnvelopeCutEps = 1e-9)、3D テキストは text3DConfig の timeOffsetSec に L を足します (Text3DLayer.cpp:367 で描画時刻に足す。JSON の非有限値は 0)。timeOffsetSec は 3D テキストのダイアログで編集しても保たれ、ダイアログ内のプレビューは 0 から再生されます (Text3DExtrusionDialog.cpp:315 / :438-440、プレビューは :456 の buildLayer が timeOffsetSec を設定しない)。同じ規則が分割の全経路 (クリップ分割 / 全トラック分割 / 再生ヘッドで分割 / 三点編集の上書き / 範囲リップル削除 / フリーズフレーム) に効きます。フリーズフレームの右片では、ずらしたキーフレームが止まった映像の上で動き続けます。テキスト overlay はタイムライン秒で評価されるので元からずれず、本 Wave では触りません。対象外 (Wave 19 で対応): wiggle / 式 (Wave 18 では右片で位相と time が 0 から始まりました。Wave 19 から分割位置ぶんずれて続きます。「Wave 19 の変更」を参照。US-1912)。影響なし: スタビライザーと mask tracking (ソース秒)。音声トラックのタイムリマップは分割で捨てられ (一様経路は Timeline.cpp:2199-2202、消費ソース経路は :2040 で消します)、映像のタイムリマップは右片の曲線を切った位置から作り直します (Wave 16 から。Timeline.cpp:2001 の splitClipByConsumedSource、曲線の切り出しは :2049)。音声の fade は leadIn / trailOut のトランジションとして持つため、分割がそれをリセットします (従来どおり。Timeline.cpp:2207)。保存済みのプロジェクトは変わらず、新規の分割操作の結果 (絵と音) だけが変わります (clip-sidecar G5。US-1807)。
- 解消 (Wave 19): 音量エンベロープの gain が 2 を超える点は、プレビュー (上限 4。AudioMixer.cpp:935) と書き出し (Wave 18 までは上限 2) で違い、分割の前後で書き出しの gain がずれることがありましたが、Wave 19 から書き出しも上限 4.0 で一致します (AudioExportMix.cpp:52 / :310。書き出し例外。US-1807 / US-1901)。- 3D レイヤーに射影前のワールド X / Y (キャンバス px、±10000) を足しました (モーションセクションの「ワールド X」「ワールド Y」、タイムラインのクリップモーション、グラフエディタの「モーション: ワールド X / Y」、エフェクトコントロール)。プロジェクトカメラ (真の透視投影) のときだけ効き (ツールチップ「プロジェクトカメラ (trueProjection) でのみ効く」)、従来の位置 X / Y (videoDx / videoDy) は射影後の 2D のままです。0 のときは JSON に書かず、既存プロジェクトの出力は同一です。真の透視投影 OFF (legacy) の 3D では無視されます (Camera3D.cpp:325 の短絡。判断 C9。Wave 19 でも据え置き: legacy 3D はプレビューも書き出しもフラットなので、引き続き無視されます)。3D レイヤーでないクリップのワールド X / Y は 0 で、エフェクトの貼り付けでは 0 に戻り、属性の貼り付けでは引き継がれます。ワールド X / Y のキーフレームは位置 Z / 回転と同じく UI (グラフエディタ) だけで、描画では評価されませんでした (判断 C8。Wave 19 で、is3DLayer が ON のクリップのキーフレームは書き出しとプレビューの描画に使われるようになりました。「Wave 19 の変更」を参照。US-1908 / US-1909) (camera3d G12-G15、light3d G20、keyframe-anim-parity G8。US-1813 / US-1814)。
- MCP: `set_clip_property` に `worldX` / `worldY` (±10000、3D レイヤーのみ、プロジェクトカメラ (trueProjection) でのみ効く。is3DLayer=false のクリップは拒否) を足し、`get_timeline` の各クリップに任意の `worldX` / `worldY` (0 のときは返さない) を返します。ツール数 57 は不変、既存ツールの required は不変、set は undo 1 段です (mcp G200。US-1815)。
- 解析点群の表示 (表示メニュー「解析点群を表示」、既定 OFF): 特徴点のカメラ解析で保存した点群をプロジェクトカメラの再生ヘッド時刻の姿勢で射影し、プレビューに十字で重ねます (プレビュー専用。GLPreview.cpp:2998。アップロードされるフレームと書き出しには乗りません)。ピンホールの後ろの点は描きません。シーク / スクラブ / 再生 / カメラ同期で追従します。プラナー解析と旧 solve には点群が無いので何も出ません (solve-points G4-G6。US-1817)。
- 3D ヌルの作成: 点群を表示中にプレビューの十字 (8 px 以内、最も近い点) を左クリックすると、その解析点のワールド X / Y と位置 Z を持つ非表示の 3D ヌルオブジェクト (opacity 0、visible false) を新しい映像トラックに、解析の時間範囲 (`solveMapping` の startSec / sampleCount / fps。古い解析ではキーフレームから推定) で作ります (MainWindow.cpp:17087 の createNullAtSolvePoint、undo 1 段「解析点にヌルオブジェクトを作成」)。座標が ±10000 を超える点は拒否してステータスバーに表示します。ヌルに親子付けした子はヌルの 3D 射影位置には追従しません (親子付けは 2D の当たり判定で整列するため。Wave 25 候補) (solve-points G7-G8。US-1818)。
- 修正: RenderInPlace の焼き込みの一時タイムラインがプロジェクトの fps を使うようになり (RenderInPlace.cpp:454)、素材の fps を読めない roto クリップのマスクのフレーム番号が 30 fps 固定ではなくなりました (render-in-place G12。US-1802)。実素材では probe が fps を返すため、出力は変わりません。
- 修正: 0 バイトの親素材を持つ親付きクリップの挙動を実測して固定しました (video-player-parent G11。US-1812)。「整列は親ありとして計算し、描画は親を省く」という従来の記述は誤りで、正しくは下の制限事項の親付きクリップの項を参照してください。
- 修正: 親素材が 0 バイトでも parentLayerAt は hit / decodable を返しますが、VideoPlayer は親を採用しません (parentHit = 0、parentHitDecodable = 0、parentSourceIndex = -1)。この食い違いは Wave 19 で解消しました (0 バイトの親は parentLayerAt も decodable=false を返します。「Wave 19 の変更」を参照。US-1913)。- プロジェクトカメラの焼き込み (trueProjection) のプレビューは、renderFrameAt から全クリップのブラシを既に受け取っていることを固定しました (brush-export G10。挙動の変更はありません。US-1806)。
- 候補 1 (c) (3D テキストの書き出しキャッシュの最適化) は、Wave 17 の計測が 1 フレーム 12 ms (< 100 ms) だったので対応せず閉じました。
- selftest: log-to-rec709 は 8 gate を申告し (従来 7)、camtrack-ui は検査用の scratch tally を suite の集計に報告せず (従来 ran 11 / declared 11、US-1800 で 10)、smart-render の caption 検査は G100 から G28 になりました (US-1800)。新 suite solve-points (8 gate)。gate 数が増えた suite: smart-render 28 → 29、camtrack-ui 10 → 12、render-in-place 11 → 12、clip-sidecar 9 → 11、special-composite 13 → 16、brush-export 9 → 14、camsolve-probe 1 → 5、video-player-parent 10 → 11、camera3d 11 → 15、light3d 19 → 20、keyframe-anim-parity 7 → 8、mcp 199 → 200。Registry は 279 本です。累積レビュー (US-1820) は自動ダッキングのエンベロープ結合を共有関数 mergeDuckingEnvelope (AudioExportMix.cpp:324) に移しました (出力同一。auto-ducking G16)。
- Wave 19 で対応 / Wave 20 以降へ送ったもの (Wave 18 が Wave 19 へ送った一覧。内訳は「Wave 19 の変更」の末尾 2 項。Wave 20 へ送った物のうち、Wave 20 で対応したのは Echo の過去フレームへのブラシ、監査 C1 / H1-H4 で、Wave 21 の持ち越しにしたのは Echo の過去フレームへの 3D テキスト、再生中のブラシ、調整レイヤー付きの特殊合成経路、ヌルの子の 3D 追従、スタビライザーの局所時刻、MOGRT です (「Wave 20 の変更」を参照)。US-1702 案 (a) は対象素材が無いため拒否のまま): Echo の過去フレームへの 3D テキスト / ブラシ (候補 1 (g)、判断 B4)、MCP の 3D テキスト / ブラシのツール (候補 1 (d)、判断 B5)、render-in-place の nativeVideoSize 失敗時の outputSize フォールバック (US-1702 案 (a))、再生中のブラシの全クリップ描画 (判断 B6)、特殊合成経路のブレンド / 調整レイヤー、プラナー経路の幾何 (旧写像のまま)、ヌルの子の 3D 追従 (判断 C4)、3D keyframe (位置 Z / 回転 / ワールド X / Y) の描画評価 (判断 C8)、legacy (真の透視投影 OFF) でのワールド X / Y (判断 C9)、legacy 3D のプレビューと書き出しの不一致 (書き出しは legacy 3D を射影しない)、render-in-place がタイムライン 0 以外で始まるクリップのテキスト overlay を落とす件、ダイアログの fov 確認 UI、wiggle / 式のクリップ単位の局所時刻オフセット、gain > 2 のエンベロープのクランプ統一、ブラシの特殊合成の適格判定の局所化、0 バイト親の parentLayerAt の decodable 判定、auto-ducking の GateTally。

Wave 17 の変更 (既存プロジェクトにも効くもの。書き出しの結果が変わるものは「書き出し例外」と明記):

- 書き出し例外: 3D テキストを持つクリップの書き出しに 3D テキストが乗ります (ライブ Timeline の書き出し (MCP の export_video を含む)、レンダーキューのファイル指定、バッチ書き出しの File)。従来は 3D テキストはプレビュー (特殊合成 / GLPreview) だけに乗り、書き出しには乗りませんでした。3D テキストを設定していた既存プロジェクトの書き出し結果が変わります。重なりトランジションの相手側のクリップでも描かれます。スマートレンダーは 3D テキストを持つクリップをストリームコピーしません (US-1707 / US-1720)。ブラシだけを持つクリップはスマートレンダーの判定で弾かれず、ストリームコピーされていました (Wave 18 で変更: SmartRender.cpp:454 / :482 がブラシを持つクリップも弾きます。US-1801)。 (Wave 18 で訂正) ブラシは brush_progress が 0 より大きいときだけ描かれ、brush_progress のキーフレームを持つクリップは元からキーフレーム有りとしてストリームコピーされないため、ストリームコピーで失われるブラシはありませんでした (画素は同一。Wave 18 の変更を参照)。
- 3D テキストの書き出しでの合成点は、clip mask を掛けた後、変換 (位置 / スケール / 回転 / 不透明度) の前です (利用者判断 M)。プレビューの特殊合成経路は clip mask を一切掛けないため、mask を設定したクリップでは書き出しだけが素材を mask で切ります (3D テキストはどちらでも mask で切られません)。プレビューの 3D テキストが proxy で描かれるのは、押し出し (extrusion) を有効にした 3D テキストだけです (Text3DLayer.cpp:390)。proxy になるのはフレームの長辺がしきい値を超えたときで (Text3DLayer.cpp:394)、しきい値は QSettings の preview/text3dProxyThreshold (既定 1280。MainWindow.cpp:9754) です。proxy は縦横比を保ったまま min(1/2, 640 / 長辺) の倍率で縮小されるため、長辺は 640 以下になり (Text3DLayer.cpp:382)、16:9 で長辺が 1280 を超えるフレーム (例: 1920 x 1080 や 3840 x 2160) では 640 x 360 になります。書き出しはフル解像度で描くため、プレビューと書き出しが画素まで一致するのは、押し出しを無効にした 3D テキストか、長辺がしきい値以下のフレームだけです。Echo の過去フレームには 3D テキストが入りません (US-1707)。 (Wave 20 で変更) ブラシは Echo / rolling shutter の過去フレームにも入ります (US-2010。Wave 20 の変更を参照)。プレビューの特殊合成経路 (buildSpecialClipComposite) は上位のトラックを手前に重ねます (zOrder = トラック番号。MainWindow.cpp:10158、MainWindow.cpp:10201 で昇順に並べる)。書き出しは V1 を手前にする V1-wins の重なり順です (TimelineFrameRenderer.cpp:3519)。このため、複数のトラックで不透明なレイヤーが重なる所ではプレビューと書き出しが異なります (3D テキストの有無によらず。US-1707 の run2 で maxDiff 117 を計測)。G13 の一致検証が確かめるのは、重ならない配置だけです。 (Wave 18 で変更) マットが無いフレームでは V1 を手前に並べ替え、書き出しと同じ重なり順になります (MainWindow.cpp:10248-10255。zOrder = トラック番号は MainWindow.cpp:10158 / :10201。US-1804。Wave 18 の変更を参照)。
- 書き出し例外: ブラシ (ブラシアニメーション) を持つクリップの書き出しにブラシが乗ります (全クリップ分。経路は 3D テキストと同じ)。従来はプレビューだけに乗り、書き出しには乗りませんでした。ブラシを設定していた既存プロジェクトの書き出し結果が変わります。ブラシは roto の後、grade / vfx / fx の前の素材段階で描かれるため、grade / fx を持つクリップではブラシにも grade / fx が掛かります。書き出しのブラシの進行度 (brush_progress) はクリップ時間のキーフレームで決まり、プレビューの進行度も再生位置に追従するようになりました (従来は時刻 0 の値のまま。プレビューの挙動変更で、この部分は書き出しの結果を変えません。US-1708)。
- プレビューのブラシは、通常のプレビューでは選択中のクリップ 1 本だけで、合成済みキャンバス (特殊合成) では全トラックの上に描かれます (HEAD の制限。書き出しは全クリップのブラシを素材段階で描くため異なります)。 (Wave 18 で変更) 一時停止中は、条件を満たすタイムラインで特殊合成経路が全クリップのブラシを素材段階で描きます (条件と制限は Wave 18 の変更を参照。再生中は従来どおり選択クリップのみ。US-1805)。プロジェクトカメラの焼き込み (trueProjection) では、プレビューも書き出しと同じレンダラー (tlrender::renderFrameAt、GLPreview.cpp:2255) で全クリップのブラシを素材段階で描き、選択中のクリップのブラシを重ねて描くことはしません (GLPreview.cpp:1259。US-1708)。シェーダの grade と CPU の grade の画素一致は、平坦な入力での水準の確認 (GradeKeyframeSelftest / offset_wheel_selftest) だけで、画素ごとの一致は確認していません。 (Wave 20 で変更) 一時停止中に再生ヘッドが選択クリップの外にあるときは、選択クリップのブラシのプレビューを描きません (US-2011)。Echo / ローリングシャッター補正の過去サンプルには、そのサンプル時刻のブラシが書き出しと一時停止中のプレビューで乗ります (US-2010)。
- RenderInPlace は 3D テキストを焼き込み画像に含めず、差し替えクリップに残してレンダラーが描きます (text3DConfig は差し替えクリップへコピー。RenderInPlace.cpp:45。US-1720)。Wave 17 まではブラシも同様に差し替えクリップに残し (brush_progress のキーフレームも差し替え側)、grade / fx を持つクリップでは焼き込み後に grade / fx が焼き込まれた絵の上にブラシが描かれていました。 (Wave 18 で変更) ブラシは焼き込み素材に grade / fx の前で焼かれ、差し替えクリップには残りません (RenderInPlace.cpp:27-29。ブラシ付きの焼き込みは ProRes 4444 の .mov。US-1803。Wave 18 の変更を参照)。
- 3D テキストの設定とブラシのデータはクリップ自身が持つようになり (Wave 16 の wiggle / 式と同じ形)、コピー・複製・貼り付けで複製先に引き継がれます (従来は MainWindow が位置で持つサイドカーでした)。ブレードなど分割の右片には付きません (左片に残ります)。 (Wave 18 で変更) 分割の右片にも付き、右片のアニメ時刻は分割位置ぶんずらされます (US-1807。Wave 18 の変更を参照)。設定の確定は undo 点 1 つです。旧形式のプロジェクト節 (text3DClipEntries / brushAnimations) は新ビルドが読み込み時にクリップへ移し、保存では書きません。非アクティブなシーケンスの旧節は移行されず、読み込みで失われます (wiggle の旧節と同じ。US-1706)。
- 旧ビルドで Wave 17 のプロジェクトを開いて再保存すると、クリップの text3D / brush のキーが失われます (旧ビルドでも開けますが、新ビルドで保存した 3D テキストの設定とブラシのアニメーションは読み込まれず、再保存すると消えます)。
- 書き出し例外 (欠陥修正): ファイルから書き出すジョブ (レンダーキューのファイル指定 / バッチの File) がプロジェクトのカメラ (真の透視投影、カメラへ自動的に向ける設定、カメラ解析のアニメーション) を使うようになり、ライブの書き出しと同じ絵になります。従来はカメラが渡らず、カメラを使うプロジェクトの絵がライブの書き出しと異なりました (US-1715)。
- 書き出し例外: ファイルを指定したジョブ (レンダーキューのファイル指定 / バッチの File) の式の audioLevel() が、0 ではなくリンク音声の実際のレベルで評価されます (Wave 16 の利用者判断 D の制限の解消。US-1709)。入れ子シーケンスの中のクリップの式の audioLevel() は従来どおり 0 です。audioLevel() を含む式を持つクリップは、リンクグループの最初の音声だけを、音声エンベロープの公開時に背景で先にデコードします (式を使わないプロジェクトでは新たなデコードは起きません。US-1710)。この先行デコードが走査するのはトップレベル (入れ子でない) の全映像トラック (V1, V2, ...) のクリップだけで、入れ子シーケンスの中のクリップは走査しません (Timeline.cpp:8209 は m_videoTracks を回します)。また先にデコードする音声ファイルは最大 16 本で (Timeline.cpp:8237、warmPaths.size() < 16)、それを超えるリンク音声は初回の使用時にデコードされます。
- 書き出し例外 (欠陥修正): V1 だけにあるクリップ (上位トラックが空) の実効不透明度 (静的 / キーフレーム / 式) が 1 未満のフレームの書き出しが、そのクリップを V2 に置いた場合と同じ半透明になります (従来は単一レイヤーの近道で不透明度が捨てられ、不透明でした。US-1703)。
- 書き出し例外 (欠陥修正): ライトを有効にした 3D レイヤーで、実効回転 (カメラへ自動的に向けた後を含む) が 回転 Z ≠ 0 かつ (回転 X ≠ 0 または 回転 Y ≠ 0) のとき、陰影の回転順が射影 (真の透視投影) と同じ Rz*Ry*Rx になります (プレビューと書き出し。US-1705)。既定の経路 (真の透視投影 OFF) の射影は従来どおり Z → X → Y の順なので、既定の経路では陰影と射影の回転順が食い違います (従来は真の透視投影の経路が食い違っていました。HEAD の制限。利用者判断 I)。
- Wave 17 で書き出しの結果が変わるのは、この 6 項目 (3D テキスト / ブラシ / ファイルジョブのカメラ / ファイルジョブの audioLevel() / V1 単独の不透明度 / ライトの回転順) だけです。
- プレビューのカメラ時刻は、GLPreview の直接の親ウィジェットではなく、所有する VideoPlayer の再生位置から決まります。実際のウィジェット階層では GLPreview の親は表示切り替え用のスタックなので、従来はカメラのアニメーションが時刻 0 の値のまま固定され、真の透視投影のカメラ描画の分岐もライブプレビューでは実行されませんでした (挙動変更で、書き出しの結果は変わりません。US-1704)。
- MCP に set_clip_wiggle / set_clip_expression / get_clip_dynamics の 3 ツールを足し (57 ツール)、set_clip_property に autoOrientToCamera / is3DLayer を足しました。get_timeline の各クリップには任意の autoOrientToCamera が返ります (既存ツールの required は変わりません。set は undo 1 段。mcp selftest は G1..G199。US-1711)。
- プロジェクト比較 (project-diff) には 3D テキストとブラシの差分は出ません (Wave 18 でも未対応)。
- トラックの mute / solo は書き出しに乗ります (W13-EXPORT-TRACK-MUTE は調査の結果、対応不要として終了)。書き出しのミックスは AudioExportMix.cpp:555 の entry.audioMuted と :555 の trackAudible の呼び出し (solo の規則は :480-488) で決まり、ミキサーストリップの mute / solo ボタンは Timeline のトラックを直接動かす (AudioMixerDock.cpp:198-203) ので UI からの操作も乗ります (audio-fixture G19 / G20)。乗らないのは AudioMixer のトラック状態の muted で、呼び手は VideoPlayer::setMuted (プレイヤー全体のミュート) だけです。これは書き出しに乗らないのが正しく、audio-fixture G18 が固定しています。
- Wave 18 へ送ったもの: RenderInPlace の焼き込みで素材の fps を読めない roto クリップのマスクのフレーム番号 (30 fps のまま。US-1702 は見送り)、カメラ解析の点群の表示と 3D ヌルの配置 (未実装。US-1716 はカメラ解析のカメラとプロジェクトカメラの幾何を合成シーンで計測しただけで、機能の追加はありません)、親素材が存在するがデコードできない場合の親の採否判定 (W11-PARENT-DECODABLE-GATE)。 (Wave 18 の結果) fps は US-1802 で修正、点群の表示と 3D ヌルは US-1817 / US-1818 で実装、0 バイト親の採否は US-1812 が実測を固定し、制限事項の親付きクリップの項を訂正しました (Wave 18 の変更を参照)。

Wave 16 の変更 (既存プロジェクトにも効くもの。書き出しの結果が変わるものは「書き出し例外」と明記):

- 書き出し例外 (欠陥修正): 速度ランプまたはタイムリマップを持つクリップを分割したあとの書き出しが変わります。分割した各片は実際に消費する素材区間を in / out に持ち、速度を片ごとに計算し直すため、両片の素材と長さが元のクリップと連続します (従来の分割は片が素材フレームを保ちませんでした)。書き出しは速度ランプの形を読まないため、ランプを保つ片は片の平均速度で書き出されます (プレビューはランプに従います)。速度が 0.1x〜10x の範囲に収まらない ramp 片は速度曲線に変換され、曲線で書き出されます。ランプが素材の端でクランプされる静止区間の片は、その位置のフレームを保持します (US-1501)。
- 書き出し例外 (音声): 音声トラックの片は速度曲線を持ちません。順方向の音声片は 1x (クリップの speed のまま) で再生されます。ramp の末尾の静止区間や、ランプが素材の端に達する時刻 (t*) 付近で分割した片は、映像の平均速度には合いません (従来からの制限)。reversed の音声片は片の平均速度で再生され、0.1x 未満はプレビューでクランプされます。atempo OFF で分割した片の ramp は原点が揃いません (従来と同じ)。
- 書き出し例外: wiggle と式を持つクリップの書き出しに、wiggle と式が乗ります (ライブ Timeline の書き出し (MCP の export_video を含む)、レンダーキューのファイル指定、バッチ書き出しの File)。従来はプレビュー (特殊合成 / GLPreview) だけに乗り、書き出しには乗りませんでした。wiggle または式を設定していた既存プロジェクトの書き出し結果が変わります。ファイルを指定したジョブ (レンダーキューのファイル指定 / バッチの File) の式の audioLevel() は Wave 16 では音声レベル 0 で評価されました (利用者判断 D。US-1504 / US-1505)。Wave 17 から実際の音声レベルで評価されます (US-1709)。
- 書き出し例外 (欠陥修正): ファイルから書き出すレンダーキューのジョブで、素材の fps を読めない roto クリップ (シェイプ / 生成クリップなどで、タイムリマップの sourceFps も無いもの) のマスクのフレーム番号が、30 fps ではなくプロジェクトの fps で決まります (プレビューと同じ。プロジェクトが 30 fps のとき、素材の fps が読めるクリップは変わりません。US-1520)。Wave 16 で書き出しの結果が変わるのは、この 4 項目だけです。
- 速度ランプまたはタイムリマップを持つクリップの分割は、両片が素材区間と長さを保ちます (US-1501)。ブレード / 全トラックブレード / 範囲上書き / 3 点上書き / 範囲削除 / 接続の分割など、分割を伴う操作はすべて対象で、分割は常に成功します。ランプを保てない片 (速度が 0.1x〜10x の範囲外) は速度曲線に変換されるため、その片は速度ランプのダイアログで編集できません (曲線になっています)。
- 分割後の音声の書き出しは、分割前と連続しません (右片は in + R(L) から始まります。R は速度ランプを通した素材位置、L は分割位置。従来は一様速度の規則で in + L × speed でした)。t* 付近で分割すると、音声片はプレビューでも 1x になります。環境変数 VEDITOR_AUDIO_ATEMPO=1 (開発用) を設定すると atempo OFF のクリップでも音声がランプを読むため、この規則の例外になります。
- wiggle と式はクリップ自身が持つようになり、コピー・複製・分割で複製先と分割後の両片に乗ります (従来は MainWindow が位置で持つサイドカーで、ブレードの右片には付きませんでした。US-1504 / US-1505)。サーフェスツールは wiggle で揺れません (整列と親子付けの書き戻しも、揺れを焼き込まずキーフレームだけを見ます)。入れ子シーケンスの中のクリップの式の audioLevel() は 0 です。式の audioLevel() は、リンクした音声の編集 (差し替え / ずらし / 速度変更 / リンク解除) のあと、音声クリップ列の再構築 1 回分遅れて追従します。書き出し中のプレビューでも、別ファイルの音声キャッシュはデコード中のファイルを待たされません (デコードはロックの外で行います)。
- ImportHub で生成した素材は、未保存のうちは一時フォルダに置かれ、最初の保存でプロジェクトの隣の <プロジェクト名>_assets/importhub/ へ移されてクリップのパスが書き換わります (保存のステータス表示に「取り込み素材 N 件をプロジェクトの隣へ移動しました」が添えられ、保存で undo が 1 段増えます。保存に失敗したときはその 1 段を戻します)。保存済みのプロジェクトで生成した素材は最初からその場所に置かれるため、素材の置き場は保存の前後と保存先ごとに混在しえます (US-1506)。
- レンダーキューダイアログに「選択ジョブを中止」を足し、既存の「停止」ボタンを「キュー全体を停止」に改名しました。待機中のジョブを中止すると一覧から削除され、実行中のジョブは中止 (Cancelled) になります。「キュー全体を停止」は従来どおり共有キュー全体を止め、待機中のジョブは一覧に残ります (US-1507)。
- バッチ書き出しで、保存済みプリセットとして解決できないプリセット名のタスクは、実行時に失敗 (Failed、「プリセット '名前' が見つかりません」) になり、出力は作られず、後続のタスクは続行します。組み込みのプリセット名と存在するユーザープリセットは従来どおりです。キューに積んだ時点で解決できなかった名前 (と取り込み値を持たずに復元したタスク) は実行時にもう一度引き直し、それでも見つからなければ失敗します。積んだ時点で解決できたタスクは、あとでユーザープリセットを削除しても取り込んだ値のまま書き出されます (US-1510)。
- シェイプモディファイアに Offset Path (パスのオフセット) / Pucker & Bloat (膨張・収縮) / Twist (ひねり) を足し、Wiggle Path に「毎秒のウィグル数」を足しました。いずれも既定は無効 (毎秒のウィグル数は 0) で、既存のプロジェクトの JSON と描画は変わりません (有効のときだけ offsetPath / puckerBloat / twist のキーを保存し、wigglesPerSecond は 0 以外のときだけ保存します)。適用順は Round Corners → ZigZag → Wiggle Path → Pucker & Bloat → Twist → Offset Path → Trim → Repeater です。Offset Path は Qt のパス演算で自己交差を消すため、負のオフセットで細い部分は消えます。Wiggle Path は毎秒のウィグル数が 0 のあいだ静的で、0 より大きいとクリップの時間で変化し、時間変化中の振幅は最大で 2 倍になります (US-1502 / US-1503)。
- 3D レイヤーをプロジェクトカメラへ向ける設定を足しました (クリップを右クリック → 「カメラへ自動的に向ける」。3D レイヤーでだけ有効で、既定は OFF)。効くのはカメラの「真の透視投影」が ON のときだけで、回転 Z は保たれ、ライティングの法線も向いた後の向きになります。プレビューと書き出しは同じ向きで描かれ、切り替えは undo 点 1 つです (US-1509)。
- 累積レビューの修正 (US-1520): 分割・凍結したタイムリマップのクリップの曲線は、undo と位置 key の張り替えをまたいでも、そのクリップ自身の sidecar の項目に保たれます。レンダーキューのジョブはプロジェクトの fps をクリップの式に渡します。

Wave 15 の変更 (既存プロジェクトにも効くもの。書き出しの結果が変わるものは「書き出し例外」と明記):

- 書き出し例外 (欠陥修正): 保存済みプロジェクトから書き出すレンダーキュー (ファイルを指定したジョブ) とバッチ書き出しの File が、保存されたタイムリマップとフリーズフレームを反映します。従来は保存済みプロジェクトを読み込んだ書き出しからどちらも消え、素材が元の速度とフレームのまま書き出されていました。タイムリマップまたはフリーズフレームを持つ既存プロジェクトを保存済みファイル経由で書き出した結果が変わります (利用者判断 F。US-1402)。Wave 15 で書き出しの結果が変わるのはこの項目だけです。
- ソースモニターの 3 点 insert / overwrite は、roto / マット / 親子付けと位置 key のサイドカーを 1 回の張り替えで追従させます (undo / redo の各段でも追従)。V1 がロック中なら拒否してステータスバーに「ロック中のトラックには配置できません」を出し、成功の表示は出しません (挙動変更。US-1400)。
- タイムリマップ / 3D テキスト / 式 / wiggle のダイアログ確定は 1 回が undo 点 1 つ (Ctrl+Z 1 回) になり、4 種は値ごと undo / redo に乗ります。内容が変わらない確定は undo 点を積みません。ブラシのアニメーションは従来どおりです (US-1401)。
- 読み込み時に、映像トラックをまたいで重複するクリップの uid を無言で振り直します (通知は出ません。手編集した、または旧形式のプロジェクトファイルだけで起きていた状態の修復です。US-1405)。
- reversed (一様速度) のクリップの分割は、両片が素材フレームを保ちます。ブレード / 全トラックブレード / 範囲上書き / 3 点上書き / 範囲削除 / 接続の分割など、reversed クリップの分割を伴う操作はすべて対象です。reversed クリップのフリーズフレームは再生ヘッド位置の素材を保持します (従来は元の末尾。挙動変更。US-1406)。速度ランプまたはタイムリマップを持つクリップの分割は、Wave 16 から両片が素材区間と長さを保ちます (Wave 16 の変更を参照。US-1501)。
- リンクグループが 3 本以上のクリップを、同じグループのメンバーが居る位置へ別トラックから drop したとき、そのメンバーも一緒に動かして受け付けます (carrier は uid で 1 回張り替えます)。いずれかのメンバーの行き先が drop 先のトラックと同じになる、または行き先がロック中のトラックのときは、従来どおり拒否します。drop 先の候補表示も受理される位置と一致します (US-1403 / US-1420)。
- ストーリーライン ON では、新トラックの帯がメディアビン / ファイルの drop も受け、トラックを作ってそこへ取り込みます (V の帯は映像ファイル、A の帯は音声を持つファイルを音声のみとして)。OFF では従来どおりです (US-1407)。
- ファイルメニューの「メディアを再リンク…」から、プロジェクトを開いたあとでも再リンクのダイアログを開けます (ショートカットなし。オフラインのメディアが無いときはステータスバーに「オフラインのメディアはありません」を出します)。タイムライン上のオフラインの映像 / 音声クリップには左上にバッジが付き (幅 40px 以下のクリップはバッジを省き、名前末尾の (オフライン) だけ)、名前の末尾に (オフライン) と付きます。overlay 画像 / パーティクル / 入れ子シーケンスの中身は再リンクの件数には入りますが、バッジは付きません。オフラインの再判定は、読み込み / 再リンク / 取り込み / メニュー / undo・redo / シーケンス切替の 6 つの契機で行い、周期タイマーは使いません (US-1408)。
- ImportHub の画像 / メッシュ / EXR 連番の取り込みが拒否されたとき (ロック中のトラックなど)、プレビュー用に書き出した PNG ファイルを削除してステータスバーに理由を出します (US-1404)。
- シェイプモディファイアに Round Corners / ZigZag / Wiggle Path を足しました。Wiggle Path は Wave 15 では静的でした (Wave 16 で時間変化に対応。US-1502)。3 つとも既定は無効で、既存のプロジェクトの JSON と描画は変わりません (有効のときだけ roundCorners / zigZag / wigglePath のキーを保存します)。適用順は Round Corners → ZigZag → Wiggle Path → Trim → Repeater です (US-1409)。

Wave 14 の変更 (既存プロジェクトにも効くもの。書き出しの結果が変わるものは「書き出し例外」と明記):

- 書き出し例外 (欠陥修正): DisplacementMap / LensDistortion を含む幾何 FX が alpha を運びます。変位の前に alpha が 255 未満の場所 (alpha 付き素材、roto の外側、有効なキーヤー (クロマ / ルマ / カラー) のあと) があれば、その alpha が絵と一緒に動きます (従来は RGB だけを返し、alpha が 255 に戻っていました)。LensDistortion の画面外の縁は、クリップのメディアが alpha を持つとき (ProRes 4444 / QTRLE / PNG など。フレームの内容ではなくクリップ単位のメタデータで判定) だけ透明になり、不透明な素材は従来の黒です (利用者判断 14 / 18)。メッシュワープとパペットも同じ経路 (applyClipMeshWarp) で alpha を運びます (従来から。Wave 14 で gate に固定)。alpha 付き素材を使う既存プロジェクトの書き出し結果が変わります。キーヤーも roto も前に無い不透明な素材の書き出しは変わりません (US-1301)。
- 書き出し例外 (欠陥修正): V1 が表示中でクリップが 1 本も無く、上位トラックにクリップがあるタイムラインは、透明な下地の上に上位トラックを合成して書き出せます (従来は GUI が事前に拒否するか、描画時に失敗していました)。タイムライン全体にクリップが 1 本も無い (全フレームが空の) 場合は従来どおり書き出しません。V1 にクリップがあって隙間のある区間の絵は変わりません (US-1312。利用者判断 3)。
- 書き出し例外 (欠陥修正): レンダーキューのジョブの範囲が 0 秒より後から始まり、マーク範囲が無いとき、音声もジョブの開始位置から切り出します (従来は音声がタイムラインの 0 秒から始まっていました) (US-1311)。
- 素材の取り込み (GUI の取り込み / drop、MCP の `import_media`) はロック中のトラックに置きません。トラックを明示してロック中なら「ロック中のトラックには配置できません」で拒否し (GUI はステータスバーに理由を出します)、自動配置はロック中のトラックを飛ばして次の空いた未ロックのトラック (無ければ新規) に置きます。配置設定が `AppendToFirstTrack` で V1 / A1 がロック中のときは拒否してステータスバーに理由を出します。検証に通ってからトラックを作るため、拒否したときに空のトラックや undo 点は残りません。リンクグループの番号は使用中の番号を飛ばして採番します (US-1306)。
- 主ストーリーライン: ON のとき、V1 へのメディアの drop は drop 位置への insert になり、V1 の端トリムと nudge も ripple します。V1 と他のトラックにまたがる nudge は拒否されます (選択した V1 クリップのリンク相手は対象外)。MCP の編集ツールは ON でも ripple しません。OFF のときの W と MCP の `trim_clip` は、下流のクリップがトリム量 d だけ動きます (従来は 2d 動いていました)。詳細は下の「主ストーリーラインと接続クリップ」 (US-1304 / US-1305)。
- リンクグループが 3 本以上のクリップのクロストラック drop で、全メンバーが一緒に移ります (2 クリップの AV リンクの動作は変わりません)。roto / マット / 親子付けは 1 回の張り替えで追従します (US-1313)。
- クリップの key が変わる編集のあと、位置 key のサイドカー 5 種とブラシのアニメーションが、roto と同じ張り替え (編集 1 回につき 1 回) に乗り、undo / redo の各段でも追従します。ブレードの右片に 3D テキスト / ブラシは付きません (Wave 17 から 3D テキストの設定とブラシのデータはクリップ自身が持ち、位置の張り替えの対象ではなく、コピー・複製・貼り付けで引き継がれます。US-1706。Wave 18 から分割の右片にも付き、右片のキーフレーム / エフェクト窓 / 音量エンベロープ / 3D テキストの時刻は分割位置ぶんずらされます。US-1807。タイムリマップは Wave 16 からクリップ自身のカーブが切った位置で 2 つに分けられ、両片で再生されます。US-1501 / US-1520。式と wiggle は Wave 16 からクリップ自身が持ち、分割後の両片に乗ります。US-1504 / US-1505)。パーティクルは filePath key です (US-1302 / US-1303)。
- FCPXML の読み込み: 音声付きの asset-clip は映像と音声のリンク対になります (US-1308)。マルチカムの音声 source / `audioStart` / 接続された mc-clip を取り込み、アングルが範囲より短いときは警告を出します (US-1309)。コンテナの `duration` を守り、0 秒より前に出る接続コンテナを 0 秒で切り詰めます (US-1310)。詳細は下の「FCPXML 読み込みの対応表」。実際の Final Cut Pro が書き出した .fcpxml での確認はどの行もまだ行っていません。
- 累積レビューの修正: 1 回の取り込みが clip key の張り替えを 2 回出さないよう 1 回に束ね、張り替え後にライブブラシのプレビューを選択中のクリップへ結び直します。クリップが 1 本も無いタイムラインではフレームを作らず、全フレームが空の書き出しは従来どおり拒否します (US-1320)。

Wave 13 の変更 (既存プロジェクトにも効くもの。書き出しの結果が変わるものは「書き出し例外」と明記):

- 書き出し例外: トラックの solo が書き出しのミックスに反映されます。solo のあるプロジェクトでは solo でないトラックが無音になります (トラックの mute とバスの gain / mute / solo は Wave 12 までと同じ)。solo のないプロジェクトの書き出しは変わりません (US-1209)。
- 書き出し例外: モバイル書き出し (V1 にクリップがあり、自動ラウドネスが OFF) とレンダーキューダイアログの手動追加が、タイムラインの音声ミックス (クリップ EQ、トラックの pan / gain、複数トラック、バス、AUX) を通ります。音声が「クリップ 1 本・編集無し」と同じ扱い (素通し) になるプロジェクトは、従来どおり V1 素材の音声を使うため変わりません (US-1210)。
- 書き出し例外 (欠陥修正): 不透明な素材でも、スタックに有効なキーヤー (クロマ / ルマ / カラー) があれば、後段のぼかしなどの FX のあとでも alpha が保たれます。キーヤーのない不透明な素材の書き出しは変わりません (US-1211)。
- FCPXML の読み込みは、トラック数の上限なしで全 lane を取り込み、transition・複合クリップ・マルチカム・clip / sync-clip を読めるようになりました (従来は読み飛ばして警告)。詳細は下の「FCPXML 読み込みの対応表」 (US-1204 〜 US-1207)。
- FCPXML の書き出しは、V2 以上の映像クリップを lane の子として書き、主ストーリーラインへの接続を接続クリップとして書きます。負のオフセット (J カット) の接続も書き出して読み戻せます (US-1208)。
- 連番静止画の書き出しの形式に EXR が加わりました (書き出しダイアログの種類は「連番静止画 (PNG / TIFF / EXR)」)。同梱の avcodec に exr エンコーダがあるときだけ選べ、無い環境では EXR は選択肢に出ません。表示参照 (既定) のほか、チェック「EXR をシーンリニアで書き出す」 (既定 OFF) でシーンリニアで書けます。この設定はユーザープリセットにも保存されます。PNG / TIFF の書き出しは変わりません (US-1212 / US-1213)。
- 接続クリップの分割・無音カット・貼り付け・bake・precompose・トラック操作の各経路は、接続の規則 (下の「主ストーリーラインと接続クリップ」) に従って接続を引き継ぎます。接続のないプロジェクトの編集結果は変わりません (US-1214)。
- 累積レビューの修正: ダイアログの手動追加で、保存済みプロジェクトのジョブに入れ子シーケンスの音声が入ります。主ストーリーラインの ON で、V1 以外のクリップを削除したときに V1 が詰まらなくなりました。主ストーリーラインの ON で貼り付けるとき、使える (ロックされていない) 音声トラックが無ければ何も貼り付けず、ロック中の音声トラックにクリップを書き込まなくなりました (US-1220)。

主ストーリーラインと接続クリップ (Wave 13。接続は明示操作、主ストーリーラインのモードは既定 OFF):

- V2 以上の映像クリップと音声クリップを、V1 のクリップに「接続」できます。編集メニューまたはクリップの右クリックの「主ストーリーラインに接続」で接続し、「接続を解除」で外します (新規ショートカットはありません。どちらも 1 操作 = Ctrl+Z 1 回)。接続したクリップは接続先 (アンカー) の移動・トリム・速度変更に追従し、タイムラインに接続線とバッジが描かれます。MCP の `connect_clip` / `disconnect_clip` でも同じ操作ができます (US-1201 / US-1202)。
- 編集メニューの「主ストーリーライン (マグネティック)」 (チェック式。コマンド ID は `timeline.storyline_mode`) は**既定 OFF** で、プロジェクトに保存されます (undo の対象外)。ON の間は V1 だけが insert / ripple 削除 (リンク相手も一緒に消える) / ripple トリム (Q / W) / 隙間詰めの対象になり、V1 に隙間が残りません (Wave 14 で V1 への media drop は drop 位置への insert になり、マウスの端トリムと nudge も ripple します。例外として + 方向の nudge は、開けた前の空きが後続の storyline insert や移動で詰まるまで残ります。US-1304 / US-1305)。V1 のリンクした音声は V1 に追従します。V2 以上や音声トラックへ素材・クリップを drop すると、開始位置が重なる V1 のクリップにその場で接続されます (重なる V1 クリップが無ければ接続せずに置きます)。OFF のときの動作は Wave 12 までと同じです (US-1203)。
- 接続はリンクグループ単位です (対になる音声も同じ接続先に付きます)。接続先は V1 のクリップだけで、V1 のクリップ自身は接続できません。
- 接続先の開始・イン / アウト点・速度・反転・ランプ・リマップが変わったとき、線形な接続先 (速度一定・非反転・ランプとリマップ無し) では、接続クリップは同じ素材フレームに付いたまま動きます。非線形な接続先では、接続先の開始からの位置を保ちます (FCP との既知の差)。接続先の前後にはみ出してもかまいません。追従先に置き場所が無いときは、元の位置 (空いていなければ自トラックの末尾) に置いて接続を解除し、ステータスバーに「「<名前>」の接続を解除しました (退避先のトラックがありません)」を出します。
- 接続先を消すのは明示的な削除 (Delete / Shift+Delete / MCP の `delete_clip` など Timeline の削除操作) だけで、そのとき接続クリップも連動して削除されます。MultiCam 適用・新規シーケンス化・読込など、それ以外の理由で接続先が消えたときは、接続クリップを残して接続を解除し、ステータスバーに「「<名前>」の接続を解除しました (<理由>)」の警告を出します。ロック中のトラックの接続クリップと、削除される区間の外にはみ出した接続クリップも、削除せず解除 + 警告です。
- 接続がある間は、V1 トラックの削除と、V1 を起点または終点にするトラックの移動が拒否されます。ロック中のトラックの接続は動かさず、解除 + 警告です。
- 接続先の分割では、接続クリップが位置を変えずに左右の片へ振り分けられます (接続クリップ自身を分割したときは右片も同じ接続先に付きます)。cut → paste、複製、新規シーケンス化は接続を複製しません。bake (映像・音声) は接続を保ちます。無音カットで除去した区間にある接続クリップは、削除せず解除して残ります。MultiCam を適用すると接続は解除されます。
- FCPXML から取り込んだ接続クリップは、モードが OFF でも接続として取り込まれ、同じ規則で追従します。
- 主ストーリーラインの ON では、V1 へのメディアファイルの drop が drop 位置への insert になり、V1 の端トリム (リンクした音声も開始位置固定) と nudge も ripple します (Wave 14。US-1304 / US-1305)。nudge で + 方向に開けた前の空きは、後続の storyline insert や移動で詰まるまで V1 に残ります。V1 と他のトラックにまたがる選択の nudge は拒否されます (選択した V1 クリップのリンク相手は対象外)。ブレードと MCP の編集ツールは ON でも ripple しません (従来どおり)。OFF のときの W と MCP の trim_clip は、下流のクリップがトリム量 d だけ動きます (従来は 2d 動く欠陥の修正)。

FCPXML 読み込みの対応表 (Wave 13 / Wave 14。実際の Final Cut Pro が書き出した .fcpxml での確認は、どの行もまだ行っていません):

| FCPXML の要素 | 取り込み方 | 実機確認 |
|---|---|---|
| lane (接続クリップ) | トラック数の上限なし。lane は 0 を先頭に番号の絶対値が小さい順に並べ、飛び番を詰めて 1 lane 1 トラック。音声専用の素材は音声トラック (US-1204) | 自作 fixture で確認 |
| clip / sync-clip | コンテナを平坦化して、子の映像・音声を取り込む (US-1204) | 自作 fixture で確認 |
| 音声付き asset-clip | `<asset>` が `hasAudio="1"` で音声専用でなく、`srcEnable` が video 以外の asset-clip は、映像と同じ offset / start / duration の音声クリップを同じ番号の A lane に作り、V + リンク A の対 (リンクグループ) として取り込む。接続クリップなら映像側と同じ接続先に付く。`<clip>` に明示の音声の子があるときは複製しない (US-1308) | 自作 fixture で確認 |
| 接続クリップ | 主ストーリーラインへの接続 (`anchorUid` / `anchorOffsetSec`、負のオフセット = J カット) として取り込む。音声のみの spine クリップに付いた子は接続を解除し、警告「主ストーリーラインが音声クリップのため接続を解除しました: <名前>」 (US-1204) | 自作 fixture で確認 |
| gap に接続された子 | gap の位置を基準に取り込むが、接続にはしない (FCP では接続になる。既知の差) | 自作 fixture で確認 |
| 負の lane の映像 | V に置き、警告「lane N の映像は FCP では主ストーリーラインの下に合成されます。V<n> に置きました。」 (合成順が FCP と逆になる。既知の差) | 自作 fixture で確認 |
| transition | 前後のクリップの両縁に CrossDissolve (Center)。前後が重なる形は重なりの中点で詰める。ハンドル不足は長さを縮めて警告。先頭・末尾は FadeIn / FadeOut。名前が Cross Dissolve 以外のものは CrossDissolve に置き換えて警告 (US-1205)。前後のクリップが取り込み後に同じトラックで接していない場合 (別トラックに置かれた、間が空いている、または重なりを詰めた結果が別トラックに分かれた場合) は transition を付けず、「未対応の要素を読み飛ばしました: transition (行 N)」の警告を出す。 | 実機未確認 (transition の時刻配置は自作 fixture のみ) |
| 複合クリップ (media/sequence + ref-clip) | ネストシーケンス (`sequenceRefId`) として取り込む。入れ子は深さ 8 まで、循環参照は警告して読み飛ばす。MCP `import_fcpxml` の応答 `sequences` に入れ子の ID が入る。取り込み直後の undo 1 回で取り込み前の状態 (入れ子シーケンスを含む) に戻る (US-1206) | 自作 fixture で確認 |
| マルチカム (media/multicam + mc-clip) | 有効アングル (`mc-source` の `srcEnable` が video / all。無ければ最初のアングルを使い警告) の spine を、mc-clip の区間で切り出して平坦化する。有効な音声アングルが別なら音声トラックの接続クリップ。使わなかったアングルは警告に列挙 (US-1207)。`srcEnable="audio"` の source は音声アングルとして取り込み、mc-clip の `audioStart` / `audioDuration` を音声クリップの開始と長さに使う。lane が 0 以外の mc-clip (接続されたマルチカム) は読み飛ばさず、mc-clip を囲む spine の親クリップへの接続クリップとして取り込む (別アングルの音声は映像の切り出しに接続)。アングルが mc-clip の範囲より短いときは末尾を空け、警告「mc-clip <名前> のアングル <アングル> が範囲より <秒> 秒短いため末尾を空けました」を出す (US-1309)。mc-angle 内の transition は「mc-angle 内の transition を読み飛ばしました (N 件)」の警告で読み飛ばす。 | 実機未確認 (mc-clip の属性は自作 fixture のみ。`audioStart` / `audioDuration` は DTD の記憶に基づく) |
| コンテナ (clip / sync-clip / mc-clip) の範囲 | コンテナの `duration` を枠の終端に使い、超える子は切り詰めて警告「コンテナの長さを超えるクリップを切り詰めました: <名前> / <ref>」、枠の外に完全に出た子は警告「コンテナの範囲外のクリップを読み飛ばしました: <名前> / <ref>」で読み飛ばす。接続されたコンテナが 0 秒より前に出る分は 0 秒で切り詰め (警告「接続クリップをタイムライン 0 で切り詰めました」)、子は切り詰め後の枠で配置する (US-1310) | 自作 fixture で確認 |
| 上記以外の要素 | 従来どおり、警告「未対応の要素を読み飛ばしました: <要素名> (行 N)」で読み飛ばす | - |

Wave 13 の保存形式 (.veditor。`PROJECT_FORMAT_VERSION` は 2 のまま):

- 任意キーが 3 つ加わりました: クリップの `anchorUid` と `anchorOffsetSec` (接続されているときだけ)、プロジェクトの `storylineMode` (ON のときだけ)。旧ファイルはそのまま読め、旧ビルドでも読めますが、旧ビルドで再保存すると接続とモードは失われます。読込時に接続先の uid が見つからない接続は、解除 + 警告です。プロジェクトの比較 (compare) は `anchorUid` / `anchorOffsetSec` を無視します。

Wave 12 の変更 (既存プロジェクトにも効くもの。書き出しの結果が変わるものは「書き出し例外」と明記):

- V1 が空で上位のトラックに映像がある書き出しは、通常 / モバイル / MCP の `export_video` / バッチ (自動ラウドネス ON / OFF) のすべての入口で音声トラックが付きます (書き出し例外。音声クリップが無ければ無音、あれば従来は落ちていた音声が混ざります。ただし自動ラウドネス ON のバッチで音声クリップが無いタスクは、従来どおり無音として拒否されます (下の制限事項と同じ。無音のトラックを書くのはバッチ OFF だけです))。V1 にクリップがあるプロジェクトと、映像が 1 つも無いプロジェクトは変わりません (US-1109)。
- 逆再生クリップを、ハンドル付き (素材の範囲内に収まるものを含む) で RenderInPlace に焼き込むと、クリップ末尾まで映像と roto マスクが元のタイムラインと同じソースフレームになります。焼き込みの fps がストリームの fps より高く素材末尾に達する焼き込みは、末尾で最後のフレームを保持します (書き出し例外。通常の書き出しと、素材末尾に達しない順方向の焼き込みは変わりません) (US-1103)。
- 書き出しの進捗は job の uuid で絞られ、進捗ダイアログのキャンセルはそのジョブだけを止めます (従来は共有キュー全体が止まりました)。ジョブは追加時に ACES の設定を写して持つため、あとで ACES 設定を変えても追加済みのジョブは変わりません。書き出し結果は変わりません (US-1108)。
- レンダーキューダイアログは、専用のキューではなくメインの共有キューを使います。ダイアログから追加したジョブも書き出し完了の通知に数えられ、プロジェクトの ACES が有効なときは ACES 付きで書き出され (書き出し例外)、書き出しダイアログの音量ゲイン (`loudnessGainDb`) も明示して持ちます (US-1125)。
- マットの設定や、バスパネルのバス割当・gain / mute / solo / 名前のように自前の undo 点を積まない編集は、直前の undo 点に吸収されます (吸収した編集は redo を捨てます)。マット設定のあとに別の編集を undo してもマットは消えません。ミキサーのストリップのコンボでバスを割り当てる操作は自前の undo 点 (「トラックのバスを変更」、Ctrl+Z 1 回) になり、タイムライン状態と一緒に undo / redo されます。書き出し結果は変わりません (US-1107)。
- GPU プレビュー (GLPreview) の特殊合成 (Echo / ローリングシャッター補正) は、焼き込み済みフレームを 1 つの入口から表示します。roto の alpha とグレードが二重に掛からなくなります (プレビューだけが変わり、書き出しは変わりません。Wave 11 から持ち越した「GPU で roto の alpha が落ちる」不具合は再現せず、実際の原因は二重のグレードでした) (US-1106)。
- RenderInPlace は焼き込み時の元の roto を `renderInPlaceOriginalRoto` に保存し、「元のクリップに戻す」 (分解) で元の roto が復元されます (1 undo。書き出し結果は変わりません) (US-1102)。
- クリップを V トラック末尾 / A トラック末尾の「新トラックの帯」 (常時表示の 10 px の行) に drop すると、トラックが新設されクリップがそこへ移ります (1 操作 = Ctrl+Z 1 回、undo の文言は「クリップを新しいトラックへ移動」。リンク相手は同じ番号の相方の種類のトラック (無ければ新設) へ付いて動きます)。書き出し結果は変わりません (US-1117)。
- roto / 親子付け / マットのキーは、クリップの `uid` を優先して見分けます。リンク番号 0 で同一の貼り付けクローンも、それぞれ自分のエントリを持ち続け、手前のクリップをまたぐ並べ替えでもエントリは外れません。すべてのクリップは `uid` を持ち (挿入 / 読込 / 貼り付け / 分割で採番。分解で衝突したときも新しい uid)、プロジェクトの比較 (compare) では uid は無視されます。書き出し結果は変わりません (US-1118 / US-1119)。
- トラックのフェーダー gain と pan は `trackMix` として保存され、再生と書き出しに反映されます (書き出し例外。gain 1.0 以外で保存したプロジェクトは、従来は読込で gain が 1 に戻っていたため、再読込後の再生と書き出しが変わります。すべてのトラックが既定値 (gain 1.0 / pan 0) のときは書きません)。クリップ pan が 0 以外でトラック FX の無い書き出しは FX 経路に移り、pan が掛かります (書き出し例外) (US-1114)。
- バスの割当・gain・mute・solo と AUX センドを持つプロジェクトの書き出しに、それらが反映されます (書き出し例外。AUX センドは再生にも接続されます)。AUX はバス FX を通さない並列加算です (トラックの solo の書き出し反映は Wave 13 で入りました (US-1209)) (US-1122)。
- 音声の PCM タップは `readData` の 1 か所の epilogue で書き込みます (デコーダ停止中の無音と通常のブロックが合流したあとで、一時停止中は書きません)。スペクトラムアナライザはマスターまたはトラック (FX 後・フェーダー前) を選べ、無信号のときは 12 dB/s で床まで減衰します。書き出し結果は変わりません (US-1116)。
- 自動ラウドネスの音声ミックスと測定は GUI スレッドの外で実行されます。通常 / モバイル書き出しは進捗ダイアログ「音声を準備しています…」 (キャンセル可) を出し、MCP の `export_video` (`autoLoudness=true`) は準備中も `get_export_status` が応答します。ミックスは GUI 側の計画 (`buildMixPlan`) と Timeline に依存しない実行 (`executeMixPlan`) に分かれました。書き出し結果は変わりません (US-1104 / US-1105 / US-1127)。

Wave 12 の追加機能 (すべて既定 OFF または非表示、または明示操作):

- 音声クリップの右クリック > 「クリップ EQ…」で、音声クリップエディタの EQ パネル (「クリップ EQ」チェックと 4 バンドの周波数 / ゲイン / Q) が開きます。1 操作 = Ctrl+Z 1 回 (「クリップ EQ を変更」)。再生と書き出しのミックスに掛かり、入れ子のクリップは子を優先、無ければ親 (直列にはしません) です。
- 音声 Dock のチャンネルストリップに、パンのスライダ (中央スナップ) とバス割当のコンボ (「マスター」とバス名) が加わりました (undo の文言は「トラックのパンを変更」「トラックのバスを変更」)。
- 音声バスパネルの「センド」表で、バスごとにトラックのセンド量 (レベル (dB)。-60 dB 以下でセンド無し) とプリフェーダーを設定できます (undo の文言は「AUX センドを変更」)。
- スペクトラムアナライザのタップ元の選択 (マスター / A<n>)。

Wave 12 の保存形式 (.veditor。`PROJECT_FORMAT_VERSION` は 2 のまま):

- 任意キーが 4 つ加わりました: クリップの `uid` (空でないときだけ)、クリップの `clipEq` (クリップ EQ が有効なときだけ)、RenderInPlace のクリップの `renderInPlaceOriginalRoto` (元の roto があるときだけ)、`audioMixer.trackMix` (トラックごとの gain / pan。いずれかのトラックが既定値でないときだけ書き、その場合は全トラックを並べます)。旧ファイルはそのまま読め、旧ビルドでも読めますが、旧ビルドで再保存するとこれらのキーは失われます。書き出し設定 (ExportConfig) に加わった保存項目はありません (プロジェクトには保存しません)。

Wave 11 の変更 (既存プロジェクトにも効くもの):

- 自動ラウドネスが ON の GUI 書き出し (通常 / モバイル) で、音声の再生シーケンスが空のプロジェクト (音声クリップが無い) は、出力の音声が V1 素材の音声ではなく無音になります (挙動変更)。バッチの出力は変わらず、MCP の `export_video` は Wave 10 と同じ結果です。自動ラウドネスが OFF の書き出しと、音声がある ON の書き出しも変わりません。
- 自動ラウドネスが ON の GUI 書き出し (通常 / モバイル) で、音声ミックスの作成に失敗したとき (無音ミックスの失敗を含む) は、正規化なしで書き出さずにジョブを拒否します (挙動変更)。GUI では通常書き出しは「Export Failed」、モバイル書き出しは「モバイル書き出し失敗」ダイアログに空でないエラーが表示され、ジョブはキューに入りません (MCP の `export_video` では get_export_status の `failed` と空でない `error` で観測できます)。
- 逆再生クリップを、タイムリマップ / 速度ランプ付き、またはハンドルが素材の範囲 (イン点より前 / 素材末尾より後ろ) にはみ出す状態で RenderInPlace に焼き込むと、焼き込み結果の映像と roto マスクが元のタイムラインと同じソースフレームになります (欠陥修正。素材の範囲内に収まるハンドルは Wave 12 の変更を参照)。順方向のクリップと通常の書き出しは変わりません。
- roto を持つクリップ、または alpha 付き素材では、色補正 / HSL セカンダリ / カーブ / LUT のあと、および FX パックの幾何でない FX のあとでも alpha が保たれます (CPU プレビューと書き出しの両方。入力に alpha が無いプロジェクトの書き出しは変わりません)。幾何 FX / メッシュワープ / パペットのあとは、据え置いた制限事項を参照してください。
- 親付きクリップのプレビューは、書き出しと同じ判定 (`parentLayerAt`) で親を採用します。一時停止中の CPU のみのプレビューで無効化した親に追従しなくなり、トランジションの重なり区間で incoming 側のクリップを親にした子は親なしになります。親のフレームが取れないときも親を採用しません (書き出しと同じ)。プレビューだけが変わり、書き出しは変わりません。
- クロストラック drop は undo の対象になりました (「クリップをトラック間移動」)。リンク相手の移動とトラックの新設を含めて 1 操作 = Ctrl+Z 1 回です。
- リンクした音声トラックへのクロストラック drop で、リンク相手の映像クリップの roto / 親子付けも、移動後のクリップに付いたまま動きます (欠陥修正)。
- トラックマットは、主クリップのクロストラック drag、リンクした音声トラックへの drop、範囲リップル (文字起こし編集) でも、元のクリップに付いたまま動きます (欠陥修正)。マットのデータも roto と同じく Timeline が持ちます。マットの設定操作そのものは従来どおり undo の対象外です。
- ディエッサーの試聴 (listen) は、そのトラック自身に付いて動きます。トラックの削除 / 追加 / 移動とその undo / redo の前後でも、試聴が別のトラックに移りません (欠陥修正)。

Wave 11 の追加機能 (すべて既定 OFF または非表示):

- 字幕エディタ (挿入 > 字幕エディタ…) に「分割」と「結合」が加わりました。1 行を選び、「分割位置 (ms)」を指定して「分割」を押すと、その時刻で 2 つの字幕に分かれます (単語の時刻がある字幕は単語ごとの時刻で振り分け、無ければ文字数の比で分けます。話者は両方に複製されます)。隣り合う同じ話者の 2 行を選んで「結合」を押すと 1 つになります (テキストは半角スペース 1 つで連結)。範囲外の位置、隣り合わない行、話者の違う行では押せません。
- 環境設定 > 「書き出し完了を通知する」 (既定 OFF)。ON にすると、通常 / モバイル / MCP の書き出しがすべて終わったとき、ステータスバーに「書き出しが完了しました (N 件、失敗 M 件)」を 10 秒表示し、ウィンドウを点滅させて音を鳴らします。
- 表示 > 「スペクトラムアナライザ」 (既定は非表示の Dock)。master バスの音声を 48 kHz の 2048 点 FFT で表示します (表示だけで音声は変わりません)。Dock を出している間だけ PCM タップが有効になります。
- オーディオ > Track EQ > A<n> > 「4 バンド EQ へ移行」。旧 3 バンドの EQ を現行の 4 バンド トラック EQ へ移します (1 操作 = Ctrl+Z 1 回、undo の文言は「EQ を 4 バンドへ移行」)。プロジェクトの読込では変換しません。

Wave 10 で変わったこと (既存プロジェクトにも効くもの):

- ロトスコープ (roto) が書き出しに反映されます (Wave 10)。**roto を設定した既存プロジェクトの書き出しは、Wave 9 までと変わります** (従来はプレビューだけで、書き出しには出ませんでした)。通常 / モバイル / バッチ (別プロジェクトのタスクや保存済みキューのようにファイル経由のジョブでも、ブラシマスク (brushMask) を含めて) / MCP `export_video` の書き出し、静止画書き出し、RenderInPlace に反映され、トランジションの incoming 側のクリップにも掛かります。入れ子シーケンスの中のクリップは対象外で、Echo のサンプルフレームには掛かりません。roto を持つタイムラインは Smart Render の素通し (再エンコードなしのコピー) の対象外になり、通常の再エンコードで書き出されます。プロキシを使っているときは、書き出しは元素材の解像度で roto を適用するため、プレビューと解像度が違って見えることがあります。roto の無いプロジェクトの書き出しは変わりません。
- RenderInPlace (「効果を焼き込んで差し替え」) でも roto が焼き込まれます。roto を持つクリップを焼き込むときは、選んだコーデックにかかわらずアルファ付きの ProRes 4444 (MOV) で書き出されます (roto は範囲外のアルファを 0 にするため)。焼き込み後は元のクリップの roto が外れ、新しいクリップには roto が残りません (undo で元に戻ります。分解 (decompose) で元の roto が復元されるのは Wave 12 からです)。
- roto はクリップ編集に追従し、undo の対象です。削除 / 分割 / 移動 / リップル / 範囲リップル (文字起こし編集) / ペースト / ドラッグ並べ替え / トラック増減 / nudge / 複製 / ギャップ詰め / 全トラック分割 / リフト、および主クリップのクロストラック drag で、roto は元のクリップに付いたまま動きます (クロストラック drop の undo は上の Wave 11 の変更を参照)。roto の編集 (ロトツール) は 1 操作 = 1 undo です (クリップ削除の undo で roto も戻ります)。従来は編集後に roto のキーがずれることがありました (欠陥修正)。
- MCP `export_video` は `autoLoudness` / `targetLufs` を省略するとプリセットの設定に従います。自動ラウドネスが ON のユーザープリセットを `preset=` で使う既存の MCP 呼び出しは、引数を足さなくても音量が正規化されるようになります (挙動変更。従来どおりにするには `autoLoudness=false` を明示)。詳細は MCP の節の `export_video` の説明を参照。
- 音声 Dock の操作が undo の対象になりました (ジェスチャ単位: スライダーやダイヤルのドラッグ 1 回 = 1 undo。マスターは EQ / ディエッサーが対象。wheel は 1 ノッチ 1 回、ディエッサーはスピンボックスの確定で 1 回)。ディエッサーの試聴 (listen) とレガシーのマスターコンプは対象外です。
- selftest が稀にハングする原因は、アプリ自身の Qt メッセージハンドラが Qt のシグナル / スロットのロックを保持したまま自己デッドロックすることでした (トラックの削除、トラック追加 / 削除の undo で起こり得ました)。ログとクラッシュのハンドラを修正し、mixer-dock 0/300、mcp 0/100、track-ops 0/100 でハングは出なくなりました (到達)。selftest のタイムアウト時は `.omc/artifacts/hang-dumps/` に (Windows のみ) minidump (.dmp、必須) とテキストスタック (.txt、ベストエフォート) が書かれます。

据え置いた制限事項:

- roto の alpha は、Echo / ローリングシャッター補正が有効なクリップでは、Echo の軌跡が roto で切り抜かれず、roto で透過にした外側に軌跡が見えます。幾何 FX・メッシュワープ・パペットピンのあとの alpha は Wave 14 で保たれるようになりました (書き出しと CPU プレビュー。GPU プレビューは従来のまま)。グレード段と幾何でない FX のあとは、プレビュー (CPU と GPU) と書き出しで保たれます。
- 自動ラウドネスが ON のバッチ書き出しは、測定できない (NaN) 音声や -70 LUFS 以下の無音を拒否します (無音は書き出さない方針)。GUI (通常 / モバイル) と MCP は同じ素材を 0 dB で書き出すため、方針が異なります。
- 自動ラウドネスが OFF のバッチ書き出しで音声の再生シーケンスが空のタスクは、V1 素材の音声へフォールバックします (V1 が空で上位トラックに映像があるときは無音のミックスになります (US-1109))。GUI の ON では無音になります。
- 書き出し完了の通知は、バッチ書き出しの専用キューと RenderInPlace のローカルキューの対象外です。レンダーキューダイアログの「キュー全体を停止」ボタンは、共有キュー全体 (MCP や通常書き出しのジョブを含む) を止めます。待機中のジョブは一覧に残ります。「選択ジョブを中止」は選んだジョブだけを止め、待機中のジョブは一覧から削除されます (Wave 16。US-1507)。
- 旧 3 バンド EQ の 4 バンド移行は、表現できる設定だけが対象です (プリアンプ 0 dB、スロット 0〜2 のうち平坦でない帯が 2 つ以下、周波数 / ゲイン / Q が 4 バンド EQ の範囲内、そのトラックのディエッサー / コンプレッサー (比率 1 超) / リバーブ (ミックス 0 超) が無効 (有効だと処理順が変わるため))。表現できないときはメッセージを出して何も変えません。プロジェクトの読込では変換せず、メニューの明示操作だけで移行します。移行後の PCM は元の EQ と近似で、フィクスチャでの差は最大 2 LSB です。
- ディエッサーの試聴 (listen) の復元は「トラック自身に付く」方式です。undo で戻したトラックの試聴を、後から追加したトラックが引き継ぐことはありません。
- 親付きクリップ: 親素材のファイルは存在するが 0 バイトでデコードできない場合、プレビュー (VideoPlayer の CPU / トラック経路) と書き出し (renderFrameAt) のどちらも親無しと同じに描き、子は親の変換に従いません (parentLayerAt は hit / decodable を返しますが、VideoPlayer は親を採用しません: parentHit = 0、parentHitDecodable = 0、parentSourceIndex = -1。Wave 18 の US-1812 G11 で実測して固定。Wave 17 までの「整列は親ありとして計算し、描画は親を省く」は誤りでした。parentLayerAt の decodable 判定を実デコード結果に合わせる変更は Wave 19 で入りました。0 バイトの親は parentLayerAt も decodable=false を返し、VideoPlayer と一致します。US-1913)。V1 上のキーフレーム付きクリップがトランジションの借用区間にあるときは、整列 / サーフェスツール (メッシュワープ / パペットピンの共通の編集ツール) はクランプした時刻で評価します。
- 自動ラウドネスは RenderInPlace / レンダーキューダイアログの手動追加では適用しません (設計)。
- Echo / ローリングシャッターの特殊合成は、ソースフレームの取得関数がプレビュー (decodeClipFrameAtSourceTime) と書き出し (renderClipSourceFrame) で別実装です (現状の結果は一致)。
- 自動ラウドネスの準備 (ミックスと測定) は、バッチ書き出しでは同期実行です (GUI の通常 / モバイル書き出しと MCP の `export_video` (`autoLoudness=true`) は非同期)。非同期の準備のキャンセルは次の ffmpeg 起動前に効き、すでに走っている ffmpeg は終わるまで続きます。音声シーケンスが空のときの無音トラックの計画 (Timeline の読み取り) は GUI スレッドで行い、作成は準備と同じく別スレッドで行います (キャンセルも効きます)。
- 自動ラウドネスを使わないレンダーキューダイアログの手動追加 / RenderInPlace の経路では、音声ミックスの準備が GUI スレッドで同期実行され、キャンセルもタイムアウトもできません (Wave 12 から。US-1210 の持ち越し)。
- AUX センドは、バス FX を通さない並列加算です (センド先のバスのエフェクトは掛かりません)。
- スペクトラムアナライザは、再生を一時停止している間は新しい音を取り込まず、表示が床まで減衰するだけです。表示できるのはマスターまたはトラック (FX 後・フェーダー前) で、バスは選べません。
- 旧ビルドで Wave 12 のプロジェクトを開いて再保存すると、`uid` / `clipEq` / `renderInPlaceOriginalRoto` / `trackMix` のキーが失われます (旧ビルドでも開けますが、クリップ EQ、トラックの gain / pan、焼き込み前の roto は保存されません)。
- 旧ビルドで Wave 16 のプロジェクトを開いて再保存すると、wiggle / expressions / autoOrientToCamera / wigglesPerSecond のキーが失われます (旧ビルドでも開けますが、クリップの wiggle と式、カメラへ自動的に向ける設定、Wiggle Path の毎秒のウィグル数は保存されません。新ビルドで保存したファイルは、旧ビルドで開いても wiggle と式が効きません。旧形式の wiggleClipEntries / expressionBindingsEntries は新ビルドが読み込み時にクリップへ移し、保存では書きません)。
- ストーリーライン ON ではメディアビン / ファイルの drop でも新トラックを作ります (V の帯は映像ファイル、A の帯は音声を持つファイルを音声のみとして取り込みます。Wave 15。US-1407)。OFF では従来どおり、帯へ drop できるのはタイムライン上のクリップだけで、メディアビンからの drop では新しいトラックは作られず、映像クリップを A の帯へ、音声クリップを V の帯へ drop した場合は無視されます。
- EXR 連番書き出しは、同梱の avcodec に exr エンコーダがある環境でだけ選べます (Wave 13 で出荷。エンコーダが無いと種類のコンボに EXR は出ません)。
- 幾何 FX の alpha (A-05) は Wave 14 で直りました (US-1301)。DisplacementMap / LensDistortion を含む幾何 FX は alpha を運び、LensDistortion の画面外の縁は、クリップのメディアが alpha を持つときだけ透明、不透明な素材は従来の黒です (利用者判断 14 / 18。書き出し結果の変更点は Wave 14 の変更を参照)。メッシュワープ / パペットも同じ経路 (applyClipMeshWarp) で alpha を運びます。これは書き出しと CPU プレビュー (tlrender の描画経路) の変更で、GPU プレビューは従来のままです。残る制限: Echo / ローリングシャッター補正が有効なクリップでは、レンズのあとに alpha を落とす FX (ぼかしなど) を置くと縁が不透明に戻ります (レンズのあとが alpha を保つ FX だけなら透明のままです)。Echo と roto を併用すると、Echo の軌跡は roto で切り抜かれず、roto で透過にした外側に軌跡が見えます。
- キーヤー後の alpha の運搬 (US-1211) は tlrender の描画経路 (書き出しと CPU プレビュー) の変更です。Exporter::doExport が applyEffectStack を直接呼ぶ旧書き出し経路との一致は、Wave 11 の roto の alpha (US-1004) と同じ扱いで、揃えていません。VideoPlayer がプレビューで applyEffectStack を直接呼ぶ経路 (調整レイヤーの適用 VideoPlayer.cpp:769 と、プレビューの FX スタック VideoPlayer.cpp:4606) もキーヤー後の alpha の運搬は行わず、US-1004 と同じ扱いで揃えていません。
- MainWindow が位置で持つサイドカーのうち 3 種 (3D テキストの設定、タイムリマップ、ライブブラシのアニメーション) とブラシのアニメーションの項目は、roto と同じ張り替え (編集 1 回につき 1 回) に乗り、undo / redo の各段でも追従します (Wave 14。US-1302 / US-1303)。ブレードの右片に 3D テキスト / ブラシは付きません (Wave 17 から 3D テキストの設定とブラシのデータはクリップ自身が持ち、位置の張り替えの対象ではなく、コピー・複製・貼り付けで引き継がれます。US-1706。Wave 18 から分割の右片にも付き、右片の局所時刻は分割位置ぶんずらされます。US-1807。タイムリマップは Wave 16 からクリップ自身のカーブが切った位置で 2 つに分けられ、両片で再生されます。US-1501 / US-1520)。パーティクルは filePath key で持つため張り替えの対象外です。式のバインドと wiggle のパラメータは Wave 16 からクリップ自身が持ち、サイドカーではありません (US-1504 / US-1505)。Wave 15 から、タイムリマップ / 3D テキスト / 式 / wiggle はダイアログの確定 1 回が undo 点 1 つ (Ctrl+Z 1 回) になり、値ごと undo / redo に乗ります (US-1401)。ブラシは従来どおりです。 (Wave 17 で変更) ブラシの設定の確定も undo 点 1 つ (Ctrl+Z 1 回) です (US-1706。Timeline.cpp:8160 の saveUndoState("ブラシを変更"))。uid の並びが同一のトラックの入れ替えと連続削除の制限は解消しました (読み込み時に映像トラックをまたぐ重複 uid を修復します。US-1405)。
- reversed (一様速度) のクリップの分割は、両片が素材フレームを保ちます (Wave 15。US-1406)。ブレード / 全トラックブレード / 範囲上書き / 3 点上書き / 範囲削除 / 接続の分割など、reversed クリップの分割を伴う操作はすべて両片の素材を保ちます。reversed クリップのフリーズフレームは再生ヘッド位置の素材を保持します (従来は元の末尾)。速度ランプまたはタイムリマップを持つクリップの分割は、Wave 16 から両片が素材区間と長さを保ちます (書き出し結果の変更点は Wave 16 の変更を参照。US-1501)。
- FCPXML の書き出しは、他のクリップと重なる接続のない V2 以上のクリップを、重なる spine クリップの lane の子として書きます (FCPXML は接続なしの重なりを表せないため)。書き出した FCPXML を読み戻すと、そのクリップは接続クリップになります。
- 主ストーリーラインの ON では、V1 へのメディアファイルの drop が drop 位置への insert になり、V1 の端トリム (リンクした音声も開始位置固定) と nudge も ripple します (Wave 14。US-1304 / US-1305)。nudge で + 方向に開けた前の空きは、後続の storyline insert や移動で詰まるまで V1 に残ります。V1 と他のトラックにまたがる選択の nudge は拒否されます (選択した V1 クリップのリンク相手は対象外)。ブレードと MCP の編集ツールは ON でも ripple しません (従来どおり)。OFF のときの W と MCP の trim_clip は、下流のクリップがトリム量 d だけ動きます (従来は 2d 動く欠陥の修正)。
- タイムリマップとフリーズフレームは、保存済みプロジェクト経由の書き出し (レンダーキューのファイル指定とバッチ書き出しの File) にも乗ります (Wave 15。US-1402。書き出し結果の変更点は Wave 15 の変更を参照)。式と wiggle は Wave 16 から書き出しにも乗ります (US-1504 / US-1505。ファイル指定ジョブの式の audioLevel() は Wave 16 では 0、Wave 17 から実際の音声レベル。書き出し結果の変更点は Wave 16 / Wave 17 の変更を参照)。3D テキスト / ブラシアニメーションは Wave 17 から書き出しにも乗ります (US-1707 / US-1708。書き出し結果の変更点は Wave 17 の変更を参照)。
- FCPXML のマルチカムは平坦化して取り込みます。MultiCamSession としての取り込みは未対応です。FCPXML の書き出しと読み戻しの往復で接続のない重なりが接続クリップになる点は、FCPXML の表現の限界として据え置きです。
- Wiggle Path (シェイプモディファイア) は、毎秒のウィグル数を 0 より大きくするとクリップの時間で変化します (Wave 16。US-1502)。時間変化中は点の変位の振幅が最大で 2 倍になります。0 (既定) のあいだは従来どおり静的です。
- 音声トラックの片は速度曲線を持たず、順方向の音声片は 1x (クリップの speed のまま) で再生されます。ramp の末尾の静止区間や t* 付近で分割した片は、映像の平均速度には合わず、プレビューでも 1x になります (従来からの制限)。reversed の音声片は片の平均速度で再生されます (0.1x 未満はプレビューでクランプ)。atempo OFF で分割した片の ramp は原点が揃いません (従来と同じ)。分割後の音声の書き出しは分割前と連続しません (Wave 16。US-1501)。
- RenderInPlace の焼き込みで、素材の fps を読めない roto クリップのマスクのフレーム番号は、従来どおり 30 fps で決まります (レンダーキューのファイル指定はプロジェクトの fps に変わりました。RenderInPlace 側の修正は Wave 18 候補で、US-1702 は見送りました。US-1520)。 (Wave 18 で変更) RenderInPlace の一時タイムラインもプロジェクトの fps を使います (RenderInPlace.cpp:454。US-1802)。
- バッチ書き出しで、保存済みプリセットとして解決できないプリセット名のタスクは、Wave 16 から失敗 (Failed) になり、出力は作られません (Wave 16。US-1510)。失敗するのは、キューに積んだ時点で解決できなかった名前 (実行時にもう一度引き直します) だけで、MCP の export_video には波及しません。
- バッチ書き出しの音声: 現在のプロジェクト以外のファイルを指すタスク (task.timeline が null) は、自動ラウドネスが OFF のときだけ従来どおり元ファイルの音声で書き出されます。自動ラウドネスが ON のときは測定できないため、Queue::processNext がエラー「自動ラウドネス: 現在のプロジェクト以外のタスクでは測定できません」を記録し、RenderQueue がジョブを拒否します (書き出されません)。バッチ設定ダイアログには、組み込み名 (1080p / 720p / 4K) と同名のユーザープリセットは出ません (組み込みが優先)。ミックスはタスク実行時のタイムラインから作られるため、キュー投入後の編集が反映されます (映像と同じ)。タイムラインの長さが 0 より大きく音声の再生シーケンスが空でないときだけミックスを作ります (V1 が空で上位トラックに映像があるタスクは例外で、音声が無くても無音のミックスを作ります。長さ 0、または音声トラックが無い / 音声を持つクリップが無いときは従来どおり元ファイルの音声で、警告は出ません。全トラックがミュートでも音声を持つクリップがあれば、ミュート分を除いた無音のミックスで書き出され、警告は出ません。通常書き出しと同じ)。ミックスの作成に失敗したときは元ファイル音声で書き出し、書き出しが成功した場合だけタスクのメッセージが「Export complete (タイムライン音声ミックスの作成に失敗したため元ファイル音声で書き出します: <原因>)」になります (書き出しが失敗した場合はエラーメッセージが優先され、警告は残りません)。
- 書き出し設定の音声ビットレートは音声を再エンコードする経路にだけ効きます。素材の音声をそのままコピーする経路では元のビットレートのままです。
- FCPXML / EDL: 接続クリップを持つ親クリップの時刻範囲が不正 (duration が 0、または offset / start の計算が不正) な場合、その親は「lane N の時刻範囲が不正なクリップを読み飛ばしました: <名前> / <ref>」で、その接続クリップは「親クリップが不正なため接続クリップを読み飛ばしました: <名前> / <ref>」で、警告付きで読み飛ばされます (従来は取り込まれることがありました)。子を持たない spine の gap は警告を出さなくなりました。J カットが 0 秒より前に一部だけ出る分は切り詰めて警告「接続クリップをタイムライン 0 で切り詰めました: <名前> / <ref>」を出し、全体が 0 秒より前に出るクリップは取り込まれず「クリップの値が不正です (接続位置): <名前> / <ref>」で読み飛ばされます。EDL の dissolve は、長さが正のものなら素材の有無に関係なく、少なくともディゾルブ長 × 速度ぶんのハンドルが確保されて trail が常に正になるため (0 フレームのディゾルブはハンドルが 0 になり得て、trail は正になりません)、取り込み直後のトランジション区間の描画が変わります (送り側クリップは、そのハンドル分だけは常に右端を伸ばせます。ハンドルを超えて素材長まで伸びるのは、素材が見つかり probe が正の値でハンドル込みの長さより長いときだけです)。EDL はソース開始タイムコードを差し引きません (既存の制限)。
- FCPXML の `<asset>` の `start` が 0 でない素材でも、`<asset>` に `duration` があれば、右端を伸ばせる範囲は素材末尾までです (Wave 9 の「`start` が 0 の場合だけ」という記載は誤りでした)。取り込み時の combine が `asset.start` を引いたうえでファイル内の時刻で比較するためです (`FcpxmlImport.cpp` の取り込み処理)。

---

## License

MIT
