#include "VoiceIsolationDsp.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <vector>

namespace voiceisodsp {

namespace {

constexpr double kPi = 3.14159265358979323846;

void fftInPlace(std::vector<std::complex<double>> &a, bool inverse)
{
    const size_t n = a.size();
    for (size_t i = 1, j = 0; i < n; ++i) {
        size_t bit = n >> 1;
        for (; j & bit; bit >>= 1)
            j ^= bit;
        j ^= bit;
        if (i < j)
            std::swap(a[i], a[j]);
    }
    for (size_t len = 2; len <= n; len <<= 1) {
        const double ang = 2.0 * kPi / static_cast<double>(len) * (inverse ? 1.0 : -1.0);
        const std::complex<double> wlen(std::cos(ang), std::sin(ang));
        for (size_t i = 0; i < n; i += len) {
            std::complex<double> w(1.0, 0.0);
            for (size_t j = 0; j < len / 2; ++j) {
                const std::complex<double> u = a[i + j];
                const std::complex<double> v = a[i + j + len / 2] * w;
                a[i + j] = u + v;
                a[i + j + len / 2] = u - v;
                w *= wlen;
            }
        }
    }
    if (inverse) {
        for (auto &x : a)
            x /= static_cast<double>(n);
    }
}

double computeRmsDb(const float *buf, int n)
{
    if (!buf || n <= 0)
        return -96.0;
    double sumSq = 0.0;
    for (int i = 0; i < n; ++i) {
        const double v = std::isfinite(buf[i]) ? static_cast<double>(buf[i]) : 0.0;
        sumSq += v * v;
    }
    const double rms = std::sqrt(sumSq / static_cast<double>(n));
    return (rms > 1e-5) ? (20.0 * std::log10(rms)) : -96.0;
}

} // namespace

VoiceIsolationReport isolateVoiceMono(float *samples, int numFrames, int sampleRate,
                                      const VoiceIsolationParams &params)
{
    VoiceIsolationReport rep;
    if (!samples || numFrames <= 0 || sampleRate <= 0)
        return rep;

    // Sanitize NaN/Inf inputs first
    std::vector<float> dry(numFrames, 0.0f);
    for (int i = 0; i < numFrames; ++i) {
        dry[i] = std::isfinite(samples[i]) ? samples[i] : 0.0f;
        samples[i] = dry[i];
    }
    rep.inputRmsDb = computeRmsDb(dry.data(), numFrames);

    const double wet = std::clamp(params.wetMix, 0.0, 1.0);
    const double strength = std::clamp(params.strength, 0.0, 1.0);
    if (wet <= 1e-6 || strength <= 1e-6) {
        rep.outputRmsDb = rep.inputRmsDb;
        double pk = 0.0;
        for (float v : dry) pk = std::max(pk, std::abs(static_cast<double>(v)));
        rep.peakLinear = pk;
        rep.clipped = pk > 1.0;
        return rep;
    }

    constexpr int kN = 1024;
    constexpr int kHop = 256; // 75% overlap
    constexpr int kBins = kN / 2 + 1;

    std::vector<double> win(kN);
    for (int i = 0; i < kN; ++i)
        win[i] = 0.5 * (1.0 - std::cos(2.0 * kPi * static_cast<double>(i) / static_cast<double>(kN)));

    const int paddedLen = numFrames + kN * 2;
    std::vector<double> inBuf(paddedLen, 0.0);
    for (int i = 0; i < numFrames; ++i)
        inBuf[i + kN] = static_cast<double>(dry[i]);

    const int numStftFrames = std::max(1, (paddedLen - kN) / kHop + 1);
    std::vector<std::vector<std::complex<double>>> spectra(numStftFrames, std::vector<std::complex<double>>(kN));
    std::vector<std::vector<double>> magSqPerBin(kBins, std::vector<double>(numStftFrames, 0.0));

    // Pass 1: STFT analysis
    for (int fi = 0; fi < numStftFrames; ++fi) {
        const int off = fi * kHop;
        auto &spec = spectra[fi];
        for (int i = 0; i < kN; ++i)
            spec[i] = std::complex<double>(inBuf[off + i] * win[i], 0.0);
        fftInPlace(spec, false);
        for (int b = 0; b < kBins; ++b)
            magSqPerBin[b][fi] = std::norm(spec[b]);
    }

    // Pass 2: Estimate per-bin stationary noise floor (20th percentile of frame power)
    std::vector<double> noisePow(kBins, 0.0);
    for (int b = 0; b < kBins; ++b) {
        auto sorted = magSqPerBin[b];
        const size_t idx = std::min(sorted.size() - 1, static_cast<size_t>(sorted.size() * 0.20));
        std::nth_element(sorted.begin(), sorted.begin() + static_cast<ptrdiff_t>(idx), sorted.end());
        noisePow[b] = sorted[idx];
    }

    // Pass 3: Spectral Wiener gain + voice-band weighting + overlap-add synthesis
    std::vector<double> outBuf(paddedLen, 0.0);
    std::vector<double> winNorm(paddedLen, 0.0);
    const double overSub = 1.0 + 3.0 * strength; // oversubtraction factor
    const double floorGain = 1.0 - 0.98 * strength;
    const double binHz = static_cast<double>(sampleRate) / static_cast<double>(kN);

    for (int fi = 0; fi < numStftFrames; ++fi) {
        auto spec = spectra[fi];
        for (int b = 0; b < kBins; ++b) {
            const double p = std::norm(spec[b]);
            const double n = noisePow[b];
            double g = 1.0;
            if (p > 1e-18) {
                const double cleanP = std::max(0.0, p - overSub * n);
                g = std::sqrt(cleanP / p);
            } else {
                g = floorGain;
            }
            // Voice band emphasis: attenuate rumble (< lowHz) and hiss (> highHz)
            const double freq = static_cast<double>(b) * binHz;
            if (freq < params.voiceBandLowHz || freq > params.voiceBandHighHz)
                g *= (1.0 - 0.92 * strength);
            g = std::clamp(g, floorGain, 1.0);

            spec[b] *= g;
            if (b > 0 && b < kN / 2)
                spec[kN - b] *= g;
        }
        fftInPlace(spec, true);
        const int off = fi * kHop;
        for (int i = 0; i < kN; ++i) {
            outBuf[off + i] += spec[i].real() * win[i];
            winNorm[off + i] += win[i] * win[i];
        }
    }

    double preClampPeak = 0.0;
    double postClampPeak = 0.0;
    for (int i = 0; i < numFrames; ++i) {
        const double denom = std::max(1e-8, winNorm[i + kN]);
        const double isolated = outBuf[i + kN] / denom;
        double blended = dry[i] * (1.0 - wet) + isolated * wet;
        if (!std::isfinite(blended))
            blended = 0.0;
        preClampPeak = std::max(preClampPeak, std::abs(blended));
        const double clamped = std::clamp(blended, -0.99, 0.99);
        samples[i] = static_cast<float>(clamped);
        postClampPeak = std::max(postClampPeak, std::abs(clamped));
    }

    rep.outputRmsDb = computeRmsDb(samples, numFrames);
    rep.noiseReductionDb = std::max(0.0, rep.inputRmsDb - rep.outputRmsDb);
    rep.peakLinear = postClampPeak;
    rep.clipped = preClampPeak > 1.0;
    return rep;
}

VoiceIsolationReport isolateVoiceStereo(float *interleavedStereo, int numFrames, int sampleRate,
                                        const VoiceIsolationParams &params)
{
    VoiceIsolationReport rep;
    if (!interleavedStereo || numFrames <= 0 || sampleRate <= 0)
        return rep;
    rep.inputRmsDb = computeRmsDb(interleavedStereo, numFrames * 2);
    std::vector<float> left(numFrames), right(numFrames);
    for (int i = 0; i < numFrames; ++i) {
        left[i] = interleavedStereo[i * 2 + 0];
        right[i] = interleavedStereo[i * 2 + 1];
    }
    const auto rL = isolateVoiceMono(left.data(), numFrames, sampleRate, params);
    const auto rR = isolateVoiceMono(right.data(), numFrames, sampleRate, params);
    for (int i = 0; i < numFrames; ++i) {
        interleavedStereo[i * 2 + 0] = left[i];
        interleavedStereo[i * 2 + 1] = right[i];
    }
    rep.outputRmsDb = computeRmsDb(interleavedStereo, numFrames * 2);
    rep.noiseReductionDb = std::max(0.0, rep.inputRmsDb - rep.outputRmsDb);
    rep.peakLinear = std::max(rL.peakLinear, rR.peakLinear);
    rep.clipped = rL.clipped || rR.clipped;
    return rep;
}

} // namespace voiceisodsp
