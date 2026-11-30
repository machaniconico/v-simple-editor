#pragma once

#include <QJsonObject>
#include <QMap>
#include <QString>
#include <QVector>
#include <array>
#include <utility>
#include <vector>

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

// Wave 52: Per-track 5.1ch surround project state (sparse JSON persistence).
struct SurroundProjectState {
    QMap<int, SurroundPanParams> trackParams;
    bool includeLfeInDownmix = false;
    bool exportSurround51 = false;

    bool isDefault() const;
    bool operator==(const SurroundProjectState &o) const;
    bool operator!=(const SurroundProjectState &o) const { return !(*this == o); }

    SurroundPanParams paramsForTrack(int trackIdx) const;
    void setTrackParams(int trackIdx, const SurroundPanParams &params);

    QJsonObject toJson() const;
    static SurroundProjectState fromJson(const QJsonObject &obj);
};

// Equivalent stereo downmix gains (L, R) for real-time BS.775 monitoring.
// Strict (1.0, 1.0) no-op when `params.isDefault()`.
std::pair<double, double> computeStereoDownmixGains(const SurroundPanParams &params,
                                                    bool includeLfe = false);

// Mixes multiple interleaved-stereo track buffers into a single 6-channel 5.1 WAV
// using per-track SurroundPanParams from `state`.
bool renderMultiTrack51Wav(const QString &wavPath,
                           const QVector<std::pair<int, std::vector<float>>> &trackStereoBuffers,
                           const SurroundProjectState &state,
                           int sampleRate = 48000,
                           QString *errorOut = nullptr);

} // namespace surround
