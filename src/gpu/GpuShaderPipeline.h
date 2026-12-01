#pragma once

#include "../color/CameraRawDevelop.h"

#include <QImage>
#include <QString>
#include <array>
#include <memory>
#include <vector>

namespace gpupipe {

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

// Direct3D 11 HLSL Compute Shader pipeline (Camera RAW + LGG + 3D LUT + Blend Composite)
// with VRAM-resident zero-copy chaining and automatic D3D11 WARP fallback on headless CI.
class GpuShaderPipeline
{
public:
    GpuShaderPipeline();
    ~GpuShaderPipeline();

    GpuShaderPipeline(const GpuShaderPipeline &) = delete;
    GpuShaderPipeline &operator=(const GpuShaderPipeline &) = delete;

    bool initialize(bool allowWarpFallback = true, QString *errorOut = nullptr);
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

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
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
void clearGpuLutCache();
QString cachedGpuLutPath();

} // namespace gpupipe
