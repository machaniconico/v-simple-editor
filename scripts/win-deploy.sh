#!/usr/bin/env bash
set -euo pipefail

usage() {
    cat <<'EOF'
Usage: scripts/win-deploy.sh [--deploy-only | --skip-sync]

Sync sources, build Release with winbuild, and deploy to D:\apps\v-simple-editor.
Update the Windows Desktop shortcut V Simple Editor.lnk after deployment.

  --deploy-only  Deploy an existing Release build.
  --skip-sync    Build and deploy using the existing Windows sources.
  -h, --help     Show this help.

Overrides: WIN_BUILD_DIR (WSL path), DEPLOY_DIR_WIN, SHORTCUT_NAME.
EOF
}

deploy_only=false
skip_sync=false
show_help=false
for arg in "$@"; do
    case "$arg" in
        --deploy-only) deploy_only=true ;;
        --skip-sync) skip_sync=true ;;
        -h|--help) show_help=true ;;
        *)
            printf 'Unknown option: %s\n' "$arg" >&2
            usage >&2
            exit 2
            ;;
    esac
done

if "$show_help"; then
    usage
    exit 0
fi

WIN_BUILD_DIR="${WIN_BUILD_DIR-/mnt/d/workspace/v-simple-editor-opt}"
DEPLOY_DIR_WIN="${DEPLOY_DIR_WIN-D:\\apps\\v-simple-editor}"
SHORTCUT_NAME="${SHORTCUT_NAME-V Simple Editor.lnk}"

repo_root="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd -P)"
if [[ -z "$WIN_BUILD_DIR" ]]; then
    printf 'WIN_BUILD_DIR must not be empty.\n' >&2
    exit 1
fi
WIN_BUILD_DIR="$(realpath -m -- "$WIN_BUILD_DIR")"
if [[ "$WIN_BUILD_DIR" == "$repo_root" ]]; then
    printf 'WIN_BUILD_DIR must not be the source repository: %s\n' "$WIN_BUILD_DIR" >&2
    exit 1
fi

# Embed overrides as JSON so PowerShell treats them as data.
encoded_command="$(python3 - "$WIN_BUILD_DIR" "$DEPLOY_DIR_WIN" "$SHORTCUT_NAME" <<'PY'
import base64
import json
import ntpath
import re
import sys

build_dir, deploy_dir, shortcut_name = sys.argv[1:]
match = re.fullmatch(r"/mnt/([a-zA-Z])/(.+)", build_dir)
if not match:
    sys.exit(f"WIN_BUILD_DIR must be a WSL path under /mnt/<drive>/: {build_dir}")

drive, path = match.groups()
source_release = drive.upper() + ":\\" + path.replace("/", "\\") + r"\build\Release"
deploy_dir = deploy_dir.replace("/", "\\").rstrip("\\")
if not re.match(r"^[a-zA-Z]:\\", deploy_dir) or re.search(r'[<>"|?*:\x00-\x1f]', deploy_dir[2:]):
    sys.exit(f"DEPLOY_DIR_WIN must be an absolute Windows drive path below the drive root: {deploy_dir!r}")

deploy_dir = ntpath.normpath(deploy_dir)
deploy_subpath = deploy_dir[3:]
if not deploy_subpath or any(part.endswith((".", " ")) for part in deploy_subpath.split("\\")):
    sys.exit(f"DEPLOY_DIR_WIN must be an absolute Windows drive path below the drive root: {deploy_dir!r}")

deploy_key = ntpath.normcase(deploy_dir)
source_key = ntpath.normcase(ntpath.normpath(source_release))
if source_key == deploy_key or source_key.startswith(deploy_key + "\\"):
    sys.exit(f"DEPLOY_DIR_WIN must not be the Release source directory or an ancestor: {deploy_dir!r}")

if (not shortcut_name.lower().endswith(".lnk") or ".." in shortcut_name
        or re.search(r'[/\\:<>"|?*\x00-\x1f]', shortcut_name)):
    sys.exit(f"SHORTCUT_NAME must be a plain .lnk filename: {shortcut_name!r}")

config = json.dumps({
    "SourceRelease": source_release,
    "DeployDir": deploy_dir,
    "ShortcutName": shortcut_name,
})

script = "$config = ConvertFrom-Json @'\n" + config + "\n'@\n" + r"""
$ErrorActionPreference = 'Stop'

try {
    $deployDir = $config.DeployDir
    [void][IO.Directory]::CreateDirectory($deployDir)
    & robocopy.exe $config.SourceRelease $deployDir /E /XF '*.pdb' /R:2 /W:1 /NFL /NDL /NJH /NJS /NP
    $copyExitCode = $LASTEXITCODE
    if ($copyExitCode -ge 8) {
        [Console]::Error.WriteLine("robocopy failed (exit $copyExitCode). Close v-simple-editor.exe if it is still running or locked, then retry.")
        exit 1
    }

    $exePath = Join-Path $deployDir 'v-simple-editor.exe'
    $exe = Get-Item -LiteralPath $exePath
    $desktop = [Environment]::GetFolderPath('Desktop')
    $shortcutPath = Join-Path $desktop $config.ShortcutName
    $shell = New-Object -ComObject WScript.Shell
    $shortcut = $shell.CreateShortcut($shortcutPath)
    $shortcut.TargetPath = $exePath
    $shortcut.Arguments = ''
    $shortcut.WorkingDirectory = $deployDir
    $shortcut.IconLocation = "$exePath,0"
    $shortcut.Save()

    Write-Output ('Deployed {0} ({1:yyyy-MM-dd HH:mm:ss} UTC, {2} bytes)' -f $exe.FullName, $exe.LastWriteTimeUtc, $exe.Length)
    Write-Output ("Updated shortcut: $shortcutPath")
    exit 0
} catch {
    [Console]::Error.WriteLine("Deployment failed: $($_.Exception.Message)")
    exit 1
}
"""
print(base64.b64encode(script.encode("utf-16-le")).decode("ascii"))
PY
)"

if ! "$deploy_only" && ! "$skip_sync"; then
    if [[ -e "$WIN_BUILD_DIR" && ! -d "$WIN_BUILD_DIR" ]]; then
        printf 'WIN_BUILD_DIR is not a directory: %s\n' "$WIN_BUILD_DIR" >&2
        exit 1
    fi
    if [[ -d "$WIN_BUILD_DIR" && ! -f "$WIN_BUILD_DIR/.win-deploy-mirror" ]] &&
        [[ ! -f "$WIN_BUILD_DIR/CMakeLists.txt" || ! -f "$WIN_BUILD_DIR/src/AiChatDock.h" ]]; then
        first_entry="$(find "$WIN_BUILD_DIR" -mindepth 1 -maxdepth 1 -print -quit)"
        if [[ -n "$first_entry" ]]; then
            printf 'WIN_BUILD_DIR is non-empty and is not a v-simple-editor mirror: %s\n' "$WIN_BUILD_DIR" >&2
            exit 1
        fi
    fi

    if ! command -v rsync >/dev/null; then
        printf 'rsync is required to sync sources. Install it or use --skip-sync.\n' >&2
        exit 1
    fi
    rsync -a --delete \
        --exclude='/.git' \
        --exclude='/.win-deploy-mirror' \
        --exclude='/build/' \
        --exclude='/build_*/' \
        --exclude='/build-*/' \
        --exclude='/graphify-out/' \
        --exclude='/test_assets/' \
        --exclude='/_*/' \
        --exclude='/*.diff' \
        --exclude='/.omc/' \
        --exclude='/vcpkg_installed/' \
        -- "$repo_root/" "$WIN_BUILD_DIR/"
fi

if ! "$deploy_only"; then
    winbuild -C "$WIN_BUILD_DIR" -- cmake --build build --config Release -- /m:16 /v:m
fi

release_exe="$WIN_BUILD_DIR/build/Release/v-simple-editor.exe"
if [[ ! -f "$release_exe" ]]; then
    printf 'Release executable not found: %s\n' "$release_exe" >&2
    exit 1
fi

winbuild -C "$WIN_BUILD_DIR" -- powershell -NoProfile -EncodedCommand "$encoded_command"
