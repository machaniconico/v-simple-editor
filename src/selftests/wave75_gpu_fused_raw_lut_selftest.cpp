#include "../LutImporter.h"
#include "../Timeline.h"
#include "../TimelineFrameRenderer.h"
#include "../color/CameraRawDevelop.h"
#include "../gpu/GpuShaderPipeline.h"

#include <QDebug>
#include <QElapsedTimer>
#include <QFile>
#include <QImage>
#include <QTemporaryDir>

#include <algorithm>
#include <cmath>

namespace {

bool writeSwapCube(const QString &path)
{
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly))
        return false;
    const QByteArray cube(
        "TITLE \"Wave75Fused\"\n"
        "LUT_3D_SIZE 2\n"
        "0.0 0.0 0.0\n"
        "0.0 0.1 0.95\n"
        "0.05 0.9 0.0\n"
        "0.05 0.9 0.95\n"
        "0.95 0.0 0.05\n"
        "0.95 0.1 0.95\n"
        "0.95 0.9 0.05\n"
        "0.95 0.9 0.95\n");
    return f.write(cube) == cube.size();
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
            for (int c = 0; c < 3; ++c)
                worst = std::max(worst, std::abs(int(la[x * 4 + c]) - int(lb[x * 4 + c])));
        }
    }
    return worst;
}

} // namespace

int runWave75GpuFusedRawLutSelftest()
{
    qInfo() << "=== Wave 75 Single-Pass Fused GPU CameraRAW + 3D LUT Selftest ===";
    QTemporaryDir tmpDir;
    if (!tmpDir.isValid()) {
        qWarning() << "[wave75] Failed to create QTemporaryDir";
        return 1;
    }

    const QString cubePath = tmpDir.path() + QStringLiteral("/fused.cube");
    if (!writeSwapCube(cubePath)) {
        qWarning() << "[wave75] Failed to write fused.cube";
        return 1;
    }

    int passed = 0;

    // G1: Fused single-pass GPU CameraRAW + 3D LUT matches 2-pass CPU SSOT within <= 2 LSB
    {
        QImage src(64, 64, QImage::Format_RGBA8888);
        src.fill(QColor(150, 120, 90, 255));

        cameraraw::CameraRawParams raw;
        raw.enabled = true;
        raw.exposureEv = 0.6;
        raw.colorTempK = 6600.0;
        raw.saturation = 1.15;

        const QImage cpuStep1 = cameraraw::developFrame(src, raw);
        const LutData lut = LutImporter::loadCubeFile(cubePath);
        const QImage cpuStep2 = LutImporter::applyLutWithIntensity(cpuStep1, lut, 0.85);

        double gpuMs = 0.0;
        const QImage gpuFused = gpupipe::tryGpuDevelopAndLut3D(src, raw, cubePath, 0.85f, &gpuMs);
        const int diff = maxRgbDiff(cpuStep2, gpuFused);
        if (!gpuFused.isNull() && diff <= 2) {
            qInfo() << "[wave75] G1 PASS: fused GPU RAW+3DLUT matches 2-pass CPU SSOT (maxDiff=" << diff << ")";
            ++passed;
        } else {
            qWarning() << "[wave75] G1 fail: diff=" << diff << "gpuNull=" << gpuFused.isNull();
        }
    }

    // G2: Default no-op (both RAW default and LUT empty) returns input untouched
    {
        QImage src(16, 16, QImage::Format_RGBA8888);
        src.fill(QColor(77, 88, 99, 255));
        const QImage out = gpupipe::tryGpuDevelopAndLut3D(src, cameraraw::CameraRawParams{}, QString(), 0.0f);
        if (maxRgbDiff(src, out) == 0) {
            qInfo() << "[wave75] G2 PASS: fused default no-op exact";
            ++passed;
        } else {
            qWarning() << "[wave75] G2 fail";
        }
    }

    // G3: 16-bit RGBA64 cleanly returns null (preserves 16-bit CPU path)
    {
        QImage src16(16, 16, QImage::Format_RGBA64);
        src16.fill(QColor(128, 128, 128, 255));
        cameraraw::CameraRawParams raw;
        raw.enabled = true;
        raw.exposureEv = 0.5;
        if (gpupipe::tryGpuDevelopAndLut3D(src16, raw, cubePath, 1.0f).isNull()) {
            qInfo() << "[wave75] G3 PASS: RGBA64 safely falls back to 16-bit CPU path";
            ++passed;
        } else {
            qWarning() << "[wave75] G3 fail";
        }
    }

    // G4: Production TimelineFrameRenderer fused path parity (VEDITOR_GPU_SHADER_PIPE=1 vs 0)
    {
        Shape s;
        s.type = ShapeType::Rectangle;
        s.position = QPointF(32, 32);
        s.properties.size = QSizeF(64, 64);
        s.fill.enabled = true;
        s.fill.color = QColor(140, 110, 85, 255);
        s.stroke.enabled = false;

        Timeline tl;
        tl.setProjectOutputConfig(64, 64, true, 30.0);
        ClipInfo c;
        c.inPoint = 0.0; c.outPoint = 2.0; c.duration = 2.0; c.speed = 1.0;
        c.shapes.append(s);
        c.cameraRaw.enabled = true;
        c.cameraRaw.exposureEv = 0.5;
        c.cameraRaw.colorTempK = 6400.0;
        c.lutFilePath = cubePath;
        c.lutIntensity = 0.8;
        tl.videoTracks().first()->addClip(c);

        qputenv("VEDITOR_GPU_SHADER_PIPE", "0");
        const QImage cpuFrame = tlrender::renderFrameAt(&tl, 500000, QSize(64, 64));

        qputenv("VEDITOR_GPU_SHADER_PIPE", "1");
        const QImage gpuFrame = tlrender::renderFrameAt(&tl, 500000, QSize(64, 64));
        qunsetenv("VEDITOR_GPU_SHADER_PIPE");

        const int diff = maxRgbDiff(cpuFrame, gpuFrame);
        if (!cpuFrame.isNull() && !gpuFrame.isNull() && diff <= 2) {
            qInfo() << "[wave75] G4 PASS: TimelineFrameRenderer fused RAW+LUT parity (maxDiff=" << diff << ")";
            ++passed;
        } else {
            qWarning() << "[wave75] G4 fail: diff=" << diff;
        }
    }

    // G5: Alpha channel preserved bit-exact across fused RAW+LUT path
    {
        QImage src(32, 32, QImage::Format_RGBA8888);
        src.fill(QColor(120, 140, 160, 123));
        cameraraw::CameraRawParams raw;
        raw.enabled = true; raw.exposureEv = 0.5;
        const QImage out = gpupipe::tryGpuDevelopAndLut3D(src, raw, cubePath, 0.9f);
        if (!out.isNull() && qAlpha(out.pixel(16, 16)) == 123) {
            qInfo() << "[wave75] G5 PASS: alpha preserved bit-exact (a=123)";
            ++passed;
        } else {
            qWarning() << "[wave75] G5 fail: alpha=" << (out.isNull() ? -1 : qAlpha(out.pixel(16, 16)));
        }
    }

    // G6: Missing LUT file safely falls back (returns null)
    {
        QImage src(16, 16, QImage::Format_RGBA8888);
        src.fill(QColor(100, 100, 100, 255));
        cameraraw::CameraRawParams raw;
        raw.enabled = true; raw.exposureEv = 0.5;
        if (gpupipe::tryGpuDevelopAndLut3D(src, raw, tmpDir.path() + QStringLiteral("/nope.cube"), 1.0f).isNull()) {
            qInfo() << "[wave75] G6 PASS: missing LUT returns null for safe CPU fallback";
            ++passed;
        } else {
            qWarning() << "[wave75] G6 fail";
        }
    }

    // G7: 4K (3840x2160) 20-frame fused single-pass RAW+3DLUT throughput benchmark
    {
        QImage src4k(3840, 2160, QImage::Format_RGBA8888);
        src4k.fill(QColor(120, 110, 100, 255));
        cameraraw::CameraRawParams raw;
        raw.enabled = true; raw.exposureEv = 0.4; raw.colorTempK = 6200.0;

        // Warmup
        (void)gpupipe::tryGpuDevelopAndLut3D(src4k, raw, cubePath, 0.8f);

        QElapsedTimer timer;
        timer.start();
        bool allOk = true;
        constexpr int kFrames = 20;
        for (int i = 0; i < kFrames; ++i) {
            const QImage out = gpupipe::tryGpuDevelopAndLut3D(src4k, raw, cubePath, 0.8f);
            if (out.isNull() || out.width() != 3840) { allOk = false; break; }
        }
        const double avgMs = static_cast<double>(timer.elapsed()) / kFrames;
        if (allOk) {
            qInfo() << "[wave75] G7 PASS: 4K 20f fused single-pass RAW+3DLUT avg="
                    << QString::number(avgMs, 'f', 2) << "ms";
            ++passed;
        } else {
            qWarning() << "[wave75] G7 fail: 4K fused frame null";
        }
    }

    // G8: Clean LUT cache teardown
    {
        gpupipe::clearGpuLutCache();
        qunsetenv("VEDITOR_GPU_SHADER_PIPE");
        if (gpupipe::cachedGpuLutPath().isEmpty()) {
            qInfo() << "[wave75] G8 PASS: GPU LUT cache clean teardown";
            ++passed;
        }
    }

    qInfo() << "=== Wave 75 Summary:" << passed << "/ 8 gates PASS ===";
    return (passed == 8) ? 0 : 1;
}
