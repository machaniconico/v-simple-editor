#include "SurroundMeterLimiter.h"

#include <algorithm>
#include <cmath>

namespace surround {

namespace {

constexpr double kMinDb = -96.0;

double linearToDb(double lin)
{
    if (!std::isfinite(lin) || lin <= 1e-5)
        return kMinDb;
    return std::max(kMinDb, 20.0 * std::log10(lin));
}

} // namespace

SurroundMeterReading measure51Buffer(const float *interleaved51, int numFrames)
{
    SurroundMeterReading r;
    if (!interleaved51 || numFrames <= 0)
        return r;

    std::array<double, kChannelCount> sumSq{};
    double overallPeak = 0.0;

    for (int i = 0; i < numFrames; ++i) {
        const float *frame = interleaved51 + static_cast<size_t>(i) * kChannelCount;
        for (int ch = 0; ch < kChannelCount; ++ch) {
            const double v = static_cast<double>(frame[ch]);
            if (!std::isfinite(v))
                continue;
            const double a = std::abs(v);
            if (a > r.peakLinear[ch])
                r.peakLinear[ch] = a;
            if (a > overallPeak)
                overallPeak = a;
            sumSq[ch] += v * v;
        }
    }

    for (int ch = 0; ch < kChannelCount; ++ch) {
        const double rms = std::sqrt(sumSq[ch] / static_cast<double>(numFrames));
        r.rmsDb[ch] = linearToDb(rms);
    }
    r.maxPeakDb = linearToDb(overallPeak);
    r.clipping = (overallPeak >= 0.9999);
    return r;
}

SurroundMeterReading previewTrack51Meter(const float *stereoIn, int numFrames,
                                         const SurroundPanParams &params)
{
    if (!stereoIn || numFrames <= 0)
        return {};
    std::vector<float> buf51(static_cast<size_t>(numFrames) * kChannelCount, 0.0f);
    panStereoTo51(stereoIn, buf51.data(), numFrames, params, /*accumulate=*/false);
    return measure51Buffer(buf51.data(), numFrames);
}

bool applyLinkedLimiter51(float *interleaved51, int numFrames, float ceilingLinear)
{
    if (!interleaved51 || numFrames <= 0)
        return false;
    const float ceilVal = std::isfinite(ceilingLinear) ? std::clamp(ceilingLinear, 0.01f, 1.0f) : 0.988553f;
    bool limited = false;

    for (int i = 0; i < numFrames; ++i) {
        float *frame = interleaved51 + static_cast<size_t>(i) * kChannelCount;
        float maxAbs = 0.0f;
        for (int ch = 0; ch < kChannelCount; ++ch) {
            if (!std::isfinite(frame[ch])) {
                frame[ch] = 0.0f;
                continue;
            }
            const float a = std::abs(frame[ch]);
            if (a > maxAbs)
                maxAbs = a;
        }
        if (maxAbs > ceilVal) {
            const float scale = ceilVal / maxAbs;
            for (int ch = 0; ch < kChannelCount; ++ch)
                frame[ch] *= scale;
            limited = true;
        }
    }
    return limited;
}

bool renderLimitedMultiTrack51Wav(const QString &wavPath,
                                  const QVector<std::pair<int, std::vector<float>>> &trackStereoBuffers,
                                  const SurroundProjectState &state,
                                  int sampleRate,
                                  float ceilingLinear,
                                  SurroundMeterReading *meterOut,
                                  QString *errorOut)
{
    int maxFrames = 0;
    for (const auto &tb : trackStereoBuffers) {
        const int frames = static_cast<int>(tb.second.size() / 2);
        if (frames > maxFrames)
            maxFrames = frames;
    }
    if (maxFrames <= 0) {
        if (errorOut)
            *errorOut = QStringLiteral("No stereo audio frames to mix into 5.1ch WAV");
        return false;
    }

    std::vector<float> mixed51(static_cast<size_t>(maxFrames) * kChannelCount, 0.0f);
    for (const auto &tb : trackStereoBuffers) {
        const int frames = static_cast<int>(tb.second.size() / 2);
        if (frames <= 0)
            continue;
        const SurroundPanParams p = state.paramsForTrack(tb.first);
        panStereoTo51(tb.second.data(), mixed51.data(), frames, p, /*accumulate=*/true);
    }

    applyLinkedLimiter51(mixed51.data(), maxFrames, ceilingLinear);
    if (meterOut)
        *meterOut = measure51Buffer(mixed51.data(), maxFrames);

    return writeWav51(wavPath, mixed51.data(), maxFrames, sampleRate, errorOut);
}

namespace {

struct BiquadState {
    double z1 = 0.0;
    double z2 = 0.0;
    double process(double x, double b0, double b1, double b2, double a1, double a2)
    {
        const double y = b0 * x + z1;
        z1 = b1 * x - a1 * y + z2;
        z2 = b2 * x - a2 * y;
        return y;
    }
};

} // namespace

double measure51LoudnessLufs(const float *interleaved51, int numFrames, int sampleRate)
{
    (void)sampleRate; // ITU-R BS.1770-4 standard 48 kHz K-weighting coefficients
    if (!interleaved51 || numFrames <= 0)
        return -70.0;

    // Stage 1: Pre-filter (high-shelf, 48 kHz)
    constexpr double s1_b0 =  1.53512485958697;
    constexpr double s1_b1 = -2.69169618940638;
    constexpr double s1_b2 =  1.19839281085285;
    constexpr double s1_a1 = -1.69065929318241;
    constexpr double s1_a2 =  0.73248077421585;

    // Stage 2: RLB high-pass filter (48 kHz)
    constexpr double s2_b0 =  1.0;
    constexpr double s2_b1 = -2.0;
    constexpr double s2_b2 =  1.0;
    constexpr double s2_a1 = -1.99004745483398;
    constexpr double s2_a2 =  0.99007225036621;

    // BS.1770-4 5.1ch weights: FL=FR=FC=1.0, LFE=0.0, BL=BR=10^(+1.5/10) ≈ 1.4125375
    constexpr std::array<double, kChannelCount> kWeights = {
        1.0, 1.0, 1.0, 0.0, 1.412537544622754, 1.412537544622754
    };

    std::array<BiquadState, kChannelCount> st1{};
    std::array<BiquadState, kChannelCount> st2{};
    std::array<double, kChannelCount> sumSq{};

    for (int i = 0; i < numFrames; ++i) {
        const float *frame = interleaved51 + static_cast<size_t>(i) * kChannelCount;
        for (int ch = 0; ch < kChannelCount; ++ch) {
            if (kWeights[ch] <= 0.0)
                continue;
            const double x = std::isfinite(frame[ch]) ? static_cast<double>(frame[ch]) : 0.0;
            const double y1 = st1[ch].process(x, s1_b0, s1_b1, s1_b2, s1_a1, s1_a2);
            const double y2 = st2[ch].process(y1, s2_b0, s2_b1, s2_b2, s2_a1, s2_a2);
            sumSq[ch] += y2 * y2;
        }
    }

    double weightedPower = 0.0;
    for (int ch = 0; ch < kChannelCount; ++ch) {
        if (kWeights[ch] <= 0.0)
            continue;
        weightedPower += kWeights[ch] * (sumSq[ch] / static_cast<double>(numFrames));
    }
    if (!std::isfinite(weightedPower) || weightedPower <= 1e-10)
        return -70.0;

    return std::max(-70.0, -0.691 + 10.0 * std::log10(weightedPower));
}

Loudness51Report normalize51ToTargetLufs(float *interleaved51, int numFrames,
                                         double targetLufs, int sampleRate,
                                         float ceilingLinear)
{
    Loudness51Report rep;
    if (!interleaved51 || numFrames <= 0)
        return rep;

    const double clampedTarget = std::isfinite(targetLufs) ? std::clamp(targetLufs, -50.0, -6.0) : -24.0;
    const double curLufs = measure51LoudnessLufs(interleaved51, numFrames, sampleRate);
    if (curLufs <= -69.5) {
        // Silence: do not amplify noise floor
        rep.integratedLufs = curLufs;
        rep.meter = measure51Buffer(interleaved51, numFrames);
        return rep;
    }

    const double gainDb = std::clamp(clampedTarget - curLufs, -36.0, 36.0);
    const float gainLin = static_cast<float>(std::pow(10.0, gainDb / 20.0));
    const size_t total = static_cast<size_t>(numFrames) * kChannelCount;
    for (size_t i = 0; i < total; ++i) {
        interleaved51[i] = std::isfinite(interleaved51[i]) ? (interleaved51[i] * gainLin) : 0.0f;
    }

    rep.gainAppliedDb = gainDb;
    rep.limiterEngaged = applyLinkedLimiter51(interleaved51, numFrames, ceilingLinear);
    rep.integratedLufs = measure51LoudnessLufs(interleaved51, numFrames, sampleRate);
    rep.meter = measure51Buffer(interleaved51, numFrames);
    return rep;
}

bool renderNormalizedMultiTrack51Wav(const QString &wavPath,
                                     const QVector<std::pair<int, std::vector<float>>> &trackStereoBuffers,
                                     const SurroundProjectState &state,
                                     double targetLufs,
                                     int sampleRate,
                                     float ceilingLinear,
                                     Loudness51Report *reportOut,
                                     QString *errorOut)
{
    int maxFrames = 0;
    for (const auto &tb : trackStereoBuffers) {
        const int frames = static_cast<int>(tb.second.size() / 2);
        if (frames > maxFrames)
            maxFrames = frames;
    }
    if (maxFrames <= 0) {
        if (errorOut)
            *errorOut = QStringLiteral("No stereo audio frames to mix into 5.1ch WAV");
        return false;
    }

    std::vector<float> mixed51(static_cast<size_t>(maxFrames) * kChannelCount, 0.0f);
    for (const auto &tb : trackStereoBuffers) {
        const int frames = static_cast<int>(tb.second.size() / 2);
        if (frames <= 0)
            continue;
        const SurroundPanParams p = state.paramsForTrack(tb.first);
        panStereoTo51(tb.second.data(), mixed51.data(), frames, p, /*accumulate=*/true);
    }

    const Loudness51Report rep = normalize51ToTargetLufs(
        mixed51.data(), maxFrames, targetLufs, sampleRate, ceilingLinear);
    if (reportOut)
        *reportOut = rep;

    return writeWav51(wavPath, mixed51.data(), maxFrames, sampleRate, errorOut);
}

} // namespace surround
