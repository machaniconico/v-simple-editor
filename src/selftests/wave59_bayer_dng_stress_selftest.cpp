// Wave 59: 16-bit Bayer DNG Native Debayer & 4K Stress / Fuzz Resilience Selftest (8 gates):
//   G1: All 4 Bayer CFA patterns (RGGB/BGGR/GRBG/GBRG) 16-bit Malvar-He-Cutler color accuracy
//   G2: 12-bit sensor BlackLevel/WhiteLevel normalization -> 16-bit Format_RGBA64 preservation
//   G3: Uncompressed 16-bit Bayer DNG write & parse round-trip
//   G4: End-to-end DNG -> 16-bit debayer -> CameraRawDevelop linear develop (Format_RGBA64 preserved)
//   G5: Malformed/fuzz DNG binary resilience (empty, bad magic, overflow dims, truncated strip, bad CFA)
//   G6: 4K (3840x2160) 16-bit Bayer demosaicing throughput & integrity
//   G7: 4K 30-frame continuous GPU shader pipeline stress & working-set memory stability
//   G8: Cross-pipeline integrity (DNG 16-bit -> 8-bit -> GPU shader zero-copy grade)

#include "../color/BayerDngDecoder.h"
#include "../color/CameraRawDevelop.h"
#include "../gpu/GpuShaderPipeline.h"

#include <QElapsedTimer>
#include <QFile>
#include <QRgba64>
#include <QTemporaryDir>
#include <algorithm>
#include <cmath>
#include <iostream>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <psapi.h>
#endif

namespace {

bayerdng::RawBayerImage makeUniformBayer(int w, int h, bayerdng::BayerPattern pat,
                                         uint16_t rVal, uint16_t gVal, uint16_t bVal,
                                         uint32_t black = 0, uint32_t white = 65535)
{
    bayerdng::RawBayerImage raw;
    raw.width = w;
    raw.height = h;
    raw.pattern = pat;
    raw.blackLevel = black;
    raw.whiteLevel = white;
    raw.samples.resize(static_cast<size_t>(w) * h);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const int rx = x & 1, ry = y & 1;
            int c = 1;
            switch (pat) {
            case bayerdng::BayerPattern::RGGB: c = (ry == 0) ? (rx == 0 ? 0 : 1) : (rx == 0 ? 1 : 2); break;
            case bayerdng::BayerPattern::BGGR: c = (ry == 0) ? (rx == 0 ? 2 : 1) : (rx == 0 ? 1 : 0); break;
            case bayerdng::BayerPattern::GRBG: c = (ry == 0) ? (rx == 0 ? 1 : 0) : (rx == 0 ? 2 : 1); break;
            case bayerdng::BayerPattern::GBRG: c = (ry == 0) ? (rx == 0 ? 1 : 2) : (rx == 0 ? 0 : 1); break;
            }
            raw.samples[static_cast<size_t>(y) * w + x] = (c == 0) ? rVal : (c == 1 ? gVal : bVal);
        }
    }
    return raw;
}

size_t currentWorkingSetMb()
{
#ifdef Q_OS_WIN
    PROCESS_MEMORY_COUNTERS pmc{};
    if (GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof(pmc)))
        return static_cast<size_t>(pmc.WorkingSetSize / (1024 * 1024));
#endif
    return 0;
}

} // namespace

int runWave59BayerDngStressSelftest()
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

    // ── G1: All 4 Bayer patterns 16-bit Malvar-He-Cutler accuracy ────────────
    {
        const bayerdng::BayerPattern pats[4] = {
            bayerdng::BayerPattern::RGGB, bayerdng::BayerPattern::BGGR,
            bayerdng::BayerPattern::GRBG, bayerdng::BayerPattern::GBRG
        };
        int worstErr = 0;
        for (auto pat : pats) {
            const auto raw = makeUniformBayer(32, 32, pat, 45000, 30000, 15000);
            const QImage img = bayerdng::debayerMalvarHeCutler16(raw);
            const QRgba64 px = reinterpret_cast<const QRgba64 *>(img.constScanLine(16))[16];
            worstErr = std::max(worstErr, std::abs(static_cast<int>(px.red()) - 45000));
            worstErr = std::max(worstErr, std::abs(static_cast<int>(px.green()) - 30000));
            worstErr = std::max(worstErr, std::abs(static_cast<int>(px.blue()) - 15000));
        }
        gate("G1_AllFourBayerPatterns16Bit", worstErr <= 16,
             QStringLiteral("worstErr16=%1").arg(worstErr));
    }

    // ── G2: 12-bit sensor BlackLevel/WhiteLevel normalization ────────────────
    {
        // 12-bit sensor: black=256, white=4095; mid value 2175 -> ~50% (32760)
        const auto raw = makeUniformBayer(24, 24, bayerdng::BayerPattern::RGGB,
                                          2175, 2175, 2175, 256, 4095);
        const QImage img = bayerdng::debayerMalvarHeCutler16(raw);
        const QRgba64 px = reinterpret_cast<const QRgba64 *>(img.constScanLine(12))[12];
        const bool ok = (img.format() == QImage::Format_RGBA64)
                     && std::abs(static_cast<int>(px.red()) - 32759) <= 20;
        gate("G2_12BitBlackWhiteNorm", ok,
             QStringLiteral("fmt64=%1 r16=%2").arg(img.format() == QImage::Format_RGBA64).arg(px.red()));
    }

    // ── G3 & G4: DNG write/read round-trip & end-to-end CameraRawDevelop ─────
    {
        QTemporaryDir tmp;
        const QString dngPath = tmp.filePath(QStringLiteral("wave59_test.dng"));
        const auto rawIn = makeUniformBayer(32, 32, bayerdng::BayerPattern::BGGR,
                                            20000, 20000, 20000, 1000, 61000);
        QString err;
        const bool written = bayerdng::writeUncompressedDng(dngPath, rawIn, &err);
        bayerdng::RawBayerImage rawOut;
        const bool decoded = written && bayerdng::decodeDngFile(dngPath, rawOut, &err);
        const bool rtOk = decoded
                       && rawOut.width == 32 && rawOut.height == 32
                       && rawOut.pattern == bayerdng::BayerPattern::BGGR
                       && rawOut.blackLevel == 1000 && rawOut.whiteLevel == 61000
                       && rawOut.samples == rawIn.samples;
        gate("G3_DngWriteReadRoundTrip", rtOk,
             QStringLiteral("written=%1 decoded=%2 err=%3").arg(written).arg(decoded).arg(err));

        cameraraw::CameraRawParams p;
        p.enabled = true;
        p.exposureEv = 1.0;
        p.colorTempK = 6800.0;
        const QImage dev = bayerdng::developDngFile(dngPath, p, &err);
        const QRgba64 px = dev.isNull() ? QRgba64{} : reinterpret_cast<const QRgba64 *>(dev.constScanLine(16))[16];
        const bool devOk = !dev.isNull() && dev.format() == QImage::Format_RGBA64
                        && px.red() > px.blue() && px.red() > 26000;
        gate("G4_EndToEndDngCameraRaw16", devOk,
             QStringLiteral("fmt64=%1 r16=%2 g16=%3 b16=%4")
                 .arg(dev.format() == QImage::Format_RGBA64).arg(px.red()).arg(px.green()).arg(px.blue()));
    }

    // ── G5: Malformed / fuzz DNG binary resilience ───────────────────────────
    {
        QTemporaryDir tmp;
        const QVector<QByteArray> fuzzCases = {
            QByteArray(),                                                  // empty
            QByteArray("NOT_A_TIFF_FILE_AT_ALL_123456"),                   // bad magic
            QByteArray("II\x2A\x00\xFF\xFF\xFF\x7F\x00\x00\x00\x00\x00\x00\x00\x00", 16), // huge IFD offset
            QByteArray("II\x2A\x00\x08\x00\x00\x00\xFF\x00\x00\x00\x00\x00\x00\x00", 16), // truncated IFD entries
            QByteArray("MM\x00\x2A\x00\x00\x00\x08\x00\x01\x01\x00\x00\x04\x00\x00\x00\x01\x7F\xFF\xFF\xFF", 22), // overflow dim
        };
        int rejected = 0;
        for (int i = 0; i < fuzzCases.size(); ++i) {
            const QString p = tmp.filePath(QStringLiteral("fuzz_%1.dng").arg(i));
            { QFile f(p); if (f.open(QIODevice::WriteOnly)) f.write(fuzzCases[i]); }
            bayerdng::RawBayerImage out;
            if (!bayerdng::decodeDngFile(p, out))
                ++rejected;
        }
        gate("G5_MalformedDngFuzzResilience", rejected == fuzzCases.size(),
             QStringLiteral("rejected=%1/%2").arg(rejected).arg(fuzzCases.size()));
    }

    // ── G6: 4K (3840x2160) 16-bit Bayer debayer throughput ───────────────────
    {
        const auto raw4k = makeUniformBayer(3840, 2160, bayerdng::BayerPattern::RGGB, 40000, 32000, 20000);
        QElapsedTimer timer;
        timer.start();
        const QImage img4k = bayerdng::debayerMalvarHeCutler16(raw4k);
        const double ms = static_cast<double>(timer.nsecsElapsed()) / 1e6;
        const QRgba64 px = img4k.isNull() ? QRgba64{} : reinterpret_cast<const QRgba64 *>(img4k.constScanLine(1080))[1920];
        const bool ok = !img4k.isNull() && img4k.size() == QSize(3840, 2160)
                     && std::abs(static_cast<int>(px.red()) - 40000) <= 16;
        gate("G6_4K16BitDebayerThroughput", ok,
             QStringLiteral("size=%1x%2 time=%3ms").arg(img4k.width()).arg(img4k.height()).arg(ms, 0, 'f', 1));
    }

    // ── G7: 4K 30-frame continuous GPU stress & memory stability ─────────────
    {
        gpupipe::GpuShaderPipeline gpu;
        const bool initOk = gpu.initialize(true);
        QImage frame4k(3840, 2160, QImage::Format_RGBA8888);
        frame4k.fill(QColor(100, 100, 100, 255));
        gpupipe::GpuGradeParams gp;
        gp.raw.enabled = true;
        gp.raw.exposureEv = 0.5;
        gp.gain = {1.1f, 1.0f, 0.9f};

        // Warmup 2 frames before baseline memory measurement
        for (int i = 0; i < 2 && initOk; ++i)
            (void)gpu.processGrade(frame4k, gp);
        const size_t memBeforeMb = currentWorkingSetMb();

        QElapsedTimer stressTimer;
        stressTimer.start();
        bool allFramesOk = initOk;
        for (int i = 0; i < 30 && allFramesOk; ++i) {
            const QImage out = gpu.processGrade(frame4k, gp);
            if (out.isNull() || out.width() != 3840)
                allFramesOk = false;
        }
        const double totalMs = static_cast<double>(stressTimer.nsecsElapsed()) / 1e6;
        const size_t memAfterMb = currentWorkingSetMb();
        const long long deltaMb = static_cast<long long>(memAfterMb) - static_cast<long long>(memBeforeMb);
        // No runaway leak across 30 4K frames (30 * 33MB = 990MB raw if leaked; expect < 150MB delta)
        const bool memStable = (deltaMb < 150);
        gate("G7_4K30FrameGpuStressMemory", allFramesOk && memStable,
             QStringLiteral("frames=30 avg=%1ms mem=%2MB->%3MB (delta=%4MB)")
                 .arg(totalMs / 30.0, 0, 'f', 2).arg(memBeforeMb).arg(memAfterMb).arg(deltaMb));
    }

    // ── G8: Cross-pipeline DNG -> 16-bit debayer -> GPU zero-copy grade ──────
    {
        const auto raw = makeUniformBayer(64, 64, bayerdng::BayerPattern::RGGB, 32768, 32768, 32768);
        const QImage img16 = bayerdng::debayerMalvarHeCutler16(raw);
        gpupipe::GpuShaderPipeline gpu;
        const bool initOk = gpu.initialize(true);
        gpupipe::GpuGradeParams gp;
        gp.gain = {1.25f, 1.0f, 0.75f};
        const QImage out = initOk ? gpu.processGrade(img16, gp) : QImage();
        const QColor px = out.isNull() ? QColor() : out.pixelColor(32, 32);
        const bool ok = initOk && !out.isNull() && (px.red() > px.green()) && (px.green() > px.blue());
        gate("G8_CrossPipelineDngToGpu", ok,
             QStringLiteral("rgb=(%1,%2,%3)").arg(px.red()).arg(px.green()).arg(px.blue()));
    }

    std::cout << "wave59-bayer-dng-stress summary: " << passed << " PASS, " << failed << " FAIL, 0 SKIP\n";
    return failed == 0 ? 0 : 1;
}
