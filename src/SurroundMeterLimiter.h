#pragma once

#include "SurroundPanner.h"

#include <QString>
#include <QVector>
#include <array>
#include <utility>
#include <vector>

namespace surround {

struct SurroundMeterReading {
    std::array<double, kChannelCount> peakLinear = {0.0, 0.0, 0.0, 0.0, 0.0, 0.0};
    std::array<double, kChannelCount> rmsDb = {-96.0, -96.0, -96.0, -96.0, -96.0, -96.0};
    double maxPeakDb = -96.0;
    bool clipping = false;
};

// Measures per-channel peak linear, RMS dBFS (-96..0), max peak dBFS, and clip flag
// for an interleaved 6-channel 5.1 float buffer. Non-finite samples are safely ignored.
SurroundMeterReading measure51Buffer(const float *interleaved51, int numFrames);

// Pans an interleaved stereo buffer through `params` and returns the resulting 5.1ch meter reading.
SurroundMeterReading previewTrack51Meter(const float *stereoIn, int numFrames,
                                         const SurroundPanParams &params);

// Linked 6-channel peak limiter: scales all 6 channels of an offending frame uniformly
// so the maximum channel magnitude does not exceed `ceilingLinear` (default -0.1 dBFS),
// preserving VBAP spatial balance without hard clipping. Returns true if limiting occurred.
bool applyLinkedLimiter51(float *interleaved51, int numFrames, float ceilingLinear = 0.988553f);

// Mixes multi-track stereo buffers into 5.1ch, applies linked peak limiting, optionally
// returns final meter reading, and writes a standards-compliant 5.1ch WAV file.
bool renderLimitedMultiTrack51Wav(const QString &wavPath,
                                  const QVector<std::pair<int, std::vector<float>>> &trackStereoBuffers,
                                  const SurroundProjectState &state,
                                  int sampleRate = 48000,
                                  float ceilingLinear = 0.988553f,
                                  SurroundMeterReading *meterOut = nullptr,
                                  QString *errorOut = nullptr);

// Wave 77: ITU-R BS.1770-4 5.1ch K-weighted Integrated Loudness (LUFS) & Normalization.
// Channel weights: FL=FR=FC=1.0, BL=BR=1.4125 (+1.5 dB), LFE=0.0 (excluded per spec).
struct Loudness51Report {
    double integratedLufs = -70.0;
    double gainAppliedDb = 0.0;
    bool limiterEngaged = false;
    SurroundMeterReading meter;
};

double measure51LoudnessLufs(const float *interleaved51, int numFrames, int sampleRate = 48000);

Loudness51Report normalize51ToTargetLufs(float *interleaved51, int numFrames,
                                         double targetLufs = -24.0,
                                         int sampleRate = 48000,
                                         float ceilingLinear = 0.891251f /* -1.0 dBTP */);

// Wave 82: Mixes multi-track stereo buffers into 5.1ch, normalizes to target BS.1770-4 LUFS
// with -1.0 dBTP linked peak limiting, optionally returns report, and writes a 5.1ch WAV file.
bool renderNormalizedMultiTrack51Wav(const QString &wavPath,
                                     const QVector<std::pair<int, std::vector<float>>> &trackStereoBuffers,
                                     const SurroundProjectState &state,
                                     double targetLufs = -24.0,
                                     int sampleRate = 48000,
                                     float ceilingLinear = 0.891251f,
                                     Loudness51Report *reportOut = nullptr,
                                     QString *errorOut = nullptr);

} // namespace surround
