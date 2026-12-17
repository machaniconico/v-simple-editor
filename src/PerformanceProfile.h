#pragma once

#include <QStringList>

namespace perfprofile {

enum class ExecutionMode {
    Auto = 0,
    GpuFirst = 1,
    Hybrid = 2,
    CpuFirst = 3
};

struct HardwareCapabilities {
    int logicalCores = 1;
    qint64 totalRamBytes = 0;
    QString gpuAdapterName;
    qint64 dedicatedVramBytes = 0;
    bool hasRealD3D11Gpu = false;
    bool hasD3D11VaDecode = false;
    QStringList availableH264HwEncoders;
};

struct ProfileRecommendation {
    ExecutionMode resolvedMode = ExecutionMode::CpuFirst;
    bool enableGpuShaderChain = false;
    bool enableHwProxyDecode = false;
    bool enableHwProxyEncode = false;
    qint64 smartCacheBudgetBytes = 256LL * 1024 * 1024;
    QString reason;
};

struct DiagnosticResult {
    HardwareCapabilities hw;
    ProfileRecommendation recommended;
    double cpuEffectMs = 0.0;
    double gpuEffectMs = 0.0;
    double gpuSpeedupRatio = 0.0;
    bool passed = false;
};

HardwareCapabilities detectHardwareCapabilities();
ProfileRecommendation resolveProfile(ExecutionMode requestedMode, const HardwareCapabilities &hw);
ExecutionMode currentExecutionMode();
void setExecutionMode(ExecutionMode mode);
DiagnosticResult runQuickDiagnostic();

} // namespace perfprofile
