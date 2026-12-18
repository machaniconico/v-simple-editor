## graphify

This project has a graphify knowledge graph at graphify-out/.

Rules:
- Before answering architecture or codebase questions, read graphify-out/GRAPH_REPORT.md for god nodes and community structure
- If graphify-out/wiki/index.md exists, navigate it instead of reading raw files
- For cross-module "how does X relate to Y" questions, prefer `graphify query "<question>"`, `graphify path "<A>" "<B>"`, or `graphify explain "<concept>"` over grep — these traverse the graph's EXTRACTED + INFERRED edges instead of scanning files
- After modifying code files in this session, run `graphify update .` to keep the graph current (AST-only, no API cost)

## ビルド(必読・2026-11-23)

- **WSL から `cmd.exe` / `cmake.exe` / `msbuild.exe` を直接起動しない**。/mnt/d の 9p が詰まり、WSL ごと(他プロジェクトの Claude Code も)固まる(2026-11-22 に 2 回発生)。
- ビルドは `winbuild` 経由(Windows 側 runner が実行し、ログと終了コードを返す。ジョブは自動で直列化されるので `flock` 不要):
  `winbuild -C /mnt/d/workspace/v-simple-editor -- cmake --build build --config Release -- /m:16 /v:m`
- 使い方は `winbuild -h`。runner の状態は `C:\Users\macha\winbuild\runner.log`。
