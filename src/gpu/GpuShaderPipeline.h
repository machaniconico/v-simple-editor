#pragma once

#include "../color/CameraRawDevelop.h"

#include <QColor>
#include <QImage>
#include <QString>
#include <array>
#include <memory>
#include <vector>

enum class VideoEffectType;
enum class TransitionType;
struct Transition;

namespace gpupipe {

// Parameters follow VideoEffect. LensDistortion uses k1, k2, scale, centerX, centerY.
struct GpuEffectOp {
    VideoEffectType type{};
    double param1 = 0, param2 = 0, param3 = 0;
    double centerX = 0, centerY = 0;
    bool transparentEdge = false;
    bool carryAlpha = false; // Timeline only: maintain a separate alpha carrier.
    QColor keyColor = QColor(0, 255, 0);
};

bool canGpuApplyEffect(const QSize &size, const GpuEffectOp &op);

enum class GpuBlendMode : int {
    Normal   = 0,
    Multiply = 1,
    Screen   = 2,
    Overlay  = 3,
    Add      = 4
};

struct GpuGradeParams {
    cameraraw::CameraRawParams raw;
    std::array<float, 3> lift  = {0.0f, 0.0f, 0.0f};
    std::array<float, 3> gamma = {1.0f, 1.0f, 1.0f};
    std::array<float, 3> gain  = {1.0f, 1.0f, 1.0f};
    float lutIntensity = 0.0f;

    bool isDefault() const;
};

struct GpuFxParams {
    float blurRadius = 0.0f;       // 0..20 px (2-pass separable Gaussian blur H->V)
    float sharpenAmount = 0.0f;    // 0..3.0 (unsharp mask strength)
    float vignetteStrength = 0.0f; // 0..1.0 (radial corner darkening)
    float vignetteRadius = 0.75f;  // 0.2..1.5

    bool isDefault() const;
};

struct GpuClipChainParams {
    GpuGradeParams grade;
    GpuFxParams fx;
    bool hasGrade = false;
    bool hasFx = false;
    QString lutCubePath; // optional 3D LUT file path
};

// Direct3D 11 HLSL Compute Shader pipeline (Camera RAW + LGG + 3D LUT + Blend Composite)
// with VRAM-resident zero-copy chaining and automatic D3D11 WARP fallback on headless CI.
class GpuShaderPipeline
{
public:
    GpuShaderPipeline();
    ~GpuShaderPipeline();

    GpuShaderPipeline(const GpuShaderPipeline &) = delete;
    GpuShaderPipeline &operator=(const GpuShaderPipeline &) = delete;

    // initialize() が失敗した理由。NoDevice は決定的 (ハードウェア / WARP の D3D11 デバイスなし、非 Windows)。
    // Transient はデバイス作成後のシェーダ・バッファ・サンプラ作成の失敗 (OOM・device removed など。
    // 作りかけの COM は解放済みで、作り直せば成功しうる)。
    enum class InitFailure { None, NoDevice, Transient };

    bool initialize(bool allowWarpFallback = true, QString *errorOut = nullptr);
    InitFailure initFailure() const;
    bool isInitialized() const;
    QString adapterName() const;
    bool isWarp() const;

    // Uploads a gridSize^3 RGB float table (size == gridSize^3 * 3) as a 3D GPU texture.
    bool uploadLut3D(int gridSize, const std::vector<float> &rgbTable, QString *errorOut = nullptr);
    void clearLut3D();
    int lutGridSize() const;

    // Runs Camera RAW + LGG + 3D LUT in a single HLSL compute pass.
    QImage processGrade(const QImage &src, const GpuGradeParams &params,
                        double *gpuMsOut = nullptr, QString *errorOut = nullptr);

    // Native RGBA64 only. Both methods preserve alpha and premultiplication.
    // processGrade16 uses the explicitly uploaded LUT, the chain uses lutCubePath.
    QImage processGrade16(const QImage &src, const GpuGradeParams &params,
                          double *gpuMsOut = nullptr, QString *errorOut = nullptr);
    QImage runFullClipChain16(const QImage &src, const GpuClipChainParams &params,
                              double *gpuMsOut = nullptr, QString *errorOut = nullptr);

    // Overlay semantics, including top-left scaling and opaque RGB888 output.
    QImage applyTransition(const QImage &from, const QImage &to, const Transition &transition,
                           double progress, double *gpuMsOut = nullptr, QString *errorOut = nullptr);

    // Runs premultiplied-aware blend composite in an HLSL compute pass.
    QImage compositeLayers(const QImage &base, const QImage &top,
                           GpuBlendMode mode, float opacity,
                           double *gpuMsOut = nullptr, QString *errorOut = nullptr);

    // Zero-copy VRAM chain: Grade(base) -> Blend(gradedBase, top) -> single readback.
    QImage runZeroCopyChain(const QImage &base, const QImage &top,
                            const GpuGradeParams &baseGrade,
                            GpuBlendMode mode, float opacity,
                            double *gpuMsOut = nullptr, QString *errorOut = nullptr);

    // Wave 60: 2-pass separable Gaussian Blur + Unsharp Mask Sharpen + Radial Vignette on GPU.
    QImage processFx(const QImage &src, const GpuFxParams &fx,
                     double *gpuMsOut = nullptr, QString *errorOut = nullptr);

    // Grade and FX share one upload and readback, with an RGBA8 UNORM boundary.
    QImage runFullClipChain(const QImage &src, const GpuClipChainParams &params,
                            double *gpuMsOut = nullptr, QString *errorOut = nullptr);

    // CPU の VideoEffectProcessor::applyGaussianBlur / applyBloom / applyGlow と同じ式の GPU 版 (8bit 出力の差は 2 以内)。
    // 入力は RGBA8888 / ARGB32 / RGB888 / RGB32 / RGBX8888、最大 8192px。出力は CPU と同じ Format_ARGB32
    // (非前乗算)。半径 / 強度が 0 以下の no-op は CPU と同じく入力をそのまま返す。
    // 不適格な入力・非有限のパラメータ・失敗時は null を返す。
    QImage applyGaussianBlur(const QImage &src, double radius,
                             double *gpuMsOut = nullptr, QString *errorOut = nullptr);
    QImage applyBloom(const QImage &src, double threshold, double radius, double intensity,
                      double *gpuMsOut = nullptr, QString *errorOut = nullptr);

    QImage applyGlow(const QImage &src, double threshold, double radius, double intensity,
                     double *gpuMsOut = nullptr, QString *errorOut = nullptr);

    // BoxBlur and Mosaic return RGB888. Integer radii and block sizes above 64 fall back to CPU.
    QImage applyBoxBlur(const QImage &src, double radius,
                        double *gpuMsOut = nullptr, QString *errorOut = nullptr);
    QImage applyMosaic(const QImage &src, double blockSize,
                       double *gpuMsOut = nullptr, QString *errorOut = nullptr);

    // RadialBlur returns ARGB32 (or the original for a no-op), Sharpen and Vignette RGB888.
    QImage applyRadialBlur(const QImage &src, double amount, int mode,
                        double *gpuMsOut = nullptr, QString *errorOut = nullptr);
    QImage applySharpen(const QImage &src, double amount,
                        double *gpuMsOut = nullptr, QString *errorOut = nullptr);
    QImage applyVignette(const QImage &src, double intensity, double radius,
                        double *gpuMsOut = nullptr, QString *errorOut = nullptr);

    // ARGB32 effects. A chain returns the last active effect's format.
    QImage applyDirectionalBlur(const QImage &src, double angleDegrees, double lengthPx,
                                double *gpuMsOut = nullptr, QString *errorOut = nullptr);
    QImage applyEmboss(const QImage &src, double angleDegrees, double amount,
                       double *gpuMsOut = nullptr, QString *errorOut = nullptr);
    QImage applyWaveWarp(const QImage &src, double amplitude, double wavelength, double phase,
                         double *gpuMsOut = nullptr, QString *errorOut = nullptr);
    QImage applyRipple(const QImage &src, double amplitude, double wavelength, double phase,
                       double *gpuMsOut = nullptr, QString *errorOut = nullptr);
    QImage applyRGBSplit(const QImage &src, double offsetX, double offsetY, double *gpuMsOut = nullptr,
                         QString *errorOut = nullptr);
    QImage applyFindEdges(const QImage &src, double intensity, double *gpuMsOut = nullptr,
                          QString *errorOut = nullptr);
    QImage applyLensDistortion(const QImage &src, double k1, double k2, double scale, double centerX,
                               double centerY, bool transparentEdge = false, double *gpuMsOut = nullptr,
                               QString *errorOut = nullptr);
    QImage applyChromaKey(const QImage &src, QColor keyColor, double tolerance, double softness,
                          double *gpuMsOut = nullptr, QString *errorOut = nullptr);
    QImage applyLumaKey(const QImage &src, double lower, double upper, double softness,
                        double *gpuMsOut = nullptr, QString *errorOut = nullptr);
    QImage applyColorKey(const QImage &src, QColor keyColor, double tolerance, double softness,
                         double *gpuMsOut = nullptr, QString *errorOut = nullptr);
    QImage applyBulge(const QImage &src, double amount, double radius,
                      double *gpuMsOut = nullptr, QString *errorOut = nullptr);
    QImage applyTwirl(const QImage &src, double angleDegrees, double radius,
                      double *gpuMsOut = nullptr, QString *errorOut = nullptr);
    QImage applyVibrance(const QImage &src, double vibrance,
                         double *gpuMsOut = nullptr, QString *errorOut = nullptr);
    // Timeline semantics: preserve carried alpha and return RGBA8888.
    // Active bright thresholds and legacy fx params decline fusion.
    QImage applyGradeAndEffectChain(const QImage &src, const GpuClipChainParams &gradeChain,
                                    const std::vector<GpuEffectOp> &ops,
                                    double *gpuMsOut = nullptr, QString *errorOut = nullptr);
    QImage applyEffectChain(const QImage &src, const std::vector<GpuEffectOp> &ops,
                            double *gpuMsOut = nullptr, QString *errorOut = nullptr);

private:
    static QImage runSharedClip(const QImage &, const GpuClipChainParams &,
                                const std::vector<GpuEffectOp> *, double *, bool rgba64 = false);
    friend QImage tryGpuRunFullClipChain16(const QImage &, const GpuClipChainParams &, double *);
    friend QImage tryGpuRunFullClipChain(const QImage &, const GpuClipChainParams &, double *);
    friend QImage tryGpuApplyGradeAndEffectChain(const QImage &, const GpuClipChainParams &,
                                                 const std::vector<GpuEffectOp> &, double *);
    friend QImage tryGpuApplyEffectChain(const QImage &, const std::vector<GpuEffectOp> &, double *);
    // 共有パイプラインでエフェクトを実行する (g_gpuMutex・遮断器・device removed の扱いは
    // tryGpuRunFullClipChain と同じ)。入力の適格性は呼び出し側が先に確かめる。
    friend QImage tryGpuApplyTransition(const QImage &, const QImage &, const Transition &, double, double *);
    template<class Run> static QImage runSharedEffect(Run run, const std::vector<GpuEffectOp> *ops = nullptr);
    struct Impl;
    std::unique_ptr<Impl> m_impl;
    // Transient の失敗では m_impl を作り直すので、理由は Impl の外に持つ。
    InitFailure m_initFailure = InitFailure::None;
};

// Shared thread-safe GPU pipeline instance & opt-in toggle (env `VEDITOR_GPU_SHADER_PIPE` overrides QSettings).
bool gpuShaderPipeEnabledFromEnv();
bool gpuShaderPipeSettingEnabled();
void setGpuShaderPipeSettingEnabled(bool enabled);
bool gpuShaderPipeEnabled();
bool canGpuAccelerateCameraRaw(const cameraraw::CameraRawParams &params);
QImage tryGpuDevelopCameraRaw(const QImage &src, const cameraraw::CameraRawParams &params);
QImage tryGpuApplyLut3D(const QImage &src, const QString &cubeFilePath, float intensity);
QImage tryGpuDevelopAndLut3D(const QImage &src, const cameraraw::CameraRawParams &params,
                             const QString &cubeFilePath, float intensity,
                             double *gpuMsOut = nullptr);
QImage tryGpuApplyFx(const QImage &src, const GpuFxParams &fx);
QImage tryGpuRunFullClipChain(const QImage &src, const GpuClipChainParams &params,
                              double *gpuMsOut = nullptr);
QImage tryGpuRunFullClipChain16(const QImage &src, const GpuClipChainParams &params,
                                double *gpuMsOut = nullptr);
// 単体エフェクトの GPU 版 (スレッドセーフ)。パイプ無効・遮断器が開いている・不適格な入力・
// 非有限のパラメータ・GaussianBlur の sigma < 0.5・WARP 不許可でハードウェアなしは null を返し、
// 遮断器に数えない。GPU 実行時の失敗・デバイス作成後の初期化失敗・ホストの std::bad_alloc だけ
// 遮断器に数え、lastGpuCallHadTransientFailure() を立てる。例外は外に出さない。
QImage tryGpuApplyGaussianBlur(const QImage &src, double radius, double *gpuMsOut = nullptr);
QImage tryGpuApplyBloom(const QImage &src, double threshold, double radius, double intensity,
                        double *gpuMsOut = nullptr);
QImage tryGpuApplyGlow(const QImage &src, double threshold, double radius, double intensity,
                       double *gpuMsOut = nullptr);
QImage tryGpuApplyBoxBlur(const QImage &src, double radius, double *gpuMsOut = nullptr);
QImage tryGpuApplyMosaic(const QImage &src, double blockSize, double *gpuMsOut = nullptr);
QImage tryGpuApplyRadialBlur(const QImage &src, double amount, int mode, double *gpuMsOut = nullptr);
QImage tryGpuApplySharpen(const QImage &src, double amount, double *gpuMsOut = nullptr);
QImage tryGpuApplyVignette(const QImage &src, double intensity, double radius, double *gpuMsOut = nullptr);
QImage tryGpuApplyDirectionalBlur(const QImage &src, double angleDegrees, double lengthPx,
                                  double *gpuMsOut = nullptr);
QImage tryGpuApplyEmboss(const QImage &src, double angleDegrees, double amount,
                         double *gpuMsOut = nullptr);
QImage tryGpuApplyWaveWarp(const QImage &src, double amplitude, double wavelength, double phase,
                           double *gpuMsOut = nullptr);
QImage tryGpuApplyRipple(const QImage &src, double amplitude, double wavelength, double phase,
                         double *gpuMsOut = nullptr);
QImage tryGpuApplyRGBSplit(const QImage &src, double offsetX, double offsetY, double *gpuMsOut = nullptr);
QImage tryGpuApplyFindEdges(const QImage &src, double intensity, double *gpuMsOut = nullptr);
QImage tryGpuApplyLensDistortion(const QImage &src, double k1, double k2, double scale, double centerX,
                                 double centerY, bool transparentEdge = false, double *gpuMsOut = nullptr);
QImage tryGpuApplyChromaKey(const QImage &src, QColor keyColor, double tolerance, double softness,
                            double *gpuMsOut = nullptr);
QImage tryGpuApplyLumaKey(const QImage &src, double lower, double upper, double softness,
                          double *gpuMsOut = nullptr);
QImage tryGpuApplyColorKey(const QImage &src, QColor keyColor, double tolerance, double softness,
                           double *gpuMsOut = nullptr);
QImage tryGpuApplyBulge(const QImage &src, double amount, double radius,
                        double *gpuMsOut = nullptr);
QImage tryGpuApplyTwirl(const QImage &src, double angleDegrees, double radius,
                        double *gpuMsOut = nullptr);
QImage tryGpuApplyVibrance(const QImage &src, double vibrance,
                           double *gpuMsOut = nullptr);
QImage tryGpuApplyGradeAndEffectChain(const QImage &src, const GpuClipChainParams &gradeChain,
                                      const std::vector<GpuEffectOp> &ops, double *gpuMsOut = nullptr);
QImage tryGpuApplyEffectChain(const QImage &src, const std::vector<GpuEffectOp> &ops,
                              double *gpuMsOut = nullptr);
bool supportsGpuTransition(TransitionType type);
QImage tryGpuApplyTransition(const QImage &from, const QImage &to, const Transition &transition,
                             double progress, double *gpuMsOut = nullptr);
bool isGpuCircuitBroken();
int gpuConsecutiveFailureCount();
bool lastGpuCallHadTransientFailure();
void resetGpuCircuitBreakerForTest();
void forceGpuNoDoublesForTest(bool force);
void injectGpuDeviceRemovedForTest(bool inject);
void setAllowWarpInProductionForTest(bool allow);
bool allowWarpInProductionForTest();
void clearGpuLutCache();
QString cachedGpuLutPath();

} // namespace gpupipe
