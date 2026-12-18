#include "AudioRestoration.h"
#include "SpectralEngine.h"
#include "libavcore/Decode.h"

#include <QDataStream>
#include <QFileInfo>
#include <QSaveFile>
#include <QtEndian>

#include <algorithm>
#include <array>
#include <complex>
#include <cmath>
#include <limits>
#include <new>
#include <utility>
#include <vector>

extern "C" {
#include <libswresample/swresample.h>
}

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

namespace audiorestore {

// ---------------------------------------------------------------------------
// deClick — single-sample spike removal
// ---------------------------------------------------------------------------
//
// For an interior sample s[i], the linear prediction from its neighbours is
// p = 0.5 * (s[i-1] + s[i+1]). A genuine click is a single-sample outlier:
//   1. |s[i] - p| exceeds the absolute `threshold`, AND
//   2. the deviation is large *relative* to the local neighbour spread, so
//      we do not flag legitimate fast transients where the neighbours are
//      themselves large.
//
// Detected clicks are replaced with the linear interpolation p. We detect on
// the original buffer and write into a copy so a click cannot influence the
// detection of an adjacent sample.
// ---------------------------------------------------------------------------
void deClick(QVector<float> &samples, int sampleRate, double threshold)
{
    Q_UNUSED(sampleRate);
    const int n = samples.size();
    if (n < 3 || threshold <= 0.0)
        return;

    QVector<float> out = samples; // detect on `samples`, write to `out`

    for (int i = 1; i < n - 1; ++i) {
        const double prev = static_cast<double>(samples[i - 1]);
        const double cur  = static_cast<double>(samples[i]);
        const double next = static_cast<double>(samples[i + 1]);

        const double pred = 0.5 * (prev + next);
        const double dev  = std::fabs(cur - pred);

        // Local neighbour magnitude — how big a jump the signal "should"
        // legitimately be making around this sample.
        const double neighbourLevel =
            std::fabs(next - prev) + std::fabs(prev) * 0.05 + 1e-6;

        // Click iff the deviation clears the absolute threshold AND is large
        // compared to the legitimate local activity (factor 3.0).
        if (dev > threshold && dev > 3.0 * neighbourLevel) {
            out[i] = static_cast<float>(pred);
        }
    }

    samples = out;
}

// ---------------------------------------------------------------------------
// Biquad direct-form-I helper (RBJ cookbook notch)
// ---------------------------------------------------------------------------
//
// w0    = 2*pi*f0/Fs
// alpha = sin(w0) / (2*Q)
//
//   b0 =  1            b1 = -2*cos(w0)        b2 =  1
//   a0 =  1 + alpha    a1 = -2*cos(w0)        a2 =  1 - alpha
//
// All coefficients normalised by a0, applied in place as direct-form-I:
//
//   y[n] = b0*x[n] + b1*x[n-1] + b2*x[n-2] - a1*y[n-1] - a2*y[n-2]
// ---------------------------------------------------------------------------
namespace {

void applyNotch(QVector<float> &s, double f0, double fs, double Q)
{
    if (f0 <= 0.0 || fs <= 0.0 || f0 >= 0.5 * fs)
        return; // at/above Nyquist — nothing sensible to notch

    const double w0     = 2.0 * M_PI * f0 / fs;
    const double cosw0  = std::cos(w0);
    const double sinw0  = std::sin(w0);
    const double alpha  = sinw0 / (2.0 * Q);

    const double b0 = 1.0;
    const double b1 = -2.0 * cosw0;
    const double b2 = 1.0;
    const double a0 = 1.0 + alpha;
    const double a1 = -2.0 * cosw0;
    const double a2 = 1.0 - alpha;

    // Normalise by a0.
    const double nb0 = b0 / a0;
    const double nb1 = b1 / a0;
    const double nb2 = b2 / a0;
    const double na1 = a1 / a0;
    const double na2 = a2 / a0;

    double x1 = 0.0, x2 = 0.0; // x[n-1], x[n-2]
    double y1 = 0.0, y2 = 0.0; // y[n-1], y[n-2]

    const int n = s.size();
    for (int i = 0; i < n; ++i) {
        const double x0 = static_cast<double>(s[i]);
        const double y0 = nb0 * x0 + nb1 * x1 + nb2 * x2
                          - na1 * y1 - na2 * y2;

        s[i] = static_cast<float>(y0);

        x2 = x1; x1 = x0;
        y2 = y1; y1 = y0;
    }
}

} // anonymous namespace

// ---------------------------------------------------------------------------
// deHum — cascade of narrow notch filters at f, 2f, ... harmonics*f
// ---------------------------------------------------------------------------
void deHum(QVector<float> &samples, int sampleRate, double baseHz, int harmonics)
{
    if (samples.isEmpty() || sampleRate <= 0 || baseHz <= 0.0 || harmonics < 1)
        return;

    const double Q  = 30.0; // narrow notch per spec
    const double fs = static_cast<double>(sampleRate);

    for (int h = 1; h <= harmonics; ++h) {
        const double f0 = baseHz * static_cast<double>(h);
        if (f0 >= 0.5 * fs)
            break; // remaining harmonics are above Nyquist
        applyNotch(samples, f0, fs, Q);
    }
}

// ---------------------------------------------------------------------------
// spectralNoiseGate — block-wise RMS noise gate
// ---------------------------------------------------------------------------
//
// SIMPLIFICATION (documented): operates on consecutive non-overlapping
// 1024-sample rectangular blocks. For each block we compute RMS, convert to
// dBFS, and if it falls below `thresholdDb` we scale the whole block by 0.1
// (a soft -20 dB attenuation rather than a hard mute). No overlap-add and no
// inter-block crossfade — adequate for the restoration use-case and matches
// the story's "simple block is fine; document the simplification" allowance.
// ---------------------------------------------------------------------------
void spectralNoiseGate(QVector<float> &samples, int sampleRate, double thresholdDb)
{
    Q_UNUSED(sampleRate);
    const int n = samples.size();
    if (n == 0)
        return;

    const int    kWindow   = 1024;
    const float  kSoftGain = 0.1f;   // ~ -20 dBFS soft attenuation

    for (int start = 0; start < n; start += kWindow) {
        const int end = qMin(start + kWindow, n);
        const int len = end - start;
        if (len <= 0)
            break;

        double sumSq = 0.0;
        for (int i = start; i < end; ++i) {
            const double v = static_cast<double>(samples[i]);
            sumSq += v * v;
        }

        const double rms = std::sqrt(sumSq / static_cast<double>(len));

        // dBFS relative to full-scale 1.0; guard against log10(0).
        const double rmsDb = (rms > 1e-12)
            ? 20.0 * std::log10(rms)
            : -200.0;

        if (rmsDb < thresholdDb) {
            for (int i = start; i < end; ++i)
                samples[i] *= kSoftGain;
        }
    }
}

// ---------------------------------------------------------------------------
// spectralSubtraction — overlap-add STFT spectral subtraction
// ---------------------------------------------------------------------------
void spectralSubtraction(QVector<float> &samples, int sampleRate, double strength)
{
    const int n = samples.size();
    const int kFftSize = 1024;
    const int kHopSize = 256;
    if (n < kFftSize || sampleRate <= 0 || strength <= 0.0)
        return;

    const double amount = std::max(0.0, std::min(2.0, strength));
    if (amount <= 0.0)
        return;

    std::vector<double> input;
    input.reserve(static_cast<size_t>(n));
    for (float s : samples)
        input.push_back(std::isfinite(s) ? static_cast<double>(s) : 0.0);

    spectral::Stft spectrum = spectral::stft(input, sampleRate, kFftSize, kHopSize);
    if (spectrum.fftSize != kFftSize || spectrum.hopSize <= 0 || spectrum.frames.empty())
        return;

    const int positiveBins = (kFftSize / 2) + 1;
    std::vector<double> noiseMag(static_cast<size_t>(positiveBins), 0.0);
    std::vector<double> mags;
    mags.reserve(spectrum.frames.size());

    for (int k = 0; k < positiveBins; ++k) {
        mags.clear();
        for (const auto &frame : spectrum.frames) {
            if (static_cast<int>(frame.size()) == kFftSize)
                mags.push_back(std::abs(frame[static_cast<size_t>(k)]));
        }
        if (mags.empty())
            continue;

        std::sort(mags.begin(), mags.end());
        const size_t idx = std::min(mags.size() - 1,
                                    static_cast<size_t>(mags.size() * 0.20));
        noiseMag[static_cast<size_t>(k)] = mags[idx];
    }

    const double spectralFloor = 0.08;
    for (auto &frame : spectrum.frames) {
        if (static_cast<int>(frame.size()) != kFftSize)
            continue;

        for (int k = 0; k < positiveBins; ++k) {
            const size_t bin = static_cast<size_t>(k);
            const double mag = std::abs(frame[bin]);
            if (mag <= 1e-20) {
                frame[bin] = std::complex<double>(0.0, 0.0);
                if (k > 0 && k < kFftSize / 2)
                    frame[static_cast<size_t>(kFftSize - k)] = std::complex<double>(0.0, 0.0);
                continue;
            }

            const double reduced = std::max(mag - amount * noiseMag[bin],
                                            spectralFloor * mag);
            const double gain = reduced / mag;
            frame[bin] *= gain;

            if (k > 0 && k < kFftSize / 2) {
                const size_t mirror = static_cast<size_t>(kFftSize - k);
                frame[mirror] *= gain;
            }
        }
    }

    const std::vector<double> restored = spectral::istft(spectrum, n);
    if (static_cast<int>(restored.size()) != n)
        return;

    for (int i = 0; i < n; ++i) {
        double v = restored[static_cast<size_t>(i)];
        if (!std::isfinite(v))
            v = 0.0;
        v = std::max(-1.0, std::min(1.0, v));
        samples[i] = static_cast<float>(v);
    }
}

// ---------------------------------------------------------------------------
// processAll — conditional 3-stage pipeline
// ---------------------------------------------------------------------------
QVector<float> processAll(const QVector<float> &in, int sampleRate, const RestoreConfig &cfg)
{
    QVector<float> out = in; // copy; never mutate caller's buffer

    // Sanitize non-finite input: a single NaN/Inf would otherwise propagate
    // through the deHum biquad feedback and corrupt every subsequent sample.
    for (float &s : out) {
        if (!std::isfinite(s))
            s = 0.0f;
    }

    if (cfg.doDeclick)
        deClick(out, sampleRate, cfg.declickThreshold);

    if (cfg.doDehum)
        deHum(out, sampleRate, cfg.dehumFreq, cfg.dehumHarmonics);

    if (cfg.doNoiseGate)
        spectralSubtraction(out, sampleRate, cfg.noiseReductionStrength);

    return out;
}

namespace {

constexpr int kMaxChannels = 32;
constexpr int kMaxSamples = 32 * 1024 * 1024;
// Spectral subtraction holds the full, overlapping complex STFT of one channel.
constexpr int kMaxSpectralFrames = 4 * 1024 * 1024;

struct DecodedAudio {
    QVector<QVector<float>> planes;
    int sampleRate = 0;
    quint32 channelMask = 0;
};

struct SwrGuard {
    SwrContext *ctx = nullptr;
    ~SwrGuard() { swr_free(&ctx); }
};

struct ChannelLayoutGuard {
    AVChannelLayout layout{};
    ~ChannelLayoutGuard() { av_channel_layout_uninit(&layout); }
};

bool fail(QString *error, const QString &message)
{
    if (error)
        *error = message;
    return false;
}

QString avErrorString(int code)
{
    char message[AV_ERROR_MAX_STRING_SIZE]{};
    return av_strerror(code, message, sizeof(message)) == 0
        ? QString::fromUtf8(message) : QString::number(code);
}

bool appendFloatPlanes(SwrContext *swr, const AVFrame *frame, int frameLimit,
                       QVector<QVector<float>> &planes, QString *error)
{
    const int oldFrames = static_cast<int>(planes.front().size());
    const int inputFrames = frame ? frame->nb_samples : 0;
    const auto exceedsLimit = [=] {
        return fail(error, QStringLiteral("Audio exceeds the limit of %1 frames per channel. Choose a shorter clip.")
                               .arg(frameLimit));
    };
    if (inputFrames < 0 || inputFrames > frameLimit - oldFrames)
        return exceedsLimit();
    const int capacity = swr_get_out_samples(swr, inputFrames);
    if (capacity < 0)
        return fail(error, QStringLiteral("Cannot size decoded audio: %1")
                               .arg(avErrorString(capacity)));
    if (capacity > frameLimit - oldFrames)
        return exceedsLimit();

    std::array<uint8_t *, kMaxChannels> output{};
    std::array<const uint8_t *, kMaxChannels> input{};
    for (int ch = 0; ch < planes.size(); ++ch) {
        planes[ch].resize(oldFrames + capacity);
        output[ch] = reinterpret_cast<uint8_t *>(planes[ch].data() + oldFrames);
    }
    if (frame) {
        const int inputPlanes = av_sample_fmt_is_planar(static_cast<AVSampleFormat>(frame->format))
            ? static_cast<int>(planes.size()) : 1;
        for (int ch = 0; ch < inputPlanes; ++ch)
            input[ch] = frame->extended_data[ch];
    }

    const int converted = swr_convert(swr, output.data(), capacity,
                                      frame ? input.data() : nullptr, inputFrames);
    if (converted < 0)
        return fail(error, QStringLiteral("Cannot convert decoded audio: %1")
                               .arg(avErrorString(converted)));
    for (auto &plane : planes)
        plane.resize(oldFrames + converted);
    return true;
}

bool decodeAudio(const QString &path, bool useSpectralReduction,
                 DecodedAudio &audio, QString *error)
{
    libavcore::MediaDecoder decoder;
    libavcore::DecodeOptions options;
    options.audioOnly = true;
    if (auto openError = decoder.open(path.toUtf8().constData(), options))
        return fail(error, QString::fromStdString(*openError));

    const AVFrame *frame = nullptr;
    do {
        frame = decoder.nextAudioFrame();
    } while (frame && frame->nb_samples == 0);
    if (!frame) {
        return fail(error, decoder.readFailed() || decoder.audioFailed()
            ? QStringLiteral("Could not decode the input audio stream.")
            : QStringLiteral("The input audio stream contains no samples."));
    }

    const int channels = frame->ch_layout.nb_channels;
    const int sampleRate = frame->sample_rate;
    if (channels <= 0 || channels > kMaxChannels)
        return fail(error, QStringLiteral("Audio must have between 1 and %1 channels.")
                               .arg(kMaxChannels));
    if (sampleRate <= 0 || quint64(sampleRate) * channels * 2 > std::numeric_limits<quint32>::max())
        return fail(error, QStringLiteral("The input sample rate is invalid for PCM WAV."));

    const auto format = static_cast<AVSampleFormat>(frame->format);
    ChannelLayoutGuard sourceLayout;
    ChannelLayoutGuard swrLayout;
    if (av_channel_layout_copy(&sourceLayout.layout, &frame->ch_layout) < 0)
        return fail(error, QStringLiteral("Could not copy the input channel layout."));
    // Keep native speaker order for WAV. Using identical layouts in swr
    // converts the sample format without remapping channels.
    const quint64 wavSpeakerBits = 0x3ffff;
    if (sourceLayout.layout.order == AV_CHANNEL_ORDER_NATIVE
        && !(sourceLayout.layout.u.mask & ~wavSpeakerBits)) {
        audio.channelMask = static_cast<quint32>(sourceLayout.layout.u.mask);
    }
    av_channel_layout_default(&swrLayout.layout, channels);

    SwrGuard swr;
    int rc = swr_alloc_set_opts2(&swr.ctx, &swrLayout.layout, AV_SAMPLE_FMT_FLTP,
                                 sampleRate, &swrLayout.layout, format, sampleRate, 0, nullptr);
    if (rc >= 0)
        rc = swr_init(swr.ctx);
    if (rc < 0)
        return fail(error, QStringLiteral("Cannot initialize audio conversion: %1")
                               .arg(avErrorString(rc)));

    audio.sampleRate = sampleRate;
    audio.planes.resize(channels);
    int frameLimit = kMaxSamples / channels;
    if (useSpectralReduction)
        frameLimit = std::min(frameLimit, kMaxSpectralFrames);

    do {
        if (frame->nb_samples == 0)
            continue;
        if (frame->sample_rate != sampleRate || frame->format != format
            || av_channel_layout_compare(&sourceLayout.layout, &frame->ch_layout) != 0) {
            return fail(error, QStringLiteral("The input audio format changes within the stream."));
        }
        if (!appendFloatPlanes(swr.ctx, frame, frameLimit, audio.planes, error))
            return false;
    } while ((frame = decoder.nextAudioFrame()));

    if (decoder.readFailed() || decoder.audioFailed())
        return fail(error, QStringLiteral("Could not finish decoding the input audio stream."));
    while (swr_get_delay(swr.ctx, sampleRate) > 0) {
        const auto before = audio.planes.front().size();
        if (!appendFloatPlanes(swr.ctx, nullptr, frameLimit, audio.planes, error))
            return false;
        if (audio.planes.front().size() == before)
            break;
    }
    if (audio.planes.front().isEmpty())
        return fail(error, QStringLiteral("The input audio stream contains no samples."));
    return true;
}

bool writeRestoredWav(const QString &path, const DecodedAudio &audio,
                      double &sumSquares, QString *error)
{
    QSaveFile file(path);
    file.setDirectWriteFallback(false);
    if (!file.open(QIODevice::WriteOnly))
        return fail(error, QStringLiteral("Cannot open WAV output: %1").arg(file.errorString()));

    const int channels = static_cast<int>(audio.planes.size());
    const int frames = static_cast<int>(audio.planes.front().size());
    const bool extensible = channels > 2
        || (audio.channelMask != 0 && audio.channelMask != (channels == 1 ? 4u : 3u));
    const quint32 fmtBytes = extensible ? 40 : 16;
    const quint32 dataBytes = frames * channels * 2; // Bounded by kMaxSamples.
    const quint16 blockAlign = channels * 2;

    QDataStream header(&file);
    header.setByteOrder(QDataStream::LittleEndian);
    header.writeRawData("RIFF", 4);
    header << quint32(20 + fmtBytes + dataBytes);
    header.writeRawData("WAVEfmt ", 8);
    header << fmtBytes << quint16(extensible ? 0xfffe : 1) << quint16(channels)
           << quint32(audio.sampleRate) << quint32(quint64(audio.sampleRate) * blockAlign)
           << blockAlign << quint16(16);
    if (extensible) {
        const QByteArray pcmGuid = QByteArray::fromHex("0100000000001000800000aa00389b71");
        header << quint16(22) << quint16(16) << audio.channelMask;
        header.writeRawData(pcmGuid.constData(), pcmGuid.size());
    }
    header.writeRawData("data", 4);
    header << dataBytes;
    if (header.status() != QDataStream::Ok)
        return fail(error, QStringLiteral("Cannot write WAV header: %1").arg(file.errorString()));

    constexpr int blockFrames = 1024;
    QByteArray block(blockFrames * blockAlign, '\0');
    for (int start = 0; start < frames; start += blockFrames) {
        const int count = std::min(blockFrames, frames - start);
        char *dest = block.data();
        for (int i = start; i < start + count; ++i) {
            for (const auto &plane : audio.planes) {
                const double sample = plane[i];
                if (!std::isfinite(sample))
                    return fail(error, QStringLiteral("Restoration produced a non-finite sample."));
                const qint16 pcm = static_cast<qint16>(std::lround(
                    std::clamp(sample, -1.0, 32767.0 / 32768.0) * 32768.0));
                qToLittleEndian(pcm, dest);
                dest += sizeof(pcm);
                const double normalized = pcm / 32768.0;
                sumSquares += normalized * normalized;
            }
        }
        const qint64 bytes = count * blockAlign;
        if (file.write(block.constData(), bytes) != bytes)
            return fail(error, QStringLiteral("Cannot write WAV samples: %1").arg(file.errorString()));
    }
    if (!file.commit())
        return fail(error, QStringLiteral("Cannot save WAV output: %1").arg(file.errorString()));
    return true;
}

} // namespace

bool processFile(const QString &inputPath, const QString &outputPath,
                 const RestoreConfig &cfg, FileRestoreReport *report, QString *error)
try {
    if (report)
        *report = {};
    if (error)
        error->clear();
    if (inputPath.isEmpty())
        return fail(error, QStringLiteral("Select an input audio or video file."));
    if (outputPath.isEmpty())
        return fail(error, QStringLiteral("Choose a WAV output path."));

    const QFileInfo input(inputPath);
    if (!input.isFile())
        return fail(error, QStringLiteral("Input file does not exist or is not a regular file."));
    if (input.size() == 0)
        return fail(error, QStringLiteral("The input file is empty."));

    DecodedAudio audio;
    if (!decodeAudio(input.absoluteFilePath(), cfg.doNoiseGate && cfg.noiseReductionStrength > 0,
                     audio, error))
        return false;
    // The decoder is closed before QSaveFile opens, including for in-place replacement.
    double beforeSquares = 0.0;
    for (auto &plane : audio.planes) {
        for (double sample : std::as_const(plane)) {
            if (!std::isfinite(sample))
                return fail(error, QStringLiteral("The input contains a non-finite sample."));
            beforeSquares += sample * sample;
        }
        plane = processAll(plane, audio.sampleRate, cfg);
    }

    double afterSquares = 0.0;
    if (!writeRestoredWav(QFileInfo(outputPath).absoluteFilePath(), audio, afterSquares, error))
        return false;

    if (report) {
        report->sampleRate = audio.sampleRate;
        report->channels = static_cast<int>(audio.planes.size());
        report->frames = static_cast<int>(audio.planes.front().size());
        const double count = double(report->channels) * report->frames;
        report->beforeRms = std::sqrt(beforeSquares / count);
        report->afterRms = std::sqrt(afterSquares / count);
    }
    return true;
} catch (const std::bad_alloc &) {
    return fail(error, QStringLiteral("Insufficient memory to restore this audio file."));
}

} // namespace audiorestore
