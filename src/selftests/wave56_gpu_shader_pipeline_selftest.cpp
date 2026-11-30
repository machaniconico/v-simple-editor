// Wave 56: Direct3D 11 HLSL GPU Shader Pipeline Selftest (8 gates):
//   G1: Real D3D11 device creation & HLSL cs_5_0 shader compilation (Grade+RAW+LUT & Blend)
//   G2: Default passthrough bit-exact parity (maxChannelDiff == 0)
//   G3: Camera RAW GPU shader vs CPU cameraraw::developFrame parity (maxDiff <= 2)
//   G4: Lift / Gamma / Gain GPU grading monotonicity & accuracy
//   G5: 3D LUT (17x17x17) hardware Texture3D trilinear interpolation
//   G6: Multi-layer GPU blend modes (Normal / Multiply / Screen / Add)
//   G7: Zero-copy VRAM chain (Grade -> Blend with single readback)
//   G8: 4K (3840x2160) GPU throughput benchmark & integrity

#include "../gpu/GpuShaderPipeline.h"
#include "../color/CameraRawDevelop.h"

#include <QColor>
#include <QImage>
#include <algorithm>
#include <cmath>
#include <iostream>
#include <vector>

namespace {
int maxRgbDiff(const QImage &a, const QImage &b)
{
    if (a.size() != b.size() || a.isNull() || b.isNull())
        return 999;
    int worst = 0;
    for (int y = 0; y < a.height(); ++y) {
        for (int x = 0; x < a.width(); ++x) {
            const QColor ca = a.pixelColor(x, y);
            const QColor cb = b.pixelColor(x, y);
            worst = std::max(worst, std::abs(ca.red() - cb.red()));
            worst = std::max(worst, std::abs(ca.green() - cb.green()));
            worst = std::max(worst, std::abs(ca.blue() - cb.blue()));
        }
    }
    return worst;
}
} // namespace

int runWave56GpuShaderPipelineSelftest()
{
    int passed = 0;
    int failed = 0;
    auto gate = [&](const char *id, bool ok, const QString &detail = {}) {
        if (ok) {
            ++passed;
            std::cout << "[PASS] " << id;
        } else {
            ++failed;
            std::cout << "[FAIL] " << id;
        }
        if (!detail.isEmpty())
            std::cout << " : " << detail.toStdString();
        std::cout << "\n";
    };

    gpupipe::GpuShaderPipeline gpu;
    QString initErr;
    const bool initOk = gpu.initialize(true, &initErr);
    gate("G1_D3D11DeviceAndHlslCompile", initOk,
         QStringLiteral("adapter=%1 warp=%2 err=%3").arg(gpu.adapterName()).arg(gpu.isWarp()).arg(initErr));
    if (!initOk) {
        std::cout << "wave56-gpu-shader-pipeline summary: " << passed << " PASS, " << failed << " FAIL, 0 SKIP\n";
        return 1;
    }

    // ── G2: Default passthrough bit-exact ────────────────────────────────────
    {
        QImage src(64, 64, QImage::Format_RGBA8888);
        for (int y = 0; y < 64; ++y)
            for (int x = 0; x < 64; ++x)
                src.setPixelColor(x, y, QColor(x * 4, y * 4, (x + y) * 2, 255));

        gpupipe::GpuGradeParams def;
        const QImage out = gpu.processGrade(src, def);
        const int diff = maxRgbDiff(src, out);
        gate("G2_GpuPassthroughExact", diff == 0, QStringLiteral("maxDiff=%1").arg(diff));
    }

    // ── G3: Camera RAW GPU vs CPU developFrame parity ────────────────────────
    {
        QImage src(32, 32, QImage::Format_RGBA8888);
        src.fill(QColor(100, 110, 120, 255));

        gpupipe::GpuGradeParams gp;
        gp.raw.enabled = true;
        gp.raw.exposureEv = 0.75;
        gp.raw.colorTempK = 7200.0;
        gp.raw.tint = 10.0;
        gp.raw.highlightRecovery = 0.4;
        gp.raw.shadowLift = 0.2;
        gp.raw.contrast = 0.15;
        gp.raw.saturation = 1.15;

        const QImage gpuOut = gpu.processGrade(src, gp);
        const QImage cpuOut = cameraraw::developFrame(src, gp.raw);
        const int diff = maxRgbDiff(gpuOut, cpuOut);
        const QColor gpx = gpuOut.pixelColor(16, 16);
        const QColor cpx = cpuOut.pixelColor(16, 16);
        gate("G3_CameraRawGpuCpuParity", diff <= 2 && gpx.red() > 130,
             QStringLiteral("maxDiff=%1 gpu=(%2,%3,%4) cpu=(%5,%6,%7)")
                 .arg(diff).arg(gpx.red()).arg(gpx.green()).arg(gpx.blue())
                 .arg(cpx.red()).arg(cpx.green()).arg(cpx.blue()));
    }

    // ── G4: Lift / Gamma / Gain GPU grading ──────────────────────────────────
    {
        QImage src(16, 16, QImage::Format_RGBA8888);
        src.fill(QColor(100, 100, 100, 255));

        gpupipe::GpuGradeParams gp;
        gp.gain  = {1.4f, 1.0f, 0.6f};
        gp.lift  = {0.05f, 0.0f, 0.0f};
        gp.gamma = {1.2f, 1.0f, 0.8f};
        const QImage out = gpu.processGrade(src, gp);
        const QColor px = out.pixelColor(8, 8);
        const bool ok = (px.red() > px.green()) && (px.green() > px.blue()) && (px.red() > 140);
        gate("G4_GpuLiftGammaGain", ok,
             QStringLiteral("rgb=(%1,%2,%3)").arg(px.red()).arg(px.green()).arg(px.blue()));
    }

    // ── G5: 3D LUT hardware Texture3D trilinear interpolation ────────────────
    {
        constexpr int N = 17;
        std::vector<float> lut(N * N * N * 3);
        // Channel swap LUT: R' = B, G' = R, B' = G
        for (int b = 0; b < N; ++b) {
            for (int g = 0; g < N; ++g) {
                for (int r = 0; r < N; ++r) {
                    const size_t idx = (static_cast<size_t>(b) * N * N + g * N + r) * 3;
                    lut[idx + 0] = static_cast<float>(b) / (N - 1);
                    lut[idx + 1] = static_cast<float>(r) / (N - 1);
                    lut[idx + 2] = static_cast<float>(g) / (N - 1);
                }
            }
        }
        const bool uploaded = gpu.uploadLut3D(N, lut);
        QImage src(16, 16, QImage::Format_RGBA8888);
        src.fill(QColor(40, 120, 220, 255));
        gpupipe::GpuGradeParams gp;
        gp.lutIntensity = 1.0f;
        const QImage out = gpu.processGrade(src, gp);
        const QColor px = out.pixelColor(8, 8);
        const bool ok = uploaded
                     && std::abs(px.red() - 220) <= 2
                     && std::abs(px.green() - 40) <= 2
                     && std::abs(px.blue() - 120) <= 2;
        gpu.clearLut3D();
        gate("G5_GpuLut3DTrilinear", ok,
             QStringLiteral("uploaded=%1 got=(%2,%3,%4) exp=(220,40,120)")
                 .arg(uploaded).arg(px.red()).arg(px.green()).arg(px.blue()));
    }

    // ── G6: Multi-layer GPU blend modes ──────────────────────────────────────
    {
        QImage base(16, 16, QImage::Format_RGBA8888);
        QImage top(16, 16, QImage::Format_RGBA8888);
        base.fill(QColor(200, 100, 50, 255));
        top.fill(QColor(128, 128, 128, 255));

        const QImage mul = gpu.compositeLayers(base, top, gpupipe::GpuBlendMode::Multiply, 1.0f);
        const QImage add = gpu.compositeLayers(base, top, gpupipe::GpuBlendMode::Add, 1.0f);
        const QColor pm = mul.pixelColor(8, 8);
        const QColor pa = add.pixelColor(8, 8);
        const bool ok = std::abs(pm.red() - 100) <= 2 && std::abs(pm.green() - 50) <= 2
                     && (pa.red() == 255) && std::abs(pa.green() - 228) <= 2;
        gate("G6_GpuBlendModes", ok,
             QStringLiteral("mul=(%1,%2,%3) add=(%4,%5,%6)")
                 .arg(pm.red()).arg(pm.green()).arg(pm.blue())
                 .arg(pa.red()).arg(pa.green()).arg(pa.blue()));
    }

    // ── G7: Zero-copy VRAM chain (Grade -> Blend -> single readback) ─────────
    {
        QImage base(32, 32, QImage::Format_RGBA8888);
        QImage top(32, 32, QImage::Format_RGBA8888);
        base.fill(QColor(80, 80, 80, 255));
        top.fill(QColor(40, 20, 10, 255));

        gpupipe::GpuGradeParams gp;
        gp.gain = {1.5f, 1.0f, 1.0f}; // base -> (120, 80, 80)
        // Add top -> (160, 100, 90)
        const QImage out = gpu.runZeroCopyChain(base, top, gp, gpupipe::GpuBlendMode::Add, 1.0f);
        const QColor px = out.pixelColor(16, 16);
        const bool ok = std::abs(px.red() - 160) <= 2
                     && std::abs(px.green() - 100) <= 2
                     && std::abs(px.blue() - 90) <= 2;
        gate("G7_GpuZeroCopyVramChain", ok,
             QStringLiteral("got=(%1,%2,%3) exp=(160,100,90)")
                 .arg(px.red()).arg(px.green()).arg(px.blue()));
    }

    // ── G8: 4K (3840x2160) GPU throughput benchmark ──────────────────────────
    {
        QImage frame4k(3840, 2160, QImage::Format_RGBA8888);
        frame4k.fill(QColor(90, 110, 130, 255));
        gpupipe::GpuGradeParams gp;
        gp.raw.enabled = true;
        gp.raw.exposureEv = 0.5;
        gp.raw.colorTempK = 6200.0;
        gp.gain = {1.1f, 1.0f, 0.95f};

        double gpuMs = 0.0;
        const QImage out4k = gpu.processGrade(frame4k, gp, &gpuMs);
        const bool ok = !out4k.isNull() && out4k.size() == QSize(3840, 2160)
                     && out4k.pixelColor(1920, 1080).red() > 110;
        gate("G8_Gpu4KThroughput", ok,
             QStringLiteral("size=%1x%2 time=%3ms")
                 .arg(out4k.width()).arg(out4k.height()).arg(gpuMs, 0, 'f', 2));
    }

    std::cout << "wave56-gpu-shader-pipeline summary: " << passed << " PASS, " << failed << " FAIL, 0 SKIP\n";
    return failed == 0 ? 0 : 1;
}
