#include "PerformanceProfile.h"
#include "VideoEffect.h"
#include "gpu/GpuShaderPipeline.h"

#include <QElapsedTimer>
#include <QSettings>
#include <QThread>
#include <algorithm>
#include <cmath>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "libavcore/Probe.h"
#include <d3d11.h>
#include <dxgi.h>
#include <wrl/client.h>
extern "C" {
#include <libavutil/hwcontext.h>
}
#else
#include <unistd.h>
#endif

namespace perfprofile {
namespace {
constexpr qint64 MiB = 1024 * 1024;
constexpr auto modeKey = "perfExecutionMode";

template<class Operation>
double measure(Operation run)
{
    if (run().isNull()) return 0.0;
    QElapsedTimer timer;
    timer.start();
    int count = 0;
    do {
        if (run().isNull()) return 0.0;
        ++count;
    } while (count < 3 && timer.elapsed() < 250);
    return timer.nsecsElapsed() / (1e6 * count);
}

HardwareCapabilities probeHardwareCapabilities()
{
    HardwareCapabilities hw;
    hw.logicalCores = std::max(1, QThread::idealThreadCount());
#ifdef _WIN32
    MEMORYSTATUSEX memory{};
    memory.dwLength = sizeof(memory);
    if (GlobalMemoryStatusEx(&memory)) hw.totalRamBytes = memory.ullTotalPhys;

    using Microsoft::WRL::ComPtr;
    bool hasNvidia = false, hasIntel = false, hasAmd = false;
    ComPtr<IDXGIFactory1> factory;
    if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(factory.GetAddressOf())))) {
        for (UINT i = 0; ; ++i) {
            ComPtr<IDXGIAdapter1> adapter;
            if (FAILED(factory->EnumAdapters1(i, adapter.GetAddressOf()))) break;
            DXGI_ADAPTER_DESC1 desc{};
            if (FAILED(adapter->GetDesc1(&desc)) || (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE))
                continue;
            // A secondary adapter (especially an Intel iGPU) can also encode.
            hasNvidia |= desc.VendorId == 0x10de;
            hasIntel |= desc.VendorId == 0x8086;
            hasAmd |= desc.VendorId == 0x1002;
            const auto vram = static_cast<qint64>(desc.DedicatedVideoMemory);
            if (hw.hasRealD3D11Gpu && vram <= hw.dedicatedVramBytes) continue;
            D3D_FEATURE_LEVEL level{};
            if (FAILED(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0,
                                         nullptr, 0, D3D11_SDK_VERSION, nullptr, &level, nullptr)))
                continue;
            hw.hasRealD3D11Gpu = true;
            hw.gpuAdapterName = QString::fromWCharArray(desc.Description);
            hw.dedicatedVramBytes = vram;
        }
    }
    hw.hasD3D11VaDecode = hw.hasRealD3D11Gpu
        && av_hwdevice_find_type_by_name("d3d11va") != AV_HWDEVICE_TYPE_NONE;
    const auto addEncoder = [&](const char *name) {
        if (libavcore::encoderAvailable(name))
            hw.availableH264HwEncoders.append(QString::fromLatin1(name));
    };
    if (hasNvidia) addEncoder("h264_nvenc");
    if (hasIntel) addEncoder("h264_qsv");
    if (hasAmd) addEncoder("h264_amf");
    addEncoder("h264_mf");
#elif defined(_SC_PHYS_PAGES) && defined(_SC_PAGESIZE)
    const qint64 pages = sysconf(_SC_PHYS_PAGES);
    const qint64 size = sysconf(_SC_PAGESIZE);
    if (pages > 0 && size > 0) hw.totalRamBytes = pages * size;
#endif
    return hw;
}
} // namespace

HardwareCapabilities detectHardwareCapabilities()
{
    static const HardwareCapabilities hardware = probeHardwareCapabilities();
    return hardware;
}

ProfileRecommendation resolveProfile(ExecutionMode requestedMode, const HardwareCapabilities &hw)
{
    ProfileRecommendation rec;
    if (hw.totalRamBytes > 0)
        rec.smartCacheBudgetBytes = std::clamp(hw.totalRamBytes / 20 * 3, 128 * MiB, 2048 * MiB);

    if (requestedMode == ExecutionMode::CpuFirst || !hw.hasRealD3D11Gpu) {
        rec.reason = requestedMode == ExecutionMode::CpuFirst
            ? QStringLiteral("CPU processing selected") : QStringLiteral("No hardware D3D11 adapter");
        return rec;
    }
    if (requestedMode == ExecutionMode::Auto) {
        if (hw.dedicatedVramBytes < 1536 * MiB) {
            rec.reason = QStringLiteral("Less than 1.5 GiB of dedicated video memory");
            return rec;
        }
        rec.resolvedMode = hw.dedicatedVramBytes >= 4096 * MiB
            ? ExecutionMode::GpuFirst : ExecutionMode::Hybrid;
        rec.reason = QStringLiteral("Adapter has %1 MiB of dedicated video memory")
                         .arg(hw.dedicatedVramBytes / MiB);
    } else {
        rec.resolvedMode = requestedMode;
        rec.reason = QStringLiteral("User selected GPU processing");
    }
    rec.enableGpuShaderChain = true;
    // ProxyTranscoder further restricts this capability by source size and codec.
    rec.enableHwProxyDecode = hw.hasD3D11VaDecode;
    rec.enableHwProxyEncode = !hw.availableH264HwEncoders.isEmpty();
    return rec;
}

ExecutionMode currentExecutionMode()
{
    QSettings prefs("VSimpleEditor", "Preferences");
    const int mode = prefs.value(modeKey, 0).toInt();
    return mode >= 0 && mode <= static_cast<int>(ExecutionMode::CpuFirst)
        ? static_cast<ExecutionMode>(mode) : ExecutionMode::Auto;
}

void setExecutionMode(ExecutionMode mode)
{
    QSettings("VSimpleEditor", "Preferences").setValue(modeKey, static_cast<int>(mode));
}

DiagnosticResult runQuickDiagnostic()
{
    DiagnosticResult result;
    result.hw = detectHardwareCapabilities();
    result.recommended = resolveProfile(currentExecutionMode(), result.hw);
    QImage input(1920, 1080, QImage::Format_RGBA8888);
    if (input.isNull()) return result;
    for (int y = 0; y < input.height(); ++y) {
        auto *row = input.scanLine(y);
        for (int x = 0; x < input.width(); ++x) {
            row[4*x] = x & 255;
            row[4*x+1] = y & 255;
            row[4*x+2] = (x + y) & 255;
            row[4*x+3] = 255;
        }
    }
    ColorCorrection cc;
    cc.liftR = 0.04;
    cc.gammaG = 0.1;
    cc.gainB = -0.05;
    const auto blur = VideoEffect::createBlur(10);
    result.cpuEffectMs = measure([&] {
        return VideoEffectProcessor::applyEffect(
            VideoEffectProcessor::applyColorCorrection(input, cc), blur);
    });

    if (result.hw.hasRealD3D11Gpu) {
        gpupipe::GpuShaderPipeline pipeline;
        if (pipeline.initialize(false) && !pipeline.isWarp()) {
            gpupipe::GpuClipChainParams params;
            params.hasGrade = params.hasFx = true;
            params.grade.lift[0] = static_cast<float>(cc.liftR);
            params.grade.gamma[1] = static_cast<float>(std::exp2(cc.gammaG));
            params.grade.gain[2] = static_cast<float>(std::exp2(2 * cc.gainB));
            params.fx.blurRadius = 10;
            result.gpuEffectMs = measure([&] { return pipeline.runFullClipChain(input, params); });
            if (result.gpuEffectMs > 0)
                result.gpuSpeedupRatio = result.cpuEffectMs / result.gpuEffectMs;
        }
    }
    result.passed = result.cpuEffectMs > 0 && result.recommended.resolvedMode != ExecutionMode::Auto;
    return result;
}
} // namespace perfprofile
