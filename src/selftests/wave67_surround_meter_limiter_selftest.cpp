#include "../SurroundMeterLimiter.h"
#include "../SurroundPannerDialog.h"

#include <QDebug>
#include <QFile>
#include <QFileInfo>
#include <QLabel>
#include <QTemporaryDir>

#include <cmath>
#include <limits>
#include <vector>

namespace {

bool gate1SilenceAndPeakRms()
{
    // Silence buffer -> -96.0 dBFS, not clipping
    std::vector<float> silence(600 * surround::kChannelCount, 0.0f);
    const auto s = surround::measure51Buffer(silence.data(), 600);
    if (s.clipping || s.maxPeakDb > -95.0 || s.rmsDb[surround::FL] > -95.0) {
        qWarning() << "[wave67] G1 fail: silence meter" << s.maxPeakDb << s.clipping;
        return false;
    }

    // Constant 0.5 on FL, 0.25 on BR -> FL peak=0.5 (-6.02 dB), BR peak=0.25 (-12.04 dB)
    std::vector<float> buf(480 * surround::kChannelCount, 0.0f);
    for (int i = 0; i < 480; ++i) {
        buf[i * 6 + surround::FL] = 0.5f;
        buf[i * 6 + surround::BR] = -0.25f;
    }
    const auto m = surround::measure51Buffer(buf.data(), 480);
    if (m.clipping
        || std::abs(m.peakLinear[surround::FL] - 0.5) > 1e-4
        || std::abs(m.peakLinear[surround::BR] - 0.25) > 1e-4
        || std::abs(m.rmsDb[surround::FL] - (-6.0206)) > 0.05
        || std::abs(m.rmsDb[surround::BR] - (-12.0412)) > 0.05) {
        qWarning() << "[wave67] G1 fail: peak/RMS mismatch FL=" << m.rmsDb[surround::FL]
                   << "BR=" << m.rmsDb[surround::BR];
        return false;
    }

    qInfo() << "[wave67] G1 PASS: 5.1ch silence & exact Peak/RMS dBFS measurement";
    return true;
}

bool gate2ClipDetectionAndNanSafety()
{
    std::vector<float> buf(10 * surround::kChannelCount, 0.0f);
    buf[0 * 6 + surround::FC] = std::numeric_limits<float>::quiet_NaN();
    buf[1 * 6 + surround::LFE] = std::numeric_limits<float>::infinity();
    buf[2 * 6 + surround::FL] = 1.25f;

    const auto m = surround::measure51Buffer(buf.data(), 10);
    if (!m.clipping || !std::isfinite(m.maxPeakDb) || std::abs(m.peakLinear[surround::FL] - 1.25) > 1e-4) {
        qWarning() << "[wave67] G2 fail: clip/NaN guard" << m.clipping << m.maxPeakDb;
        return false;
    }

    qInfo() << "[wave67] G2 PASS: 5.1ch CLIP detection & NaN/Inf immunity";
    return true;
}

bool gate3PreviewTrack51Meter()
{
    constexpr int kFrames = 480;
    std::vector<float> stereo(kFrames * 2, 0.5f);
    surround::SurroundPanParams p;
    p.panX = -1.0; // hard left
    p.panY = -1.0; // hard rear -> BL
    p.lfeSend = 0.5;

    const auto m = surround::previewTrack51Meter(stereo.data(), kFrames, p);
    if (m.peakLinear[surround::BL] < 0.4 || m.peakLinear[surround::LFE] < 0.2
        || m.peakLinear[surround::FR] > 0.05) {
        qWarning() << "[wave67] G3 fail: previewTrack51Meter BL=" << m.peakLinear[surround::BL]
                   << "LFE=" << m.peakLinear[surround::LFE] << "FR=" << m.peakLinear[surround::FR];
        return false;
    }

    qInfo() << "[wave67] G3 PASS: previewTrack51Meter spatial channel distribution (BL="
            << m.peakLinear[surround::BL] << "LFE=" << m.peakLinear[surround::LFE] << ")";
    return true;
}

bool gate4LinkedLimiterPreservesSpatialRatio()
{
    std::vector<float> buf(4 * surround::kChannelCount, 0.0f);
    // Hot frame: FL=2.0, FR=1.0, BL=0.5 (ratios 4:2:1)
    buf[0 * 6 + surround::FL] = 2.0f;
    buf[0 * 6 + surround::FR] = 1.0f;
    buf[0 * 6 + surround::BL] = 0.5f;
    // NaN sample on frame 1 must be zeroed
    buf[1 * 6 + surround::FC] = std::numeric_limits<float>::quiet_NaN();

    constexpr float kCeiling = 0.988553f;
    const bool didLimit = surround::applyLinkedLimiter51(buf.data(), 4, kCeiling);
    if (!didLimit) {
        qWarning() << "[wave67] G4 fail: limiter did not trigger";
        return false;
    }

    const float fl = buf[0 * 6 + surround::FL];
    const float fr = buf[0 * 6 + surround::FR];
    const float bl = buf[0 * 6 + surround::BL];
    if (std::abs(fl - kCeiling) > 1e-4f
        || std::abs((fl / fr) - 2.0f) > 1e-3f
        || std::abs((fr / bl) - 2.0f) > 1e-3f
        || !std::isfinite(buf[1 * 6 + surround::FC])) {
        qWarning() << "[wave67] G4 fail: ratio/ceiling mismatch fl=" << fl << "fr=" << fr << "bl=" << bl;
        return false;
    }

    qInfo() << "[wave67] G4 PASS: linked 5.1ch peak limiter preserves 4:2:1 spatial balance at -0.1dBFS";
    return true;
}

bool gate5LimiterNoOpBelowCeiling()
{
    std::vector<float> buf(8 * surround::kChannelCount, 0.3f);
    if (surround::applyLinkedLimiter51(buf.data(), 8, 0.988553f)) {
        qWarning() << "[wave67] G5 fail: limiter triggered below ceiling";
        return false;
    }
    if (std::abs(buf[0] - 0.3f) > 1e-6f) {
        qWarning() << "[wave67] G5 fail: sample altered below ceiling";
        return false;
    }
    qInfo() << "[wave67] G5 PASS: linked limiter strict no-op below ceiling";
    return true;
}

bool gate6RenderLimitedMultiTrackWav(const QString &tmpDir)
{
    constexpr int kFrames = 1024;
    // 3 loud tracks summed together would clip > 2.0 without linked limiter
    std::vector<float> hotStereo(kFrames * 2, 0.9f);
    QVector<std::pair<int, std::vector<float>>> tracks = {
        {0, hotStereo},
        {1, hotStereo},
        {2, hotStereo}
    };
    surround::SurroundProjectState st;
    st.exportSurround51 = true;

    const QString wavPath = tmpDir + QStringLiteral("/limited_51.wav");
    surround::SurroundMeterReading finalMeter;
    QString err;
    if (!surround::renderLimitedMultiTrack51Wav(wavPath, tracks, st, 48000, 0.988553f, &finalMeter, &err)) {
        qWarning() << "[wave67] G6 fail: renderLimitedMultiTrack51Wav:" << err;
        return false;
    }
    if (finalMeter.clipping || finalMeter.peakLinear[surround::FL] > 0.99
        || QFileInfo(wavPath).size() <= 68) {
        qWarning() << "[wave67] G6 fail: output still clipping or invalid WAV";
        return false;
    }

    qInfo() << "[wave67] G6 PASS: renderLimitedMultiTrack51Wav prevented 3-track clip (maxPeakDb="
            << QString::number(finalMeter.maxPeakDb, 'f', 2) << "dBFS)";
    return true;
}

bool gate7DialogLiveMeterReadout()
{
    SurroundPannerDialog dlg;
    auto *readout = dlg.findChild<QLabel *>(QStringLiteral("surround_meter_readout_label"));
    if (!readout) {
        qWarning() << "[wave67] G7 fail: surround_meter_readout_label not found";
        return false;
    }

    surround::SurroundMeterReading okReading;
    okReading.peakLinear = {0.5, 0.4, 0.3, 0.2, 0.1, 0.1};
    okReading.rmsDb = {-6.0, -8.0, -10.5, -14.0, -20.0, -20.0};
    okReading.maxPeakDb = -6.0;
    okReading.clipping = false;
    dlg.feedLiveMeterReading(okReading);
    if (!readout->text().contains(QStringLiteral("OK"))
        || !readout->text().contains(QStringLiteral("-6.0"))) {
        qWarning() << "[wave67] G7 fail: OK readout text=" << readout->text();
        return false;
    }

    surround::SurroundMeterReading clipReading = okReading;
    clipReading.maxPeakDb = 0.5;
    clipReading.clipping = true;
    dlg.feedLiveMeterReading(clipReading);
    if (!readout->text().contains(QStringLiteral("CLIP")) || !dlg.lastMeterReading().clipping) {
        qWarning() << "[wave67] G7 fail: CLIP readout text=" << readout->text();
        return false;
    }

    qInfo() << "[wave67] G7 PASS: SurroundPannerDialog live meter OK/CLIP readout";
    return true;
}

bool gate8DialogExportMultiTrackWav51(const QString &tmpDir)
{
    SurroundPannerDialog dlg;
    dlg.setTrackCount(2);
    dlg.selectTrack(0);
    surround::SurroundPanParams p0;
    p0.panX = -0.8; p0.panY = 0.8; p0.lfeSend = 0.4;
    dlg.setParams(p0);

    std::vector<float> stereo(512 * 2, 0.6f);
    const QString wavPath = tmpDir + QStringLiteral("/dlg_multi_51.wav");
    surround::SurroundMeterReading meter;
    QString err;
    if (!dlg.exportMultiTrackWav51(wavPath, {{0, stereo}, {1, stereo}}, 48000, &meter, &err)) {
        qWarning() << "[wave67] G8 fail: dialog exportMultiTrackWav51:" << err;
        return false;
    }
    if (meter.clipping || QFileInfo(wavPath).size() <= 68) {
        qWarning() << "[wave67] G8 fail: invalid exported WAV or clipping";
        return false;
    }

    qInfo() << "[wave67] G8 PASS: SurroundPannerDialog::exportMultiTrackWav51 ("
            << QFileInfo(wavPath).size() << "bytes, peak=" << QString::number(meter.maxPeakDb, 'f', 2) << "dBFS)";
    return true;
}

} // namespace

int runWave67SurroundMeterLimiterSelftest()
{
    qInfo() << "=== Wave 67 5.1ch Surround Meter & Linked Peak Limiter Selftest ===";
    QTemporaryDir tmpDir;
    if (!tmpDir.isValid()) {
        qWarning() << "[wave67] Failed to create QTemporaryDir";
        return 1;
    }

    const bool g1 = gate1SilenceAndPeakRms();
    const bool g2 = gate2ClipDetectionAndNanSafety();
    const bool g3 = gate3PreviewTrack51Meter();
    const bool g4 = gate4LinkedLimiterPreservesSpatialRatio();
    const bool g5 = gate5LimiterNoOpBelowCeiling();
    const bool g6 = gate6RenderLimitedMultiTrackWav(tmpDir.path());
    const bool g7 = gate7DialogLiveMeterReadout();
    const bool g8 = gate8DialogExportMultiTrackWav51(tmpDir.path());

    const int passed = (g1 ? 1 : 0) + (g2 ? 1 : 0) + (g3 ? 1 : 0) + (g4 ? 1 : 0)
                     + (g5 ? 1 : 0) + (g6 ? 1 : 0) + (g7 ? 1 : 0) + (g8 ? 1 : 0);
    qInfo() << "=== Wave 67 Summary:" << passed << "/ 8 gates PASS ===";
    return (passed == 8) ? 0 : 1;
}
