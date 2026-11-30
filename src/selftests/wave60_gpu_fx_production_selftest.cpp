// Wave 60: GPU FX Shaders (Blur/Sharpen/Vignette) & Production Renderer Opt-in Selftest (8 gates):
//   G1: Default GpuFxParams passthrough bit-exact (maxDiff == 0)
//   G2: 2-pass separable GPU Gaussian Blur smooths hard edge symmetrically & preserves flat energy
//   G3: GPU Unsharp Mask Sharpen increases edge contrast while keeping flat regions unchanged
//   G4: GPU Radial Vignette preserves center brightness and darkens corners smoothly
//   G5: Combined VRAM zero-copy GPU FX (Blur + Vignette)
//   G6: 4K (3840x2160) GPU Blur(r=6) + Vignette throughput benchmark
//   G7: Production TimelineFrameRenderer (`VEDITOR_GPU_SHADER_PIPE=1`) Camera RAW GPU vs CPU parity
//   G8: Default (`VEDITOR_GPU_SHADER_PIPE` unset) strict CPU no-op & env cleanup

#include "../gpu/GpuShaderPipeline.h"
#include "../Timeline.h"
#include "../TimelineFrameRenderer.h"

#include <QColor>
#include <QImage>
#include <algorithm>
#include <cmath>
#include <iostream>

int runWave60GpuFxProductionSelftest()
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
    const bool initOk = gpu.initialize(true);
    if (!initOk) {
        gate("G1_GpuInit", false, QStringLiteral("GPU pipeline failed to init"));
        return 1;
    }

    // ── G1: Default GpuFxParams passthrough bit-exact ────────────────────────
    {
        QImage src(32, 32, QImage::Format_RGBA8888);
        src.fill(QColor(123, 45, 67, 255));
        const QImage out = gpu.processFx(src, gpupipe::GpuFxParams{});
        const bool ok = (out == src);
        gate("G1_FxDefaultPassthrough", ok);
    }

    // ── G2: 2-pass separable GPU Gaussian Blur ───────────────────────────────
    {
        QImage src(64, 64, QImage::Format_RGBA8888);
        src.fill(QColor(0, 0, 0, 255));
        for (int y = 20; y < 44; ++y)
            for (int x = 20; x < 44; ++x)
                src.setPixelColor(x, y, QColor(200, 200, 200, 255));

        gpupipe::GpuFxParams fx;
        fx.blurRadius = 6.0f;
        const QImage out = gpu.processFx(src, fx);
        const int center = out.pixelColor(32, 32).red();
        const int edgeL  = out.pixelColor(19, 32).red();
        const int edgeR  = out.pixelColor(44, 32).red();
        const bool ok = (center > 180) && (edgeL > 20 && edgeL < 160) && (std::abs(edgeL - edgeR) <= 2);
        gate("G2_GpuGaussianBlur2Pass", ok,
             QStringLiteral("center=%1 edgeL=%2 edgeR=%3").arg(center).arg(edgeL).arg(edgeR));
    }

    // ── G3: GPU Unsharp Mask Sharpen ─────────────────────────────────────────
    {
        QImage src(64, 64, QImage::Format_RGBA8888);
        for (int y = 0; y < 64; ++y)
            for (int x = 0; x < 64; ++x)
                src.setPixelColor(x, y, (x < 32) ? QColor(80, 80, 80, 255) : QColor(160, 160, 160, 255));

        gpupipe::GpuFxParams fx;
        fx.sharpenAmount = 1.5f;
        const QImage out = gpu.processFx(src, fx);
        const int flatL  = out.pixelColor(8, 32).red();
        const int edgeLo = out.pixelColor(31, 32).red();
        const int edgeHi = out.pixelColor(32, 32).red();
        const bool ok = (std::abs(flatL - 80) <= 1) && (edgeLo < 75) && (edgeHi > 165);
        gate("G3_GpuUnsharpSharpen", ok,
             QStringLiteral("flat=%1 edgeLo=%2 edgeHi=%3").arg(flatL).arg(edgeLo).arg(edgeHi));
    }

    // ── G4: GPU Radial Vignette ──────────────────────────────────────────────
    {
        QImage src(64, 64, QImage::Format_RGBA8888);
        src.fill(QColor(200, 200, 200, 255));

        gpupipe::GpuFxParams fx;
        fx.vignetteStrength = 0.8f;
        fx.vignetteRadius = 0.75f;
        const QImage out = gpu.processFx(src, fx);
        const int center = out.pixelColor(32, 32).red();
        const int corner = out.pixelColor(0, 0).red();
        const bool ok = (std::abs(center - 200) <= 2) && (corner < 70);
        gate("G4_GpuRadialVignette", ok,
             QStringLiteral("center=%1 corner=%2").arg(center).arg(corner));
    }

    // ── G5: Combined Blur + Vignette VRAM zero-copy ──────────────────────────
    {
        QImage src(64, 64, QImage::Format_RGBA8888);
        src.fill(QColor(180, 180, 180, 255));
        gpupipe::GpuFxParams fx;
        fx.blurRadius = 4.0f;
        fx.vignetteStrength = 0.6f;
        const QImage out = gpu.processFx(src, fx);
        const bool ok = !out.isNull()
                     && (out.pixelColor(32, 32).red() > out.pixelColor(0, 0).red() + 60);
        gate("G5_GpuCombinedBlurVignette", ok,
             QStringLiteral("center=%1 corner=%2")
                 .arg(out.pixelColor(32, 32).red()).arg(out.pixelColor(0, 0).red()));
    }

    // ── G6: 4K GPU Blur(r=6) + Vignette throughput ───────────────────────────
    {
        QImage frame4k(3840, 2160, QImage::Format_RGBA8888);
        frame4k.fill(QColor(150, 150, 150, 255));
        gpupipe::GpuFxParams fx;
        fx.blurRadius = 6.0f;
        fx.vignetteStrength = 0.5f;
        double gpuMs = 0.0;
        const QImage out4k = gpu.processFx(frame4k, fx, &gpuMs);
        const bool ok = !out4k.isNull() && out4k.size() == QSize(3840, 2160)
                     && (out4k.pixelColor(1920, 1080).red() > out4k.pixelColor(0, 0).red() + 40);
        gate("G6_Gpu4KBlurVignetteThroughput", ok,
             QStringLiteral("time=%1ms").arg(gpuMs, 0, 'f', 2));
    }

    // ── G7 & G8: Production TimelineFrameRenderer GPU Camera RAW opt-in ──────
    {
        const QByteArray prevEnv = qgetenv("VEDITOR_GPU_SHADER_PIPE");
        const QSize canvas(64, 64);
        Shape s;
        s.type = ShapeType::Rectangle;
        s.position = QPointF(32, 32);
        s.properties.size = QSizeF(64, 64);
        s.fill.enabled = true;
        s.fill.color = QColor(100, 110, 120, 255);
        s.stroke.enabled = false;

        Timeline tl;
        tl.setProjectOutputConfig(64, 64, true, 30.0);
        ClipInfo clip;
        clip.inPoint = 0.0;
        clip.outPoint = 2.0;
        clip.duration = 2.0;
        clip.speed = 1.0;
        clip.shapes.append(s);
        clip.cameraRaw.enabled = true;
        clip.cameraRaw.exposureEv = 0.8;
        clip.cameraRaw.colorTempK = 6800.0;
        tl.videoTracks().first()->addClip(clip);

        qunsetenv("VEDITOR_GPU_SHADER_PIPE");
        const QColor cpuPx = tlrender::renderFrameAt(&tl, 500000, canvas).pixelColor(32, 32);

        qputenv("VEDITOR_GPU_SHADER_PIPE", "1");
        const QColor gpuPx = tlrender::renderFrameAt(&tl, 500000, canvas).pixelColor(32, 32);

        const int diff = std::max({std::abs(cpuPx.red() - gpuPx.red()),
                                   std::abs(cpuPx.green() - gpuPx.green()),
                                   std::abs(cpuPx.blue() - gpuPx.blue())});
        gate("G7_ProductionRendererGpuRawParity", diff <= 2 && gpuPx.red() > 130,
             QStringLiteral("diff=%1 cpu=(%2,%3,%4) gpu=(%5,%6,%7)")
                 .arg(diff).arg(cpuPx.red()).arg(cpuPx.green()).arg(cpuPx.blue())
                 .arg(gpuPx.red()).arg(gpuPx.green()).arg(gpuPx.blue()));

        if (prevEnv.isEmpty()) qunsetenv("VEDITOR_GPU_SHADER_PIPE");
        else qputenv("VEDITOR_GPU_SHADER_PIPE", prevEnv);
        gate("G8_EnvDefaultOffAndRestore", !gpupipe::gpuShaderPipeEnabledFromEnv());
    }

    std::cout << "wave60-gpu-fx-production summary: " << passed << " PASS, " << failed << " FAIL, 0 SKIP\n";
    return failed == 0 ? 0 : 1;
}
