#include "../audio/SpatialAudio714.h"

#include <QDebug>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <cmath>
#include <vector>

int runWave88SpatialAudio714Selftest()
{
    qInfo() << "=== Wave 88 7.1.4 Spatial Audio Bed, Elevation Panning, BS.1770-4 & ADM BWF Selftest ===";
    QTemporaryDir tmpDir;
    if (!tmpDir.isValid()) {
        qWarning() << "[wave88] Failed to create QTemporaryDir";
        return 1;
    }

    int passed = 0;

    // G1: Constant-power 3D panning across ear-level & overhead elevations
    {
        bool ok = true;
        const double testElevs[] = {0.0, 0.5, 1.0};
        const double testXs[] = {-1.0, 0.0, 1.0};
        const double testYs[] = {-1.0, 0.0, 1.0};
        for (double e : testElevs) {
            for (double x : testXs) {
                for (double y : testYs) {
                    spatial714::SpatialPan714Params p;
                    p.panX = x; p.panY = y; p.elevation = e; p.lfeSend = 0.5;
                    const auto g = spatial714::compute714Gains(p);
                    double pwr = 0.0;
                    for (int ch = 0; ch < spatial714::kChannelCount; ++ch)
                        if (ch != spatial714::LFE) pwr += g[ch] * g[ch];
                    if (std::abs(pwr - 1.0) > 1e-5)
                        ok = false;
                }
            }
        }
        if (ok) {
            qInfo() << "[wave88] G1 PASS: 7.1.4 3D constant-power law exact (1.000) across 27 positions";
            ++passed;
        } else {
            qWarning() << "[wave88] G1 fail: power sum deviation";
        }
    }

    // G2: Full overhead elevation (elevation=1.0) routes 100% energy to top height channels (TFL/TFR/TBL/TBR)
    {
        spatial714::SpatialPan714Params p;
        p.panX = -1.0; p.panY = 1.0; p.elevation = 1.0;
        const auto g = spatial714::compute714Gains(p);
        if (std::abs(g[spatial714::TFL] - 1.0) < 1e-5 && std::abs(g[spatial714::FL]) < 1e-5) {
            qInfo() << "[wave88] G2 PASS: elevation=1.0 routes cleanly to TFL=1.000, FL=0.000";
            ++passed;
        } else {
            qWarning() << "[wave88] G2 fail: TFL=" << g[spatial714::TFL] << "FL=" << g[spatial714::FL];
        }
    }

    // G3: 7.1.4 -> 5.1ch downmix folds height & side channels accurately
    {
        std::vector<float> in714(12, 0.0f);
        in714[spatial714::TFL] = 1.0f;
        in714[spatial714::SL]  = 1.0f;
        std::vector<float> out51(6, 0.0f);
        spatial714::downmix714To51(in714.data(), out51.data(), 1);
        if (std::abs(out51[0] - 0.7071f) < 1e-3 && std::abs(out51[4] - 0.7071f) < 1e-3) {
            qInfo() << "[wave88] G3 PASS: 7.1.4 -> 5.1ch downmix exact (-3dB fold)";
            ++passed;
        } else {
            qWarning() << "[wave88] G3 fail: FL=" << out51[0] << "BL=" << out51[4];
        }
    }

    // G4: 7.1.4 -> Stereo downmix preserves L/R separation & optional LFE
    {
        std::vector<float> in714(12, 0.0f);
        in714[spatial714::FL] = 0.8f;
        in714[spatial714::LFE] = 0.4f;
        float stNoLfe[2]{}, stWithLfe[2]{};
        spatial714::downmix714ToStereo(in714.data(), stNoLfe, 1, false);
        spatial714::downmix714ToStereo(in714.data(), stWithLfe, 1, true);
        if (std::abs(stNoLfe[0] - 0.8f) < 1e-4 && std::abs(stNoLfe[1]) < 1e-4
            && stWithLfe[0] > stNoLfe[0] && stWithLfe[1] > 0.2f) {
            qInfo() << "[wave88] G4 PASS: 7.1.4 -> Stereo downmix L/R & LFE toggle verified";
            ++passed;
        } else {
            qWarning() << "[wave88] G4 fail";
        }
    }

    // G5: 12-channel linked peak limiter preserves 4:2:1 spatial ratio at -1.0 dBTP
    {
        std::vector<float> buf(12, 0.0f);
        buf[spatial714::FL]  = 2.0f;
        buf[spatial714::TFL] = 1.0f;
        buf[spatial714::SL]  = 0.5f;
        const bool lim = spatial714::applyLinkedLimiter714(buf.data(), 1, 0.891251f);
        if (lim && std::abs(buf[spatial714::FL] - 0.891251f) < 1e-4
            && std::abs((buf[spatial714::FL] / buf[spatial714::TFL]) - 2.0f) < 1e-4) {
            qInfo() << "[wave88] G5 PASS: 12ch linked limiter preserved spatial ratios at -1.0 dBTP";
            ++passed;
        } else {
            qWarning() << "[wave88] G5 fail";
        }
    }

    // G6: BS.1770-4 7.1.4 LUFS normalization to -24.0 LUFS (+1.5dB side surround weight, LFE excluded)
    constexpr int kFrames = 24000; // 0.5s @ 48kHz
    std::vector<float> bed714(kFrames * 12, 0.0f);
    {
        std::vector<float> mono(kFrames);
        for (int i = 0; i < kFrames; ++i)
            mono[i] = 0.30f * static_cast<float>(std::sin(2.0 * 3.14159265 * 1000.0 * i / 48000.0));
        spatial714::SpatialPan714Params p;
        p.panX = 0.0; p.panY = 0.5; p.elevation = 0.35; p.lfeSend = 0.25;
        spatial714::panMonoTo714(mono.data(), bed714.data(), kFrames, p, false);
        const double finalLufs = spatial714::normalize714ToTargetLufs(bed714.data(), kFrames, -24.0, 48000);
        if (std::abs(finalLufs - (-24.0)) < 0.2) {
            qInfo() << "[wave88] G6 PASS: 7.1.4 normalized to" << QString::number(finalLufs, 'f', 2) << "LUFS";
            ++passed;
        } else {
            qWarning() << "[wave88] G6 fail: lufs=" << finalLufs;
        }
    }

    // G7: ADM XML (`axml`) generation contains all 12 BS.2076 DirectSpeakers channel formats
    {
        const QString xml = spatial714::generateAdmXml714(QStringLiteral("CinemaMaster_714"), 0.5);
        if (xml.contains(QStringLiteral("AP_00010017"))
            && xml.contains(QStringLiteral("RoomCentricTopLeftFront"))
            && xml.contains(QStringLiteral("RoomCentricTopRightBack"))
            && xml.count(QStringLiteral("audioChannelFormatID=")) == 12) {
            qInfo() << "[wave88] G7 PASS: ITU-R BS.2076 ADM XML generated with 12 DirectSpeakers channels";
            ++passed;
        } else {
            qWarning() << "[wave88] G7 fail";
        }
    }

    // G8: 12-channel WAVEFORMATEXTENSIBLE ADM BWF WAV export embeds `axml` chunk
    {
        const QString wavPath = tmpDir.path() + QStringLiteral("/master_714_adm.wav");
        QString err;
        const bool ok = spatial714::writeAdmBwfWav714(wavPath, bed714.data(), kFrames, 48000,
                                                      QStringLiteral("CinemaMaster_714"), &err);
        QFile f(wavPath);
        QByteArray bytes;
        if (f.open(QIODevice::ReadOnly)) bytes = f.readAll();
        if (ok && bytes.startsWith("RIFF") && bytes.contains("WAVE")
            && bytes.contains("axml") && bytes.contains("AP_00010017")) {
            qInfo() << "[wave88] G8 PASS: 12ch ADM BWF WAV written (" << bytes.size() << "bytes, embedded axml)";
            ++passed;
        } else {
            qWarning() << "[wave88] G8 fail: ok=" << ok << "err=" << err;
        }
    }

    qInfo() << "=== Wave 88 Summary:" << passed << "/ 8 gates PASS ===";
    return (passed == 8) ? 0 : 1;
}
