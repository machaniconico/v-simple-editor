#include "GpuShaderPipeline.h"
#include "../LutImporter.h"

#include <QElapsedTimer>
#include <QFileInfo>
#include <QMutex>
#include <QSettings>
#include <QMutexLocker>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi.h>
#include <wrl/client.h>
using Microsoft::WRL::ComPtr;
#endif

namespace gpupipe {

bool GpuGradeParams::isDefault() const
{
    if (!raw.isDefault())
        return false;
    for (int c = 0; c < 3; ++c) {
        if (std::abs(lift[c]) > 1e-6f) return false;
        if (std::abs(gamma[c] - 1.0f) > 1e-6f) return false;
        if (std::abs(gain[c] - 1.0f) > 1e-6f) return false;
    }
    return lutIntensity <= 1e-6f;
}

bool GpuFxParams::isDefault() const
{
    return blurRadius <= 1e-4f && sharpenAmount <= 1e-4f && vignetteStrength <= 1e-4f;
}

#ifdef Q_OS_WIN
namespace {

struct alignas(16) GradeCB {
    uint32_t width;
    uint32_t height;
    uint32_t rawEnabled;
    uint32_t lutEnabled;

    float evGain;
    float wbR;
    float wbG;
    float wbB;

    float highlightRecovery;
    float shadowLift;
    float contrast;
    float saturation;

    float liftR, liftG, liftB, lutIntensity;
    float gammaR, gammaG, gammaB, lutGridSize;
    float gainR, gainG, gainB;
    uint32_t decodeGamma;
};

struct alignas(16) BlendCB {
    uint32_t width;
    uint32_t height;
    uint32_t blendMode;
    float opacity;
};

struct alignas(16) Blur1DCB {
    uint32_t width;
    uint32_t height;
    uint32_t horizontal;
    int32_t radius;
    float sigma;
    float pad[3];
};

struct alignas(16) FxPostCB {
    uint32_t width;
    uint32_t height;
    float sharpenAmount;
    float vignetteStrength;
    float vignetteRadius;
    uint32_t useBlurAsBase;
    float pad[2];
};

constexpr const char *kGradeComputeHlsl = R"(
cbuffer GradeCB : register(b0) {
    uint width;
    uint height;
    uint rawEnabled;
    uint lutEnabled;
    float evGain;
    float wbR;
    float wbG;
    float wbB;
    float highlightRecovery;
    float shadowLift;
    float contrast;
    float saturation;
    float liftR, liftG, liftB, lutIntensity;
    float gammaR, gammaG, gammaB, lutGridSize;
    float gainR, gainG, gainB;
    uint decodeGamma;
};

Texture2D<float4> srcTex : register(t0);
Texture3D<float4> lutTex : register(t1);
SamplerState lutSampler  : register(s0);
RWTexture2D<unorm float4> dstTex : register(u0);

float srgbToLinear(float c) {
    c = clamp(c, 0.0, 1.0);
    return (c <= 0.04045) ? (c / 12.92) : pow((c + 0.055) / 1.055, 2.4);
}

float decodeRawGamma(float v, uint gammaMode) {
    v = clamp(v, 0.0, 1.0);
    if (gammaMode == 1u) { // Linear
        return v;
    }
    if (gammaMode == 2u) { // ARRI LogC3
        if (v > 0.1496582)
            return max(0.0, (pow(10.0, (v - 0.385537) / 0.2471896) - 0.052272) / 5.555556);
        return max(0.0, (v - 0.092809) / 5.367655);
    }
    if (gammaMode == 3u) { // Sony S-Log3
        float cut = 171.2102946929 / 1023.0;
        if (v >= cut)
            return max(0.0, pow(10.0, (v * 1023.0 - 420.0) / 261.5) * 0.19 - 0.01);
        return max(0.0, (v * 1023.0 - 95.0) * 0.01125000 / (171.2102946929 - 95.0));
    }
    if (gammaMode == 4u) { // RED Log3G10
        return max(0.0, (pow(10.0, v / 0.224282) - 1.0) / 155.975327 - 0.01);
    }
    return srgbToLinear(v);
}

float linearToSrgb(float c) {
    c = clamp(c, 0.0, 1.0);
    return (c <= 0.0031308) ? (c * 12.92) : (1.055 * pow(c, 1.0 / 2.4) - 0.055);
}

float softKneeHighlight(float x, float recovery) {
    if (recovery <= 1e-6 || x <= 0.65)
        return x;
    float excess = x - 0.65;
    float strength = 1.0 + recovery * 3.5;
    float compressed = excess / (1.0 + excess * strength);
    return 0.65 + lerp(excess, compressed, recovery);
}

[numthreads(16, 16, 1)]
void main(uint3 tid : SV_DispatchThreadID) {
    if (tid.x >= width || tid.y >= height)
        return;

    float4 px = srcTex.Load(int3(tid.xy, 0));
    float3 rgb = px.rgb;

    if (rawEnabled != 0) {
        float3 lin = float3(decodeRawGamma(rgb.r, decodeGamma),
                            decodeRawGamma(rgb.g, decodeGamma),
                            decodeRawGamma(rgb.b, decodeGamma));
        lin *= float3(wbR, wbG, wbB) * evGain;

        lin.r = softKneeHighlight(lin.r, highlightRecovery);
        lin.g = softKneeHighlight(lin.g, highlightRecovery);
        lin.b = softKneeHighlight(lin.b, highlightRecovery);

        if (abs(shadowLift) > 1e-6) {
            float liftAmt = clamp(shadowLift, -1.0, 1.0) * 0.12;
            float3 w = exp(-lin * 4.5);
            lin = max(lin + liftAmt * w, 0.0);
        }
        if (abs(contrast) > 1e-6) {
            float expPower = pow(2.0, clamp(contrast, -1.0, 1.0) * 0.8);
            lin.r = (lin.r > 1e-7) ? (0.18 * pow(max(lin.r / 0.18, 1e-7), expPower)) : 0.0;
            lin.g = (lin.g > 1e-7) ? (0.18 * pow(max(lin.g / 0.18, 1e-7), expPower)) : 0.0;
            lin.b = (lin.b > 1e-7) ? (0.18 * pow(max(lin.b / 0.18, 1e-7), expPower)) : 0.0;
        }
        if (abs(saturation - 1.0) > 1e-6) {
            float luma = dot(lin, float3(0.2126, 0.7152, 0.0722));
            lin = max(luma + (lin - luma) * saturation, 0.0);
        }
        rgb = float3(linearToSrgb(lin.r), linearToSrgb(lin.g), linearToSrgb(lin.b));
    }

    // Lift / Gamma / Gain
    float3 liftV = float3(liftR, liftG, liftB);
    float3 gainV = float3(gainR, gainG, gainB);
    float3 gammaV = max(float3(gammaR, gammaG, gammaB), 0.05);
    rgb = saturate(rgb * gainV + liftV * (1.0 - rgb));
    rgb = pow(max(rgb, 0.0), 1.0 / gammaV);

    // 3D LUT hardware trilinear interpolation
    if (lutEnabled != 0 && lutIntensity > 1e-6 && lutGridSize >= 2.0) {
        float scale = (lutGridSize - 1.0) / lutGridSize;
        float offset = 0.5 / lutGridSize;
        float3 uvw = saturate(rgb) * scale + offset;
        float3 lutRgb = lutTex.SampleLevel(lutSampler, uvw, 0).rgb;
        rgb = lerp(rgb, lutRgb, saturate(lutIntensity));
    }

    dstTex[tid.xy] = float4(saturate(rgb), px.a);
}
)";

constexpr const char *kBlendComputeHlsl = R"(
cbuffer BlendCB : register(b0) {
    uint width;
    uint height;
    uint blendMode;
    float opacity;
};

Texture2D<float4> baseTex : register(t0);
Texture2D<float4> topTex  : register(t1);
RWTexture2D<unorm float4> dstTex : register(u0);

float3 applyBlend(float3 b, float3 t, uint mode) {
    if (mode == 1) return b * t;                                      // Multiply
    if (mode == 2) return 1.0 - (1.0 - b) * (1.0 - t);                // Screen
    if (mode == 3) {                                                   // Overlay
        return float3(
            b.r < 0.5 ? (2.0 * b.r * t.r) : (1.0 - 2.0 * (1.0 - b.r) * (1.0 - t.r)),
            b.g < 0.5 ? (2.0 * b.g * t.g) : (1.0 - 2.0 * (1.0 - b.g) * (1.0 - t.g)),
            b.b < 0.5 ? (2.0 * b.b * t.b) : (1.0 - 2.0 * (1.0 - b.b) * (1.0 - t.b))
        );
    }
    if (mode == 4) return saturate(b + t);                             // Add
    return t;                                                          // Normal
}

[numthreads(16, 16, 1)]
void main(uint3 tid : SV_DispatchThreadID) {
    if (tid.x >= width || tid.y >= height)
        return;

    float4 b = baseTex.Load(int3(tid.xy, 0));
    float4 t = topTex.Load(int3(tid.xy, 0));
    float a = saturate(t.a * opacity);
    float3 blended = applyBlend(b.rgb, t.rgb, blendMode);
    float3 outRgb = lerp(b.rgb, blended, a);
    float outA = saturate(b.a + a * (1.0 - b.a));
    dstTex[tid.xy] = float4(saturate(outRgb), outA);
}
)";

constexpr const char *kBlur1DComputeHlsl = R"(
cbuffer Blur1DCB : register(b0) {
    uint width;
    uint height;
    uint horizontal;
    int radius;
    float sigma;
    float3 pad;
};

Texture2D<float4> srcTex : register(t0);
RWTexture2D<unorm float4> dstTex : register(u0);

[numthreads(16, 16, 1)]
void main(uint3 tid : SV_DispatchThreadID) {
    if (tid.x >= width || tid.y >= height)
        return;

    int r = clamp(radius, 0, 20);
    if (r <= 0) {
        dstTex[tid.xy] = srcTex.Load(int3(tid.xy, 0));
        return;
    }

    float invTwoSig2 = 1.0 / max(2.0 * sigma * sigma, 1e-4);
    float4 accum = float4(0.0, 0.0, 0.0, 0.0);
    float wSum = 0.0;
    for (int k = -r; k <= r; ++k) {
        float w = exp(-(float(k * k)) * invTwoSig2);
        int sx = horizontal != 0 ? clamp(int(tid.x) + k, 0, int(width) - 1) : int(tid.x);
        int sy = horizontal != 0 ? int(tid.y) : clamp(int(tid.y) + k, 0, int(height) - 1);
        accum += srcTex.Load(int3(sx, sy, 0)) * w;
        wSum += w;
    }
    dstTex[tid.xy] = saturate(accum / max(wSum, 1e-6));
}
)";

constexpr const char *kFxPostComputeHlsl = R"(
cbuffer FxPostCB : register(b0) {
    uint width;
    uint height;
    float sharpenAmount;
    float vignetteStrength;
    float vignetteRadius;
    uint useBlurAsBase;
    float2 pad;
};

Texture2D<float4> origTex : register(t0);
Texture2D<float4> blurTex : register(t1);
RWTexture2D<unorm float4> dstTex : register(u0);

[numthreads(16, 16, 1)]
void main(uint3 tid : SV_DispatchThreadID) {
    if (tid.x >= width || tid.y >= height)
        return;

    float4 orig = origTex.Load(int3(tid.xy, 0));
    float4 blurred = blurTex.Load(int3(tid.xy, 0));
    float3 rgb = (useBlurAsBase != 0) ? blurred.rgb : orig.rgb;

    if (sharpenAmount > 1e-4 && useBlurAsBase == 0) {
        rgb = saturate(orig.rgb + sharpenAmount * (orig.rgb - blurred.rgb));
    }

    if (vignetteStrength > 1e-4) {
        float2 uv = (float2(tid.xy) + 0.5) / float2(max(width, 1u), max(height, 1u));
        float2 d = (uv - 0.5) * 2.0; // [-1, 1]
        float dist = length(d);
        float inner = clamp(vignetteRadius * 0.5, 0.05, 1.0);
        float outer = max(vignetteRadius * 1.45, inner + 0.1);
        float t = saturate((dist - inner) / (outer - inner));
        float falloff = t * t * (3.0 - 2.0 * t); // smoothstep
        rgb *= (1.0 - saturate(vignetteStrength) * falloff);
    }

    dstTex[tid.xy] = float4(saturate(rgb), orig.a);
}
)";

void computeWbMultipliers(double tempK, double tint, float &wbR, float &wbG, float &wbB)
{
    const double clampedK = std::clamp(tempK, 2000.0, 12000.0);
    const double delta = (clampedK - 5600.0) / 4400.0;
    double gR = std::pow(2.0, delta * 0.45);
    double gB = std::pow(2.0, -delta * 0.45);
    const double tintNorm = std::clamp(tint, -100.0, 100.0) / 100.0;
    double gG = std::pow(2.0, -tintNorm * 0.35);
    const double luma = 0.2126 * gR + 0.7152 * gG + 0.0722 * gB;
    if (luma > 1e-6) {
        gR /= luma;
        gG /= luma;
        gB /= luma;
    }
    wbR = static_cast<float>(gR);
    wbG = static_cast<float>(gG);
    wbB = static_cast<float>(gB);
}

bool compileComputeShader(ID3D11Device *dev, const char *hlsl, ComPtr<ID3D11ComputeShader> &outShader, QString *errorOut)
{
    ComPtr<ID3DBlob> blob;
    ComPtr<ID3DBlob> errBlob;
    const HRESULT hr = D3DCompile(
        hlsl, std::strlen(hlsl), nullptr, nullptr, nullptr,
        "main", "cs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0,
        blob.GetAddressOf(), errBlob.GetAddressOf());
    if (FAILED(hr) || !blob) {
        if (errorOut) {
            const QString msg = errBlob
                ? QString::fromUtf8(static_cast<const char *>(errBlob->GetBufferPointer()),
                                    static_cast<int>(errBlob->GetBufferSize()))
                : QStringLiteral("D3DCompile failed");
            *errorOut = msg;
        }
        return false;
    }
    const HRESULT csHr = dev->CreateComputeShader(
        blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, outShader.GetAddressOf());
    if (FAILED(csHr) || !outShader) {
        if (errorOut) *errorOut = QStringLiteral("CreateComputeShader failed");
        return false;
    }
    return true;
}

} // namespace
#endif

struct GpuShaderPipeline::Impl {
    bool initialized = false;
    bool isWarp = false;
    QString adapterName;
    int lutGridSize = 0;

#ifdef Q_OS_WIN
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<ID3D11ComputeShader> gradeCS;
    ComPtr<ID3D11ComputeShader> blendCS;
    ComPtr<ID3D11ComputeShader> blur1DCS;
    ComPtr<ID3D11ComputeShader> fxPostCS;
    ComPtr<ID3D11Buffer> gradeCB;
    ComPtr<ID3D11Buffer> blendCB;
    ComPtr<ID3D11Buffer> blur1DCB;
    ComPtr<ID3D11Buffer> fxPostCB;
    ComPtr<ID3D11SamplerState> lutSampler;
    ComPtr<ID3D11Texture3D> lutTex;
    ComPtr<ID3D11ShaderResourceView> lutSrv;

    // Reusable staging & scratch textures to prevent per-frame D3D11 deferred-free spikes
    mutable QSize cachedStagingSize;
    mutable ComPtr<ID3D11Texture2D> cachedStagingTex;
    mutable QSize cachedGradeSize;
    mutable ComPtr<ID3D11Texture2D> cachedSrcTex;
    mutable ComPtr<ID3D11ShaderResourceView> cachedSrcSrv;
    mutable ComPtr<ID3D11Texture2D> cachedDstTex;
    mutable ComPtr<ID3D11UnorderedAccessView> cachedDstUav;
    mutable QSize cachedAuxSize;
    mutable ComPtr<ID3D11Texture2D> cachedTopTex;
    mutable ComPtr<ID3D11ShaderResourceView> cachedTopSrv;
    mutable ComPtr<ID3D11Texture2D> cachedMidHTex;
    mutable ComPtr<ID3D11ShaderResourceView> cachedMidHSrv;
    mutable ComPtr<ID3D11UnorderedAccessView> cachedMidHUav;
    mutable ComPtr<ID3D11Texture2D> cachedBlurTex;
    mutable ComPtr<ID3D11ShaderResourceView> cachedBlurSrv;
    mutable ComPtr<ID3D11UnorderedAccessView> cachedBlurUav;

    bool ensureGradeTextures(const QImage &rgba) const
    {
        const QSize sz = rgba.size();
        if (cachedGradeSize != sz || !cachedSrcTex || !cachedDstTex) {
            cachedSrcTex.Reset(); cachedSrcSrv.Reset();
            cachedDstTex.Reset(); cachedDstUav.Reset();
            D3D11_TEXTURE2D_DESC sDesc{};
            sDesc.Width = static_cast<UINT>(sz.width());
            sDesc.Height = static_cast<UINT>(sz.height());
            sDesc.MipLevels = 1; sDesc.ArraySize = 1;
            sDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            sDesc.SampleDesc.Count = 1;
            sDesc.Usage = D3D11_USAGE_DEFAULT;
            sDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            if (FAILED(device->CreateTexture2D(&sDesc, nullptr, cachedSrcTex.GetAddressOf()))
                || FAILED(device->CreateShaderResourceView(cachedSrcTex.Get(), nullptr, cachedSrcSrv.GetAddressOf())))
                return false;
            if (!createOutputTexture2D(sz.width(), sz.height(), cachedDstTex, cachedDstUav))
                return false;
            cachedGradeSize = sz;
        }
        context->UpdateSubresource(cachedSrcTex.Get(), 0, nullptr,
                                   rgba.constBits(), static_cast<UINT>(rgba.bytesPerLine()), 0);
        return true;
    }

    bool ensureAuxTextures(const QSize &sz, const QImage *topRgba = nullptr) const
    {
        if (cachedAuxSize != sz || !cachedTopTex || !cachedMidHTex || !cachedBlurTex) {
            cachedTopTex.Reset(); cachedTopSrv.Reset();
            cachedMidHTex.Reset(); cachedMidHSrv.Reset(); cachedMidHUav.Reset();
            cachedBlurTex.Reset(); cachedBlurSrv.Reset(); cachedBlurUav.Reset();
            D3D11_TEXTURE2D_DESC sDesc{};
            sDesc.Width = static_cast<UINT>(sz.width());
            sDesc.Height = static_cast<UINT>(sz.height());
            sDesc.MipLevels = 1; sDesc.ArraySize = 1;
            sDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            sDesc.SampleDesc.Count = 1;
            sDesc.Usage = D3D11_USAGE_DEFAULT;
            sDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            if (FAILED(device->CreateTexture2D(&sDesc, nullptr, cachedTopTex.GetAddressOf()))
                || FAILED(device->CreateShaderResourceView(cachedTopTex.Get(), nullptr, cachedTopSrv.GetAddressOf())))
                return false;
            if (!createOutputTexture2D(sz.width(), sz.height(), cachedMidHTex, cachedMidHUav, &cachedMidHSrv)
                || !createOutputTexture2D(sz.width(), sz.height(), cachedBlurTex, cachedBlurUav, &cachedBlurSrv))
                return false;
            cachedAuxSize = sz;
        }
        if (topRgba) {
            context->UpdateSubresource(cachedTopTex.Get(), 0, nullptr,
                                       topRgba->constBits(), static_cast<UINT>(topRgba->bytesPerLine()), 0);
        }
        return true;
    }

    bool createTexture2D(const QImage &rgba, ComPtr<ID3D11Texture2D> &tex,
                         ComPtr<ID3D11ShaderResourceView> &srv) const
    {
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = static_cast<UINT>(rgba.width());
        desc.Height = static_cast<UINT>(rgba.height());
        desc.MipLevels = 1;
        desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.Usage = D3D11_USAGE_IMMUTABLE;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;

        D3D11_SUBRESOURCE_DATA init{};
        init.pSysMem = rgba.constBits();
        init.SysMemPitch = static_cast<UINT>(rgba.bytesPerLine());

        if (FAILED(device->CreateTexture2D(&desc, &init, tex.GetAddressOf())))
            return false;
        return SUCCEEDED(device->CreateShaderResourceView(tex.Get(), nullptr, srv.GetAddressOf()));
    }

    bool createOutputTexture2D(int w, int h, ComPtr<ID3D11Texture2D> &tex,
                               ComPtr<ID3D11UnorderedAccessView> &uav,
                               ComPtr<ID3D11ShaderResourceView> *srvOut = nullptr) const
    {
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = static_cast<UINT>(w);
        desc.Height = static_cast<UINT>(h);
        desc.MipLevels = 1;
        desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS | (srvOut ? D3D11_BIND_SHADER_RESOURCE : 0u);

        if (FAILED(device->CreateTexture2D(&desc, nullptr, tex.GetAddressOf())))
            return false;
        if (FAILED(device->CreateUnorderedAccessView(tex.Get(), nullptr, uav.GetAddressOf())))
            return false;
        if (srvOut) {
            if (FAILED(device->CreateShaderResourceView(tex.Get(), nullptr, srvOut->GetAddressOf())))
                return false;
        }
        return true;
    }

    QImage readbackTexture2D(ID3D11Texture2D *tex, int w, int h) const
    {
        const QSize sz(w, h);
        if (cachedStagingSize != sz || !cachedStagingTex) {
            cachedStagingTex.Reset();
            D3D11_TEXTURE2D_DESC desc{};
            desc.Width = static_cast<UINT>(w);
            desc.Height = static_cast<UINT>(h);
            desc.MipLevels = 1;
            desc.ArraySize = 1;
            desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            desc.SampleDesc.Count = 1;
            desc.Usage = D3D11_USAGE_STAGING;
            desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            if (FAILED(device->CreateTexture2D(&desc, nullptr, cachedStagingTex.GetAddressOf())))
                return {};
            cachedStagingSize = sz;
        }
        context->CopyResource(cachedStagingTex.Get(), tex);

        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (FAILED(context->Map(cachedStagingTex.Get(), 0, D3D11_MAP_READ, 0, &mapped)))
            return {};

        QImage out(w, h, QImage::Format_RGBA8888);
        const int rowBytes = w * 4;
        for (int y = 0; y < h; ++y) {
            std::memcpy(out.scanLine(y),
                        static_cast<const uint8_t *>(mapped.pData) + y * mapped.RowPitch,
                        static_cast<size_t>(rowBytes));
        }
        context->Unmap(cachedStagingTex.Get(), 0);
        return out;
    }

    void dispatchGradePass(ID3D11ShaderResourceView *srcSrv,
                           ID3D11UnorderedAccessView *dstUav,
                           int w, int h, const GpuGradeParams &params) const
    {
        GradeCB cb{};
        cb.width = static_cast<uint32_t>(w);
        cb.height = static_cast<uint32_t>(h);
        cb.rawEnabled = (params.raw.enabled && !params.raw.isDefault()) ? 1u : 0u;
        cb.lutEnabled = (lutSrv && lutGridSize >= 2 && params.lutIntensity > 1e-6f) ? 1u : 0u;
        const double isoRatio = static_cast<double>(std::max(1, params.raw.iso))
                              / static_cast<double>(std::max(1, params.raw.baseIso));
        cb.evGain = static_cast<float>(std::pow(2.0, std::clamp(params.raw.exposureEv, -5.0, 5.0)) * isoRatio);
        computeWbMultipliers(params.raw.colorTempK, params.raw.tint, cb.wbR, cb.wbG, cb.wbB);
        cb.highlightRecovery = static_cast<float>(std::clamp(params.raw.highlightRecovery, 0.0, 1.0));
        cb.shadowLift = static_cast<float>(std::clamp(params.raw.shadowLift, -1.0, 1.0));
        cb.contrast = static_cast<float>(std::clamp(params.raw.contrast, -1.0, 1.0));
        cb.saturation = static_cast<float>(std::clamp(params.raw.saturation, 0.0, 2.0));
        cb.liftR = params.lift[0]; cb.liftG = params.lift[1]; cb.liftB = params.lift[2];
        cb.lutIntensity = params.lutIntensity;
        cb.gammaR = params.gamma[0]; cb.gammaG = params.gamma[1]; cb.gammaB = params.gamma[2];
        cb.lutGridSize = static_cast<float>(lutGridSize);
        cb.gainR = params.gain[0]; cb.gainG = params.gain[1]; cb.gainB = params.gain[2];
        const int gIdx = static_cast<int>(params.raw.decodeGamma);
        cb.decodeGamma = (gIdx >= 0 && gIdx <= static_cast<int>(cameraraw::RawGammaSpace::RedLog3G10))
            ? static_cast<uint32_t>(gIdx) : 0u;

        context->UpdateSubresource(gradeCB.Get(), 0, nullptr, &cb, 0, 0);
        ID3D11Buffer *cbs[1] = {gradeCB.Get()};
        ID3D11ShaderResourceView *srvs[2] = {srcSrv, lutSrv.Get()};
        ID3D11SamplerState *samps[1] = {lutSampler.Get()};
        ID3D11UnorderedAccessView *uavs[1] = {dstUav};

        context->CSSetShader(gradeCS.Get(), nullptr, 0);
        context->CSSetConstantBuffers(0, 1, cbs);
        context->CSSetShaderResources(0, 2, srvs);
        context->CSSetSamplers(0, 1, samps);
        context->CSSetUnorderedAccessViews(0, 1, uavs, nullptr);

        context->Dispatch(static_cast<UINT>((w + 15) / 16), static_cast<UINT>((h + 15) / 16), 1);

        ID3D11ShaderResourceView *nullSrvs[2] = {nullptr, nullptr};
        ID3D11UnorderedAccessView *nullUavs[1] = {nullptr};
        context->CSSetShaderResources(0, 2, nullSrvs);
        context->CSSetUnorderedAccessViews(0, 1, nullUavs, nullptr);
    }

    void dispatchBlendPass(ID3D11ShaderResourceView *baseSrv,
                           ID3D11ShaderResourceView *topSrv,
                           ID3D11UnorderedAccessView *dstUav,
                           int w, int h, GpuBlendMode mode, float opacity) const
    {
        BlendCB cb{};
        cb.width = static_cast<uint32_t>(w);
        cb.height = static_cast<uint32_t>(h);
        cb.blendMode = static_cast<uint32_t>(mode);
        cb.opacity = std::clamp(opacity, 0.0f, 1.0f);

        context->UpdateSubresource(blendCB.Get(), 0, nullptr, &cb, 0, 0);
        ID3D11Buffer *cbs[1] = {blendCB.Get()};
        ID3D11ShaderResourceView *srvs[2] = {baseSrv, topSrv};
        ID3D11UnorderedAccessView *uavs[1] = {dstUav};

        context->CSSetShader(blendCS.Get(), nullptr, 0);
        context->CSSetConstantBuffers(0, 1, cbs);
        context->CSSetShaderResources(0, 2, srvs);
        context->CSSetUnorderedAccessViews(0, 1, uavs, nullptr);

        context->Dispatch(static_cast<UINT>((w + 15) / 16), static_cast<UINT>((h + 15) / 16), 1);

        ID3D11ShaderResourceView *nullSrvs[2] = {nullptr, nullptr};
        ID3D11UnorderedAccessView *nullUavs[1] = {nullptr};
        context->CSSetShaderResources(0, 2, nullSrvs);
        context->CSSetUnorderedAccessViews(0, 1, nullUavs, nullptr);
    }
#endif
};

GpuShaderPipeline::GpuShaderPipeline()
    : m_impl(std::make_unique<Impl>())
{
}

GpuShaderPipeline::~GpuShaderPipeline() = default;

bool GpuShaderPipeline::initialize(bool allowWarpFallback, QString *errorOut)
{
#ifdef Q_OS_WIN
    if (m_impl->initialized)
        return true;

    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
    D3D_FEATURE_LEVEL createdLevel = D3D_FEATURE_LEVEL_11_0;
    HRESULT hr = D3D11CreateDevice(
        nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0,
        levels, 2, D3D11_SDK_VERSION,
        m_impl->device.GetAddressOf(), &createdLevel, m_impl->context.GetAddressOf());

    if (FAILED(hr) && allowWarpFallback) {
        hr = D3D11CreateDevice(
            nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0,
            levels, 2, D3D11_SDK_VERSION,
            m_impl->device.GetAddressOf(), &createdLevel, m_impl->context.GetAddressOf());
        m_impl->isWarp = SUCCEEDED(hr);
    }
    if (FAILED(hr) || !m_impl->device || !m_impl->context) {
        if (errorOut) *errorOut = QStringLiteral("D3D11CreateDevice failed");
        return false;
    }

    ComPtr<IDXGIDevice> dxgiDev;
    if (SUCCEEDED(m_impl->device.As(&dxgiDev))) {
        ComPtr<IDXGIAdapter> adapter;
        if (SUCCEEDED(dxgiDev->GetAdapter(adapter.GetAddressOf()))) {
            DXGI_ADAPTER_DESC desc{};
            if (SUCCEEDED(adapter->GetDesc(&desc)))
                m_impl->adapterName = QString::fromWCharArray(desc.Description);
        }
    }

    if (!compileComputeShader(m_impl->device.Get(), kGradeComputeHlsl, m_impl->gradeCS, errorOut))
        return false;
    if (!compileComputeShader(m_impl->device.Get(), kBlendComputeHlsl, m_impl->blendCS, errorOut))
        return false;
    if (!compileComputeShader(m_impl->device.Get(), kBlur1DComputeHlsl, m_impl->blur1DCS, errorOut))
        return false;
    if (!compileComputeShader(m_impl->device.Get(), kFxPostComputeHlsl, m_impl->fxPostCS, errorOut))
        return false;

    D3D11_BUFFER_DESC cbDesc{};
    cbDesc.ByteWidth = sizeof(GradeCB);
    cbDesc.Usage = D3D11_USAGE_DEFAULT;
    cbDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    if (FAILED(m_impl->device->CreateBuffer(&cbDesc, nullptr, m_impl->gradeCB.GetAddressOf())))
        return false;

    cbDesc.ByteWidth = sizeof(BlendCB);
    if (FAILED(m_impl->device->CreateBuffer(&cbDesc, nullptr, m_impl->blendCB.GetAddressOf())))
        return false;

    cbDesc.ByteWidth = sizeof(Blur1DCB);
    if (FAILED(m_impl->device->CreateBuffer(&cbDesc, nullptr, m_impl->blur1DCB.GetAddressOf())))
        return false;

    cbDesc.ByteWidth = sizeof(FxPostCB);
    if (FAILED(m_impl->device->CreateBuffer(&cbDesc, nullptr, m_impl->fxPostCB.GetAddressOf())))
        return false;

    D3D11_SAMPLER_DESC sampDesc{};
    sampDesc.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sampDesc.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampDesc.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampDesc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    if (FAILED(m_impl->device->CreateSamplerState(&sampDesc, m_impl->lutSampler.GetAddressOf())))
        return false;

    m_impl->initialized = true;
    return true;
#else
    Q_UNUSED(allowWarpFallback);
    if (errorOut) *errorOut = QStringLiteral("D3D11 GPU shader pipeline is only available on Windows");
    return false;
#endif
}

bool GpuShaderPipeline::isInitialized() const { return m_impl->initialized; }
QString GpuShaderPipeline::adapterName() const { return m_impl->adapterName; }
bool GpuShaderPipeline::isWarp() const { return m_impl->isWarp; }
int GpuShaderPipeline::lutGridSize() const { return m_impl->lutGridSize; }

bool GpuShaderPipeline::uploadLut3D(int gridSize, const std::vector<float> &rgbTable, QString *errorOut)
{
    if (!m_impl->initialized || gridSize < 2 || gridSize > 65) {
        if (errorOut) *errorOut = QStringLiteral("Invalid 3D LUT gridSize or uninitialized GPU pipeline");
        return false;
    }
    const size_t expected = static_cast<size_t>(gridSize) * gridSize * gridSize * 3;
    if (rgbTable.size() != expected) {
        if (errorOut) *errorOut = QStringLiteral("3D LUT table size mismatch");
        return false;
    }
#ifdef Q_OS_WIN
    const size_t texels = static_cast<size_t>(gridSize) * gridSize * gridSize;
    std::vector<float> rgba(texels * 4, 1.0f);
    for (size_t i = 0; i < texels; ++i) {
        rgba[i * 4 + 0] = rgbTable[i * 3 + 0];
        rgba[i * 4 + 1] = rgbTable[i * 3 + 1];
        rgba[i * 4 + 2] = rgbTable[i * 3 + 2];
    }

    D3D11_TEXTURE3D_DESC desc{};
    desc.Width = static_cast<UINT>(gridSize);
    desc.Height = static_cast<UINT>(gridSize);
    desc.Depth = static_cast<UINT>(gridSize);
    desc.MipLevels = 1;
    desc.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
    desc.Usage = D3D11_USAGE_IMMUTABLE;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;

    D3D11_SUBRESOURCE_DATA init{};
    init.pSysMem = rgba.data();
    init.SysMemPitch = static_cast<UINT>(gridSize * 4 * sizeof(float));
    init.SysMemSlicePitch = static_cast<UINT>(gridSize * gridSize * 4 * sizeof(float));

    ComPtr<ID3D11Texture3D> tex;
    ComPtr<ID3D11ShaderResourceView> srv;
    if (FAILED(m_impl->device->CreateTexture3D(&desc, &init, tex.GetAddressOf()))
        || FAILED(m_impl->device->CreateShaderResourceView(tex.Get(), nullptr, srv.GetAddressOf()))) {
        if (errorOut) *errorOut = QStringLiteral("Failed to create 3D LUT GPU texture");
        return false;
    }
    m_impl->lutTex = tex;
    m_impl->lutSrv = srv;
    m_impl->lutGridSize = gridSize;
    return true;
#else
    return false;
#endif
}

void GpuShaderPipeline::clearLut3D()
{
#ifdef Q_OS_WIN
    m_impl->lutSrv.Reset();
    m_impl->lutTex.Reset();
#endif
    m_impl->lutGridSize = 0;
}

QImage GpuShaderPipeline::processGrade(const QImage &src, const GpuGradeParams &params,
                                       double *gpuMsOut, QString *errorOut)
{
    if (src.isNull())
        return {};
    if (!m_impl->initialized) {
        if (errorOut) *errorOut = QStringLiteral("GpuShaderPipeline not initialized");
        return {};
    }
#ifdef Q_OS_WIN
    const QImage rgba = (src.format() == QImage::Format_RGBA8888)
        ? src : src.convertToFormat(QImage::Format_RGBA8888);

    QElapsedTimer timer;
    timer.start();

    if (!m_impl->ensureGradeTextures(rgba)) {
        if (errorOut) *errorOut = QStringLiteral("Failed to allocate GPU textures");
        return {};
    }

    m_impl->dispatchGradePass(m_impl->cachedSrcSrv.Get(), m_impl->cachedDstUav.Get(),
                              rgba.width(), rgba.height(), params);
    QImage out = m_impl->readbackTexture2D(m_impl->cachedDstTex.Get(), rgba.width(), rgba.height());
    if (gpuMsOut)
        *gpuMsOut = static_cast<double>(timer.nsecsElapsed()) / 1e6;
    return out;
#else
    Q_UNUSED(params); Q_UNUSED(gpuMsOut); Q_UNUSED(errorOut);
    return {};
#endif
}

QImage GpuShaderPipeline::compositeLayers(const QImage &base, const QImage &top,
                                          GpuBlendMode mode, float opacity,
                                          double *gpuMsOut, QString *errorOut)
{
    if (base.isNull() || top.isNull() || base.size() != top.size()) {
        if (errorOut) *errorOut = QStringLiteral("Invalid or mismatched layer sizes");
        return {};
    }
    if (!m_impl->initialized) {
        if (errorOut) *errorOut = QStringLiteral("GpuShaderPipeline not initialized");
        return {};
    }
#ifdef Q_OS_WIN
    const QImage baseRgba = (base.format() == QImage::Format_RGBA8888)
        ? base : base.convertToFormat(QImage::Format_RGBA8888);
    const QImage topRgba = (top.format() == QImage::Format_RGBA8888)
        ? top : top.convertToFormat(QImage::Format_RGBA8888);

    QElapsedTimer timer;
    timer.start();

    if (!m_impl->ensureGradeTextures(baseRgba)
        || !m_impl->ensureAuxTextures(baseRgba.size(), &topRgba)) {
        if (errorOut) *errorOut = QStringLiteral("Failed to allocate blend GPU textures");
        return {};
    }

    m_impl->dispatchBlendPass(m_impl->cachedSrcSrv.Get(), m_impl->cachedTopSrv.Get(),
                              m_impl->cachedDstUav.Get(),
                              baseRgba.width(), baseRgba.height(), mode, opacity);
    QImage out = m_impl->readbackTexture2D(m_impl->cachedDstTex.Get(), baseRgba.width(), baseRgba.height());
    if (gpuMsOut)
        *gpuMsOut = static_cast<double>(timer.nsecsElapsed()) / 1e6;
    return out;
#else
    Q_UNUSED(mode); Q_UNUSED(opacity); Q_UNUSED(gpuMsOut); Q_UNUSED(errorOut);
    return {};
#endif
}

QImage GpuShaderPipeline::runZeroCopyChain(const QImage &base, const QImage &top,
                                           const GpuGradeParams &baseGrade,
                                           GpuBlendMode mode, float opacity,
                                           double *gpuMsOut, QString *errorOut)
{
    if (base.isNull() || top.isNull() || base.size() != top.size() || !m_impl->initialized) {
        if (errorOut) *errorOut = QStringLiteral("Invalid zero-copy chain arguments");
        return {};
    }
#ifdef Q_OS_WIN
    const QImage baseRgba = (base.format() == QImage::Format_RGBA8888)
        ? base : base.convertToFormat(QImage::Format_RGBA8888);
    const QImage topRgba = (top.format() == QImage::Format_RGBA8888)
        ? top : top.convertToFormat(QImage::Format_RGBA8888);

    QElapsedTimer timer;
    timer.start();

    if (!m_impl->ensureGradeTextures(baseRgba)
        || !m_impl->ensureAuxTextures(baseRgba.size(), &topRgba)) {
        if (errorOut) *errorOut = QStringLiteral("Failed to allocate zero-copy GPU textures");
        return {};
    }

    // Pass 1: Base Grade (RAW + LGG + 3D LUT) -> VRAM cachedMidHTex
    m_impl->dispatchGradePass(m_impl->cachedSrcSrv.Get(), m_impl->cachedMidHUav.Get(),
                              baseRgba.width(), baseRgba.height(), baseGrade);
    // Pass 2: Blend(cachedMidHTex, cachedTopTex) -> VRAM cachedDstTex (zero CPU round-trip)
    m_impl->dispatchBlendPass(m_impl->cachedMidHSrv.Get(), m_impl->cachedTopSrv.Get(),
                              m_impl->cachedDstUav.Get(),
                              baseRgba.width(), baseRgba.height(), mode, opacity);

    QImage out = m_impl->readbackTexture2D(m_impl->cachedDstTex.Get(), baseRgba.width(), baseRgba.height());
    if (gpuMsOut)
        *gpuMsOut = static_cast<double>(timer.nsecsElapsed()) / 1e6;
    return out;
#else
    Q_UNUSED(baseGrade); Q_UNUSED(mode); Q_UNUSED(opacity); Q_UNUSED(gpuMsOut); Q_UNUSED(errorOut);
    return {};
#endif
}

QImage GpuShaderPipeline::processFx(const QImage &src, const GpuFxParams &fx,
                                    double *gpuMsOut, QString *errorOut)
{
    if (src.isNull())
        return {};
    if (fx.isDefault()) {
        if (gpuMsOut) *gpuMsOut = 0.0;
        return src;
    }
    if (!m_impl->initialized) {
        if (errorOut) *errorOut = QStringLiteral("GpuShaderPipeline not initialized");
        return {};
    }
#ifdef Q_OS_WIN
    const QImage rgba = (src.format() == QImage::Format_RGBA8888)
        ? src : src.convertToFormat(QImage::Format_RGBA8888);
    const int w = rgba.width();
    const int h = rgba.height();

    QElapsedTimer timer;
    timer.start();

    if (!m_impl->ensureGradeTextures(rgba)
        || !m_impl->ensureAuxTextures(rgba.size())) {
        if (errorOut) *errorOut = QStringLiteral("Failed to allocate GPU FX textures");
        return {};
    }

    const bool wantBlur = (fx.blurRadius > 1e-4f);
    const bool wantSharpen = (!wantBlur && fx.sharpenAmount > 1e-4f);
    const int radius = wantBlur
        ? std::clamp(static_cast<int>(std::ceil(fx.blurRadius)), 1, 20)
        : (wantSharpen ? 2 : 0);
    const float sigma = wantBlur ? std::max(0.5f, fx.blurRadius * 0.5f) : 1.0f;

    auto dispatchBlur1D = [&](ID3D11ShaderResourceView *inSrv,
                              ID3D11UnorderedAccessView *outUav,
                              bool horiz) {
        Blur1DCB cb{};
        cb.width = static_cast<uint32_t>(w);
        cb.height = static_cast<uint32_t>(h);
        cb.horizontal = horiz ? 1u : 0u;
        cb.radius = radius;
        cb.sigma = sigma;
        m_impl->context->UpdateSubresource(m_impl->blur1DCB.Get(), 0, nullptr, &cb, 0, 0);
        ID3D11Buffer *cbs[1] = {m_impl->blur1DCB.Get()};
        ID3D11ShaderResourceView *srvs[1] = {inSrv};
        ID3D11UnorderedAccessView *uavs[1] = {outUav};
        m_impl->context->CSSetShader(m_impl->blur1DCS.Get(), nullptr, 0);
        m_impl->context->CSSetConstantBuffers(0, 1, cbs);
        m_impl->context->CSSetShaderResources(0, 1, srvs);
        m_impl->context->CSSetUnorderedAccessViews(0, 1, uavs, nullptr);
        m_impl->context->Dispatch(static_cast<UINT>((w + 15) / 16), static_cast<UINT>((h + 15) / 16), 1);
        ID3D11ShaderResourceView *nullSrvs[1] = {nullptr};
        ID3D11UnorderedAccessView *nullUavs[1] = {nullptr};
        m_impl->context->CSSetShaderResources(0, 1, nullSrvs);
        m_impl->context->CSSetUnorderedAccessViews(0, 1, nullUavs, nullptr);
    };

    if (radius > 0) {
        dispatchBlur1D(m_impl->cachedSrcSrv.Get(), m_impl->cachedMidHUav.Get(), true);
        dispatchBlur1D(m_impl->cachedMidHSrv.Get(), m_impl->cachedBlurUav.Get(), false);
    }

    FxPostCB postCb{};
    postCb.width = static_cast<uint32_t>(w);
    postCb.height = static_cast<uint32_t>(h);
    postCb.sharpenAmount = wantSharpen ? fx.sharpenAmount : 0.0f;
    postCb.vignetteStrength = std::clamp(fx.vignetteStrength, 0.0f, 1.0f);
    postCb.vignetteRadius = std::clamp(fx.vignetteRadius, 0.2f, 1.5f);
    postCb.useBlurAsBase = wantBlur ? 1u : 0u;

    m_impl->context->UpdateSubresource(m_impl->fxPostCB.Get(), 0, nullptr, &postCb, 0, 0);
    ID3D11Buffer *cbs[1] = {m_impl->fxPostCB.Get()};
    ID3D11ShaderResourceView *srvs[2] = {
        m_impl->cachedSrcSrv.Get(),
        (radius > 0) ? m_impl->cachedBlurSrv.Get() : m_impl->cachedSrcSrv.Get()
    };
    ID3D11UnorderedAccessView *uavs[1] = {m_impl->cachedDstUav.Get()};
    m_impl->context->CSSetShader(m_impl->fxPostCS.Get(), nullptr, 0);
    m_impl->context->CSSetConstantBuffers(0, 1, cbs);
    m_impl->context->CSSetShaderResources(0, 2, srvs);
    m_impl->context->CSSetUnorderedAccessViews(0, 1, uavs, nullptr);
    m_impl->context->Dispatch(static_cast<UINT>((w + 15) / 16), static_cast<UINT>((h + 15) / 16), 1);

    ID3D11ShaderResourceView *nullSrvs[2] = {nullptr, nullptr};
    ID3D11UnorderedAccessView *nullUavs[1] = {nullptr};
    m_impl->context->CSSetShaderResources(0, 2, nullSrvs);
    m_impl->context->CSSetUnorderedAccessViews(0, 1, nullUavs, nullptr);

    QImage out = m_impl->readbackTexture2D(m_impl->cachedDstTex.Get(), w, h);
    if (gpuMsOut)
        *gpuMsOut = static_cast<double>(timer.nsecsElapsed()) / 1e6;
    return out;
#else
    Q_UNUSED(gpuMsOut); Q_UNUSED(errorOut);
    return src;
#endif
}

namespace {
std::atomic<int> g_cachedShaderPipeSetting{-1}; // -1 = uninitialized, 0 = false, 1 = true
} // namespace

bool gpuShaderPipeEnabledFromEnv()
{
    const QByteArray v = qgetenv("VEDITOR_GPU_SHADER_PIPE").trimmed().toLower();
    return v == "1" || v == "true" || v == "on";
}

bool gpuShaderPipeSettingEnabled()
{
    QSettings settings(QStringLiteral("VSimpleEditor"), QStringLiteral("VSimpleEditor"));
    const bool enabled = settings.value(QStringLiteral("gpu/shaderPipelineEnabled"), false).toBool();
    g_cachedShaderPipeSetting.store(enabled ? 1 : 0, std::memory_order_release);
    return enabled;
}

void setGpuShaderPipeSettingEnabled(bool enabled)
{
    g_cachedShaderPipeSetting.store(enabled ? 1 : 0, std::memory_order_release);
    QSettings settings(QStringLiteral("VSimpleEditor"), QStringLiteral("VSimpleEditor"));
    settings.setValue(QStringLiteral("gpu/shaderPipelineEnabled"), enabled);
    settings.sync();
}

bool gpuShaderPipeEnabled()
{
    const QByteArray v = qgetenv("VEDITOR_GPU_SHADER_PIPE").trimmed().toLower();
    if (!v.isEmpty())
        return v == "1" || v == "true" || v == "on";
    const int cached = g_cachedShaderPipeSetting.load(std::memory_order_acquire);
    if (cached >= 0)
        return cached != 0;
    return gpuShaderPipeSettingEnabled();
}

bool canGpuAccelerateCameraRaw(const cameraraw::CameraRawParams &params)
{
    const int g = static_cast<int>(params.decodeGamma);
    const int cs = static_cast<int>(params.colorSpace);
    return g >= 0 && g <= static_cast<int>(cameraraw::RawGammaSpace::RedLog3G10)
        && cs >= 0 && cs <= static_cast<int>(cameraraw::RawColorSpace::ACEScg);
}

namespace {
QMutex &sharedGpuMutex()
{
    static QMutex m;
    return m;
}
GpuShaderPipeline &sharedGpuPipeline()
{
    static GpuShaderPipeline p;
    return p;
}
struct CachedLutKey {
    QString path;
    qint64 mtimeMs = 0;
    qint64 fileSize = 0;
    bool valid = false;
};
CachedLutKey &sharedLutKey()
{
    static CachedLutKey k;
    return k;
}
} // namespace

QImage tryGpuDevelopCameraRaw(const QImage &src, const cameraraw::CameraRawParams &params)
{
    if (src.isNull() || params.isDefault())
        return src;
    if (!canGpuAccelerateCameraRaw(params))
        return {};
    // Preserve 16-bit RGBA64 precision on CPU path; GPU path accelerates 8-bit SDR frames.
    if (src.format() == QImage::Format_RGBA64 || src.format() == QImage::Format_RGBA64_Premultiplied)
        return {};
    QMutexLocker lock(&sharedGpuMutex());
    auto &gpu = sharedGpuPipeline();
    if (!gpu.isInitialized() && !gpu.initialize(true))
        return {};
    GpuGradeParams gp;
    gp.raw = params;
    return gpu.processGrade(src, gp);
}

QImage tryGpuApplyLut3D(const QImage &src, const QString &cubeFilePath, float intensity)
{
    if (src.isNull() || cubeFilePath.isEmpty() || intensity <= 1e-4f)
        return src;
    return tryGpuDevelopAndLut3D(src, cameraraw::CameraRawParams{}, cubeFilePath, intensity, nullptr);
}

QImage tryGpuDevelopAndLut3D(const QImage &src, const cameraraw::CameraRawParams &params,
                             const QString &cubeFilePath, float intensity,
                             double *gpuMsOut)
{
    if (src.isNull())
        return src;
    const bool wantRaw = !params.isDefault();
    const bool wantLut = !cubeFilePath.isEmpty() && intensity > 1e-4f;
    if (!wantRaw && !wantLut)
        return src;
    if (wantRaw && !canGpuAccelerateCameraRaw(params))
        return {};
    if (src.format() == QImage::Format_RGBA64 || src.format() == QImage::Format_RGBA64_Premultiplied)
        return {};

    QMutexLocker lock(&sharedGpuMutex());
    auto &gpu = sharedGpuPipeline();
    if (!gpu.isInitialized() && !gpu.initialize(true))
        return {};

    if (wantLut) {
        const QFileInfo fi(cubeFilePath);
        if (!fi.exists())
            return {};
        const qint64 mtimeMs = fi.lastModified().toMSecsSinceEpoch();
        const qint64 fsize = fi.size();
        auto &key = sharedLutKey();
        const bool cacheHit = key.valid && key.path == cubeFilePath
                           && key.mtimeMs == mtimeMs && key.fileSize == fsize
                           && gpu.lutGridSize() >= 2;
        if (!cacheHit) {
            const LutData lut = LutImporter::loadCubeFile(cubeFilePath);
            constexpr float kEps = 1e-4f;
            const bool standardDomain =
                std::abs(lut.domainMin.x()) < kEps && std::abs(lut.domainMin.y()) < kEps && std::abs(lut.domainMin.z()) < kEps
                && std::abs(lut.domainMax.x() - 1.0f) < kEps && std::abs(lut.domainMax.y() - 1.0f) < kEps && std::abs(lut.domainMax.z() - 1.0f) < kEps;
            if (!lut.isValid() || lut.type != LutType::Cube3D || lut.size < 2 || lut.size > 65 || !standardDomain)
                return {};

            std::vector<float> rgb;
            rgb.reserve(static_cast<size_t>(lut.table.size()) * 3);
            for (const QVector3D &v : lut.table) {
                rgb.push_back(v.x());
                rgb.push_back(v.y());
                rgb.push_back(v.z());
            }
            if (!gpu.uploadLut3D(lut.size, rgb))
                return {};
            key.path = cubeFilePath;
            key.mtimeMs = mtimeMs;
            key.fileSize = fsize;
            key.valid = true;
        }
    }

    GpuGradeParams gp;
    gp.raw = params;
    gp.lutIntensity = wantLut ? std::clamp(intensity, 0.0f, 1.0f) : 0.0f;
    return gpu.processGrade(src, gp, gpuMsOut);
}

QImage tryGpuApplyFx(const QImage &src, const GpuFxParams &fx)
{
    if (src.isNull() || fx.isDefault())
        return src;
    if (src.format() == QImage::Format_RGBA64 || src.format() == QImage::Format_RGBA64_Premultiplied)
        return {};
    QMutexLocker lock(&sharedGpuMutex());
    auto &gpu = sharedGpuPipeline();
    if (!gpu.isInitialized() && !gpu.initialize(true))
        return {};
    return gpu.processFx(src, fx);
}

void clearGpuLutCache()
{
    g_cachedShaderPipeSetting.store(-1, std::memory_order_release);
    QMutexLocker lock(&sharedGpuMutex());
    sharedLutKey() = CachedLutKey{};
    if (sharedGpuPipeline().isInitialized())
        sharedGpuPipeline().clearLut3D();
}

QString cachedGpuLutPath()
{
    QMutexLocker lock(&sharedGpuMutex());
    return sharedLutKey().valid ? sharedLutKey().path : QString();
}

} // namespace gpupipe
