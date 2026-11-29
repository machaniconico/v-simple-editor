#pragma once

#include <QJsonObject>
#include <QString>
#include <array>

namespace surround {

// Standard SMPTE / ITU-R BS.775 5.1 channel order
enum Channel : int {
    FL  = 0, // Front Left
    FR  = 1, // Front Right
    FC  = 2, // Front Center
    LFE = 3, // Low Frequency Effects
    BL  = 4, // Back / Surround Left
    BR  = 5, // Back / Surround Right
    kChannelCount = 6
};

struct SurroundPanParams {
    double panX = 0.0;         // -1.0 (Left) .. +1.0 (Right)
    double panY = 1.0;         // -1.0 (Rear) .. +1.0 (Front)
    double centerWeight = 0.0; // 0.0 (phantom L/R) .. 1.0 (discrete FC)
    double lfeSend = 0.0;      // 0.0 .. 1.0
    double divergence = 0.0;   // 0.0 (point) .. 1.0 (diffuse across all 5 mains)

    bool isDefault() const;
    bool operator==(const SurroundPanParams &o) const;
    bool operator!=(const SurroundPanParams &o) const { return !(*this == o); }

    QJsonObject toJson() const;
    static SurroundPanParams fromJson(const QJsonObject &obj);
};

// Constant-power 2D VBAP gains for 5.1ch.
// Guarantees sum(g[i]^2 for i in {FL,FR,FC,BL,BR}) == 1.0 within floating-point tolerance.
std::array<double, kChannelCount> computeVbapGains(const SurroundPanParams &params);

// Pans mono float samples into interleaved 6-channel 5.1 float output (accumulates if add=true).
void panMonoTo51(const float *monoIn, float *interleaved51Out, int numFrames,
                 const SurroundPanParams &params, bool accumulate = false);

// Pans stereo interleaved float samples into interleaved 6-channel 5.1 float output.
void panStereoTo51(const float *stereoIn, float *interleaved51Out, int numFrames,
                   const SurroundPanParams &params, bool accumulate = false);

// Standard ITU-R BS.775 5.1 -> Stereo downmix:
//   L = FL + 0.70710678 * FC + 0.70710678 * BL (+ optional 0.5 * LFE)
//   R = FR + 0.70710678 * FC + 0.70710678 * BR (+ optional 0.5 * LFE)
void downmix51ToStereo(const float *interleaved51In, float *interleavedStereoOut,
                       int numFrames, bool includeLfe = false);

// Writes a valid 6-channel WAVE_FORMAT_EXTENSIBLE (channel mask 0x3F = 5.1) 16-bit PCM WAV file.
bool writeWav51(const QString &wavPath, const float *interleaved51, int numFrames,
                int sampleRate = 48000, QString *errorOut = nullptr);

} // namespace surround
