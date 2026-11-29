#include "SelftestRegistry.h"
#include "../AudioExportMix.h"
#include "../AudioMixer.h"
#include "../SpeedRampData.h"
#include "../Timeline.h"
#include "../libavcore/AudioExtract.h"

#include <QFile>
#include <QTemporaryDir>
#include <QtEndian>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iostream>
#include <vector>

namespace {
constexpr double kPi = 3.14159265358979323846;
constexpr int kSr = 48000;

bool readAnyWavStereo(const QString &path, std::vector<float> &out)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return false;
    const QByteArray bytes = f.readAll();
    if (bytes.size() < 44 || std::memcmp(bytes.constData(), "RIFF", 4) != 0) return false;
    int pos = 12;
    quint16 audioFmt = 0, channels = 0, bits = 0;
    const char *dataPtr = nullptr;
    int dataLen = 0;
    while (pos + 8 <= bytes.size()) {
        const char *hdr = bytes.constData() + pos;
        const quint32 sz = qFromLittleEndian<quint32>(reinterpret_cast<const uchar *>(hdr + 4));
        pos += 8;
        if (pos + static_cast<int>(sz) > bytes.size()) break;
        if (std::memcmp(hdr, "fmt ", 4) == 0 && sz >= 16) {
            audioFmt = qFromLittleEndian<quint16>(reinterpret_cast<const uchar *>(bytes.constData() + pos));
            channels = qFromLittleEndian<quint16>(reinterpret_cast<const uchar *>(bytes.constData() + pos + 2));
            bits     = qFromLittleEndian<quint16>(reinterpret_cast<const uchar *>(bytes.constData() + pos + 14));
        } else if (std::memcmp(hdr, "data", 4) == 0) {
            dataPtr = bytes.constData() + pos;
            dataLen = static_cast<int>(sz);
            break;
        }
        pos += static_cast<int>(sz) + (sz & 1u);
    }
    if (!dataPtr || dataLen <= 0 || channels != 2) return false;
    if (audioFmt == 1 && bits == 16) {
        const size_t n = static_cast<size_t>(dataLen) / 2;
        out.resize(n);
        for (size_t i = 0; i < n; ++i) {
            const qint16 v = qFromLittleEndian<qint16>(reinterpret_cast<const uchar *>(dataPtr + i * 2));
            out[i] = static_cast<float>(v) / 32768.0f;
        }
        return true;
    }
    if (audioFmt == 3 && bits == 32) {
        const size_t n = static_cast<size_t>(dataLen) / 4;
        out.resize(n);
        std::memcpy(out.data(), dataPtr, n * sizeof(float));
        return true;
    }
    return false;
}

std::vector<float> makeSineStereo(double freqHz, double durSec, double amp = 0.5)
{
    const size_t frames = static_cast<size_t>(std::llround(durSec * kSr));
    std::vector<float> buf(frames * 2, 0.0f);
    for (size_t i = 0; i < frames; ++i) {
        const float v = static_cast<float>(amp * std::sin(2.0 * kPi * freqHz * static_cast<double>(i) / kSr));
        buf[i * 2] = v;
        buf[i * 2 + 1] = v;
    }
    return buf;
}

// Estimate dominant frequency in [startSec, endSec] via zero-crossing rate (left channel).
double estimateFreqHz(const std::vector<float> &stereo, double startSec, double endSec)
{
    const size_t total = stereo.size() / 2;
    const size_t i0 = std::min(total, static_cast<size_t>(std::max(0.0, startSec * kSr)));
    const size_t i1 = std::min(total, static_cast<size_t>(std::max(0.0, endSec * kSr)));
    if (i1 <= i0 + 4) return 0.0;
    int crossings = 0;
    for (size_t i = i0 + 1; i < i1; ++i) {
        const float a = stereo[(i - 1) * 2];
        const float b = stereo[i * 2];
        if ((a <= 0.0f && b > 0.0f) || (a >= 0.0f && b < 0.0f))
            ++crossings;
    }
    const double spanSec = static_cast<double>(i1 - i0) / kSr;
    return (0.5 * static_cast<double>(crossings)) / spanSec;
}

double findPeakTimeSec(const std::vector<float> &stereo, double startSec, double endSec)
{
    const size_t total = stereo.size() / 2;
    const size_t i0 = std::min(total, static_cast<size_t>(std::max(0.0, startSec * kSr)));
    const size_t i1 = std::min(total, static_cast<size_t>(std::max(0.0, endSec * kSr)));
    size_t best = i0;
    float bestAbs = -1.0f;
    for (size_t i = i0; i < i1; ++i) {
        const float v = std::abs(stereo[i * 2]);
        if (v > bestAbs) {
            bestAbs = v;
            best = i;
        }
    }
    return static_cast<double>(best) / kSr;
}
} // namespace

int runSpeedRampAudioSelftest()
{
    int passed = 0;
    int failed = 0;
    auto check = [&](const char *gate, bool ok, const QString &detail) {
        if (ok) {
            ++passed;
            std::cout << "PASS " << gate << " " << detail.toStdString() << "\n";
        } else {
            ++failed;
            std::cerr << "FAIL " << gate << " " << detail.toStdString() << "\n";
        }
    };

    // G1: Identity ramp (1.0x) reproduces 440 Hz sine with RMS error < -60 dB.
    {
        const auto src = makeSineStereo(440.0, 1.0);
        std::vector<float> out;
        const bool okCall = audioexport::resampleVariableSpeedRamp(
            src, kSr, 2, 1.0, speedramp::SpeedRamp::identity(), 1.0, out);
        double errSq = 0.0, refSq = 0.0;
        // Skip final 5 ms (end taper window)
        const size_t checkFrames = (out.size() / 2) - 300;
        for (size_t i = 0; i < checkFrames; ++i) {
            const double d = static_cast<double>(out[i * 2]) - static_cast<double>(src[i * 2]);
            errSq += d * d;
            refSq += static_cast<double>(src[i * 2]) * static_cast<double>(src[i * 2]);
        }
        const double errDb = 10.0 * std::log10(std::max(errSq, 1e-18) / std::max(refSq, 1e-18));
        check("G1", okCall && errDb < -60.0, QStringLiteral("identityErrDb=%1").arg(errDb, 0, 'f', 2));
    }

    // G2: Constant 2.0x ramp doubles 440 Hz -> 880 Hz and moves 0.5s click to 0.25s.
    {
        auto src = makeSineStereo(440.0, 2.0, 0.2);
        // Put a sharp 1.0 amplitude impulse at 0.500 s
        const size_t clickFrame = static_cast<size_t>(0.5 * kSr);
        src[clickFrame * 2] = 1.0f;
        src[clickFrame * 2 + 1] = 1.0f;
        speedramp::SpeedRamp r;
        r.keyframes = {{0, 2.0}};
        std::vector<float> out;
        const bool okCall = audioexport::resampleVariableSpeedRamp(src, kSr, 2, 1.0, r, 1.0, out);
        const double clickT = findPeakTimeSec(out, 0.1, 0.4);
        const double freq = estimateFreqHz(out, 0.4, 0.9);
        const bool ok = okCall && std::abs(clickT - 0.25) < 0.002 && std::abs(freq - 880.0) < 10.0;
        check("G2", ok, QStringLiteral("clickT=%1 freq=%2").arg(clickT, 0, 'f', 4).arg(freq, 0, 'f', 1));
    }

    // G3: Linear acceleration ramp (0.5x -> 2.5x over 2.0s): S(t) = 0.5*t + 0.5*t^2.
    // Source click at S = 1.0s => 0.5*t^2 + 0.5*t - 1 = 0 => t = 1.000s exactly!
    {
        std::vector<float> src(static_cast<size_t>(3.5 * kSr) * 2, 0.0f);
        const size_t clickFrame = static_cast<size_t>(1.0 * kSr);
        src[clickFrame * 2] = 0.9f;
        src[clickFrame * 2 + 1] = 0.9f;
        speedramp::SpeedRamp r;
        r.keyframes = {{0, 0.5}, {2000000, 2.5}};
        std::vector<float> out;
        const bool okCall = audioexport::resampleVariableSpeedRamp(src, kSr, 2, 1.0, r, 2.0, out);
        const double clickT = findPeakTimeSec(out, 0.5, 1.5);
        check("G3", okCall && std::abs(clickT - 1.0) < 0.002,
              QStringLiteral("accelClickT=%1 (expect 1.000)").arg(clickT, 0, 'f', 4));
    }

    // G4: Linear deceleration ramp (2.0x -> 0.5x over 2.0s) drops pitch monotonically.
    {
        const auto src = makeSineStereo(440.0, 4.0, 0.5);
        speedramp::SpeedRamp r;
        r.keyframes = {{0, 2.0}, {2000000, 0.5}};
        std::vector<float> out;
        const bool okCall = audioexport::resampleVariableSpeedRamp(src, kSr, 2, 1.0, r, 2.0, out);
        const double fEarly = estimateFreqHz(out, 0.05, 0.25); // ~820 Hz
        const double fMid   = estimateFreqHz(out, 0.90, 1.10); // ~550 Hz
        const double fLate  = estimateFreqHz(out, 1.75, 1.95); // ~260 Hz
        const bool ok = okCall && fEarly > 750.0 && fEarly > fMid + 150.0 && fMid > fLate + 150.0 && fLate < 330.0;
        check("G4", ok, QStringLiteral("early=%1 mid=%2 late=%3")
                            .arg(fEarly, 0, 'f', 1).arg(fMid, 0, 'f', 1).arg(fLate, 0, 'f', 1));
    }

    // G5: Source exhaustion & click-free silence after fast 4.0x ramp consumes 1.0s source in 0.25s.
    {
        const auto src = makeSineStereo(440.0, 1.0, 0.8);
        speedramp::SpeedRamp r;
        r.keyframes = {{0, 4.0}};
        std::vector<float> out;
        const bool okCall = audioexport::resampleVariableSpeedRamp(src, kSr, 2, 1.0, r, 2.0, out);
        float maxActive = 0.0f;
        for (size_t i = 0; i < static_cast<size_t>(0.2 * kSr); ++i)
            maxActive = std::max(maxActive, std::abs(out[i * 2]));
        float maxSilent = 0.0f;
        for (size_t i = static_cast<size_t>(0.26 * kSr); i < out.size() / 2; ++i)
            maxSilent = std::max(maxSilent, std::abs(out[i * 2]));
        check("G5", okCall && maxActive > 0.5f && maxSilent == 0.0f,
              QStringLiteral("maxActive=%1 maxSilent=%2").arg(maxActive, 0, 'f', 3).arg(maxSilent, 0, 'f', 6));
    }

    // G6: exportAudioHasVariableRamp & MixPlan routing (atempo on/off, reversed).
    {
        QTemporaryDir dir;
        const QString wavPath = dir.filePath(QStringLiteral("var.wav"));
        QString err;
        const bool wavOk = dir.isValid()
            && libavcore::writeWavFloatInterleaved(wavPath, makeSineStereo(440.0, 4.0), kSr, 2, &err);
        ClipInfo c;
        c.filePath = wavPath;
        c.displayName = QStringLiteral("var");
        c.duration = 4.0;
        c.inPoint = 0.0;
        c.outPoint = 2.0;
        c.atempoEnabled = true;
        c.speedRamp.keyframes = {{0, 0.5}, {2000000, 2.0}};

        const bool hasOn = audioexport::exportAudioHasVariableRamp(c, false, 1.0, false);
        const bool hasRev = audioexport::exportAudioHasVariableRamp(c, true, 1.0, false);
        c.atempoEnabled = false;
        const bool hasOff = audioexport::exportAudioHasVariableRamp(c, false, 1.0, false);
        const bool hasEnv = audioexport::exportAudioHasVariableRamp(c, false, 1.0, true);

        Timeline tl;
        c.atempoEnabled = true;
        tl.restoreFromProject(QVector<QVector<ClipInfo>>{{}}, QVector<QVector<ClipInfo>>{{c}}, 0.0, -1.0, -1.0, 100);
        AudioMixer mixer;
        const audioexport::MixPlan plan = audioexport::buildMixPlan(&tl, &mixer, audioexport::MixOptions{});
        const bool planOk = wavOk && !plan.passthrough && plan.useTrackFx
            && plan.variableRamps.size() == 1 && plan.variableRamps[0].keyframes.size() == 2;
        check("G6", hasOn && !hasRev && !hasOff && hasEnv && planOk,
              QStringLiteral("on=%1 rev=%2 off=%3 env=%4 plan=%5")
                  .arg(hasOn).arg(hasRev).arg(hasOff).arg(hasEnv).arg(planOk));
    }

    // G7: End-to-end FFmpeg + PCM executeMixPlan on real WAV with 0.5x -> 2.0x variable ramp.
    {
        QTemporaryDir dir;
        const QString wavPath = dir.filePath(QStringLiteral("e2e_src.wav"));
        const QString outPath = dir.filePath(QStringLiteral("e2e_out.wav"));
        QString err;
        const bool wavOk = dir.isValid()
            && libavcore::writeWavFloatInterleaved(wavPath, makeSineStereo(440.0, 4.0, 0.5), kSr, 2, &err);
        ClipInfo c;
        c.filePath = wavPath;
        c.displayName = QStringLiteral("e2e");
        c.duration = 4.0;
        c.inPoint = 0.0;
        c.outPoint = 2.0;
        c.atempoEnabled = true;
        c.speedRamp.keyframes = {{0, 0.5}, {2000000, 2.0}};

        Timeline tl;
        tl.restoreFromProject(QVector<QVector<ClipInfo>>{{}}, QVector<QVector<ClipInfo>>{{c}}, 0.0, -1.0, -1.0, 100);
        AudioMixer mixer;
        audioexport::MixOptions opts;
        opts.forcedOutputPath = outPath;
        opts.forcedDurationSeconds = 2.0;
        const audioexport::MixPlan plan = audioexport::buildMixPlan(&tl, &mixer, opts);
        const QString result = audioexport::executeMixPlan(plan, [] { return false; }, &err);
        std::vector<float> rendered;
        const bool readOk = !result.isEmpty() && readAnyWavStereo(result, rendered);
        const double fEarly = readOk ? estimateFreqHz(rendered, 0.1, 0.4) : 0.0; // ~302 Hz
        const double fLate  = readOk ? estimateFreqHz(rendered, 1.3, 1.6) : 0.0; // ~698 Hz (within 2.0s source)
        const bool ok = wavOk && readOk && fEarly > 200.0 && fEarly < 380.0 && fLate > 620.0 && fLate < 820.0;
        check("G7", ok, QStringLiteral("readOk=%1 fEarly=%2 fLate=%3 err=%4")
                            .arg(readOk).arg(fEarly, 0, 'f', 1).arg(fLate, 0, 'f', 1).arg(err));
    }

    // G8: Time-mapping parity between variableRampSourceTimeSec and SpeedRamp::timelineToSourceUs.
    {
        speedramp::SpeedRamp r;
        r.keyframes = {{0, 0.5}, {1000000, 3.0}, {2000000, 0.25}};
        double maxDiff = 0.0;
        for (int ms = 0; ms <= 2500; ms += 50) {
            const double t = static_cast<double>(ms) / 1000.0;
            const double got = audioexport::variableRampSourceTimeSec(t, 1.5, r);
            const double ref = static_cast<double>(r.timelineToSourceUs(qRound64(t * 1.5 * 1e6))) / 1e6;
            maxDiff = std::max(maxDiff, std::abs(got - ref));
        }
        check("G8", maxDiff < 1e-6, QStringLiteral("parityMaxDiffSec=%1").arg(maxDiff));
    }

    const int declared = 8;
    std::cout << "speed-ramp-audio summary: " << passed << " PASS, " << failed << " FAIL, 0 SKIP\n";
    std::cout << "gate-count: declared " << declared << ", ran " << (passed + failed) << "\n";
    return failed == 0 ? 0 : 1;
}
