#pragma once

#include <QString>
#include <array>

namespace spatial714 {

enum Channel714 {
    FL  = 0,
    FR  = 1,
    FC  = 2,
    LFE = 3,
    BL  = 4,
    BR  = 5,
    SL  = 6,
    SR  = 7,
    TFL = 8,
    TFR = 9,
    TBL = 10,
    TBR = 11,
    kChannelCount = 12
};

struct SpatialPan714Params {
    double panX = 0.0;        // -1.0 (Left) .. +1.0 (Right)
    double panY = 1.0;        // -1.0 (Rear) .. +1.0 (Front)
    double elevation = 0.0;   //  0.0 (Ear level) .. 1.0 (Overhead height)
    double centerWeight = 0.0;//  0.0 .. 1.0
    double lfeSend = 0.0;     //  0.0 .. 1.0
};

// Constant-power 3D 7.1.4 panning gains (sum of squared non-LFE gains == 1.0).
std::array<double, kChannelCount> compute714Gains(const SpatialPan714Params &p);

void panMonoTo714(const float *monoIn, float *out714, int numFrames,
                  const SpatialPan714Params &p, bool accumulate = false);

// Energy-conserving downmixes: 7.1.4 -> 5.1ch (6ch) and 7.1.4 -> Stereo (2ch).
void downmix714To51(const float *in714, float *out51, int numFrames);
void downmix714ToStereo(const float *in714, float *outStereo, int numFrames, bool includeLfe = false);

// 12-channel spatial-preserving linked peak limiter (default -1.0 dBTP).
bool applyLinkedLimiter714(float *interleaved714, int numFrames, float ceilingLinear = 0.891251f);

// ITU-R BS.1770-4 / BS.2051-3 7.1.4 K-weighted integrated loudness (LUFS) & normalization.
double measure714LoudnessLufs(const float *interleaved714, int numFrames, int sampleRate = 48000);
double normalize714ToTargetLufs(float *interleaved714, int numFrames,
                                double targetLufs = -24.0,
                                int sampleRate = 48000,
                                float ceilingLinear = 0.891251f);

// Generates ITU-R BS.2076 ADM XML (`axml`) metadata describing the 7.1.4 bed.
QString generateAdmXml714(const QString &programmeName, double durationSec);

// Writes a 12-channel WAVEFORMATEXTENSIBLE WAV with embedded `axml` ADM BWF chunk.
bool writeAdmBwfWav714(const QString &wavPath,
                       const float *interleaved714,
                       int numFrames,
                       int sampleRate = 48000,
                       const QString &programmeName = QStringLiteral("VSimpleEditor_714"),
                       QString *errorOut = nullptr);

} // namespace spatial714
