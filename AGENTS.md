# AGENTS.md

## ビルド(必読・2026-11-23)

- **WSL から `cmd.exe` / `cmake.exe` / `msbuild.exe` を直接起動しない**。/mnt/d の 9p が詰まり、WSL ごと(他の Claude Code / Codex セッションも)固まる(2026-11-22 に 2 回発生)。
- ビルドは `winbuild` 経由(Windows 側 runner が実行し、ログと終了コードを返す。ジョブは自動で直列化されるので `flock` 不要):
  `winbuild -C /mnt/d/workspace/v-simple-editor -- cmake --build build --config Release -- /m:16 /v:m`
- configure の .bat も同様: `winbuild -C <repo> -- call "d:\path\to\configure.bat"`
- 使い方は `winbuild -h`。runner の状態は `C:\Users\macha\winbuild\runner.log`。

## Release ビルドとデスクトップへの配置

- `./scripts/win-deploy.sh` でソースを `/mnt/d/workspace/v-simple-editor-opt` に同期し、`winbuild` で Release をビルドして `D:\apps\v-simple-editor` に配置する。
- `./scripts/win-deploy.sh --skip-sync` は同期を省略し、ビルドから実行する。
- `./scripts/win-deploy.sh --deploy-only` は同期とビルドを省略し、既存の `build\Release` を配置する。
- いずれも配置成功後に Windows デスクトップの `V Simple Editor.lnk` のリンク先を `D:\apps\v-simple-editor\v-simple-editor.exe` に設定する。
