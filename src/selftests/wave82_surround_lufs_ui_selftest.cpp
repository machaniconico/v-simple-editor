#include "../SurroundMeterLimiter.h"
#include "../SurroundPannerDialog.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDebug>
#include <QFileInfo>
#include <QLabel>
#include <QTemporaryDir>

#include <cmath>
#include <vector>

int runWave82SurroundLufsUiSelftest()
{
    qInfo() << "=== Wave 82 5.1ch BS.1770-4 LUFS Export UI Selftest ===";
    QTemporaryDir tmpDir;
    if (!tmpDir.isValid()) {
        qWarning() << "[wave82] Failed to create QTemporaryDir";
        return 1;
    }

    int passed = 0;
    SurroundPannerDialog dlg;

    // G1: Controls exist with safe defaults (unchecked, combo disabled, 3 presets)
    auto *lufsCheck = dlg.findChild<QCheckBox *>(QStringLiteral("surround_lufs_norm_check"));
    auto *lufsCombo = dlg.findChild<QComboBox *>(QStringLiteral("surround_lufs_target_combo"));
    auto *lufsLabel = dlg.findChild<QLabel *>(QStringLiteral("surround_lufs_readout_label"));
    if (lufsCheck && lufsCombo && lufsLabel
        && !dlg.lufsNormalizeEnabled()
        && !lufsCombo->isEnabled()
        && lufsCombo->count() == 3
        && std::abs(dlg.targetLufs() - (-24.0)) < 0.01) {
        qInfo() << "[wave82] G1 PASS: LUFS UI controls present with safe defaults (-24.0 LUFS)";
        ++passed;
    } else {
        qWarning() << "[wave82] G1 fail: missing or misconfigured controls";
    }

    // G2: Enabling LUFS check enables combo; preset selection works (-14.0, -16.0, -24.0)
    dlg.setLufsNormalizeEnabled(true);
    dlg.setTargetLufs(-14.0);
    const double t14 = dlg.targetLufs();
    dlg.setTargetLufs(-16.0);
    const double t16 = dlg.targetLufs();
    dlg.setTargetLufs(-24.0);
    const double t24 = dlg.targetLufs();
    if (dlg.lufsNormalizeEnabled() && lufsCombo && lufsCombo->isEnabled()
        && std::abs(t14 - (-14.0)) < 0.01
        && std::abs(t16 - (-16.0)) < 0.01
        && std::abs(t24 - (-24.0)) < 0.01) {
        qInfo() << "[wave82] G2 PASS: toggle enables target combo & presets (-24/-14/-16 LUFS)";
        ++passed;
    } else {
        qWarning() << "[wave82] G2 fail: t14=" << t14 << "t16=" << t16 << "t24=" << t24;
    }

    // G3: Custom target LUFS (-23.0 EBU R128) supported
    dlg.setTargetLufs(-23.0);
    if (std::abs(dlg.targetLufs() - (-23.0)) < 0.01) {
        qInfo() << "[wave82] G3 PASS: custom target LUFS (-23.0) supported";
        ++passed;
    } else {
        qWarning() << "[wave82] G3 fail: target=" << dlg.targetLufs();
    }

    // G4: exportTestWav51 with LUFS ON (-24.0) writes 5.1ch WAV & updates live readout
    {
        dlg.setLufsNormalizeEnabled(true);
        dlg.setTargetLufs(-24.0);
        const QString wavPath = tmpDir.path() + QStringLiteral("/wave82_test_24lufs.wav");
        QString err;
        const bool ok = dlg.exportTestWav51(wavPath, &err);
        const auto rep = dlg.lastLoudnessReport();
        if (ok && QFileInfo(wavPath).size() > 44
            && std::abs(rep.integratedLufs - (-24.0)) < 0.25
            && lufsLabel && lufsLabel->text().contains(QStringLiteral("-24.0"))) {
            qInfo() << "[wave82] G4 PASS: exportTestWav51 normalized to" << rep.integratedLufs << "LUFS";
            ++passed;
        } else {
            qWarning() << "[wave82] G4 fail: ok=" << ok << "err=" << err << "lufs=" << rep.integratedLufs;
        }
    }

    // G5: exportMultiTrackWav51 with LUFS ON (-14.0) normalizes multi-track mix & limits <= -1 dBTP
    {
        constexpr int kFrames = 24000; // 0.5s @ 48kHz
        std::vector<float> stereo(kFrames * 2, 0.0f);
        for (int i = 0; i < kFrames; ++i) {
            const float s = 0.20f * static_cast<float>(std::sin(2.0 * 3.14159265 * 1000.0 * i / 48000.0));
            stereo[i * 2 + 0] = s;
            stereo[i * 2 + 1] = s;
        }
        QVector<std::pair<int, std::vector<float>>> tracks;
        tracks.append({0, stereo});

        dlg.setLufsNormalizeEnabled(true);
        dlg.setTargetLufs(-14.0);
        const QString wavPath = tmpDir.path() + QStringLiteral("/wave82_multi_14lufs.wav");
        surround::SurroundMeterReading meter;
        QString err;
        const bool ok = dlg.exportMultiTrackWav51(wavPath, tracks, 48000, &meter, &err);
        const auto rep = dlg.lastLoudnessReport();
        if (ok && QFileInfo(wavPath).size() > 44
            && std::abs(rep.integratedLufs - (-14.0)) < 0.25
            && !meter.clipping && meter.maxPeakDb <= -0.95) {
            qInfo() << "[wave82] G5 PASS: exportMultiTrackWav51 normalized to" << rep.integratedLufs
                    << "LUFS peakDb=" << meter.maxPeakDb;
            ++passed;
        } else {
            qWarning() << "[wave82] G5 fail: ok=" << ok << "lufs=" << rep.integratedLufs
                       << "peakDb=" << meter.maxPeakDb << "err=" << err;
        }
    }

    // G6: exportMultiTrackWav51 with LUFS OFF preserves legacy path without touching lastLoudnessReport
    {
        const double prevLufs = dlg.lastLoudnessReport().integratedLufs;
        std::vector<float> stereo(4800 * 2, 0.0f);
        for (int i = 0; i < 4800; ++i) {
            const float s = 0.05f * static_cast<float>(std::sin(2.0 * 3.14159265 * 440.0 * i / 48000.0));
            stereo[i * 2 + 0] = s;
            stereo[i * 2 + 1] = s;
        }
        QVector<std::pair<int, std::vector<float>>> tracks;
        tracks.append({0, stereo});
        dlg.setLufsNormalizeEnabled(false);
        const QString wavPath = tmpDir.path() + QStringLiteral("/wave82_multi_off.wav");
        surround::SurroundMeterReading meter;
        QString err;
        const bool ok = dlg.exportMultiTrackWav51(wavPath, tracks, 48000, &meter, &err);
        if (ok && QFileInfo(wavPath).size() > 44
            && std::abs(dlg.lastLoudnessReport().integratedLufs - prevLufs) < 1e-6) {
            qInfo() << "[wave82] G6 PASS: LUFS OFF keeps legacy export path intact";
            ++passed;
        } else {
            qWarning() << "[wave82] G6 fail: ok=" << ok << "err=" << err;
        }
    }

    // G7: renderNormalizedMultiTrack51Wav rejects empty input gracefully
    {
        QVector<std::pair<int, std::vector<float>>> emptyTracks;
        QString err;
        const bool ok = surround::renderNormalizedMultiTrack51Wav(
            tmpDir.path() + QStringLiteral("/empty.wav"), emptyTracks, dlg.projectState(), -24.0, 48000, 0.891251f, nullptr, &err);
        if (!ok && !err.isEmpty()) {
            qInfo() << "[wave82] G7 PASS: empty track list rejected gracefully:" << err;
            ++passed;
        } else {
            qWarning() << "[wave82] G7 fail: expected empty rejection";
        }
    }

    // G8: updateLufsReadout formats Limiter ON & negative/positive gain text
    {
        surround::Loudness51Report mockRep;
        mockRep.integratedLufs = -16.0;
        mockRep.gainAppliedDb = -3.5;
        mockRep.limiterEngaged = true;
        dlg.updateLufsReadout(mockRep);
        const QString txt = lufsLabel ? lufsLabel->text() : QString();
        if (txt.contains(QStringLiteral("-16.0"))
            && txt.contains(QStringLiteral("-3.5 dB"))
            && txt.contains(QStringLiteral("Limiter: ON"))) {
            qInfo() << "[wave82] G8 PASS: readout formatted cleanly:" << txt;
            ++passed;
        } else {
            qWarning() << "[wave82] G8 fail: txt=" << txt;
        }
    }

    qInfo() << "=== Wave 82 Summary:" << passed << "/ 8 gates PASS ===";
    return (passed == 8) ? 0 : 1;
}
