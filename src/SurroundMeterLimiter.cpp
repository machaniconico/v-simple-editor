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

} // namespace surround
