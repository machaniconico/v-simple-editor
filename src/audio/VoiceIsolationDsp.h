#pragma once

namespace voiceisodsp {

struct VoiceIsolationParams {
    double strength = 0.85;       // 0.0 .. 1.0 noise suppression strength
    double voiceBandLowHz = 85.0; // High-pass voice band cutoff
    double voiceBandHighHz = 7500.0; // Low-pass voice band cutoff
    double wetMix = 1.0;          // 0.0 = dry bypass, 1.0 = full isolated voice
};

struct VoiceIsolationReport {
    double inputRmsDb = -96.0;
    double outputRmsDb = -96.0;
    double noiseReductionDb = 0.0;
    double peakLinear = 0.0;
    bool clipped = false;
};

// STFT (1024-pt Hann, 75% overlap-add) spectral Wiener voice isolator with automatic
// minimum-statistics noise floor tracking, voice-band emphasis, and NaN/Inf safety.
VoiceIsolationReport isolateVoiceMono(float *samples, int numFrames,
                                      int sampleRate = 48000,
                                      const VoiceIsolationParams &params = {});

VoiceIsolationReport isolateVoiceStereo(float *interleavedStereo, int numFrames,
                                        int sampleRate = 48000,
                                        const VoiceIsolationParams &params = {});

} // namespace voiceisodsp
