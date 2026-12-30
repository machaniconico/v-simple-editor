#include "D3D11Nv12Blitter.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#define D3D11_NO_HELPERS
#define D3D10_NO_HELPERS
#include <d3d11.h>
#include <d3d10.h>
#include <cstdio>
#include <utility>
#include <wrl/client.h>
extern "C" {
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_d3d11va.h>
}
#endif

namespace playback {
#ifdef _WIN32
using Microsoft::WRL::ComPtr;

namespace {
bool failed(const char *step, HRESULT hr, const Nv12Input &in)
{
    std::fprintf(stderr, "[D3D11Nv12Blitter] %s failed hr=0x%08lx %dx%d slice=%lld\n",
                 step, static_cast<unsigned long>(hr), in.width, in.height,
                 static_cast<long long>(in.slice));
    return false;
}

// S_FALSE denotes distinct devices. Preserve failures from either identity query.
HRESULT compareDevices(ID3D11Device *a, ID3D11Device *b)
{
    if (!a || !b) return E_POINTER;
    if (a == b) return S_OK;
    ComPtr<IUnknown> x, y;
    HRESULT hr = a->QueryInterface(IID_PPV_ARGS(&x));
    if (FAILED(hr)) return hr;
    hr = b->QueryInterface(IID_PPV_ARGS(&y));
    if (FAILED(hr)) return hr;
    return x.Get() == y.Get() ? S_OK : S_FALSE;
}

struct ContextLock {
    AVD3D11VADeviceContext *hw;
    ID3D10Multithread *mt;
    ContextLock(AVD3D11VADeviceContext *h, ID3D10Multithread *m, bool binding = false)
        : hw(h), mt(m)
    {
        if (hw) hw->lock(hw->lock_ctx);
        if (binding && !mt->GetMultithreadProtected()) mt->SetMultithreadProtected(TRUE);
        mt->Enter();
    }
    ~ContextLock()
    {
        mt->Leave();
        if (hw) hw->unlock(hw->lock_ctx);
    }
};

struct Source {
    ComPtr<ID3D11Device> device;
    D3D11_TEXTURE2D_DESC desc{};
    AVD3D11VADeviceContext *hw = nullptr;

    bool read(const Nv12Input &in)
    {
        if (!in.texture || in.width <= 0 || in.height <= 0 || ((in.width | in.height) & 1))
            return failed("input texture or dimensions", E_INVALIDARG, in);
        auto *tex = static_cast<ID3D11Texture2D *>(in.texture);
        tex->GetDesc(&desc);
        if ((desc.Format != DXGI_FORMAT_NV12 && desc.Format != DXGI_FORMAT_P010)
            || desc.Usage != D3D11_USAGE_DEFAULT
            || desc.SampleDesc.Count != 1 || desc.MipLevels != 1
            || UINT(in.width) > desc.Width || UINT(in.height) > desc.Height
            || in.slice < 0 || std::uintptr_t(in.slice) >= desc.ArraySize)
            return failed("decoder descriptor or slice", E_INVALIDARG, in);
        tex->GetDevice(&device);
        if (!device || (device->GetCreationFlags() & D3D11_CREATE_DEVICE_SINGLETHREADED))
            return failed("device or threading flags", E_INVALIDARG, in);
        if (!in.frames) return true;
        auto *frames = static_cast<AVHWFramesContext *>(in.frames);
        auto *ctx = frames->device_ctx;
        if (frames->format != AV_PIX_FMT_D3D11
            || frames->sw_format != (desc.Format == DXGI_FORMAT_P010 ? AV_PIX_FMT_P010 : AV_PIX_FMT_NV12)
            || !ctx || ctx->type != AV_HWDEVICE_TYPE_D3D11VA)
            return failed("AVHWFramesContext", E_INVALIDARG, in);
        hw = static_cast<AVD3D11VADeviceContext *>(ctx->hwctx);
        if (!hw || !hw->lock || !hw->unlock)
            return failed("D3D11VA lock callbacks", E_INVALIDARG, in);
        const HRESULT hr = compareDevices(device.Get(), hw->device);
        if (FAILED(hr)) return failed("D3D11VA device identity", hr, in);
        if (hr == S_FALSE)
            return failed("D3D11VA device mismatch", E_INVALIDARG, in);
        return true;
    }
};
} // namespace

struct D3D11Nv12Blitter::Impl {
    ComPtr<ID3D11Device> dev;
    ComPtr<ID3D11DeviceContext> immediate;
    ComPtr<ID3D10Multithread> mt;
    ComPtr<ID3D11VideoDevice> video;
    ComPtr<ID3D11VideoContext> context;
    ComPtr<ID3D11VideoProcessorEnumerator> enumerator;
    ComPtr<ID3D11VideoProcessor> processor;
    ComPtr<ID3D11Texture2D> vpTexture;
    ComPtr<ID3D11Texture2D> texture;
    ComPtr<ID3D11VideoProcessorOutputView> view;
    D3D11_VIDEO_PROCESSOR_CONTENT_DESC content{};
    DXGI_FORMAT sourceFormat = DXGI_FORMAT_UNKNOWN;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;

    bool matchesGeometry(const Source &src, const Nv12Input &in) const
    {
        return sourceFormat == src.desc.Format
            && content.InputWidth == src.desc.Width && content.InputHeight == src.desc.Height
            && content.OutputWidth == UINT(in.width) && content.OutputHeight == UINT(in.height);
    }

    bool create(const Source &src, const Nv12Input &in, DXGI_FORMAT fmt, bool &unsupported)
    {
        sourceFormat = src.desc.Format;
        dev = src.device;
        dev->GetImmediateContext(&immediate);
        if (!immediate) return failed("GetImmediateContext", E_POINTER, in);
        HRESULT hr = dev.As(&video);
        if (FAILED(hr)) return failed("QueryInterface(ID3D11VideoDevice)", hr, in);
        hr = dev.As(&mt);
        if (FAILED(hr)) {
            hr = immediate.As(&mt);
            if (FAILED(hr)) return failed("context QueryInterface(ID3D10Multithread)", hr, in);
        }
        ContextLock guard(src.hw, mt.Get(), true);
        if (!mt->GetMultithreadProtected()) return failed("multithread protection", E_FAIL, in);
        hr = immediate.As(&context);
        if (FAILED(hr)) return failed("QueryInterface(ID3D11VideoContext)", hr, in);
        format = fmt;
        content.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
        content.InputFrameRate = content.OutputFrameRate = {60, 1};
        content.InputWidth = src.desc.Width;
        content.InputHeight = src.desc.Height;
        content.OutputWidth = in.width;
        content.OutputHeight = in.height;
        content.Usage = D3D11_VIDEO_USAGE_PLAYBACK_NORMAL;
        UINT input = 0, output = 0;
        hr = video->CreateVideoProcessorEnumerator(&content, &enumerator);
        if (FAILED(hr)) return failed("CreateVideoProcessorEnumerator", hr, in);
        hr = enumerator->CheckVideoProcessorFormat(sourceFormat, &input);
        if (SUCCEEDED(hr)) hr = enumerator->CheckVideoProcessorFormat(format, &output);
        if (SUCCEEDED(hr) && (!(input & D3D11_VIDEO_PROCESSOR_FORMAT_SUPPORT_INPUT)
                             || !(output & D3D11_VIDEO_PROCESSOR_FORMAT_SUPPORT_OUTPUT)))
            hr = DXGI_ERROR_UNSUPPORTED;
        if (FAILED(hr)) {
            unsupported = sourceFormat == DXGI_FORMAT_P010
                && (hr == DXGI_ERROR_UNSUPPORTED || hr == E_INVALIDARG || hr == E_NOTIMPL);
            return failed("processor input/output support", hr, in);
        }
        hr = video->CreateVideoProcessor(enumerator.Get(), 0, &processor);
        if (FAILED(hr)) return failed("CreateVideoProcessor", hr, in);

        D3D11_TEXTURE2D_DESC d{};
        d.Width = in.width;
        d.Height = in.height;
        d.Format = format;
        d.MipLevels = d.ArraySize = d.SampleDesc.Count = 1;
        d.Usage = D3D11_USAGE_DEFAULT;
        d.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC vd{};
        vd.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
        hr = dev->CreateTexture2D(&d, nullptr, &vpTexture);
        if (FAILED(hr)) return failed("CreateTexture2D(video processor)", hr, in);
        hr = dev->CreateTexture2D(&d, nullptr, &texture);
        if (FAILED(hr)) return failed("CreateTexture2D(output)", hr, in);
        hr = video->CreateVideoProcessorOutputView(vpTexture.Get(), enumerator.Get(), &vd, &view);
        if (FAILED(hr)) return failed("CreateVideoProcessorOutputView", hr, in);
        return true;
    }
};

D3D11Nv12Blitter::Match D3D11Nv12Blitter::inspect(const Nv12Input &in) const
{
    Source src;
    if (!src.read(in)) return Match::Invalid;
    if (!impl || compareDevices(impl->dev.Get(), src.device.Get()) != S_OK)
        return Match::Rebuild;
    return impl->matchesGeometry(src, in) ? Match::Ready : Match::Resize;
}

bool D3D11Nv12Blitter::blit(const Nv12Input &in, bool flush, bool probeBgra)
{
    unsupported = false;
    Source src;
    if (!src.read(in)) return false;
    const auto conversionFailure = [&](const char *stage, HRESULT hr) {
        unsupported = src.desc.Format == DXGI_FORMAT_P010
            && (hr == DXGI_ERROR_UNSUPPORTED || hr == E_INVALIDARG || hr == E_NOTIMPL);
        return failed(stage, hr, in);
    };
    const auto fmt = probeBgra ? DXGI_FORMAT_B8G8R8A8_UNORM : DXGI_FORMAT_R8G8B8A8_UNORM;
    if (!impl) {
        auto next = std::make_unique<Impl>();
        if (!next->create(src, in, fmt, unsupported)) return false;
        impl = std::move(next);
    }
    HRESULT hr = compareDevices(impl->dev.Get(), src.device.Get());
    if (FAILED(hr)) return failed("cached device identity", hr, in);
    if (hr == S_FALSE || !impl->matchesGeometry(src, in) || impl->format != fmt)
        return failed("cached processor mismatch", E_INVALIDARG, in);
    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC vd{};
    vd.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
    vd.Texture2D.ArraySlice = UINT(in.slice);
    ComPtr<ID3D11VideoProcessorInputView> input;
    hr = impl->video->CreateVideoProcessorInputView(
        static_cast<ID3D11Texture2D *>(in.texture), impl->enumerator.Get(), &vd, &input);
    if (FAILED(hr)) return conversionFailure("CreateVideoProcessorInputView", hr);

    ContextLock guard(src.hw, impl->mt.Get());
    auto *c = impl->context.Get();
    auto *p = impl->processor.Get();
    const RECT rect{0, 0, in.width, in.height};
    c->VideoProcessorSetStreamFrameFormat(p, 0, D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE);
    c->VideoProcessorSetStreamAutoProcessingMode(p, 0, FALSE);
    c->VideoProcessorSetStreamSourceRect(p, 0, TRUE, &rect);
    c->VideoProcessorSetStreamDestRect(p, 0, TRUE, &rect);
    c->VideoProcessorSetOutputTargetRect(p, TRUE, &rect);
    c->VideoProcessorSetOutputAlphaFillMode(p, D3D11_VIDEO_PROCESSOR_ALPHA_FILL_MODE_OPAQUE, 0);
    D3D11_VIDEO_PROCESSOR_COLOR_SPACE yuv{}, rgb{};
    yuv.YCbCr_Matrix = in.color.bt709;
    yuv.Nominal_Range = in.color.full ? D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_0_255
                                      : D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_16_235;
    rgb.Nominal_Range = D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_0_255;
    c->VideoProcessorSetStreamColorSpace(p, 0, &yuv);
    c->VideoProcessorSetOutputColorSpace(p, &rgb);
    D3D11_VIDEO_PROCESSOR_STREAM stream{};
    stream.Enable = TRUE;
    stream.pInputSurface = input.Get();
    hr = c->VideoProcessorBlt(p, impl->view.Get(), 0, 1, &stream);
    if (FAILED(hr)) return conversionFailure("VideoProcessorBlt", hr);
    // NVIDIA's WGL lock synchronizes with the copy queue for the registered texture.
    impl->immediate->CopyResource(impl->texture.Get(), impl->vpTexture.Get());
    if (flush) impl->immediate->Flush();
    hr = impl->dev->GetDeviceRemovedReason();
    if (FAILED(hr)) return failed("GetDeviceRemovedReason", hr, in);
    return true;
}

void *D3D11Nv12Blitter::device() const { return impl ? impl->dev.Get() : nullptr; }
void *D3D11Nv12Blitter::output() const { return impl ? impl->texture.Get() : nullptr; }
#else
struct D3D11Nv12Blitter::Impl {};
D3D11Nv12Blitter::Match D3D11Nv12Blitter::inspect(const Nv12Input &) const { return Match::Invalid; }
bool D3D11Nv12Blitter::blit(const Nv12Input &, bool, bool) { return false; }
void *D3D11Nv12Blitter::device() const { return nullptr; }
void *D3D11Nv12Blitter::output() const { return nullptr; }
#endif

D3D11Nv12Blitter::D3D11Nv12Blitter() = default;
D3D11Nv12Blitter::~D3D11Nv12Blitter() = default;
void D3D11Nv12Blitter::reset() { impl.reset(); unsupported = false; }
} // namespace playback
