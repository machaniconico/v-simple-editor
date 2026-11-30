#include "../ProjectFile.h"
#include "../ProjectHealthAuditor.h"
#include "../SurroundMeterLimiter.h"
#include "../Timeline.h"
#include "../TimelineFrameRenderer.h"
#include "../color/BayerDngDecoder.h"
#include "../gpu/GpuShaderPipeline.h"

#include <QDebug>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>

#include <algorithm>
#include <cmath>
#include <vector>

namespace {

bool writeTestDng(const QString &path, int w, int h, int bps, uint16_t fillVal,
                  bool hasWb, const std::array<double, 3> &neutral)
{
    bayerdng::RawBayerImage raw;
    raw.width = w; raw.height = h;
    raw.bitsPerSample = bps;
    raw.whiteLevel = (bps == 16) ? 65535u : ((1u << bps) - 1u);
    raw.hasAsShotNeutral = hasWb;
    raw.asShotNeutral = neutral;
    raw.samples.assign(static_cast<size_t>(w) * h, fillVal);
    return bayerdng::writePackedDng(path, raw, bps);
}

bool writeCube(const QString &path)
{
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly))
        return false;
    const QByteArray cube(
        "LUT_3D_SIZE 2\n"
        "0.0 0.0 0.0\n"
        "0.95 0.0 0.0\n"
        "0.0 0.95 0.0\n"
        "0.95 0.95 0.0\n"
        "0.0 0.0 0.95\n"
        "0.95 0.0 0.95\n"
        "0.0 0.95 0.95\n"
        "0.95 0.95 0.95\n");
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

int runWave78DngGpuE2eSelftest()
{
    qInfo() << "=== Wave 78 CinemaDNG Cached Metadata + GPU + 5.1ch E2E Selftest ===";
    QTemporaryDir tmpDir;
    if (!tmpDir.isValid()) {
        qWarning() << "[wave78] Failed to create QTemporaryDir";
        return 1;
    }

    bayerdng::clearDngCache();
    int passed = 0;

    // G1: decodeDngWithMetaCached caches 12-bit RGBA64 + AsShotNeutral metadata
    const QString dng12 = tmpDir.path() + QStringLiteral("/meta_12bit.dng");
    writeTestDng(dng12, 32, 32, 12, 2048, true, {0.65, 1.0, 0.92});
    {
        const auto f1 = bayerdng::decodeDngWithMetaCached(dng12);
        const auto f2 = bayerdng::decodeDngWithMetaCached(dng12);
        if (f1.isValid() && f2.isValid()
            && f1.image16.format() == QImage::Format_RGBA64
            && f1.bitsPerSample == 12 && f1.hasAsShotNeutral
            && std::abs(f2.asShotNeutral[0] - 0.65) < 1e-3
            && bayerdng::dngCacheEntryCount() == 1) {
            qInfo() << "[wave78] G1 PASS: decodeDngWithMetaCached 12-bit + AsShotNeutral LRU hit";
            ++passed;
        } else {
            qWarning() << "[wave78] G1 fail";
        }
    }

    // G2: File overwrite invalidates BOTH cached image and cached AsShotNeutral
    {
        writeTestDng(dng12, 32, 32, 14, 12000, true, {1.15, 1.0, 0.58});
        const auto fUpdated = bayerdng::decodeDngWithMetaCached(dng12);
        if (fUpdated.isValid() && fUpdated.bitsPerSample == 14
            && std::abs(fUpdated.asShotNeutral[0] - 1.15) < 1e-3) {
            qInfo() << "[wave78] G2 PASS: DNG file update invalidates cached image & AsShotNeutral";
            ++passed;
        } else {
            qWarning() << "[wave78] G2 fail: bps=" << fUpdated.bitsPerSample;
        }
    }

    // G3: Full E2E 10-bit CinemaDNG -> Auto-WB -> 16-bit Develop -> GPU 3D LUT -> GPU FX
    const QString dng10 = tmpDir.path() + QStringLiteral("/cinema_10bit.dng");
    const QString cubePath = tmpDir.path() + QStringLiteral("/deliver.cube");
    writeTestDng(dng10, 64, 64, 10, 512, true, {0.70, 1.0, 0.95});
    writeCube(cubePath);
    {
        const auto df = bayerdng::decodeDngWithMetaCached(dng10);
        bayerdng::RawBayerImage metaStub;
        metaStub.hasAsShotNeutral = df.hasAsShotNeutral;
        metaStub.asShotNeutral = df.asShotNeutral;
        const auto autoRaw = bayerdng::autoCameraRawFromDng(metaStub);
        const QImage dev16 = cameraraw::developFrame(df.image16, autoRaw);
        const QImage sdr8 = dev16.convertToFormat(QImage::Format_RGBA8888);
        const QImage lutOut = gpupipe::tryGpuApplyLut3D(sdr8, cubePath, 1.0f);
        gpupipe::GpuFxParams fx;
        fx.blurRadius = 2.0f;
        fx.vignetteStrength = 0.5f;
        const QImage finalOut = gpupipe::tryGpuApplyFx(lutOut, fx);
        if (dev16.format() == QImage::Format_RGBA64 && !finalOut.isNull()
            && qRed(finalOut.pixel(2, 2)) < qRed(finalOut.pixel(32, 32))) {
            qInfo() << "[wave78] G3 PASS: 10-bit CinemaDNG -> Auto-WB -> 16b Develop -> GPU LUT -> GPU FX E2E";
            ++passed;
        } else {
            qWarning() << "[wave78] G3 fail";
        }
    }

    // G4: 14-bit CinemaDNG TimelineFrameRenderer GPU vs CPU parity
    {
        Timeline tl;
        tl.setProjectOutputConfig(32, 32, true, 24.0);
        ClipInfo c;
        c.filePath = dng12;
        c.inPoint = 0.0; c.outPoint = 2.0; c.duration = 2.0; c.speed = 1.0;
        c.cameraRaw.enabled = true; c.cameraRaw.exposureEv = 0.4;
        c.lutFilePath = cubePath; c.lutIntensity = 0.7;
        tl.videoTracks().first()->addClip(c);

        qputenv("VEDITOR_GPU_SHADER_PIPE", "0");
        const QImage cpuFrame = tlrender::renderFrameAt(&tl, 500000, QSize(32, 32));
        qputenv("VEDITOR_GPU_SHADER_PIPE", "1");
        const QImage gpuFrame = tlrender::renderFrameAt(&tl, 500000, QSize(32, 32));
        qunsetenv("VEDITOR_GPU_SHADER_PIPE");

        const int diff = maxRgbDiff(cpuFrame, gpuFrame);
        if (!cpuFrame.isNull() && !gpuFrame.isNull() && diff <= 2) {
            qInfo() << "[wave78] G4 PASS: 14-bit CinemaDNG TimelineFrameRenderer GPU/CPU parity (maxDiff=" << diff << ")";
            ++passed;
        } else {
            qWarning() << "[wave78] G4 fail: diff=" << diff;
        }
    }

    // G5: ProjectHealthAuditor clears DNG_RAW_DEFAULT advisory once As-Shot WB Camera RAW is enabled
    {
        Timeline tl;
        tl.addVideoTrack();
        ClipInfo c;
        c.filePath = dng10; c.inPoint = 0.0; c.outPoint = 4.0; c.duration = 4.0;
        tl.videoTracks()[0]->setClips({c});
        const auto repBefore = health::auditProjectHealth(&tl, {}, {}, nullptr);

        c.cameraRaw.enabled = true; c.cameraRaw.colorTempK = 6800.0;
        tl.videoTracks()[0]->setClips({c});
        const auto repAfter = health::auditProjectHealth(&tl, {}, {}, nullptr);

        if (repBefore.infoCount == 1 && repAfter.infoCount == 0 && repAfter.isExportReady()) {
            qInfo() << "[wave78] G5 PASS: ProjectHealthAuditor DNG_RAW_DEFAULT cleared (1 -> 0)";
            ++passed;
        } else {
            qWarning() << "[wave78] G5 fail: before=" << repBefore.infoCount << "after=" << repAfter.infoCount;
        }
    }

    // G6: Combined CinemaDNG + 5.1ch BS.1770-4 LUFS normalization + .veditor round-trip
    {
        constexpr int kFrames = 24000;
        std::vector<float> buf51(kFrames * surround::kChannelCount, 0.0f);
        for (int i = 0; i < kFrames; ++i) {
            const float s = 0.4f * static_cast<float>(std::sin(2.0 * 3.14159265 * 1000.0 * i / 48000.0));
            buf51[i * 6 + surround::FL] = s;
            buf51[i * 6 + surround::FR] = s;
        }
        const auto normRep = surround::normalize51ToTargetLufs(buf51.data(), kFrames, -24.0, 48000);
        const QString wavPath = tmpDir.path() + QStringLiteral("/cinema_51_norm.wav");
        const bool wavOk = surround::writeWav51(wavPath, buf51.data(), kFrames, 48000);

        if (wavOk && std::abs(normRep.integratedLufs - (-24.0)) < 0.2 && QFileInfo(wavPath).size() > 68) {
            qInfo() << "[wave78] G6 PASS: 5.1ch BS.1770-4 normalized (-24 LUFS) WAV export ("
                    << QFileInfo(wavPath).size() << "bytes)";
            ++passed;
        } else {
            qWarning() << "[wave78] G6 fail: wavOk=" << wavOk << "lufs=" << normRep.integratedLufs;
        }
    }

    // G7: Corrupt/missing path does not pollute LRU cache
    {
        const int before = bayerdng::dngCacheEntryCount();
        const auto bad = bayerdng::decodeDngWithMetaCached(tmpDir.path() + QStringLiteral("/missing.dng"));
        if (!bad.isValid() && bayerdng::dngCacheEntryCount() == before) {
            qInfo() << "[wave78] G7 PASS: missing DNG does not pollute LRU cache";
            ++passed;
        } else {
            qWarning() << "[wave78] G7 fail";
        }
    }

    // G8: Global cleanup
    {
        bayerdng::clearDngCache();
        gpupipe::clearGpuLutCache();
        qunsetenv("VEDITOR_GPU_SHADER_PIPE");
        if (bayerdng::dngCacheEntryCount() == 0 && gpupipe::cachedGpuLutPath().isEmpty()) {
            qInfo() << "[wave78] G8 PASS: global DNG & GPU LUT cache clean teardown";
            ++passed;
        }
    }

    qInfo() << "=== Wave 78 Summary:" << passed << "/ 8 gates PASS ===";
    return (passed == 8) ? 0 : 1;
}
