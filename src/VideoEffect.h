#pragma once

#include <QImage>
#include <QColor>
#include <QVector>
#include <QString>
#include <QPointF>
#include <functional>
#include "MaskSystem.h"

// --- Color Correction / Grading ---

struct HueSatWarp {
    static constexpr int kHueNodes = 12;
    static constexpr int kSatRings = 3;
    float hueShiftDeg[kSatRings][kHueNodes] = {};
    float satScale[kSatRings][kHueNodes];
    HueSatWarp() {
        for (auto &ring : satScale)
            for (float &value : ring) value = 1.0f;
    }
    bool isDefault() const {
        for (int r = 0; r < kSatRings; ++r)
            for (int h = 0; h < kHueNodes; ++h)
                if (hueShiftDeg[r][h] != 0.0f || satScale[r][h] != 1.0f) return false;
        return true;
    }
};

// Test bypass exercises the same production pipeline, without reimplementing it.
namespace colorwarper {
void setDisabledForTest(bool disabled);
void resetCallCountForTest();
int callCountForTest();
void apply(float &r, float &g, float &b, const HueSatWarp &warp);
}

// 行単位の並列実行 (専用スレッドプール)。各行の計算が行分割に依存しない処理だけに使う。
namespace videoeffect {
// <= 0 は自動 (std::max(1, QThread::idealThreadCount()))、>= 1 はワーカー数をその値に固定する。
void setWorkerThreadCountForTest(int count);
// 現在の実効ワーカー数 (自動時は idealThreadCount() 由来の値)。
int workerThreadCountForTest();
// [0, height) を grain 行以上のチャンクに分けて fn(yStart, yEnd) を実行し、全チャンクの完了を待つ。
// 入れ子 (fn 内からの呼び出し) は呼び出したスレッドで逐次実行する。呼び出し側スレッドの
// thread_local な挙動フラグは実行中のワーカーにも引き継がれる。
void parallelRows(int height, int grain, const std::function<void(int yStart, int yEnd)> &fn);
}

struct ColorCorrection {
    double brightness = 0.0;    // -100 to 100
    double contrast = 0.0;      // -100 to 100
    double saturation = 0.0;    // -100 to 100
    double hue = 0.0;           // -180 to 180 degrees
    double temperature = 0.0;   // -100 (cool/blue) to 100 (warm/orange)
    double tint = 0.0;          // -100 (green) to 100 (magenta)
    double gamma = 1.0;         // 0.1 to 3.0
    double highlights = 0.0;    // -100 to 100
    double shadows = 0.0;       // -100 to 100
    double exposure = 0.0;      // -3.0 to 3.0

    // Lift/Gamma/Gain color wheels (DaVinci Resolve style)
    double offsetR = 0.0, offsetG = 0.0, offsetB = 0.0; // -2.0 to 2.0; Stage 1 additive
    double liftR = 0.0, liftG = 0.0, liftB = 0.0;       // -1.0 to 1.0
    double gammaR = 0.0, gammaG = 0.0, gammaB = 0.0;     // -1.0 to 1.0
    double gainR = 0.0, gainG = 0.0, gainB = 0.0;        // -1.0 to 1.0

    // Log range color wheels (DaVinci Resolve style)
    double logShadowR = 0.0, logShadowG = 0.0, logShadowB = 0.0; // -1.0 to 1.0
    double logMidR = 0.0, logMidG = 0.0, logMidB = 0.0;          // -1.0 to 1.0
    double logHighR = 0.0, logHighG = 0.0, logHighB = 0.0;       // -1.0 to 1.0

    HueSatWarp hueSatWarp;

    bool isDefault() const {
        return brightness == 0.0 && contrast == 0.0 && saturation == 0.0
            && hue == 0.0 && temperature == 0.0 && tint == 0.0
            && gamma == 1.0 && highlights == 0.0 && shadows == 0.0
            && exposure == 0.0
            && offsetR == 0.0 && offsetG == 0.0 && offsetB == 0.0
            && liftR == 0.0 && liftG == 0.0 && liftB == 0.0
            && gammaR == 0.0 && gammaG == 0.0 && gammaB == 0.0
            && gainR == 0.0 && gainG == 0.0 && gainB == 0.0
            && logShadowR == 0.0 && logShadowG == 0.0 && logShadowB == 0.0
            && logMidR == 0.0 && logMidG == 0.0 && logMidB == 0.0
            && logHighR == 0.0 && logHighG == 0.0 && logHighB == 0.0
            && hueSatWarp.isDefault();
    }

    void reset() { *this = ColorCorrection{}; }
};

// Per-clip RGB/Luma curves. Empty points mean "unset" and must be treated as
// a strict no-op so clips without curve data remain byte-identical.
struct ClipCurveData {
    static constexpr int ChannelR = 0;
    static constexpr int ChannelG = 1;
    static constexpr int ChannelB = 2;
    static constexpr int ChannelLuma = 3;
    static constexpr int ChannelCount = 4;

    QVector<QVector<QPointF>> points;

    bool isIdentity() const;
    bool hasCurves() const { return !points.isEmpty() && !isIdentity(); }
    void reset() { points.clear(); }
    void setPoints(const QVector<QVector<QPointF>> &editorPoints);
    QVector<QVector<QPointF>> editorPointsOrIdentity() const;
    QVector<QVector<int>> toLuts() const;

    static QVector<QPointF> identityPoints();
    static QVector<QVector<QPointF>> identityEditorPoints();
};

// Per-clip HSL secondary qualifier. Disabled/default state is a strict no-op
// and is omitted from project JSON so unused clips stay byte-identical.
struct HslSecondaryGrade {
    bool enabled = false;

    double hueCenter = 30.0;   // degrees [0..360]
    double hueRange = 30.0;    // degrees [0..180]
    double satMin = 0.30;      // [0..1]
    double satMax = 1.00;      // [0..1]
    double lumaMin = 0.30;     // [0..1]
    double lumaMax = 0.80;     // [0..1]
    double softness = 10.0;    // degrees / percent edge slop

    double liftR = 0.0, liftG = 0.0, liftB = 0.0;
    double gammaR = 1.0, gammaG = 1.0, gammaB = 1.0;
    double gainR = 1.0, gainG = 1.0, gainB = 1.0;

    bool hasAdjustment() const;
    bool isActive() const { return enabled && hasAdjustment(); }
    bool isDefault() const;
    void reset() { *this = HslSecondaryGrade{}; }
};

// --- Video Effects ---

enum class VideoEffectType {
    None,
    Blur,
    Sharpen,
    Mosaic,
    ChromaKey,
    Vignette,
    Sepia,
    Grayscale,
    Invert,
    Noise,
    DisplacementMap,
    FractalNoiseGen,
    GaussianBlur,
    DirectionalBlur,
    RadialBlur,
    Glow,
    FindEdges,
    Emboss,
    Posterize,
    Threshold,
    Solarize,
    Levels,
    Tint,
    BlackWhite,
    Exposure,
    HueSaturation,
    RGBSplit,
    WaveWarp,
    Ripple,
    GlitchVHS,
    GradientRamp,
    Fill,
    Bloom,
    Scanlines,
    Halftone,
    Curves,
    ChannelMixer,
    Vibrance,
    PhotoFilter,
    Tritone,
    BrightnessContrast,
    Bulge,
    Twirl,
    Mirror,
    PolarCoordinates,
    MotionTile,
    CornerPinSimple,
    FilmGrain,
    Echo,
    LensDistortion,
    RollingShutterRepair,
    Flip,
    LumaKey,
    ColorKey,
    LogToRec709,
    WarpWave,
    WarpRipple,
    WarpSpherize,
    WarpFisheye,
    WarpPinch,
    BroadcastSafe,
    LeaveColor
};

struct VideoEffect {
    VideoEffectType type = VideoEffectType::None;
    bool enabled = true;

    // Params — meaning depends on type:
    //   Blur: p1=radius
    //   Sharpen: p1=amount(0-10)
    //   Mosaic: p1=blockSize(2-100)
    //   ChromaKey: p1=tolerance, p2=softness
    //   Vignette: p1=intensity(0-1), p2=radius(0-1)
    //   Sepia: p1=intensity(0-1)
    //   Noise: p1=amount(0-100)
    //   DisplacementMap: p1=hAmount(-200..200), p2=vAmount(-200..200), p3=mapMode(0=fractal,1=luminance)
    //   FractalNoiseGen: p1=scale/frequency, p2=octaves(1..8), p3=evolution(time offset)
    //   GaussianBlur: p1=radius/sigma
    //   DirectionalBlur: p1=angleDegrees, p2=lengthPx
    //   RadialBlur: p1=amount, p2=mode(0=spin,1=zoom)
    //   Glow: p1=threshold, p2=radius, p3=intensity
    //   FindEdges: p1=intensity
    //   Emboss: p1=angleDegrees, p2=amount
    //   Posterize: p1=levels
    //   Threshold: p1=level
    //   Solarize: p1=threshold
    //   Levels: p1=inputBlack(0..255), p2=inputWhite(0..255), p3=gamma(0.1..5.0)
    //   Tint: p1=amount(0..1), keyColor=highlight tint
    //   BlackWhite: p1=redWeight, p2=greenWeight, p3=blueWeight
    //   Exposure: p1=stops(-5..5)
    //   HueSaturation: p1=hueDegrees(-180..180), p2=saturation(-100..100), p3=lightness(-100..100)
    //   RGBSplit: p1=offsetX(-50..50), p2=offsetY(-50..50)
    //   WaveWarp: p1=amplitude(0..100), p2=wavelength(1..500), p3=phase(0..360)
    //   Ripple: p1=amplitude(0..100), p2=wavelength(1..500), p3=phase(0..360)
    //   GlitchVHS: p1=intensity(0..1), p2=blockHeight(4..64), p3=seed(0..1000)
    //   GradientRamp: p1=type(0=linear,1=radial), p2=angleDegrees, p3=opacity(0..1), keyColor=start color
    //   Fill: p1=opacity(0..1), keyColor=fill color
    //   Bloom: p1=threshold, p2=radius, p3=intensity
    //   Scanlines: p1=lineSpacing(2..20), p2=darkness(0..1), p3=opacity(0..1)
    //   Halftone: p1=dotSize(2..30), p2=angleDegrees
    //   Curves: p1=shadows(-100..100), p2=highlights(-100..100), p3=midContrast(-100..100)
    //   ChannelMixer: p1=redFromRed%(0..200), p2=greenFromGreen%(0..200), p3=blueFromBlue%(0..200)
    //   Vibrance: p1=vibrance(-100..100)
    //   PhotoFilter: p1=density(0..100), keyColor=filter color
    //   Tritone: p1=blend(0..1), keyColor=shadow color
    //   BrightnessContrast: p1=brightness(-100..100), p2=contrast(-100..100)
    //   Bulge: p1=amount(-100..100), p2=radius(0..1)
    //   Twirl: p1=angleDegrees, p2=radius(0..1)
    //   Flip: p1=mode(0=horizontal,1=vertical,2=both), p2/p3 unused.
    //   Mirror: p1=mode(0=left->right,1=right->left,2=top->bottom,3=bottom->top). No neutral mode; mode<0 is no-op.
    //   PolarCoordinates: p1=type(0=rect->polar,1=polar->rect), p2=amount(0..1)
    //   MotionTile: p1=tilesX(1..10), p2=tilesY(1..10), p3=mirrorEdges(0/1). 1x1 is no-op.
    //   CornerPinSimple: p1=horizontalTilt(-100..100), p2=verticalTilt(-100..100)
    //   FilmGrain: p1=amount(0..1), p2=size(1..4), p3=colorAmount(0..1), keyColor.red=seedPerFrame(0/1)
    //   WarpWave: p1=amplitude px(0..100), p2=cycles over height(0.1..20), p3=phase cycles(0..1)
    //   WarpRipple: p1=amplitude px(0..100), p2=cycles over short side(0.1..20), p3=radius/short side(0..1)
    //   WarpSpherize: p1=amount(-1..1), p2=radius/short side(0..1)
    //   WarpFisheye: p1=amount(0..1), fixed radius=short side/2
    //   WarpPinch: p1=amount(0..1), p2=radius/short side(0..1)
    //   LensDistortion: p1=k1, p2=k2, p3=scale (factory default 1).
    //     keyColor RGB packs two 12-bit centers: round(center*4000)+2000,
    //     X in high 12 bits, Y in low 12 bits (0.00025 precision, HexRgb-safe).
    //   Echo: p1=delaySec(0.02..2), p2=count(1..8), p3=decay(0..1), keyColor.red=blend(0=Add,1=Screen,2=Lighten,3=Normal)
    // keyColor is otherwise unused by these two effects; its serialized red
    // channel carries their fourth scalar without changing the project format.
    double param1 = 0.0;
    double param2 = 0.0;
    double param3 = 0.0;
    QColor keyColor = QColor(0, 255, 0); // ChromaKey / Tint / GradientRamp / Fill / PhotoFilter / Tritone
    double startSec = -1.0; // clip-local seconds; -1 == no start limit
    double endSec = -1.0;   // clip-local seconds; -1 == no end limit
    // Normalized coordinates; feather and expansion are fractions of the short side.
    MaskSystem mask;
    bool hasActiveEffectMask() const { return enabled && type != VideoEffectType::None && !mask.isDefault(); }

    static QString typeName(VideoEffectType t);
    static QVector<VideoEffectType> allTypes();

    // BroadcastSafe: p1=standard (0=legal, 1=full RGB), p2=max chroma.
    // LeaveColor: p1=hue tolerance (0..180 degrees), p2=desaturation.
    static VideoEffect createBroadcastSafe(int standard = 0, double maxChroma = 1.0);
    static VideoEffect createLeaveColor(QColor color = QColor(255, 0, 0),
                                       double tolerance = 0.15, double desaturation = 1.0);
    static VideoEffect createBlur(double radius = 5.0);
    static VideoEffect createSharpen(double amount = 1.5);
    static VideoEffect createMosaic(double blockSize = 10.0);
    // LumaKey: p1=lower, p2=upper, p3=softness; ColorKey: p1=tolerance, p2=softness.
    static VideoEffect createLumaKey(double lower = 0.0, double upper = 0.3,
                                     double softness = 0.05);
    static VideoEffect createColorKey(QColor color = QColor(0, 255, 0),
                                      double tolerance = 0.1, double softness = 0.05);
    static VideoEffect createChromaKey(QColor color = QColor(0, 255, 0),
                                       double tolerance = 40.0, double softness = 10.0);
    static VideoEffect createVignette(double intensity = 0.5, double radius = 0.8);
    static VideoEffect createSepia(double intensity = 1.0);
    static VideoEffect createGrayscale();
    static VideoEffect createInvert();
    static VideoEffect createNoise(double amount = 20.0);
    static VideoEffect createDisplacementMap(double hAmount = 50.0, double vAmount = 0.0, int mapMode = 0);
    static VideoEffect createFractalNoise(double scale = 4.0, int octaves = 5, double evolution = 0.0);
    static VideoEffect createGaussianBlur(double radius = 5.0);
    static VideoEffect createDirectionalBlur(double angleDegrees = 0.0, double lengthPx = 20.0);
    static VideoEffect createRadialBlur(double amount = 10.0, int mode = 0);
    static VideoEffect createGlow(double threshold = 128.0, double radius = 10.0, double intensity = 1.0);
    static VideoEffect createFindEdges(double intensity = 1.0);
    static VideoEffect createEmboss(double angleDegrees = 45.0, double amount = 2.0);
    static VideoEffect createPosterize(double levels = 4.0);
    static VideoEffect createThreshold(double level = 128.0);
    static VideoEffect createSolarize(double threshold = 128.0);
    static VideoEffect createLevels(double inputBlack = 0.0, double inputWhite = 255.0, double gamma = 1.0);
    static VideoEffect createTint(double amount = 1.0, QColor highlightTint = QColor(255, 255, 255));
    static VideoEffect createBlackWhite(double redWeight = 0.299, double greenWeight = 0.587, double blueWeight = 0.114);
    static VideoEffect createExposure(double stops = 0.0);
    static VideoEffect createHueSaturation(double hueDegrees = 0.0, double saturation = 0.0, double lightness = 0.0);
    static VideoEffect createRGBSplit(double offsetX = 6.0, double offsetY = 0.0);
    static VideoEffect createWaveWarp(double amplitude = 12.0, double wavelength = 80.0, double phaseDegrees = 0.0);
    static VideoEffect createRipple(double amplitude = 12.0, double wavelength = 80.0, double phaseDegrees = 0.0);
    static VideoEffect createGlitchVHS(double intensity = 0.5, double blockHeight = 12.0, double seed = 1.0);
    static VideoEffect createGradientRamp(int type = 0, double angleDegrees = 0.0, double opacity = 1.0, QColor startColor = QColor(255, 255, 255));
    static VideoEffect createFill(QColor fillColor = QColor(255, 255, 255), double opacity = 1.0);
    static VideoEffect createBloom(double threshold = 128.0, double radius = 20.0, double intensity = 1.0);
    static VideoEffect createScanlines(double lineSpacing = 4.0, double darkness = 0.5, double opacity = 1.0);
    static VideoEffect createHalftone(double dotSize = 8.0, double angleDegrees = 45.0);
    static VideoEffect createCurves(double shadows = 0.0, double highlights = 0.0, double midContrast = 0.0);
    static VideoEffect createChannelMixer(double redFromRed = 100.0, double greenFromGreen = 100.0, double blueFromBlue = 100.0);
    static VideoEffect createVibrance(double vibrance = 0.0);
    static VideoEffect createPhotoFilter(QColor filterColor = QColor(236, 138, 0), double density = 0.0);
    static VideoEffect createTritone(QColor shadowColor = QColor(0, 0, 0), double blend = 0.0);
    static VideoEffect createBrightnessContrast(double brightness = 0.0, double contrast = 0.0);
    static VideoEffect createBulge(double amount = 0.0, double radius = 0.5);
    static VideoEffect createTwirl(double angleDegrees = 0.0, double radius = 0.5);
    static VideoEffect createMirror(int mode = 0);
    static VideoEffect createPolarCoordinates(int type = 0, double amount = 0.0);
    static VideoEffect createMotionTile(int tilesX = 1, int tilesY = 1, bool mirrorEdges = false);
    static VideoEffect createCornerPinSimple(double horizontalTilt = 0.0, double verticalTilt = 0.0);
    static VideoEffect createFilmGrain(double amount = 0.3, int size = 1,
                                       double colorAmount = 0.0,
                                       bool seedPerFrame = true);
    static VideoEffect createLensDistortion(double k1 = 0.0, double k2 = 0.0,
                                            double scale = 1.0,
                                            double centerX = 0.0, double centerY = 0.0);
    // CPU temporal effect: p1=rate, p2=direction, p3=strength.
    static VideoEffect createRollingShutterRepair(double rate = 0.5,
                                                  int direction = 0,
                                                  double strength = 1.0);
    // p1=input Log (0..3), p2=exposure stops, p3=output (0..2).
    static VideoEffect createLogToRec709(int input = 0, double exposure = 0.0, int output = 0);
    static VideoEffect createEcho(double delaySec = 0.1, int count = 3,
                                  double decay = 0.5, int blend = 2);
};

// --- Processor ---

class VideoEffectProcessor
{
public:
    static QImage applyColorCorrection(const QImage &input, const ColorCorrection &cc);
    static QImage applyHslSecondary(const QImage &input, const HslSecondaryGrade &hsl);
    static QImage applyRgbLumaCurves(const QImage &input, const ClipCurveData &curves);
    static QImage applyRgbLumaCurves(const QImage &input, const QVector<QVector<int>> &curves);
    // Thread-local hooks for proving the new branch is inactive by default.
    static void setLensDistortionEnabledForTesting(bool enabled);
    static bool isLensDistortionEnabledForTesting();
    static bool isTransparentEdgeFillActive();
    static void recordLensDistortionInvocation();
    static void resetLensDistortionInvocationCount();
    static int lensDistortionInvocationCount();
    // US-1301: calling-thread fill for pixels LensDistortion maps outside the
    // source. Opaque black by default; the timeline renderer turns it
    // transparent while it runs the effects of a clip whose media carries alpha
    // (clip metadata, never frame content). The scope restores the previous fill.
    class TransparentEdgeFillScope
    {
    public:
        explicit TransparentEdgeFillScope(bool transparent);
        ~TransparentEdgeFillScope();
        TransparentEdgeFillScope(const TransparentEdgeFillScope &) = delete;
        TransparentEdgeFillScope &operator=(const TransparentEdgeFillScope &) = delete;
    private:
        bool m_previous;
    };
    // Calling-thread switch; also resets the Flip observation counter.
    static void setFlipEnabledForTesting(bool enabled);
    static int flipInvocationCountForTesting();
    // Calling-thread switch; resets the counter for both new color effects.
    static void setSafeLeaveColorEnabledForTesting(bool enabled);
    static int safeLeaveColorInvocationCountForTesting();
    // Calling-thread switch; resets the observation counter for both keyers.
    static void setKeyersEnabledForTesting(bool enabled);
    static int keyersInvocationCountForTesting();
    static void setLogToRec709EnabledForTesting(bool enabled);
    static int logToRec709InvocationCountForTesting();
    // Scene-linear gamut conversion, shared by the CPU kernel and numerical gates.
    static void logToRec709Gamut(int input, float &r, float &g, float &b);
    // Calling-thread switch; resets the shared Warp kernel invocation counter.
    static void setWarpEnabledForTesting(bool enabled);
    static int warpInvocationCountForTesting();
    static void setEffectMaskDisabledForTesting(bool disabled);
    static int effectMaskInvocationCountForTesting();
    static QImage blendEffectMask(const QImage &before, const QImage &after, const VideoEffect &effect);
    static QImage applyEffect(const QImage &input, const VideoEffect &effect);
    static QImage applyEffectStack(const QImage &input, const ColorCorrection &cc,
                                   const QVector<VideoEffect> &effects);
    static void adjustTemperatureTint(QImage &img, double temperature, double tint);

private:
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

// Shared dialog acceptance path; callback is VideoPlayer::setPreviewEffects in the UI.
class Timeline;
struct ClipInfo;
struct RotoPath;
namespace effectmaskui {
bool updateMask(VideoEffect &effect, const RotoPath &path, const QSize &frameSize,
                double featherPercent, bool hasBrushResult);
void commitEffects(Timeline &timeline, int trackIndex, int clipIndex,
                   const ClipInfo &clip, int selectedTrack, int selectedClip,
                   const std::function<void(const QVector<VideoEffect> &, bool)> &setPreviewEffects);
}
