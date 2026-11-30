#include "../LutImporter.h"
#include "../Timeline.h"
#include "../TimelineFrameRenderer.h"
#include "../gpu/GpuShaderPipeline.h"

#include <QDebug>
#include <QFile>
#include <QImage>
#include <QTemporaryDir>

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace {

bool writeCubeFile(const QString &path, const QByteArray &content)
{
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly))
        return false;
    return f.write(content) == content.size();
}

// 2x2x2 3D LUT that swaps R and B channels and slightly boosts G.
QByteArray makeSwapRbCube()
{
    return QByteArray(
        "TITLE \"SwapRB\"\n"
        "LUT_3D_SIZE 2\n"
        "0.0 0.0 0.0\n"
        "0.0 0.0 1.0\n"
        "0.0 0.9 0.0\n"
        "0.0 0.9 1.0\n"
        "1.0 0.0 0.0\n"
        "1.0 0.0 1.0\n"
        "1.0 0.9 0.0\n"
        "1.0 0.9 1.0\n");
}

// 2x2x2 3D LUT that outputs a warm tint (high R, low B).
QByteArray makeWarmCube()
{
    return QByteArray(
        "TITLE \"WarmTint\"\n"
        "LUT_3D_SIZE 2\n"
        "0.1 0.05 0.0\n"
        "1.0 0.05 0.0\n"
        "0.1 0.85 0.0\n"
        "1.0 0.85 0.0\n"
        "0.1 0.05 0.6\n"
        "1.0 0.05 0.6\n"
        "0.1 0.85 0.6\n"
        "1.0 0.85 0.6\n");
}

int maxRgbDiff(const QImage &a, const QImage &b)
{
    if (a.isNull() || b.isNull() || a.size() != b.size())
        return 999;
    const QImage ia = a.convertToFormat(QImage::Format_RGBA8888);
    const QImage ib = b.convertToFormat(QImage::Format_RGBA8888);
    int worst = 0;
    for (int y = 0; y < ia.height(); ++y) {
        const uchar *la = ia.constScanLine(y);
        const uchar *lb = ib.constScanLine(y);
        for (int x = 0; x < ia.width(); ++x) {
            for (int c = 0; c < 3; ++c) {
                worst = std::max(worst, std::abs(int(la[x * 4 + c]) - int(lb[x * 4 + c])));
            }
        }
    }
    return worst;
}

bool gate1FullIntensityParity(const QString &cubePath)
{
    QImage src(32, 32, QImage::Format_RGBA8888);
    src.fill(QColor(200, 120, 60, 255));

    const LutData lut = LutImporter::loadCubeFile(cubePath);
    const QImage cpu = LutImporter::applyLutWithIntensity(src, lut, 1.0);
    const QImage gpu = gpupipe::tryGpuApplyLut3D(src, cubePath, 1.0f);
    const int diff = maxRgbDiff(cpu, gpu);
    if (gpu.isNull() || diff > 1) {
        qWarning() << "[wave66] G1 fail: diff=" << diff << "gpuNull=" << gpu.isNull();
        return false;
    }
    qInfo() << "[wave66] G1 PASS: GPU/CPU 3D LUT parity at intensity=1.0 (maxDiff=" << diff << ")";
    return true;
}

bool gate2PartialIntensityParity(const QString &cubePath)
{
    QImage src(32, 32, QImage::Format_RGBA8888);
    src.fill(QColor(200, 120, 60, 255));

    const LutData lut = LutImporter::loadCubeFile(cubePath);
    const QImage cpu = LutImporter::applyLutWithIntensity(src, lut, 0.5);
    const QImage gpu = gpupipe::tryGpuApplyLut3D(src, cubePath, 0.5f);
    const int diff = maxRgbDiff(cpu, gpu);
    if (gpu.isNull() || diff > 1) {
        qWarning() << "[wave66] G2 fail: diff=" << diff;
        return false;
    }
    qInfo() << "[wave66] G2 PASS: GPU/CPU 3D LUT parity at intensity=0.5 (maxDiff=" << diff << ")";
    return true;
}

bool gate3CacheHitAndInvalidation(const QString &tmpDir)
{
    const QString dynPath = tmpDir + QStringLiteral("/dyn.cube");
    if (!writeCubeFile(dynPath, makeSwapRbCube()))
        return false;

    QImage src(16, 16, QImage::Format_RGBA8888);
    src.fill(QColor(210, 100, 40, 255));

    const QImage out1 = gpupipe::tryGpuApplyLut3D(src, dynPath, 1.0f);
    if (out1.isNull() || gpupipe::cachedGpuLutPath() != dynPath) {
        qWarning() << "[wave66] G3 fail: initial cache populate failed";
        return false;
    }
    const int r1 = qRed(out1.pixel(8, 8));

    // Overwrite file with different size/content (WarmTint) -> must invalidate cache
    if (!writeCubeFile(dynPath, makeWarmCube() + "\n# updated\n"))
        return false;

    const QImage out2 = gpupipe::tryGpuApplyLut3D(src, dynPath, 1.0f);
    if (out2.isNull()) {
        qWarning() << "[wave66] G3 fail: post-update apply null";
        return false;
    }
    const int r2 = qRed(out2.pixel(8, 8));
    if (std::abs(r2 - r1) < 80) {
        qWarning() << "[wave66] G3 fail: cache not invalidated r1=" << r1 << "r2=" << r2;
        return false;
    }

    qInfo() << "[wave66] G3 PASS: GPU 3D LUT VRAM cache hit & file-update invalidation (r:" << r1 << "->" << r2 << ")";
    return true;
}

bool gate4FallbackGuards(const QString &tmpDir, const QString &cube3dPath)
{
    // 1. 1D LUT must return null (falls back to CPU)
    const QString cube1d = tmpDir + QStringLiteral("/lut1d.cube");
    if (!writeCubeFile(cube1d, "LUT_1D_SIZE 2\n0 0 0\n1 1 1\n"))
        return false;
    QImage src(16, 16, QImage::Format_RGBA8888);
    src.fill(QColor(128, 128, 128, 255));
    if (!gpupipe::tryGpuApplyLut3D(src, cube1d, 1.0f).isNull()) {
        qWarning() << "[wave66] G4 fail: 1D LUT should fall back to CPU";
        return false;
    }

    // 2. Non-standard DOMAIN_MIN/MAX must return null (falls back to CPU)
    const QString customDom = tmpDir + QStringLiteral("/customdom.cube");
    if (!writeCubeFile(customDom,
                       "LUT_3D_SIZE 2\nDOMAIN_MIN 0.1 0.1 0.1\nDOMAIN_MAX 0.9 0.9 0.9\n"
                       "0 0 0\n1 0 0\n0 1 0\n1 1 0\n0 0 1\n1 0 1\n0 1 1\n1 1 1\n")) {
        return false;
    }
    if (!gpupipe::tryGpuApplyLut3D(src, customDom, 1.0f).isNull()) {
        qWarning() << "[wave66] G4 fail: custom domain LUT should fall back to CPU";
        return false;
    }

    // 3. 16-bit RGBA64 must return null (preserve 16-bit on CPU)
    QImage src16(16, 16, QImage::Format_RGBA64);
    src16.fill(QColor(128, 128, 128, 255));
    if (!gpupipe::tryGpuApplyLut3D(src16, cube3dPath, 1.0f).isNull()) {
        qWarning() << "[wave66] G4 fail: RGBA64 should fall back to CPU";
        return false;
    }

    qInfo() << "[wave66] G4 PASS: 1D LUT, custom domain & 16-bit RGBA64 CPU fallback guards";
    return true;
}

bool gate5ProductionRendererLutParity(const QString &cubePath)
{
    Shape s;
    s.type = ShapeType::Rectangle;
    s.position = QPointF(32, 32);
    s.properties.size = QSizeF(64, 64);
    s.fill.enabled = true;
    s.fill.color = QColor(190, 110, 50, 255);
    s.stroke.enabled = false;

    Timeline tl;
    tl.setProjectOutputConfig(64, 64, true, 30.0);
    ClipInfo c;
    c.inPoint = 0.0;
    c.outPoint = 2.0;
    c.duration = 2.0;
    c.speed = 1.0;
    c.shapes.append(s);
    c.lutFilePath = cubePath;
    c.lutIntensity = 0.8;
    tl.videoTracks().first()->addClip(c);

    qputenv("VEDITOR_GPU_SHADER_PIPE", "0");
    const QImage cpuFrame = tlrender::renderFrameAt(&tl, 500000, QSize(64, 64));

    qputenv("VEDITOR_GPU_SHADER_PIPE", "1");
    const QImage gpuFrame = tlrender::renderFrameAt(&tl, 500000, QSize(64, 64));
    qunsetenv("VEDITOR_GPU_SHADER_PIPE");

    const int diff = maxRgbDiff(cpuFrame, gpuFrame);
    if (cpuFrame.isNull() || gpuFrame.isNull() || diff > 1) {
        qWarning() << "[wave66] G5 fail: renderFrameAt LUT parity diff=" << diff;
        return false;
    }

    qInfo() << "[wave66] G5 PASS: TimelineFrameRenderer 3D LUT GPU/CPU parity (maxDiff=" << diff << ")";
    return true;
}

bool gate6ProductionRendererRawPlusLutParity(const QString &cubePath)
{
    Shape s;
    s.type = ShapeType::Rectangle;
    s.position = QPointF(32, 32);
    s.properties.size = QSizeF(64, 64);
    s.fill.enabled = true;
    s.fill.color = QColor(140, 120, 100, 255);
    s.stroke.enabled = false;

    Timeline tl;
    tl.setProjectOutputConfig(64, 64, true, 30.0);
    ClipInfo c;
    c.inPoint = 0.0;
    c.outPoint = 2.0;
    c.duration = 2.0;
    c.speed = 1.0;
    c.shapes.append(s);
    c.cameraRaw.enabled = true;
    c.cameraRaw.exposureEv = 0.5;
    c.cameraRaw.colorTempK = 6200.0;
    c.lutFilePath = cubePath;
    c.lutIntensity = 0.75;
    tl.videoTracks().first()->addClip(c);

    qputenv("VEDITOR_GPU_SHADER_PIPE", "0");
    const QImage cpuFrame = tlrender::renderFrameAt(&tl, 500000, QSize(64, 64));

    qputenv("VEDITOR_GPU_SHADER_PIPE", "1");
    const QImage gpuFrame = tlrender::renderFrameAt(&tl, 500000, QSize(64, 64));
    qunsetenv("VEDITOR_GPU_SHADER_PIPE");

    const int diff = maxRgbDiff(cpuFrame, gpuFrame);
    if (cpuFrame.isNull() || gpuFrame.isNull() || diff > 2) {
        qWarning() << "[wave66] G6 fail: renderFrameAt RAW+LUT parity diff=" << diff;
        return false;
    }

    qInfo() << "[wave66] G6 PASS: TimelineFrameRenderer CameraRAW + 3D LUT GPU/CPU parity (maxDiff=" << diff << ")";
    return true;
}

bool gate7SharedGpuFxHelper()
{
    QImage src(64, 64, QImage::Format_RGBA8888);
    src.fill(QColor(180, 180, 180, 255));

    gpupipe::GpuFxParams defFx;
    const QImage passThrough = gpupipe::tryGpuApplyFx(src, defFx);
    if (passThrough.isNull() || maxRgbDiff(src, passThrough) != 0) {
        qWarning() << "[wave66] G7 fail: default FX passthrough mismatch";
        return false;
    }

    gpupipe::GpuFxParams vigFx;
    vigFx.blurRadius = 2.0f;
    vigFx.vignetteStrength = 0.7f;
    const QImage out = gpupipe::tryGpuApplyFx(src, vigFx);
    if (out.isNull() || qRed(out.pixel(2, 2)) >= qRed(out.pixel(32, 32))) {
        qWarning() << "[wave66] G7 fail: shared tryGpuApplyFx vignette not applied";
        return false;
    }

    qInfo() << "[wave66] G7 PASS: shared tryGpuApplyFx production helper";
    return true;
}

bool gate8CleanCacheTeardown()
{
    gpupipe::clearGpuLutCache();
    qunsetenv("VEDITOR_GPU_SHADER_PIPE");
    if (!gpupipe::cachedGpuLutPath().isEmpty() || gpupipe::gpuShaderPipeEnabledFromEnv()) {
        qWarning() << "[wave66] G8 fail: cache/env not cleared";
        return false;
    }
    qInfo() << "[wave66] G8 PASS: GPU LUT cache & env clean teardown";
    return true;
}

} // namespace

int runWave66GpuLutProductionSelftest()
{
    qInfo() << "=== Wave 66 GPU 3D LUT & FX Production Integration Selftest ===";
    QTemporaryDir tmpDir;
    if (!tmpDir.isValid()) {
        qWarning() << "[wave66] Failed to create QTemporaryDir";
        return 1;
    }

    const QString swapCube = tmpDir.path() + QStringLiteral("/swap_rb.cube");
    if (!writeCubeFile(swapCube, makeSwapRbCube())) {
        qWarning() << "[wave66] Failed to write swap_rb.cube";
        return 1;
    }

    const bool g1 = gate1FullIntensityParity(swapCube);
    const bool g2 = gate2PartialIntensityParity(swapCube);
    const bool g3 = gate3CacheHitAndInvalidation(tmpDir.path());
    const bool g4 = gate4FallbackGuards(tmpDir.path(), swapCube);
    const bool g5 = gate5ProductionRendererLutParity(swapCube);
    const bool g6 = gate6ProductionRendererRawPlusLutParity(swapCube);
    const bool g7 = gate7SharedGpuFxHelper();
    const bool g8 = gate8CleanCacheTeardown();

    const int passed = (g1 ? 1 : 0) + (g2 ? 1 : 0) + (g3 ? 1 : 0) + (g4 ? 1 : 0)
                     + (g5 ? 1 : 0) + (g6 ? 1 : 0) + (g7 ? 1 : 0) + (g8 ? 1 : 0);
    qInfo() << "=== Wave 66 Summary:" << passed << "/ 8 gates PASS ===";
    return (passed == 8) ? 0 : 1;
}
