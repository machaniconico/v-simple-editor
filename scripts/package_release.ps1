param(
    [string]$BuildDir = "build\Release",
    [string]$DistDir = "dist",
    [string]$PackageName = "v-simple-editor-win64-release",
    [switch]$SkipSmokeTest
)

$ErrorActionPreference = "Stop"

$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
$buildPath = if ([System.IO.Path]::IsPathRooted($BuildDir)) { $BuildDir } else { Join-Path $repoRoot $BuildDir }
$distPath  = if ([System.IO.Path]::IsPathRooted($DistDir))  { $DistDir }  else { Join-Path $repoRoot $DistDir }
$exeSrc    = Join-Path $buildPath "v-simple-editor.exe"

if (-not (Test-Path $exeSrc)) {
    throw "Release executable not found: $exeSrc. Build Release first."
}

$stageDir = Join-Path $distPath $PackageName
$zipPath  = Join-Path $distPath "$PackageName.zip"
$shaPath  = Join-Path $distPath "SHA256SUMS.txt"

Write-Host "=== Wave 83 Windows Release Packaging ==="
Write-Host "Source : $buildPath"
Write-Host "Stage  : $stageDir"

if (Test-Path $stageDir) { Remove-Item -Recurse -Force $stageDir }
if (Test-Path $zipPath)  { Remove-Item -Force $zipPath }
New-Item -ItemType Directory -Force -Path $stageDir | Out-Null

# 1. Copy executable and all build-local DLLs (FFmpeg, Qt, vcpkg transitive deps)
Copy-Item -Force $exeSrc $stageDir
Get-ChildItem -Path $buildPath -Filter "*.dll" -File | ForEach-Object {
    Copy-Item -Force $_.FullName $stageDir
}

# Copy any Qt plugin subdirectories already deployed alongside Release exe
$qtPluginDirs = @("platforms", "styles", "imageformats", "multimedia", "tls", "iconengines", "networkinformation", "generic")
foreach ($sub in $qtPluginDirs) {
    $subSrc = Join-Path $buildPath $sub
    if (Test-Path $subSrc) {
        Copy-Item -Recurse -Force $subSrc (Join-Path $stageDir $sub)
    }
}

# 2. Run windeployqt if available to guarantee complete Qt6 plugin deployment
$stageExe = Join-Path $stageDir "v-simple-editor.exe"
$windeployCandidates = @(
    "C:\vcpkg\installed\x64-windows\tools\Qt6\bin\windeployqt.exe",
    "C:\vcpkg\installed\x64-windows\tools\Qt6\bin\windeployqt6.exe"
)
$windeploy = $windeployCandidates | Where-Object { Test-Path $_ } | Select-Object -First 1
if (-not $windeploy) {
    $cmd = Get-Command windeployqt6.exe, windeployqt.exe -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($cmd) { $windeploy = $cmd.Source }
}

if ($windeploy) {
    Write-Host "Running windeployqt: $windeploy"
    & $windeploy --release --no-translations --no-compiler-runtime --no-opengl-sw $stageExe
    if ($LASTEXITCODE -ne 0) {
        Write-Warning "windeployqt exited with $LASTEXITCODE (continuing with vcpkg-deployed DLLs)"
    }
} else {
    Write-Host "windeployqt not found; verifying vcpkg-bundled plugins..."
    $vcpkgQtPlugins = "C:\vcpkg\installed\x64-windows\Qt6\plugins"
    if (Test-Path $vcpkgQtPlugins) {
        foreach ($sub in $qtPluginDirs) {
            $srcP = Join-Path $vcpkgQtPlugins $sub
            $dstP = Join-Path $stageDir $sub
            if ((Test-Path $srcP) -and -not (Test-Path $dstP)) {
                Copy-Item -Recurse -Force $srcP $dstP
            }
        }
    }
}

# Ensure qwindows.dll is present for standalone launch
$qwindowsPath = Join-Path $stageDir "platforms\qwindows.dll"
if (-not (Test-Path $qwindowsPath)) {
    $fallbackQwin = "C:\vcpkg\installed\x64-windows\Qt6\plugins\platforms\qwindows.dll"
    if (Test-Path $fallbackQwin) {
        New-Item -ItemType Directory -Force -Path (Join-Path $stageDir "platforms") | Out-Null
        Copy-Item -Force $fallbackQwin $qwindowsPath
    }
}

# 3. Copy documentation
foreach ($doc in @("README.md", "LICENSE", "LICENSE.txt")) {
    $docSrc = Join-Path $repoRoot $doc
    if (Test-Path $docSrc) {
        Copy-Item -Force $docSrc $stageDir
    }
}

# 4. Standalone clean-PATH smoke test (strips vcpkg/Qt/FFmpeg from PATH)
if (-not $SkipSmokeTest) {
    Write-Host "Running standalone clean-PATH smoke tests..."
    $savedPath = $env:PATH
    $savedQtPlugin = $env:QT_PLUGIN_PATH
    try {
        $env:PATH = "C:\Windows\System32;C:\Windows"
        Remove-Item Env:QT_PLUGIN_PATH -ErrorAction SilentlyContinue

        foreach ($suite in @("list", "wave80-real-hw-probe", "wave82-surround-lufs-ui")) {
            Write-Host "  [standalone] --selftest=$suite"
            & $stageExe "--selftest=$suite" | Out-Host
            if ($LASTEXITCODE -ne 0) {
                throw "Standalone clean-PATH selftest '$suite' failed with exit code $LASTEXITCODE"
            }
        }
    } finally {
        $env:PATH = $savedPath
        if ($null -ne $savedQtPlugin) { $env:QT_PLUGIN_PATH = $savedQtPlugin }
    }
    Write-Host "Standalone clean-PATH smoke tests PASSED!"
}

# 5. Create distributable ZIP & SHA256SUMS.txt
Write-Host "Creating ZIP archive: $zipPath"
Compress-Archive -Path $stageDir -DestinationPath $zipPath -Force

$hash = (Get-FileHash -Path $zipPath -Algorithm SHA256).Hash.ToLowerInvariant()
"$hash  $PackageName.zip" | Set-Content -Path $shaPath -Encoding Ascii

$zipInfo = Get-Item $zipPath
$sizeMb = [Math]::Round($zipInfo.Length / 1MB, 2)
$fileCount = (Get-ChildItem -Path $stageDir -Recurse -File).Count

Write-Host "=== Release Package Ready ==="
Write-Host "ZIP    : $zipPath ($sizeMb MB, $fileCount files)"
Write-Host "SHA256 : $hash"
