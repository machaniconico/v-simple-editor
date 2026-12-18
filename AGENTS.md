# AGENTS.md

## ビルド(必読・2026-11-23)

- **WSL から `cmd.exe` / `cmake.exe` / `msbuild.exe` を直接起動しない**。/mnt/d の 9p が詰まり、WSL ごと(他の Claude Code / Codex セッションも)固まる(2026-11-22 に 2 回発生)。
- ビルドは `winbuild` 経由(Windows 側 runner が実行し、ログと終了コードを返す。ジョブは自動で直列化されるので `flock` 不要):
  `winbuild -C /mnt/d/workspace/v-simple-editor -- cmake --build build --config Release -- /m:16 /v:m`
- configure の .bat も同様: `winbuild -C <repo> -- call "d:\path\to\configure.bat"`
- 使い方は `winbuild -h`。runner の状態は `C:\Users\macha\winbuild\runner.log`。
