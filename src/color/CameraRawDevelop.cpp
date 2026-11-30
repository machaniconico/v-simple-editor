#include "CameraRawDevelop.h"
#include "../Timeline.h"

#include <QFileInfo>
#include <QRgba64>

#include <algorithm>
#include <cmath>

namespace cameraraw {

namespace {

constexpr double kEps = 1e-6;

inline double srgbToLinear(double v)
{
    v = std::clamp(v, 0.0, 1.0);
    if (v <= 0.04045)
        return v / 12.92;
    return std::pow((v + 0.055) / 1.055, 2.4);
}

inline double linearToSrgb(double v)
{
    v = std::clamp(v, 0.0, 1.0);
    if (v <= 0.0031308)
        return v * 12.92;
    return 1.055 * std::pow(v, 1.0 / 2.4) - 0.055;
}

inline double decodeToLinear(double v, RawGammaSpace gamma)
{
    v = std::clamp(v, 0.0, 1.0);
    switch (gamma) {
    case RawGammaSpace::Linear:
        return v;
    case RawGammaSpace::LogC3: {
        // ARRI LogC3 (EI 800) approximate inverse
        constexpr double cut = 0.1496582;
        if (v > cut)
            return (std::pow(10.0, (v - 0.385537) / 0.2471896) - 0.052272) / 5.555556;
        return (v - 0.092809) / 5.367655;
    }
    case RawGammaSpace::SLog3: {
        constexpr double cut = 171.2102946929 / 1023.0;
        if (v >= cut)
            return std::pow(10.0, ((v * 1023.0 - 420.0) / 261.5)) * (0.18 + 0.01) - 0.01;
        return (v * 1023.0 - 95.0) * 0.01125000 / (171.2102946929 - 95.0);
    }
    case RawGammaSpace::RedLog3G10: {
        constexpr double a = 0.224282;
        constexpr double b = 155.975327;
        constexpr double c = 0.01;
        constexpr double g = 15.1927;
        if (v < 0.0)
            return (v / g) - c;
        return (std::pow(10.0, v / a) - 1.0) / b - c;
    }
    case RawGammaSpace::Rec709:
    default:
        return srgbToLinear(v);
    }
}

// Approximate Planckian chromaticity RGB multipliers relative to 5600K neutral.
void computeWhiteBalanceGains(double tempK, double tint,
                              double &gainR, double &gainG, double &gainB)
{
    const double clampedK = std::clamp(tempK, 2000.0, 12000.0);
    // Normalized shift in mireds relative to 5600K (positive = warmer / higher K slider)
    // Following standard NLE convention: higher Kelvin slider warms (boosts R, cuts B),
    // lower Kelvin slider cools (boosts B, cuts R).
    const double delta = (clampedK - 5600.0) / 4400.0; // approx -0.82 .. +1.45
    gainR = std::pow(2.0, delta * 0.45);
    gainB = std::pow(2.0, -delta * 0.45);
    const double tintNorm = std::clamp(tint, -100.0, 100.0) / 100.0;
    gainG = std::pow(2.0, -tintNorm * 0.35);

    // Normalize so luminance stays approximately invariant at neutral tint
    const double luma = 0.2126 * gainR + 0.7152 * gainG + 0.0722 * gainB;
    if (luma > 1e-6) {
        gainR /= luma;
        gainG /= luma;
        gainB /= luma;
    }
}

inline double applyHighlightRecovery(double x, double recovery)
{
    if (recovery <= kEps || x <= 0.65)
        return x;
    // Soft-knee hyperbolic shoulder above knee=0.65
    constexpr double knee = 0.65;
    const double excess = x - knee;
    const double strength = 1.0 + recovery * 3.5;
    const double compressed = excess / (1.0 + excess * strength);
    // Blend between linear excess and compressed shoulder
    const double blended = excess * (1.0 - recovery) + compressed * recovery;
    return knee + blended;
}

inline void developPixelLinear(double &r, double &g, double &b,
                               const CameraRawParams &p,
                               double wbR, double wbG, double wbB,
                               double exposureGain)
{
    r = std::max(0.0, decodeToLinear(r, p.decodeGamma));
    g = std::max(0.0, decodeToLinear(g, p.decodeGamma));
    b = std::max(0.0, decodeToLinear(b, p.decodeGamma));

    // 1. White balance + exposure/ISO
    r *= wbR * exposureGain;
    g *= wbG * exposureGain;
    b *= wbB * exposureGain;

    // 2. Highlight recovery
    if (p.highlightRecovery > kEps) {
        r = applyHighlightRecovery(r, p.highlightRecovery);
        g = applyHighlightRecovery(g, p.highlightRecovery);
        b = applyHighlightRecovery(b, p.highlightRecovery);
    }

    // 3. Shadow lift (smooth low-end toe)
    if (std::abs(p.shadowLift) > kEps) {
        const double lift = std::clamp(p.shadowLift, -1.0, 1.0) * 0.12;
        auto liftCh = [lift](double v) {
            const double w = std::exp(-v * 4.5);
            return std::max(0.0, v + lift * w);
        };
        r = liftCh(r);
        g = liftCh(g);
        b = liftCh(b);
    }

    // 4. Pivot-0.18 linear contrast
    if (std::abs(p.contrast) > kEps) {
        const double expPower = std::pow(2.0, std::clamp(p.contrast, -1.0, 1.0) * 0.8);
        constexpr double pivot = 0.18;
        auto contrastCh = [expPower](double v) {
            if (v <= 0.0)
                return 0.0;
            return pivot * std::pow(v / pivot, expPower);
        };
        r = contrastCh(r);
        g = contrastCh(g);
        b = contrastCh(b);
    }

    // 5. Saturation (Rec.709 luma)
    if (std::abs(p.saturation - 1.0) > kEps) {
        const double sat = std::clamp(p.saturation, 0.0, 2.0);
        const double y = 0.2126 * r + 0.7152 * g + 0.0722 * b;
        r = std::max(0.0, y + (r - y) * sat);
        g = std::max(0.0, y + (g - y) * sat);
        b = std::max(0.0, y + (b - y) * sat);
    }

    r = linearToSrgb(r);
    g = linearToSrgb(g);
    b = linearToSrgb(b);
}

} // namespace

bool CameraRawParams::isDefault() const
{
    if (!enabled)
        return true;
    return std::abs(exposureEv) < kEps
        && iso == baseIso
        && std::abs(colorTempK - 5600.0) < 0.5
        && std::abs(tint) < kEps
        && std::abs(highlightRecovery) < kEps
        && std::abs(shadowLift) < kEps
        && std::abs(contrast) < kEps
        && std::abs(saturation - 1.0) < kEps
        && decodeGamma == RawGammaSpace::Rec709
        && colorSpace == RawColorSpace::Rec709;
}

bool CameraRawParams::operator==(const CameraRawParams &o) const
{
    return enabled == o.enabled
        && std::abs(exposureEv - o.exposureEv) < kEps
        && iso == o.iso
        && baseIso == o.baseIso
        && std::abs(colorTempK - o.colorTempK) < 0.5
        && std::abs(tint - o.tint) < kEps
        && std::abs(highlightRecovery - o.highlightRecovery) < kEps
        && std::abs(shadowLift - o.shadowLift) < kEps
        && std::abs(contrast - o.contrast) < kEps
        && std::abs(saturation - o.saturation) < kEps
        && decodeGamma == o.decodeGamma
        && colorSpace == o.colorSpace;
}

QJsonObject CameraRawParams::toJson() const
{
    if (isDefault())
        return {};
    QJsonObject obj;
    obj[QStringLiteral("enabled")] = true;
    if (std::abs(exposureEv) >= kEps)
        obj[QStringLiteral("exposureEv")] = exposureEv;
    if (iso != 800)
        obj[QStringLiteral("iso")] = iso;
    if (baseIso != 800)
        obj[QStringLiteral("baseIso")] = baseIso;
    if (std::abs(colorTempK - 5600.0) >= 0.5)
        obj[QStringLiteral("colorTempK")] = colorTempK;
    if (std::abs(tint) >= kEps)
        obj[QStringLiteral("tint")] = tint;
    if (std::abs(highlightRecovery) >= kEps)
        obj[QStringLiteral("highlightRecovery")] = highlightRecovery;
    if (std::abs(shadowLift) >= kEps)
        obj[QStringLiteral("shadowLift")] = shadowLift;
    if (std::abs(contrast) >= kEps)
        obj[QStringLiteral("contrast")] = contrast;
    if (std::abs(saturation - 1.0) >= kEps)
        obj[QStringLiteral("saturation")] = saturation;
    if (decodeGamma != RawGammaSpace::Rec709)
        obj[QStringLiteral("decodeGamma")] = static_cast<int>(decodeGamma);
    if (colorSpace != RawColorSpace::Rec709)
        obj[QStringLiteral("colorSpace")] = static_cast<int>(colorSpace);
    return obj;
}

CameraRawParams CameraRawParams::fromJson(const QJsonObject &obj)
{
    CameraRawParams p;
    if (obj.isEmpty())
        return p;
    auto finiteClamp = [](double v, double lo, double hi, double def) {
        return std::isfinite(v) ? std::clamp(v, lo, hi) : def;
    };
    p.enabled = obj.value(QStringLiteral("enabled")).toBool(false);
    p.exposureEv = finiteClamp(obj.value(QStringLiteral("exposureEv")).toDouble(0.0), -5.0, 5.0, 0.0);
    p.iso = std::clamp(obj.value(QStringLiteral("iso")).toInt(800), 100, 12800);
    p.baseIso = std::clamp(obj.value(QStringLiteral("baseIso")).toInt(800), 100, 12800);
    p.colorTempK = finiteClamp(obj.value(QStringLiteral("colorTempK")).toDouble(5600.0), 2000.0, 12000.0, 5600.0);
    p.tint = finiteClamp(obj.value(QStringLiteral("tint")).toDouble(0.0), -100.0, 100.0, 0.0);
    p.highlightRecovery = finiteClamp(obj.value(QStringLiteral("highlightRecovery")).toDouble(0.0), 0.0, 1.0, 0.0);
    p.shadowLift = finiteClamp(obj.value(QStringLiteral("shadowLift")).toDouble(0.0), -1.0, 1.0, 0.0);
    p.contrast = finiteClamp(obj.value(QStringLiteral("contrast")).toDouble(0.0), -1.0, 1.0, 0.0);
    p.saturation = finiteClamp(obj.value(QStringLiteral("saturation")).toDouble(1.0), 0.0, 2.0, 1.0);
    const int g = obj.value(QStringLiteral("decodeGamma")).toInt(0);
    if (g >= 0 && g <= static_cast<int>(RawGammaSpace::RedLog3G10))
        p.decodeGamma = static_cast<RawGammaSpace>(g);
    const int cs = obj.value(QStringLiteral("colorSpace")).toInt(0);
    if (cs >= 0 && cs <= static_cast<int>(RawColorSpace::ACEScg))
        p.colorSpace = static_cast<RawColorSpace>(cs);
    return p;
}

QImage developFrame(const QImage &src, const CameraRawParams &params)
{
    if (src.isNull() || params.isDefault())
        return src;

    double wbR = 1.0, wbG = 1.0, wbB = 1.0;
    computeWhiteBalanceGains(params.colorTempK, params.tint, wbR, wbG, wbB);
    const double isoRatio = static_cast<double>(std::max(1, params.iso))
                          / static_cast<double>(std::max(1, params.baseIso));
    const double exposureGain = std::pow(2.0, std::clamp(params.exposureEv, -5.0, 5.0)) * isoRatio;

    const QImage::Format origFmt = src.format();
    const bool is16Bit = (origFmt == QImage::Format_RGBA64
                       || origFmt == QImage::Format_RGBA64_Premultiplied);

    if (is16Bit) {
        QImage out = (origFmt == QImage::Format_RGBA64)
                         ? src.copy()
                         : src.convertToFormat(QImage::Format_RGBA64);
        constexpr double kInv65535 = 1.0 / 65535.0;
        for (int y = 0; y < out.height(); ++y) {
            QRgba64 *line = reinterpret_cast<QRgba64 *>(out.scanLine(y));
            for (int x = 0; x < out.width(); ++x) {
                const QRgba64 px = line[x];
                double r = px.red() * kInv65535;
                double g = px.green() * kInv65535;
                double b = px.blue() * kInv65535;
                developPixelLinear(r, g, b, params, wbR, wbG, wbB, exposureGain);
                const quint16 r16 = static_cast<quint16>(std::clamp(std::lround(r * 65535.0), 0L, 65535L));
                const quint16 g16 = static_cast<quint16>(std::clamp(std::lround(g * 65535.0), 0L, 65535L));
                const quint16 b16 = static_cast<quint16>(std::clamp(std::lround(b * 65535.0), 0L, 65535L));
                line[x] = QRgba64::fromRgba64(r16, g16, b16, px.alpha());
            }
        }
        return (origFmt == QImage::Format_RGBA64_Premultiplied)
                   ? out.convertToFormat(QImage::Format_RGBA64_Premultiplied)
                   : out;
    }

    QImage out = src.convertToFormat(QImage::Format_RGBA8888);
    constexpr double kInv255 = 1.0 / 255.0;
    for (int y = 0; y < out.height(); ++y) {
        uchar *line = out.scanLine(y);
        for (int x = 0; x < out.width(); ++x) {
            uchar *p = line + x * 4;
            double r = p[0] * kInv255;
            double g = p[1] * kInv255;
            double b = p[2] * kInv255;
            developPixelLinear(r, g, b, params, wbR, wbG, wbB, exposureGain);
            p[0] = static_cast<uchar>(std::clamp(std::lround(r * 255.0), 0L, 255L));
            p[1] = static_cast<uchar>(std::clamp(std::lround(g * 255.0), 0L, 255L));
            p[2] = static_cast<uchar>(std::clamp(std::lround(b * 255.0), 0L, 255L));
            // p[3] alpha preserved bit-exact
        }
    }
    return (origFmt == QImage::Format_RGBA8888) ? out : out.convertToFormat(origFmt);
}

bool isRawExtension(const QString &filePath)
{
    const QString ext = QFileInfo(filePath).suffix().toLower();
    static const QStringList kRawExts = {
        QStringLiteral("dng"),  QStringLiteral("braw"), QStringLiteral("r3d"),
        QStringLiteral("crm"),  QStringLiteral("ari"),  QStringLiteral("arx"),
        QStringLiteral("exr"),  QStringLiteral("cr2"),  QStringLiteral("cr3"),
        QStringLiteral("nef"),  QStringLiteral("arw"),  QStringLiteral("raf")
    };
    return kRawExts.contains(ext);
}

bool applyCameraRawToClip(Timeline *timeline, int videoTrackIndex, int clipIndex,
                          const CameraRawParams &params)
{
    if (!timeline || videoTrackIndex < 0 || videoTrackIndex >= timeline->videoTracks().size())
        return false;
    TimelineTrack *track = timeline->videoTracks().at(videoTrackIndex);
    if (!track || clipIndex < 0 || clipIndex >= track->clipCount())
        return false;
    QVector<ClipInfo> list = track->clips();
    if (list[clipIndex].cameraRaw == params)
        return true;
    list[clipIndex].cameraRaw = params;
    track->setClips(list);
    timeline->saveUndoState(QStringLiteral("Camera RAW を変更"));
    return true;
}

} // namespace cameraraw
