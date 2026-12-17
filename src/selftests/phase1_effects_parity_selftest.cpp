// Phase 1 (P1-1〜P1-7) R3 独立受け入れテスト: エフェクト / 色補正 / box blur / LUT キャッシュ。
//
// 最適化実装より先に SPEC の契約から作成し、ロックする。正解は最適化対象外の
// スカラー参照実装 veditor_ref (VideoEffectRef.cpp)。

#include "SelftestRegistry.h"

#include "../LutImporter.h"
#include "../VideoEffect.h"
#include "../VideoEffectRef.h"

#include <QDateTime>
#include <QFile>
#include <QFileDevice>
#include <QImage>
#include <QString>
#include <QTemporaryDir>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <thread>
#include <vector>

namespace {

struct Tally {
    int passed = 0;
    int failed = 0;

    void gate(const char *name, bool ok, const QString &detail = QString())
    {
        if (ok)
            ++passed;
        else
            ++failed;
        std::printf("[%s] %s%s%s\n", ok ? "PASS" : "FAIL", name,
                    detail.isEmpty() ? "" : " : ", detail.toUtf8().constData());
        std::fflush(stdout);
    }

    int finish(const char *suite) const
    {
        std::printf("%s: %d passed, %d failed\n", suite, passed, failed);
        std::fflush(stdout);
        selftests::reportTally(passed, failed, 0);
        return failed == 0 ? 0 : 1;
    }
};

// 決定論的乱数 (xorshift32)。実行環境に依存しない。
struct Rng {
    std::uint32_t state;
    explicit Rng(std::uint32_t seed) : state(seed ? seed : 1u) {}
    std::uint32_t next()
    {
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        return state;
    }
    double uniform(double lo, double hi)
    {
        return lo + (hi - lo) * (static_cast<double>(next()) / 4294967295.0);
    }
    // ほぼ恒等にならないよう、絶対値が scale の 25%〜100% の符号付き値。
    double signedStrong(double scale)
    {
        const double magnitude = uniform(0.25, 1.0) * scale;
        return (next() & 1u) ? magnitude : -magnitude;
    }
};

QImage makeImage(int width, int height, QImage::Format format)
{
    QImage image(width, height, QImage::Format_ARGB32);
    Rng rng(0x9e3779b9u ^ static_cast<std::uint32_t>(width * 4099 + height));
    for (int y = 0; y < height; ++y) {
        QRgb *line = reinterpret_cast<QRgb *>(image.scanLine(y));
        for (int x = 0; x < width; ++x) {
            const std::uint32_t noise = rng.next();
            const int r = (x * 255 / std::max(1, width - 1) + static_cast<int>(noise & 63u)) % 256;
            const int g = (y * 255 / std::max(1, height - 1) + static_cast<int>((noise >> 8) & 63u)) % 256;
            const int b = static_cast<int>((noise >> 16) & 255u);
            const int a = 64 + static_cast<int>((noise >> 24) % 192u);
            line[x] = qRgba(r, g, b, a);
        }
    }
    return image.convertToFormat(format);
}

// 画素バイトの完全一致。scanline 末尾のパディングは未初期化なので比較しない。
bool sameBytes(const QImage &a, const QImage &b)
{
    if (a.isNull() || b.isNull())
        return a.isNull() == b.isNull();
    if (a.size() != b.size() || a.format() != b.format())
        return false;
    const std::size_t rowBytes =
        static_cast<std::size_t>(a.width()) * static_cast<std::size_t>(a.depth() / 8);
    for (int y = 0; y < a.height(); ++y) {
        if (std::memcmp(a.constScanLine(y), b.constScanLine(y), rowBytes) != 0)
            return false;
    }
    return true;
}

const QImage::Format kFormats[] = {
    QImage::Format_RGBA8888, QImage::Format_RGB888, QImage::Format_ARGB32};

struct Size {
    int w;
    int h;
};
const Size kSizes[] = {{1, 1}, {257, 131}, {320, 180}};

QString describe(const QImage &input)
{
    return QStringLiteral("%1x%2 format=%3")
        .arg(input.width()).arg(input.height()).arg(static_cast<int>(input.format()));
}

struct ParamRange {
    double lo1, hi1, lo2, hi2, lo3, hi3;
};

// VideoEffect.h のパラメータ説明に基づく範囲。
ParamRange rangeFor(VideoEffectType type)
{
    using T = VideoEffectType;
    switch (type) {
    case T::Blur:                 return {1, 40, 0, 0, 0, 0};
    case T::Sharpen:              return {0, 10, 0, 0, 0, 0};
    case T::Mosaic:               return {2, 100, 0, 0, 0, 0};
    case T::ChromaKey:            return {0, 100, 0, 100, 0, 0};
    case T::Vignette:             return {0, 1, 0, 1, 0, 0};
    case T::Sepia:                return {0, 1, 0, 0, 0, 0};
    case T::DisplacementMap:      return {-200, 200, -200, 200, 0, 1};
    case T::FractalNoiseGen:      return {1, 20, 1, 8, 0, 10};
    case T::GaussianBlur:         return {0, 50, 0, 0, 0, 0};
    case T::DirectionalBlur:      return {-180, 360, 0, 100, 0, 0};
    case T::RadialBlur:           return {0, 50, 0, 1, 0, 0};
    case T::Glow:                 return {0, 255, 1, 40, 0, 3};
    case T::FindEdges:            return {0, 3, 0, 0, 0, 0};
    case T::Emboss:               return {0, 360, 0, 10, 0, 0};
    case T::Posterize:            return {2, 64, 0, 0, 0, 0};
    case T::Threshold:            return {0, 255, 0, 0, 0, 0};
    case T::Solarize:             return {0, 255, 0, 0, 0, 0};
    case T::Levels:               return {0, 255, 0, 255, 0.1, 5};
    case T::Tint:                 return {0, 1, 0, 0, 0, 0};
    case T::BlackWhite:           return {0, 2, 0, 2, 0, 2};
    case T::Exposure:             return {-5, 5, 0, 0, 0, 0};
    case T::HueSaturation:        return {-180, 180, -100, 100, -100, 100};
    case T::RGBSplit:             return {-50, 50, -50, 50, 0, 0};
    case T::WaveWarp:             return {0, 100, 1, 500, 0, 360};
    case T::Ripple:               return {0, 100, 1, 500, 0, 360};
    case T::GlitchVHS:            return {0, 1, 4, 64, 0, 1000};
    case T::GradientRamp:         return {0, 1, 0, 360, 0, 1};
    case T::Fill:                 return {0, 1, 0, 0, 0, 0};
    case T::Bloom:                return {0, 255, 1, 40, 0, 2};
    case T::Scanlines:            return {2, 20, 0, 1, 0, 1};
    case T::Halftone:             return {2, 30, 0, 360, 0, 0};
    case T::Curves:               return {-100, 100, -100, 100, -100, 100};
    case T::ChannelMixer:         return {0, 200, 0, 200, 0, 200};
    case T::Vibrance:             return {-100, 100, 0, 0, 0, 0};
    case T::PhotoFilter:          return {0, 100, 0, 0, 0, 0};
    case T::Tritone:              return {0, 1, 0, 0, 0, 0};
    case T::BrightnessContrast:   return {-100, 100, -100, 100, 0, 0};
    case T::Bulge:                return {-100, 100, 0, 1, 0, 0};
    case T::Twirl:                return {-360, 360, 0, 1, 0, 0};
    case T::Mirror:               return {0, 3, 0, 0, 0, 0};
    case T::PolarCoordinates:     return {0, 1, 0, 1, 0, 0};
    case T::MotionTile:           return {1, 10, 1, 10, 0, 1};
    case T::CornerPinSimple:      return {-100, 100, -100, 100, 0, 0};
    case T::FilmGrain:            return {0, 1, 1, 4, 0, 1};
    case T::Echo:                 return {0.02, 2, 1, 8, 0, 1};
    case T::LensDistortion:       return {-1, 1, -1, 1, 0.5, 2};
    case T::RollingShutterRepair: return {0, 1, 0, 1, 0, 1};
    case T::Flip:                 return {0, 2, 0, 0, 0, 0};
    case T::LumaKey:              return {0, 1, 0, 1, 0, 1};
    case T::ColorKey:             return {0, 1, 0, 1, 0, 0};
    case T::LogToRec709:          return {0, 3, -5, 5, 0, 2};
    case T::WarpWave:             return {0, 100, 0.1, 20, 0, 1};
    case T::WarpRipple:           return {0, 100, 0.1, 20, 0, 1};
    case T::WarpSpherize:         return {-1, 1, 0, 1, 0, 0};
    case T::WarpFisheye:          return {0, 1, 0, 0, 0, 0};
    case T::WarpPinch:            return {0, 1, 0, 1, 0, 0};
    case T::BroadcastSafe:        return {0, 1, 0, 1, 0, 0};
    case T::LeaveColor:           return {0, 180, 0, 1, 0, 0};
    case T::None:
    case T::Noise:
    case T::Grayscale:
    case T::Invert:
        break;
    }
    return {0, 0, 0, 0, 0, 0};
}

VideoEffect defaultEffect(VideoEffectType type)
{
    using T = VideoEffectType;
    using E = VideoEffect;
    switch (type) {
    case T::Blur:                 return E::createBlur();
    case T::Sharpen:              return E::createSharpen();
    case T::Mosaic:               return E::createMosaic();
    case T::ChromaKey:            return E::createChromaKey();
    case T::Vignette:             return E::createVignette();
    case T::Sepia:                return E::createSepia();
    case T::Grayscale:            return E::createGrayscale();
    case T::Invert:               return E::createInvert();
    case T::DisplacementMap:      return E::createDisplacementMap();
    case T::FractalNoiseGen:      return E::createFractalNoise();
    case T::GaussianBlur:         return E::createGaussianBlur();
    case T::DirectionalBlur:      return E::createDirectionalBlur();
    case T::RadialBlur:           return E::createRadialBlur();
    case T::Glow:                 return E::createGlow();
    case T::FindEdges:            return E::createFindEdges();
    case T::Emboss:               return E::createEmboss();
    case T::Posterize:            return E::createPosterize();
    case T::Threshold:            return E::createThreshold();
    case T::Solarize:             return E::createSolarize();
    case T::Levels:               return E::createLevels();
    case T::Tint:                 return E::createTint();
    case T::BlackWhite:           return E::createBlackWhite();
    case T::Exposure:             return E::createExposure();
    case T::HueSaturation:        return E::createHueSaturation();
    case T::RGBSplit:             return E::createRGBSplit();
    case T::WaveWarp:             return E::createWaveWarp();
    case T::Ripple:               return E::createRipple();
    case T::GlitchVHS:            return E::createGlitchVHS();
    case T::GradientRamp:         return E::createGradientRamp();
    case T::Fill:                 return E::createFill();
    case T::Bloom:                return E::createBloom();
    case T::Scanlines:            return E::createScanlines();
    case T::Halftone:             return E::createHalftone();
    case T::Curves:               return E::createCurves();
    case T::ChannelMixer:         return E::createChannelMixer();
    case T::Vibrance:             return E::createVibrance();
    case T::PhotoFilter:          return E::createPhotoFilter();
    case T::Tritone:              return E::createTritone();
    case T::BrightnessContrast:   return E::createBrightnessContrast();
    case T::Bulge:                return E::createBulge();
    case T::Twirl:                return E::createTwirl();
    case T::Mirror:               return E::createMirror();
    case T::PolarCoordinates:     return E::createPolarCoordinates();
    case T::MotionTile:           return E::createMotionTile();
    case T::CornerPinSimple:      return E::createCornerPinSimple();
    case T::FilmGrain:            return E::createFilmGrain();
    case T::Echo:                 return E::createEcho();
    case T::LensDistortion:       return E::createLensDistortion();
    case T::RollingShutterRepair: return E::createRollingShutterRepair();
    case T::LumaKey:              return E::createLumaKey();
    case T::ColorKey:             return E::createColorKey();
    case T::LogToRec709:          return E::createLogToRec709();
    case T::BroadcastSafe:        return E::createBroadcastSafe();
    case T::LeaveColor:           return E::createLeaveColor();
    default: {
        // factory を持たない型 (Flip / Warp* など)。
        VideoEffect effect;
        effect.type = type;
        const ParamRange range = rangeFor(type);
        effect.param1 = (range.lo1 + range.hi1) * 0.5;
        effect.param2 = (range.lo2 + range.hi2) * 0.5;
        effect.param3 = (range.lo3 + range.hi3) * 0.5;
        return effect;
    }
    }
}

// None / Noise を除く全型。allTypes() に載らない型も落とさないよう enum 値で列挙する。
std::vector<VideoEffectType> parityTypes()
{
    std::vector<VideoEffectType> types;
    for (int value = 1; value <= static_cast<int>(VideoEffectType::LeaveColor); ++value) {
        const auto type = static_cast<VideoEffectType>(value);
        if (type != VideoEffectType::Noise)
            types.push_back(type);
    }
    for (VideoEffectType type : VideoEffect::allTypes()) {
        if (type != VideoEffectType::None && type != VideoEffectType::Noise
            && std::find(types.begin(), types.end(), type) == types.end())
            types.push_back(type);
    }
    return types;
}

std::vector<VideoEffect> variantsFor(VideoEffectType type)
{
    const ParamRange range = rangeFor(type);
    std::vector<VideoEffect> variants;
    variants.push_back(defaultEffect(type));

    VideoEffect low = defaultEffect(type);
    low.param1 = range.lo1;
    low.param2 = range.lo2;
    low.param3 = range.lo3;
    low.keyColor = QColor(0, 0, 0);
    variants.push_back(low);

    VideoEffect high = defaultEffect(type);
    high.param1 = range.hi1;
    high.param2 = range.hi2;
    high.param3 = range.hi3;
    high.keyColor = QColor(255, 255, 255);
    variants.push_back(high);

    Rng rng(0x51f15eedu + static_cast<std::uint32_t>(type) * 7919u);
    for (int i = 0; i < 3; ++i) {
        VideoEffect random = defaultEffect(type);
        random.param1 = rng.uniform(range.lo1, range.hi1);
        random.param2 = rng.uniform(range.lo2, range.hi2);
        random.param3 = rng.uniform(range.lo3, range.hi3);
        const int r = static_cast<int>(rng.next() % 256u);
        const int g = static_cast<int>(rng.next() % 256u);
        const int b = static_cast<int>(rng.next() % 256u);
        random.keyColor = QColor(r, g, b);
        variants.push_back(random);
    }
    return variants;
}

// --- effects-ref-parity ----------------------------------------------------

bool effectParityGate(QString *detail)
{
    int compared = 0;
    int mismatched = 0;
    for (const Size &size : kSizes) {
        for (QImage::Format format : kFormats) {
            const QImage input = makeImage(size.w, size.h, format);
            for (VideoEffectType type : parityTypes()) {
                const std::vector<VideoEffect> variants = variantsFor(type);
                for (std::size_t v = 0; v < variants.size(); ++v) {
                    const QImage actual = VideoEffectProcessor::applyEffect(input, variants[v]);
                    const QImage expected = veditor_ref::applyEffect(input, variants[v]);
                    ++compared;
                    if (sameBytes(actual, expected))
                        continue;
                    if (mismatched++ == 0) {
                        *detail = QStringLiteral("first mismatch type=%1 variant=%2 %3")
                                      .arg(static_cast<int>(type)).arg(v).arg(describe(input));
                    }
                }
            }
        }
    }
    *detail += QStringLiteral(" (compared=%1 mismatched=%2)").arg(compared).arg(mismatched);
    return compared > 0 && mismatched == 0;
}

bool identityGate(QString *detail)
{
    for (const Size &size : kSizes) {
        for (QImage::Format format : kFormats) {
            const QImage input = makeImage(size.w, size.h, format);
            const ColorCorrection identity;
            if (!sameBytes(VideoEffectProcessor::applyColorCorrection(input, identity), input)
                || !sameBytes(veditor_ref::applyColorCorrection(input, identity), input)) {
                *detail = QStringLiteral("default ColorCorrection changed input %1")
                              .arg(describe(input));
                return false;
            }
            for (VideoEffectType type : parityTypes()) {
                for (VideoEffect effect : variantsFor(type)) {
                    effect.enabled = false;
                    if (!sameBytes(VideoEffectProcessor::applyEffect(input, effect), input)
                        || !sameBytes(veditor_ref::applyEffect(input, effect), input)) {
                        *detail = QStringLiteral("disabled effect changed input type=%1 %2")
                                      .arg(static_cast<int>(type)).arg(describe(input));
                        return false;
                    }
                }
            }
        }
    }
    return true;
}

std::vector<QVector<Mask>> maskSets()
{
    Mask rect;
    rect.shape = MaskShape::Rectangle;
    rect.rect = QRectF(0.1, 0.15, 0.55, 0.6);

    Mask ellipse;
    ellipse.shape = MaskShape::Ellipse;
    ellipse.rect = QRectF(0.25, 0.2, 0.6, 0.65);
    ellipse.feather.amount = 0.08;

    Mask polygon;
    polygon.shape = MaskShape::Polygon;
    polygon.points = {QPointF(0.1, 0.1), QPointF(0.9, 0.25), QPointF(0.45, 0.95)};
    polygon.opacity = 0.6;

    Mask path;
    path.shape = MaskShape::Path;
    path.points = {QPointF(0.2, 0.2), QPointF(0.8, 0.1), QPointF(0.7, 0.85), QPointF(0.15, 0.7)};
    path.expansion = 0.05;
    path.feather.amount = 0.03;

    Mask inverted = rect;
    inverted.inverted = true;

    Mask subtract = ellipse;
    subtract.mode = MaskMode::Subtract;

    return {{rect}, {ellipse}, {polygon}, {path}, {inverted}, {rect, subtract}};
}

bool maskParityGate(QString *detail)
{
    const std::vector<QVector<Mask>> sets = maskSets();
    bool sawPartialBlend = false;
    for (const Size &size : kSizes) {
        for (QImage::Format format : kFormats) {
            const QImage input = makeImage(size.w, size.h, format);
            const QImage after = veditor_ref::applyEffect(input, VideoEffect::createInvert());
            for (std::size_t i = 0; i < sets.size(); ++i) {
                VideoEffect effect = VideoEffect::createInvert();
                for (const Mask &mask : sets[i])
                    effect.mask.addMask(mask);

                const QImage actual =
                    VideoEffectProcessor::blendEffectMask(input, after, effect);
                const QImage expected =
                    veditor_ref::blendEffectMask(input, after, effect.mask.masks());
                if (!sameBytes(actual, expected)) {
                    *detail = QStringLiteral("blendEffectMask mismatch set=%1 %2")
                                  .arg(i).arg(describe(input));
                    return false;
                }
                if (!sameBytes(VideoEffectProcessor::applyEffect(input, effect),
                               veditor_ref::applyEffect(input, effect))) {
                    *detail = QStringLiteral("masked applyEffect mismatch set=%1 %2")
                                  .arg(i).arg(describe(input));
                    return false;
                }
                if (size.w > 1
                    && !sameBytes(actual, after.convertToFormat(QImage::Format_RGBA8888))
                    && !sameBytes(actual, input.convertToFormat(QImage::Format_RGBA8888)))
                    sawPartialBlend = true;
            }
        }
    }
    if (!sawPartialBlend)
        *detail = QStringLiteral("no mask produced a partial blend (vacuous comparison)");
    return sawPartialBlend;
}

// --- colorcorrection-fusion-parity -----------------------------------------

constexpr int kColorGroups = 13;

void enableColorGroup(ColorCorrection &cc, int group, Rng &rng)
{
    switch (group) {
    case 0: cc.exposure = rng.signedStrong(3.0); break;
    case 1: cc.brightness = rng.signedStrong(100.0); break;
    case 2: cc.contrast = rng.signedStrong(100.0); break;
    case 3: cc.gamma = (rng.next() & 1u) ? rng.uniform(0.1, 0.8) : rng.uniform(1.25, 3.0); break;
    case 4:
        cc.liftR = rng.signedStrong(1.0);
        cc.liftG = rng.signedStrong(1.0);
        cc.liftB = rng.signedStrong(1.0);
        cc.gammaR = rng.signedStrong(1.0);
        cc.gammaG = rng.signedStrong(1.0);
        cc.gammaB = rng.signedStrong(1.0);
        cc.gainR = rng.signedStrong(1.0);
        cc.gainG = rng.signedStrong(1.0);
        cc.gainB = rng.signedStrong(1.0);
        break;
    case 5:
        cc.logShadowR = rng.signedStrong(1.0);
        cc.logShadowG = rng.signedStrong(1.0);
        cc.logShadowB = rng.signedStrong(1.0);
        cc.logMidR = rng.signedStrong(1.0);
        cc.logMidG = rng.signedStrong(1.0);
        cc.logMidB = rng.signedStrong(1.0);
        cc.logHighR = rng.signedStrong(1.0);
        cc.logHighG = rng.signedStrong(1.0);
        cc.logHighB = rng.signedStrong(1.0);
        break;
    case 6:
        for (int r = 0; r < HueSatWarp::kSatRings; ++r) {
            for (int h = 0; h < HueSatWarp::kHueNodes; ++h) {
                cc.hueSatWarp.hueShiftDeg[r][h] = static_cast<float>(rng.signedStrong(60.0));
                cc.hueSatWarp.satScale[r][h] = static_cast<float>(rng.uniform(0.25, 1.75));
            }
        }
        break;
    case 7: cc.saturation = rng.signedStrong(100.0); break;
    case 8: cc.hue = rng.signedStrong(180.0); break;
    case 9: cc.temperature = rng.signedStrong(100.0); break;
    case 10: cc.tint = rng.signedStrong(100.0); break;
    case 11:
        cc.highlights = rng.signedStrong(100.0);
        cc.shadows = rng.signedStrong(100.0);
        break;
    case 12:
        cc.offsetR = rng.signedStrong(2.0);
        cc.offsetG = rng.signedStrong(2.0);
        cc.offsetB = rng.signedStrong(2.0);
        break;
    default: break;
    }
}

bool colorFusionGate(QString *detail)
{
    constexpr int kCombos = 40;
    Rng rng(0xc010u);
    const QImage probe = makeImage(320, 180, QImage::Format_ARGB32);
    for (int combo = 0; combo < kCombos; ++combo) {
        ColorCorrection cc;
        std::uint32_t mask = 0;
        if (combo < kColorGroups) {
            mask = 1u << combo;                     // 各群を単独で有効化
        } else if (combo == kColorGroups) {
            mask = (1u << kColorGroups) - 1u;       // 全群有効
        } else {
            mask = rng.next() & ((1u << kColorGroups) - 1u);
        }
        for (int group = 0; group < kColorGroups; ++group) {
            if (mask & (1u << group))
                enableColorGroup(cc, group, rng);
        }

        // 単独群が無変化なら比較が空振りになる。
        if (combo < kColorGroups
            && sameBytes(veditor_ref::applyColorCorrection(probe, cc), probe)) {
            *detail = QStringLiteral("group %1 had no effect (vacuous comparison)").arg(combo);
            return false;
        }

        for (const Size &size : kSizes) {
            for (QImage::Format format : kFormats) {
                const QImage input = makeImage(size.w, size.h, format);
                if (!sameBytes(VideoEffectProcessor::applyColorCorrection(input, cc),
                               veditor_ref::applyColorCorrection(input, cc))) {
                    *detail = QStringLiteral("mismatch combo=%1 groups=0x%2 %3")
                                  .arg(combo).arg(mask, 0, 16).arg(describe(input));
                    return false;
                }
            }
        }
    }
    return true;
}

// --- box-blur-sliding-parity -----------------------------------------------

bool boxBlurGate(QString *detail)
{
    // 7x5 は半径が画像寸法を超える端クランプ経路。
    const Size sizes[] = {{1, 1}, {7, 5}, {257, 131}, {320, 180}};
    const int radii[] = {1, 3, 10, 20, 40};
    for (const Size &size : sizes) {
        for (QImage::Format format : kFormats) {
            const QImage input = makeImage(size.w, size.h, format);
            for (int radius : radii) {
                const VideoEffect effects[] = {
                    VideoEffect::createBlur(radius),
                    VideoEffect::createGlow(64.0, radius, 1.5),
                    VideoEffect::createBloom(64.0, radius, 1.5),
                };
                for (const VideoEffect &effect : effects) {
                    const QImage actual = VideoEffectProcessor::applyEffect(input, effect);
                    const QImage expected = veditor_ref::applyEffect(input, effect);
                    const bool vacuous = size.w == 320 && sameBytes(expected, input);
                    if (vacuous || !sameBytes(actual, expected)) {
                        *detail = QStringLiteral("%1 type=%2 radius=%3 %4")
                                      .arg(vacuous ? QStringLiteral("vacuous")
                                                   : QStringLiteral("mismatch"))
                                      .arg(static_cast<int>(effect.type))
                                      .arg(radius).arg(describe(input));
                        return false;
                    }
                }
            }
        }
    }
    return true;
}

// --- lut-cache-consistency --------------------------------------------------

struct CubeSpec {
    int size;
    int variant; // 値を変えるためのシード
};

QVector<QVector3D> cubeValues(const CubeSpec &spec)
{
    QVector<QVector3D> values;
    Rng rng(0x1000u + static_cast<std::uint32_t>(spec.variant));
    const int count = spec.size * spec.size * spec.size;
    for (int i = 0; i < count; ++i) {
        const float r = static_cast<float>(rng.next() % 1001u) / 1000.0f;
        const float g = static_cast<float>(rng.next() % 1001u) / 1000.0f;
        const float b = static_cast<float>(rng.next() % 1001u) / 1000.0f;
        values.append(QVector3D(r, g, b));
    }
    return values;
}

// 値はすべて [0,1] の固定桁なので、同じ size なら variant が違ってもバイト長は同じ。
// mtime は明示的に設定し、ファイルシステムの時刻分解能に依存しないようにする。
bool writeCube(const QString &path, const CubeSpec &spec, const QDateTime &mtime)
{
    QByteArray text = "TITLE \"phase1\"\nLUT_3D_SIZE " + QByteArray::number(spec.size) + "\n";
    for (const QVector3D &v : cubeValues(spec)) {
        text += QByteArray::number(static_cast<double>(v.x()), 'f', 6) + ' '
              + QByteArray::number(static_cast<double>(v.y()), 'f', 6) + ' '
              + QByteArray::number(static_cast<double>(v.z()), 'f', 6) + '\n';
    }
    {
        QFile file(path);
        if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)
            || file.write(text) != text.size())
            return false;
    }
    QFile file(path);
    return file.open(QIODevice::ReadWrite)
        && file.setFileTime(mtime, QFileDevice::FileModificationTime);
}

bool matchesCube(const LutData &lut, const CubeSpec &spec)
{
    const QVector<QVector3D> expected = cubeValues(spec);
    if (!lut.isValid() || lut.type != LutType::Cube3D || lut.size != spec.size
        || lut.table.size() != expected.size())
        return false;
    for (int i = 0; i < expected.size(); ++i) {
        if (std::abs(lut.table[i].x() - expected[i].x()) > 1e-5f
            || std::abs(lut.table[i].y() - expected[i].y()) > 1e-5f
            || std::abs(lut.table[i].z() - expected[i].z()) > 1e-5f)
            return false;
    }
    return true;
}

bool sameLut(const LutData &a, const LutData &b)
{
    return a.name == b.name && a.filePath == b.filePath && a.type == b.type
        && a.size == b.size && a.table == b.table && a.intensity == b.intensity
        && a.domainMin == b.domainMin && a.domainMax == b.domainMax;
}

QDateTime baseMtime()
{
    return QDateTime::fromSecsSinceEpoch(1700000000);
}

bool lutRepeatGate(const QString &path, QString *detail)
{
    const CubeSpec spec{2, 1};
    if (!writeCube(path, spec, baseMtime())) {
        *detail = QStringLiteral("failed to write cube");
        return false;
    }
    const LutData first = LutImporter::loadCubeFile(path);
    if (!matchesCube(first, spec)) {
        *detail = QStringLiteral("first load does not match file contents");
        return false;
    }
    for (int i = 0; i < 5; ++i) {
        if (!sameLut(first, LutImporter::loadCubeFile(path))) {
            *detail = QStringLiteral("repeated load %1 differs").arg(i);
            return false;
        }
    }
    return true;
}

bool lutInvalidationGate(const QString &path, QString *detail)
{
    const CubeSpec original{2, 2};
    const CubeSpec resized{3, 3};     // 内容・サイズ・mtime が変わる
    const CubeSpec sameLength{3, 4};  // バイト長は同じで内容と mtime だけ変わる
    const CubeSpec steps[] = {original, resized, sameLength};
    for (int i = 0; i < 3; ++i) {
        if (!writeCube(path, steps[i], baseMtime().addSecs(100 + 10 * i))) {
            *detail = QStringLiteral("failed to write cube at step %1").arg(i);
            return false;
        }
        for (int load = 0; load < 2; ++load) {
            if (!matchesCube(LutImporter::loadCubeFile(path), steps[i])) {
                *detail = QStringLiteral("stale or wrong LUT at step %1 load %2").arg(i).arg(load);
                return false;
            }
        }
    }
    return true;
}

bool lutDeletedGate(const QString &path, QString *detail)
{
    const CubeSpec spec{2, 5};
    if (!writeCube(path, spec, baseMtime().addSecs(500))
        || !matchesCube(LutImporter::loadCubeFile(path), spec)) {
        *detail = QStringLiteral("setup load failed");
        return false;
    }
    if (!QFile::remove(path)) {
        *detail = QStringLiteral("failed to delete cube");
        return false;
    }
    for (int i = 0; i < 2; ++i) {
        if (LutImporter::loadCubeFile(path).isValid()) {
            *detail = QStringLiteral("deleted file still returned a valid LUT");
            return false;
        }
    }
    return true;
}

bool lutConcurrentGate(const QString &path, QString *detail)
{
    constexpr int kThreads = 8;
    constexpr int kRounds = 20;
    constexpr int kLoadsPerThread = 4;
    for (int round = 0; round < kRounds; ++round) {
        // 毎ラウンド書き換えて、キャッシュ充填そのものを競合させる。
        const CubeSpec spec{9, 100 + round};
        if (!writeCube(path, spec, baseMtime().addSecs(1000 + 10 * round))) {
            *detail = QStringLiteral("failed to write cube in round %1").arg(round);
            return false;
        }
        std::atomic_bool start{false};
        std::atomic_int bad{0};
        std::vector<std::thread> threads;
        for (int t = 0; t < kThreads; ++t) {
            threads.emplace_back([&] {
                while (!start.load(std::memory_order_acquire))
                    std::this_thread::yield();
                for (int i = 0; i < kLoadsPerThread; ++i) {
                    if (!matchesCube(LutImporter::loadCubeFile(path), spec))
                        ++bad;
                }
            });
        }
        start.store(true, std::memory_order_release);
        for (std::thread &thread : threads)
            thread.join();
        if (bad.load() != 0) {
            *detail = QStringLiteral("round %1: %2 invalid loads").arg(round).arg(bad.load());
            return false;
        }
    }
    return true;
}

} // namespace

int runEffectsRefParitySelftest()
{
    Tally tally;
    QString detail;
    bool ok = effectParityGate(&detail);
    tally.gate("G1 applyEffect matches veditor_ref", ok, detail);
    detail.clear();
    ok = identityGate(&detail);
    tally.gate("G2 identity parameters keep input", ok, detail);
    detail.clear();
    ok = maskParityGate(&detail);
    tally.gate("G3 effect mask blend matches veditor_ref", ok, detail);
    return tally.finish("effects-ref-parity");
}

int runColorCorrectionFusionParitySelftest()
{
    Tally tally;
    QString detail;
    const bool ok = colorFusionGate(&detail);
    tally.gate("G1 applyColorCorrection matches veditor_ref (40 combos)", ok, detail);
    return tally.finish("colorcorrection-fusion-parity");
}

int runBoxBlurSlidingParitySelftest()
{
    Tally tally;
    QString detail;
    const bool ok = boxBlurGate(&detail);
    tally.gate("G1 Blur/Glow/Bloom match veditor_ref", ok, detail);
    return tally.finish("box-blur-sliding-parity");
}

int runLutCacheConsistencySelftest()
{
    Tally tally;
    QTemporaryDir dir;
    const bool usable = dir.isValid();
    const QString unusable = QStringLiteral("temporary directory unavailable");
    QString detail = usable ? QString() : unusable;

    bool ok = usable && lutRepeatGate(dir.filePath(QStringLiteral("repeat.cube")), &detail);
    tally.gate("G1 repeated loads are consistent", ok, detail);
    detail = usable ? QString() : unusable;
    ok = usable && lutInvalidationGate(dir.filePath(QStringLiteral("rewrite.cube")), &detail);
    tally.gate("G2 rewritten file returns new contents", ok, detail);
    detail = usable ? QString() : unusable;
    ok = usable && lutDeletedGate(dir.filePath(QStringLiteral("deleted.cube")), &detail);
    tally.gate("G3 deleted file fails safely", ok, detail);
    detail = usable ? QString() : unusable;
    ok = usable && lutConcurrentGate(dir.filePath(QStringLiteral("threads.cube")), &detail);
    tally.gate("G4 concurrent loads are identical and valid", ok, detail);
    return tally.finish("lut-cache-consistency");
}
