#include "VideoEffectRef.h"
#include "EffectParamSchema.h"
#include "FractalNoise.h"
#include "WarpDistortion.h"
#include <QPainter>
#include <QTransform>
#include <QtMath>
#include <QRandomGenerator>
#include <algorithm>
#include <cmath>
#include <cstdint>

// Frozen from VideoEffect.cpp for Phase 1. Keep these scalar kernels independent
// of production optimizations and production test switches.
namespace veditor_ref {
namespace {

class ScalarEffects
{
public:
    static QImage applyColorCorrection(const QImage &input, const ColorCorrection &cc);
    static QImage applyHslSecondary(const QImage &input, const HslSecondaryGrade &hsl);
    static QImage applyRgbLumaCurves(const QImage &input, const ClipCurveData &curves);
    static QImage applyEffect(const QImage &input, const VideoEffect &effect);
    static QImage applyEffectStack(const QImage &input, const ColorCorrection &cc,
                                   const QVector<VideoEffect> &effects);
    static QImage blendEffectMask(const QImage &before, const QImage &after,
                                  QVector<Mask> masks);

private:
    static QImage applyRgbLumaCurves(const QImage &input, const QVector<QVector<int>> &curves);
    static void adjustTemperatureTint(QImage &img, double temperature, double tint);
    static void logToRec709Gamut(int input, float &r, float &g, float &b);
    static QImage applyWarpWave(const QImage &input, const VideoEffect &effect);
    static QImage applyWarpRipple(const QImage &input, const VideoEffect &effect);
    static QImage applyWarpSpherize(const QImage &input, const VideoEffect &effect);
    static QImage applyWarpFisheye(const QImage &input, const VideoEffect &effect);
    static QImage applyWarpPinch(const QImage &input, const VideoEffect &effect);
    static QImage applyLogToRec709(const QImage &input, const VideoEffect &effect);
    static void adjustBrightnessContrast(QImage &img, double brightness, double contrast);
    static void adjustSaturation(QImage &img, double saturation);
    static void adjustHue(QImage &img, double hue);
    static void adjustGamma(QImage &img, double gamma);
    static void adjustHighlightsShadows(QImage &img, double highlights, double shadows);
    static void adjustExposure(QImage &img, double exposure);

    static QImage applyBlur(const QImage &img, double radius);
    static QImage applySharpen(const QImage &img, double amount);
    static QImage applyMosaic(const QImage &img, double blockSize);
    static QImage applyLumaKey(const QImage &img, double lower, double upper, double softness);
    static QImage applyColorKey(const QImage &img, QColor color, double tolerance, double softness);
    static QImage applyChromaKey(const QImage &img, QColor keyColor,
                                  double tolerance, double softness);
    static QImage applyVignette(const QImage &img, double intensity, double radius);
    static QImage applySepia(const QImage &img, double intensity);
    static QImage applyGrayscale(const QImage &img);
    static QImage applyInvert(const QImage &img);
    static QImage applyNoise(const QImage &img, double amount);
    static QImage applyDisplacementMap(const QImage &img, double hAmt, double vAmt, int mode);
    static QImage applyFractalNoise(const QImage &img, double scale, int octaves, double evolution);
    static QImage applyGaussianBlur(const QImage &img, double radius);
    static QImage applyDirectionalBlur(const QImage &img, double angleDegrees, double lengthPx);
    static QImage applyRadialBlur(const QImage &img, double amount, int mode);
    static QImage applyGlow(const QImage &img, double threshold, double radius, double intensity);
    static QImage applyFindEdges(const QImage &img, double intensity);
    static QImage applyEmboss(const QImage &img, double angleDegrees, double amount);
    static QImage applyPosterize(const QImage &img, double levels);
    static QImage applyThreshold(const QImage &img, double level);
    static QImage applySolarize(const QImage &img, double threshold);
    static QImage applyLevels(const QImage &img, double inputBlack, double inputWhite, double gamma);
    static QImage applyTint(const QImage &img, double amount, QColor highlightTint);
    static QImage applyBlackWhite(const QImage &img, double redWeight, double greenWeight, double blueWeight);
    static QImage applyExposureEffect(const QImage &img, double stops);
    static QImage applyHueSaturation(const QImage &img, double hueDegrees, double saturation, double lightness);
    static QImage applyRGBSplit(const QImage &img, double offsetX, double offsetY);
    static QImage applyWaveWarp(const QImage &img, double amplitude, double wavelength, double phaseDegrees);
    static QImage applyRipple(const QImage &img, double amplitude, double wavelength, double phaseDegrees);
    static QImage applyGlitchVHS(const QImage &img, double intensity, double blockHeight, double seed);
    static QImage applyGradientRamp(const QImage &img, int type, double angleDegrees, double opacity, QColor startColor);
    static QImage applyFill(const QImage &img, QColor fillColor, double opacity);
    static QImage applyBloom(const QImage &img, double threshold, double radius, double intensity);
    static QImage applyScanlines(const QImage &img, double lineSpacing, double darkness, double opacity);
    static QImage applyHalftone(const QImage &img, double dotSize, double angleDegrees);
    static QImage applyCurves(const QImage &img, double shadows, double highlights, double midContrast);
    static QImage applyChannelMixer(const QImage &img, double redFromRed, double greenFromGreen, double blueFromBlue);
    static QImage applyVibrance(const QImage &img, double vibrance);
    static QImage applyPhotoFilter(const QImage &img, QColor filterColor, double density);
    static QImage applyTritone(const QImage &img, QColor shadowColor, double blend);
    static QImage applyBrightnessContrastEffect(const QImage &img, double brightness, double contrast);
    static QImage applyBulge(const QImage &img, double amount, double radius);
    static QImage applyTwirl(const QImage &img, double angleDegrees, double radius);
    static QImage applyFlip(const QImage &img, int mode);
    static QImage applyMirror(const QImage &img, int mode);
    static QImage applyPolarCoordinates(const QImage &img, int type, double amount);
    static QImage applyMotionTile(const QImage &img, int tilesX, int tilesY, bool mirrorEdges);
    static QImage applyCornerPinSimple(const QImage &img, double horizontalTilt, double verticalTilt);
    static QImage applyLensDistortion(const QImage &img, const VideoEffect &effect);
    static QImage applyFilmGrain(const QImage &img, double amount, int size,
                                 double colorAmount, bool seedPerFrame);
};

// --- Helpers ---

static inline int clamp255(int v) { return qBound(0, v, 255); }
static inline int clamp255d(double v) { return qBound(0, static_cast<int>(std::round(v)), 255); }
static inline double luma709(int r, int g, int b) { return 0.2126 * r + 0.7152 * g + 0.0722 * b; }
static inline double smoothstep(double t)
{
    t = qBound(0.0, t, 1.0);
    return t * t * (3.0 - 2.0 * t);
}

static inline double smoothstepEdges(double edge0, double edge1, double x)
{
    if (edge1 <= edge0)
        return x < edge0 ? 0.0 : 1.0;
    return smoothstep((x - edge0) / (edge1 - edge0));
}

static inline bool nearPointValue(double a, double b)
{
    return std::abs(a - b) <= 1e-9;
}

static inline bool nearUnitValue(double a, double b)
{
    return std::abs(a - b) <= 1e-9;
}

static inline void rgbToHsl01(double r, double g, double b,
                              double &h, double &s, double &l)
{
    const double maxC = std::max({ r, g, b });
    const double minC = std::min({ r, g, b });
    l = (maxC + minC) * 0.5;
    h = 0.0;
    s = 0.0;
    if (maxC > minC) {
        const double d = maxC - minC;
        s = (l > 0.5) ? d / (2.0 - maxC - minC) : d / (maxC + minC);
        if (maxC == r)
            h = (g - b) / d + (g < b ? 6.0 : 0.0);
        else if (maxC == g)
            h = (b - r) / d + 2.0;
        else
            h = (r - g) / d + 4.0;
        h /= 6.0;
    }
}

static inline double rgbSaturation01(int r, int g, int b)
{
    const int maxC = std::max({ r, g, b });
    const int minC = std::min({ r, g, b });
    return static_cast<double>(maxC - minC) / 255.0;
}

static inline QRgb sampleArgbPixel(const QImage &img, int x, int y)
{
    const int sx = qBound(0, x, img.width() - 1);
    const int sy = qBound(0, y, img.height() - 1);
    const QRgb *line = reinterpret_cast<const QRgb*>(img.constScanLine(sy));
    return line[sx];
}

static inline std::uint32_t glitchHash(int row, int seed)
{
    std::uint32_t x = static_cast<std::uint32_t>(row) * 0x45d9f3bu
                    ^ static_cast<std::uint32_t>(seed) * 0x9e3779b9u;
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    x ^= x >> 16;
    return x;
}

static inline std::uint32_t grainHash(std::uint32_t value)
{
    value ^= value >> 16;
    value *= 0x7feb352du;
    value ^= value >> 15;
    value *= 0x846ca68bu;
    value ^= value >> 16;
    return value;
}

static std::uint32_t grainImageSeed(const QImage &image)
{
    std::uint32_t hash = 2166136261u;
    hash = (hash ^ static_cast<std::uint32_t>(image.width())) * 16777619u;
    hash = (hash ^ static_cast<std::uint32_t>(image.height())) * 16777619u;
    for (int y = 0; y < image.height(); ++y) {
        const QRgb *line = reinterpret_cast<const QRgb *>(image.constScanLine(y));
        for (int x = 0; x < image.width(); ++x)
            hash = (hash ^ static_cast<std::uint32_t>(line[x])) * 16777619u;
    }
    return grainHash(hash);
}

static inline void addPremultipliedArgbSample(const QImage &img, int x, int y,
                                              double &rSum, double &gSum,
                                              double &bSum, double &aSum)
{
    const QRgb px = sampleArgbPixel(img, x, y);
    const double alpha = static_cast<double>(qAlpha(px));
    const double alphaWeight = alpha / 255.0;
    rSum += qRed(px) * alphaWeight;
    gSum += qGreen(px) * alphaWeight;
    bSum += qBlue(px) * alphaWeight;
    aSum += alpha;
}

static inline QRgb rgbaFromPremultipliedAverages(double r, double g,
                                                 double b, double a)
{
    if (a <= 0.0)
        return qRgba(0, 0, 0, 0);

    const double invAlpha = 255.0 / a;
    return qRgba(clamp255d(r * invAlpha),
                 clamp255d(g * invAlpha),
                 clamp255d(b * invAlpha),
                 clamp255d(a));
}

static inline QRgb rgbaFromPremultipliedSums(double rSum, double gSum,
                                             double bSum, double aSum,
                                             double sampleCount)
{
    return rgbaFromPremultipliedAverages(rSum / sampleCount,
                                         gSum / sampleCount,
                                         bSum / sampleCount,
                                         aSum / sampleCount);
}

static QVector<double> boxBlurRgbBuffer(const QVector<double> &src, int w, int h, int radius)
{
    if (radius <= 0 || w <= 0 || h <= 0)
        return src;

    QVector<double> tmp(src.size(), 0.0);
    QVector<double> dst(src.size(), 0.0);

    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            double sums[3] = { 0.0, 0.0, 0.0 };
            int count = 0;
            for (int kx = -radius; kx <= radius; ++kx) {
                const int sx = qBound(0, x + kx, w - 1);
                const int idx = (y * w + sx) * 3;
                sums[0] += src[idx];
                sums[1] += src[idx + 1];
                sums[2] += src[idx + 2];
                ++count;
            }
            const int dstIdx = (y * w + x) * 3;
            tmp[dstIdx] = sums[0] / count;
            tmp[dstIdx + 1] = sums[1] / count;
            tmp[dstIdx + 2] = sums[2] / count;
        }
    }

    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            double sums[3] = { 0.0, 0.0, 0.0 };
            int count = 0;
            for (int ky = -radius; ky <= radius; ++ky) {
                const int sy = qBound(0, y + ky, h - 1);
                const int idx = (sy * w + x) * 3;
                sums[0] += tmp[idx];
                sums[1] += tmp[idx + 1];
                sums[2] += tmp[idx + 2];
                ++count;
            }
            const int dstIdx = (y * w + x) * 3;
            dst[dstIdx] = sums[0] / count;
            dst[dstIdx + 1] = sums[1] / count;
            dst[dstIdx + 2] = sums[2] / count;
        }
    }

    return dst;
}

QVector<QPointF> identityPoints()
{
    return { QPointF(0.0, 0.0), QPointF(255.0, 255.0) };
}

static QVector<QPointF> sanitizedCurvePoints(const QVector<QPointF> &input)
{
    QVector<QPointF> pts = input;
    if (pts.size() < 2)
        return identityPoints();

    std::sort(pts.begin(), pts.end(),
              [](const QPointF &a, const QPointF &b) { return a.x() < b.x(); });
    pts.first().setX(0.0);
    pts.last().setX(255.0);
    for (QPointF &p : pts) {
        p.setX(std::clamp(p.x(), 0.0, 255.0));
        p.setY(std::clamp(p.y(), 0.0, 255.0));
    }
    return pts;
}

static QVector<int> buildCurveLut(const QVector<QPointF> &input)
{
    QVector<int> out(256);
    const QVector<QPointF> pts = sanitizedCurvePoints(input);
    if (pts.size() < 2) {
        for (int x = 0; x < 256; ++x)
            out[x] = x;
        return out;
    }

    auto getPoint = [&](int idx) -> QPointF {
        const qsizetype n = pts.size();
        if (idx < 0)
            return QPointF(2.0 * pts[0].x() - pts[1].x(),
                           2.0 * pts[0].y() - pts[1].y());
        if (idx >= n)
            return QPointF(2.0 * pts[n - 1].x() - pts[n - 2].x(),
                           2.0 * pts[n - 1].y() - pts[n - 2].y());
        return pts[idx];
    };

    auto evalSegment = [&](int seg, double t) -> QPointF {
        const QPointF p0 = getPoint(seg - 1);
        const QPointF p1 = getPoint(seg);
        const QPointF p2 = getPoint(seg + 1);
        const QPointF p3 = getPoint(seg + 2);
        const double t2 = t * t;
        const double t3 = t2 * t;
        const double xv = 0.5 * ((2.0 * p1.x())
            + (-p0.x() + p2.x()) * t
            + (2.0 * p0.x() - 5.0 * p1.x() + 4.0 * p2.x() - p3.x()) * t2
            + (-p0.x() + 3.0 * p1.x() - 3.0 * p2.x() + p3.x()) * t3);
        const double yv = 0.5 * ((2.0 * p1.y())
            + (-p0.y() + p2.y()) * t
            + (2.0 * p0.y() - 5.0 * p1.y() + 4.0 * p2.y() - p3.y()) * t2
            + (-p0.y() + 3.0 * p1.y() - 3.0 * p2.y() + p3.y()) * t3);
        return QPointF(xv, yv);
    };

    constexpr int samplesPerSeg = 64;
    const int nSeg = static_cast<int>(pts.size() - 1);
    QVector<QPointF> samples;
    samples.reserve(nSeg * samplesPerSeg + 1);
    for (int s = 0; s < nSeg; ++s) {
        for (int i = 0; i < samplesPerSeg; ++i)
            samples.append(evalSegment(s, static_cast<double>(i) / samplesPerSeg));
    }
    samples.append(pts.last());

    std::sort(samples.begin(), samples.end(),
              [](const QPointF &a, const QPointF &b) { return a.x() < b.x(); });

    int sIdx = 0;
    for (int x = 0; x < 256; ++x) {
        const double xd = static_cast<double>(x);
        while (sIdx + 1 < samples.size() - 1 && samples[sIdx + 1].x() < xd)
            ++sIdx;
        double y = samples[sIdx].y();
        if (sIdx + 1 < samples.size() && samples[sIdx + 1].x() > samples[sIdx].x()) {
            double t = (xd - samples[sIdx].x())
                       / (samples[sIdx + 1].x() - samples[sIdx].x());
            t = std::clamp(t, 0.0, 1.0);
            y = samples[sIdx].y() + t * (samples[sIdx + 1].y() - samples[sIdx].y());
        }
        out[x] = std::clamp(static_cast<int>(std::lround(y)), 0, 255);
    }
    out[0] = std::clamp(static_cast<int>(std::lround(pts.first().y())), 0, 255);
    out[255] = std::clamp(static_cast<int>(std::lround(pts.last().y())), 0, 255);
    return out;
}

static bool isIdentityPointSet(const QVector<QPointF> &pts)
{
    const QVector<QPointF> clean = sanitizedCurvePoints(pts);
    return clean.size() == 2
        && nearPointValue(clean[0].x(), 0.0)
        && nearPointValue(clean[0].y(), 0.0)
        && nearPointValue(clean[1].x(), 255.0)
        && nearPointValue(clean[1].y(), 255.0);
}

static bool isIdentityLut(const QVector<int> &lut)
{
    if (lut.size() != 256)
        return false;
    for (int i = 0; i < 256; ++i) {
        if (lut[i] != i)
            return false;
    }
    return true;
}

static double sampleCurveLutLinear(const QVector<int> &lut, double coord01)
{
    if (lut.size() != 256)
        return std::clamp(coord01, 0.0, 1.0);

    const double texel = std::clamp(coord01, 0.0, 1.0) * 256.0 - 0.5;
    if (texel <= 0.0)
        return std::clamp(lut[0] / 255.0, 0.0, 1.0);
    if (texel >= 255.0)
        return std::clamp(lut[255] / 255.0, 0.0, 1.0);

    const int i0 = std::clamp(static_cast<int>(std::floor(texel)), 0, 255);
    const int i1 = std::clamp(i0 + 1, 0, 255);
    const double t = texel - i0;
    const double v0 = std::clamp(lut[i0] / 255.0, 0.0, 1.0);
    const double v1 = std::clamp(lut[i1] / 255.0, 0.0, 1.0);
    return v0 + (v1 - v0) * t;
}

bool curvesAreIdentity(const ClipCurveData &curves)
{
    const auto &points = curves.points;
    if (points.isEmpty())
        return true;
    for (int i = 0; i < ClipCurveData::ChannelCount; ++i) {
        if (i >= points.size()) {
            continue;
        }
        if (!isIdentityPointSet(points[i]))
            return false;
    }
    return true;
}

QVector<QVector<int>> curveLuts(const ClipCurveData &curves)
{
    QVector<QVector<int>> out;
    out.reserve(ClipCurveData::ChannelCount);
    for (int i = 0; i < ClipCurveData::ChannelCount; ++i) {
        const auto points = i < curves.points.size() ? sanitizedCurvePoints(curves.points[i])
                                                     : identityPoints();
        out.append(buildCurveLut(points));
    }
    return out;
}

bool hslHasAdjustment(const HslSecondaryGrade &hsl)
{
    return !nearUnitValue(hsl.liftR, 0.0) || !nearUnitValue(hsl.liftG, 0.0)
        || !nearUnitValue(hsl.liftB, 0.0) || !nearUnitValue(hsl.gammaR, 1.0)
        || !nearUnitValue(hsl.gammaG, 1.0) || !nearUnitValue(hsl.gammaB, 1.0)
        || !nearUnitValue(hsl.gainR, 1.0) || !nearUnitValue(hsl.gainG, 1.0)
        || !nearUnitValue(hsl.gainB, 1.0);
}

// ===== Color Correction Processing =====

QImage ScalarEffects::applyColorCorrection(const QImage &input, const ColorCorrection &cc)
{
    if (cc.isDefault()) return input;
    QImage img = input.convertToFormat(QImage::Format_RGB888);

    const bool hasWarp = !cc.hueSatWarp.isDefault();
    const bool hasLog = cc.logShadowR != 0.0 || cc.logShadowG != 0.0 || cc.logShadowB != 0.0
                     || cc.logMidR != 0.0 || cc.logMidG != 0.0 || cc.logMidB != 0.0
                     || cc.logHighR != 0.0 || cc.logHighG != 0.0 || cc.logHighB != 0.0;

    if (cc.exposure != 0.0)
        adjustExposure(img, cc.exposure);
    if (cc.brightness != 0.0 || cc.contrast != 0.0)
        adjustBrightnessContrast(img, cc.brightness, cc.contrast);
    if (cc.highlights != 0.0 || cc.shadows != 0.0)
        adjustHighlightsShadows(img, cc.highlights, cc.shadows);
    if (!hasLog && !hasWarp && cc.saturation != 0.0)
        adjustSaturation(img, cc.saturation);
    if (cc.hue != 0.0)
        adjustHue(img, cc.hue);
    if (!hasLog && !hasWarp && (cc.temperature != 0.0 || cc.tint != 0.0))
        adjustTemperatureTint(img, cc.temperature, cc.tint);
    if (cc.gamma != 1.0)
        adjustGamma(img, cc.gamma);

    // Lift/Gamma/Gain followed by Log range wheels — must match GLSL
    // applyLiftGammaGain() and applyLogWheels().
    const bool hasOffset = cc.offsetR != 0.0 || cc.offsetG != 0.0 || cc.offsetB != 0.0;
    const bool hasLGG = hasOffset || cc.liftR != 0.0 || cc.liftG != 0.0 || cc.liftB != 0.0
                     || cc.gammaR != 0.0 || cc.gammaG != 0.0 || cc.gammaB != 0.0
                     || cc.gainR != 0.0 || cc.gainG != 0.0 || cc.gainB != 0.0;
    if (hasLGG || hasLog) {
        auto smoothstep = [](double edge0, double edge1, double value) {
            const double t = qBound(0.0, (value - edge0) / (edge1 - edge0), 1.0);
            return t * t * (3.0 - 2.0 * t);
        };
        const int w = img.width(), h = img.height();
        for (int y = 0; y < h; ++y) {
            uint8_t *line = img.scanLine(y);
            for (int x = 0; x < w; ++x) {
                double r = line[x * 3 + 0] / 255.0;
                double g = line[x * 3 + 1] / 255.0;
                double b = line[x * 3 + 2] / 255.0;

                if (hasLGG) {
                    // Stage 1 — Lift: additive offset (matches GLSL: color + uLift where uLift = liftR*0.5)
                    r += cc.liftR * 0.5;
                    g += cc.liftG * 0.5;
                    b += cc.liftB * 0.5;

                    // Offset uses the same Stage 1 scale as lift: uniform across
                    // shadows and highlights, before the gamma/gain transforms.
                    if (hasOffset) {
                        r += cc.offsetR * 0.5;
                        g += cc.offsetG * 0.5;
                        b += cc.offsetB * 0.5;
                    }

                    // Stage 2 — Gamma: power curve; internalGamma = pow(2, gammaR) — matches GPU contract
                    // cc.gammaR in [-1,1], neutral=0 → internalGamma=1 → identity pow(in,1)
                    double igR = std::max(std::pow(2.0, cc.gammaR), 1e-3);
                    double igG = std::max(std::pow(2.0, cc.gammaG), 1e-3);
                    double igB = std::max(std::pow(2.0, cc.gammaB), 1e-3);
                    r = std::pow(std::max(r, 0.0), 1.0 / igR);
                    g = std::pow(std::max(g, 0.0), 1.0 / igG);
                    b = std::pow(std::max(b, 0.0), 1.0 / igB);

                    // Stage 3 — Gain: multiplicative scaling; matches GPU pow(2, gainR*2)
                    // cc.gainR in [-1,1], neutral=0 → factor=1 → identity
                    r *= std::pow(2.0, cc.gainR * 2.0);
                    g *= std::pow(2.0, cc.gainG * 2.0);
                    b *= std::pow(2.0, cc.gainB * 2.0);
                }

                if (hasLog) {
                    r = qBound(0.0, r, 1.0);
                    g = qBound(0.0, g, 1.0);
                    b = qBound(0.0, b, 1.0);
                    const double luminance = 0.2126 * r + 0.7152 * g + 0.0722 * b;
                    const double wS = 1.0 - smoothstep(0.15, 0.45, luminance);
                    const double wH = smoothstep(0.55, 0.85, luminance);
                    const double wM = qBound(0.0, 1.0 - wS - wH, 1.0);
                    r += 0.5 * (wS * cc.logShadowR + wM * cc.logMidR + wH * cc.logHighR);
                    g += 0.5 * (wS * cc.logShadowG + wM * cc.logMidG + wH * cc.logHighG);
                    b += 0.5 * (wS * cc.logShadowB + wM * cc.logMidB + wH * cc.logHighB);
                }

                line[x * 3 + 0] = static_cast<uint8_t>(qBound(0.0, r, 1.0) * 255.0);
                line[x * 3 + 1] = static_cast<uint8_t>(qBound(0.0, g, 1.0) * 255.0);
                line[x * 3 + 2] = static_cast<uint8_t>(qBound(0.0, b, 1.0) * 255.0);
            }
        }
    }

    if (hasWarp) {
        for (int y = 0; y < img.height(); ++y) {
            uchar *line = img.scanLine(y);
            for (int x = 0; x < img.width(); ++x) {
                float r = line[3*x] / 255.0f;
                float g = line[3*x+1] / 255.0f;
                float b = line[3*x+2] / 255.0f;
                colorwarper::apply(r, g, b, cc.hueSatWarp);
                line[3*x] = static_cast<uchar>(std::clamp(r, 0.0f, 1.0f) * 255.0f + 0.5f);
                line[3*x+1] = static_cast<uchar>(std::clamp(g, 0.0f, 1.0f) * 255.0f + 0.5f);
                line[3*x+2] = static_cast<uchar>(std::clamp(b, 0.0f, 1.0f) * 255.0f + 0.5f);
            }
        }
    }

    if ((hasLog || hasWarp) && cc.saturation != 0.0)
        adjustSaturation(img, cc.saturation);
    if ((hasLog || hasWarp) && (cc.temperature != 0.0 || cc.tint != 0.0))
        adjustTemperatureTint(img, cc.temperature, cc.tint);

    return img;
}

QImage ScalarEffects::applyHslSecondary(const QImage &input,
                                               const HslSecondaryGrade &hsl)
{
    if (!hsl.enabled || !hslHasAdjustment(hsl))
        return input;

    QImage img = input.convertToFormat(QImage::Format_RGBA8888);
    const double hueCenter = std::fmod(std::fmod(hsl.hueCenter, 360.0) + 360.0, 360.0);
    const double hueRange = std::clamp(hsl.hueRange, 0.0, 180.0);
    const double softness = std::clamp(hsl.softness, 0.0, 50.0);
    const double satMin = std::clamp(hsl.satMin, 0.0, 1.0);
    const double satMax = std::clamp(hsl.satMax, 0.0, 1.0);
    const double lumaMin = std::clamp(hsl.lumaMin, 0.0, 1.0);
    const double lumaMax = std::clamp(hsl.lumaMax, 0.0, 1.0);
    const double satEdge = softness * 0.01;

    for (int y = 0; y < img.height(); ++y) {
        uchar *line = img.scanLine(y);
        for (int x = 0; x < img.width(); ++x) {
            uchar *px = line + x * 4;
            const double r0 = px[0] / 255.0;
            const double g0 = px[1] / 255.0;
            const double b0 = px[2] / 255.0;

            double hh = 0.0;
            double ss = 0.0;
            double ll = 0.0;
            rgbToHsl01(r0, g0, b0, hh, ss, ll);

            double hDist = std::abs(hh * 360.0 - hueCenter);
            hDist = std::min(hDist, 360.0 - hDist);
            const double hWeight = 1.0 - smoothstepEdges(hueRange - softness,
                                                         hueRange + softness,
                                                         hDist);
            const double sWeight = smoothstepEdges(satMin - satEdge, satMin, ss)
                * (1.0 - smoothstepEdges(satMax, satMax + satEdge, ss));
            const double lWeight = smoothstepEdges(lumaMin - satEdge, lumaMin, ll)
                * (1.0 - smoothstepEdges(lumaMax, lumaMax + satEdge, ll));
            const double qMask = std::clamp(hWeight * sWeight * lWeight, 0.0, 1.0);
            if (qMask <= 0.0)
                continue;

            double r = r0 + hsl.liftR;
            double g = g0 + hsl.liftG;
            double b = b0 + hsl.liftB;
            r = std::pow(std::max(r, 0.0), 1.0 / std::max(hsl.gammaR, 1e-3));
            g = std::pow(std::max(g, 0.0), 1.0 / std::max(hsl.gammaG, 1e-3));
            b = std::pow(std::max(b, 0.0), 1.0 / std::max(hsl.gammaB, 1e-3));
            r *= hsl.gainR;
            g *= hsl.gainG;
            b *= hsl.gainB;

            const double outR = r0 + (r - r0) * qMask;
            const double outG = g0 + (g - g0) * qMask;
            const double outB = b0 + (b - b0) * qMask;
            px[0] = static_cast<uchar>(clamp255d(outR * 255.0));
            px[1] = static_cast<uchar>(clamp255d(outG * 255.0));
            px[2] = static_cast<uchar>(clamp255d(outB * 255.0));
        }
    }
    return img;
}

QImage ScalarEffects::applyRgbLumaCurves(const QImage &input,
                                                const ClipCurveData &curves)
{
    if (curvesAreIdentity(curves))
        return input;
    return applyRgbLumaCurves(input, curveLuts(curves));
}

QImage ScalarEffects::applyRgbLumaCurves(const QImage &input,
                                                const QVector<QVector<int>> &curves)
{
    if (curves.size() < ClipCurveData::ChannelCount)
        return input;
    if (isIdentityLut(curves[ClipCurveData::ChannelR])
        && isIdentityLut(curves[ClipCurveData::ChannelG])
        && isIdentityLut(curves[ClipCurveData::ChannelB])
        && isIdentityLut(curves[ClipCurveData::ChannelLuma])) {
        return input;
    }

    QImage img = input.convertToFormat(QImage::Format_RGBA8888);
    for (int y = 0; y < img.height(); ++y) {
        uchar *line = img.scanLine(y);
        for (int x = 0; x < img.width(); ++x) {
            uchar *px = line + x * 4;
            double r = sampleCurveLutLinear(curves[ClipCurveData::ChannelR],
                                            px[0] / 255.0);
            double g = sampleCurveLutLinear(curves[ClipCurveData::ChannelG],
                                            px[1] / 255.0);
            double b = sampleCurveLutLinear(curves[ClipCurveData::ChannelB],
                                            px[2] / 255.0);

            const double y709 = std::clamp(0.299 * r + 0.587 * g + 0.114 * b,
                                           0.0, 1.0);
            const double yCurved =
                sampleCurveLutLinear(curves[ClipCurveData::ChannelLuma], y709);
            const double dy = yCurved - y709;
            r += dy;
            g += dy;
            b += dy;

            px[0] = static_cast<uchar>(clamp255d(r * 255.0));
            px[1] = static_cast<uchar>(clamp255d(g * 255.0));
            px[2] = static_cast<uchar>(clamp255d(b * 255.0));
        }
    }
    return img;
}

void ScalarEffects::adjustBrightnessContrast(QImage &img, double brightness, double contrast)
{
    uint8_t lut[256];
    double bFactor = brightness * 2.55;
    double cFactor = (100.0 + contrast) / 100.0;
    cFactor *= cFactor;

    for (int i = 0; i < 256; ++i) {
        double v = i + bFactor;
        v = ((v / 255.0 - 0.5) * cFactor + 0.5) * 255.0;
        lut[i] = static_cast<uint8_t>(clamp255(static_cast<int>(v)));
    }

    for (int y = 0; y < img.height(); ++y) {
        uint8_t *line = img.scanLine(y);
        int bytes = img.width() * 3;
        for (int x = 0; x < bytes; ++x)
            line[x] = lut[line[x]];
    }
}

void ScalarEffects::adjustSaturation(QImage &img, double saturation)
{
    double factor = (saturation + 100.0) / 100.0;
    for (int y = 0; y < img.height(); ++y) {
        uint8_t *line = img.scanLine(y);
        for (int x = 0; x < img.width(); ++x) {
            int idx = x * 3;
            int r = line[idx], g = line[idx + 1], b = line[idx + 2];
            double lum = 0.2126 * r + 0.7152 * g + 0.0722 * b;
            line[idx]     = clamp255d(lum + factor * (r - lum));
            line[idx + 1] = clamp255d(lum + factor * (g - lum));
            line[idx + 2] = clamp255d(lum + factor * (b - lum));
        }
    }
}

void ScalarEffects::adjustHue(QImage &img, double hue)
{
    double rad = hue * M_PI / 180.0;
    double cosA = std::cos(rad);
    double sinA = std::sin(rad);

    // Rotation matrix for hue shift in RGB space (Pregibon method)
    double m00 = 0.213 + 0.787 * cosA - 0.213 * sinA;
    double m01 = 0.213 - 0.213 * cosA + 0.143 * sinA;
    double m02 = 0.213 - 0.213 * cosA - 0.787 * sinA;
    double m10 = 0.715 - 0.715 * cosA - 0.715 * sinA;
    double m11 = 0.715 + 0.285 * cosA + 0.140 * sinA;
    double m12 = 0.715 - 0.715 * cosA + 0.715 * sinA;
    double m20 = 0.072 - 0.072 * cosA + 0.928 * sinA;
    double m21 = 0.072 - 0.072 * cosA - 0.283 * sinA;
    double m22 = 0.072 + 0.928 * cosA + 0.072 * sinA;

    for (int y = 0; y < img.height(); ++y) {
        uint8_t *line = img.scanLine(y);
        for (int x = 0; x < img.width(); ++x) {
            int idx = x * 3;
            double r = line[idx], g = line[idx + 1], b = line[idx + 2];
            line[idx]     = clamp255d(m00 * r + m10 * g + m20 * b);
            line[idx + 1] = clamp255d(m01 * r + m11 * g + m21 * b);
            line[idx + 2] = clamp255d(m02 * r + m12 * g + m22 * b);
        }
    }
}

void ScalarEffects::adjustTemperatureTint(QImage &img, double temperature, double tint)
{
    double rShift = temperature * 0.5;   // warm = +red
    double bShift = -temperature * 0.5;  // warm = -blue
    double gShift = -tint * 0.3;         // +tint = -green (magenta)
    double mShift = tint * 0.2;          // +tint = +red/blue (magenta)

    for (int y = 0; y < img.height(); ++y) {
        uint8_t *line = img.scanLine(y);
        for (int x = 0; x < img.width(); ++x) {
            int idx = x * 3;
            line[idx]     = clamp255(line[idx]     + static_cast<int>(rShift + mShift));
            line[idx + 1] = clamp255(line[idx + 1] + static_cast<int>(gShift));
            line[idx + 2] = clamp255(line[idx + 2] + static_cast<int>(bShift + mShift));
        }
    }
}

void ScalarEffects::adjustGamma(QImage &img, double gamma)
{
    uint8_t lut[256];
    double invGamma = 1.0 / gamma;
    for (int i = 0; i < 256; ++i)
        lut[i] = clamp255(static_cast<int>(std::pow(i / 255.0, invGamma) * 255.0));

    for (int y = 0; y < img.height(); ++y) {
        uint8_t *line = img.scanLine(y);
        int bytes = img.width() * 3;
        for (int x = 0; x < bytes; ++x)
            line[x] = lut[line[x]];
    }
}

void ScalarEffects::adjustHighlightsShadows(QImage &img, double highlights, double shadows)
{
    double hFactor = highlights / 100.0;
    double sFactor = shadows / 100.0;

    for (int y = 0; y < img.height(); ++y) {
        uint8_t *line = img.scanLine(y);
        for (int x = 0; x < img.width(); ++x) {
            int idx = x * 3;
            int r = line[idx], g = line[idx + 1], b = line[idx + 2];
            double lum = (0.2126 * r + 0.7152 * g + 0.0722 * b) / 255.0;

            // Smooth weight: highlights affect bright pixels, shadows affect dark
            double hWeight = lum * lum;            // stronger for brighter
            double sWeight = (1.0 - lum) * (1.0 - lum); // stronger for darker

            double adjust = hFactor * hWeight * 100.0 + sFactor * sWeight * 100.0;
            line[idx]     = clamp255(r + static_cast<int>(adjust));
            line[idx + 1] = clamp255(g + static_cast<int>(adjust));
            line[idx + 2] = clamp255(b + static_cast<int>(adjust));
        }
    }
}

void ScalarEffects::adjustExposure(QImage &img, double exposure)
{
    double factor = std::pow(2.0, exposure);
    uint8_t lut[256];
    for (int i = 0; i < 256; ++i)
        lut[i] = clamp255(static_cast<int>(i * factor));

    for (int y = 0; y < img.height(); ++y) {
        uint8_t *line = img.scanLine(y);
        int bytes = img.width() * 3;
        for (int x = 0; x < bytes; ++x)
            line[x] = lut[line[x]];
    }
}

// ===== Video Effect Processing =====

namespace {

double safeUnit(double value, double fallback)
{
    return std::isfinite(value) ? std::clamp(value, 0.0, 1.0) : fallback;
}

QImage applySafeLeaveColor(const QImage &input, const VideoEffect &effect)
{
    if (input.isNull()) return input;
    const bool broadcast = effect.type == VideoEffectType::BroadcastSafe;
    if (broadcast && effect.param1 >= 0.5) return input; // Already 8-bit RGB.
    const double amount = safeUnit(effect.param2, 1.0);
    if (!broadcast && amount == 0.0) return input;
    const double tolerance = safeUnit(effect.param1, 0.15) * 180.0;
    const double targetHue = std::max(0.0, double(effect.keyColor.hsvHueF()) * 360.0);
    QImage result = input.convertToFormat(QImage::Format_ARGB32);
    for (int y = 0; y < result.height(); ++y) {
        auto *row = reinterpret_cast<QRgb *>(result.scanLine(y));
        for (int x = 0; x < result.width(); ++x) {
            const QRgb pixel = row[x];
            if (broadcast) {
                // Full-scale BT.709 Y'CbCr code values: clamp, don't rescale
                // the entire image into studio range (legal pixels stay intact).
                const double luma = luma709(qRed(pixel), qGreen(pixel), qBlue(pixel));
                const double cb = (qBlue(pixel) - luma) / 1.8556;
                const double cr = (qRed(pixel) - luma) / 1.5748;
                const double limit = 112.0 * amount;
                const double Y = std::clamp(luma, 16.0, 235.0);
                const double Cb = std::clamp(cb, -limit, limit);
                const double Cr = std::clamp(cr, -limit, limit);
                if (Y == luma && Cb == cb && Cr == cr) continue;
                const double r = Y + 1.5748 * Cr;
                const double b = Y + 1.8556 * Cb;
                const double g = (Y - 0.2126 * r - 0.0722 * b) / 0.7152;
                row[x] = qRgba(clamp255d(r), clamp255d(g), clamp255d(b), qAlpha(pixel));
            } else {
                const QColor color = QColor::fromRgba(pixel);
                if (color.hsvSaturationF() == 0.0) continue;
                const double distance = std::abs(double(color.hsvHueF()) * 360.0 - targetHue);
                if (std::min(distance, 360.0 - distance) <= tolerance) continue;
                const QColor muted = QColor::fromHsvF(color.hsvHueF(),
                    color.hsvSaturationF() * (1.0 - amount), color.valueF());
                row[x] = qRgba(muted.red(), muted.green(), muted.blue(), qAlpha(pixel));
            }
        }
    }
    return result;
}
} // namespace

QImage ScalarEffects::blendEffectMask(const QImage &before, const QImage &after,
                                             QVector<Mask> masks)
{
    if (masks.isEmpty() || before.isNull()
        || after.isNull() || before.size() != after.size()) return after;

    const double w = before.width(), h = before.height(), shortSide = qMin(w, h);
    for (Mask &mask : masks) {
        mask.rect = QRectF(mask.rect.x() * w, mask.rect.y() * h,
                           mask.rect.width() * w, mask.rect.height() * h);
        for (QPointF &point : mask.points)
            point = QPointF(point.x() * w, point.y() * h);
        mask.feather.amount *= shortSide;
        mask.expansion *= shortSide;
    }
    const QImage coverage = MaskSystem::generateMaskImage(masks, before.size());
    QImage result = before.convertToFormat(QImage::Format_RGBA8888);
    const QImage output = after.convertToFormat(QImage::Format_RGBA8888);
    for (int y = 0; y < result.height(); ++y) {
        uchar *dst = result.scanLine(y);
        const uchar *src = output.constScanLine(y);
        const uchar *alpha = coverage.constScanLine(y);
        for (int x = 0; x < result.width(); ++x)
            for (int c = 0; c < 4; ++c)
                dst[4*x+c] = (dst[4*x+c] * (255-alpha[x]) + src[4*x+c] * alpha[x] + 127) / 255;
    }
    return result;
}

QImage ScalarEffects::applyEffect(const QImage &input, const VideoEffect &effect)
{
    if (!effect.enabled || effect.type == VideoEffectType::None) return input;

    if (effect.hasActiveEffectMask() && !input.isNull()) {
        VideoEffect unmasked = effect;
        unmasked.mask = MaskSystem();
        return blendEffectMask(input, applyEffect(input, unmasked), effect.mask.masks());
    }

    switch (effect.type) {
    case VideoEffectType::BroadcastSafe:
    case VideoEffectType::LeaveColor: return applySafeLeaveColor(input, effect);
    case VideoEffectType::WarpWave: return applyWarpWave(input, effect);
    case VideoEffectType::WarpRipple: return applyWarpRipple(input, effect);
    case VideoEffectType::WarpSpherize: return applyWarpSpherize(input, effect);
    case VideoEffectType::WarpFisheye: return applyWarpFisheye(input, effect);
    case VideoEffectType::WarpPinch: return applyWarpPinch(input, effect);
    case VideoEffectType::Blur:      return applyBlur(input, effect.param1);
    case VideoEffectType::Sharpen:   return applySharpen(input, effect.param1);
    case VideoEffectType::Mosaic:    return applyMosaic(input, effect.param1);
    case VideoEffectType::LumaKey: return applyLumaKey(input, effect.param1, effect.param2, effect.param3);
    case VideoEffectType::ColorKey: return applyColorKey(input, effect.keyColor, effect.param1, effect.param2);
    case VideoEffectType::ChromaKey: return applyChromaKey(input, effect.keyColor, effect.param1, effect.param2);
    case VideoEffectType::Vignette:  return applyVignette(input, effect.param1, effect.param2);
    case VideoEffectType::Sepia:     return applySepia(input, effect.param1);
    case VideoEffectType::Grayscale: return applyGrayscale(input);
    case VideoEffectType::Invert:    return applyInvert(input);
    case VideoEffectType::Noise:          return applyNoise(input, effect.param1);
    case VideoEffectType::DisplacementMap: return applyDisplacementMap(input, effect.param1, effect.param2, static_cast<int>(effect.param3));
    case VideoEffectType::FractalNoiseGen: return applyFractalNoise(input, effect.param1, static_cast<int>(effect.param2), effect.param3);
    case VideoEffectType::GaussianBlur: return applyGaussianBlur(input, effect.param1);
    case VideoEffectType::DirectionalBlur: return applyDirectionalBlur(input, effect.param1, effect.param2);
    case VideoEffectType::RadialBlur: return applyRadialBlur(input, effect.param1, static_cast<int>(effect.param2));
    case VideoEffectType::Glow: return applyGlow(input, effect.param1, effect.param2, effect.param3);
    case VideoEffectType::FindEdges: return applyFindEdges(input, effect.param1);
    case VideoEffectType::Emboss: return applyEmboss(input, effect.param1, effect.param2);
    case VideoEffectType::Posterize: return applyPosterize(input, effect.param1);
    case VideoEffectType::Threshold: return applyThreshold(input, effect.param1);
    case VideoEffectType::Solarize: return applySolarize(input, effect.param1);
    case VideoEffectType::Levels: return applyLevels(input, effect.param1, effect.param2, effect.param3);
    case VideoEffectType::Tint: return applyTint(input, effect.param1, effect.keyColor);
    case VideoEffectType::BlackWhite: return applyBlackWhite(input, effect.param1, effect.param2, effect.param3);
    case VideoEffectType::Exposure: return applyExposureEffect(input, effect.param1);
    case VideoEffectType::HueSaturation: return applyHueSaturation(input, effect.param1, effect.param2, effect.param3);
    case VideoEffectType::RGBSplit: return applyRGBSplit(input, effect.param1, effect.param2);
    case VideoEffectType::WaveWarp: return applyWaveWarp(input, effect.param1, effect.param2, effect.param3);
    case VideoEffectType::Ripple: return applyRipple(input, effect.param1, effect.param2, effect.param3);
    case VideoEffectType::GlitchVHS: return applyGlitchVHS(input, effect.param1, effect.param2, effect.param3);
    case VideoEffectType::GradientRamp: return applyGradientRamp(input, static_cast<int>(effect.param1), effect.param2, effect.param3, effect.keyColor);
    case VideoEffectType::Fill: return applyFill(input, effect.keyColor, effect.param1);
    case VideoEffectType::Bloom: return applyBloom(input, effect.param1, effect.param2, effect.param3);
    case VideoEffectType::Scanlines: return applyScanlines(input, effect.param1, effect.param2, effect.param3);
    case VideoEffectType::Halftone: return applyHalftone(input, effect.param1, effect.param2);
    case VideoEffectType::Curves: return applyCurves(input, effect.param1, effect.param2, effect.param3);
    case VideoEffectType::ChannelMixer: return applyChannelMixer(input, effect.param1, effect.param2, effect.param3);
    case VideoEffectType::Vibrance: return applyVibrance(input, effect.param1);
    case VideoEffectType::PhotoFilter: return applyPhotoFilter(input, effect.keyColor, effect.param1);
    case VideoEffectType::Tritone: return applyTritone(input, effect.keyColor, effect.param1);
    case VideoEffectType::BrightnessContrast: return applyBrightnessContrastEffect(input, effect.param1, effect.param2);
    case VideoEffectType::Bulge: return applyBulge(input, effect.param1, effect.param2);
    case VideoEffectType::Twirl: return applyTwirl(input, effect.param1, effect.param2);
    case VideoEffectType::Flip: return applyFlip(input, static_cast<int>(std::round(
        std::isfinite(effect.param1) ? std::clamp(effect.param1, 0.0, 2.0) : 0.0)));
    case VideoEffectType::Mirror: return applyMirror(input, static_cast<int>(std::round(effect.param1)));
    case VideoEffectType::PolarCoordinates: return applyPolarCoordinates(input, static_cast<int>(std::round(effect.param1)), effect.param2);
    case VideoEffectType::MotionTile: return applyMotionTile(input,
                                                             static_cast<int>(std::round(effect.param1)),
                                                             static_cast<int>(std::round(effect.param2)),
                                                             std::round(effect.param3) != 0.0);
    case VideoEffectType::CornerPinSimple: return applyCornerPinSimple(input, effect.param1, effect.param2);
    case VideoEffectType::LogToRec709: return applyLogToRec709(input, effect);
    case VideoEffectType::LensDistortion: return applyLensDistortion(input, effect);
    case VideoEffectType::FilmGrain: return applyFilmGrain(
        input, effect.param1, static_cast<int>(std::round(effect.param2)),
        effect.param3, effect.keyColor.red() != 0);
    case VideoEffectType::RollingShutterRepair: // CPU temporal SSOT in tlrender.
    case VideoEffectType::Echo:
        // Echo needs random-access source frames and is therefore composed by
        // TimelineFrameRenderer. The single-frame CPU effect remains a no-op.
        return input;
    default: return input;
    }
}

QImage ScalarEffects::applyEffectStack(const QImage &input, const ColorCorrection &cc,
                                               const QVector<VideoEffect> &effects)
{
    QImage result = applyColorCorrection(input, cc);
    for (const auto &effect : effects)
        result = applyEffect(result, effect);
    return result;
}

// --- Box blur (applied N times for Gaussian approximation) ---
QImage ScalarEffects::applyBlur(const QImage &input, double radius)
{
    QImage img = input.convertToFormat(QImage::Format_RGB888);
    int r = qMax(1, static_cast<int>(radius));
    int w = img.width(), h = img.height();
    QImage tmp(w, h, QImage::Format_RGB888);

    // 3-pass box blur approximates Gaussian
    for (int pass = 0; pass < 3; ++pass) {
        // Horizontal pass
        for (int y = 0; y < h; ++y) {
            const uint8_t *src = img.constScanLine(y);
            uint8_t *dst = tmp.scanLine(y);
            for (int x = 0; x < w; ++x) {
                int rSum = 0, gSum = 0, bSum = 0, count = 0;
                for (int kx = -r; kx <= r; ++kx) {
                    int sx = qBound(0, x + kx, w - 1);
                    rSum += src[sx * 3];
                    gSum += src[sx * 3 + 1];
                    bSum += src[sx * 3 + 2];
                    ++count;
                }
                dst[x * 3]     = static_cast<uint8_t>(rSum / count);
                dst[x * 3 + 1] = static_cast<uint8_t>(gSum / count);
                dst[x * 3 + 2] = static_cast<uint8_t>(bSum / count);
            }
        }
        // Vertical pass
        for (int x = 0; x < w; ++x) {
            for (int y = 0; y < h; ++y) {
                int rSum = 0, gSum = 0, bSum = 0, count = 0;
                for (int ky = -r; ky <= r; ++ky) {
                    int sy = qBound(0, y + ky, h - 1);
                    const uint8_t *srcLine = tmp.constScanLine(sy);
                    rSum += srcLine[x * 3];
                    gSum += srcLine[x * 3 + 1];
                    bSum += srcLine[x * 3 + 2];
                    ++count;
                }
                uint8_t *dstLine = img.scanLine(y);
                dstLine[x * 3]     = static_cast<uint8_t>(rSum / count);
                dstLine[x * 3 + 1] = static_cast<uint8_t>(gSum / count);
                dstLine[x * 3 + 2] = static_cast<uint8_t>(bSum / count);
            }
        }
    }
    return img;
}

QImage ScalarEffects::applySharpen(const QImage &input, double amount)
{
    QImage img = input.convertToFormat(QImage::Format_RGB888);
    QImage result = img.copy();
    int w = img.width(), h = img.height();

    // Unsharp mask: original + amount * (original - blur)
    for (int y = 1; y < h - 1; ++y) {
        const uint8_t *prev = img.constScanLine(y - 1);
        const uint8_t *curr = img.constScanLine(y);
        const uint8_t *next = img.constScanLine(y + 1);
        uint8_t *dst = result.scanLine(y);

        for (int x = 1; x < w - 1; ++x) {
            for (int c = 0; c < 3; ++c) {
                int idx = x * 3 + c;
                // 3x3 Laplacian kernel center
                int center = curr[idx] * 5
                    - prev[idx] - next[idx]
                    - curr[(x - 1) * 3 + c] - curr[(x + 1) * 3 + c];
                double v = curr[idx] + amount * (center - curr[idx]) * 0.25;
                dst[idx] = clamp255d(v);
            }
        }
    }
    return result;
}

QImage ScalarEffects::applyMosaic(const QImage &input, double blockSize)
{
    QImage img = input.convertToFormat(QImage::Format_RGB888);
    int bs = qMax(2, static_cast<int>(blockSize));
    int w = img.width(), h = img.height();

    for (int by = 0; by < h; by += bs) {
        for (int bx = 0; bx < w; bx += bs) {
            int rSum = 0, gSum = 0, bSum = 0, count = 0;
            int endX = qMin(bx + bs, w);
            int endY = qMin(by + bs, h);

            for (int y = by; y < endY; ++y) {
                const uint8_t *line = img.constScanLine(y);
                for (int x = bx; x < endX; ++x) {
                    rSum += line[x * 3];
                    gSum += line[x * 3 + 1];
                    bSum += line[x * 3 + 2];
                    ++count;
                }
            }

            uint8_t avgR = rSum / count, avgG = gSum / count, avgB = bSum / count;
            for (int y = by; y < endY; ++y) {
                uint8_t *line = img.scanLine(y);
                for (int x = bx; x < endX; ++x) {
                    line[x * 3] = avgR;
                    line[x * 3 + 1] = avgG;
                    line[x * 3 + 2] = avgB;
                }
            }
        }
    }
    return img;
}

namespace {

double keyerBound(double value, double maximum)
{
    return std::isfinite(value) ? qBound(0.0, value, maximum) : 0.0;
}
}

QImage ScalarEffects::applyLumaKey(const QImage &input, double lower,
                                         double upper, double softness)
{
    if (input.isNull()) return input;
    lower = keyerBound(lower, 1.0);
    upper = keyerBound(upper, 1.0);
    if (lower > upper) std::swap(lower, upper);
    softness = keyerBound(softness, 0.5);
    QImage img = input.convertToFormat(QImage::Format_ARGB32);
    for (int y = 0; y < img.height(); ++y) {
        auto *line = reinterpret_cast<QRgb *>(img.scanLine(y));
        for (int x = 0; x < img.width(); ++x) {
            const QRgb pixel = line[x];
            const double luma = luma709(qRed(pixel), qGreen(pixel), qBlue(pixel)) / 255.0;
            const double distance = luma < lower ? lower - luma : (luma > upper ? luma - upper : 0.0);
            const double alpha = distance == 0.0 ? 0.0
                : (softness > 0.0 ? qMin(1.0, distance / softness) : 1.0);
            line[x] = qRgba(qRed(pixel), qGreen(pixel), qBlue(pixel),
                            clamp255d(qAlpha(pixel) * alpha));
        }
    }
    return img;
}

QImage ScalarEffects::applyColorKey(const QImage &input, QColor color,
                                          double tolerance, double softness)
{
    if (input.isNull()) return input;
    tolerance = keyerBound(tolerance, 1.0);
    softness = keyerBound(softness, 0.5);
    QImage img = input.convertToFormat(QImage::Format_ARGB32);
    for (int y = 0; y < img.height(); ++y) {
        auto *line = reinterpret_cast<QRgb *>(img.scanLine(y));
        for (int x = 0; x < img.width(); ++x) {
            const QRgb pixel = line[x];
            const double r = (qRed(pixel) - color.red()) / 255.0;
            const double g = (qGreen(pixel) - color.green()) / 255.0;
            const double b = (qBlue(pixel) - color.blue()) / 255.0;
            const double distance = std::sqrt((r*r + g*g + b*b) / 3.0);
            const double alpha = distance <= tolerance ? 0.0
                : (softness > 0.0 ? qMin(1.0, (distance - tolerance) / softness) : 1.0);
            line[x] = qRgba(qRed(pixel), qGreen(pixel), qBlue(pixel),
                            clamp255d(qAlpha(pixel) * alpha));
        }
    }
    return img;
}

QImage ScalarEffects::applyChromaKey(const QImage &input, QColor keyColor,
                                             double tolerance, double softness)
{
    QImage img = input.convertToFormat(QImage::Format_ARGB32);
    int kr = keyColor.red(), kg = keyColor.green(), kb = keyColor.blue();

    for (int y = 0; y < img.height(); ++y) {
        QRgb *line = reinterpret_cast<QRgb*>(img.scanLine(y));
        for (int x = 0; x < img.width(); ++x) {
            int r = qRed(line[x]), g = qGreen(line[x]), b = qBlue(line[x]);
            double dist = std::sqrt((r - kr) * (r - kr) + (g - kg) * (g - kg) + (b - kb) * (b - kb));

            if (dist < tolerance) {
                line[x] = qRgba(r, g, b, 0); // fully transparent
            } else if (dist < tolerance + softness) {
                double alpha = (dist - tolerance) / softness;
                line[x] = qRgba(r, g, b, static_cast<int>(alpha * 255));
            }
        }
    }
    return img;
}

QImage ScalarEffects::applyVignette(const QImage &input, double intensity, double radius)
{
    QImage img = input.convertToFormat(QImage::Format_RGB888);
    int w = img.width(), h = img.height();
    double cx = w * 0.5, cy = h * 0.5;
    double maxDist = std::sqrt(cx * cx + cy * cy);

    for (int y = 0; y < h; ++y) {
        uint8_t *line = img.scanLine(y);
        for (int x = 0; x < w; ++x) {
            double dist = std::sqrt((x - cx) * (x - cx) + (y - cy) * (y - cy));
            double normDist = dist / maxDist;
            double vignette = 1.0;
            if (normDist > radius) {
                double t = (normDist - radius) / (1.0 - radius);
                vignette = 1.0 - intensity * t * t;
                vignette = qMax(0.0, vignette);
            }
            int idx = x * 3;
            line[idx]     = clamp255d(line[idx]     * vignette);
            line[idx + 1] = clamp255d(line[idx + 1] * vignette);
            line[idx + 2] = clamp255d(line[idx + 2] * vignette);
        }
    }
    return img;
}

QImage ScalarEffects::applySepia(const QImage &input, double intensity)
{
    QImage img = input.convertToFormat(QImage::Format_RGB888);
    for (int y = 0; y < img.height(); ++y) {
        uint8_t *line = img.scanLine(y);
        for (int x = 0; x < img.width(); ++x) {
            int idx = x * 3;
            int r = line[idx], g = line[idx + 1], b = line[idx + 2];

            int sr = clamp255(static_cast<int>(r * 0.393 + g * 0.769 + b * 0.189));
            int sg = clamp255(static_cast<int>(r * 0.349 + g * 0.686 + b * 0.168));
            int sb = clamp255(static_cast<int>(r * 0.272 + g * 0.534 + b * 0.131));

            line[idx]     = clamp255d(r + intensity * (sr - r));
            line[idx + 1] = clamp255d(g + intensity * (sg - g));
            line[idx + 2] = clamp255d(b + intensity * (sb - b));
        }
    }
    return img;
}

QImage ScalarEffects::applyGrayscale(const QImage &input)
{
    QImage img = input.convertToFormat(QImage::Format_RGB888);
    for (int y = 0; y < img.height(); ++y) {
        uint8_t *line = img.scanLine(y);
        for (int x = 0; x < img.width(); ++x) {
            int idx = x * 3;
            uint8_t gray = static_cast<uint8_t>(
                0.2126 * line[idx] + 0.7152 * line[idx + 1] + 0.0722 * line[idx + 2]);
            line[idx] = line[idx + 1] = line[idx + 2] = gray;
        }
    }
    return img;
}

QImage ScalarEffects::applyInvert(const QImage &input)
{
    QImage img = input.convertToFormat(QImage::Format_RGB888);
    for (int y = 0; y < img.height(); ++y) {
        uint8_t *line = img.scanLine(y);
        int bytes = img.width() * 3;
        for (int x = 0; x < bytes; ++x)
            line[x] = 255 - line[x];
    }
    return img;
}

QImage ScalarEffects::applyNoise(const QImage &input, double amount)
{
    QImage img = input.convertToFormat(QImage::Format_RGB888);
    auto *rng = QRandomGenerator::global();
    int a = static_cast<int>(amount);

    for (int y = 0; y < img.height(); ++y) {
        uint8_t *line = img.scanLine(y);
        for (int x = 0; x < img.width() * 3; ++x) {
            int noise = static_cast<int>(rng->bounded(2 * a + 1)) - a;
            line[x] = clamp255(line[x] + noise);
        }
    }
    return img;
}

QImage ScalarEffects::applyDisplacementMap(const QImage &input, double hAmt, double vAmt, int mode)
{
    QImage src = input.convertToFormat(QImage::Format_RGB888);
    int w = src.width(), h = src.height();
    // US-1301: displace ARGB32 so the source alpha moves with RGB (the map
    // still comes from the RGB888 copy, as before).
    const QImage argb = input.convertToFormat(QImage::Format_ARGB32);
    QImage result(w, h, QImage::Format_ARGB32);

    // Build or obtain the displacement map
    QImage mapImg;
    if (mode == 1) {
        // Use the image's own luminance as the map
        mapImg = src.copy();
        for (int y = 0; y < h; ++y) {
            uint8_t *line = mapImg.scanLine(y);
            for (int x = 0; x < w; ++x) {
                int idx = x * 3;
                uint8_t lum = static_cast<uint8_t>(
                    0.2126 * line[idx] + 0.7152 * line[idx + 1] + 0.0722 * line[idx + 2]);
                line[idx] = line[idx + 1] = line[idx + 2] = lum;
            }
        }
    } else {
        // Generate procedural fractal noise map (mode == 0)
        FractalNoise::Params p;
        p.kind = FractalNoise::FractalKind::FBm;
        p.octaves = 5;
        p.lacunarity = 2.0;
        p.gain = 0.5;
        p.frequency = 4.0;
        p.seed = 1337;
        mapImg = FractalNoise::render(QSize(w, h), 0.0, p, true);
        // Convert grayscale8 to RGB888 for uniform access below
        if (mapImg.format() != QImage::Format_RGB888)
            mapImg = mapImg.convertToFormat(QImage::Format_RGB888);
    }

    // Identity fast-path: the input itself, alpha included.
    if (hAmt == 0.0 && vAmt == 0.0)
        return input;

    for (int y = 0; y < h; ++y) {
        const uint8_t *mapLine = mapImg.constScanLine(y);
        QRgb *dstLine = reinterpret_cast<QRgb *>(result.scanLine(y));

        for (int x = 0; x < w; ++x) {
            // Read map value (use red channel; map is grayscale so all channels equal)
            double m = mapLine[x * 3] / 255.0;   // 0..1
            m = m * 2.0 - 1.0;                     // -1..1

            // Compute displaced source coordinates
            int sx = qBound(0, static_cast<int>(std::round(x + m * hAmt)), w - 1);
            int sy = qBound(0, static_cast<int>(std::round(y + m * vAmt)), h - 1);

            // Sample source at displaced position (nearest-neighbor)
            dstLine[x] = reinterpret_cast<const QRgb *>(argb.constScanLine(sy))[sx];
        }
    }

    return result;
}

QImage ScalarEffects::applyFractalNoise(const QImage &input, double scale, int octaves, double evolution)
{
    // FractalNoiseGen is a generator: it replaces the input with a fractal noise image
    // of the same dimensions.  The input image is used only for its size.
    int w = input.width(), h = input.height();

    FractalNoise::Params p;
    p.kind = FractalNoise::FractalKind::FBm;
    p.octaves = qBound(1, octaves, 8);
    p.lacunarity = 2.0;
    p.gain = 0.5;
    p.frequency = scale;
    p.seed = 1337;

    // Render as grayscale (matches FractalNoise::render output)
    QImage noiseImg = FractalNoise::render(QSize(w, h), evolution, p, true);
    return noiseImg.convertToFormat(QImage::Format_RGB888);
}

QImage ScalarEffects::applyGaussianBlur(const QImage &input, double radius)
{
    const double sigma = qBound(0.0, radius, 50.0);
    if (sigma <= 0.0)
        return input;

    QImage src = input.convertToFormat(QImage::Format_ARGB32);
    const int w = src.width();
    const int h = src.height();
    QImage result(w, h, QImage::Format_ARGB32);
    QVector<double> tmp(w * h * 4, 0.0);

    const int kernelRadius = qMax(1, static_cast<int>(std::ceil(sigma * 3.0)));
    QVector<double> kernel(kernelRadius * 2 + 1);
    double kernelSum = 0.0;
    const double denom = 2.0 * sigma * sigma;
    for (int i = -kernelRadius; i <= kernelRadius; ++i) {
        const double weight = std::exp(-(i * i) / denom);
        kernel[i + kernelRadius] = weight;
        kernelSum += weight;
    }
    for (double &weight : kernel)
        weight /= kernelSum;

    for (int y = 0; y < h; ++y) {
        const QRgb *srcLine = reinterpret_cast<const QRgb*>(src.constScanLine(y));
        for (int x = 0; x < w; ++x) {
            double rSum = 0.0, gSum = 0.0, bSum = 0.0, aSum = 0.0;
            for (int k = -kernelRadius; k <= kernelRadius; ++k) {
                const int sx = qBound(0, x + k, w - 1);
                const double weight = kernel[k + kernelRadius];
                const QRgb px = srcLine[sx];
                const double alpha = static_cast<double>(qAlpha(px));
                const double alphaWeight = alpha / 255.0;
                rSum += qRed(px) * alphaWeight * weight;
                gSum += qGreen(px) * alphaWeight * weight;
                bSum += qBlue(px) * alphaWeight * weight;
                aSum += alpha * weight;
            }
            const int idx = (y * w + x) * 4;
            tmp[idx] = rSum;
            tmp[idx + 1] = gSum;
            tmp[idx + 2] = bSum;
            tmp[idx + 3] = aSum;
        }
    }

    double rErr = 0.0;
    double gErr = 0.0;
    double bErr = 0.0;
    for (int y = 0; y < h; ++y) {
        QRgb *dst = reinterpret_cast<QRgb*>(result.scanLine(y));
        for (int x = 0; x < w; ++x) {
            double rSum = 0.0, gSum = 0.0, bSum = 0.0, aSum = 0.0;
            for (int k = -kernelRadius; k <= kernelRadius; ++k) {
                const int sy = qBound(0, y + k, h - 1);
                const int srcIdx = (sy * w + x) * 4;
                const double weight = kernel[k + kernelRadius];
                rSum += tmp[srcIdx] * weight;
                gSum += tmp[srcIdx + 1] * weight;
                bSum += tmp[srcIdx + 2] * weight;
                aSum += tmp[srcIdx + 3] * weight;
            }
            if (aSum <= 0.0) {
                dst[x] = qRgba(0, 0, 0, 0);
                rErr = gErr = bErr = 0.0;
                continue;
            }

            const double invAlpha = 255.0 / aSum;
            const double rQuant = rSum * invAlpha + rErr;
            const double gQuant = gSum * invAlpha + gErr;
            const double bQuant = bSum * invAlpha + bErr;
            dst[x] = qRgba(clamp255d(rQuant),
                           clamp255d(gQuant),
                           clamp255d(bQuant),
                           clamp255d(aSum));
            rErr = rQuant - qRed(dst[x]);
            gErr = gQuant - qGreen(dst[x]);
            bErr = bQuant - qBlue(dst[x]);
        }
    }

    return result;
}

QImage ScalarEffects::applyDirectionalBlur(const QImage &input, double angleDegrees, double lengthPx)
{
    const int steps = qBound(0, static_cast<int>(std::round(lengthPx)), 100);
    if (steps <= 0)
        return input;

    QImage src = input.convertToFormat(QImage::Format_ARGB32);
    const int w = src.width();
    const int h = src.height();
    QImage result(w, h, QImage::Format_ARGB32);
    const double angle = angleDegrees * M_PI / 180.0;
    const double dx = std::cos(angle);
    const double dy = std::sin(angle);
    const double sampleCount = static_cast<double>(steps * 2 + 1);

    for (int y = 0; y < h; ++y) {
        QRgb *dst = reinterpret_cast<QRgb*>(result.scanLine(y));
        for (int x = 0; x < w; ++x) {
            double rSum = 0.0, gSum = 0.0, bSum = 0.0, aSum = 0.0;
            for (int i = -steps; i <= steps; ++i) {
                const int sx = static_cast<int>(std::round(x + dx * i));
                const int sy = static_cast<int>(std::round(y + dy * i));
                addPremultipliedArgbSample(src, sx, sy, rSum, gSum, bSum, aSum);
            }
            dst[x] = rgbaFromPremultipliedSums(rSum, gSum, bSum, aSum, sampleCount);
        }
    }

    return result;
}

QImage ScalarEffects::applyRadialBlur(const QImage &input, double amount, int mode)
{
    const double blurAmount = qBound(0.0, amount, 50.0);
    if (blurAmount <= 0.0)
        return input;
    const int steps = qBound(1, static_cast<int>(std::ceil(blurAmount)), 50);

    QImage src = input.convertToFormat(QImage::Format_ARGB32);
    const int w = src.width();
    const int h = src.height();
    QImage result(w, h, QImage::Format_ARGB32);
    const double cx = w * 0.5;
    const double cy = h * 0.5;

    if (mode == 1) {
        const double sampleCount = static_cast<double>(steps + 1);
        const double maxZoom = blurAmount / 50.0;
        for (int y = 0; y < h; ++y) {
            QRgb *dst = reinterpret_cast<QRgb*>(result.scanLine(y));
            for (int x = 0; x < w; ++x) {
                double rSum = 0.0, gSum = 0.0, bSum = 0.0, aSum = 0.0;
                for (int i = 0; i <= steps; ++i) {
                    const double t = static_cast<double>(i) / steps;
                    const double scale = 1.0 - maxZoom * t;
                    const int sx = static_cast<int>(std::round(cx + (x - cx) * scale));
                    const int sy = static_cast<int>(std::round(cy + (y - cy) * scale));
                    addPremultipliedArgbSample(src, sx, sy, rSum, gSum, bSum, aSum);
                }
                dst[x] = rgbaFromPremultipliedSums(rSum, gSum, bSum, aSum, sampleCount);
            }
        }
        return result;
    }

    const double arc = blurAmount * M_PI / 180.0;
    const double sampleCount = static_cast<double>(steps * 2 + 1);
    for (int y = 0; y < h; ++y) {
        QRgb *dst = reinterpret_cast<QRgb*>(result.scanLine(y));
        for (int x = 0; x < w; ++x) {
            const double vx = x - cx;
            const double vy = y - cy;
            const double radius = std::sqrt(vx * vx + vy * vy);
            const double baseAngle = std::atan2(vy, vx);
            double rSum = 0.0, gSum = 0.0, bSum = 0.0, aSum = 0.0;
            for (int i = -steps; i <= steps; ++i) {
                const double a = baseAngle + arc * static_cast<double>(i) / steps;
                const int sx = static_cast<int>(std::round(cx + std::cos(a) * radius));
                const int sy = static_cast<int>(std::round(cy + std::sin(a) * radius));
                addPremultipliedArgbSample(src, sx, sy, rSum, gSum, bSum, aSum);
            }
            dst[x] = rgbaFromPremultipliedSums(rSum, gSum, bSum, aSum, sampleCount);
        }
    }

    return result;
}

QImage ScalarEffects::applyGlow(const QImage &input, double threshold, double radius, double intensity)
{
    const double glowIntensity = qBound(0.0, intensity, 3.0);
    if (glowIntensity <= 0.0)
        return input;

    QImage src = input.convertToFormat(QImage::Format_ARGB32);
    const int w = src.width();
    const int h = src.height();
    QImage result(w, h, QImage::Format_ARGB32);
    QVector<double> bright(w * h * 3, 0.0);
    const double t = qBound(0.0, threshold, 255.0);

    for (int y = 0; y < h; ++y) {
        const QRgb *line = reinterpret_cast<const QRgb*>(src.constScanLine(y));
        for (int x = 0; x < w; ++x) {
            const int a = qAlpha(line[x]);
            if (a <= 0)
                continue;
            const int r = qRed(line[x]);
            const int g = qGreen(line[x]);
            const int b = qBlue(line[x]);
            if (luma709(r, g, b) > t) {
                const int idx = (y * w + x) * 3;
                const double alphaWeight = static_cast<double>(a) / 255.0;
                bright[idx] = r * alphaWeight;
                bright[idx + 1] = g * alphaWeight;
                bright[idx + 2] = b * alphaWeight;
            }
        }
    }

    const int blurRadius = qBound(0, static_cast<int>(std::round(radius)), 50);
    const QVector<double> glow = boxBlurRgbBuffer(bright, w, h, blurRadius);

    for (int y = 0; y < h; ++y) {
        const QRgb *srcLine = reinterpret_cast<const QRgb*>(src.constScanLine(y));
        QRgb *dstLine = reinterpret_cast<QRgb*>(result.scanLine(y));
        for (int x = 0; x < w; ++x) {
            const int idx = (y * w + x) * 3;
            const int r = clamp255d(qRed(srcLine[x]) + glow[idx] * glowIntensity);
            const int g = clamp255d(qGreen(srcLine[x]) + glow[idx + 1] * glowIntensity);
            const int b = clamp255d(qBlue(srcLine[x]) + glow[idx + 2] * glowIntensity);
            dstLine[x] = qRgba(r, g, b, qAlpha(srcLine[x]));
        }
    }

    return result;
}

QImage ScalarEffects::applyFindEdges(const QImage &input, double intensity)
{
    const double edgeIntensity = qBound(0.0, intensity, 2.0);
    if (edgeIntensity <= 0.0)
        return input;

    QImage src = input.convertToFormat(QImage::Format_ARGB32);
    const int w = src.width();
    const int h = src.height();
    QImage result(w, h, QImage::Format_ARGB32);

    auto sampleLuma = [&](int x, int y) -> double {
        const int sx = qBound(0, x, w - 1);
        const int sy = qBound(0, y, h - 1);
        const QRgb *line = reinterpret_cast<const QRgb*>(src.constScanLine(sy));
        return luma709(qRed(line[sx]), qGreen(line[sx]), qBlue(line[sx]));
    };

    for (int y = 0; y < h; ++y) {
        const QRgb *srcLine = reinterpret_cast<const QRgb*>(src.constScanLine(y));
        QRgb *dstLine = reinterpret_cast<QRgb*>(result.scanLine(y));
        for (int x = 0; x < w; ++x) {
            const double gx =
                -sampleLuma(x - 1, y - 1) + sampleLuma(x + 1, y - 1)
                -2.0 * sampleLuma(x - 1, y) + 2.0 * sampleLuma(x + 1, y)
                -sampleLuma(x - 1, y + 1) + sampleLuma(x + 1, y + 1);
            const double gy =
                -sampleLuma(x - 1, y - 1) - 2.0 * sampleLuma(x, y - 1) - sampleLuma(x + 1, y - 1)
                + sampleLuma(x - 1, y + 1) + 2.0 * sampleLuma(x, y + 1) + sampleLuma(x + 1, y + 1);
            const double edge = qBound(0.0, std::sqrt(gx * gx + gy * gy) * edgeIntensity, 255.0);
            const double blend = qBound(0.0, edgeIntensity, 1.0);
            const double invBlend = 1.0 - blend;
            dstLine[x] = qRgba(clamp255d(qRed(srcLine[x]) * invBlend + edge * blend),
                               clamp255d(qGreen(srcLine[x]) * invBlend + edge * blend),
                               clamp255d(qBlue(srcLine[x]) * invBlend + edge * blend),
                               qAlpha(srcLine[x]));
        }
    }

    return result;
}

QImage ScalarEffects::applyEmboss(const QImage &input, double angleDegrees, double amount)
{
    const double embossAmount = qBound(0.0, amount, 5.0);
    if (embossAmount <= 0.0)
        return input;

    QImage src = input.convertToFormat(QImage::Format_ARGB32);
    const int w = src.width();
    const int h = src.height();
    QImage result(w, h, QImage::Format_ARGB32);
    const double angle = angleDegrees * M_PI / 180.0;
    int dx = static_cast<int>(std::round(std::cos(angle)));
    int dy = static_cast<int>(std::round(std::sin(angle)));
    if (dx == 0 && dy == 0)
        dx = 1;

    auto sampleLuma = [&](int x, int y) -> double {
        const int sx = qBound(0, x, w - 1);
        const int sy = qBound(0, y, h - 1);
        const QRgb *line = reinterpret_cast<const QRgb*>(src.constScanLine(sy));
        return luma709(qRed(line[sx]), qGreen(line[sx]), qBlue(line[sx]));
    };

    for (int y = 0; y < h; ++y) {
        const QRgb *srcLine = reinterpret_cast<const QRgb*>(src.constScanLine(y));
        QRgb *dstLine = reinterpret_cast<QRgb*>(result.scanLine(y));
        for (int x = 0; x < w; ++x) {
            const double hi = sampleLuma(x + dx, y + dy);
            const double lo = sampleLuma(x - dx, y - dy);
            const double relief = qBound(0.0, 128.0 + (hi - lo) * embossAmount, 255.0);
            const double blend = qBound(0.0, embossAmount, 1.0);
            const double invBlend = 1.0 - blend;
            dstLine[x] = qRgba(clamp255d(qRed(srcLine[x]) * invBlend + relief * blend),
                               clamp255d(qGreen(srcLine[x]) * invBlend + relief * blend),
                               clamp255d(qBlue(srcLine[x]) * invBlend + relief * blend),
                               qAlpha(srcLine[x]));
        }
    }

    return result;
}

QImage ScalarEffects::applyPosterize(const QImage &input, double levels)
{
    const int levelCount = qBound(2, static_cast<int>(std::round(levels)), 256);
    if (levelCount >= 256)
        return input;

    QImage src = input.convertToFormat(QImage::Format_ARGB32);
    const int w = src.width();
    const int h = src.height();
    QImage result(w, h, QImage::Format_ARGB32);
    const double bucketSize = 256.0 / levelCount;
    const double outScale = 255.0 / (levelCount - 1);

    auto quantize = [&](int value) -> int {
        const int bucket = qMin(levelCount - 1, static_cast<int>(std::floor(value / bucketSize)));
        return clamp255d(bucket * outScale);
    };

    for (int y = 0; y < h; ++y) {
        const QRgb *srcLine = reinterpret_cast<const QRgb*>(src.constScanLine(y));
        QRgb *dstLine = reinterpret_cast<QRgb*>(result.scanLine(y));
        for (int x = 0; x < w; ++x) {
            dstLine[x] = qRgba(quantize(qRed(srcLine[x])),
                               quantize(qGreen(srcLine[x])),
                               quantize(qBlue(srcLine[x])),
                               qAlpha(srcLine[x]));
        }
    }

    return result;
}

QImage ScalarEffects::applyThreshold(const QImage &input, double level)
{
    QImage src = input.convertToFormat(QImage::Format_ARGB32);
    const int w = src.width();
    const int h = src.height();
    QImage result(w, h, QImage::Format_ARGB32);
    const double threshold = qBound(0.0, level, 255.0);

    for (int y = 0; y < h; ++y) {
        const QRgb *srcLine = reinterpret_cast<const QRgb*>(src.constScanLine(y));
        QRgb *dstLine = reinterpret_cast<QRgb*>(result.scanLine(y));
        for (int x = 0; x < w; ++x) {
            const QRgb px = srcLine[x];
            const int value = luma709(qRed(px), qGreen(px), qBlue(px)) >= threshold ? 255 : 0;
            dstLine[x] = qRgba(value, value, value, qAlpha(px));
        }
    }

    return result;
}

QImage ScalarEffects::applySolarize(const QImage &input, double threshold)
{
    const double t = qBound(0.0, threshold, 255.0);
    if (t >= 255.0)
        return input;

    QImage src = input.convertToFormat(QImage::Format_ARGB32);
    const int w = src.width();
    const int h = src.height();
    QImage result(w, h, QImage::Format_ARGB32);

    for (int y = 0; y < h; ++y) {
        const QRgb *srcLine = reinterpret_cast<const QRgb*>(src.constScanLine(y));
        QRgb *dstLine = reinterpret_cast<QRgb*>(result.scanLine(y));
        for (int x = 0; x < w; ++x) {
            const QRgb px = srcLine[x];
            if (luma709(qRed(px), qGreen(px), qBlue(px)) > t) {
                dstLine[x] = qRgba(255 - qRed(px),
                                   255 - qGreen(px),
                                   255 - qBlue(px),
                                   qAlpha(px));
            } else {
                dstLine[x] = px;
            }
        }
    }

    return result;
}

QImage ScalarEffects::applyLevels(const QImage &input, double inputBlack, double inputWhite, double gamma)
{
    if (inputBlack <= 0.0 && inputWhite >= 255.0 && gamma == 1.0)
        return input;

    int black = qBound(0, static_cast<int>(std::round(inputBlack)), 255);
    int white = qBound(0, static_cast<int>(std::round(inputWhite)), 255);
    if (white <= black) {
        if (black >= 255)
            black = 254;
        white = black + 1;
    }
    const double g = qBound(0.1, gamma, 5.0);
    const double scale = 1.0 / (white - black);

    QImage src = input.convertToFormat(QImage::Format_ARGB32);
    const int w = src.width();
    const int h = src.height();
    QImage result(w, h, QImage::Format_ARGB32);

    auto remap = [&](int value) -> int {
        if (value <= black)
            return 0;
        if (value >= white)
            return 255;
        const double normalized = (value - black) * scale;
        return clamp255d(std::pow(normalized, g) * 255.0);
    };

    for (int y = 0; y < h; ++y) {
        const QRgb *srcLine = reinterpret_cast<const QRgb*>(src.constScanLine(y));
        QRgb *dstLine = reinterpret_cast<QRgb*>(result.scanLine(y));
        for (int x = 0; x < w; ++x) {
            const QRgb px = srcLine[x];
            dstLine[x] = qRgba(remap(qRed(px)),
                               remap(qGreen(px)),
                               remap(qBlue(px)),
                               qAlpha(px));
        }
    }

    return result;
}

QImage ScalarEffects::applyTint(const QImage &input, double amount, QColor highlightTint)
{
    const double tintAmount = qBound(0.0, amount, 1.0);
    if (tintAmount <= 0.0)
        return input;

    QImage src = input.convertToFormat(QImage::Format_ARGB32);
    const int w = src.width();
    const int h = src.height();
    QImage result(w, h, QImage::Format_ARGB32);
    const int kr = highlightTint.red();
    const int kg = highlightTint.green();
    const int kb = highlightTint.blue();

    for (int y = 0; y < h; ++y) {
        const QRgb *srcLine = reinterpret_cast<const QRgb*>(src.constScanLine(y));
        QRgb *dstLine = reinterpret_cast<QRgb*>(result.scanLine(y));
        for (int x = 0; x < w; ++x) {
            const QRgb px = srcLine[x];
            const double gray = luma709(qRed(px), qGreen(px), qBlue(px)) / 255.0;
            const double tr = kr * gray;
            const double tg = kg * gray;
            const double tb = kb * gray;
            dstLine[x] = qRgba(clamp255d(qRed(px) + tintAmount * (tr - qRed(px))),
                               clamp255d(qGreen(px) + tintAmount * (tg - qGreen(px))),
                               clamp255d(qBlue(px) + tintAmount * (tb - qBlue(px))),
                               qAlpha(px));
        }
    }

    return result;
}

QImage ScalarEffects::applyBlackWhite(const QImage &input, double redWeight,
                                             double greenWeight, double blueWeight)
{
    QImage src = input.convertToFormat(QImage::Format_ARGB32);
    const int w = src.width();
    const int h = src.height();
    QImage result(w, h, QImage::Format_ARGB32);

    for (int y = 0; y < h; ++y) {
        const QRgb *srcLine = reinterpret_cast<const QRgb*>(src.constScanLine(y));
        QRgb *dstLine = reinterpret_cast<QRgb*>(result.scanLine(y));
        for (int x = 0; x < w; ++x) {
            const QRgb px = srcLine[x];
            const int gray = clamp255d(qRed(px) * redWeight
                                     + qGreen(px) * greenWeight
                                     + qBlue(px) * blueWeight);
            dstLine[x] = qRgba(gray, gray, gray, qAlpha(px));
        }
    }

    return result;
}

QImage ScalarEffects::applyExposureEffect(const QImage &input, double stops)
{
    if (stops == 0.0)
        return input;

    const double gain = std::pow(2.0, qBound(-5.0, stops, 5.0));
    QImage src = input.convertToFormat(QImage::Format_ARGB32);
    const int w = src.width();
    const int h = src.height();
    QImage result(w, h, QImage::Format_ARGB32);

    for (int y = 0; y < h; ++y) {
        const QRgb *srcLine = reinterpret_cast<const QRgb*>(src.constScanLine(y));
        QRgb *dstLine = reinterpret_cast<QRgb*>(result.scanLine(y));
        for (int x = 0; x < w; ++x) {
            const QRgb px = srcLine[x];
            dstLine[x] = qRgba(clamp255d(qRed(px) * gain),
                               clamp255d(qGreen(px) * gain),
                               clamp255d(qBlue(px) * gain),
                               qAlpha(px));
        }
    }

    return result;
}

QImage ScalarEffects::applyHueSaturation(const QImage &input, double hueDegrees,
                                                double saturation, double lightness)
{
    if (hueDegrees == 0.0 && saturation == 0.0 && lightness == 0.0)
        return input;

    const double hueShift = qBound(-180.0, hueDegrees, 180.0) / 360.0;
    const double satFactor = (qBound(-100.0, saturation, 100.0) + 100.0) / 100.0;
    const double lightShift = qBound(-100.0, lightness, 100.0) / 100.0;
    QImage src = input.convertToFormat(QImage::Format_ARGB32);
    const int w = src.width();
    const int h = src.height();
    QImage result(w, h, QImage::Format_ARGB32);

    for (int y = 0; y < h; ++y) {
        const QRgb *srcLine = reinterpret_cast<const QRgb*>(src.constScanLine(y));
        QRgb *dstLine = reinterpret_cast<QRgb*>(result.scanLine(y));
        for (int x = 0; x < w; ++x) {
            const QRgb px = srcLine[x];
            QColor color(qRed(px), qGreen(px), qBlue(px), qAlpha(px));
            float hslH = 0.0f;
            float hslS = 0.0f;
            float hslL = 0.0f;
            float hslA = 1.0f;
            color.getHslF(&hslH, &hslS, &hslL, &hslA);
            if (hslH < 0.0f)
                hslH = 0.0f;
            hslH = static_cast<float>(std::fmod(static_cast<double>(hslH) + hueShift, 1.0));
            if (hslH < 0.0f)
                hslH += 1.0f;
            hslS = static_cast<float>(qBound(0.0, static_cast<double>(hslS) * satFactor, 1.0));
            hslL = static_cast<float>(qBound(0.0, static_cast<double>(hslL) + lightShift, 1.0));
            const QColor out = QColor::fromHslF(hslH, hslS, hslL, hslA);
            dstLine[x] = qRgba(out.red(), out.green(), out.blue(), qAlpha(px));
        }
    }

    return result;
}

QImage ScalarEffects::applyRGBSplit(const QImage &input, double offsetX, double offsetY)
{
    const int dx = qBound(-50, static_cast<int>(std::round(offsetX)), 50);
    const int dy = qBound(-50, static_cast<int>(std::round(offsetY)), 50);
    if (dx == 0 && dy == 0)
        return input;

    QImage src = input.convertToFormat(QImage::Format_ARGB32);
    const int w = src.width();
    const int h = src.height();
    QImage result(w, h, QImage::Format_ARGB32);

    for (int y = 0; y < h; ++y) {
        QRgb *dstLine = reinterpret_cast<QRgb*>(result.scanLine(y));
        for (int x = 0; x < w; ++x) {
            const QRgb rPx = sampleArgbPixel(src, x + dx, y + dy);
            const QRgb gPx = sampleArgbPixel(src, x, y);
            const QRgb bPx = sampleArgbPixel(src, x - dx, y - dy);
            dstLine[x] = qRgba(qRed(rPx), qGreen(gPx), qBlue(bPx), qAlpha(gPx));
        }
    }

    return result;
}

QImage ScalarEffects::applyWaveWarp(const QImage &input, double amplitude,
                                           double wavelength, double phaseDegrees)
{
    const double amp = qBound(0.0, amplitude, 100.0);
    if (amp <= 0.0)
        return input;

    QImage src = input.convertToFormat(QImage::Format_ARGB32);
    const int w = src.width();
    const int h = src.height();
    QImage result(w, h, QImage::Format_ARGB32);
    const double wave = qBound(1.0, wavelength, 500.0);
    const double phase = qBound(0.0, phaseDegrees, 360.0) * M_PI / 180.0;
    const double frequency = 2.0 * M_PI / wave;

    for (int y = 0; y < h; ++y) {
        QRgb *dstLine = reinterpret_cast<QRgb*>(result.scanLine(y));
        for (int x = 0; x < w; ++x) {
            const double hOffset = std::sin(y * frequency + phase) * amp;
            const double vOffset = std::sin(x * frequency + phase) * amp;
            const int sx = static_cast<int>(std::round(x + hOffset));
            const int sy = static_cast<int>(std::round(y + vOffset));
            dstLine[x] = sampleArgbPixel(src, sx, sy);
        }
    }

    return result;
}

QImage ScalarEffects::applyRipple(const QImage &input, double amplitude,
                                         double wavelength, double phaseDegrees)
{
    const double amp = qBound(0.0, amplitude, 100.0);
    if (amp <= 0.0)
        return input;

    QImage src = input.convertToFormat(QImage::Format_ARGB32);
    const int w = src.width();
    const int h = src.height();
    QImage result(w, h, QImage::Format_ARGB32);
    const double wave = qBound(1.0, wavelength, 500.0);
    const double phase = qBound(0.0, phaseDegrees, 360.0) * M_PI / 180.0;
    const double frequency = 2.0 * M_PI / wave;
    const double cx = (w - 1) * 0.5;
    const double cy = (h - 1) * 0.5;

    for (int y = 0; y < h; ++y) {
        QRgb *dstLine = reinterpret_cast<QRgb*>(result.scanLine(y));
        for (int x = 0; x < w; ++x) {
            const double vx = x - cx;
            const double vy = y - cy;
            const double dist = std::sqrt(vx * vx + vy * vy);
            if (dist <= 1e-9) {
                dstLine[x] = sampleArgbPixel(src, x, y);
                continue;
            }

            const double shift = std::sin(dist * frequency + phase) * amp;
            const int sx = static_cast<int>(std::round(x + (vx / dist) * shift));
            const int sy = static_cast<int>(std::round(y + (vy / dist) * shift));
            dstLine[x] = sampleArgbPixel(src, sx, sy);
        }
    }

    return result;
}

QImage ScalarEffects::applyGlitchVHS(const QImage &input, double intensity,
                                            double blockHeight, double seed)
{
    const double amount = qBound(0.0, intensity, 1.0);
    if (amount <= 0.0)
        return input;

    QImage src = input.convertToFormat(QImage::Format_ARGB32);
    const int w = src.width();
    const int h = src.height();
    QImage result(w, h, QImage::Format_ARGB32);
    const int block = qBound(4, static_cast<int>(std::round(blockHeight)), 64);
    const int seedValue = qBound(0, static_cast<int>(std::round(seed)), 1000);
    const int maxShift = qMax(1, static_cast<int>(std::round(w * 0.25 * amount)));
    const int channelShift = qMax(1, static_cast<int>(std::round(3.0 * amount)));

    for (int y = 0; y < h; ++y) {
        const int blockIndex = y / block;
        const std::uint32_t hash = glitchHash(blockIndex, seedValue);
        const int shiftRange = maxShift * 2 + 1;
        const int blockShift = static_cast<int>(hash % static_cast<std::uint32_t>(shiftRange)) - maxShift;
        QRgb *dstLine = reinterpret_cast<QRgb*>(result.scanLine(y));

        for (int x = 0; x < w; ++x) {
            const int sx = x + blockShift;
            const QRgb center = sampleArgbPixel(src, sx, y);
            const QRgb rPx = sampleArgbPixel(src, sx + channelShift, y);
            const QRgb bPx = sampleArgbPixel(src, sx - channelShift, y);
            dstLine[x] = qRgba(qRed(rPx), qGreen(center), qBlue(bPx), qAlpha(center));
        }
    }

    return result;
}

QImage ScalarEffects::applyGradientRamp(const QImage &input, int type,
                                               double angleDegrees, double opacity,
                                               QColor startColor)
{
    const double rampOpacity = qBound(0.0, opacity, 1.0);
    if (rampOpacity <= 0.0)
        return input;

    QImage src = input.convertToFormat(QImage::Format_ARGB32);
    const int w = src.width();
    const int h = src.height();
    QImage result(w, h, QImage::Format_ARGB32);
    const int kr = startColor.red();
    const int kg = startColor.green();
    const int kb = startColor.blue();

    if (type == 1) {
        const double cx = (w - 1) * 0.5;
        const double cy = (h - 1) * 0.5;
        const double maxDist = qMax(1e-9, std::sqrt(cx * cx + cy * cy));
        for (int y = 0; y < h; ++y) {
            const QRgb *srcLine = reinterpret_cast<const QRgb*>(src.constScanLine(y));
            QRgb *dstLine = reinterpret_cast<QRgb*>(result.scanLine(y));
            for (int x = 0; x < w; ++x) {
                const QRgb px = srcLine[x];
                const double dist = std::sqrt((x - cx) * (x - cx) + (y - cy) * (y - cy));
                const double blend = rampOpacity * qBound(0.0, 1.0 - dist / maxDist, 1.0);
                dstLine[x] = qRgba(clamp255d(qRed(px) + blend * (kr - qRed(px))),
                                   clamp255d(qGreen(px) + blend * (kg - qGreen(px))),
                                   clamp255d(qBlue(px) + blend * (kb - qBlue(px))),
                                   qAlpha(px));
            }
        }
        return result;
    }

    const double angle = angleDegrees * M_PI / 180.0;
    const double dx = std::cos(angle);
    const double dy = std::sin(angle);
    const double corners[4] = {
        0.0,
        (w - 1) * dx,
        (h - 1) * dy,
        (w - 1) * dx + (h - 1) * dy
    };
    const double minProj = *std::min_element(corners, corners + 4);
    const double maxProj = *std::max_element(corners, corners + 4);
    const double denom = qMax(1e-9, maxProj - minProj);

    for (int y = 0; y < h; ++y) {
        const QRgb *srcLine = reinterpret_cast<const QRgb*>(src.constScanLine(y));
        QRgb *dstLine = reinterpret_cast<QRgb*>(result.scanLine(y));
        for (int x = 0; x < w; ++x) {
            const QRgb px = srcLine[x];
            const double t = qBound(0.0, (x * dx + y * dy - minProj) / denom, 1.0);
            const double blend = rampOpacity * t;
            dstLine[x] = qRgba(clamp255d(qRed(px) + blend * (kr - qRed(px))),
                               clamp255d(qGreen(px) + blend * (kg - qGreen(px))),
                               clamp255d(qBlue(px) + blend * (kb - qBlue(px))),
                               qAlpha(px));
        }
    }

    return result;
}

QImage ScalarEffects::applyFill(const QImage &input, QColor fillColor, double opacity)
{
    const double fillOpacity = qBound(0.0, opacity, 1.0);
    if (fillOpacity <= 0.0)
        return input;

    QImage src = input.convertToFormat(QImage::Format_ARGB32);
    const int w = src.width();
    const int h = src.height();
    QImage result(w, h, QImage::Format_ARGB32);
    const int kr = fillColor.red();
    const int kg = fillColor.green();
    const int kb = fillColor.blue();

    for (int y = 0; y < h; ++y) {
        const QRgb *srcLine = reinterpret_cast<const QRgb*>(src.constScanLine(y));
        QRgb *dstLine = reinterpret_cast<QRgb*>(result.scanLine(y));
        for (int x = 0; x < w; ++x) {
            const QRgb px = srcLine[x];
            dstLine[x] = qRgba(clamp255d(qRed(px) + fillOpacity * (kr - qRed(px))),
                               clamp255d(qGreen(px) + fillOpacity * (kg - qGreen(px))),
                               clamp255d(qBlue(px) + fillOpacity * (kb - qBlue(px))),
                               qAlpha(px));
        }
    }

    return result;
}

QImage ScalarEffects::applyBloom(const QImage &input, double threshold,
                                        double radius, double intensity)
{
    const double bloomIntensity = qBound(0.0, intensity, 2.0);
    if (bloomIntensity <= 0.0)
        return input;

    QImage src = input.convertToFormat(QImage::Format_ARGB32);
    const int w = src.width();
    const int h = src.height();
    QImage result(w, h, QImage::Format_ARGB32);
    QVector<double> bright(w * h * 3, 0.0);
    const double t = qBound(0.0, threshold, 255.0);

    for (int y = 0; y < h; ++y) {
        const QRgb *line = reinterpret_cast<const QRgb*>(src.constScanLine(y));
        for (int x = 0; x < w; ++x) {
            const int a = qAlpha(line[x]);
            if (a <= 0)
                continue;
            const int r = qRed(line[x]);
            const int g = qGreen(line[x]);
            const int b = qBlue(line[x]);
            if (luma709(r, g, b) > t) {
                const int idx = (y * w + x) * 3;
                const double alphaWeight = static_cast<double>(a) / 255.0;
                bright[idx] = r * alphaWeight;
                bright[idx + 1] = g * alphaWeight;
                bright[idx + 2] = b * alphaWeight;
            }
        }
    }

    const int blurRadius = qBound(0, static_cast<int>(std::round(radius)), 80);
    QVector<double> bloom = bright;
    for (int pass = 0; pass < 3; ++pass)
        bloom = boxBlurRgbBuffer(bloom, w, h, blurRadius);

    for (int y = 0; y < h; ++y) {
        const QRgb *srcLine = reinterpret_cast<const QRgb*>(src.constScanLine(y));
        QRgb *dstLine = reinterpret_cast<QRgb*>(result.scanLine(y));
        for (int x = 0; x < w; ++x) {
            const QRgb px = srcLine[x];
            const int idx = (y * w + x) * 3;
            const double br = qBound(0.0, bloom[idx] * bloomIntensity, 255.0);
            const double bg = qBound(0.0, bloom[idx + 1] * bloomIntensity, 255.0);
            const double bb = qBound(0.0, bloom[idx + 2] * bloomIntensity, 255.0);
            dstLine[x] = qRgba(clamp255d(255.0 - (255.0 - qRed(px)) * (255.0 - br) / 255.0),
                               clamp255d(255.0 - (255.0 - qGreen(px)) * (255.0 - bg) / 255.0),
                               clamp255d(255.0 - (255.0 - qBlue(px)) * (255.0 - bb) / 255.0),
                               qAlpha(px));
        }
    }

    return result;
}

QImage ScalarEffects::applyScanlines(const QImage &input, double lineSpacing,
                                            double darkness, double opacity)
{
    const double dark = qBound(0.0, darkness, 1.0);
    const double scanOpacity = qBound(0.0, opacity, 1.0);
    if (dark <= 0.0 || scanOpacity <= 0.0)
        return input;

    QImage src = input.convertToFormat(QImage::Format_ARGB32);
    const int w = src.width();
    const int h = src.height();
    QImage result(w, h, QImage::Format_ARGB32);
    const int spacing = qBound(2, static_cast<int>(std::round(lineSpacing)), 20);
    const double amount = dark * scanOpacity;
    const double maskAmount = amount * 0.08;

    for (int y = 0; y < h; ++y) {
        const QRgb *srcLine = reinterpret_cast<const QRgb*>(src.constScanLine(y));
        QRgb *dstLine = reinterpret_cast<QRgb*>(result.scanLine(y));
        const double scanMul = (y % spacing) == 0 ? (1.0 - amount) : 1.0;
        for (int x = 0; x < w; ++x) {
            const QRgb px = srcLine[x];
            double rm = scanMul;
            double gm = scanMul;
            double bm = scanMul;
            switch (x % 3) {
            case 0:
                rm *= 1.0 + maskAmount;
                gm *= 1.0 - maskAmount;
                bm *= 1.0 - maskAmount;
                break;
            case 1:
                rm *= 1.0 - maskAmount;
                gm *= 1.0 + maskAmount;
                bm *= 1.0 - maskAmount;
                break;
            default:
                rm *= 1.0 - maskAmount;
                gm *= 1.0 - maskAmount;
                bm *= 1.0 + maskAmount;
                break;
            }
            dstLine[x] = qRgba(clamp255d(qRed(px) * rm),
                               clamp255d(qGreen(px) * gm),
                               clamp255d(qBlue(px) * bm),
                               qAlpha(px));
        }
    }

    return result;
}

QImage ScalarEffects::applyHalftone(const QImage &input, double dotSize,
                                           double angleDegrees)
{
    QImage src = input.convertToFormat(QImage::Format_ARGB32);
    const int w = src.width();
    const int h = src.height();
    QImage result(w, h, QImage::Format_ARGB32);
    const double size = static_cast<double>(qBound(2, static_cast<int>(std::round(dotSize)), 30));
    const double angle = angleDegrees * M_PI / 180.0;
    const double ca = std::cos(angle);
    const double sa = std::sin(angle);
    const double cx = (w - 1) * 0.5;
    const double cy = (h - 1) * 0.5;
    const double maxRadius = size * 0.7071067811865476;

    for (int y = 0; y < h; ++y) {
        const QRgb *srcLine = reinterpret_cast<const QRgb*>(src.constScanLine(y));
        QRgb *dstLine = reinterpret_cast<QRgb*>(result.scanLine(y));
        for (int x = 0; x < w; ++x) {
            const QRgb px = srcLine[x];
            const double tx = x - cx;
            const double ty = y - cy;
            const double rx = tx * ca + ty * sa;
            const double ry = -tx * sa + ty * ca;
            const double cellCx = (std::floor(rx / size) + 0.5) * size;
            const double cellCy = (std::floor(ry / size) + 0.5) * size;
            const double dist = std::sqrt((rx - cellCx) * (rx - cellCx)
                                        + (ry - cellCy) * (ry - cellCy));
            const double darkness = 1.0 - luma709(qRed(px), qGreen(px), qBlue(px)) / 255.0;
            const double radius = std::sqrt(qBound(0.0, darkness, 1.0)) * maxRadius;
            const int value = dist <= radius ? 0 : 255;
            dstLine[x] = qRgba(value, value, value, qAlpha(px));
        }
    }

    return result;
}

QImage ScalarEffects::applyCurves(const QImage &input, double shadows,
                                         double highlights, double midContrast)
{
    const double shadowAdjust = qBound(-100.0, shadows, 100.0) / 100.0;
    const double highlightAdjust = qBound(-100.0, highlights, 100.0) / 100.0;
    const double midAdjust = qBound(-100.0, midContrast, 100.0) / 100.0;
    if (shadowAdjust == 0.0 && highlightAdjust == 0.0 && midAdjust == 0.0)
        return input;

    QImage src = input.convertToFormat(QImage::Format_ARGB32);
    const int w = src.width();
    const int h = src.height();
    QImage result(w, h, QImage::Format_ARGB32);
    const double contrastFactor = std::pow(2.0, midAdjust);

    auto curve = [&](int value) -> int {
        const double v = value / 255.0;
        double out = v;
        const double shadowWeight = 1.0 - smoothstep(v);
        const double highlightWeight = smoothstep(v);
        out += shadowAdjust * 0.35 * shadowWeight * (1.0 - v);
        out += highlightAdjust * 0.35 * highlightWeight * v;
        out = 0.5 + (out - 0.5) * contrastFactor;
        return clamp255d(qBound(0.0, out, 1.0) * 255.0);
    };

    for (int y = 0; y < h; ++y) {
        const QRgb *srcLine = reinterpret_cast<const QRgb*>(src.constScanLine(y));
        QRgb *dstLine = reinterpret_cast<QRgb*>(result.scanLine(y));
        for (int x = 0; x < w; ++x) {
            const QRgb px = srcLine[x];
            dstLine[x] = qRgba(curve(qRed(px)),
                               curve(qGreen(px)),
                               curve(qBlue(px)),
                               qAlpha(px));
        }
    }

    return result;
}

QImage ScalarEffects::applyChannelMixer(const QImage &input, double redFromRed,
                                               double greenFromGreen, double blueFromBlue)
{
    const double redGain = qBound(0.0, redFromRed, 200.0) / 100.0;
    const double greenGain = qBound(0.0, greenFromGreen, 200.0) / 100.0;
    const double blueGain = qBound(0.0, blueFromBlue, 200.0) / 100.0;
    if (redGain == 1.0 && greenGain == 1.0 && blueGain == 1.0)
        return input;

    QImage src = input.convertToFormat(QImage::Format_ARGB32);
    const int w = src.width();
    const int h = src.height();
    QImage result(w, h, QImage::Format_ARGB32);

    for (int y = 0; y < h; ++y) {
        const QRgb *srcLine = reinterpret_cast<const QRgb*>(src.constScanLine(y));
        QRgb *dstLine = reinterpret_cast<QRgb*>(result.scanLine(y));
        for (int x = 0; x < w; ++x) {
            const QRgb px = srcLine[x];
            dstLine[x] = qRgba(clamp255d(qRed(px) * redGain),
                               clamp255d(qGreen(px) * greenGain),
                               clamp255d(qBlue(px) * blueGain),
                               qAlpha(px));
        }
    }

    return result;
}

QImage ScalarEffects::applyVibrance(const QImage &input, double vibrance)
{
    const double amount = qBound(-100.0, vibrance, 100.0) / 100.0;
    if (amount == 0.0)
        return input;

    QImage src = input.convertToFormat(QImage::Format_ARGB32);
    const int w = src.width();
    const int h = src.height();
    QImage result(w, h, QImage::Format_ARGB32);

    auto hueDegrees = [](int r, int g, int b) -> double {
        const double rd = r / 255.0;
        const double gd = g / 255.0;
        const double bd = b / 255.0;
        const double maxC = std::max({ rd, gd, bd });
        const double minC = std::min({ rd, gd, bd });
        const double chroma = maxC - minC;
        if (chroma <= 1e-9)
            return 0.0;
        double hue = 0.0;
        if (maxC == rd) {
            hue = 60.0 * std::fmod((gd - bd) / chroma, 6.0);
        } else if (maxC == gd) {
            hue = 60.0 * (((bd - rd) / chroma) + 2.0);
        } else {
            hue = 60.0 * (((rd - gd) / chroma) + 4.0);
        }
        if (hue < 0.0)
            hue += 360.0;
        return hue;
    };

    for (int y = 0; y < h; ++y) {
        const QRgb *srcLine = reinterpret_cast<const QRgb*>(src.constScanLine(y));
        QRgb *dstLine = reinterpret_cast<QRgb*>(result.scanLine(y));
        for (int x = 0; x < w; ++x) {
            const QRgb px = srcLine[x];
            const int r = qRed(px);
            const int g = qGreen(px);
            const int b = qBlue(px);
            const double saturation = rgbSaturation01(r, g, b);
            const double hue = hueDegrees(r, g, b);
            const bool skinHue = hue >= 15.0 && hue <= 55.0 && r > g && g >= b
                && saturation > 0.08 && saturation < 0.75;
            const double skinProtect = skinHue ? 0.45 : 1.0;
            const double boost = amount > 0.0
                ? amount * (1.0 - saturation) * 1.25 * skinProtect
                : amount * (0.6 + 0.4 * (1.0 - saturation));
            const double factor = qMax(0.0, 1.0 + boost);
            const double lum = luma709(r, g, b);
            dstLine[x] = qRgba(clamp255d(lum + (r - lum) * factor),
                               clamp255d(lum + (g - lum) * factor),
                               clamp255d(lum + (b - lum) * factor),
                               qAlpha(px));
        }
    }

    return result;
}

QImage ScalarEffects::applyPhotoFilter(const QImage &input, QColor filterColor,
                                              double density)
{
    const double amount = qBound(0.0, density, 100.0) / 100.0;
    if (amount <= 0.0)
        return input;

    QImage src = input.convertToFormat(QImage::Format_ARGB32);
    const int w = src.width();
    const int h = src.height();
    QImage result(w, h, QImage::Format_ARGB32);
    const double fr = filterColor.red();
    const double fg = filterColor.green();
    const double fb = filterColor.blue();
    const double filterLum = luma709(filterColor.red(), filterColor.green(), filterColor.blue());

    for (int y = 0; y < h; ++y) {
        const QRgb *srcLine = reinterpret_cast<const QRgb*>(src.constScanLine(y));
        QRgb *dstLine = reinterpret_cast<QRgb*>(result.scanLine(y));
        for (int x = 0; x < w; ++x) {
            const QRgb px = srcLine[x];
            const double lum = luma709(qRed(px), qGreen(px), qBlue(px));
            double tr = lum;
            double tg = lum;
            double tb = lum;
            if (filterLum > 1e-9) {
                const double scale = lum / filterLum;
                tr = qBound(0.0, fr * scale, 255.0);
                tg = qBound(0.0, fg * scale, 255.0);
                tb = qBound(0.0, fb * scale, 255.0);
            }
            double outR = qRed(px) + amount * (tr - qRed(px));
            double outG = qGreen(px) + amount * (tg - qGreen(px));
            double outB = qBlue(px) + amount * (tb - qBlue(px));
            const double lumaDelta = lum - luma709(clamp255d(outR), clamp255d(outG), clamp255d(outB));
            outR += lumaDelta;
            outG += lumaDelta;
            outB += lumaDelta;
            dstLine[x] = qRgba(clamp255d(outR),
                               clamp255d(outG),
                               clamp255d(outB),
                               qAlpha(px));
        }
    }

    return result;
}

QImage ScalarEffects::applyTritone(const QImage &input, QColor shadowColor,
                                          double blend)
{
    const double amount = qBound(0.0, blend, 1.0);
    if (amount <= 0.0)
        return input;

    QImage src = input.convertToFormat(QImage::Format_ARGB32);
    const int w = src.width();
    const int h = src.height();
    QImage result(w, h, QImage::Format_ARGB32);
    const double sr = shadowColor.red();
    const double sg = shadowColor.green();
    const double sb = shadowColor.blue();

    for (int y = 0; y < h; ++y) {
        const QRgb *srcLine = reinterpret_cast<const QRgb*>(src.constScanLine(y));
        QRgb *dstLine = reinterpret_cast<QRgb*>(result.scanLine(y));
        for (int x = 0; x < w; ++x) {
            const QRgb px = srcLine[x];
            const double lum = luma709(qRed(px), qGreen(px), qBlue(px)) / 255.0;
            double tr = 128.0;
            double tg = 128.0;
            double tb = 128.0;
            if (lum <= 0.5) {
                const double t = smoothstep(lum / 0.5);
                tr = sr + t * (128.0 - sr);
                tg = sg + t * (128.0 - sg);
                tb = sb + t * (128.0 - sb);
            } else {
                const double t = smoothstep((lum - 0.5) / 0.5);
                tr = 128.0 + t * 127.0;
                tg = 128.0 + t * 127.0;
                tb = 128.0 + t * 127.0;
            }
            dstLine[x] = qRgba(clamp255d(qRed(px) + amount * (tr - qRed(px))),
                               clamp255d(qGreen(px) + amount * (tg - qGreen(px))),
                               clamp255d(qBlue(px) + amount * (tb - qBlue(px))),
                               qAlpha(px));
        }
    }

    return result;
}

QImage ScalarEffects::applyBrightnessContrastEffect(const QImage &input,
                                                           double brightness,
                                                           double contrast)
{
    const double b = qBound(-100.0, brightness, 100.0);
    const double c = qBound(-100.0, contrast, 100.0);
    if (b == 0.0 && c == 0.0)
        return input;

    const double brightnessOffset = b * 2.55;
    double contrastFactor = (100.0 + c) / 100.0;
    contrastFactor *= contrastFactor;

    uint8_t lut[256];
    for (int i = 0; i < 256; ++i) {
        double v = i + brightnessOffset;
        v = ((v / 255.0 - 0.5) * contrastFactor + 0.5) * 255.0;
        lut[i] = static_cast<uint8_t>(clamp255d(v));
    }

    QImage src = input.convertToFormat(QImage::Format_ARGB32);
    const int w = src.width();
    const int h = src.height();
    QImage result(w, h, QImage::Format_ARGB32);

    for (int y = 0; y < h; ++y) {
        const QRgb *srcLine = reinterpret_cast<const QRgb*>(src.constScanLine(y));
        QRgb *dstLine = reinterpret_cast<QRgb*>(result.scanLine(y));
        for (int x = 0; x < w; ++x) {
            const QRgb px = srcLine[x];
            dstLine[x] = qRgba(lut[qRed(px)],
                               lut[qGreen(px)],
                               lut[qBlue(px)],
                               qAlpha(px));
        }
    }

    return result;
}

QImage ScalarEffects::applyBulge(const QImage &input, double amount, double radius)
{
    const double strength = qBound(-100.0, amount, 100.0) / 100.0;
    const double normRadius = qBound(0.0, radius, 1.0);
    if (strength == 0.0 || normRadius <= 0.0)
        return input;

    QImage src = input.convertToFormat(QImage::Format_ARGB32);
    const int w = src.width();
    const int h = src.height();
    QImage result(w, h, QImage::Format_ARGB32);
    const double cx = (w - 1) * 0.5;
    const double cy = (h - 1) * 0.5;
    const double effectRadius = qMax(1e-9, qMin(w, h) * 0.5 * normRadius);

    for (int y = 0; y < h; ++y) {
        QRgb *dstLine = reinterpret_cast<QRgb*>(result.scanLine(y));
        for (int x = 0; x < w; ++x) {
            const double vx = x - cx;
            const double vy = y - cy;
            const double dist = std::sqrt(vx * vx + vy * vy);
            if (dist > effectRadius || dist <= 1e-9) {
                dstLine[x] = sampleArgbPixel(src, x, y);
                continue;
            }

            const double falloff = 1.0 - dist / effectRadius;
            const double scale = qMax(0.05, 1.0 - strength * falloff * falloff * 0.75);
            const int sx = static_cast<int>(std::round(cx + vx * scale));
            const int sy = static_cast<int>(std::round(cy + vy * scale));
            dstLine[x] = sampleArgbPixel(src, sx, sy);
        }
    }

    return result;
}

QImage ScalarEffects::applyTwirl(const QImage &input, double angleDegrees, double radius)
{
    const double angle = angleDegrees * M_PI / 180.0;
    const double normRadius = qBound(0.0, radius, 1.0);
    if (angle == 0.0 || normRadius <= 0.0)
        return input;

    QImage src = input.convertToFormat(QImage::Format_ARGB32);
    const int w = src.width();
    const int h = src.height();
    QImage result(w, h, QImage::Format_ARGB32);
    const double cx = (w - 1) * 0.5;
    const double cy = (h - 1) * 0.5;
    const double effectRadius = qMax(1e-9, qMin(w, h) * 0.5 * normRadius);

    for (int y = 0; y < h; ++y) {
        QRgb *dstLine = reinterpret_cast<QRgb*>(result.scanLine(y));
        for (int x = 0; x < w; ++x) {
            const double vx = x - cx;
            const double vy = y - cy;
            const double dist = std::sqrt(vx * vx + vy * vy);
            if (dist > effectRadius || dist <= 1e-9) {
                dstLine[x] = sampleArgbPixel(src, x, y);
                continue;
            }

            const double falloff = smoothstep(1.0 - dist / effectRadius);
            const double a = angle * falloff;
            const double ca = std::cos(a);
            const double sa = std::sin(a);
            const int sx = static_cast<int>(std::round(cx + vx * ca - vy * sa));
            const int sy = static_cast<int>(std::round(cy + vx * sa + vy * ca));
            dstLine[x] = sampleArgbPixel(src, sx, sy);
        }
    }

    return result;
}

QImage ScalarEffects::applyFlip(const QImage &input, int mode)
{
    if (input.isNull())
        return input;
    // Preserve the source format and alpha; both preview and export use this CPU path.
#if QT_VERSION >= QT_VERSION_CHECK(6, 9, 0)
    Qt::Orientations orientations;
    orientations.setFlag(Qt::Horizontal, mode != 1);
    orientations.setFlag(Qt::Vertical, mode != 0);
    return input.flipped(orientations);
#else
    return input.mirrored(mode != 1, mode != 0);
#endif
}

QImage ScalarEffects::applyMirror(const QImage &input, int mode)
{
    // Mirror has no neutral mode: adding it intentionally transforms the frame.
    // Negative modes are reserved as an explicit no-op for callers/tests.
    if (mode < 0)
        return input;

    QImage src = input.convertToFormat(QImage::Format_ARGB32);
    const int w = src.width();
    const int h = src.height();
    QImage result(w, h, QImage::Format_ARGB32);

    for (int y = 0; y < h; ++y) {
        QRgb *dstLine = reinterpret_cast<QRgb*>(result.scanLine(y));
        for (int x = 0; x < w; ++x) {
            int sx = x;
            int sy = y;
            switch (mode) {
            case 0:
                if (x >= w / 2)
                    sx = w - 1 - x;
                break;
            case 1:
                if (x < w / 2)
                    sx = w - 1 - x;
                break;
            case 2:
                if (y >= h / 2)
                    sy = h - 1 - y;
                break;
            case 3:
                if (y < h / 2)
                    sy = h - 1 - y;
                break;
            default:
                return input;
            }
            dstLine[x] = sampleArgbPixel(src, sx, sy);
        }
    }

    return result;
}

QImage ScalarEffects::applyPolarCoordinates(const QImage &input, int type, double amount)
{
    const double blend = qBound(0.0, amount, 1.0);
    if (blend <= 0.0)
        return input;

    QImage src = input.convertToFormat(QImage::Format_ARGB32);
    const int w = src.width();
    const int h = src.height();
    QImage result(w, h, QImage::Format_ARGB32);
    const double cx = (w - 1) * 0.5;
    const double cy = (h - 1) * 0.5;
    const double denomX = qMax(1, w);
    const double denomY = qMax(1, h - 1);
    const double maxRadius = qMax(1e-9, qMin(w, h) * 0.5);

    for (int y = 0; y < h; ++y) {
        QRgb *dstLine = reinterpret_cast<QRgb*>(result.scanLine(y));
        for (int x = 0; x < w; ++x) {
            double mappedX = x;
            double mappedY = y;
            if (type == 0) {
                const double theta = (static_cast<double>(x) / denomX) * 2.0 * M_PI - M_PI;
                const double r = (static_cast<double>(y) / denomY) * maxRadius;
                mappedX = cx + std::cos(theta) * r;
                mappedY = cy + std::sin(theta) * r;
            } else {
                const double nx = (static_cast<double>(x) - cx) / maxRadius;
                const double ny = (static_cast<double>(y) - cy) / maxRadius;
                const double r = qBound(0.0, std::sqrt(nx * nx + ny * ny), 1.0);
                const double theta = std::atan2(ny, nx);
                mappedX = ((theta + M_PI) / (2.0 * M_PI)) * denomX;
                mappedY = r * denomY;
            }

            const int sx = static_cast<int>(std::round(x + blend * (mappedX - x)));
            const int sy = static_cast<int>(std::round(y + blend * (mappedY - y)));
            dstLine[x] = sampleArgbPixel(src, sx, sy);
        }
    }

    return result;
}

QImage ScalarEffects::applyMotionTile(const QImage &input, int tilesX, int tilesY, bool mirrorEdges)
{
    const int tx = qBound(1, tilesX, 10);
    const int ty = qBound(1, tilesY, 10);
    // MotionTile becomes a true transform once either tile count exceeds one;
    // the 1x1 setting is the explicit neutral case.
    if (tx == 1 && ty == 1)
        return input;

    QImage src = input.convertToFormat(QImage::Format_ARGB32);
    const int w = src.width();
    const int h = src.height();
    QImage result(w, h, QImage::Format_ARGB32);

    auto tileCoord = [mirrorEdges](int pos, int size, int tiles) -> int {
        if (size <= 1)
            return 0;
        const int scaled = pos * tiles;
        const int segment = scaled / size;
        int local = scaled % size;
        if (local < 0)
            local += size;
        if (mirrorEdges && (segment % 2) != 0)
            local = size - 1 - local;
        return qBound(0, local, size - 1);
    };

    for (int y = 0; y < h; ++y) {
        QRgb *dstLine = reinterpret_cast<QRgb*>(result.scanLine(y));
        const int sy = tileCoord(y, h, ty);
        for (int x = 0; x < w; ++x) {
            const int sx = tileCoord(x, w, tx);
            dstLine[x] = sampleArgbPixel(src, sx, sy);
        }
    }

    return result;
}

QImage ScalarEffects::applyFilmGrain(const QImage &input, double amount,
                                            int size, double colorAmount,
                                            bool seedPerFrame)
{
    const double strength = qBound(0.0, amount, 1.0);
    if (input.isNull() || strength <= 0.0)
        return input;

    const int grainSize = qBound(1, size, 4);
    const double chroma = qBound(0.0, colorAmount, 1.0);
    QImage source = input.convertToFormat(QImage::Format_ARGB32);
    QImage result = source.copy();

    // applyEffect has no frame timestamp. When per-frame seeding is enabled,
    // derive the seed from the decoded pixels so preview/export calls with the
    // same source frame produce exactly the same grain without mutable state.
    const std::uint32_t frameSeed = seedPerFrame
        ? grainImageSeed(source)
        : 0x6d2b79f5u;
    const double amplitude = strength * 64.0;

    auto signedNoise = [](std::uint32_t value) -> double {
        const int centered = static_cast<int>(value & 0xffffu) - 32768;
        return static_cast<double>(centered) / 32768.0;
    };

    for (int y = 0; y < result.height(); ++y) {
        const QRgb *srcLine = reinterpret_cast<const QRgb *>(source.constScanLine(y));
        QRgb *dstLine = reinterpret_cast<QRgb *>(result.scanLine(y));
        const std::uint32_t cellY = static_cast<std::uint32_t>(y / grainSize);
        for (int x = 0; x < result.width(); ++x) {
            const std::uint32_t cellX = static_cast<std::uint32_t>(x / grainSize);
            const std::uint32_t pixelSeed = grainHash(
                frameSeed ^ (cellX * 0x9e3779b9u) ^ (cellY * 0x85ebca6bu));
            const double lumaNoise = signedNoise(pixelSeed);
            const double redNoise = signedNoise(grainHash(pixelSeed ^ 0xa511e9b3u));
            const double greenNoise = signedNoise(grainHash(pixelSeed ^ 0x63d83595u));
            const double blueNoise = signedNoise(grainHash(pixelSeed ^ 0xc2b2ae35u));
            const double lumaWeight = 1.0 - chroma;
            const QRgb pixel = srcLine[x];
            const int r = clamp255d(qRed(pixel) + amplitude
                                    * (lumaNoise * lumaWeight + redNoise * chroma));
            const int g = clamp255d(qGreen(pixel) + amplitude
                                    * (lumaNoise * lumaWeight + greenNoise * chroma));
            const int b = clamp255d(qBlue(pixel) + amplitude
                                    * (lumaNoise * lumaWeight + blueNoise * chroma));
            dstLine[x] = qRgba(r, g, b, qAlpha(pixel));
        }
    }

    return result;
}

QImage ScalarEffects::applyCornerPinSimple(const QImage &input,
                                                  double horizontalTilt,
                                                  double verticalTilt)
{
    const double hTilt = qBound(-100.0, horizontalTilt, 100.0) / 200.0;
    const double vTilt = qBound(-100.0, verticalTilt, 100.0) / 200.0;
    if (hTilt == 0.0 && vTilt == 0.0)
        return input;

    QImage src = input.convertToFormat(QImage::Format_ARGB32);
    const int w = src.width();
    const int h = src.height();
    QImage result(w, h, QImage::Format_ARGB32);
    const double cx = (w - 1) * 0.5;
    const double cy = (h - 1) * 0.5;
    const double halfW = qMax(0.5, (w - 1) * 0.5);
    const double halfH = qMax(0.5, (h - 1) * 0.5);

    for (int y = 0; y < h; ++y) {
        QRgb *dstLine = reinterpret_cast<QRgb*>(result.scanLine(y));
        const double ny = (static_cast<double>(y) - cy) / halfH;
        for (int x = 0; x < w; ++x) {
            const double nx = (static_cast<double>(x) - cx) / halfW;
            const double scaleX = qMax(0.25, 1.0 + hTilt * ny);
            const double scaleY = qMax(0.25, 1.0 + vTilt * nx);
            const int sx = static_cast<int>(std::round(cx + (x - cx) / scaleX));
            const int sy = static_cast<int>(std::round(cy + (y - cy) / scaleY));
            dstLine[x] = sampleArgbPixel(src, sx, sy);
        }
    }

    return result;
}

QImage ScalarEffects::applyLensDistortion(const QImage &input,
                                                 const VideoEffect &effect)
{
    auto parameter = [&](const char *name, double lo, double hi, double fallback) {
        const double v = effectctrl::paramValue(effect, QString::fromLatin1(name));
        return std::isfinite(v) ? qBound(lo, v, hi) : fallback;
    };
    const double k1 = parameter("k1", -0.5, 0.5, 0.0);
    const double k2 = parameter("k2", -0.5, 0.5, 0.0);
    const double scale = parameter("scale", 0.5, 2.0, 1.0);
    const double centerX = parameter("centerX", -0.5, 0.5, 0.0);
    const double centerY = parameter("centerY", -0.5, 0.5, 0.0);
    // Return the original storage, including format, alpha and row padding.
    if (input.isNull()
        || (k1 == 0.0 && k2 == 0.0 && scale == 1.0
            && centerX == 0.0 && centerY == 0.0))
        return input;
    // ARGB32 keeps source alpha in the same bilinear resampling as RGB.
    const QImage src = input.convertToFormat(QImage::Format_ARGB32);
    QImage out(src.size(), QImage::Format_ARGB32);
    out.fill(Qt::black);
    const double shortSide = std::min(src.width(), src.height());
    const double radius = shortSide * 0.5;
    // Integer coordinates denote pixel centers. GLSL uses uv*size - 0.5.
    const double cx = (src.width() - 1) * 0.5 + centerX * shortSide;
    const double cy = (src.height() - 1) * 0.5 + centerY * shortSide;
    for (int py = 0; py < out.height(); ++py) {
        uchar *dst = out.scanLine(py);
        for (int px = 0; px < out.width(); ++px) {
            const double x = (px - cx) / radius;
            const double y = (py - cy) / radius;
            const double r2 = x * x + y * y;
            const double factor = (1.0 + k1 * r2 + k2 * r2 * r2) / scale;
            const double sx = cx + radius * x * factor;
            const double sy = cy + radius * y * factor;
            if (sx < 0.0 || sy < 0.0 || sx > src.width() - 1.0
                || sy > src.height() - 1.0)
                continue; // The fill; opaque black matches kFragLensDistortion.
            const int x0 = static_cast<int>(std::floor(sx));
            const int y0 = static_cast<int>(std::floor(sy));
            const int x1 = std::min(x0 + 1, src.width() - 1);
            const int y1 = std::min(y0 + 1, src.height() - 1);
            const double fx = sx - x0, fy = sy - y0;
            const uchar *a = src.constScanLine(y0);
            const uchar *b = src.constScanLine(y1);
            for (int ch = 0; ch < 4; ++ch) {
                const double top = a[x0 * 4 + ch] * (1.0 - fx) + a[x1 * 4 + ch] * fx;
                const double bottom = b[x0 * 4 + ch] * (1.0 - fx) + b[x1 * 4 + ch] * fx;
                dst[px * 4 + ch] = static_cast<uchar>(clamp255d(top * (1.0 - fy) + bottom * fy));
            }
        }
    }
    return out;
}

namespace {

float decodeCameraLog(float v, int input)
{
    switch (input) {
    case 0:
        return v >= 171.2102946929f / 1023.0f
            ? std::pow(10.0f, (v * 1023.0f - 420.0f) / 261.5f) * 0.19f - 0.01f
            : (v * 1023.0f - 95.0f) * 0.01125f / (171.2102946929f - 95.0f);
    case 1:
        return v > 5.367655f * 0.010591f + 0.092809f
            ? (std::pow(10.0f, (v - 0.385537f) / 0.247190f) - 0.052272f) / 5.555556f
            : (v - 0.092809f) / 5.367655f;
    case 2:
        return v >= 0.181f
            ? std::pow(10.0f, (v - 0.598206f) / 0.241514f) - 0.00873f
            : (v - 0.125f) / 5.6f;
    default: {
        const float black = std::pow(10.0f, (95.0f - 685.0f) * 0.002f / 0.6f);
        return (std::pow(10.0f, (v * 1023.0f - 685.0f) * 0.002f / 0.6f) - black)
            / (1.0f - black);
    }
    }
}
}

void ScalarEffects::logToRec709Gamut(int input, float &r, float &g, float &b)
{
    static constexpr float matrices[4][3][3] = {
        {{1.6269474f, -0.5401385f, -0.0868088f},
         {-0.1785155f, 1.4179409f, -0.2394254f},
         {-0.0444361f, -0.1959718f, 1.2404079f}},
        {{1.617523f, -0.537287f, -0.080237f},
         {-0.070573f, 1.334613f, -0.264040f},
         {-0.021102f, -0.226954f, 1.248056f}},
        {{1.806576f, -0.695697f, -0.110879f},
         {-0.170090f, 1.305955f, -0.135865f},
         {-0.025206f, -0.154468f, 1.179674f}},
        {{1.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f}}
    };
    const auto &m = matrices[std::clamp(input, 0, 3)];
    const float nr = m[0][0] * r + m[0][1] * g + m[0][2] * b;
    const float ng = m[1][0] * r + m[1][1] * g + m[1][2] * b;
    const float nb = m[2][0] * r + m[2][1] * g + m[2][2] * b;
    r = nr; g = ng; b = nb;
}

QImage ScalarEffects::applyLogToRec709(const QImage &input, const VideoEffect &effect)
{
    if (input.isNull()) return input;
    const auto bounded = [](double v, double low, double high) {
        return std::isfinite(v) ? std::clamp(v, low, high) : 0.0;
    };
    const int camera = static_cast<int>(std::round(bounded(effect.param1, 0.0, 3.0)));
    const int output = static_cast<int>(std::round(bounded(effect.param3, 0.0, 2.0)));
    const float exposure = std::exp2(static_cast<float>(bounded(effect.param2, -3.0, 3.0)));
    const auto encode = [output](float linear) {
        float v = std::clamp(linear, 0.0f, 1.0f);
        if (output == 0) v = std::pow(v, 1.0f / 2.4f);
        else if (output == 2)
            v = v < 0.018f ? 4.5f * v : 1.099f * std::pow(v, 0.45f) - 0.099f;
        return static_cast<uchar>(std::clamp(std::lround(v * 255.0f), 0L, 255L));
    };
    // CPU SSOT: VideoPlayer and tlrender both reach this through applyEffectStack.
    // Preserve alpha here without changing any other effect's format contract.
    QImage result = input.convertToFormat(QImage::Format_ARGB32);
    for (int y = 0; y < result.height(); ++y) {
        auto *pixels = reinterpret_cast<QRgb *>(result.scanLine(y));
        for (int x = 0; x < result.width(); ++x) {
            const QRgb p = pixels[x];
            float r = decodeCameraLog(qRed(p) / 255.0f, camera) * exposure;
            float g = decodeCameraLog(qGreen(p) / 255.0f, camera) * exposure;
            float b = decodeCameraLog(qBlue(p) / 255.0f, camera) * exposure;
            logToRec709Gamut(camera, r, g, b);
            pixels[x] = qRgba(encode(r), encode(g), encode(b), qAlpha(p));
        }
    }
    return result;
}

// US-404: shared CPU kernels for clip-local preview and timeline export.
namespace {
constexpr double kWarpTau = 6.28318530717958647692;

double warpParam(double value, double low, double high)
{
    return std::isfinite(value) ? std::clamp(value, low, high) : low;
}

bool skipWarp(const QImage &image, const VideoEffect &effect)
{
    return image.isNull() || !std::isfinite(effect.param1)
        || effect.param1 == 0.0;
}

WarpConfig radialWarpConfig(const QImage &image, WarpType type, double radius)
{
    WarpConfig config;
    config.type = type;
    // Individual WarpDistortion kernels take pixel coordinates and radii.
    config.center = QPointF(image.width() * 0.5, image.height() * 0.5);
    config.radius = warpParam(radius, 0.0, 1.0) * std::min(image.width(), image.height());
    return config;
}
}

QImage ScalarEffects::applyWarpWave(const QImage &input, const VideoEffect &effect)
{
    if (skipWarp(input, effect)) return input;
    WarpConfig config;
    config.type = WarpType::Wave;
    config.amplitude = warpParam(effect.param1, 0.0, 100.0);
    if (config.amplitude == 0.0) return input;
    // UI frequency is cycles over image height; phase is cycles, not radians.
    config.frequency = kWarpTau * warpParam(effect.param2, 0.1, 20.0) / input.height();
    config.phase = kWarpTau * warpParam(effect.param3, 0.0, 1.0);
    // The legacy kernel offsets Y as a function of X. Transposing both sides
    // gives horizontal displacement per row without changing that kernel.
    const QTransform transpose(0, 1, 1, 0, 0, 0);
    return WarpDistortion::applyWave(input.transformed(transpose), config.amplitude,
                                    config.frequency, config.phase).transformed(transpose);
}

QImage ScalarEffects::applyWarpRipple(const QImage &input, const VideoEffect &effect)
{
    if (skipWarp(input, effect)) return input;
    WarpConfig config = radialWarpConfig(input, WarpType::Ripple, effect.param3);
    config.amplitude = warpParam(effect.param1, 0.0, 100.0);
    if (config.radius == 0.0 || config.amplitude == 0.0) return input;
    config.frequency = kWarpTau * warpParam(effect.param2, 0.1, 20.0)
        / std::min(input.width(), input.height());

    QImage result = WarpDistortion::applyRipple(input, config.center,
                                               config.amplitude, config.frequency);
    // Ripple's legacy signature has no radius. Restore the exterior exactly.
    const QImage source = input.convertToFormat(QImage::Format_ARGB32);
    for (int y = 0; y < result.height(); ++y) {
        auto *row = reinterpret_cast<QRgb *>(result.scanLine(y));
        const auto *original = reinterpret_cast<const QRgb *>(source.constScanLine(y));
        for (int x = 0; x < result.width(); ++x) {
            const double dx = x - config.center.x(), dy = y - config.center.y();
            if (dx * dx + dy * dy >= config.radius * config.radius)
                row[x] = original[x];
        }
    }
    return result;
}

QImage ScalarEffects::applyWarpSpherize(const QImage &input, const VideoEffect &effect)
{
    if (skipWarp(input, effect)) return input;
    WarpConfig config = radialWarpConfig(input, WarpType::Spherize, effect.param2);
    if (config.radius == 0.0) return input;
    config.amount = warpParam(effect.param1, -1.0, 1.0);

    return WarpDistortion::applySpherize(input, config.center, config.radius, config.amount);
}

QImage ScalarEffects::applyWarpFisheye(const QImage &input, const VideoEffect &effect)
{
    if (skipWarp(input, effect)) return input;
    WarpConfig config = radialWarpConfig(input, WarpType::Fisheye, 0.5);
    const double amount = warpParam(effect.param1, 0.0, 1.0);
    if (amount == 0.0) return input;
    // Kernel power=1 is identity; >1 samples inward, moving features outward.
    config.amount = 1.0 + amount;

    return WarpDistortion::applyFisheye(input, config.center, config.radius, config.amount);
}

QImage ScalarEffects::applyWarpPinch(const QImage &input, const VideoEffect &effect)
{
    if (skipWarp(input, effect)) return input;
    WarpConfig config = radialWarpConfig(input, WarpType::Pinch, effect.param2);
    const double amount = warpParam(effect.param1, 0.0, 1.0);
    if (config.radius == 0.0 || amount == 0.0) return input;
    // Kernel exponent=1/amount: >1 samples outward, moving features inward.
    config.amount = 1.0 + amount;

    return WarpDistortion::applyPinch(input, config.center, config.radius, config.amount);
}

} // namespace

QImage applyColorCorrection(const QImage &input, const ColorCorrection &cc)
{
    return ScalarEffects::applyColorCorrection(input, cc);
}

QImage applyHslSecondary(const QImage &input, const HslSecondaryGrade &grade)
{
    return ScalarEffects::applyHslSecondary(input, grade);
}

QImage applyRgbLumaCurves(const QImage &input, const ClipCurveData &curves)
{
    return ScalarEffects::applyRgbLumaCurves(input, curves);
}

QImage applyEffect(const QImage &input, const VideoEffect &effect)
{
    return ScalarEffects::applyEffect(input, effect);
}

QImage applyEffectStack(const QImage &input, const ColorCorrection &cc,
                        const QVector<VideoEffect> &effects)
{
    return ScalarEffects::applyEffectStack(input, cc, effects);
}

QImage blendEffectMask(const QImage &before, const QImage &after,
                       const QVector<Mask> &masks)
{
    return ScalarEffects::blendEffectMask(before, after, masks);
}

QImage blendEffectMask(const QImage &before, const QImage &after,
                       const QVector<MaskShape> &shapes)
{
    QVector<Mask> masks;
    masks.reserve(shapes.size());
    for (MaskShape shape : shapes) {
        Mask mask;
        mask.shape = shape;
        mask.rect = QRectF(0.0, 0.0, 1.0, 1.0);
        mask.points = {QPointF(0.0, 0.0), QPointF(1.0, 0.0),
                       QPointF(1.0, 1.0), QPointF(0.0, 1.0)};
        masks.append(mask);
    }
    return ScalarEffects::blendEffectMask(before, after, masks);
}

} // namespace veditor_ref
