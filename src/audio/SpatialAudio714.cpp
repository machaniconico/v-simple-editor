#include "SpatialAudio714.h"

#include <QFile>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

namespace spatial714 {

namespace {

constexpr double kPi = 3.14159265358979323846;

struct BiquadState {
    double z1 = 0.0, z2 = 0.0;
    double process(double x, double b0, double b1, double b2, double a1, double a2)
    {
        const double y = b0 * x + z1;
        z1 = b1 * x - a1 * y + z2;
        z2 = b2 * x - a2 * y;
        return y;
    }
};

void appendU16(QByteArray &b, uint16_t v)
{
    char tmp[2];
    std::memcpy(tmp, &v, 2);
    b.append(tmp, 2);
}

void appendU32(QByteArray &b, uint32_t v)
{
    char tmp[4];
    std::memcpy(tmp, &v, 4);
    b.append(tmp, 4);
}

} // namespace

std::array<double, kChannelCount> compute714Gains(const SpatialPan714Params &p)
{
    const double x = std::clamp(p.panX, -1.0, 1.0);
    const double y = std::clamp(p.panY, -1.0, 1.0);
    const double elev = std::clamp(p.elevation, 0.0, 1.0);
    const double cw = std::clamp(p.centerWeight, 0.0, 1.0);
    const double lfe = std::clamp(p.lfeSend, 0.0, 1.0);

    const double earScale = std::cos(elev * 0.5 * kPi);
    const double topScale = std::sin(elev * 0.5 * kPi);

    // Left / Right constant-power split
    const double uX = 0.5 * (x + 1.0); // 0=L, 1=R
    const double gL = std::cos(uX * 0.5 * kPi);
    const double gR = std::sin(uX * 0.5 * kPi);

    // Front / Side / Rear ear-level split (y in [-1..+1])
    double wFront = 0.0, wSide = 0.0, wRear = 0.0;
    if (y >= 0.0) {
        wFront = std::sin(y * 0.5 * kPi);
        wSide  = std::cos(y * 0.5 * kPi);
    } else {
        wRear  = std::sin((-y) * 0.5 * kPi);
        wSide  = std::cos((-y) * 0.5 * kPi);
    }

    // Center weight steals power from front L/R
    const double frontLrScale = std::sqrt(std::max(0.0, 1.0 - cw));
    const double centerScale  = std::sqrt(cw);

    // Height layer Front / Rear split
    const double uY = 0.5 * (y + 1.0); // 0=Rear, 1=Front
    const double topFront = std::sin(uY * 0.5 * kPi);
    const double topRear  = std::cos(uY * 0.5 * kPi);

    std::array<double, kChannelCount> g{};
    g[FL]  = earScale * wFront * gL * frontLrScale;
    g[FR]  = earScale * wFront * gR * frontLrScale;
    g[FC]  = earScale * wFront * centerScale;
    g[LFE] = lfe;
    g[SL]  = earScale * wSide * gL;
    g[SR]  = earScale * wSide * gR;
    g[BL]  = earScale * wRear * gL;
    g[BR]  = earScale * wRear * gR;
    g[TFL] = topScale * topFront * gL;
    g[TFR] = topScale * topFront * gR;
    g[TBL] = topScale * topRear * gL;
    g[TBR] = topScale * topRear * gR;

    // Normalize non-LFE power sum to exact 1.0
    double power = 0.0;
    for (int ch = 0; ch < kChannelCount; ++ch) {
        if (ch != LFE)
            power += g[ch] * g[ch];
    }
    if (power > 1e-12) {
        const double inv = 1.0 / std::sqrt(power);
        for (int ch = 0; ch < kChannelCount; ++ch) {
            if (ch != LFE)
                g[ch] *= inv;
        }
    }
    return g;
}

void panMonoTo714(const float *monoIn, float *out714, int numFrames,
                  const SpatialPan714Params &p, bool accumulate)
{
    if (!monoIn || !out714 || numFrames <= 0)
        return;
    const auto g = compute714Gains(p);
    for (int i = 0; i < numFrames; ++i) {
        const float s = std::isfinite(monoIn[i]) ? monoIn[i] : 0.0f;
        float *dst = out714 + static_cast<size_t>(i) * kChannelCount;
        for (int ch = 0; ch < kChannelCount; ++ch) {
            const float v = static_cast<float>(s * g[ch]);
            dst[ch] = accumulate ? (dst[ch] + v) : v;
        }
    }
}

void downmix714To51(const float *in714, float *out51, int numFrames)
{
    if (!in714 || !out51 || numFrames <= 0)
        return;
    constexpr float kInvSqrt2 = 0.70710678f;
    for (int i = 0; i < numFrames; ++i) {
        const float *s = in714 + static_cast<size_t>(i) * kChannelCount;
        float *d = out51 + static_cast<size_t>(i) * 6;
        d[0] = s[FL] + kInvSqrt2 * s[TFL];
        d[1] = s[FR] + kInvSqrt2 * s[TFR];
        d[2] = s[FC];
        d[3] = s[LFE];
        d[4] = s[BL] + kInvSqrt2 * s[SL] + kInvSqrt2 * s[TBL];
        d[5] = s[BR] + kInvSqrt2 * s[SR] + kInvSqrt2 * s[TBR];
    }
}

void downmix714ToStereo(const float *in714, float *outStereo, int numFrames, bool includeLfe)
{
    if (!in714 || !outStereo || numFrames <= 0)
        return;
    constexpr float kInvSqrt2 = 0.70710678f;
    constexpr float kHalf = 0.5f;
    for (int i = 0; i < numFrames; ++i) {
        const float *s = in714 + static_cast<size_t>(i) * kChannelCount;
        float l = s[FL] + kInvSqrt2 * s[FC] + kInvSqrt2 * s[SL] + kInvSqrt2 * s[BL]
                + kHalf * s[TFL] + kHalf * s[TBL];
        float r = s[FR] + kInvSqrt2 * s[FC] + kInvSqrt2 * s[SR] + kInvSqrt2 * s[BR]
                + kHalf * s[TFR] + kHalf * s[TBR];
        if (includeLfe) {
            l += kInvSqrt2 * s[LFE];
            r += kInvSqrt2 * s[LFE];
        }
        outStereo[i * 2 + 0] = l;
        outStereo[i * 2 + 1] = r;
    }
}

bool applyLinkedLimiter714(float *interleaved714, int numFrames, float ceilingLinear)
{
    if (!interleaved714 || numFrames <= 0)
        return false;
    const float ceilVal = std::clamp(ceilingLinear, 0.05f, 1.0f);
    bool limited = false;
    for (int i = 0; i < numFrames; ++i) {
        float *f = interleaved714 + static_cast<size_t>(i) * kChannelCount;
        float maxAbs = 0.0f;
        for (int ch = 0; ch < kChannelCount; ++ch) {
            if (!std::isfinite(f[ch]))
                f[ch] = 0.0f;
            maxAbs = std::max(maxAbs, std::abs(f[ch]));
        }
        if (maxAbs > ceilVal) {
            const float scale = ceilVal / maxAbs;
            for (int ch = 0; ch < kChannelCount; ++ch)
                f[ch] *= scale;
            limited = true;
        }
    }
    return limited;
}

double measure714LoudnessLufs(const float *interleaved714, int numFrames, int sampleRate)
{
    (void)sampleRate;
    if (!interleaved714 || numFrames <= 0)
        return -70.0;

    constexpr double s1_b0 =  1.53512485958697, s1_b1 = -2.69169618940638, s1_b2 = 1.19839281085285;
    constexpr double s1_a1 = -1.69065929318241, s1_a2 =  0.73248077421585;
    constexpr double s2_b0 =  1.0,              s2_b1 = -2.0,              s2_b2 = 1.0;
    constexpr double s2_a1 = -1.99004745483398, s2_a2 =  0.99007225036621;

    // ITU-R BS.1770-4 / BS.2051-3 weights: Front/Height=1.0, Side/Back surround=1.4125 (+1.5dB), LFE=0.0
    static constexpr double kWeights[kChannelCount] = {
        1.0, 1.0, 1.0, 0.0,
        1.4125375446, 1.4125375446,
        1.4125375446, 1.4125375446,
        1.0, 1.0, 1.0, 1.0
    };

    std::array<BiquadState, kChannelCount> st1{}, st2{};
    std::array<double, kChannelCount> meanSq{};

    for (int i = 0; i < numFrames; ++i) {
        const float *f = interleaved714 + static_cast<size_t>(i) * kChannelCount;
        for (int ch = 0; ch < kChannelCount; ++ch) {
            if (kWeights[ch] <= 0.0)
                continue;
            const double x = std::isfinite(f[ch]) ? static_cast<double>(f[ch]) : 0.0;
            const double y1 = st1[ch].process(x, s1_b0, s1_b1, s1_b2, s1_a1, s1_a2);
            const double y2 = st2[ch].process(y1, s2_b0, s2_b1, s2_b2, s2_a1, s2_a2);
            meanSq[ch] += y2 * y2;
        }
    }

    double weightedSum = 0.0;
    for (int ch = 0; ch < kChannelCount; ++ch)
        weightedSum += kWeights[ch] * (meanSq[ch] / static_cast<double>(numFrames));

    if (weightedSum <= 1e-12)
        return -70.0;
    return std::max(-70.0, -0.691 + 10.0 * std::log10(weightedSum));
}

double normalize714ToTargetLufs(float *interleaved714, int numFrames,
                                double targetLufs, int sampleRate, float ceilingLinear)
{
    if (!interleaved714 || numFrames <= 0)
        return -70.0;
    const double cur = measure714LoudnessLufs(interleaved714, numFrames, sampleRate);
    if (cur <= -65.0)
        return cur; // silence guard
    const double gainDb = std::clamp(targetLufs - cur, -36.0, 36.0);
    const float linGain = static_cast<float>(std::pow(10.0, gainDb / 20.0));
    const size_t total = static_cast<size_t>(numFrames) * kChannelCount;
    for (size_t i = 0; i < total; ++i)
        interleaved714[i] = std::isfinite(interleaved714[i]) ? (interleaved714[i] * linGain) : 0.0f;
    applyLinkedLimiter714(interleaved714, numFrames, ceilingLinear);
    return measure714LoudnessLufs(interleaved714, numFrames, sampleRate);
}

QString generateAdmXml714(const QString &programmeName, double durationSec)
{
    QString safeName = programmeName;
    safeName.replace(QLatin1Char('&'), QStringLiteral("&amp;"));
    safeName.replace(QLatin1Char('<'), QStringLiteral("&lt;"));
    safeName.replace(QLatin1Char('>'), QStringLiteral("&gt;"));
    safeName.replace(QLatin1Char('"'), QStringLiteral("&quot;"));
    safeName.replace(QLatin1Char('\''), QStringLiteral("&apos;"));
    const double safeDur = std::isfinite(durationSec) ? std::clamp(durationSec, 0.0, 864000.0) : 0.0;
    const qint64 totalMs = std::max<qint64>(0, static_cast<qint64>(std::llround(safeDur * 1000.0)));
    const qint64 h = totalMs / 3600000;
    const qint64 m = (totalMs % 3600000) / 60000;
    const qint64 s = (totalMs % 60000) / 1000;
    const qint64 ms = totalMs % 1000;
    const QString durStr = QStringLiteral("%1:%2:%3.%400")
        .arg(h, 2, 10, QChar('0')).arg(m, 2, 10, QChar('0'))
        .arg(s, 2, 10, QChar('0')).arg(ms, 3, 10, QChar('0'));

    static const char *kAdmNames[kChannelCount] = {
        "RoomCentricLeft", "RoomCentricRight", "RoomCentricCenter", "RoomCentricLFE",
        "RoomCentricLeftBack", "RoomCentricRightBack", "RoomCentricLeftSide", "RoomCentricRightSide",
        "RoomCentricTopLeftFront", "RoomCentricTopRightFront", "RoomCentricTopLeftBack", "RoomCentricTopRightBack"
    };

    QString xml;
    xml += QStringLiteral("<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n");
    xml += QStringLiteral("<ebuCoreMain xmlns=\"urn:ebu:metadata-schema:ebuCore\">\n");
    xml += QStringLiteral("  <coreMetadata><format><audioFormatExtended>\n");
    xml += QStringLiteral("    <audioProgramme audioProgrammeID=\"APR_1001\" audioProgrammeName=\"%1\" start=\"00:00:00.00000\" end=\"%2\">\n")
               .arg(safeName, durStr);
    xml += QStringLiteral("      <audioContentIDRef>ACO_1001</audioContentIDRef>\n");
    xml += QStringLiteral("    </audioProgramme>\n");
    xml += QStringLiteral("    <audioContent audioContentID=\"ACO_1001\" audioContentName=\"7.1.4_Bed\">\n");
    xml += QStringLiteral("      <audioObjectIDRef>AO_1001</audioObjectIDRef>\n");
    xml += QStringLiteral("    </audioContent>\n");
    xml += QStringLiteral("    <audioObject audioObjectID=\"AO_1001\" audioObjectName=\"7.1.4_Master\">\n");
    xml += QStringLiteral("      <audioPackFormatIDRef>AP_00010017</audioPackFormatIDRef>\n");
    for (int ch = 0; ch < kChannelCount; ++ch)
        xml += QStringLiteral("      <audioTrackUIDRef>ATU_%1</audioTrackUIDRef>\n").arg(ch + 1, 8, 10, QChar('0'));
    xml += QStringLiteral("    </audioObject>\n");
    for (int ch = 0; ch < kChannelCount; ++ch) {
        xml += QStringLiteral("    <audioChannelFormat audioChannelFormatID=\"AC_0001%1\" audioChannelFormatName=\"%2\" typeLabel=\"0001\" typeDefinition=\"DirectSpeakers\"/>\n")
                   .arg(ch + 1, 4, 16, QChar('0')).arg(QString::fromLatin1(kAdmNames[ch]));
    }
    xml += QStringLiteral("  </audioFormatExtended></format></coreMetadata>\n");
    xml += QStringLiteral("</ebuCoreMain>\n");
    return xml;
}

bool writeAdmBwfWav714(const QString &wavPath,
                       const float *interleaved714,
                       int numFrames,
                       int sampleRate,
                       const QString &programmeName,
                       QString *errorOut)
{
    if (wavPath.isEmpty() || !interleaved714 || numFrames <= 0 || sampleRate <= 0) {
        if (errorOut) *errorOut = QStringLiteral("Invalid 7.1.4 ADM BWF WAV export arguments");
        return false;
    }

    const QByteArray axmlBytes = generateAdmXml714(programmeName, static_cast<double>(numFrames) / sampleRate).toUtf8();
    const uint64_t axmlSize64 = static_cast<uint64_t>(axmlBytes.size());
    const uint64_t axmlPadded64 = axmlSize64 + (axmlSize64 & 1ULL);

    const uint16_t channels = kChannelCount;
    const uint16_t bitsPerSample = 32; // IEEE float32
    const uint16_t blockAlign = channels * (bitsPerSample / 8);
    const uint64_t byteRate64 = static_cast<uint64_t>(sampleRate) * blockAlign;
    const uint64_t dataBytes64 = static_cast<uint64_t>(numFrames) * blockAlign;
    const uint32_t fmtChunkSize = 40; // WAVEFORMATEXTENSIBLE
    const uint64_t riffSize64 = 4ULL + (8ULL + fmtChunkSize) + (8ULL + dataBytes64) + (8ULL + axmlPadded64);
    if (byteRate64 > UINT32_MAX || dataBytes64 > UINT32_MAX || axmlSize64 > UINT32_MAX || riffSize64 > UINT32_MAX) {
        if (errorOut) *errorOut = QStringLiteral("7.1.4 ADM BWF WAV exceeds 4 GiB 32-bit RIFF size limit");
        return false;
    }
    const uint32_t byteRate = static_cast<uint32_t>(byteRate64);
    const uint32_t dataBytes = static_cast<uint32_t>(dataBytes64);
    const uint32_t riffSize = static_cast<uint32_t>(riffSize64);

    QByteArray hdr;
    hdr.reserve(128);
    hdr.append("RIFF", 4);
    appendU32(hdr, riffSize);
    hdr.append("WAVE", 4);

    // fmt chunk (WAVEFORMATEXTENSIBLE, KSDATAFORMAT_SUBTYPE_IEEE_FLOAT)
    hdr.append("fmt ", 4);
    appendU32(hdr, fmtChunkSize);
    appendU16(hdr, 0xFFFEu); // WAVE_FORMAT_EXTENSIBLE
    appendU16(hdr, channels);
    appendU32(hdr, static_cast<uint32_t>(sampleRate));
    appendU32(hdr, byteRate);
    appendU16(hdr, blockAlign);
    appendU16(hdr, bitsPerSample);
    appendU16(hdr, 22); // cbSize
    appendU16(hdr, bitsPerSample);
    // Channel mask: FL|FR|FC|LFE|BL|BR|SL|SR|TFL|TFR|TBL|TBR = 0x2D63F
    appendU32(hdr, 0x0002D63Fu);
    static const uint8_t kSubFormatIeeeFloat[16] = {
        0x03,0x00,0x00,0x00, 0x00,0x00, 0x10,0x00, 0x80,0x00, 0x00,0xAA,0x00,0x38,0x9B,0x71
    };
    hdr.append(reinterpret_cast<const char *>(kSubFormatIeeeFloat), 16);

    // data chunk header
    hdr.append("data", 4);
    appendU32(hdr, dataBytes);

    QFile f(wavPath);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (errorOut) *errorOut = QStringLiteral("Failed to open WAV for writing: %1").arg(f.errorString());
        return false;
    }
    if (f.write(hdr) != hdr.size()
        || f.write(reinterpret_cast<const char *>(interleaved714), static_cast<qint64>(dataBytes)) != static_cast<qint64>(dataBytes)) {
        if (errorOut) *errorOut = QStringLiteral("Short write on 7.1.4 WAV audio payload: %1").arg(f.errorString());
        return false;
    }

    // Embedded ADM `axml` chunk
    QByteArray axmlHdr;
    axmlHdr.append("axml", 4);
    appendU32(axmlHdr, static_cast<uint32_t>(axmlBytes.size()));
    if (f.write(axmlHdr) != axmlHdr.size() || f.write(axmlBytes) != axmlBytes.size()) {
        if (errorOut) *errorOut = QStringLiteral("Short write on 7.1.4 ADM axml chunk: %1").arg(f.errorString());
        return false;
    }
    if ((axmlBytes.size() & 1) && !f.putChar('\0')) {
        if (errorOut) *errorOut = QStringLiteral("Failed to write ADM axml pad byte: %1").arg(f.errorString());
        return false;
    }

    f.close();
    return true;
}

} // namespace spatial714
