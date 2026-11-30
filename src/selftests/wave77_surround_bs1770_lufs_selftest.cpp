#include "../SurroundMeterLimiter.h"

#include <QDebug>
#include <cmath>
#include <limits>
#include <vector>

namespace {

constexpr double kPi = 3.14159265358979323846;

std::vector<float> make51Sine(int frames, int sampleRate, int channel, float amplitude, double freqHz = 1000.0)
{
    std::vector<float> buf(static_cast<size_t>(frames) * surround::kChannelCount, 0.0f);
    for (int i = 0; i < frames; ++i) {
        buf[static_cast<size_t>(i) * surround::kChannelCount + channel] =
            amplitude * static_cast<float>(std::sin(2.0 * kPi * freqHz * i / sampleRate));
    }
    return buf;
}

} // namespace

int runWave77SurroundBs1770LufsSelftest()
{
    qInfo() << "=== Wave 77 5.1ch ITU-R BS.1770-4 LUFS Loudness & Normalization Selftest ===";
    constexpr int kSr = 48000;
    constexpr int kFrames = 48000; // 1.0s
    int passed = 0;

    // G1: Silence returns -70.0 LUFS
    {
        std::vector<float> sil(kFrames * surround::kChannelCount, 0.0f);
        const double lufs = surround::measure51LoudnessLufs(sil.data(), kFrames, kSr);
        if (std::abs(lufs - (-70.0)) < 1e-4) {
            qInfo() << "[wave77] G1 PASS: 5.1ch silence = -70.0 LUFS";
            ++passed;
        } else {
            qWarning() << "[wave77] G1 fail: lufs=" << lufs;
        }
    }

    // G2: 1 kHz 0 dBFS mono sine on FL matches BS.1770-4 reference (~ -3.01 LUFS)
    {
        const auto buf = make51Sine(kFrames, kSr, surround::FL, 1.0f, 1000.0);
        const double lufs = surround::measure51LoudnessLufs(buf.data(), kFrames, kSr);
        // BS.1770-4: 1kHz sine amp=1.0 -> RMS=-3.01dB, K-weight at 1kHz ≈ +0.69dB -> -0.691 + (-3.01 + 0.69) ≈ -3.01 LUFS
        if (std::abs(lufs - (-3.01)) < 0.25) {
            qInfo() << "[wave77] G2 PASS: 1kHz 0dBFS FL sine = " << QString::number(lufs, 'f', 2) << "LUFS (spec ~ -3.01)";
            ++passed;
        } else {
            qWarning() << "[wave77] G2 fail: lufs=" << lufs;
        }
    }

    // G3: Surround channel BL carries +1.5 dB BS.1770-4 weight relative to FL
    {
        const auto flBuf = make51Sine(kFrames, kSr, surround::FL, 0.5f, 1000.0);
        const auto blBuf = make51Sine(kFrames, kSr, surround::BL, 0.5f, 1000.0);
        const double flLufs = surround::measure51LoudnessLufs(flBuf.data(), kFrames, kSr);
        const double blLufs = surround::measure51LoudnessLufs(blBuf.data(), kFrames, kSr);
        const double diff = blLufs - flLufs;
        if (std::abs(diff - 1.5) < 0.05) {
            qInfo() << "[wave77] G3 PASS: BL vs FL BS.1770-4 surround weight delta = +"
                    << QString::number(diff, 'f', 3) << "dB";
            ++passed;
        } else {
            qWarning() << "[wave77] G3 fail: diff=" << diff;
        }
    }

    // G4: LFE channel is strictly excluded (0 weight per BS.1770-4)
    {
        const auto lfeBuf = make51Sine(kFrames, kSr, surround::LFE, 1.0f, 80.0);
        const double lufs = surround::measure51LoudnessLufs(lfeBuf.data(), kFrames, kSr);
        if (lufs <= -69.9) {
            qInfo() << "[wave77] G4 PASS: LFE channel excluded per BS.1770-4 (lufs=" << lufs << ")";
            ++passed;
        } else {
            qWarning() << "[wave77] G4 fail: LFE contributed to LUFS:" << lufs;
        }
    }

    // G5: normalize51ToTargetLufs hits broadcast -24.0 LUFS accurately
    {
        auto buf = make51Sine(kFrames, kSr, surround::FC, 0.5f, 1000.0);
        const auto rep = surround::normalize51ToTargetLufs(buf.data(), kFrames, -24.0, kSr, 0.891251f);
        if (std::abs(rep.integratedLufs - (-24.0)) < 0.15 && !rep.limiterEngaged && !rep.meter.clipping) {
            qInfo() << "[wave77] G5 PASS: normalized to broadcast -24.0 LUFS (got="
                    << QString::number(rep.integratedLufs, 'f', 2) << "gainDb="
                    << QString::number(rep.gainAppliedDb, 'f', 2) << ")";
            ++passed;
        } else {
            qWarning() << "[wave77] G5 fail: lufs=" << rep.integratedLufs << "lim=" << rep.limiterEngaged;
        }
    }

    // G6: normalize51ToTargetLufs engages linked limiter when boosting high-crest transient to -10 LUFS
    {
        auto buf = make51Sine(kFrames, kSr, surround::FL, 0.1f, 1000.0); // ~ -23 LUFS
        buf[1000 * surround::kChannelCount + surround::FL] = 0.9f;       // high-crest transient spike
        const auto rep = surround::normalize51ToTargetLufs(buf.data(), kFrames, -10.0, kSr, 0.891251f);
        if (rep.limiterEngaged && rep.meter.peakLinear[surround::FL] <= 0.892) {
            qInfo() << "[wave77] G6 PASS: linked limiter engaged at -1.0 dBTP ceiling (peak="
                    << QString::number(rep.meter.peakLinear[surround::FL], 'f', 4) << ")";
            ++passed;
        } else {
            qWarning() << "[wave77] G6 fail: lim=" << rep.limiterEngaged << "peak=" << rep.meter.peakLinear[surround::FL];
        }
    }

    // G7: Silence is NOT amplified by normalize51ToTargetLufs (noise floor guard)
    {
        std::vector<float> sil(4800 * surround::kChannelCount, 0.0f);
        const auto rep = surround::normalize51ToTargetLufs(sil.data(), 4800, -14.0, kSr);
        if (rep.gainAppliedDb == 0.0 && rep.integratedLufs <= -69.5) {
            qInfo() << "[wave77] G7 PASS: silence noise-floor guard (0 dB applied)";
            ++passed;
        } else {
            qWarning() << "[wave77] G7 fail: gainAppliedDb=" << rep.gainAppliedDb;
        }
    }

    // G8: NaN/Inf sample immunity in LUFS & normalization
    {
        auto buf = make51Sine(4800, kSr, surround::FR, 0.25f, 1000.0);
        buf[0] = std::numeric_limits<float>::quiet_NaN();
        buf[6 + surround::FR] = std::numeric_limits<float>::infinity();
        const auto rep = surround::normalize51ToTargetLufs(buf.data(), 4800, -18.0, kSr);
        if (std::isfinite(rep.integratedLufs) && std::isfinite(rep.gainAppliedDb) && std::isfinite(buf[0])) {
            qInfo() << "[wave77] G8 PASS: NaN/Inf immunity in BS.1770-4 LUFS & normalization";
            ++passed;
        } else {
            qWarning() << "[wave77] G8 fail: non-finite result";
        }
    }

    qInfo() << "=== Wave 77 Summary:" << passed << "/ 8 gates PASS ===";
    return (passed == 8) ? 0 : 1;
}
