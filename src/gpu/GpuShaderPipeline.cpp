#include "GpuShaderPipeline.h"
#include "../LutImporter.h"
#include "../FractalNoise.h"
#include "../TransitionPath.h"
#include <QPainter>
#include "../RotoApply.h"
#include "../VideoEffect.h"
#include "../VideoEffectKeyers.h"
#include "../VideoEffectTables.h"

#include <QCache>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QMutex>
#include <QSettings>
#include <QMutexLocker>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <new>
#include <string>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi.h>
#include <windows.h>
#include <wrl/client.h>
using Microsoft::WRL::ComPtr;
#endif

namespace gpupipe {

bool supportsGpuTransition(TransitionType type)
{
#ifdef Q_OS_WIN
    return supportsEdgeParams(type) || type == TransitionType::CrossDissolve
        || type == TransitionType::FadeIn || type == TransitionType::FadeOut;
#else
    Q_UNUSED(type);
    return false;
#endif
}

namespace {
enum SingleEffect { Spin = 0, Zoom = 1, Sharpen = 2, Vignette = 3, BoxBlur = 4, Mosaic = 5, Split = 6, Edges = 7, Lens = 8, Carry = 9,
                    Directional, Relief, Wave, Ripple, Chroma = 14, Luma, Color, Bulge, Twirl, Vibrance,
                    ToneLut = 20, HueSat, Mono, SepiaTone, Gray, Negative, Cutoff, TintTone,
                    Mixer = 28, ThreeTone, Photo, Solar, Broadcast, Leave, Scan, Dots, Reflect, FlipAxes,
                    SolidFill, Ramp, Log709 = 40, GatherIndices, Tile, RowWave = 43,
                    DiskRipple, Sphere, Fish, Pinch, AddNoise = 48, Glitch, Grain, Fractal, Displace };
}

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
    uint32_t gradeFlags; // bit 0: LUT enabled, bit 1: timeline byte quantization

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
    uint gradeFlags;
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

    // Fused timeline LGG truncates to bytes before LUT sampling, just
    // like applyColorCorrection. Keep the legacy float grade path intact.
    if ((gradeFlags & 2u) != 0)
        rgb = floor(saturate(rgb) * 255.0 + 0.0001) / 255.0;
    if ((gradeFlags & 1u) != 0 && lutIntensity > 0.0 && lutGridSize >= 2.0) {
        float scale = (lutGridSize - 1.0) / lutGridSize;
        float offset = 0.5 / lutGridSize;
        float3 uvw = saturate(rgb) * scale + offset;
        float3 lutRgb = lutTex.SampleLevel(lutSampler, uvw, 0).rgb;
        if ((gradeFlags & 2u) != 0) {
            // LutImporter quantizes both the mapped color and intensity mix.
            float3 mapped = floor(saturate(lutRgb) * 255.0);
            rgb = floor(lerp(round(rgb * 255.0), mapped, saturate(lutIntensity))) / 255.0;
        } else {
            rgb = lerp(rgb, lutRgb, saturate(lutIntensity));
        }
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

// Single-effect passes. Spin uses the angle addition formula
// so the rotation coefficients are shared by all pixels (no atan2(0,0)).
struct alignas(16) SingleEffectCB {
    int width, height, effect, steps;
    float amount, radius, invFalloff;
    int horizontal;
    float k1, k2, scale, edgeAlpha;
    float cx, cy, dx, dy;
    float lensCenter[4], lensLinear[4], lensQuartic[4];
    float keyRgb[3], softness;
    float keyBounds[4];
    unsigned lumaTies[2][8];
    int rotation[101][4]; // cos/sin, split into high and low 15-bit limbs
    int residual[101][4]; // extra limb for chains without a CPU tie repair
    int toneLut[64][4];
};
static_assert(sizeof(SingleEffectCB) == 279 * 16);

constexpr const char *kEffectCommonHlsl = R"(
cbuffer SingleEffectCB : register(b0) {
    int2 sizePx;
    int fxKind;
    int steps;
    float amount;
    float radius;
    float invFalloff;
    int horizontal;
    float k1, k2, scale, edgeAlpha;
    float2 centerPx, splitOffset;
    float4 lensCenter, lensLinear, lensQuartic;
    float3 keyRgb;
    float softness;
    float4 keyBounds;
    uint4 lumaTies[4];
    int4 rotation[101];
    int4 rotationResidual[101];
    int4 toneLut[64];
};
Texture2D<float4> src : register(t0);
Texture2D<float4> zoomIndex : register(t1);
RWTexture2D<float4> dst : register(u0);

// Lens uses normalized samples. WarpDistortion truncates interpolated bytes.
float4 readRgba(int2 p, bool bytes) {
    return bytes ? round(src[p]*255) : src[p];
}
float4 bilinearRgba(float2 pos, bool bytes) {
    pos = clamp(pos, float2(0,0), float2(sizePx-1));
    int2 lo = int2(floor(pos)), hi = min(lo+1,sizePx-1);
    float2 f = pos-float2(lo);
    float4 a = lerp(readRgba(lo,bytes),readRgba(int2(hi.x,lo.y),bytes),f.x);
    float4 b = lerp(readRgba(int2(lo.x,hi.y),bytes),readRgba(hi,bytes),f.x);
    return lerp(a,b,f.y);
}

float sampleLuma(int2 p) {
    return dot(src[clamp(p, int2(0,0), sizePx - 1)].rgb, float3(0.2126, 0.7152, 0.0722));
}

// At the frame boundary a subpixel error can replace a sample with the
// edge fill. Use high/low float pairs there, including on devices without FP64.
// precise prevents reassociation of the rounding residuals.
float2 pairAdd(float2 a, float2 b) {
    precise float sum = a.x + b.x;
    precise float v = sum - a.x;
    precise float err = (a.x - (sum - v)) + (b.x - v) + (a.y + b.y);
    precise float hi = sum + err;
    precise float lo = (sum - hi) + err;
    return float2(hi, lo);
}

float2 pairMul(float2 a, float2 b) {
    precise float2 ab = float2(a.x, b.x);
    precise float2 split = ab * 4097.0;
    precise float2 high = split - (split - ab);
    precise float2 low = ab - high;
    precise float prod = a.x * b.x;
    precise float err = ((high.x * high.y - prod) + high.x * low.y + low.x * high.y)
                      + low.x * low.y + (a.x * b.y + a.y * b.x);
    precise float hi = prod + err;
    precise float lo = (prod - hi) + err;
    return float2(hi, lo);
}

// The low byte stores a signed displacement biased by 100. At an
// almost-half tie, adding a large pixel index can round up to exactly .5.
int displaced(int p, int code) {
    return p + (code & 255) - 100 + (p >= (code >> 8) ? 1 : 0);
}

// WaveWarp offsets and Ripple center-axis coordinates, four per register.
cbuffer WarpCB : register(b1) {
    int4 warpTable[2048];
};
int warpValue(int i) {
    return warpTable[i >> 2][i & 3];
}
// Reduce the angle in high/low precision before evaluating sine. Even a
// small phase error at 4K can select a completely different nearest texel.
float2 rippleSine(float2 angle) {
    float2 pi = float2(3.141592653589793, -8.742277657347586e-8);
    float turns = round(angle.x / pi.x);
    float2 x = pairAdd(angle, pairMul(pi, float2(-turns,0)));
    if ((int(turns) & 1) != 0) x = -x;
    float2 xx = pairMul(x,x);
    // sin(x) on [-pi/2, pi/2], retaining residuals near half-pixel ties.
    float2 f = float2(1.0/355687428096000.0,0);
    f = pairAdd(float2(-1.0/1307674368000.0,0), pairMul(xx,f));
    f = pairAdd(float2(1.0/6227020800.0,0), pairMul(xx,f));
    f = pairAdd(float2(-1.0/39916800.0,-4.41762318e-16), pairMul(xx,f));
    f = pairAdd(float2(1.0/362880.0,3.79357139e-14), pairMul(xx,f));
    f = pairAdd(float2(-1.0/5040.0, 2.72559682e-12), pairMul(xx,f));
    f = pairAdd(float2(1.0/120.0, -4.34617201e-10), pairMul(xx,f));
    f = pairAdd(float2(-1.0/6.0, 4.96705373e-9), pairMul(xx,f));
    return pairMul(x, pairAdd(float2(1,0), pairMul(xx,f)));
}
int nearestOffset(float2 d) {
    float base = floor(d.x);
    return int(base) + (d.x - base == 0.5 ? (d.y >= 0 ? 1 : 0) : (d.x - base > 0.5 ? 1 : 0));
}
float2 radialDistance(float2 v) {
    int2 twice = int2(v * 2);
    int squared = twice.x*twice.x + twice.y*twice.y;
    float hi = float(squared);
    float2 d2 = float2(hi, float(squared - int(hi))) * 0.25;
    float d = sqrt(d2.x);
    float2 remainder = pairAdd(d2, -pairMul(float2(d,0), float2(d,0)));
    return pairAdd(float2(d,0), float2(remainder.x / (2*d),0));
}
)";

constexpr const char *kDirectionalBlurHlsl = R"(
[numthreads(16,16,1)]
void main(uint3 id : SV_DispatchThreadID) {
    int2 p = int2(id.xy);
    if (any(p >= sizePx)) return;
    uint4 sums = 0;
    [loop] for (int i = -steps; i <= steps; ++i) {
        int4 offsets = rotation[abs(i)];
        int2 d = i < 0 ? offsets.xy : offsets.zw;
        int2 q = int2(displaced(p.x, d.x), displaced(p.y, d.y));
        uint4 rgba = uint4(round(src[clamp(q, int2(0,0), sizePx-1)] * 255));
        sums += uint4(rgba.rgb * rgba.a, rgba.a);
    }
    uint count = uint(2 * steps + 1);
    uint4 result = 0;
    if (sums.a > 0) {
        result.rgb = (sums.rgb + sums.a / 2u) / sums.a;
        result.a = (sums.a + count / 2u) / count;
    }
    dst[p] = float4(result) / 255;
}
)";

constexpr const char *kEmbossHlsl = R"(
[numthreads(16,16,1)]
void main(uint3 id : SV_DispatchThreadID) {
    int2 p = int2(id.xy);
    if (any(p >= sizePx)) return;
    int2 d = int2(splitOffset);
    float relief = saturate(128.0/255 + (sampleLuma(p+d) - sampleLuma(p-d)) * amount);
    float4 c = src[p];
    dst[p] = float4(lerp(c.rgb, relief.xxx, saturate(amount)), c.a);
}
)";

constexpr const char *kWaveWarpHlsl = R"(
[numthreads(16,16,1)]
void main(uint3 id : SV_DispatchThreadID) {
    int2 p = int2(id.xy);
    if (any(p >= sizePx)) return;
    int2 q = int2(displaced(p.x, warpValue(p.y)), displaced(p.y, warpValue(p.x)));
    dst[p] = src[clamp(q, int2(0,0), sizePx-1)];
}
)";

constexpr const char *kRippleHlsl = R"(
[numthreads(16,16,1)]
void main(uint3 id : SV_DispatchThreadID) {
    int2 p = int2(id.xy);
    if (any(p >= sizePx)) return;
    float2 v = float2(p) - centerPx;
    // Odd dimensions can have exact half ties all along a center axis.
    if (v.y == 0) { dst[p] = src[int2(warpValue(p.x) & 65535, p.y)]; return; }
    if (v.x == 0) { dst[p] = src[int2(p.x, warpValue(p.y) >> 16)]; return; }
    float2 dist = radialDistance(v);
    float2 angle = pairAdd(pairMul(dist,lensLinear.xy),lensLinear.zw);
    float2 shift = pairMul(rippleSine(angle),lensQuartic.xy);
    float ratio = shift.x / dist.x;
    float2 remainder = pairAdd(shift, -pairMul(dist, float2(ratio,0)));
    float2 factor = pairAdd(float2(ratio,0), float2(remainder.x / dist.x,0));
    int2 q = p + int2(nearestOffset(pairMul(float2(v.x,0),factor)), nearestOffset(pairMul(float2(v.y,0),factor)));
    dst[p] = src[clamp(q, int2(0,0), sizePx-1)];
}
)";

constexpr const char *kKeyHlsl = R"(
[numthreads(16,16,1)]
void main(uint3 id : SV_DispatchThreadID) {
    int2 p = int2(id.xy);
    if (any(p >= sizePx)) return;
    float4 c = src[p];
    float3 rgb = round(c.rgb * 255);
    float delta;
    if (fxKind == 15) { // LumaKey, in units of 1/(255*10000)
        float y = dot(rgb, float3(2126,7152,722));
        delta = max(amount - y, y - radius);
        if (softness == 0 && delta == 0) {
            uint r = uint(rgb.r);
            uint word = (y == amount ? 0 : 2) + (r >> 7);
            if (lumaTies[word][(r >> 5) & 3] & (1u << (r & 31))) c.a = 0;
            dst[p] = c;
            return;
        }
    } else {
        float3 diff = rgb - keyRgb;
        float d2 = dot(diff,diff);
        if (fxKind == 14) {
            // ChromaKey uses byte distances and replaces alpha only inside
            // the soft band. At its upper endpoint the source alpha survives.
            if (d2 < keyBounds.x) c.a = 0;
            else if (d2 < keyBounds.y)
                c.a = floor(saturate((sqrt(d2) - amount) / softness) * 255) / 255;
            dst[p] = c;
            return;
        }
        delta = sqrt(d2 / 195075.0) - amount;
    }
    float mask = delta <= 0 ? 0 : (softness > 0 ? saturate(delta / softness) : 1);
    c.a = floor(round(c.a * 255) * mask + 0.5) / 255;
    dst[p] = c;
}
)";

constexpr const char *kTransitionHlsl = R"(
Texture2D<float4> coverage : register(t2);

// Inputs are premultiplied, with transparent padding outside the scaled
// images. Default transitions paint two layers over an opaque black canvas.
[numthreads(16,16,1)]
void main(uint3 id : SV_DispatchThreadID) {
    int2 p = int2(id.xy);
    if (any(p >= sizePx)) return;
    float4 a = src[p], b = zoomIndex[p];
    float3 color;
    if (fxKind == 0) {
        color = a.rgb * amount * (1-b.a*radius) + b.rgb * radius;
    } else if (fxKind == 1 || fxKind == 2) {
        bool show = fxKind == 1 ? all(p >= keyBounds.xy) && all(p < keyBounds.zw)
                                : coverage[p].r > 0;
        color = show ? b.rgb + a.rgb*(1-b.a) : a.rgb;
    } else {
        float2 pos = float2(p)+0.5;
        float2 delta = pos-centerPx;
        float d;
        if (fxKind == 3) d = amount - dot(pos,splitOffset);
        else if (fxKind == 4) d = amount - dot(abs(delta),splitOffset);
        else if (fxKind == 5) d = amount - length(delta);
        else if (fxKind == 6) d = min(keyBounds.x-abs(delta.x),keyBounds.y-abs(delta.y));
        else {
            float angle = atan2(delta.x*splitOffset.x,-delta.y);
            if (angle < 0) angle += 6.28318530718;
            float sweep = amount-angle;
            float r = length(delta);
            d = sweep*r;
            // Near the ray, subtracting two absolute angles loses precision
            // at 4K. Project onto its normal and recover r*asin(projection/r).
            if (abs(sweep) < 0.1) {
                float proj = dot(float2(delta.x*splitOffset.x,delta.y),keyBounds.xy);
                float t = proj/r;
                d = proj*(1+t*t*(1.0/6+t*t*(3.0/40+t*t*(5.0/112))));
            }
        }
        d *= invFalloff;
        float u = softness > 0 ? saturate((d+softness)/(2*softness)) : (d >= 0 ? 1 : 0);
        color = abs(d) < radius ? keyRgb : lerp(a.rgb,b.rgb,u*u*(3-2*u));
    }
    dst[p] = float4(color,1);
}
)";

constexpr const char *kToneHlsl = R"(
float lookupByte(int i) { return toneLut[i >> 2][i & 3]; }

// QColor rounds HSV hue to hundredths of a degree. Near either
// tolerance boundary the host has classified the possible RGB ties.
bool keepHue(float3 rgb, int hi) {
    int lo = int(min(rgb.r,min(rgb.g,rgb.b)));
    int span = hi-lo;
    if (!span) return true;
    float h = hi == rgb.r ? (rgb.g-rgb.b)/span :
              hi == rgb.g ? (rgb.b-rgb.r)/span+2 : (rgb.r-rgb.g)/span+4;
    float delta = h*60-radius;
    delta -= 360*floor((delta+180)/360);
    if (abs(abs(delta)-invFalloff) < 0.01) {
        int edge = delta < 0 ? 0 : 1;
        int word = warpValue((edge*256+span)*8+(lo >> 5));
        return (uint(word) & (1u << (lo & 31))) != 0;
    }
    return abs(delta) <= invFalloff;
}

// Keep the rotation residual through the binary dot test. Subtracting
// large cell coordinates in float alone moves edges at UHD resolutions.
float2 cellOffset(float a, float b) {
    float2 u = pairAdd(pairMul(float2(a,0),lensLinear.xy),
                       pairMul(float2(b,0),lensLinear.zw));
    float cell = (floor(u.x/steps)+0.5)*steps;
    float2 d = pairAdd(u,float2(-cell,0));
    if (d.x > steps*0.5 || (d.x == steps*0.5 && d.y > 0))
        d = pairAdd(d,float2(-steps,0));
    if (d.x < -steps*0.5 || (d.x == -steps*0.5 && d.y < 0))
        d = pairAdd(d,float2(steps,0));
    return d;
}

float halftoneByte(float2 pos, float y, int red) {
    float2 dx = cellOffset(pos.x,pos.y);
    float2 dy = cellOffset(pos.y,-pos.x);
    float2 dist2 = pairAdd(pairMul(dx,dx),pairMul(dy,dy));
    float2 diff = pairAdd(pairMul(dist2,float2(5100000,0)),
                          pairMul(float2(y-2550000,0),float2(steps*steps,0)));
    if (horizontal && diff.x == 0) {
        int2 a = int2(abs(float2(dx.x,dy.x))*2);
        int i = max(a.x,a.y)*31+min(a.x,a.y);
        uint word = uint(warpValue(i*8+(red >> 5)));
        return (word & (1u << (red & 31))) != 0 ? 255 : 0;
    }
    return diff.x <= 0 ? 0 : 255;
}

float3 adjustHsl(float3 rgb) {
    float hi = max(rgb.r, max(rgb.g, rgb.b));
    float lo = min(rgb.r, min(rgb.g, rgb.b));
    float span = hi - lo;
    float l = (hi + lo) / 510;
    float h = 0, s = 0;
    if (span > 0) {
        h = hi == rgb.r ? (rgb.g-rgb.b)/span :
            hi == rgb.g ? (rgb.b-rgb.r)/span+2 : (rgb.r-rgb.g)/span+4;
        s = span / min(hi+lo, 510-hi-lo);
    }
    h = frac(h/6 + amount);
    s = saturate(s * radius);
    l = saturate(l + invFalloff);
    float3 ramp = saturate(abs(frac(h + float3(0,2.0/3,1.0/3))*6 - 3) - 1);
    return (l + (ramp-0.5)*(1-abs(2*l-1))*s)*255;
}

[numthreads(16,16,1)]
void main(uint3 id : SV_DispatchThreadID) {
    int2 p = int2(id.xy);
    if (any(p >= sizePx)) return;
    if (fxKind == 36 || fxKind == 37) {
        int2 q = sizePx-1-p;
        bool mx = fxKind == 37 ? steps != 1 :
            (steps == 0 && p.x >= sizePx.x/2) || (steps == 1 && p.x < sizePx.x/2);
        bool my = fxKind == 37 ? steps != 0 :
            (steps == 2 && p.y >= sizePx.y/2) || (steps == 3 && p.y < sizePx.y/2);
        dst[p] = src[int2(mx ? q.x : p.x,my ? q.y : p.y)];
        return;
    }
    float4 c = src[p];
    float3 rgb = round(c.rgb*255);
    float y = dot(rgb, float3(2126,7152,722));
    float3 v;
    if (fxKind == 20)
        v = float3(lookupByte(int(rgb.r)), lookupByte(int(rgb.g)), lookupByte(int(rgb.b)));
    else if (fxKind == 21) v = adjustHsl(rgb);
    else if (fxKind == 22) v = dot(rgb,keyRgb);
    else if (fxKind == 23) {
        float3 sepia = float3(dot(rgb,float3(393,769,189)), dot(rgb,float3(349,686,168)),
                              dot(rgb,float3(272,534,131)));
        v = lerp(rgb,min(255,floor(sepia/1000)),amount);
    } else if (fxKind == 24) v = floor(y/10000);
    else if (fxKind == 25) v = 255-rgb;
    else if (fxKind == 26 || fxKind == 31) {
        uint r = uint(rgb.r);
        bool tie = (lumaTies[r >> 7][(r >> 5) & 3] & (1u << (r & 31))) != 0;
        bool above = y > amount || (y == amount && tie);
        if (fxKind == 31) v = above ? 255-rgb : rgb;
        else v = above ? 255 : 0;
    } else if (fxKind == 27) v = lerp(rgb,keyRgb*(y/2550000),amount);
    else if (fxKind == 28) v = rgb*keyRgb;
    else if (fxKind == 29) {
        float l = y/2550000;
        float3 tone = l <= 0.5 ? lerp(keyRgb,128,smoothstep(0,0.5,l)) :
                                  128+127*smoothstep(0.5,1,l);
        v = lerp(rgb,tone,amount);
    } else if (fxKind == 30) {
        float lum = y/10000;
        float filterLum = dot(keyRgb,float3(0.2126,0.7152,0.0722));
        float3 filtered = filterLum > 0 ? min(255,keyRgb*(lum/filterLum)) : lum;
        v = lerp(rgb,filtered,amount);
        v += lum-dot(floor(v+0.5),float3(0.2126,0.7152,0.0722));
    } else if (fxKind == 32) {
        float lum = y/10000;
        float legal = clamp(lum,16,235);
        float2 limit = amount*float2(1.5748,1.8556);
        v.rb = legal+clamp(rgb.rb-lum,-limit,limit);
        v.g = (legal-0.2126*v.r-0.0722*v.b)/0.7152;
    } else if (fxKind == 33) {
        int hi = int(max(rgb.r,max(rgb.g,rgb.b)));
        // Reducing HSV saturation moves each channel towards V.
        v = keepHue(rgb,hi) ? rgb : lerp(rgb,float(hi),amount);
    } else if (fxKind == 34) {
        int stripe = p.x%3;
        float3 mask = float3(stripe == 0 ? 1 : -1, stripe == 1 ? 1 : -1, stripe == 2 ? 1 : -1);
        v = rgb*(p.y%steps == 0 ? 1-amount : 1)*(1+mask*(amount*0.08));
    } else if (fxKind == 35) v = halftoneByte(p-centerPx,y,int(rgb.r));
    else {
        float blend = amount;
        if (fxKind == 39)
            blend *= steps == 1 ? saturate(1-length(p-centerPx)*invFalloff) :
                                  saturate((dot(float2(p),splitOffset)-radius)*invFalloff);
        v = lerp(rgb,keyRgb,blend);
    }
    dst[p] = float4(floor(v+0.5)/255, fxKind >= 23 && fxKind <= 25 ? 1 : c.a);
}
)";

constexpr const char *kVibranceHlsl = R"(
[numthreads(16,16,1)]
void main(uint3 id : SV_DispatchThreadID) {
    int2 p = int2(id.xy);
    if (any(p >= sizePx)) return;
    float4 c = src[p];
    int3 rgb = int3(round(c.rgb * 255));
    int span = max(rgb.r,max(rgb.g,rgb.b)) - min(rgb.r,min(rgb.g,rgb.b));
    float sat = span / 255.0;
    // Only red-dominant hues can be skin. Compare 60*(G-B)/span
    // against 15 and 55 degrees without dividing by a possibly zero span.
    int hue12 = 12 * (rgb.g - rgb.b);
    bool skin = rgb.r > rgb.g && sat > 0.08 && sat < 0.75
             && hue12 >= 3*span && hue12 <= 11*span;
    if (amount > 0 && skin && (hue12 == 3*span || hue12 == 11*span)) {
        int bit = hue12 == 3*span ? span/4 : 48 + span/12;
        skin = (warpValue(2*rgb.b + bit/32) & (1 << (bit%32))) != 0;
    }
    float boost = amount > 0 ? amount*(1-sat)*1.25*(skin ? 0.45 : 1)
                             : amount*(0.6 + 0.4*(1-sat));
    float lum = dot(float3(rgb), float3(0.2126,0.7152,0.0722));
    dst[p] = float4(floor(lum + (float3(rgb)-lum)*(1+boost) + 0.5)/255, c.a);
}
)";

constexpr const char *kRadialWarpHlsl = R"(
[numthreads(16,16,1)]
void main(uint3 id : SV_DispatchThreadID) {
    int2 p = int2(id.xy);
    if (any(p >= sizePx)) return;
    float2 v = float2(p) - centerPx;
    float d = length(v);
    if (d == 0 || d > radius) { dst[p] = src[p]; return; }
    float2 t = pairAdd(float2(1,0), -pairMul(radialDistance(v),lensLinear.xy));
    float2 t2 = pairMul(t,t);
    float2 dx, dy;
    if (fxKind == 17) {
        float2 shift = pairMul(t2,lensLinear.zw);
        dx = pairMul(float2(v.x,0),shift);
        dy = pairMul(float2(v.y,0),shift);
    } else {
        float2 falloff = pairMul(t2,pairAdd(float2(3,0),-2*t));
        float2 a = pairMul(lensLinear.zw,falloff);
        float2 s = rippleSine(a);
        float2 c = pairAdd(rippleSine(pairAdd(a,float2(1.57079632679,-4.37113883e-8))),float2(-1,0));
        dx = pairAdd(pairMul(float2(v.x,0),c),-pairMul(float2(v.y,0),s));
        dy = pairAdd(pairMul(float2(v.x,0),s), pairMul(float2(v.y,0),c));
    }
    int2 q = p + int2(nearestOffset(dx),nearestOffset(dy));
    dst[p] = src[clamp(q, int2(0,0), sizePx-1)];
}
)";

constexpr const char *kNoiseHlsl = R"(
uint grainHash(uint v) {
    v ^= v >> 16;
    v *= 0x7feb352du;
    v ^= v >> 15;
    v *= 0x846ca68bu;
    return v ^ (v >> 16);
}
float signedNoise(uint v) {
    return (int(v & 65535u) - 32768) / 32768.0;
}
[numthreads(16,16,1)]
void main(uint3 id : SV_DispatchThreadID) {
    int2 p = int2(id.xy);
    if (any(p >= sizePx)) return;
    if (fxKind == 48) {
        uint base = id.x * 0x9e3779b9u ^ id.y * 0x85ebca6bu;
        uint3 rgb = uint3(readRgba(p,true).rgb);
        uint3 n = uint3(grainHash(base ^ rgb.r), grainHash(base ^ (256u + rgb.g)),
                        grainHash(base ^ (512u + rgb.b)));
        dst[p] = float4((int3(rgb) + int3(n % uint(2*steps+1)) - steps) / 255.0, 1);
    } else if (fxKind == 49) {
        uint hash = grainHash((id.y / uint(steps)) * 0x45d9f3bu ^ lumaTies[0].x * 0x9e3779b9u);
        int x = p.x + int(hash % uint(2*horizontal+1)) - horizontal;
        float4 c = src[int2(clamp(x,0,sizePx.x-1),p.y)];
        c.r = src[int2(clamp(x+int(radius),0,sizePx.x-1),p.y)].r;
        c.b = src[int2(clamp(x-int(radius),0,sizePx.x-1),p.y)].b;
        dst[p] = c;
    } else {
        uint2 cell = id.xy / uint(steps);
        uint seed = grainHash(lumaTies[0].x ^ (cell.x * 0x9e3779b9u) ^ (cell.y * 0x85ebca6bu));
        float3 chroma = float3(signedNoise(grainHash(seed ^ 0xa511e9b3u)),
                               signedNoise(grainHash(seed ^ 0x63d83595u)),
                               signedNoise(grainHash(seed ^ 0xc2b2ae35u)));
        float4 pixel = readRgba(p,true);
        pixel.rgb = floor(pixel.rgb + amount*64*lerp(signedNoise(seed).xxx,chroma,radius) + 0.5);
        dst[p] = pixel / 255;
    }
}
)";

// A one-byte map error can select a different source pixel. Keep the
// Perlin fade, interpolation and luminance truncation in double precision.
constexpr const char *kFractalHlsl = R"(
double tableDouble(int i) {
    return asdouble(asuint(warpValue(i*2)), asuint(warpValue(i*2+1)));
}
int perm(int i) {
    i &= 255;
    return toneLut[i >> 2][i & 3];
}
double gradient(int i, double3 d) {
    int g = perm(i) % 12;
    double a = g < 8 ? d.x : d.y;
    double b = g < 4 ? d.y : d.z;
    return ((g & 1) ? -a : a) + ((g & 2) ? -b : b);
}
double blendD(double a, double b, double t) {
    return a + t * (b-a);
}
// SM5 floor is float-only. Correct a float rounded up to the next integer.
int floorPositive(double v) {
    int i = int(float(v));
    return i - (double(float(i)) > v ? 1 : 0);
}
int roundClamped(double v) {
    if (v <= 0.0) return 0;
    int i = floorPositive(v);
    return i + (v - double(float(i)) >= 0.5 ? 1 : 0);
}
double perlin(double3 pos) {
    int3 ijk = int3(floorPositive(pos.x),floorPositive(pos.y),floorPositive(pos.z));
    double3 d = pos - double3(float3(ijk));
    double3 f = d*d*d*(d*(d*6.0-15.0)+10.0);
    int a = perm(ijk.x) + ijk.y, b = perm(ijk.x+1) + ijk.y;
    int aa = perm(a)+ijk.z, ba = perm(b)+ijk.z;
    int ab = perm(a+1)+ijk.z, bb = perm(b+1)+ijk.z;
    double nearY = blendD(
        blendD(gradient(aa,d), gradient(ba,d-double3(1,0,0)), f.x),
        blendD(gradient(ab,d-double3(0,1,0)), gradient(bb,d-double3(1,1,0)), f.x), f.y);
    double farY = blendD(
        blendD(gradient(aa+1,d-double3(0,0,1)), gradient(ba+1,d-double3(1,0,1)), f.x),
        blendD(gradient(ab+1,d-double3(0,1,1)), gradient(bb+1,d-double3(1,1,1)), f.x), f.y);
    return blendD(nearY,farY,f.z);
}
int fractalByte(int2 p) {
    double3 pos = double3(float(p.x)*tableDouble(0),float(p.y)*tableDouble(1),tableDouble(2));
    precise double value = 0.0;
    double amp = 1.0;
    [loop] for (int i=0; i<steps; ++i) {
        value += amp * perlin(pos);
        amp *= 0.5;
        pos *= 2.0;
    }
    precise double gray = value * tableDouble(3) * 255.0;
    return min(255,roundClamped(gray));
}
[numthreads(16,16,1)]
void main(uint3 id : SV_DispatchThreadID) {
    int2 p = int2(id.xy);
    if (any(p >= sizePx)) return;
    int m;
    if (horizontal == 1) {
        float3 rgb = readRgba(p,true).rgb;
        precise double lum = tableDouble(4)*rgb.r + tableDouble(5)*rgb.g + tableDouble(6)*rgb.b;
        m = floorPositive(lum);
    } else {
        m = fractalByte(p);
    }
    if (fxKind == 51) {
        dst[p] = float4(float(m).xxx / 255.0,1);
    } else {
        precise double x = float(p.x) + tableDouble(8+2*m);
        precise double y = float(p.y) + tableDouble(9+2*m);
        int2 q = int2(roundClamped(x),roundClamped(y));
        dst[p] = src[min(q,sizePx-1)];
    }
}
)";

constexpr const char *kMappedEffectHlsl = R"(
float decoded(int i) { return asfloat(toneLut[i >> 2][i & 3]); }

float encodeLog(float v) {
    v = saturate(v);
    if (steps == 0) return pow(v,1.0/2.4);
    if (steps == 1) return v;
    return v < 0.018 ? 4.5*v : 1.099*pow(v,0.45)-0.099;
}

[numthreads(16,16,1)]
void main(uint3 id : SV_DispatchThreadID) {
    int2 p = int2(id.xy);
    if (any(p >= sizePx)) return;
    if (fxKind == 40) {
        float4 c = src[p];
        int3 i = int3(round(c.rgb*255));
        float3 v = float3(decoded(i.r),decoded(i.g),decoded(i.b));
        precise float3 rgb = lensCenter.xyz*v.r + lensLinear.xyz*v.g + lensQuartic.xyz*v.b;
        dst[p] = float4(floor(float3(encodeLog(rgb.r),encodeLog(rgb.g),encodeLog(rgb.b))*255+0.5)/255,c.a);
    } else if (fxKind == 41) {
        int4 bytes = int4(round(zoomIndex[p]*255));
        dst[p] = src[bytes.xz + bytes.yw*256];
    } else {
        int2 scaled = p*int2(steps,horizontal);
        int2 local = scaled % sizePx;
        if (amount != 0) {
            int2 segment = scaled / sizePx;
            if (segment.x & 1) local.x = sizePx.x-1-local.x;
            if (segment.y & 1) local.y = sizePx.y-1-local.y;
        }
        dst[p] = src[local];
    }
}
)";

constexpr const char *kWarpDistortionHlsl = R"(
// asin(r) = pi/2 - 4 atan(t), t <= tan(pi/8). Keep the small
// 1-r term accurate at the rim where the derivative is unbounded.
float sphereRatio(float2 d) {
    float u = max(0,pairAdd(lensCenter.xy,-d).x / radius);
    float z = sqrt(u/(2-u));
    float t = z/(1+sqrt(1+z*z));
    float a = 1.0/19;
    [unroll] for (int n=17; n>=1; n-=2) a = 1.0/n - t*t*a;
    return 1 - (8.0/3.141592653589793)*t*a;
}

// Qt's transpose round-trips straight bytes through premultiplied RGBA64.
// At alpha 1 this loses one code in two ranges. Higher alphas round-trip
// exactly. Apply once per transpose, on either side of interpolation.
float4 waveTranspose(float4 rgba, bool rounded) {
    if (rgba.a == 0) return 0;
    if (rounded && rgba.a == 1) {
        float3 c = rgba.rgb;
        rgba.rgb -= step(65, c) - step(128, c) + step(192, c);
    }
    return rgba;
}

[numthreads(16,16,1)]
void main(uint3 id : SV_DispatchThreadID) {
    int2 p = int2(id.xy);
    if (any(p >= sizePx)) return;
    float2 pos;
    if (fxKind == 43) {
        // Integer interval is classified in double on the host. In particular
        // a tiny positive sine at pi still places pixel zero outside.
        int code = warpValue(p.y);
        int first = (code >> 22)-100;
        if (p.x < first || p.x >= sizePx.x+first) { dst[p] = 0; return; }
        // Keep the fraction separate from x so a 4K coordinate does not
        // round it to the next texel.
        int2 q = int2(p.x-first,p.y);
        float4 a = readRgba(q,true);
        float4 b = readRgba(min(q+int2(1,0),sizePx-1),true);
        float f = (code & 4194303)/4194304.0;
        // Qt processes the transposed RGBA8888 scanline in groups of four.
        // Its scalar tail preserves alpha-1 RGB. The return ARGB32 transpose
        // uses the same rounding for every pixel.
        bool packed = p.y < (sizePx.y & ~3);
        float4 rgba = floor(lerp(waveTranspose(a, packed), waveTranspose(b, packed), f));
        dst[p] = waveTranspose(rgba, true)/255;
        return;
    } else {
        float2 v = float2(p)-centerPx;
        int2 twice = int2(v*2);
        int d2 = twice.x*twice.x+twice.y*twice.y;
        if (d2 == 0 || d2 >= steps) { dst[p] = src[p]; return; }
        float2 d = radialDistance(v);
        if (fxKind == 44) {
            float offset = amount*rippleSine(pairMul(d,lensLinear.xy)).x;
            pos = float2(p) + v*(offset/d.x);
        } else {
            float r = d.x/radius;
            float mapped = fxKind == 45 ? lerp(r,sphereRatio(d),amount) : pow(r,amount);
            pos = centerPx + v*(mapped*radius/d.x);
        }
    }
    dst[p] = floor(bilinearRgba(pos,true))/255;
}
)";

constexpr const char *kSingleEffectHlsl = R"(
bool lensOutside(int2 p) {
    float2 x = pairAdd(float2(p.x, 0), -lensCenter.xy);
    float2 y = pairAdd(float2(p.y, 0), -lensCenter.zw);
    float2 d = pairAdd(pairMul(x, x), pairMul(y, y));
    float2 gain = pairAdd(lensLinear.xy, pairMul(d, pairAdd(lensLinear.zw, pairMul(d, lensQuartic.xy))));
    float2 sx = pairAdd(float2(p.x, 0), pairMul(x, gain));
    float2 sy = pairAdd(float2(p.y, 0), pairMul(y, gain));
    return sx.x < 0 || sy.x < 0 || pairAdd(sx, float2(1 - sizePx.x, 0)).x > 0
                              || pairAdd(sy, float2(1 - sizePx.y, 0)).x > 0;
}

int2 rotateVector(int2 v, int2 cs) {
    return v * cs.x + int2(-v.y, v.x) * cs.y;
}

[numthreads(16,16,1)]
void main(uint3 id : SV_DispatchThreadID) {
    int2 p = int2(id.xy);
    if (any(p >= sizePx)) return;
    // steps holds the integer radius or block size for these two effects.
    if (fxKind == 4) {
        int2 axis = horizontal != 0 ? int2(1, 0) : int2(0, 1);
        uint3 sum = 0;
        [loop] for (int k = -steps; k <= steps; ++k) {
            int2 q = clamp(p + k * axis, int2(0, 0), sizePx - 1);
            sum += uint3(round(src[q].rgb * 255.0));
        }
        uint3 avg = sum / uint(2 * steps + 1);
        dst[p] = float4(float3(avg) / 255.0, 1.0);
        return;
    }
    if (fxKind == 5) {
        // One thread owns one block, including partial blocks at the edges.
        int2 lo = p * steps;
        if (any(lo >= sizePx)) return;
        int2 hi = min(lo + steps, sizePx);
        uint3 sum = 0;
        [loop] for (int y = lo.y; y < hi.y; ++y) {
            [loop] for (int x = lo.x; x < hi.x; ++x)
                sum += uint3(round(src[int2(x, y)].rgb * 255.0));
        }
        uint3 avg = sum / uint((hi.x - lo.x) * (hi.y - lo.y));
        float4 color = float4(float3(avg) / 255.0, 1.0);
        [loop] for (int by = lo.y; by < hi.y; ++by) {
            [loop] for (int bx = lo.x; bx < hi.x; ++bx)
                dst[int2(bx, by)] = color;
        }
        return;
    }
    float4 original = src[p];
    if (fxKind == 6) {
        int2 delta = int2(splitOffset);
        dst[p] = float4(src[clamp(p + delta, int2(0,0), sizePx - 1)].r, original.g,
                        src[clamp(p - delta, int2(0,0), sizePx - 1)].b, original.a);
        return;
    }
    if (fxKind == 7) {
        float tl = sampleLuma(p + int2(-1,-1)), tr = sampleLuma(p + int2(1,-1));
        float bl = sampleLuma(p + int2(-1, 1)), br = sampleLuma(p + int2(1, 1));
        float gx = tr - tl + br - bl + 2 * (sampleLuma(p + int2(1,0)) - sampleLuma(p - int2(1,0)));
        float gy = bl - tl + br - tr + 2 * (sampleLuma(p + int2(0,1)) - sampleLuma(p - int2(0,1)));
        float edge = saturate(length(float2(gx, gy)) * amount);
        dst[p] = float4(lerp(original.rgb, edge.xxx, saturate(amount)), original.a);
        return;
    }
    if (fxKind == 8) {
        float2 unit = (float2(p) - centerPx) / radius;
        float r2 = dot(unit, unit);
        float factor = (1 + k1 * r2 + k2 * r2 * r2) / scale;
        float2 pos = centerPx + radius * unit * factor;
        float2 last = float2(sizePx - 1);
        float2 margin = min(pos, last - pos);
        bool outside = any(margin < 0);
        [branch] if (any(abs(margin) < 0.05))
            outside = lensOutside(p);
        if (outside) {
            dst[p] = float4(0,0,0,edgeAlpha);
            return;
        }
        dst[p] = bilinearRgba(pos,false);
        return;
    }
    if (fxKind == 9) {
        dst[p] = float4(original.rgb, min(original.a, zoomIndex[p].a));
        return;
    }
    int2 v = 2 * p - sizePx;
    if (fxKind == 2) {
        float3 rgb = round(original.rgb * 255);
        if (all(p > 0) && all(p < sizePx - 1)) {
            float3 neighbors = src[p + int2(1,0)].rgb + src[p - int2(1,0)].rgb
                             + src[p + int2(0,1)].rgb + src[p - int2(0,1)].rgb;
            rgb += amount * (4 * rgb - round(neighbors * 255)) * 0.25;
        }
        dst[p] = float4(saturate(rgb / 255), 1);
        return;
    }
    if (fxKind == 3) {
        int maxSq = sizePx.x * sizePx.x + sizePx.y * sizePx.y;
        int distSq = v.x * v.x + v.y * v.y;
        float normDist = sqrt(float(distSq) / float(maxSq));
        float gain = 1;
        if (radius < 1 && normDist > radius) {
            // Rationalize 1 - normDist to retain precision near the corner.
            float gap = float(maxSq - distSq) / (float(maxSq) * (1 + normDist));
            float t = saturate(1 - gap * invFalloff);
            gain = max(0.0, 1 - amount * t * t);
        }
        dst[p] = float4(saturate(original.rgb * gain), 1);
        return;
    }
    if (all(v == 0)) {
        dst[p] = original.a > 0 ? original : float4(0,0,0,0);
        return;
    }

    int count = fxKind == 1 ? steps + 1 : 2 * steps + 1;
    uint4 sums = 0;
    bool ambiguous = false;
    [loop] for (int i = 0; i < count; ++i) {
        int2 q;
        if (fxKind == 1) {
            int2 xb = int2(round(zoomIndex[int2(p.x,i)].rg * 255));
            int2 yb = int2(round(zoomIndex[int2(p.y,i)].ba * 255));
            q = int2(xb.x + 256 * xb.y, yb.x + 256 * yb.y);
        } else {
            // Q30 rotation of doubled offsets. Each limb product fits int32
            // even at 8192px. Adding one before halving implements round-half-up.
            int4 cs = rotation[i];
            int2 lo = rotateVector(v, cs.zw);
            // Chained passes cannot defer an ambiguous sample to readback.
            // Retain 45 fractional bits before rounding the coordinate.
            if (horizontal == 0)
                lo += rotateVector(v, rotationResidual[i].xy) >> 15;
            int2 hi = rotateVector(v, cs.xy) + (lo >> 15) + ((sizePx + 1) << 15);
            q = hi >> 16;
            int2 residual = ((hi & 65535) << 15) + (lo & 32767);
            // Coefficient error <= (abs(v.x)+abs(v.y))/2 units of Q30.
            ambiguous = ambiguous || any(residual <= 8193) || any(residual >= 2147475455);
        }
        uint4 rgba = uint4(round(src[clamp(q, int2(0,0), sizePx - 1)] * 255));
        sums += uint4(rgba.rgb * rgba.a, rgba.a);
    }
    // Reserve transparent magenta for rare Spin ties repaired after readback.
    // If the color occurs naturally, recomputing it is harmless.
    uint4 result = 0;
    if (sums.a > 0) {
        result.rgb = (sums.rgb + sums.a / 2u) / sums.a;
        result.a = (sums.a + uint(count) / 2u) / uint(count);
    }
    dst[p] = (ambiguous && horizontal != 0) ? float4(1,0,1,0) : float4(result) / 255;
}
)";

// ── GaussianBlur / Bloom (VideoEffectProcessor::applyGaussianBlur / applyBloom の GPU 版) ──
// 値の尺度は CPU と同じ 0..255 (前乗算 RGB と alpha)。中間は R32G32B32A32_FLOAT の 2 枚を往復する。
// RGBA16F (仮数 10bit) だと横パスの前乗算和が相対 2^-11 で丸まり、縦パス後の unpremultiply
// (rgb * 255 / a) で分子・分母の誤差が重なって 255 付近で約 0.25 LSB ずれる。CPU 側は誤差拡散で
// 最大 1 LSB 動くので、合計で maxDiff <= 2 の余裕が無くなる。fp32 なら誤差は 1e-3 LSB 未満。
constexpr int kMaxGaussTaps = 304; // sigma <= 50 -> kernelRadius <= 150 -> 301 タップ (4 の倍数に切り上げ)

struct alignas(16) GaussCB {
    uint32_t width;
    uint32_t height;
    int32_t kernelRadius;
    uint32_t pad0;
    float weights[kMaxGaussTaps]; // HLSL 側は float4 weights[kMaxGaussTaps / 4]
};
static_assert(sizeof(GaussCB) % 16 == 0, "GaussCB must be 16-byte aligned");
static_assert(kMaxGaussTaps % 4 == 0 && kMaxGaussTaps >= 2 * 150 + 1, "GaussCB tap capacity");

struct alignas(16) BloomCB {
    uint32_t width;
    uint32_t height;
    uint32_t tieK;       // round(threshold * 10000)
    uint32_t horizontal; // 箱ぼかしの向き
    int32_t radius;
    float intensity;
    uint32_t additive; // Glow
    float pad;
};
static_assert(sizeof(BloomCB) % 16 == 0, "BloomCB must be 16-byte aligned");

// K = 2126 r + 7152 g + 722 b が tieK と等しい画素の判定表。(r, g) を決めると b は 1 つに決まるので
// 65536 bit (index = r * 256 + g) で足りる。
struct alignas(16) BloomTieCB {
    uint32_t bits[2048];
};
static_assert(sizeof(BloomTieCB) % 16 == 0, "BloomTieCB must be 16-byte aligned");

// 横パス: RGBA8 を 0..255 の整数に戻して前乗算 (r * a / 255, a) し、端クランプで畳み込む。
constexpr const char *kGaussHComputeHlsl = R"(
cbuffer GaussCB : register(b0) {
    uint width;
    uint height;
    int kernelRadius;
    uint pad0;
    float4 weights[76];
};

Texture2D<float4> srcTex : register(t0);
RWTexture2D<float4> dstTex : register(u0);

float tapWeight(int k) {
    float4 w4 = weights[k >> 2];
    int j = k & 3;
    return j == 0 ? w4.x : (j == 1 ? w4.y : (j == 2 ? w4.z : w4.w));
}

[numthreads(16, 16, 1)]
void main(uint3 tid : SV_DispatchThreadID) {
    if (tid.x >= width || tid.y >= height)
        return;
    int taps = kernelRadius * 2 + 1;
    float4 acc = float4(0.0, 0.0, 0.0, 0.0);
    for (int k = 0; k < taps; ++k) {
        int sx = clamp(int(tid.x) - kernelRadius + k, 0, int(width) - 1);
        float4 c = round(srcTex.Load(int3(sx, tid.y, 0)) * 255.0);
        float4 prem = float4(c.rgb * (c.a / 255.0), c.a);
        acc += prem * tapWeight(k);
    }
    dstTex[tid.xy] = acc;
}
)";

// 縦パス: 端クランプで畳み込み、a <= 0 は (0,0,0,0)、それ以外は rgb * 255 / a と a を四捨五入する。
// CPU は誤差拡散で量子化するが、各画素の差は 1 LSB 以内に収まる。
constexpr const char *kGaussVComputeHlsl = R"(
cbuffer GaussCB : register(b0) {
    uint width;
    uint height;
    int kernelRadius;
    uint pad0;
    float4 weights[76];
};

Texture2D<float4> srcTex : register(t0);
RWTexture2D<unorm float4> dstTex : register(u0);

float tapWeight(int k) {
    float4 w4 = weights[k >> 2];
    int j = k & 3;
    return j == 0 ? w4.x : (j == 1 ? w4.y : (j == 2 ? w4.z : w4.w));
}

[numthreads(16, 16, 1)]
void main(uint3 tid : SV_DispatchThreadID) {
    if (tid.x >= width || tid.y >= height)
        return;
    int taps = kernelRadius * 2 + 1;
    float4 acc = float4(0.0, 0.0, 0.0, 0.0);
    for (int k = 0; k < taps; ++k) {
        int sy = clamp(int(tid.y) - kernelRadius + k, 0, int(height) - 1);
        acc += srcTex.Load(int3(tid.x, sy, 0)) * tapWeight(k);
    }
    float4 o = float4(0.0, 0.0, 0.0, 0.0);
    if (acc.a > 0.0) {
        float inv = 255.0 / acc.a;
        float3 rgb = clamp(floor(acc.rgb * inv + 0.5), 0.0, 255.0);
        float a = clamp(floor(acc.a + 0.5), 0.0, 255.0);
        o = float4(rgb, a) / 255.0;
    }
    dstTex[tid.xy] = o;
}
)";

// 明部抽出: a > 0 かつ luma709 > threshold の画素だけ (r, g, b) * a / 255 を残す (alpha は使わない)。
// luma709 > t は整数 K = 2126 r + 7152 g + 722 b と tieK = round(t * 10000) で判定する
// (K != tieK なら |K - t * 10000| >= 0.5 なので double の丸めで向きが変わらない)。
// K == tieK の画素だけは CPU の double 計算の結果をホストで表にしたものを引く。
constexpr const char *kBloomBrightComputeHlsl = R"(
cbuffer BloomCB : register(b0) {
    uint width;
    uint height;
    uint tieK;
    uint horizontal;
    int radius;
    float intensity;
    uint additive;
    float pad;
};
cbuffer BloomTieCB : register(b1) {
    uint4 tieBits[512];
};

Texture2D<float4> srcTex : register(t0);
RWTexture2D<float4> dstTex : register(u0);

[numthreads(16, 16, 1)]
void main(uint3 tid : SV_DispatchThreadID) {
    if (tid.x >= width || tid.y >= height)
        return;
    uint4 c = uint4(round(srcTex.Load(int3(tid.xy, 0)) * 255.0));
    float4 o = float4(0.0, 0.0, 0.0, 0.0);
    if (c.a > 0u) {
        uint K = 2126u * c.r + 7152u * c.g + 722u * c.b;
        bool bright = K > tieK;
        if (K == tieK) {
            uint idx = c.r * 256u + c.g;
            uint word = idx >> 5;
            uint4 w4 = tieBits[word >> 2];
            uint j = word & 3u;
            uint bits = j == 0u ? w4.x : (j == 1u ? w4.y : (j == 2u ? w4.z : w4.w));
            bright = ((bits >> (idx & 31u)) & 1u) != 0u;
        }
        if (bright) {
            float aw = float(c.a) / 255.0;
            o = float4(float3(c.rgb) * aw, 0.0);
        }
    }
    dstTex[tid.xy] = o;
}
)";

// 箱ぼかし 1 方向 (boxBlurRgbBufferInPlace と同じく端クランプ・和 / (2r+1))。
constexpr const char *kBoxBlurComputeHlsl = R"(
cbuffer BloomCB : register(b0) {
    uint width;
    uint height;
    uint tieK;
    uint horizontal;
    int radius;
    float intensity;
    uint additive;
    float pad;
};

Texture2D<float4> srcTex : register(t0);
RWTexture2D<float4> dstTex : register(u0);

[numthreads(16, 16, 1)]
void main(uint3 tid : SV_DispatchThreadID) {
    if (tid.x >= width || tid.y >= height)
        return;
    float3 acc = float3(0.0, 0.0, 0.0);
    for (int k = -radius; k <= radius; ++k) {
        int sx = horizontal != 0u ? clamp(int(tid.x) + k, 0, int(width) - 1) : int(tid.x);
        int sy = horizontal != 0u ? int(tid.y) : clamp(int(tid.y) + k, 0, int(height) - 1);
        acc += srcTex.Load(int3(sx, sy, 0)).rgb;
    }
    dstTex[tid.xy] = float4(acc / float(radius * 2 + 1), 0.0);
}
)";

// screen 合成: out = 255 - (255 - src) * (255 - clamp(bloom * intensity, 0, 255)) / 255、alpha は src。
constexpr const char *kBloomCompositeComputeHlsl = R"(
cbuffer BloomCB : register(b0) {
    uint width;
    uint height;
    uint tieK;
    uint horizontal;
    int radius;
    float intensity;
    uint additive;
    float pad;
};

Texture2D<float4> srcTex : register(t0);
Texture2D<float4> bloomTex : register(t1);
RWTexture2D<unorm float4> dstTex : register(u0);

[numthreads(16, 16, 1)]
void main(uint3 tid : SV_DispatchThreadID) {
    if (tid.x >= width || tid.y >= height)
        return;
    float4 s = round(srcTex.Load(int3(tid.xy, 0)) * 255.0);
    float3 b = clamp(bloomTex.Load(int3(tid.xy, 0)).rgb * intensity, 0.0, 255.0);
    float3 v = additive != 0u ? s.rgb + b : 255.0 - (255.0 - s.rgb) * (255.0 - b) / 255.0;
    float3 q = clamp(floor(v + 0.5), 0.0, 255.0);
    dstTex[tid.xy] = float4(q, s.a) / 255.0;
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

namespace {
bool supportedImageSize(const QImage &src)
{
    return !src.isNull() && src.width() > 0 && src.height() > 0
        && src.width() <= 8192 && src.height() <= 8192;
}

bool supportedImage(const QImage &src)
{
    return supportedImageSize(src) && src.depth() <= 32;
}

bool validClip16(const QImage &src, const GpuGradeParams &grade, const GpuFxParams &fx)
{
#ifndef Q_OS_WIN
    Q_UNUSED(src); Q_UNUSED(grade); Q_UNUSED(fx);
    return false;
#else
    if (!supportedImageSize(src) || (src.format() != QImage::Format_RGBA64
        && src.format() != QImage::Format_RGBA64_Premultiplied))
        return false;
    for (int i = 0; i < 3; ++i)
        if (!std::isfinite(grade.lift[i]) || !std::isfinite(grade.gamma[i]) || !std::isfinite(grade.gain[i]))
            return false;
    const auto &raw = grade.raw;
    return canGpuAccelerateCameraRaw(raw) && std::isfinite(raw.exposureEv)
        && std::isfinite(raw.colorTempK) && std::isfinite(raw.tint)
        && std::isfinite(raw.highlightRecovery) && std::isfinite(raw.shadowLift)
        && std::isfinite(raw.contrast) && std::isfinite(raw.saturation)
        && std::isfinite(grade.lutIntensity) && std::isfinite(fx.blurRadius)
        && std::isfinite(fx.sharpenAmount) && std::isfinite(fx.vignetteStrength)
        && std::isfinite(fx.vignetteRadius);
#endif
}

// The explicit grade APIs produce RGBA8888, including for 16-bit PNG/DNG inputs.
bool supportedGradeImage(const QImage &src)
{
    return supportedImageSize(src) && (src.depth() <= 32
        || src.format() == QImage::Format_RGBX64
        || src.format() == QImage::Format_RGBA64
        || src.format() == QImage::Format_RGBA64_Premultiplied);
}

// 単体エフェクトは 8bit RGB / RGBA (非前乗算) だけを受ける。前乗算・16bit・パレット等は CPU に任せる。
bool supportedEffectImage(const QImage &src)
{
    if (!supportedImage(src))
        return false;
    switch (src.format()) {
    case QImage::Format_RGBA8888:
    case QImage::Format_ARGB32:
    case QImage::Format_RGB888:
    case QImage::Format_RGB32:
    case QImage::Format_RGBX8888:
        return true;
    default:
        return false;
    }
}

// GPU GaussianBlur の下限 sigma。これ未満は float32 のカーネル重みがアンダーフローして 0 になり、
// 不透明画素の隣の透明画素で CPU (double) が残す rgb が GPU では (0,0,0,0) に落ちる。
// 決定的な辞退として CPU に任せる (遮断器には数えない)。
constexpr double kMinGpuGaussSigma = 0.5;

using Fx = VideoEffectType;

thread_local bool g_forceNoDoubles = false;

bool requiresDoubles(const std::vector<GpuEffectOp> &ops)
{
    return std::any_of(ops.begin(), ops.end(), [](const auto &op) {
        return op.type == Fx::FractalNoiseGen || op.type == Fx::DisplacementMap;
    });
}

bool rgbOutput(Fx type)
{
    return type == Fx::Noise || type == Fx::FractalNoiseGen
        || type == Fx::Grayscale || type == Fx::Invert || type == Fx::Sepia
        || type == Fx::Blur || type == Fx::Mosaic || type == Fx::Sharpen || type == Fx::Vignette;
}

bool inactive(const GpuEffectOp &op)
{
    switch (op.type) {
    case Fx::GlitchVHS:
    case Fx::FilmGrain: return op.param1 == 0;
    case Fx::DisplacementMap: return op.param1 == 0 && op.param2 == 0;
    case Fx::Curves: return op.param1 == 0 && op.param2 == 0 && op.param3 == 0;
    case Fx::LogToRec709: return !videoeffect::logEnabledForTest();
    case Fx::PolarCoordinates: return op.param2 == 0;
    case Fx::MotionTile: return std::round(op.param1) == 1 && std::round(op.param2) == 1;
    case Fx::CornerPinSimple: return op.param1 == 0 && op.param2 == 0;
    case Fx::WarpWave:
    case Fx::WarpFisheye: return !videoeffect::warpEnabledForTest() || op.param1 == 0;
    case Fx::WarpRipple: return !videoeffect::warpEnabledForTest() || op.param1 == 0 || op.param3 == 0;
    case Fx::WarpSpherize:
    case Fx::WarpPinch: return !videoeffect::warpEnabledForTest() || op.param1 == 0 || op.param2 == 0;
    case Fx::LumaKey:
    case Fx::ColorKey: return !videoeffect::keyersEnabledForTest();
    case Fx::Bulge:
    case Fx::Twirl: return op.param1 == 0 || op.param2 <= 0;
    case Fx::Posterize: return std::round(op.param1) >= 256;
    case Fx::Levels: return op.param1 <= 0 && op.param2 >= 255 && op.param3 == 1;
    case Fx::HueSaturation: return op.param1 == 0 && op.param2 == 0 && op.param3 == 0;
    case Fx::BrightnessContrast: return op.param1 == 0 && op.param2 == 0;
    case Fx::ChannelMixer: return op.param1 == 100 && op.param2 == 100 && op.param3 == 100;
    case Fx::Solarize: return op.param1 >= 255;
    case Fx::BroadcastSafe: return !videoeffect::safeLeaveColorEnabledForTest() || op.param1 >= 0.5;
    case Fx::LeaveColor: return !videoeffect::safeLeaveColorEnabledForTest() || op.param2 <= 0;
    case Fx::Scanlines: return op.param2 <= 0 || op.param3 <= 0;
    case Fx::Mirror: return std::round(op.param1) < 0 || std::round(op.param1) > 3;
    case Fx::Flip: return !videoeffect::flipEnabledForTest();
    case Fx::GradientRamp: return op.param3 <= 0;
    case Fx::Tritone:
    case Fx::PhotoFilter:
    case Fx::Fill:
    case Fx::Tint: return op.param1 <= 0;
    case Fx::Exposure:
    case Fx::Vibrance: return op.param1 == 0;
    case Fx::DirectionalBlur: return std::round(op.param2) <= 0;
    case Fx::Emboss: return op.param2 <= 0;
    case Fx::GaussianBlur:
    case Fx::RadialBlur:
    case Fx::WaveWarp:
    case Fx::Ripple:
    case Fx::FindEdges: return op.param1 <= 0;
    case Fx::Bloom:
    case Fx::Glow: return op.param3 <= 0;
    case Fx::RGBSplit: return std::round(op.param1) == 0 && std::round(op.param2) == 0;
    case Fx::LensDistortion:
        return !VideoEffectProcessor::isLensDistortionEnabledForTesting()
            || (op.param1 == 0 && op.param2 == 0 && op.param3 == 1 && op.centerX == 0 && op.centerY == 0);
    default: return false;
    }
}

struct PreparedLut {
    QString key;
    int gridSize = 0;
    QVector<float> rgba;
};

struct PreparedClip {
    QImage rgba;
    GpuGradeParams grade;
    GpuFxParams fx;
    bool premultiplied = false;
    bool gradeActive = false;
    bool fxActive = false;
    PreparedLut lut;
    const std::vector<GpuEffectOp> *effects = nullptr;
    bool carryAlpha = false;

    bool identity() const { return !gradeActive && !fxActive && !effects; }
};
} // namespace

bool canGpuApplyEffect(const QSize &size, const GpuEffectOp &op)
{
    // Validate every parameter before checking effect-specific ranges or eligibility.
    const bool finiteParams = std::isfinite(op.param1) && std::isfinite(op.param2)
        && std::isfinite(op.param3);
    if (!finiteParams || !std::isfinite(op.centerX) || !std::isfinite(op.centerY))
        return false;
    const auto unit = [](double x) { return x >= 0 && x <= 1; };
    const bool supportedSize = !size.isEmpty() && size.width() <= 8192 && size.height() <= 8192;
    switch (op.type) {
    case Fx::Noise: return supportedSize && op.param1 >= 0 && op.param1 <= 100;
    case Fx::DisplacementMap:
        return supportedSize && std::abs(op.param1) <= 200 && std::abs(op.param2) <= 200
            && unit(op.param3);
    case Fx::FractalNoiseGen:
        return supportedSize && op.param1 >= 0.1 && op.param1 <= 100 && op.param2 >= 1
            && op.param2 <= 8 && op.param3 >= 0 && op.param3 <= 360;
    case Fx::GlitchVHS:
        return supportedSize && unit(op.param1) && op.param2 >= 4 && op.param2 <= 64
            && op.param3 >= 0 && op.param3 <= 1000;
    case Fx::FilmGrain:
        return supportedSize && unit(op.param1) && op.param2 >= 1 && op.param2 <= 4 && unit(op.param3);
    case Fx::Curves:
        return supportedSize && std::abs(op.param1) <= 100 && std::abs(op.param2) <= 100
            && std::abs(op.param3) <= 100;
    case Fx::LogToRec709:
        return supportedSize && op.param1 >= 0 && op.param1 <= 3 && std::abs(op.param2) <= 3
            && op.param3 >= 0 && op.param3 <= 2;
    case Fx::PolarCoordinates: return supportedSize && unit(op.param1) && unit(op.param2);
    case Fx::MotionTile:
        return supportedSize && op.param1 >= 1 && op.param1 <= 10 && op.param2 >= 1
            && op.param2 <= 10 && unit(op.param3);
    case Fx::CornerPinSimple:
        return supportedSize && std::abs(op.param1) <= 100 && std::abs(op.param2) <= 100;
    case Fx::WarpWave:
    case Fx::WarpRipple:
        return supportedSize && op.param1 >= 0 && op.param1 <= 100 && op.param2 >= 0.1
            && op.param2 <= 20 && unit(op.param3);
    case Fx::WarpSpherize: return supportedSize && std::abs(op.param1) <= 1 && unit(op.param2);
    case Fx::WarpFisheye: return supportedSize && unit(op.param1);
    case Fx::WarpPinch: return supportedSize && unit(op.param1) && unit(op.param2);
    case Fx::BlackWhite:
        return std::isfinite(float(op.param1)) && std::isfinite(float(op.param2)) && std::isfinite(float(op.param3));
    case Fx::Sepia: return std::isfinite(float(op.param1));
    case Fx::ChromaKey: return std::isfinite(float(op.param1)) && std::isfinite(float(op.param2));
    case Fx::Halftone:
    case Fx::GradientRamp: return std::isfinite(op.param2 * 3.14159265358979323846);
    case Fx::ChannelMixer:
    case Fx::Tritone:
    case Fx::PhotoFilter:
    case Fx::Solarize:
    case Fx::BroadcastSafe:
    case Fx::LeaveColor:
    case Fx::Scanlines:
    case Fx::Mirror:
    case Fx::Flip:
    case Fx::Fill:
        return true;
    case Fx::Twirl: return std::abs(op.param1) <= 36000; // bounded sine range reduction
    case Fx::LumaKey:
    case Fx::ColorKey:
    case Fx::Bulge:
    case Fx::Exposure:
    case Fx::BrightnessContrast:
    case Fx::HueSaturation:
    case Fx::Levels:
    case Fx::Grayscale:
    case Fx::Invert:
    case Fx::Posterize:
    case Fx::Threshold:
    case Fx::Tint:
    case Fx::Vibrance: return true;
    case Fx::GaussianBlur: return op.param1 <= 0 || op.param1 >= kMinGpuGaussSigma;
    case Fx::Blur:
    case Fx::Mosaic: return op.param1 < 65; // CPU truncates before applying the size limit.
    case Fx::Sharpen:
        return size.width() >= 3 && size.height() >= 3 && std::isfinite(float(op.param1));
    case Fx::Vignette: return std::isfinite(float(op.param1)) && std::isfinite(float(op.param2));
    case Fx::DirectionalBlur:
    case Fx::Emboss: return std::isfinite(op.param1 * 3.14159265358979323846);
    case Fx::Bloom:
    case Fx::Glow:
    case Fx::RadialBlur:
    case Fx::RGBSplit:
    case Fx::FindEdges:
    case Fx::WaveWarp:
    case Fx::Ripple:
    case Fx::LensDistortion: return true;
    default: return false;
    }
}

struct GpuShaderPipeline::Impl {
    QImage runPrepared(const PreparedClip &clip, double *gpuMsOut, QString *errorOut);
    QImage runEffects(const QImage &src, const std::vector<GpuEffectOp> &ops,
                      double *gpuMsOut, QString *errorOut, const PreparedClip *grade = nullptr);

    bool supportsDoubles = false;
    bool supportsEffects(const std::vector<GpuEffectOp> &ops) const
    {
        return (supportsDoubles && !g_forceNoDoubles) || !requiresDoubles(ops);
    }

    bool initialized = false;
    bool isWarp = false;
    QString adapterName;
    int lutGridSize = 0;

#ifdef Q_OS_WIN
    struct Surface {
        ID3D11Texture2D *tex;
        ID3D11ShaderResourceView *srv;
        ID3D11UnorderedAccessView *uav;
    };
    bool dispatchGaussian(const QSize &size, ID3D11ShaderResourceView *input,
                          ID3D11UnorderedAccessView *output, double sigma, QString *errorOut);
    bool dispatchBloom(const QSize &size, ID3D11ShaderResourceView *input,
                       ID3D11UnorderedAccessView *output, const GpuEffectOp &op, QString *errorOut);
    bool dispatchSingle(const QSize &size, ID3D11ShaderResourceView *input, Surface output,
                        Surface scratch, const GpuEffectOp &op, bool repairSpin, quint32 grainSeed, QString *errorOut);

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
    QCache<QString, ComPtr<ID3D11ShaderResourceView>> uploadedLuts{8};
    ComPtr<ID3D11ShaderResourceView> lutSrv;

    // Reusable staging & scratch textures to prevent per-frame D3D11 deferred-free spikes
    struct Texture16 {
        ComPtr<ID3D11Texture2D> tex;
        ComPtr<ID3D11ShaderResourceView> srv;
        ComPtr<ID3D11UnorderedAccessView> uav;
        Surface view() const { return {tex.Get(), srv.Get(), uav.Get()}; }
    };
    struct {
        QSize size;
        Texture16 src, dst, fxMid, fxTmp;
        ComPtr<ID3D11Texture2D> staging;
    } pool16;

    mutable QSize cachedStagingSize;
    mutable ComPtr<ID3D11Texture2D> cachedStagingTex;
    mutable QSize cachedGradeSize;
    mutable ComPtr<ID3D11Texture2D> cachedSrcTex;
    mutable ComPtr<ID3D11ShaderResourceView> cachedSrcSrv;
    mutable ComPtr<ID3D11Texture2D> cachedDstTex;
    mutable ComPtr<ID3D11ShaderResourceView> cachedDstSrv;
    mutable ComPtr<ID3D11UnorderedAccessView> cachedDstUav;
    mutable QSize cachedAuxSize;
    mutable ComPtr<ID3D11Texture2D> cachedTopTex;
    mutable ComPtr<ID3D11ShaderResourceView> cachedTopSrv;
    mutable ComPtr<ID3D11UnorderedAccessView> cachedTopUav;
    mutable ComPtr<ID3D11Texture2D> cachedMidHTex;
    mutable ComPtr<ID3D11ShaderResourceView> cachedMidHSrv;
    mutable ComPtr<ID3D11UnorderedAccessView> cachedMidHUav;
    mutable ComPtr<ID3D11Texture2D> cachedBlurTex;
    mutable ComPtr<ID3D11ShaderResourceView> cachedBlurSrv;
    mutable ComPtr<ID3D11UnorderedAccessView> cachedBlurUav;

    ComPtr<ID3D11ComputeShader> gaussHCS;
    ComPtr<ID3D11ComputeShader> gaussVCS;
    ComPtr<ID3D11ComputeShader> bloomBrightCS;
    ComPtr<ID3D11ComputeShader> boxBlurCS;
    ComPtr<ID3D11ComputeShader> bloomCompositeCS;
    ComPtr<ID3D11Buffer> gaussCB;
    ComPtr<ID3D11Buffer> bloomCB;
    ComPtr<ID3D11Buffer> bloomTieCB;
    // GaussianBlur / Bloom の中間ピンポン (R32G32B32A32_FLOAT、サイズ別に遅延確保)。
    // 他のキャッシュと同じく、サイズ変更時に作り直し、パイプライン破棄 (discardPipeline) で解放する。
    mutable QSize cachedFloatSize;
    mutable ComPtr<ID3D11Texture2D> cachedFloatATex;
    mutable ComPtr<ID3D11ShaderResourceView> cachedFloatASrv;
    mutable ComPtr<ID3D11UnorderedAccessView> cachedFloatAUav;
    mutable ComPtr<ID3D11Texture2D> cachedFloatBTex;
    mutable ComPtr<ID3D11ShaderResourceView> cachedFloatBSrv;
    mutable ComPtr<ID3D11UnorderedAccessView> cachedFloatBUav;

    ComPtr<ID3D11ComputeShader> singleEffectCS, directionalCS, embossCS, waveCS, rippleCS;
    ComPtr<ID3D11ComputeShader> keyCS, radialWarpCS, vibranceCS, toneCS, transitionCS;
    ComPtr<ID3D11ComputeShader> mappedCS, distortionCS, noiseCS, fractalCS;
    // Nearest sampling is discontinuous at half pixels. Cache one exact
    // double-derived index texture per transform, independent of image content.
    struct IndexMap {
        QSize size;
        double a = 0, b = 0;
        ComPtr<ID3D11ShaderResourceView> srv;
    } polarMap, cornerMap;
    ComPtr<ID3D11Buffer> singleEffectCB, warpCB;

    bool compileEffect(const char *body, ComPtr<ID3D11ComputeShader> &shader, QString *errorOut)
    {
        return shader || compileComputeShader(device.Get(), (std::string(kEffectCommonHlsl) + body).c_str(),
                                              shader, errorOut);
    }

    bool createEffectShaders(QString *errorOut)
    {
        if (!compileEffect(kSingleEffectHlsl, singleEffectCS, errorOut)
            || !compileComputeShader(device.Get(), kGaussHComputeHlsl, gaussHCS, nullptr)
            || !compileComputeShader(device.Get(), kGaussVComputeHlsl, gaussVCS, nullptr)
            || !compileComputeShader(device.Get(), kBloomBrightComputeHlsl, bloomBrightCS, nullptr)
            || !compileComputeShader(device.Get(), kBoxBlurComputeHlsl, boxBlurCS, nullptr)
            || !compileComputeShader(device.Get(), kBloomCompositeComputeHlsl, bloomCompositeCS, nullptr))
            return false;
        D3D11_BUFFER_DESC cbDesc{};
        cbDesc.Usage = D3D11_USAGE_DEFAULT;
        cbDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        cbDesc.ByteWidth = sizeof(SingleEffectCB);
        if (FAILED(device->CreateBuffer(&cbDesc, nullptr, singleEffectCB.GetAddressOf())))
            return false;
        cbDesc.ByteWidth = sizeof(GaussCB);
        if (FAILED(device->CreateBuffer(&cbDesc, nullptr, gaussCB.GetAddressOf())))
            return false;
        cbDesc.ByteWidth = sizeof(BloomCB);
        if (FAILED(device->CreateBuffer(&cbDesc, nullptr, bloomCB.GetAddressOf())))
            return false;
        cbDesc.ByteWidth = sizeof(BloomTieCB);
        return SUCCEEDED(device->CreateBuffer(&cbDesc, nullptr, bloomTieCB.GetAddressOf()));
    }

    bool createFloatTexture2D(int w, int h, ComPtr<ID3D11Texture2D> &tex,
                              ComPtr<ID3D11ShaderResourceView> &srv,
                              ComPtr<ID3D11UnorderedAccessView> &uav) const
    {
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = static_cast<UINT>(w);
        desc.Height = static_cast<UINT>(h);
        desc.MipLevels = 1;
        desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
        desc.SampleDesc.Count = 1;
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE;
        return SUCCEEDED(device->CreateTexture2D(&desc, nullptr, tex.GetAddressOf()))
            && SUCCEEDED(device->CreateShaderResourceView(tex.Get(), nullptr, srv.GetAddressOf()))
            && SUCCEEDED(device->CreateUnorderedAccessView(tex.Get(), nullptr, uav.GetAddressOf()));
    }

    bool ensureFloatTextures(const QSize &sz) const
    {
        if (cachedFloatSize != sz || !cachedFloatASrv || !cachedFloatAUav
            || !cachedFloatBSrv || !cachedFloatBUav) {
            cachedFloatSize = QSize();
            cachedFloatATex.Reset(); cachedFloatASrv.Reset(); cachedFloatAUav.Reset();
            cachedFloatBTex.Reset(); cachedFloatBSrv.Reset(); cachedFloatBUav.Reset();
            if (!createFloatTexture2D(sz.width(), sz.height(), cachedFloatATex, cachedFloatASrv, cachedFloatAUav)
                || !createFloatTexture2D(sz.width(), sz.height(), cachedFloatBTex, cachedFloatBSrv, cachedFloatBUav))
                return false;
            cachedFloatSize = sz;
        }
        return true;
    }

    // 1 回の Dispatch。終わったら SRV / UAV スロットを外す (次のパスで同じテクスチャを逆向きに使う)。
    void dispatchEffectPass(ID3D11ComputeShader *cs, ID3D11Buffer *const *cbs, UINT cbCount,
                            ID3D11ShaderResourceView *const *srvs, UINT srvCount,
                            ID3D11UnorderedAccessView *uav, int w, int h) const
    {
        context->CSSetShader(cs, nullptr, 0);
        context->CSSetConstantBuffers(0, cbCount, cbs);
        context->CSSetShaderResources(0, srvCount, srvs);
        context->CSSetUnorderedAccessViews(0, 1, &uav, nullptr);
        context->Dispatch(static_cast<UINT>((w + 15) / 16), static_cast<UINT>((h + 15) / 16), 1);
        ID3D11ShaderResourceView *nullSrvs[3] = {};
        ID3D11UnorderedAccessView *nullUav = nullptr;
        context->CSSetShaderResources(0, srvCount, nullSrvs);
        context->CSSetUnorderedAccessViews(0, 1, &nullUav, nullptr);
    }

    bool uploadRgbaLut(int gridSize, const float *rgba, QString *errorOut);
    void dispatchFxPasses(ID3D11ShaderResourceView *input, int w, int h, const GpuFxParams &fx,
                          Surface mid, Surface blur, ID3D11UnorderedAccessView *output);

    bool ensureGradeTextures(const QImage &rgba) const
    {
        const QSize sz = rgba.size();
        if (cachedGradeSize != sz || !cachedSrcSrv || !cachedDstUav || !cachedDstSrv) {
            cachedSrcTex.Reset(); cachedSrcSrv.Reset();
            cachedDstTex.Reset(); cachedDstUav.Reset(); cachedDstSrv.Reset();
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
            if (!createOutputTexture2D(sz.width(), sz.height(), cachedDstTex, cachedDstUav, std::addressof(cachedDstSrv)))
                return false;
            cachedGradeSize = sz;
        }
        context->UpdateSubresource(cachedSrcTex.Get(), 0, nullptr,
                                   rgba.constBits(), static_cast<UINT>(rgba.bytesPerLine()), 0);
        return true;
    }

    bool ensureAuxTextures(const QSize &sz, const QImage *topRgba = nullptr) const
    {
        if (cachedAuxSize != sz || !cachedTopSrv || !cachedMidHSrv || !cachedBlurSrv) {
            cachedTopTex.Reset(); cachedTopSrv.Reset(); cachedTopUav.Reset();
            cachedMidHTex.Reset(); cachedMidHSrv.Reset(); cachedMidHUav.Reset();
            cachedBlurTex.Reset(); cachedBlurSrv.Reset(); cachedBlurUav.Reset();
            if (!createOutputTexture2D(sz.width(), sz.height(), cachedTopTex, cachedTopUav, std::addressof(cachedTopSrv))
                || !createOutputTexture2D(sz.width(), sz.height(), cachedMidHTex, cachedMidHUav, std::addressof(cachedMidHSrv))
                || !createOutputTexture2D(sz.width(), sz.height(), cachedBlurTex, cachedBlurUav, std::addressof(cachedBlurSrv)))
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
                               ComPtr<ID3D11ShaderResourceView> *srvOut = nullptr,
                               DXGI_FORMAT format = DXGI_FORMAT_R8G8B8A8_UNORM) const
    {
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = static_cast<UINT>(w);
        desc.Height = static_cast<UINT>(h);
        desc.MipLevels = 1;
        desc.ArraySize = 1;
        desc.Format = format;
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

    bool uploadTexture2D16(const QImage &rgba, bool fx)
    {
        if (pool16.size != rgba.size()) {
            pool16 = {};
            pool16.size = rgba.size();
        }
        auto ensure = [&](Texture16 &t) {
            if (t.srv)
                return true;
            Texture16 fresh;
            if (!createOutputTexture2D(rgba.width(), rgba.height(), fresh.tex, fresh.uav,
                                       std::addressof(fresh.srv), DXGI_FORMAT_R16G16B16A16_UNORM))
                return false;
            t = std::move(fresh);
            return true;
        };
        if (!ensure(pool16.src) || !ensure(pool16.dst)
            || (fx && (!ensure(pool16.fxMid) || !ensure(pool16.fxTmp))))
            return false;
        context->UpdateSubresource(pool16.src.tex.Get(), 0, nullptr, rgba.constBits(),
                                   static_cast<UINT>(rgba.bytesPerLine()), 0);
        return true;
    }

    QImage readbackTexture2D16(ID3D11Texture2D *tex, bool premultiplied)
    {
        QImage out = readback(tex, pool16.size, pool16.staging, QImage::Format_RGBA64);
        if (premultiplied)
            out.convertTo(QImage::Format_RGBA64_Premultiplied);
        return out;
    }

    QImage readbackTexture2D(ID3D11Texture2D *tex, int w, int h) const
    {
        if (cachedStagingSize != QSize(w, h)) {
            cachedStagingTex.Reset();
            cachedStagingSize = QSize(w, h);
        }
        return readback(tex, cachedStagingSize, cachedStagingTex, QImage::Format_RGBA8888);
    }

    QImage readback(ID3D11Texture2D *tex, const QSize &size, ComPtr<ID3D11Texture2D> &staging,
                    QImage::Format format) const
    {
        if (!staging) {
            D3D11_TEXTURE2D_DESC desc{};
            tex->GetDesc(&desc);
            desc.BindFlags = 0;
            desc.Usage = D3D11_USAGE_STAGING;
            desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            if (FAILED(device->CreateTexture2D(&desc, nullptr, staging.GetAddressOf())))
                return {};
        }
        context->CopyResource(staging.Get(), tex);

        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (FAILED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)))
            return {};

        QImage out(size, format);
        if (out.isNull()) {
            context->Unmap(staging.Get(), 0);
            return {};
        }
        const int rowBytes = size.width() * (out.depth() / 8);
        for (int y = 0; y < size.height(); ++y) {
            std::memcpy(out.scanLine(y),
                        static_cast<const uint8_t *>(mapped.pData) + y * mapped.RowPitch,
                        static_cast<size_t>(rowBytes));
        }
        context->Unmap(staging.Get(), 0);
        return out;
    }

    void dispatchGradePass(ID3D11ShaderResourceView *srcSrv,
                           ID3D11UnorderedAccessView *dstUav,
                           int w, int h, const GpuGradeParams &params, bool truncateLgg = false) const
    {
        GradeCB cb{};
        cb.width = static_cast<uint32_t>(w);
        cb.height = static_cast<uint32_t>(h);
        cb.rawEnabled = (params.raw.enabled && !params.raw.isDefault()) ? 1u : 0u;
        cb.gradeFlags = (lutSrv && lutGridSize >= 2 && params.lutIntensity > 0.0f) ? 1u : 0u;
        if (truncateLgg) cb.gradeFlags |= 2u;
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
    m_initFailure = InitFailure::None;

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
        m_impl->device.Reset();
        m_impl->context.Reset();
        m_impl->isWarp = false;
        m_initFailure = InitFailure::NoDevice;
        if (errorOut) *errorOut = QStringLiteral("D3D11CreateDevice failed");
        return false;
    }

    D3D11_FEATURE_DATA_DOUBLES doubles{};
    m_impl->supportsDoubles = SUCCEEDED(m_impl->device->CheckFeatureSupport(
        D3D11_FEATURE_DOUBLES, &doubles, sizeof(doubles))) && doubles.DoublePrecisionFloatShaderOps;

    // デバイス作成後の失敗は一過性 (OOM・device removed など) として扱う。作りかけの COM を
    // Impl ごと解放して未初期化に戻し、次の initialize() で最初から作り直せるようにする。
    const auto failTransient = [this, errorOut]() {
        m_impl = std::make_unique<Impl>();
        m_initFailure = InitFailure::Transient;
        if (errorOut && errorOut->isEmpty())
            *errorOut = QStringLiteral("D3D11 resource creation failed");
        return false;
    };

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
        return failTransient();
    if (!compileComputeShader(m_impl->device.Get(), kBlendComputeHlsl, m_impl->blendCS, errorOut))
        return failTransient();
    if (!compileComputeShader(m_impl->device.Get(), kBlur1DComputeHlsl, m_impl->blur1DCS, errorOut))
        return failTransient();
    if (!compileComputeShader(m_impl->device.Get(), kFxPostComputeHlsl, m_impl->fxPostCS, errorOut))
        return failTransient();

    D3D11_BUFFER_DESC cbDesc{};
    cbDesc.ByteWidth = sizeof(GradeCB);
    cbDesc.Usage = D3D11_USAGE_DEFAULT;
    cbDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    if (FAILED(m_impl->device->CreateBuffer(&cbDesc, nullptr, m_impl->gradeCB.GetAddressOf())))
        return failTransient();

    cbDesc.ByteWidth = sizeof(BlendCB);
    if (FAILED(m_impl->device->CreateBuffer(&cbDesc, nullptr, m_impl->blendCB.GetAddressOf())))
        return failTransient();

    cbDesc.ByteWidth = sizeof(Blur1DCB);
    if (FAILED(m_impl->device->CreateBuffer(&cbDesc, nullptr, m_impl->blur1DCB.GetAddressOf())))
        return failTransient();

    cbDesc.ByteWidth = sizeof(FxPostCB);
    if (FAILED(m_impl->device->CreateBuffer(&cbDesc, nullptr, m_impl->fxPostCB.GetAddressOf())))
        return failTransient();

    D3D11_SAMPLER_DESC sampDesc{};
    sampDesc.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sampDesc.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampDesc.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampDesc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    if (FAILED(m_impl->device->CreateSamplerState(&sampDesc, m_impl->lutSampler.GetAddressOf())))
        return failTransient();

    // 単体エフェクトのシェーダと定数バッファも同じ扱い。失敗を「使えない」とキャッシュすると
    // 一時的な OOM でも以後ずっと CPU に落ちるので、初期化全体を一過性の失敗にする。
    if (!m_impl->createEffectShaders(errorOut))
        return failTransient();

    m_impl->initialized = true;
    return true;
#else
    Q_UNUSED(allowWarpFallback);
    m_initFailure = InitFailure::NoDevice;
    if (errorOut) *errorOut = QStringLiteral("D3D11 GPU shader pipeline is only available on Windows");
    return false;
#endif
}

GpuShaderPipeline::InitFailure GpuShaderPipeline::initFailure() const { return m_initFailure; }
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

    return m_impl->uploadRgbaLut(gridSize, rgba.data(), errorOut);
#else
    return false;
#endif
}

void GpuShaderPipeline::clearLut3D()
{
#ifdef Q_OS_WIN
    m_impl->lutSrv.Reset();
    m_impl->uploadedLuts.clear();
#endif
    m_impl->lutGridSize = 0;
}

QImage GpuShaderPipeline::processGrade(const QImage &src, const GpuGradeParams &params,
                                       double *gpuMsOut, QString *errorOut)
{
    if (!supportedGradeImage(src))
        return {};
    if (!isInitialized()) {
        if (errorOut) *errorOut = QStringLiteral("GpuShaderPipeline not initialized");
        return {};
    }
    // This entry point uses the LUT explicitly bound by uploadLut3D.
    PreparedClip clip;
    clip.rgba = src.convertToFormat(QImage::Format_RGBA8888);
    if (clip.rgba.isNull())
        return {};
    clip.grade = params;
    clip.gradeActive = true;
    return m_impl->runPrepared(clip, gpuMsOut, errorOut);
}

QImage GpuShaderPipeline::processGrade16(const QImage &src, const GpuGradeParams &params,
                                         double *gpuMsOut, QString *errorOut)
{
    if (gpuMsOut) *gpuMsOut = 0.0;
    if (!validClip16(src, params, {}) || !isInitialized())
        return {};
    PreparedClip clip;
    clip.premultiplied = src.format() == QImage::Format_RGBA64_Premultiplied;
    clip.rgba = src.convertToFormat(QImage::Format_RGBA64);
    if (clip.rgba.isNull())
        return {};
    clip.grade = params;
    clip.gradeActive = true;
    return m_impl->runPrepared(clip, gpuMsOut, errorOut);
}

namespace {
using T = TransitionType;

bool validTransition(const QImage &from, const QImage &to, const Transition &tr, double p)
{
    return supportsGpuTransition(tr.type)
        && supportedImage(from) && supportedImage(to) && std::isfinite(p) && p >= 0 && p <= 1
        && std::isfinite(tr.softness) && std::isfinite(tr.borderWidth);
}

#ifdef Q_OS_WIN
QImage transitionLayer(const QImage &image, QSize size)
{
    const auto scaled = image.scaled(size, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    if (scaled.size() == size)
        return scaled.convertToFormat(QImage::Format_RGBA8888_Premultiplied);
    QImage layer(size, QImage::Format_RGBA8888_Premultiplied);
    if (scaled.isNull() || layer.isNull()) return {};
    layer.fill(Qt::transparent);
    QPainter painter(&layer);
    painter.drawImage(0, 0, scaled);
    painter.end();
    return layer;
}

enum TransitionMode { Fade, RectClip, PathClip, Wipe, Doors, RoundIris, BoxIris, Clock };

void packTransition(SingleEffectCB &cb, const Transition &tr, double p, bool &swap)
{
    const int w = cb.width, h = cb.height;
    const auto t = tr.type;
    const bool close = t == T::BarnDoorHClose || t == T::BarnDoorVClose
                    || t == T::IrisRoundClose || t == T::IrisBoxClose;
    const double extent = close ? 1-p : p;
    const bool clock = t == T::ClockWipe || t == T::ClockWipeCCW;
    const bool round = t == T::IrisRound || t == T::IrisRoundClose;
    const bool box = t == T::IrisBox || t == T::IrisBoxClose;
    const bool horizontal = t == T::BarnDoorHorizontal || t == T::BarnDoorHClose;
    const bool vertical = t == T::BarnDoorVertical || t == T::BarnDoorVClose;
    if (!supportsEdgeParams(t)) {
        cb.effect = Fade;
        swap = t == T::FadeOut;
        cb.amount = t == T::CrossDissolve ? float(1-p) : 1;
        cb.radius = float(swap ? 1-p : p);
    } else if (!tr.hasDefaultEdgeParams()) {
        cb.softness = float(std::clamp(tr.softness, 0.0, 1.0)*std::min(w,h)*0.1);
        cb.radius = float(std::clamp(tr.borderWidth, 0.0, 50.0)*0.5);
        const QColor border = tr.borderColor.isValid() ? tr.borderColor : QColor(Qt::white);
        cb.keyRgb[0] = border.red()/255.f;
        cb.keyRgb[1] = border.green()/255.f;
        cb.keyRgb[2] = border.blue()/255.f;
        cb.invFalloff = close ? -1.f : 1.f;
        cb.cx = clock || round ? float(w/2) : w*0.5f;
        cb.cy = clock || round ? float(h/2) : h*0.5f;
        if (clock) {
            cb.effect = Clock;
            cb.dx = t == T::ClockWipe ? 1.f : -1.f;
            const double angle = 2*std::acos(-1.0)*p;
            cb.amount = float(angle);
            cb.keyBounds[0] = float(-std::cos(angle));
            cb.keyBounds[1] = float(-std::sin(angle));
        } else if (round) {
            cb.effect = RoundIris;
            cb.amount = float((std::hypot(w/2,h/2)+2)*extent);
        } else if (box) {
            cb.effect = BoxIris;
            cb.keyBounds[0] = float(w*extent/2);
            cb.keyBounds[1] = float(h*extent/2);
        } else if (horizontal || vertical) {
            cb.effect = Doors;
            cb.dx = horizontal;
            cb.dy = vertical;
            cb.amount = float((horizontal ? w : h)*extent/2);
        } else {
            cb.effect = Wipe;
            const bool x = t == T::WipeLeft || t == T::WipeRight;
            cb.dx = x;
            cb.dy = !x;
            const bool reverse = t == T::WipeRight || t == T::WipeDown;
            cb.invFalloff = reverse ? -1.f : 1.f;
            cb.amount = float((x ? w : h)*(reverse ? 1-p : p));
        }
    } else if (clock || round) {
        cb.effect = PathClip;
        swap = close;
    } else {
        cb.effect = RectClip;
        swap = close;
        QRect rect(0, 0, w, h);
        if (horizontal || vertical) {
            const int half = (horizontal ? w : h)/2;
            const int gap = int(half*extent);
            rect = horizontal ? QRect(half-gap,0,2*gap,h) : QRect(0,half-gap,w,2*gap);
        } else if (box) {
            const int rw = int(w*extent), rh = int(h*extent);
            rect = QRect((w-rw)/2,(h-rh)/2,rw,rh);
        } else if (t == T::WipeLeft) rect.setWidth(int(w*p));
        else if (t == T::WipeRight) rect.setLeft(int(w*(1-p)));
        else if (t == T::WipeUp) rect.setHeight(int(h*p));
        else rect.setTop(int(h*(1-p)));
        cb.keyBounds[0] = float(rect.x());
        cb.keyBounds[1] = float(rect.y());
        cb.keyBounds[2] = float(rect.x()+rect.width());
        cb.keyBounds[3] = float(rect.y()+rect.height());
    }
}
#endif
} // namespace

QImage GpuShaderPipeline::applyTransition(const QImage &from, const QImage &to, const Transition &tr,
                                         double progress, double *gpuMsOut, QString *errorOut)
{
    if (gpuMsOut) *gpuMsOut = 0;
    if (!isInitialized() || !validTransition(from, to, tr, progress)) {
        if (errorOut) *errorOut = QStringLiteral("Unsupported GPU transition or input");
        return {};
    }
#ifdef Q_OS_WIN
    auto &gpu = *m_impl;
    if (!gpu.compileEffect(kTransitionHlsl, gpu.transitionCS, errorOut)) return {};
    const QSize size = from.size().expandedTo(to.size());
    const int w = size.width(), h = size.height();
    SingleEffectCB cb{};
    cb.width = w;
    cb.height = h;
    bool swap = false;
    packTransition(cb, tr, progress, swap);
    // Edge-parameter transitions explicitly short circuit at either endpoint.
    if ((cb.effect >= Wipe && (progress == 0 || progress == 1))
        || ((tr.type == T::ClockWipe || tr.type == T::ClockWipeCCW) && progress == 1)) {
        cb.effect = Fade;
        cb.amount = progress == 0;
        cb.radius = progress == 1;
    }
    const QImage base = transitionLayer(swap ? to : from, size);
    const QImage top = transitionLayer(swap ? from : to, size);
    QElapsedTimer timer;
    timer.start();
    if (base.isNull() || top.isNull() || !gpu.ensureGradeTextures(base) || !gpu.ensureAuxTextures(size, &top))
        return {};
    if (cb.effect == PathClip) {
        QImage mask(size, QImage::Format_RGB32);
        if (mask.isNull()) return {};
        mask.fill(Qt::black);
        QPainter painter(&mask);
        painter.setClipPath(transitionClipPath(tr.type, w, h, progress));
        painter.fillRect(mask.rect(), Qt::white);
        painter.end();
        gpu.context->UpdateSubresource(gpu.cachedMidHTex.Get(), 0, nullptr, mask.constBits(),
                                       UINT(mask.bytesPerLine()), 0);
    }
    gpu.context->UpdateSubresource(gpu.singleEffectCB.Get(), 0, nullptr, &cb, 0, 0);
    ID3D11Buffer *buffers[] = {gpu.singleEffectCB.Get()};
    ID3D11ShaderResourceView *inputs[] = {gpu.cachedSrcSrv.Get(), gpu.cachedTopSrv.Get(),
                                          cb.effect == PathClip ? gpu.cachedMidHSrv.Get() : nullptr};
    gpu.dispatchEffectPass(gpu.transitionCS.Get(), buffers, 1, inputs, 3, gpu.cachedDstUav.Get(), w, h);
    auto out = gpu.readbackTexture2D(gpu.cachedDstTex.Get(), w, h);
    if (gpuMsOut) *gpuMsOut = double(timer.nsecsElapsed())/1e6;
    return out.convertToFormat(QImage::Format_RGB888);
#else
    return {};
#endif
}

QImage GpuShaderPipeline::compositeLayers(const QImage &base, const QImage &top,
                                          GpuBlendMode mode, float opacity,
                                          double *gpuMsOut, QString *errorOut)
{
    if (!supportedImage(base) || !supportedImage(top) || base.size() != top.size()) {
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

    if (baseRgba.isNull() || topRgba.isNull() || !m_impl->ensureGradeTextures(baseRgba)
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
    if (!supportedGradeImage(base) || !supportedGradeImage(top)
        || base.size() != top.size() || !m_impl->initialized) {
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

    if (baseRgba.isNull() || topRgba.isNull() || !m_impl->ensureGradeTextures(baseRgba)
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
    if (!supportedImage(src))
        return {};
    if (fx.isDefault()) {
        if (gpuMsOut) *gpuMsOut = 0.0;
        return src;
    }
    GpuClipChainParams params;
    params.fx = fx;
    params.hasFx = true;
    return runFullClipChain(src, params, gpuMsOut, errorOut);
}

#ifdef Q_OS_WIN
bool GpuShaderPipeline::Impl::uploadRgbaLut(int gridSize, const float *rgba, QString *errorOut)
{
    D3D11_TEXTURE3D_DESC desc{};
    desc.Width = static_cast<UINT>(gridSize);
    desc.Height = static_cast<UINT>(gridSize);
    desc.Depth = static_cast<UINT>(gridSize);
    desc.MipLevels = 1;
    desc.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
    desc.Usage = D3D11_USAGE_IMMUTABLE;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;

    D3D11_SUBRESOURCE_DATA init{};
    init.pSysMem = rgba;
    init.SysMemPitch = static_cast<UINT>(gridSize * 4 * sizeof(float));
    init.SysMemSlicePitch = static_cast<UINT>(gridSize * gridSize * 4 * sizeof(float));

    ComPtr<ID3D11Texture3D> tex;
    ComPtr<ID3D11ShaderResourceView> srv;
    if (FAILED(device->CreateTexture3D(&desc, &init, tex.GetAddressOf()))
        || FAILED(device->CreateShaderResourceView(tex.Get(), nullptr, srv.GetAddressOf()))) {
        if (errorOut) *errorOut = QStringLiteral("Failed to create 3D LUT GPU texture");
        return false;
    }
    lutSrv = srv;
    lutGridSize = gridSize;
    return true;
}

void GpuShaderPipeline::Impl::dispatchFxPasses(ID3D11ShaderResourceView *input, int w, int h,
                                               const GpuFxParams &fx, Surface mid, Surface blur,
                                               ID3D11UnorderedAccessView *output)
{
    // 巨大値 / inf を int にキャストすると UB なので、float のまま上限 20 (GpuFxParams の範囲、
    // 従来の int 側の上限と同じ) に丸めてから ceil / キャストする。非有限はぼかしなし。
    // sigma も同じ値から作り、半径と sigma の組を常に一致させる。
    const float clampedBlur = std::isfinite(fx.blurRadius) ? std::clamp(fx.blurRadius, 0.0f, 20.0f) : 0.0f;
    const bool wantBlur = (clampedBlur > 1e-4f);
    const bool wantSharpen = (!wantBlur && fx.sharpenAmount > 1e-4f);
    const int radius = wantBlur
        ? std::clamp(static_cast<int>(std::ceil(clampedBlur)), 1, 20)
        : (wantSharpen ? 2 : 0);
    const float sigma = wantBlur ? std::max(0.5f, clampedBlur * 0.5f) : 1.0f;

    auto dispatchBlur1D = [&](ID3D11ShaderResourceView *inSrv,
                              ID3D11UnorderedAccessView *outUav,
                              bool horiz) {
        Blur1DCB cb{};
        cb.width = static_cast<uint32_t>(w);
        cb.height = static_cast<uint32_t>(h);
        cb.horizontal = horiz ? 1u : 0u;
        cb.radius = radius;
        cb.sigma = sigma;
        context->UpdateSubresource(blur1DCB.Get(), 0, nullptr, &cb, 0, 0);
        ID3D11Buffer *cbs[1] = {blur1DCB.Get()};
        ID3D11ShaderResourceView *srvs[1] = {inSrv};
        ID3D11UnorderedAccessView *uavs[1] = {outUav};
        context->CSSetShader(blur1DCS.Get(), nullptr, 0);
        context->CSSetConstantBuffers(0, 1, cbs);
        context->CSSetShaderResources(0, 1, srvs);
        context->CSSetUnorderedAccessViews(0, 1, uavs, nullptr);
        context->Dispatch(static_cast<UINT>((w + 15) / 16), static_cast<UINT>((h + 15) / 16), 1);
        ID3D11ShaderResourceView *nullSrvs[1] = {nullptr};
        ID3D11UnorderedAccessView *nullUavs[1] = {nullptr};
        context->CSSetShaderResources(0, 1, nullSrvs);
        context->CSSetUnorderedAccessViews(0, 1, nullUavs, nullptr);
    };

    if (radius > 0) {
        dispatchBlur1D(input, mid.uav, true);
        dispatchBlur1D(mid.srv, blur.uav, false);
    }

    FxPostCB postCb{};
    postCb.width = static_cast<uint32_t>(w);
    postCb.height = static_cast<uint32_t>(h);
    postCb.sharpenAmount = wantSharpen ? fx.sharpenAmount : 0.0f;
    postCb.vignetteStrength = std::clamp(fx.vignetteStrength, 0.0f, 1.0f);
    postCb.vignetteRadius = std::clamp(fx.vignetteRadius, 0.2f, 1.5f);
    postCb.useBlurAsBase = wantBlur ? 1u : 0u;

    context->UpdateSubresource(fxPostCB.Get(), 0, nullptr, &postCb, 0, 0);
    ID3D11Buffer *cbs[1] = {fxPostCB.Get()};
    ID3D11ShaderResourceView *srvs[2] = {
        input,
        (radius > 0) ? blur.srv : input
    };
    ID3D11UnorderedAccessView *uavs[1] = {output};
    context->CSSetShader(fxPostCS.Get(), nullptr, 0);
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
QMutex g_lutMutex;
QCache<QString, PreparedLut> g_preparedLuts{8};

QString lutMtimeKey(const QString &absolute, const QFileInfo &file)
{
#ifdef _WIN32
    const auto nativePath = QDir::toNativeSeparators(absolute).toStdWString();
    WIN32_FILE_ATTRIBUTE_DATA attributes{};
    if (GetFileAttributesExW(nativePath.c_str(), GetFileExInfoStandard, &attributes)
        && !(attributes.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
        const auto &mtime = attributes.ftLastWriteTime;
        const quint64 ticks = (static_cast<quint64>(mtime.dwHighDateTime) << 32)
                            | mtime.dwLowDateTime;
        return QString::number(ticks);
    }
    const std::filesystem::path fsPath(nativePath);
#else
    const std::filesystem::path fsPath(QFile::encodeName(absolute).toStdString());
#endif
    std::error_code ec;
    const auto writeTime = std::filesystem::last_write_time(fsPath, ec);
    if (!ec)
        return QString::number(static_cast<qint64>(writeTime.time_since_epoch().count()));
    return QString::number(file.lastModified().toMSecsSinceEpoch());
}

PreparedLut prepareLut(const QString &path)
{
    const QFileInfo file(path);
    if (!file.isFile())
        return {};
    const QString absolute = QDir::cleanPath(file.absoluteFilePath());
    const qint64 size = file.size();
    QString key = absolute + QLatin1Char('|') + lutMtimeKey(absolute, file)
                + QLatin1Char('|') + QString::number(size);
    // Small LUTs can be rewritten without changing size or mtime. Both caches use this key.
    if (size <= 4096) {
        QFile cube(absolute);
        if (!cube.open(QIODevice::ReadOnly))
            return {};
        const QByteArray bytes = cube.read(size + 1);
        if (bytes.size() != size || cube.error() != QFileDevice::NoError)
            return {};
        quint64 hash = 14695981039346656037ULL; // FNV-1a
        for (const char c : bytes) {
            hash ^= static_cast<quint8>(c);
            hash *= 1099511628211ULL;
        }
        key += QLatin1Char('|') + QString::number(hash, 16);
    }
    {
        QMutexLocker lock(&g_lutMutex);
        if (const auto *hit = g_preparedLuts.object(key))
            return *hit; // QVector shares the immutable payload across eviction.
    }

    const LutData lut = LutImporter::loadCubeFile(absolute);
    if (!lut.isValid() || lut.type != LutType::Cube3D || lut.size > 65
        || lut.table.size() != lut.size * lut.size * lut.size)
        return {};
    for (int c = 0; c < 3; ++c) {
        if (!(std::abs(lut.domainMin[c]) < 1e-4f && std::abs(lut.domainMax[c] - 1.0f) < 1e-4f))
            return {};
    }
    PreparedLut result{key, lut.size, {}};
    result.rgba.reserve(lut.table.size() * 4);
    for (const QVector3D &v : lut.table)
        result.rgba << v.x() << v.y() << v.z() << 1.0f;

    QMutexLocker lock(&g_lutMutex);
    g_preparedLuts.insert(key, new PreparedLut(result));
    return result;
}

PreparedClip prepareClip(const QImage &src, const GpuClipChainParams &params, QString *errorOut,
                         const std::vector<GpuEffectOp> *effects = nullptr, bool rgba64 = false)
{
    PreparedClip clip;
    if (params.hasGrade) {
        clip.grade = params.grade;
        if (clip.grade.lutIntensity > 0.0f && !params.lutCubePath.isEmpty()) {
            clip.lut = prepareLut(params.lutCubePath);
            if (clip.lut.rgba.isEmpty()) {
                if (errorOut) *errorOut = QStringLiteral("Missing or unsupported 3D LUT");
                return {};
            }
        } else {
            clip.grade.lutIntensity = 0.0f; // Never inherit a previous clip's LUT.
        }
        clip.gradeActive = !clip.grade.isDefault() || clip.lut.gridSize > 0;
    }
    if (params.hasFx && !params.fx.isDefault()) {
        clip.fxActive = true;
        clip.fx = params.fx;
    }
    clip.premultiplied = rgba64 && src.format() == QImage::Format_RGBA64_Premultiplied;
    clip.rgba = src.convertToFormat(rgba64 ? QImage::Format_RGBA64 : QImage::Format_RGBA8888);
    // 呼び出し側は有効な src だけを渡すので、null は確保失敗。QImage は投げないのでここで投げる。
    if (clip.rgba.isNull())
        throw std::bad_alloc();
    // Do the alpha scan outside the shared device lock. Fusion always
    // starts with one plane because grade preserves the input alpha.
    if (effects) {
        clip.effects = effects;
        clip.carryAlpha = effects->front().carryAlpha || roto::hasTranslucentPixel(clip.rgba)
            || std::any_of(effects->begin(), effects->end(), [](const auto &op) {
                return op.type == Fx::LensDistortion
                    && (op.transparentEdge || VideoEffectProcessor::isTransparentEdgeFillActive());
            });
    }
    return clip;
}

QMutex g_gpuMutex;
std::unique_ptr<GpuShaderPipeline> g_pipeline;
QString g_lastLutPath;
std::atomic<int> g_consecutiveFailures{0};
std::atomic<bool> g_circuitBroken{false};
std::atomic<bool> g_allowWarp{false};
bool g_injectRemoved = false;
// Set only when the calling thread's last tryGpuRunFullClipChain counted a
// transient failure; deterministic declines leave it false.
thread_local bool g_lastCallTransientFailure = false;

void discardPipeline()
{
    g_pipeline.reset();
    g_lastLutPath.clear();
}

enum class AcquireResult { Ready, Declined, Transient };

// 共有パイプラインを用意する (g_gpuMutex を保持して呼ぶ)。初期化に成功したものだけを g_pipeline に置く。
// Declined: D3D11 デバイスなし (WARP 不許可でハードウェアなしを含む) の決定的な辞退。遮断器に数えない。
// Transient: デバイス作成後の初期化失敗か std::bad_alloc。作りかけはキャッシュせず (次の呼び出しで
// 作り直す)、呼び出し側が null 出力として遮断器に数え、一過性フラグを立てる。
AcquireResult acquireSharedPipelineLocked()
{
    if (g_pipeline)
        return AcquireResult::Ready;
    try {
        auto pipe = std::make_unique<GpuShaderPipeline>();
        if (pipe->initialize(g_allowWarp.load())) {
            g_pipeline = std::move(pipe);
            return AcquireResult::Ready;
        }
        return pipe->initFailure() == GpuShaderPipeline::InitFailure::NoDevice
            ? AcquireResult::Declined : AcquireResult::Transient;
    } catch (const std::bad_alloc &) {
        return AcquireResult::Transient;
    }
}
} // namespace

QImage GpuShaderPipeline::Impl::runPrepared(const PreparedClip &clip, double *gpuMsOut, QString *errorOut)
{
#ifdef Q_OS_WIN
    if (clip.lut.gridSize) {
        // A view owns its texture and may only be reused on this device.
        if (auto *view = uploadedLuts.object(clip.lut.key)) {
            lutSrv = *view;
            lutGridSize = clip.lut.gridSize;
        } else {
            if (!uploadRgbaLut(clip.lut.gridSize, clip.lut.rgba.constData(), errorOut))
                return {};
            uploadedLuts.insert(clip.lut.key, new ComPtr<ID3D11ShaderResourceView>(lutSrv));
        }
    }

    if (clip.effects)
        return runEffects(clip.rgba, *clip.effects, gpuMsOut, errorOut, &clip);

    QElapsedTimer timer;
    timer.start();
    const bool rgba64 = clip.rgba.format() == QImage::Format_RGBA64;
    const bool ready = rgba64 ? uploadTexture2D16(clip.rgba, clip.fxActive)
                              : ensureGradeTextures(clip.rgba) && (!clip.fxActive || ensureAuxTextures(clip.rgba.size()));
    if (!ready) {
        if (errorOut) *errorOut = QStringLiteral("Failed to allocate GPU clip textures");
        return {};
    }
    const int w = clip.rgba.width();
    const int h = clip.rgba.height();
    Surface input{cachedSrcTex.Get(), cachedSrcSrv.Get(), nullptr};
    Surface output{cachedDstTex.Get(), cachedDstSrv.Get(), cachedDstUav.Get()};
    Surface mid{cachedMidHTex.Get(), cachedMidHSrv.Get(), cachedMidHUav.Get()};
    Surface blur{cachedBlurTex.Get(), cachedBlurSrv.Get(), cachedBlurUav.Get()};
    if (rgba64) {
        input = pool16.src.view();
        output = pool16.dst.view();
        mid = pool16.fxMid.view();
        blur = pool16.fxTmp.view();
    }
    if (clip.gradeActive) {
        // After grading, the 16-bit upload surface is free for the FX result.
        // The 8-bit upload surface has no UAV, so keep using the blend scratch.
        const Surface graded = clip.fxActive && !rgba64
            ? Surface{cachedTopTex.Get(), cachedTopSrv.Get(), cachedTopUav.Get()} : output;
        dispatchGradePass(input.srv, graded.uav, w, h, clip.grade);
        if (clip.fxActive && rgba64)
            output = input;
        input = graded;
    }
    if (clip.fxActive)
        dispatchFxPasses(input.srv, w, h, clip.fx, mid, blur, output.uav);

    QImage out = rgba64 ? readbackTexture2D16(output.tex, clip.premultiplied)
                        : readbackTexture2D(output.tex, w, h);
    if (out.isNull() && errorOut) *errorOut = QStringLiteral("GPU clip readback failed");
    if (gpuMsOut) *gpuMsOut = static_cast<double>(timer.nsecsElapsed()) / 1e6;
    return out;
#else
    Q_UNUSED(clip); Q_UNUSED(gpuMsOut); Q_UNUSED(errorOut);
    return {};
#endif
}

QImage GpuShaderPipeline::runFullClipChain16(const QImage &src, const GpuClipChainParams &params,
                                              double *gpuMsOut, QString *errorOut)
{
    if (gpuMsOut) *gpuMsOut = 0.0;
    if (!validClip16(src, params.grade, params.fx) || !isInitialized())
        return {};
    try {
        const auto clip = prepareClip(src, params, errorOut, nullptr, true);
        if (clip.rgba.isNull())
            return {};
        return clip.identity() ? src : m_impl->runPrepared(clip, gpuMsOut, errorOut);
    } catch (const std::bad_alloc &) {
        if (errorOut) *errorOut = QStringLiteral("GPU clip allocation failed");
        return {};
    }
}

QImage GpuShaderPipeline::runFullClipChain(const QImage &src, const GpuClipChainParams &params,
                                            double *gpuMsOut, QString *errorOut)
{
    if (gpuMsOut) *gpuMsOut = 0.0;
    if (!supportedImage(src))
        return {};
    PreparedClip clip;
    try {
        clip = prepareClip(src, params, errorOut);
    } catch (const std::bad_alloc &) {
        if (errorOut) *errorOut = QStringLiteral("GPU clip preparation allocation failed");
        return {};
    }
    if (clip.rgba.isNull() || clip.identity())
        return clip.rgba;
    if (!isInitialized()) {
        if (errorOut) *errorOut = QStringLiteral("GpuShaderPipeline not initialized");
        return {};
    }
    return m_impl->runPrepared(clip, gpuMsOut, errorOut);
}

#ifdef Q_OS_WIN
bool GpuShaderPipeline::Impl::dispatchGaussian(const QSize &size, ID3D11ShaderResourceView *input,
                                               ID3D11UnorderedAccessView *output, double sigma,
                                               QString *errorOut)
{
    // カーネルは CPU (applyGaussianBlur) と同じ double 計算で正規化してから float にする。
    const int kr = std::max(1, static_cast<int>(std::ceil(sigma * 3.0)));
    const int taps = kr * 2 + 1;
    if (taps > kMaxGaussTaps) {
        if (errorOut) *errorOut = QStringLiteral("GaussianBlur kernel too large");
        return false;
    }
    GaussCB cb{};
    cb.width = static_cast<uint32_t>(size.width());
    cb.height = static_cast<uint32_t>(size.height());
    cb.kernelRadius = kr;
    // ホストの確保失敗 (std::bad_alloc) は外に出さず null を返す。共有パイプ経由なら
    // runSharedEffect が一過性の失敗として遮断器に数え、呼び出し側は CPU に落ちる。
    try {
        std::vector<double> kernel(static_cast<std::size_t>(taps));
        double kernelSum = 0.0;
        const double denom = 2.0 * sigma * sigma;
        for (int i = -kr; i <= kr; ++i) {
            const double weight = std::exp(-(i * i) / denom);
            kernel[static_cast<std::size_t>(i + kr)] = weight;
            kernelSum += weight;
        }
        for (int k = 0; k < taps; ++k)
            cb.weights[k] = static_cast<float>(kernel[static_cast<std::size_t>(k)] / kernelSum);
    } catch (const std::bad_alloc &) {
        if (errorOut) *errorOut = QStringLiteral("GaussianBlur kernel allocation failed");
        return false;
    }

    if (!ensureFloatTextures(size)) {
        if (errorOut) *errorOut = QStringLiteral("Failed to allocate GPU GaussianBlur textures");
        return false;
    }
    const int w = size.width();
    const int h = size.height();
    context->UpdateSubresource(gaussCB.Get(), 0, nullptr, &cb, 0, 0);
    ID3D11Buffer *cbs[1] = {gaussCB.Get()};
    ID3D11ShaderResourceView *hSrvs[1] = {input};
    dispatchEffectPass(gaussHCS.Get(), cbs, 1, hSrvs, 1, cachedFloatAUav.Get(), w, h);
    ID3D11ShaderResourceView *vSrvs[1] = {cachedFloatASrv.Get()};
    dispatchEffectPass(gaussVCS.Get(), cbs, 1, vSrvs, 1, output, w, h);

    return true;
}

bool GpuShaderPipeline::Impl::dispatchBloom(const QSize &size, ID3D11ShaderResourceView *input,
                                            ID3D11UnorderedAccessView *output, const GpuEffectOp &op,
                                            QString *errorOut)
{
    const bool glow = op.type == Fx::Glow;
    const double threshold = std::clamp(op.param1, 0.0, 255.0);
    const int blurRadius = int(std::round(std::clamp(op.param2, 0.0, glow ? 50.0 : 80.0)));
    const double intensity = std::min(op.param3, glow ? 3.0 : 2.0);
    BloomCB cb{};
    cb.width = static_cast<uint32_t>(size.width());
    cb.height = static_cast<uint32_t>(size.height());
    cb.radius = blurRadius;
    cb.additive = glow ? 1u : 0u;
    cb.intensity = static_cast<float>(intensity);
    // luma709 (VideoEffect.cpp) > t の判定。K = 2126 r + 7152 g + 722 b (= luma * 10000、厳密な整数) が
    // tieK と異なる画素はシェーダが K と tieK の大小で決める。K == tieK の画素は CPU と同じ double 式で
    // ここで判定して表にする。
    const long long tieK = std::llround(threshold * 10000.0);
    cb.tieK = static_cast<uint32_t>(tieK);
    BloomTieCB tie{};
    for (int r = 0; r < 256; ++r) {
        for (int g = 0; g < 256; ++g) {
            const long long rem = tieK - 2126LL * r - 7152LL * g;
            if (rem < 0)
                break;
            if (rem % 722 != 0 || rem / 722 > 255)
                continue;
            const int b = static_cast<int>(rem / 722);
            if (0.2126 * r + 0.7152 * g + 0.0722 * b > threshold) {
                const int idx = r * 256 + g;
                tie.bits[idx >> 5] |= 1u << (idx & 31);
            }
        }
    }

    if (!ensureFloatTextures(size)) {
        if (errorOut) *errorOut = QStringLiteral("Failed to allocate GPU Bloom/Glow textures");
        return false;
    }
    const int w = size.width();
    const int h = size.height();
    context->UpdateSubresource(bloomCB.Get(), 0, nullptr, &cb, 0, 0);
    context->UpdateSubresource(bloomTieCB.Get(), 0, nullptr, &tie, 0, 0);

    ID3D11Buffer *brightCbs[2] = {bloomCB.Get(), bloomTieCB.Get()};
    ID3D11ShaderResourceView *brightSrvs[1] = {input};
    dispatchEffectPass(bloomBrightCS.Get(), brightCbs, 2, brightSrvs, 1, cachedFloatAUav.Get(), w, h);

    ID3D11Buffer *cbs[1] = {bloomCB.Get()};
    if (blurRadius > 0) {
        const int passes = glow ? 1 : 3; // 横 A->B、縦 B->A
        ID3D11ShaderResourceView *aSrvs[1] = {cachedFloatASrv.Get()};
        ID3D11ShaderResourceView *bSrvs[1] = {cachedFloatBSrv.Get()};
        for (int pass = 0; pass < passes; ++pass) {
            cb.horizontal = 1u;
            context->UpdateSubresource(bloomCB.Get(), 0, nullptr, &cb, 0, 0);
            dispatchEffectPass(boxBlurCS.Get(), cbs, 1, aSrvs, 1, cachedFloatBUav.Get(), w, h);
            cb.horizontal = 0u;
            context->UpdateSubresource(bloomCB.Get(), 0, nullptr, &cb, 0, 0);
            dispatchEffectPass(boxBlurCS.Get(), cbs, 1, bSrvs, 1, cachedFloatAUav.Get(), w, h);
        }
    }

    ID3D11ShaderResourceView *compSrvs[2] = {input, cachedFloatASrv.Get()};
    dispatchEffectPass(bloomCompositeCS.Get(), cbs, 1, compSrvs, 2, output, w, h);

    return true;
}

namespace {
// For nonnegative sample coordinates, std::round(p + delta) is p plus
// floor(delta) or its successor. Just below a half tie the addition itself
// can round to the tie once p is large enough. Store that transition too.
// Negative sample coordinates clamp to zero regardless of the tie direction.
int packedOffset(double delta)
{
    const int base = int(std::floor(delta));
    int lo = std::max(0, -base), hi = 8192;
    if (delta - base >= 0.5)
        hi = lo;
    else if (std::round(8191 + delta) == 8191 + base)
        lo = hi;
    while (lo < hi) {
        const int mid = (lo + hi) / 2;
        if (std::round(mid + delta) > mid + base)
            hi = mid;
        else
            lo = mid + 1;
    }
    return (lo << 8) | (base + 100);
}

// Zoom is separable. Compute only (w+h)*(steps+1) coordinates in double,
// preserving std::round at half pixels even for fractional amounts.
QImage zoomCoordinates(int w, int h, int steps, double amount)
{
    QImage table(std::max(w, h), steps + 1, QImage::Format_RGBA8888);
    if (table.isNull()) return {};
    table.fill(0);
    for (int i = 0; i <= steps; ++i) {
        const double scale = 1.0 - (amount / 50.0) * (double(i) / steps);
        uchar *row = table.scanLine(i);
        for (int axis = 0; axis < 2; ++axis) {
            const double center = (axis ? h : w) * 0.5;
            for (int j = 0; j < (axis ? h : w); ++j) {
                const int q = int(std::round(center + (j - center) * scale));
                row[4 * j + 2 * axis] = uchar(q & 255);
                row[4 * j + 2 * axis + 1] = uchar(q >> 8);
            }
        }
    }
    return table;
}

// A one-pixel sampling error can exceed the RGB tolerance at a hard edge.
// Only recompute pixels whose Q30 rotation straddled a rounding boundary.
void repairSpinTies(QImage &out, const QImage &rgba, int steps, double arc)
{
    const int w = out.width(), h = out.height();
    const double cx = w * 0.5, cy = h * 0.5;
    for (int y = 0; y < h; ++y) {
        auto *row = reinterpret_cast<QRgb *>(out.scanLine(y));
        for (int x = 0; x < w; ++x) {
            if (row[x] != qRgba(255, 0, 255, 0)) continue;
            const double vx = x - cx, vy = y - cy;
            const double r = std::sqrt(vx * vx + vy * vy);
            const double base = std::atan2(vy, vx);
            int red = 0, green = 0, blue = 0, alpha = 0;
            for (int i = -steps; i <= steps; ++i) {
                const double a = base + arc * i / steps;
                const int sx = std::clamp(int(std::round(cx + std::cos(a) * r)), 0, w - 1);
                const int sy = std::clamp(int(std::round(cy + std::sin(a) * r)), 0, h - 1);
                const uchar *p = rgba.constScanLine(sy) + 4 * sx;
                red += p[0] * p[3];
                green += p[1] * p[3];
                blue += p[2] * p[3];
                alpha += p[3];
            }
            row[x] = alpha ? qRgba((red + alpha / 2) / alpha, (green + alpha / 2) / alpha,
                                   (blue + alpha / 2) / alpha, (alpha + steps) / (2 * steps + 1)) : 0;
        }
    }
}

// For an even integer Rec.709 sum and fixed red byte there is at most
// one matching (green, blue), so one bit per red resolves CPU double ties.
template<class F>
void forLumaTie(int y, F visit)
{
    for (int r = 0; r < 256; ++r) {
        // 3576*g + 361*b = y/2 - 1063*r. 138 is the inverse
        // of 3576 modulo 361, whose period exceeds the byte range.
        const int gb = y / 2 - 1063 * r;
        if (gb < 0) break;
        const int g = (gb * 138) % 361;
        const int b = (gb - 3576 * g) / 361;
        if (g > 255 || b < 0 || b > 255) continue;
        const double luma = 0.2126 * r + 0.7152 * g + 0.0722 * b;
        visit(r, luma);
    }
}

void packLumaBounds(SingleEffectCB &cb, const GpuEffectOp &op)
{
    const bool solar = op.type == Fx::Solarize;
    const bool threshold = op.type == Fx::Threshold || solar;
    constexpr double units = 2550000;
    const double lower = std::clamp(std::min(op.param1, op.param2), 0.0, 1.0);
    const double upper = std::clamp(std::max(op.param1, op.param2), 0.0, 1.0);
    cb.amount = float(lower * units);
    cb.radius = float(upper * units);
    cb.softness = float(std::clamp(op.param3, 0.0, 0.5) * units);
    if (threshold) {
        cb.amount = float(std::clamp(op.param1, 0.0, 255.0) * 10000);
        cb.softness = 0;
    }
    if (cb.softness > 0) return;
    for (int edge = 0; edge < (threshold ? 1 : 2); ++edge) {
        const float y = edge == 0 ? cb.amount : cb.radius;
        if (y != std::floor(y) || (int(y) & 1)) continue;
        forLumaTie(int(y), [&](int r, double luma) {
            const double cutoff = std::clamp(op.param1, 0.0, 255.0);
            const bool selected = threshold ? (solar ? luma > cutoff : luma >= cutoff)
                                            : luma / 255.0 >= lower && luma / 255.0 <= upper;
            if (selected)
                cb.lumaTies[edge][r / 32] |= 1u << (r % 32);
        });
    }
}

using WarpTable = std::array<int, 8192>;

// On the unrotated half-pixel grid a squared-distance equality can
// round either way in the CPU's two square roots. Index exceptions by
// twice the absolute X/Y offsets (0..30) and the red byte.
void packDotTies(int size, WarpTable &table)
{
    const double maxRadius = size * 0.7071067811865476;
    for (int x = 0; x <= size; ++x) {
        for (int y = 0; y <= x; ++y) {
            const double d2 = (x*x + y*y)*0.25;
            const double sum = 2550000 - 5100000*d2/(size*size);
            if (sum != std::floor(sum) || (int(sum) & 1)) continue;
            forLumaTie(int(sum), [&](int r, double luma) {
                if (std::sqrt(d2) > std::sqrt(std::clamp(1-luma/255, 0.0, 1.0))*maxRadius)
                    table[(x*31+y)*8+r/32] |= 1u << (r%32);
            });
        }
    }
}

// At fixed chroma the HSV wheel has 6*span distinct RGB triples per
// minimum channel value. Their spacing is >= 60/255 degrees, so at most
// one triple can be within 0.01 degrees of each boundary. Ask Qt about
// just those candidates, including the wrap at red and inclusive ties.
void packLeaveColor(SingleEffectCB &cb, const GpuEffectOp &op, WarpTable &table)
{
    const double hue = std::max(0.0, double(op.keyColor.hsvHueF()) * 360);
    const double tolerance = std::clamp(op.param1, 0.0, 1.0) * 180;
    cb.radius = float(hue);
    cb.invFalloff = float(tolerance);
    cb.amount = float(std::clamp(op.param2, 0.0, 1.0));
    for (int edge = 0; edge < 2; ++edge) {
        const double boundary = hue + (edge ? tolerance : -tolerance) + 360;
        for (int span = 1; span < 256; ++span) {
            const int index = int(std::round(boundary * span / 60));
            if (std::abs(index * 60.0 / span - boundary) > 0.011) continue;
            const int sector = (index / span) % 6;
            const int t = index % span;
            const int wheel[] = {span, span-t, 0, 0, t, span};
            for (int lo = 0; lo + span <= 255; ++lo) {
                const QColor c(lo + wheel[sector], lo + wheel[(sector+4)%6], lo + wheel[(sector+2)%6]);
                const double d = std::abs(double(c.hsvHueF())*360 - hue);
                if (std::min(d, 360-d) <= tolerance)
                    table[(edge*256+span)*8+lo/32] |= 1u << (lo%32);
            }
        }
    }
}

// Use the CPU byte transfer curves so bucket boundaries and half ties are
// identical even when several tone operations are chained.
void packTone(SingleEffectCB &cb, const GpuEffectOp &op)
{
    const auto unit = [](double v) { return std::clamp(v, 0.0, 1.0); };
    cb.keyRgb[0] = float(op.keyColor.red());
    cb.keyRgb[1] = float(op.keyColor.green());
    cb.keyRgb[2] = float(op.keyColor.blue());
    const auto percent = [](double v) { return std::clamp(v, -100.0, 100.0); };
    auto curve = [&](auto value) {
        for (int i = 0; i < 256; ++i)
            cb.toneLut[i/4][i%4] = int(std::clamp(std::round(value(i)), 0.0, 255.0));
    };
    switch (op.type) {
    case Fx::Curves: {
        const auto lut = videoeffect::curvesLut(op.param1, op.param2, op.param3);
        for (int i = 0; i < 256; ++i) cb.toneLut[i/4][i%4] = lut[i];
        break;
    }
    case Fx::Exposure: {
        const double gain = std::pow(2.0, std::clamp(op.param1, -5.0, 5.0));
        curve([&](int i) { return i * gain; });
        break;
    }
    case Fx::BrightnessContrast: {
        const double offset = percent(op.param1) * 2.55;
        const double c = (100.0 + percent(op.param2)) / 100;
        curve([&](int i) { return (((i+offset)/255 - 0.5)*(c*c) + 0.5)*255; });
        break;
    }
    case Fx::Posterize: {
        const double n = std::clamp(std::round(op.param1), 2.0, 256.0);
        curve([&](int i) { return std::floor(i/(256/n)) * (255/(n-1)); });
        break;
    }
    case Fx::Levels: {
        const double black = std::clamp(std::round(op.param1), 0.0, 254.0);
        const double white = std::clamp(std::round(op.param2), black+1, 255.0);
        const double gamma = std::clamp(op.param3, 0.1, 5.0);
        const double scale = 1/(white-black);
        curve([&](int i) { return std::pow(std::clamp((i-black)*scale, 0.0, 1.0), gamma)*255; });
        break;
    }
    case Fx::HueSaturation:
        cb.effect = HueSat;
        cb.amount = float(std::clamp(op.param1, -180.0, 180.0)/360);
        cb.radius = float((100+percent(op.param2))/100);
        cb.invFalloff = float(percent(op.param3)/100);
        break;
    case Fx::BlackWhite:
        cb.effect = Mono;
        cb.keyRgb[0] = float(op.param1);
        cb.keyRgb[1] = float(op.param2);
        cb.keyRgb[2] = float(op.param3);
        break;
    case Fx::Threshold: cb.effect = Cutoff; packLumaBounds(cb, op); break;
    case Fx::Sepia: cb.effect = SepiaTone; break;
    case Fx::Grayscale: cb.effect = Gray; break;
    case Fx::Invert: cb.effect = Negative; break;
    case Fx::Tint:
        cb.effect = TintTone;
        cb.amount = float(std::clamp(op.param1, 0.0, 1.0));
        break;
    case Fx::ChannelMixer:
        cb.effect = Mixer;
        cb.keyRgb[0] = float(std::clamp(op.param1, 0.0, 200.0)/100);
        cb.keyRgb[1] = float(std::clamp(op.param2, 0.0, 200.0)/100);
        cb.keyRgb[2] = float(std::clamp(op.param3, 0.0, 200.0)/100);
        break;
    case Fx::Tritone: cb.effect = ThreeTone; cb.amount = float(unit(op.param1)); break;
    case Fx::PhotoFilter: cb.effect = Photo; cb.amount = float(unit(op.param1/100)); break;
    case Fx::Solarize: cb.effect = Solar; packLumaBounds(cb, op); break;
    case Fx::BroadcastSafe: cb.effect = Broadcast; cb.amount = float(112*unit(op.param2)); break;
    case Fx::LeaveColor: cb.effect = Leave; break;
    case Fx::Scanlines:
        cb.effect = Scan;
        cb.steps = int(std::clamp(std::round(op.param1), 2.0, 20.0));
        cb.amount = float(unit(op.param2)*unit(op.param3));
        break;
    case Fx::Halftone:
        cb.effect = Dots;
        cb.steps = int(std::clamp(std::round(op.param1), 2.0, 30.0));
        break;
    case Fx::Mirror: cb.effect = Reflect; cb.steps = int(std::round(op.param1)); break;
    case Fx::Flip: cb.effect = FlipAxes; cb.steps = int(std::round(std::clamp(op.param1, 0.0, 2.0))); break;
    case Fx::Fill: cb.effect = SolidFill; cb.amount = float(unit(op.param1)); break;
    case Fx::GradientRamp:
        cb.effect = Ramp;
        cb.steps = std::trunc(op.param1) == 1;
        cb.amount = float(unit(op.param3));
        break;
    default: break;
    }
}
} // namespace

bool GpuShaderPipeline::Impl::dispatchSingle(const QSize &size, ID3D11ShaderResourceView *input,
                                             Surface output, Surface scratch, const GpuEffectOp &op,
                                             bool repairSpin, quint32 grainSeed, QString *errorOut)
{
    const int w = size.width(), h = size.height();
    double amount = op.param1;
    const double radius = op.type == Fx::Vignette ? op.param2 : 0;
    SingleEffect effect;
    auto *shader = singleEffectCS.Get();
    switch (op.type) {
    case Fx::Noise:
    case Fx::GlitchVHS:
    case Fx::FilmGrain:
        if (!compileEffect(kNoiseHlsl, noiseCS, errorOut)) return false;
        shader = noiseCS.Get();
        effect = op.type == Fx::Noise ? AddNoise : op.type == Fx::GlitchVHS ? Glitch : Grain;
        break;
    case Fx::DisplacementMap:
    case Fx::FractalNoiseGen:
        if (!compileEffect(kFractalHlsl, fractalCS, errorOut)) return false;
        shader = fractalCS.Get();
        effect = op.type == Fx::DisplacementMap ? Displace : Fractal;
        break;
    case Fx::LogToRec709:
    case Fx::PolarCoordinates:
    case Fx::CornerPinSimple:
    case Fx::MotionTile:
        if (!compileEffect(kMappedEffectHlsl, mappedCS, errorOut)) return false;
        shader = mappedCS.Get();
        effect = op.type == Fx::LogToRec709 ? Log709 : op.type == Fx::MotionTile ? Tile : GatherIndices;
        break;
    case Fx::WarpWave:
    case Fx::WarpRipple:
    case Fx::WarpSpherize:
    case Fx::WarpFisheye:
    case Fx::WarpPinch:
        if (!compileEffect(kWarpDistortionHlsl, distortionCS, errorOut)) return false;
        shader = distortionCS.Get();
        effect = op.type == Fx::WarpWave ? RowWave : op.type == Fx::WarpRipple ? DiskRipple
               : op.type == Fx::WarpSpherize ? Sphere : op.type == Fx::WarpFisheye ? Fish : Pinch;
        break;
    case Fx::Curves:
    case Fx::Exposure:
    case Fx::BrightnessContrast:
    case Fx::HueSaturation:
    case Fx::Levels:
    case Fx::BlackWhite:
    case Fx::Sepia:
    case Fx::Grayscale:
    case Fx::Invert:
    case Fx::Posterize:
    case Fx::Threshold:
    case Fx::ChannelMixer:
    case Fx::Tritone:
    case Fx::PhotoFilter:
    case Fx::Solarize:
    case Fx::BroadcastSafe:
    case Fx::LeaveColor:
    case Fx::Scanlines:
    case Fx::Mirror:
    case Fx::Flip:
    case Fx::Fill:
    case Fx::Halftone:
    case Fx::GradientRamp:
    case Fx::Tint:
        if (!compileEffect(kToneHlsl, toneCS, errorOut)) return false;
        shader = toneCS.Get();
        effect = ToneLut; // packTone selects the arithmetic modes.
        break;
    case Fx::DirectionalBlur:
        if (!compileEffect(kDirectionalBlurHlsl, directionalCS, errorOut)) return false;
        shader = directionalCS.Get();
        effect = Directional;
        amount = std::min(op.param2, 100.0);
        break;
    case Fx::Emboss:
        if (!compileEffect(kEmbossHlsl, embossCS, errorOut)) return false;
        shader = embossCS.Get();
        effect = Relief;
        amount = std::min(op.param2, 5.0);
        break;
    case Fx::WaveWarp:
        if (!compileEffect(kWaveWarpHlsl, waveCS, errorOut)) return false;
        shader = waveCS.Get();
        effect = Wave;
        amount = std::min(amount, 100.0);
        break;
    case Fx::Ripple:
        if (!compileEffect(kRippleHlsl, rippleCS, errorOut)) return false;
        shader = rippleCS.Get();
        effect = Ripple;
        amount = std::min(amount, 100.0);
        break;
    case Fx::ChromaKey:
    case Fx::LumaKey:
    case Fx::ColorKey:
        if (!compileEffect(kKeyHlsl, keyCS, errorOut)) return false;
        shader = keyCS.Get();
        effect = op.type == Fx::ChromaKey ? Chroma : op.type == Fx::LumaKey ? Luma : Color;
        break;
    case Fx::Bulge:
    case Fx::Twirl:
        if (!compileEffect(kRadialWarpHlsl, radialWarpCS, errorOut)) return false;
        shader = radialWarpCS.Get();
        effect = op.type == Fx::Bulge ? Bulge : Twirl;
        break;
    case Fx::Vibrance:
        if (!compileEffect(kVibranceHlsl, vibranceCS, errorOut)) return false;
        shader = vibranceCS.Get();
        effect = Vibrance;
        amount = std::clamp(amount, -100.0, 100.0) / 100;
        break;
    case Fx::Blur: effect = BoxBlur; amount = std::max(amount, 1.0); break;
    case Fx::Mosaic: effect = Mosaic; amount = std::max(amount, 2.0); break;
    case Fx::Sharpen: effect = Sharpen; break;
    case Fx::Vignette: effect = Vignette; break;
    case Fx::RadialBlur:
        effect = std::trunc(op.param2) == 1 ? Zoom : Spin;
        amount = std::min(amount, 50.0);
        break;
    case Fx::RGBSplit: effect = Split; amount = 0; break;
    case Fx::FindEdges: effect = Edges; amount = std::min(amount, 2.0); break;
    case Fx::LensDistortion: effect = Lens; amount = 0; break;
    default: return false;
    }
    SingleEffectCB cb{};
    cb.width = w;
    cb.height = h;
    cb.effect = effect;
    if (effect == BoxBlur || effect == Mosaic)
        cb.steps = static_cast<int>(amount); // truncate before conversion to float
    cb.amount = float(amount);
    // Preserve the radius < 1 test even when the double rounds up to 1.0f.
    cb.radius = radius < 1.0 ? std::min(float(radius), std::nextafter(1.0f, 0.0f)) : 1.0f;
    cb.invFalloff = radius < 1.0 ? float(1.0 / (1.0 - radius)) : 0.0f;
    constexpr double pi = 3.14159265358979323846;
    ComPtr<ID3D11Texture2D> tableTex;
    ComPtr<ID3D11ShaderResourceView> tableSrv;
    auto storePair = [](float *pair, double value) {
        pair[0] = float(value);
        pair[1] = float(value - pair[0]);
    };
    const bool usesTable = effect == Fractal || effect == Displace
        || effect == RowWave || effect == Wave || effect == Ripple || (effect == Vibrance && amount > 0)
        || op.type == Fx::LeaveColor || (op.type == Fx::Halftone && op.param2 == 0);
    if (usesTable && !warpCB) {
        D3D11_BUFFER_DESC desc{};
        desc.ByteWidth = sizeof(WarpTable);
        desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        if (FAILED(device->CreateBuffer(&desc, nullptr, warpCB.GetAddressOf()))) {
            if (errorOut) *errorOut = QStringLiteral("GPU warp buffer allocation failed");
            return false;
        }
    }
    if (effect == AddNoise) {
        cb.steps = int(amount);
    } else if (effect == Glitch) {
        cb.steps = int(std::round(op.param2));
        cb.lumaTies[0][0] = unsigned(std::round(op.param3));
        cb.horizontal = std::max(1, int(std::round(w * 0.25 * amount)));
        cb.radius = float(std::max(1.0, std::round(3 * amount)));
    } else if (effect == Grain) {
        cb.steps = int(std::round(op.param2));
        cb.radius = float(op.param3);
        cb.lumaTies[0][0] = grainSeed;
    } else if (effect == Fractal || effect == Displace) {
        static const auto perm = FractalNoise::permutation(1337);
        std::memcpy(cb.toneLut, perm.data(), sizeof(cb.toneLut));
        WarpTable table{};
        auto put = [&](int i, double value) {
            std::memcpy(table.data() + 2*i, &value, sizeof(value));
        };
        const double frequency = effect == Fractal ? amount : 4.0;
        cb.steps = effect == Fractal ? int(op.param2) : 5;
        put(0, frequency / w);
        put(1, frequency / h);
        put(2, effect == Fractal ? op.param3 * frequency * 0.25 : 0);
        put(3, 1.0 / (2.0 - std::ldexp(2.0, -cb.steps)));
        if (effect == Displace) {
            cb.horizontal = int(op.param3);
            put(4, 0.2126);
            put(5, 0.7152);
            put(6, 0.0722);
            for (int i = 0; i < 256; ++i) {
                const double m = i / 255.0 * 2.0 - 1.0;
                put(8 + 2*i, m * amount);
                put(9 + 2*i, m * op.param2);
            }
        }
        context->UpdateSubresource(warpCB.Get(), 0, nullptr, table.data(), 0, 0);
    } else if (effect == ToneLut) {
        packTone(cb, op);
        if (cb.effect == Leave) {
            WarpTable ties{};
            packLeaveColor(cb, op, ties);
            context->UpdateSubresource(warpCB.Get(), 0, nullptr, ties.data(), 0, 0);
        } else if (cb.effect == Dots || cb.effect == Ramp) {
            const double angle = op.param2 * pi / 180.0;
            const double dx = std::cos(angle), dy = std::sin(angle);
            cb.cx = (w-1)*0.5f;
            cb.cy = (h-1)*0.5f;
            if (cb.effect == Dots) {
                storePair(cb.lensLinear, dx);
                storePair(cb.lensLinear+2, dy);
                if (op.param2 == 0) {
                    cb.horizontal = 1;
                    WarpTable ties{};
                    packDotTies(cb.steps, ties);
                    context->UpdateSubresource(warpCB.Get(), 0, nullptr, ties.data(), 0, 0);
                }
            } else if (cb.steps == 1) {
                cb.invFalloff = float(1/std::max(1e-9, std::hypot(double(cb.cx), double(cb.cy))));
            } else {
                const double x = (w-1)*dx, y = (h-1)*dy;
                cb.dx = float(dx);
                cb.dy = float(dy);
                cb.radius = float(std::min(0.0,x)+std::min(0.0,y));
                cb.invFalloff = float(1/std::max(1e-9, std::abs(x)+std::abs(y)));
            }
        }
    } else if (effect == Log709) {
        const int camera = int(std::round(op.param1));
        cb.steps = int(std::round(op.param3));
        const float gain = std::exp2(float(op.param2));
        for (int i = 0; i < 256; ++i) {
            const float v = videoeffect::decodeCameraLog(i/255.f, camera)*gain;
            std::memcpy(&cb.toneLut[i/4][i%4], &v, sizeof(v));
        }
        // Apply the reference gamut transform to each basis vector.
        cb.lensCenter[0] = cb.lensLinear[1] = cb.lensQuartic[2] = 1;
        for (float *col : {cb.lensCenter, cb.lensLinear, cb.lensQuartic})
            VideoEffectProcessor::logToRec709Gamut(camera, col[0], col[1], col[2]);
    } else if (effect == Tile) {
        cb.steps = int(std::round(amount));
        cb.horizontal = int(std::round(op.param2));
        cb.amount = float(std::round(op.param3));
    } else if (effect == GatherIndices) {
        const bool polar = op.type == Fx::PolarCoordinates;
        auto &map = polar ? polarMap : cornerMap;
        if (!map.srv || map.size != size || map.a != amount || map.b != op.param2) {
            const QImage indices = polar
                ? videoeffect::polarIndices(size, int(std::round(amount)), op.param2)
                : videoeffect::cornerPinIndices(size, amount/200, op.param2/200);
            if (indices.isNull() || !createTexture2D(indices, tableTex, tableSrv)) {
                if (errorOut) *errorOut = QStringLiteral("GPU source index upload failed");
                return false;
            }
            map = {size, amount, op.param2, tableSrv};
        }
        tableSrv = map.srv;
    } else if (effect == RowWave) {
        WarpTable table{};
        const double frequency = 2*pi*op.param2/h, phase = 2*pi*op.param3;
        for (int y = 0; y < h; ++y) {
            const double offset = amount*std::sin(y*frequency+phase);
            int first = int(std::ceil(offset));
            // Match the double subtraction at the exclusive right edge.
            if (offset < 0 && w+first-1-offset >= w) --first;
            const int fraction = std::clamp(int((first-offset)*4194304), 0, 4194303);
            table[y] = ((first+100) << 22) | fraction;
        }
        context->UpdateSubresource(warpCB.Get(), 0, nullptr, table.data(), 0, 0);
    } else if (effect == DiskRipple || effect == Sphere || effect == Fish || effect == Pinch) {
        const int side = std::min(w,h);
        const double r = side*(effect == Fish ? 0.5 : effect == DiskRipple ? op.param3 : op.param2);
        cb.cx = w*0.5f;
        cb.cy = h*0.5f;
        cb.radius = float(r);
        cb.steps = int(std::ceil(4*r*r)); // exclusive squared radius, in half pixels
        storePair(cb.lensCenter, r);
        if (effect == DiskRipple) storePair(cb.lensLinear, 2*pi*op.param2/side);
        if (effect == Fish) cb.amount = float(1+amount);
        if (effect == Pinch) cb.amount = float(1/(1+amount));
    } else if (effect == Chroma || effect == Color) {
        cb.keyRgb[0] = float(op.keyColor.red());
        cb.keyRgb[1] = float(op.keyColor.green());
        cb.keyRgb[2] = float(op.keyColor.blue());
        if (effect == Chroma) {
            // Squared byte distances are exact integers. Round the exclusive
            // bounds up before narrowing, including the soft band's far edge.
            auto bound = [](double v) {
                v = std::clamp(v, 0.0, 442.0);
                const double d2 = std::floor(v * v);
                return float(d2 + (std::sqrt(d2) < v ? 1 : 0));
            };
            cb.keyBounds[0] = bound(amount);
            cb.keyBounds[1] = bound(amount + op.param2);
            cb.softness = float(op.param2);
        } else {
            cb.amount = float(std::clamp(amount, 0.0, 1.0));
            cb.softness = float(std::clamp(op.param2, 0.0, 0.5));
        }
    } else if (effect == Luma) {
        packLumaBounds(cb, op);
    } else if (effect == Bulge || effect == Twirl) {
        cb.cx = (w - 1) * 0.5f;
        cb.cy = (h - 1) * 0.5f;
        const double r = std::max(1e-9, std::min(w, h) * 0.5 * std::min(op.param2, 1.0));
        cb.radius = float(r);
        storePair(cb.lensLinear, 1.0 / r);
        storePair(cb.lensLinear + 2, effect == Bulge ? -0.75 * std::clamp(amount, -100.0, 100.0) / 100
                                                     : amount * pi / 180);
    } else if (effect == Vibrance && amount > 0) {
        // At exactly 15 or 55 degrees CPU double rounding can change skin
        // protection. For span < 192 there are only 47 + 15 ties per blue.
        static const WarpTable skinTies = [] {
            WarpTable table{};
            for (int b = 0; b < 256; ++b) {
                for (int span = 4; span < 192 && b + span < 256; span += 4) {
                    for (int edge : {3, 11}) {
                        if (span * edge % 12) continue;
                        const double blue = b / 255.0;
                        const double green = (b + span * edge / 12) / 255.0;
                        const double red = (b + span) / 255.0;
                        const double hue = 60 * ((green - blue) / (red - blue));
                        const int bit = edge == 3 ? span / 4 : 48 + span / 12;
                        if (hue >= 15 && hue <= 55)
                            table[2 * b + bit / 32] |= 1u << (bit % 32);
                    }
                }
            }
            return table;
        }();
        context->UpdateSubresource(warpCB.Get(), 0, nullptr, skinTies.data(), 0, 0);
    } else if (effect == Directional || effect == Relief) {
        const double angle = op.param1 * pi / 180.0;
        const double dx = std::cos(angle), dy = std::sin(angle);
        if (effect == Relief) {
            cb.dx = float(std::round(dx));
            cb.dy = float(std::round(dy));
        } else {
            cb.steps = int(std::round(amount));
            for (int i = 0; i <= cb.steps; ++i) {
                int *d = cb.rotation[i];
                d[0] = packedOffset(-dx * i);
                d[1] = packedOffset(-dy * i);
                d[2] = packedOffset(dx * i);
                d[3] = packedOffset(dy * i);
            }
        }
    } else if (effect == Wave || effect == Ripple) {
        const double frequency = 2 * pi / std::clamp(op.param2, 1.0, 500.0);
        const double phase = std::clamp(op.param3, 0.0, 360.0) * pi / 180.0;
        // Keep the separable coordinates in a reusable constant buffer,
        // avoiding a second image texture allocation/upload per frame.
        if (effect == Wave || (w & 1) || (h & 1)) {
            WarpTable table{};
            auto axisSample = [&](int i, int length) {
                const double v = i - (length - 1) * 0.5;
                if (v == 0 || i >= length) return i;
                const double shift = std::sin(std::abs(v) * frequency + phase) * amount;
                return std::clamp(int(std::round(i + (v < 0 ? -shift : shift))), 0, length - 1);
            };
            for (int i = 0; i < std::max(w, h); ++i) {
                if (effect == Wave)
                    table[i] = packedOffset(std::sin(i * frequency + phase) * amount);
                else
                    table[i] = axisSample(i, w) | (axisSample(i, h) << 16);
            }
            context->UpdateSubresource(warpCB.Get(), 0, nullptr, table.data(), 0, 0);
        }
        if (effect == Ripple) {
            cb.cx = (w - 1) * 0.5f;
            cb.cy = (h - 1) * 0.5f;
            storePair(cb.lensLinear, frequency);
            storePair(cb.lensLinear + 2, phase);
            storePair(cb.lensQuartic, amount);
        }
    } else if (effect == Split) {
        cb.dx = float(std::clamp(std::round(op.param1), -50.0, 50.0));
        cb.dy = float(std::clamp(std::round(op.param2), -50.0, 50.0));
    } else if (effect == Lens) {
        const double side = std::min(w, h);
        const double r = side * 0.5;
        const double cx = (w - 1) * 0.5 + std::clamp(op.centerX, -0.5, 0.5) * side;
        const double cy = (h - 1) * 0.5 + std::clamp(op.centerY, -0.5, 0.5) * side;
        const double k1 = std::clamp(op.param1, -0.5, 0.5);
        const double k2 = std::clamp(op.param2, -0.5, 0.5);
        const double scale = std::clamp(op.param3, 0.5, 2.0);
        cb.radius = float(r);
        cb.cx = float(cx);
        cb.cy = float(cy);
        cb.k1 = float(k1);
        cb.k2 = float(k2);
        cb.scale = float(scale);
        // Re-express the displacement as (p - center) * (c0 + c1*d + c2*d*d)
        // with squared pixel distance d. This avoids division in lensOutside.
        storePair(cb.lensCenter, cx);
        storePair(cb.lensCenter + 2, cy);
        storePair(cb.lensLinear, 1.0 / scale - 1.0);
        storePair(cb.lensLinear + 2, k1 / (r * r * scale));
        storePair(cb.lensQuartic, k2 / (r * r * r * r * scale));
        cb.edgeAlpha = op.transparentEdge || VideoEffectProcessor::isTransparentEdgeFillActive() ? 0.f : 1.f;
    } else if (effect == Spin) {
        cb.horizontal = repairSpin;
    }
    const double arc = effect == Spin ? amount * 3.14159265358979323846 / 180.0 : 0.0;
    if (effect == Spin || effect == Zoom) {
        cb.steps = std::clamp(int(std::ceil(amount)), 1, 50);
        if (effect == Zoom) {
            const QImage table = zoomCoordinates(w, h, cb.steps, amount);
            if (table.isNull() || !createTexture2D(table, tableTex, tableSrv)) {
                if (errorOut) *errorOut = QStringLiteral("GPU Zoom coordinate upload failed");
                return false;
            }
        } else {
            for (int i = -cb.steps; i <= cb.steps; ++i) {
                const double a = arc * i / cb.steps;
                int *cs = cb.rotation[i + cb.steps];
                const int c = int(std::round(std::cos(a) * (1 << 30)));
                const int s = int(std::round(std::sin(a) * (1 << 30)));
                cs[0] = c / 32768;
                cs[1] = s / 32768;
                cs[2] = c % 32768;
                cs[3] = s % 32768;
                if (!repairSpin) {
                    int *extra = cb.residual[i + cb.steps];
                    extra[0] = int(std::round((std::cos(a) * (1 << 30) - c) * 32768));
                    extra[1] = int(std::round((std::sin(a) * (1 << 30) - s) * 32768));
                }
            }
        }
    }
    auto dispatch = [&](ID3D11ShaderResourceView *source, ID3D11UnorderedAccessView *target,
                        int width, int height) {
        context->UpdateSubresource(singleEffectCB.Get(), 0, nullptr, &cb, 0, 0);
        ID3D11Buffer *cbs[] = {singleEffectCB.Get(), warpCB.Get()};
        ID3D11ShaderResourceView *srvs[] = {source, tableSrv.Get()};
        const UINT cbCount = usesTable ? 2u : 1u;
        dispatchEffectPass(shader, cbs, cbCount, srvs, 2, target, width, height);
    };
    if (effect == BoxBlur) {
        // Each H/V pass stores the truncated byte average in RGBA8 UNORM.
        for (int pass = 0; pass < 3; ++pass) {
            cb.horizontal = 1;
            dispatch(pass == 0 ? input : output.srv, scratch.uav, w, h);
            cb.horizontal = 0;
            dispatch(scratch.srv, output.uav, w, h);
        }
    } else {
        const int stride = effect == Mosaic ? cb.steps : 1;
        dispatch(input, output.uav, (w + stride - 1) / stride, (h + stride - 1) / stride);
    }
    return true;
}
#endif

QImage GpuShaderPipeline::Impl::runEffects(const QImage &src, const std::vector<GpuEffectOp> &ops,
                                           double *gpuMsOut, QString *errorOut, const PreparedClip *grade)
{
#ifdef Q_OS_WIN
    QElapsedTimer timer;
    timer.start();
    const QSize size = src.size();
    const int w = size.width(), h = size.height();
    const QImage rgba = grade ? grade->rgba : src.convertToFormat(QImage::Format_RGBA8888);
    const bool multi = grade || ops.size() > 1;
    const bool carry = grade ? grade->carryAlpha : multi && ops.front().carryAlpha;
    if (rgba.isNull() || !ensureGradeTextures(rgba)
        || ((multi || ops.front().type == Fx::Blur) && !ensureAuxTextures(size))) {
        if (errorOut) *errorOut = QStringLiteral("Failed to allocate GPU effect textures");
        return {};
    }
    Surface current{cachedSrcTex.Get(), cachedSrcSrv.Get(), nullptr};

    const Surface dst{cachedDstTex.Get(), cachedDstSrv.Get(), cachedDstUav.Get()};
    const Surface mid{cachedMidHTex.Get(), cachedMidHSrv.Get(), cachedMidHUav.Get()};
    const Surface ping{cachedTopTex.Get(), cachedTopSrv.Get(), cachedTopUav.Get()};
    const Surface pong{cachedBlurTex.Get(), cachedBlurSrv.Get(), cachedBlurUav.Get()};
    if (grade && grade->gradeActive) {
        dispatchGradePass(current.srv, ping.uav, w, h, grade->grade, true);
        current = ping;
    }
    Surface carrier = current;
    QImage::Format format = src.format();
    for (const auto &op : ops) {
        const bool restore = carry && (op.type == Fx::LensDistortion || op.type == Fx::DisplacementMap);
        if (inactive(op)) {
            // A bypassed mover still receives the restored carrier in the renderer.
            if (restore)
                current = carrier;
            if (carry && roto::effectMovesPixels(op.type))
                carrier = current;
            continue;
        }
        const Surface target = !multi ? dst : current.tex == ping.tex ? pong : ping;
        // BoxBlur can borrow the idle carrier texture for its horizontal pass.
        const Surface scratch = carrier.tex == mid.tex ? dst : mid;
        auto *input = restore ? carrier.srv : current.srv;
        quint32 grainSeed = 0x6d2b79f5u;
        if (op.type == Fx::FilmGrain && op.keyColor.red() != 0) {
            // FNV depends on every preceding byte in scan order. Reuse the host
            // image unless a preceding dispatch has changed the input.
            const auto pixels = current.tex == cachedSrcTex.Get() ? rgba : readbackTexture2D(current.tex, w, h);
            if (pixels.isNull()) return {};
            grainSeed = videoeffect::grainFrameSeed(pixels);
        }
        if (op.type == Fx::GaussianBlur) {
            if (!dispatchGaussian(size, input, target.uav, std::min(op.param1, 50.0), errorOut))
                return {};
        } else if (op.type == Fx::Bloom || op.type == Fx::Glow) {
            if (!dispatchBloom(size, input, target.uav, op, errorOut))
                return {};
        } else if (!dispatchSingle(size, input, target, scratch, op, !multi, grainSeed, errorOut)) {
            return {};
        }
        current = target;
        if (op.type != Fx::Flip) // QImage::mirrored preserves its input format.
            format = rgbOutput(op.type) ? QImage::Format_RGB888 : QImage::Format_ARGB32;
        if (carry) {
            format = QImage::Format_RGBA8888;
            if (roto::effectMovesPixels(op.type)) {
                carrier = current;
                continue;
            }
            // Keep the raw result for the next effect. Lens, displacement and the final
            // renderer output consume the separately clamped alpha.
            SingleEffectCB cb{};
            cb.width = w;
            cb.height = h;
            cb.effect = Carry;
            context->UpdateSubresource(singleEffectCB.Get(), 0, nullptr, &cb, 0, 0);
            ID3D11Buffer *cbs[] = {singleEffectCB.Get()};
            ID3D11ShaderResourceView *srvs[] = {current.srv, carrier.srv};
            dispatchEffectPass(singleEffectCS.Get(), cbs, 1, srvs, 2, scratch.uav, w, h);
            carrier = scratch;
        }
    }
    const Surface result = carry ? carrier : current;
    if (grade) format = QImage::Format_RGBA8888;
    QImage out = readbackTexture2D(result.tex, w, h).convertToFormat(format);
    if (out.isNull() && errorOut) *errorOut = QStringLiteral("GPU effect readback failed");
    if (!multi && ops.front().type == Fx::RadialBlur && std::trunc(ops.front().param2) != 1 && !out.isNull()) {
        const double amount = std::min(ops.front().param1, 50.0);
        repairSpinTies(out, rgba, int(std::ceil(amount)), amount * 3.14159265358979323846 / 180.0);
    }
    if (gpuMsOut) *gpuMsOut = double(timer.nsecsElapsed()) / 1e6;
    return out;
#else
    Q_UNUSED(grade); Q_UNUSED(src); Q_UNUSED(ops); Q_UNUSED(gpuMsOut); Q_UNUSED(errorOut);
    return {};
#endif
}

namespace {
bool validateEffects(const QImage &src, const std::vector<GpuEffectOp> &ops, bool &active)
{
    active = false;
    if (!supportedEffectImage(src))
        return false;
    for (const auto &op : ops) {
        if (!canGpuApplyEffect(src.size(), op) || op.carryAlpha != ops.front().carryAlpha)
            return false;
        active |= !inactive(op);
    }
    return true;
}

bool validFusion(const QImage &src, const GpuClipChainParams &params, const std::vector<GpuEffectOp> &ops)
{
    bool active;
    const auto &grade = params.grade;
    if (!params.hasGrade || params.hasFx || !grade.raw.isDefault()
        || !std::isfinite(grade.lutIntensity) || (grade.lutIntensity > 0 && params.lutCubePath.isEmpty())
        || !validateEffects(src, ops, active) || !active)
        return false;
    for (int i = 0; i < 3; ++i)
        if (!std::isfinite(grade.lift[i]) || !std::isfinite(grade.gamma[i]) || !std::isfinite(grade.gain[i]))
            return false;
    // G6: even an exact intervening effect can propagate a one-byte grade
    // difference to bright extraction, keying or Vibrance skin protection.
    return std::none_of(ops.begin(), ops.end(), [](const auto &op) {
        return (op.type == Fx::Noise || (op.type == Fx::FilmGrain && op.keyColor.red() != 0)
                || (op.type == Fx::DisplacementMap && op.param3 == 1)
                || op.type == Fx::Bloom || op.type == Fx::Glow || videoeffect::isKeyer(op.type)
                || (op.type == Fx::Vibrance && op.param1 > 0)) && !inactive(op);
    });
}

void recordEffectInvocations(const std::vector<GpuEffectOp> &ops)
{
    for (const auto &op : ops) {
        // The CPU counts these calls even for a neutral parameter.
        if ((op.type == Fx::BroadcastSafe || op.type == Fx::LeaveColor)
            && videoeffect::safeLeaveColorEnabledForTest())
            videoeffect::recordSafeLeaveColorInvocation();
        if (inactive(op)) continue;
        if (op.type == Fx::Flip)
            videoeffect::recordFlipInvocation();
        else if (op.type == Fx::LogToRec709)
            videoeffect::recordLogInvocation();
        else if (op.type == Fx::WarpWave || op.type == Fx::WarpRipple || op.type == Fx::WarpSpherize
                 || op.type == Fx::WarpFisheye || op.type == Fx::WarpPinch)
            videoeffect::recordWarpInvocation();
        else if (op.type == Fx::LensDistortion)
            VideoEffectProcessor::recordLensDistortionInvocation();
        else if (op.type == Fx::LumaKey || op.type == Fx::ColorKey)
            videoeffect::recordKeyerInvocation();
    }
}
} // namespace

QImage GpuShaderPipeline::applyGradeAndEffectChain(const QImage &src, const GpuClipChainParams &params,
                                                   const std::vector<GpuEffectOp> &ops,
                                                   double *gpuMsOut, QString *errorOut)
{
    if (gpuMsOut) *gpuMsOut = 0;
    if (!isInitialized() || !validFusion(src, params, ops) || !m_impl->supportsEffects(ops)) {
        if (errorOut) *errorOut = QStringLiteral("GPU grade/effect fusion unavailable or unsupported");
        return {};
    }
    try {
        const PreparedClip clip = prepareClip(src, params, errorOut, &ops);
        if (clip.rgba.isNull()) return {};
        const QImage out = m_impl->runPrepared(clip, gpuMsOut, errorOut);
        if (!out.isNull()) recordEffectInvocations(ops);
        return out;
    } catch (const std::bad_alloc &) {
        if (errorOut) *errorOut = QStringLiteral("GPU grade/effect allocation failed");
        return {};
    }
}

QImage GpuShaderPipeline::applyEffectChain(const QImage &src, const std::vector<GpuEffectOp> &ops,
                                           double *gpuMsOut, QString *errorOut)
{
    if (gpuMsOut) *gpuMsOut = 0;
    bool active;
    if (!validateEffects(src, ops, active) || !m_impl->supportsEffects(ops)) {
        if (errorOut) *errorOut = QStringLiteral("Unsupported GPU effect or image");
        return {};
    }
    if (!active) {
        recordEffectInvocations(ops);
        return src;
    }
    if (!isInitialized()) {
        if (errorOut) *errorOut = QStringLiteral("GpuShaderPipeline not initialized");
        return {};
    }
    const QImage out = m_impl->runEffects(src, ops, gpuMsOut, errorOut);
    if (!out.isNull())
        recordEffectInvocations(ops);
    return out;
}

QImage GpuShaderPipeline::applyGaussianBlur(const QImage &src, double radius, double *gpuMsOut,
                                            QString *errorOut)
{
    return applyEffectChain(src, {{Fx::GaussianBlur, radius}}, gpuMsOut, errorOut);
}

QImage GpuShaderPipeline::applyBloom(const QImage &src, double threshold, double radius, double intensity,
                                     double *gpuMsOut, QString *errorOut)
{
    return applyEffectChain(src, {{Fx::Bloom, threshold, radius, intensity}}, gpuMsOut, errorOut);
}

QImage GpuShaderPipeline::applyGlow(const QImage &src, double threshold, double radius, double intensity,
                                    double *gpuMsOut, QString *errorOut)
{
    return applyEffectChain(src, {{Fx::Glow, threshold, radius, intensity}}, gpuMsOut, errorOut);
}

QImage GpuShaderPipeline::applyBoxBlur(const QImage &src, double radius, double *gpuMsOut, QString *errorOut)
{
    return applyEffectChain(src, {{Fx::Blur, radius}}, gpuMsOut, errorOut);
}

QImage GpuShaderPipeline::applyMosaic(const QImage &src, double blockSize, double *gpuMsOut,
                                      QString *errorOut)
{
    return applyEffectChain(src, {{Fx::Mosaic, blockSize}}, gpuMsOut, errorOut);
}

QImage GpuShaderPipeline::applyRadialBlur(const QImage &src, double amount, int mode, double *gpuMsOut,
                                          QString *errorOut)
{
    return applyEffectChain(src, {{Fx::RadialBlur, amount, double(mode)}}, gpuMsOut, errorOut);
}

QImage GpuShaderPipeline::applySharpen(const QImage &src, double amount, double *gpuMsOut, QString *errorOut)
{
    return applyEffectChain(src, {{Fx::Sharpen, amount}}, gpuMsOut, errorOut);
}

QImage GpuShaderPipeline::applyVignette(const QImage &src, double intensity, double radius, double *gpuMsOut,
                                        QString *errorOut)
{
    return applyEffectChain(src, {{Fx::Vignette, intensity, radius}}, gpuMsOut, errorOut);
}

QImage GpuShaderPipeline::applyDirectionalBlur(const QImage &src, double angleDegrees, double lengthPx,
                                               double *gpuMsOut, QString *errorOut)
{
    return applyEffectChain(src, {{Fx::DirectionalBlur, angleDegrees, lengthPx}}, gpuMsOut, errorOut);
}

QImage GpuShaderPipeline::applyEmboss(const QImage &src, double angleDegrees, double amount,
                                      double *gpuMsOut, QString *errorOut)
{
    return applyEffectChain(src, {{Fx::Emboss, angleDegrees, amount}}, gpuMsOut, errorOut);
}

QImage GpuShaderPipeline::applyWaveWarp(const QImage &src, double amplitude, double wavelength, double phase,
                                        double *gpuMsOut, QString *errorOut)
{
    return applyEffectChain(src, {{Fx::WaveWarp, amplitude, wavelength, phase}}, gpuMsOut, errorOut);
}

QImage GpuShaderPipeline::applyRipple(const QImage &src, double amplitude, double wavelength, double phase,
                                      double *gpuMsOut, QString *errorOut)
{
    return applyEffectChain(src, {{Fx::Ripple, amplitude, wavelength, phase}}, gpuMsOut, errorOut);
}

QImage GpuShaderPipeline::applyRGBSplit(const QImage &src, double offsetX, double offsetY, double *gpuMsOut,
                                        QString *errorOut)
{
    return applyEffectChain(src, {{Fx::RGBSplit, offsetX, offsetY}}, gpuMsOut, errorOut);
}

QImage GpuShaderPipeline::applyFindEdges(const QImage &src, double intensity, double *gpuMsOut,
                                         QString *errorOut)
{
    return applyEffectChain(src, {{Fx::FindEdges, intensity}}, gpuMsOut, errorOut);
}

QImage GpuShaderPipeline::applyChromaKey(const QImage &src, QColor keyColor, double tolerance, double softness,
                                         double *gpuMsOut, QString *errorOut)
{
    GpuEffectOp op{Fx::ChromaKey, tolerance, softness};
    op.keyColor = keyColor;
    return applyEffectChain(src, {op}, gpuMsOut, errorOut);
}

QImage GpuShaderPipeline::applyLumaKey(const QImage &src, double lower, double upper, double softness,
                                       double *gpuMsOut, QString *errorOut)
{
    return applyEffectChain(src, {{Fx::LumaKey, lower, upper, softness}}, gpuMsOut, errorOut);
}

QImage GpuShaderPipeline::applyColorKey(const QImage &src, QColor keyColor, double tolerance, double softness,
                                        double *gpuMsOut, QString *errorOut)
{
    GpuEffectOp op{Fx::ColorKey, tolerance, softness};
    op.keyColor = keyColor;
    return applyEffectChain(src, {op}, gpuMsOut, errorOut);
}

QImage GpuShaderPipeline::applyBulge(const QImage &src, double amount, double radius,
                                     double *gpuMsOut, QString *errorOut)
{
    return applyEffectChain(src, {{Fx::Bulge, amount, radius}}, gpuMsOut, errorOut);
}

QImage GpuShaderPipeline::applyTwirl(const QImage &src, double angleDegrees, double radius,
                                     double *gpuMsOut, QString *errorOut)
{
    return applyEffectChain(src, {{Fx::Twirl, angleDegrees, radius}}, gpuMsOut, errorOut);
}

QImage GpuShaderPipeline::applyVibrance(const QImage &src, double vibrance,
                                        double *gpuMsOut, QString *errorOut)
{
    return applyEffectChain(src, {{Fx::Vibrance, vibrance}}, gpuMsOut, errorOut);
}

QImage GpuShaderPipeline::applyLensDistortion(const QImage &src, double k1, double k2, double scale,
                                              double centerX, double centerY, bool transparentEdge,
                                              double *gpuMsOut, QString *errorOut)
{
    return applyEffectChain(src, {{Fx::LensDistortion, k1, k2, scale, centerX, centerY, transparentEdge}},
                             gpuMsOut, errorOut);
}

bool isGpuCircuitBroken() { return g_circuitBroken.load(); }
int gpuConsecutiveFailureCount() { return g_consecutiveFailures.load(); }
bool lastGpuCallHadTransientFailure() { return g_lastCallTransientFailure; }
bool allowWarpInProductionForTest() { return g_allowWarp.load(); }

void resetGpuCircuitBreakerForTest()
{
    QMutexLocker lock(&g_gpuMutex);
    g_consecutiveFailures = 0;
    g_circuitBroken = false;
}

void forceGpuNoDoublesForTest(bool force)
{
    g_forceNoDoubles = force;
}

void injectGpuDeviceRemovedForTest(bool inject)
{
    QMutexLocker lock(&g_gpuMutex);
    g_injectRemoved = inject;
}

void setAllowWarpInProductionForTest(bool allow)
{
    QMutexLocker lock(&g_gpuMutex);
    g_allowWarp = allow;
    if (!allow && g_pipeline && g_pipeline->isWarp())
        discardPipeline();
}

QImage tryGpuRunFullClipChain(const QImage &src, const GpuClipChainParams &params, double *gpuMsOut)
{
    return GpuShaderPipeline::runSharedClip(src, params, nullptr, gpuMsOut);
}

QImage tryGpuRunFullClipChain16(const QImage &src, const GpuClipChainParams &params, double *gpuMsOut)
{
    return GpuShaderPipeline::runSharedClip(src, params, nullptr, gpuMsOut, true);
}

QImage tryGpuApplyGradeAndEffectChain(const QImage &src, const GpuClipChainParams &params,
                                      const std::vector<GpuEffectOp> &ops, double *gpuMsOut)
{
    return GpuShaderPipeline::runSharedClip(src, params, &ops, gpuMsOut);
}

QImage GpuShaderPipeline::runSharedClip(const QImage &src, const GpuClipChainParams &params,
                                        const std::vector<GpuEffectOp> *ops, double *gpuMsOut, bool rgba64)
{
    g_lastCallTransientFailure = false;
    if (gpuMsOut) *gpuMsOut = 0.0;
    if (ops && (!gpuShaderPipeEnabled() || !validFusion(src, params, *ops)))
        return {};
    if ((params.hasGrade && !std::isfinite(params.grade.lutIntensity))
        || (params.hasFx && (!std::isfinite(params.fx.blurRadius) || !std::isfinite(params.fx.sharpenAmount)
            || !std::isfinite(params.fx.vignetteStrength) || !std::isfinite(params.fx.vignetteRadius))))
        return {};
    if ((rgba64 ? !validClip16(src, params.grade, params.fx) : !supportedImage(src)) || isGpuCircuitBroken())
        return {};
    if (params.hasGrade && !params.grade.raw.isDefault() && !canGpuAccelerateCameraRaw(params.grade.raw))
        return {};

    // LUT の読込・キャッシュ登録・形式変換のホスト確保失敗 (std::bad_alloc) は外に出さず、
    // 一過性の失敗として遮断器に数える。
    PreparedClip clip;
    try {
        clip = prepareClip(src, params, nullptr, ops, rgba64);
    } catch (const std::bad_alloc &) {
        g_lastCallTransientFailure = true;
        QMutexLocker lock(&g_gpuMutex);
        if (++g_consecutiveFailures >= 3)
            g_circuitBroken = true;
        return {};
    }
    if (clip.rgba.isNull())
        return {};

    QMutexLocker lock(&g_gpuMutex);
    if (isGpuCircuitBroken())
        return {};
    if (clip.identity()) {
        g_consecutiveFailures = 0;
        return rgba64 ? src : clip.rgba;
    }

    QImage out;
    if (!g_injectRemoved) {
        // No hardware with WARP disabled is an ordinary CPU fallback.
        if (acquireSharedPipelineLocked() == AcquireResult::Declined)
            return {};
        if (g_pipeline) {
            // Unsupported shaders decline before a null dispatch result can trip the breaker.
            if (ops && !g_pipeline->m_impl->supportsEffects(*ops))
                return {};
            try {
                out = g_pipeline->m_impl->runPrepared(clip, gpuMsOut, nullptr);
            } catch (const std::bad_alloc &) {
                out = {};
            }
        }
    }
#ifdef Q_OS_WIN
    // Dispatch has no HRESULT. Check after the synchronizing staging Map,
    // including failed allocations, readbacks and partial initialization.
    if (g_pipeline && g_pipeline->m_impl->device
        && FAILED(g_pipeline->m_impl->device->GetDeviceRemovedReason()))
        out = {};
#endif
    if (out.isNull()) {
        discardPipeline();
        g_lastCallTransientFailure = true;
        if (++g_consecutiveFailures >= 3)
            g_circuitBroken = true;
        return {};
    }
    g_consecutiveFailures = 0;
    if (clip.lut.gridSize)
        g_lastLutPath = params.lutCubePath;
    if (ops) recordEffectInvocations(*ops);
    return out;
}

QImage tryGpuDevelopCameraRaw(const QImage &src, const cameraraw::CameraRawParams &params)
{
    return tryGpuDevelopAndLut3D(src, params, {}, 0.0f);
}

QImage tryGpuApplyLut3D(const QImage &src, const QString &cubeFilePath, float intensity)
{
    return tryGpuDevelopAndLut3D(src, {}, cubeFilePath, intensity);
}

QImage tryGpuDevelopAndLut3D(const QImage &src, const cameraraw::CameraRawParams &params,
                             const QString &cubeFilePath, float intensity, double *gpuMsOut)
{
    GpuClipChainParams chain;
    chain.hasGrade = true;
    chain.grade.raw = params;
    if (!std::isfinite(intensity)) {
        g_lastCallTransientFailure = false;
        if (gpuMsOut) *gpuMsOut = 0;
        return {};
    }
    if (intensity > 1e-4f) {
        chain.grade.lutIntensity = std::clamp(intensity, 0.0f, 1.0f);
        chain.lutCubePath = cubeFilePath;
    }
    return tryGpuRunFullClipChain(src, chain, gpuMsOut);
}

QImage tryGpuApplyFx(const QImage &src, const GpuFxParams &fx)
{
    GpuClipChainParams chain;
    chain.hasFx = true;
    chain.fx = fx;
    return tryGpuRunFullClipChain(src, chain);
}

template<class Run>
QImage GpuShaderPipeline::runSharedEffect(Run run, const std::vector<GpuEffectOp> *ops)
{
    QMutexLocker lock(&g_gpuMutex);
    if (isGpuCircuitBroken())
        return {};

    QImage out;
    if (!g_injectRemoved) {
        // No hardware with WARP disabled is an ordinary CPU fallback.
        if (acquireSharedPipelineLocked() == AcquireResult::Declined)
            return {};
        if (g_pipeline) {
            // Unsupported shaders decline before a null dispatch result can trip the breaker.
            if (ops && !g_pipeline->m_impl->supportsEffects(*ops))
                return {};
            try {
                out = run(*g_pipeline);
            } catch (const std::bad_alloc &) {
                out = {}; // ホストの確保失敗も一過性の失敗として下で数える
            }
        }
    }
#ifdef Q_OS_WIN
    // Dispatch has no HRESULT. Check after the synchronizing staging Map.
    if (g_pipeline && g_pipeline->m_impl->device
        && FAILED(g_pipeline->m_impl->device->GetDeviceRemovedReason()))
        out = {};
#endif
    if (out.isNull()) {
        discardPipeline();
        g_lastCallTransientFailure = true;
        if (++g_consecutiveFailures >= 3)
            g_circuitBroken = true;
        return {};
    }
    g_consecutiveFailures = 0;
    return out;
}

QImage tryGpuApplyTransition(const QImage &from, const QImage &to, const Transition &tr,
                             double progress, double *gpuMsOut)
{
    g_lastCallTransientFailure = false;
    if (gpuMsOut) *gpuMsOut = 0;
    if (!validTransition(from, to, tr, progress) || !gpuShaderPipeEnabled() || isGpuCircuitBroken())
        return {};
    return GpuShaderPipeline::runSharedEffect([&](GpuShaderPipeline &pipe) {
        return pipe.applyTransition(from, to, tr, progress, gpuMsOut);
    });
}

QImage tryGpuApplyEffectChain(const QImage &src, const std::vector<GpuEffectOp> &ops, double *gpuMsOut)
{
    g_lastCallTransientFailure = false;
    if (gpuMsOut) *gpuMsOut = 0;
    bool active;
    if (!validateEffects(src, ops, active) || !gpuShaderPipeEnabled() || isGpuCircuitBroken())
        return {};
    if (!active && !requiresDoubles(ops)) {
        recordEffectInvocations(ops);
        return src;
    }
    const QImage out = GpuShaderPipeline::runSharedEffect([&](GpuShaderPipeline &pipe) {
        return active ? pipe.m_impl->runEffects(src, ops, gpuMsOut, nullptr) : src;
    }, &ops);
    // Count only after the shared pipeline's device-removal check succeeds.
    if (!out.isNull())
        recordEffectInvocations(ops);
    return out;
}

QImage tryGpuApplyGaussianBlur(const QImage &src, double radius, double *gpuMsOut)
{
    return tryGpuApplyEffectChain(src, {{Fx::GaussianBlur, radius}}, gpuMsOut);
}

QImage tryGpuApplyBloom(const QImage &src, double threshold, double radius, double intensity,
                        double *gpuMsOut)
{
    return tryGpuApplyEffectChain(src, {{Fx::Bloom, threshold, radius, intensity}}, gpuMsOut);
}

QImage tryGpuApplyGlow(const QImage &src, double threshold, double radius, double intensity, double *gpuMsOut)
{
    return tryGpuApplyEffectChain(src, {{Fx::Glow, threshold, radius, intensity}}, gpuMsOut);
}

QImage tryGpuApplyBoxBlur(const QImage &src, double radius, double *gpuMsOut)
{
    return tryGpuApplyEffectChain(src, {{Fx::Blur, radius}}, gpuMsOut);
}

QImage tryGpuApplyMosaic(const QImage &src, double blockSize, double *gpuMsOut)
{
    return tryGpuApplyEffectChain(src, {{Fx::Mosaic, blockSize}}, gpuMsOut);
}

QImage tryGpuApplyRadialBlur(const QImage &src, double amount, int mode, double *gpuMsOut)
{
    return tryGpuApplyEffectChain(src, {{Fx::RadialBlur, amount, double(mode)}}, gpuMsOut);
}

QImage tryGpuApplySharpen(const QImage &src, double amount, double *gpuMsOut)
{
    return tryGpuApplyEffectChain(src, {{Fx::Sharpen, amount}}, gpuMsOut);
}

QImage tryGpuApplyVignette(const QImage &src, double intensity, double radius, double *gpuMsOut)
{
    return tryGpuApplyEffectChain(src, {{Fx::Vignette, intensity, radius}}, gpuMsOut);
}

QImage tryGpuApplyDirectionalBlur(const QImage &src, double angleDegrees, double lengthPx,
                                  double *gpuMsOut)
{
    return tryGpuApplyEffectChain(src, {{Fx::DirectionalBlur, angleDegrees, lengthPx}}, gpuMsOut);
}

QImage tryGpuApplyEmboss(const QImage &src, double angleDegrees, double amount,
                         double *gpuMsOut)
{
    return tryGpuApplyEffectChain(src, {{Fx::Emboss, angleDegrees, amount}}, gpuMsOut);
}

QImage tryGpuApplyWaveWarp(const QImage &src, double amplitude, double wavelength, double phase,
                           double *gpuMsOut)
{
    return tryGpuApplyEffectChain(src, {{Fx::WaveWarp, amplitude, wavelength, phase}}, gpuMsOut);
}

QImage tryGpuApplyRipple(const QImage &src, double amplitude, double wavelength, double phase,
                         double *gpuMsOut)
{
    return tryGpuApplyEffectChain(src, {{Fx::Ripple, amplitude, wavelength, phase}}, gpuMsOut);
}

QImage tryGpuApplyRGBSplit(const QImage &src, double offsetX, double offsetY, double *gpuMsOut)
{
    return tryGpuApplyEffectChain(src, {{Fx::RGBSplit, offsetX, offsetY}}, gpuMsOut);
}

QImage tryGpuApplyFindEdges(const QImage &src, double intensity, double *gpuMsOut)
{
    return tryGpuApplyEffectChain(src, {{Fx::FindEdges, intensity}}, gpuMsOut);
}

QImage tryGpuApplyChromaKey(const QImage &src, QColor keyColor, double tolerance, double softness,
                            double *gpuMsOut)
{
    GpuEffectOp op{Fx::ChromaKey, tolerance, softness};
    op.keyColor = keyColor;
    return tryGpuApplyEffectChain(src, {op}, gpuMsOut);
}

QImage tryGpuApplyLumaKey(const QImage &src, double lower, double upper, double softness,
                          double *gpuMsOut)
{
    return tryGpuApplyEffectChain(src, {{Fx::LumaKey, lower, upper, softness}}, gpuMsOut);
}

QImage tryGpuApplyColorKey(const QImage &src, QColor keyColor, double tolerance, double softness,
                           double *gpuMsOut)
{
    GpuEffectOp op{Fx::ColorKey, tolerance, softness};
    op.keyColor = keyColor;
    return tryGpuApplyEffectChain(src, {op}, gpuMsOut);
}

QImage tryGpuApplyBulge(const QImage &src, double amount, double radius,
                        double *gpuMsOut)
{
    return tryGpuApplyEffectChain(src, {{Fx::Bulge, amount, radius}}, gpuMsOut);
}

QImage tryGpuApplyTwirl(const QImage &src, double angleDegrees, double radius,
                        double *gpuMsOut)
{
    return tryGpuApplyEffectChain(src, {{Fx::Twirl, angleDegrees, radius}}, gpuMsOut);
}

QImage tryGpuApplyVibrance(const QImage &src, double vibrance,
                           double *gpuMsOut)
{
    return tryGpuApplyEffectChain(src, {{Fx::Vibrance, vibrance}}, gpuMsOut);
}

QImage tryGpuApplyLensDistortion(const QImage &src, double k1, double k2, double scale, double centerX,
                                 double centerY, bool transparentEdge, double *gpuMsOut)
{
    return tryGpuApplyEffectChain(src, {{Fx::LensDistortion, k1, k2, scale, centerX, centerY, transparentEdge}},
                                   gpuMsOut);
}

void clearGpuLutCache()
{
    g_cachedShaderPipeSetting.store(-1, std::memory_order_release);
    {
        QMutexLocker lock(&g_lutMutex);
        g_preparedLuts.clear();
    }
    QMutexLocker lock(&g_gpuMutex);
    g_lastLutPath.clear();
    if (g_pipeline)
        g_pipeline->clearLut3D();
}

QString cachedGpuLutPath()
{
    QMutexLocker lock(&g_gpuMutex);
    return g_lastLutPath;
}

} // namespace gpupipe
