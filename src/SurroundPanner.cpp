#include "SurroundPanner.h"

#include <QDataStream>
#include <QFile>

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace surround {

namespace {

constexpr double kEps = 1e-6;
constexpr double kInvSqrt2 = 0.7071067811865475244;
constexpr double kPi = 3.14159265358979323846;

} // namespace

bool SurroundPanParams::isDefault() const
{
    return std::abs(panX) < kEps
        && std::abs(panY - 1.0) < kEps
        && std::abs(centerWeight) < kEps
        && std::abs(lfeSend) < kEps
        && std::abs(divergence) < kEps;
}

bool SurroundPanParams::operator==(const SurroundPanParams &o) const
{
    return std::abs(panX - o.panX) < kEps
        && std::abs(panY - o.panY) < kEps
        && std::abs(centerWeight - o.centerWeight) < kEps
        && std::abs(lfeSend - o.lfeSend) < kEps
        && std::abs(divergence - o.divergence) < kEps;
}

QJsonObject SurroundPanParams::toJson() const
{
    if (isDefault())
        return {};
    QJsonObject obj;
    if (std::abs(panX) >= kEps)
        obj[QStringLiteral("panX")] = panX;
    if (std::abs(panY - 1.0) >= kEps)
        obj[QStringLiteral("panY")] = panY;
    if (std::abs(centerWeight) >= kEps)
        obj[QStringLiteral("centerWeight")] = centerWeight;
    if (std::abs(lfeSend) >= kEps)
        obj[QStringLiteral("lfeSend")] = lfeSend;
    if (std::abs(divergence) >= kEps)
        obj[QStringLiteral("divergence")] = divergence;
    return obj;
}

SurroundPanParams SurroundPanParams::fromJson(const QJsonObject &obj)
{
    SurroundPanParams p;
    if (obj.isEmpty())
        return p;
    auto finiteClamp = [](double v, double lo, double hi, double def) {
        return std::isfinite(v) ? std::clamp(v, lo, hi) : def;
    };
    p.panX = finiteClamp(obj.value(QStringLiteral("panX")).toDouble(0.0), -1.0, 1.0, 0.0);
    p.panY = finiteClamp(obj.value(QStringLiteral("panY")).toDouble(1.0), -1.0, 1.0, 1.0);
    p.centerWeight = finiteClamp(obj.value(QStringLiteral("centerWeight")).toDouble(0.0), 0.0, 1.0, 0.0);
    p.lfeSend = finiteClamp(obj.value(QStringLiteral("lfeSend")).toDouble(0.0), 0.0, 1.0, 0.0);
    p.divergence = finiteClamp(obj.value(QStringLiteral("divergence")).toDouble(0.0), 0.0, 1.0, 0.0);
    return p;
}

std::array<double, kChannelCount> computeVbapGains(const SurroundPanParams &params)
{
    const double x = std::clamp(params.panX, -1.0, 1.0);
    const double y = std::clamp(params.panY, -1.0, 1.0);
    const double cw = std::clamp(params.centerWeight, 0.0, 1.0);
    const double div = std::clamp(params.divergence, 0.0, 1.0);

    // Map x in [-1, 1] -> [0, 1] (0 = Left, 1 = Right)
    // Map y in [-1, 1] -> [0, 1] (0 = Rear, 1 = Front)
    const double u = (x + 1.0) * 0.5;
    const double v = (y + 1.0) * 0.5;

    // Constant-power front/rear split
    const double frontGain = std::sin(v * (kPi * 0.5));
    const double rearGain  = std::cos(v * (kPi * 0.5));

    // Constant-power left/right split for rear
    const double leftAngle  = (1.0 - u) * (kPi * 0.5);
    const double rightAngle = u * (kPi * 0.5);
    const double bl = rearGain * std::sin(leftAngle);
    const double br = rearGain * std::sin(rightAngle);

    // Front plane: blend between phantom stereo (cw=0) and discrete L-C-R (cw=1)
    const double flPhantom = frontGain * std::sin(leftAngle);
    const double frPhantom = frontGain * std::sin(rightAngle);

    double flDisc = 0.0, fcDisc = 0.0, frDisc = 0.0;
    if (x <= 0.0) {
        // Left..Center arc: t in [0, 1] where 0 = Center, 1 = Left
        const double t = -x;
        flDisc = frontGain * std::sin(t * (kPi * 0.5));
        fcDisc = frontGain * std::cos(t * (kPi * 0.5));
    } else {
        // Center..Right arc: t in [0, 1] where 0 = Center, 1 = Right
        const double t = x;
        frDisc = frontGain * std::sin(t * (kPi * 0.5));
        fcDisc = frontGain * std::cos(t * (kPi * 0.5));
    }

    // Power-space blend between phantom and discrete front panning
    double pFL = (1.0 - cw) * (flPhantom * flPhantom) + cw * (flDisc * flDisc);
    double pFR = (1.0 - cw) * (frPhantom * frPhantom) + cw * (frDisc * frDisc);
    double pFC = cw * (fcDisc * fcDisc);
    double pBL = bl * bl;
    double pBR = br * br;

    // Apply divergence (blends power toward uniform 1/5 across all 5 main speakers)
    if (div > kEps) {
        constexpr double uniformPower = 0.2;
        pFL = pFL * (1.0 - div) + uniformPower * div;
        pFR = pFR * (1.0 - div) + uniformPower * div;
        pFC = pFC * (1.0 - div) + uniformPower * div;
        pBL = pBL * (1.0 - div) + uniformPower * div;
        pBR = pBR * (1.0 - div) + uniformPower * div;
    }

    // Normalize main speaker power sum to exactly 1.0
    const double sumP = pFL + pFR + pFC + pBL + pBR;
    const double invNorm = (sumP > 1e-12) ? (1.0 / std::sqrt(sumP)) : 0.0;

    std::array<double, kChannelCount> g{};
    g[FL]  = std::sqrt(std::max(0.0, pFL)) * invNorm;
    g[FR]  = std::sqrt(std::max(0.0, pFR)) * invNorm;
    g[FC]  = std::sqrt(std::max(0.0, pFC)) * invNorm;
    g[LFE] = std::clamp(params.lfeSend, 0.0, 1.0);
    g[BL]  = std::sqrt(std::max(0.0, pBL)) * invNorm;
    g[BR]  = std::sqrt(std::max(0.0, pBR)) * invNorm;
    return g;
}

void panMonoTo51(const float *monoIn, float *interleaved51Out, int numFrames,
                 const SurroundPanParams &params, bool accumulate)
{
    if (!monoIn || !interleaved51Out || numFrames <= 0)
        return;
    const auto g = computeVbapGains(params);
    for (int i = 0; i < numFrames; ++i) {
        const float s = monoIn[i];
        float *dst = interleaved51Out + i * kChannelCount;
        if (accumulate) {
            for (int ch = 0; ch < kChannelCount; ++ch)
                dst[ch] += static_cast<float>(s * g[ch]);
        } else {
            for (int ch = 0; ch < kChannelCount; ++ch)
                dst[ch] = static_cast<float>(s * g[ch]);
        }
    }
}

void panStereoTo51(const float *stereoIn, float *interleaved51Out, int numFrames,
                   const SurroundPanParams &params, bool accumulate)
{
    if (!stereoIn || !interleaved51Out || numFrames <= 0)
        return;
    SurroundPanParams leftParams = params;
    SurroundPanParams rightParams = params;
    leftParams.panX = std::clamp(params.panX - 0.5, -1.0, 1.0);
    rightParams.panX = std::clamp(params.panX + 0.5, -1.0, 1.0);
    const auto gL = computeVbapGains(leftParams);
    const auto gR = computeVbapGains(rightParams);
    for (int i = 0; i < numFrames; ++i) {
        const float sL = stereoIn[i * 2];
        const float sR = stereoIn[i * 2 + 1];
        float *dst = interleaved51Out + i * kChannelCount;
        for (int ch = 0; ch < kChannelCount; ++ch) {
            const float val = static_cast<float>((sL * gL[ch] + sR * gR[ch]) * kInvSqrt2);
            dst[ch] = accumulate ? (dst[ch] + val) : val;
        }
    }
}

void downmix51ToStereo(const float *interleaved51In, float *interleavedStereoOut,
                       int numFrames, bool includeLfe)
{
    if (!interleaved51In || !interleavedStereoOut || numFrames <= 0)
        return;
    const double lfeCoef = includeLfe ? 0.5 : 0.0;
    for (int i = 0; i < numFrames; ++i) {
        const float *src = interleaved51In + i * kChannelCount;
        const double l = src[FL] + kInvSqrt2 * src[FC] + kInvSqrt2 * src[BL] + lfeCoef * src[LFE];
        const double r = src[FR] + kInvSqrt2 * src[FC] + kInvSqrt2 * src[BR] + lfeCoef * src[LFE];
        interleavedStereoOut[i * 2]     = static_cast<float>(l);
        interleavedStereoOut[i * 2 + 1] = static_cast<float>(r);
    }
}

bool writeWav51(const QString &wavPath, const float *interleaved51, int numFrames,
                int sampleRate, QString *errorOut)
{
    if (wavPath.isEmpty() || !interleaved51 || numFrames <= 0 || sampleRate <= 0) {
        if (errorOut) *errorOut = QStringLiteral("Invalid 5.1 WAV parameters");
        return false;
    }
    QFile f(wavPath);
    if (!f.open(QIODevice::WriteOnly)) {
        if (errorOut) *errorOut = QStringLiteral("Cannot open output WAV: %1").arg(wavPath);
        return false;
    }

    constexpr uint16_t kFormatExtensible = 0xFFFE;
    constexpr uint16_t kChannels = 6;
    constexpr uint16_t kBitsPerSample = 16;
    constexpr uint16_t kBlockAlign = kChannels * (kBitsPerSample / 8);
    constexpr uint32_t kChannelMask51 = 0x0000003F; // FL|FR|FC|LFE|BL|BR
    const uint32_t byteRate = static_cast<uint32_t>(sampleRate) * kBlockAlign;
    const uint32_t dataBytes = static_cast<uint32_t>(numFrames) * kBlockAlign;
    constexpr uint32_t kFmtChunkSize = 40; // WAVEFORMATEXTENSIBLE
    const uint32_t riffSize = 4 + (8 + kFmtChunkSize) + (8 + dataBytes);

    QDataStream out(&f);
    out.setByteOrder(QDataStream::LittleEndian);

    // RIFF header
    out.writeRawData("RIFF", 4);
    out << riffSize;
    out.writeRawData("WAVE", 4);

    // fmt chunk (WAVE_FORMAT_EXTENSIBLE)
    out.writeRawData("fmt ", 4);
    out << kFmtChunkSize;
    out << kFormatExtensible;
    out << kChannels;
    out << static_cast<uint32_t>(sampleRate);
    out << byteRate;
    out << kBlockAlign;
    out << kBitsPerSample;
    out << static_cast<uint16_t>(22);          // cbSize
    out << kBitsPerSample;                     // wValidBitsPerSample
    out << kChannelMask51;                     // dwChannelMask
    // KSDATAFORMAT_SUBTYPE_PCM GUID: 00000001-0000-0010-8000-00aa00389b71
    static const uint8_t kSubFormatPcm[16] = {
        0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x00,
        0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71
    };
    out.writeRawData(reinterpret_cast<const char *>(kSubFormatPcm), 16);

    // data chunk
    out.writeRawData("data", 4);
    out << dataBytes;

    const int totalSamples = numFrames * kChannelCount;
    for (int i = 0; i < totalSamples; ++i) {
        const double clamped = std::clamp(static_cast<double>(interleaved51[i]), -1.0, 1.0);
        const int16_t pcm = static_cast<int16_t>(std::lround(clamped * 32767.0));
        out << pcm;
    }

    f.close();
    return true;
}

bool SurroundProjectState::isDefault() const
{
    if (includeLfeInDownmix || exportSurround51)
        return false;
    for (auto it = trackParams.cbegin(); it != trackParams.cend(); ++it) {
        if (!it.value().isDefault())
            return false;
    }
    return true;
}

bool SurroundProjectState::operator==(const SurroundProjectState &o) const
{
    if (includeLfeInDownmix != o.includeLfeInDownmix || exportSurround51 != o.exportSurround51)
        return false;
    QMap<int, SurroundPanParams> a, b;
    for (auto it = trackParams.cbegin(); it != trackParams.cend(); ++it) {
        if (!it.value().isDefault())
            a.insert(it.key(), it.value());
    }
    for (auto it = o.trackParams.cbegin(); it != o.trackParams.cend(); ++it) {
        if (!it.value().isDefault())
            b.insert(it.key(), it.value());
    }
    return a == b;
}

SurroundPanParams SurroundProjectState::paramsForTrack(int trackIdx) const
{
    return trackParams.value(trackIdx, SurroundPanParams{});
}

void SurroundProjectState::setTrackParams(int trackIdx, const SurroundPanParams &params)
{
    if (trackIdx < 0)
        return;
    if (params.isDefault()) {
        trackParams.remove(trackIdx);
    } else {
        trackParams.insert(trackIdx, params);
    }
}

QJsonObject SurroundProjectState::toJson() const
{
    QJsonObject obj;
    if (includeLfeInDownmix)
        obj[QStringLiteral("includeLfeInDownmix")] = true;
    if (exportSurround51)
        obj[QStringLiteral("exportSurround51")] = true;
    QJsonObject tracksObj;
    for (auto it = trackParams.cbegin(); it != trackParams.cend(); ++it) {
        if (!it.value().isDefault())
            tracksObj[QString::number(it.key())] = it.value().toJson();
    }
    if (!tracksObj.isEmpty())
        obj[QStringLiteral("tracks")] = tracksObj;
    return obj;
}

SurroundProjectState SurroundProjectState::fromJson(const QJsonObject &obj)
{
    SurroundProjectState st;
    st.includeLfeInDownmix = obj.value(QStringLiteral("includeLfeInDownmix")).toBool(false);
    st.exportSurround51 = obj.value(QStringLiteral("exportSurround51")).toBool(false);
    constexpr int kMaxTrackIndex = 4096;
    const QJsonObject tracksObj = obj.value(QStringLiteral("tracks")).toObject();
    for (auto it = tracksObj.constBegin(); it != tracksObj.constEnd(); ++it) {
        bool ok = false;
        const int idx = it.key().toInt(&ok);
        if (ok && idx >= 0 && idx <= kMaxTrackIndex && it.value().isObject()) {
            const SurroundPanParams p = SurroundPanParams::fromJson(it.value().toObject());
            if (!p.isDefault())
                st.trackParams.insert(idx, p);
        }
    }
    return st;
}

std::pair<double, double> computeStereoDownmixGains(const SurroundPanParams &params,
                                                    bool includeLfe)
{
    if (params.isDefault())
        return {1.0, 1.0};
    const auto g = computeVbapGains(params);
    const double lfeCoef = includeLfe ? 0.5 : 0.0;
    const double l = g[FL] + kInvSqrt2 * g[FC] + kInvSqrt2 * g[BL] + lfeCoef * g[LFE];
    const double r = g[FR] + kInvSqrt2 * g[FC] + kInvSqrt2 * g[BR] + lfeCoef * g[LFE];
    return {l, r};
}

bool renderMultiTrack51Wav(const QString &wavPath,
                           const QVector<std::pair<int, std::vector<float>>> &trackStereoBuffers,
                           const SurroundProjectState &state,
                           int sampleRate,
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
    return writeWav51(wavPath, mixed51.data(), maxFrames, sampleRate, errorOut);
}

} // namespace surround
