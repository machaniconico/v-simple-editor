#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#define D3D11_NO_HELPERS
#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <wrl/client.h>
extern "C" {
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_d3d11va.h>
}
#undef near
#undef far
#endif

#include "SelftestGate.h"
#include "../GLPreview.h"
#include "../GpuVendorSupport.h"
#include "../VideoPlayer.h"
#include <QApplication>
#include <QDebug>
#include <QOpenGLContext>
#include <QScopeGuard>
#include <QScopedValueRollback>
#include <QStringList>
#include <QTemporaryDir>
#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cmath>
#include <cstring>
#include <thread>
#include <vector>

namespace {
struct Environment {
    const char *key;
    QByteArray old;
    Environment(const char *name, const char *value) : key(name), old(qgetenv(name))
    {
        if (value) qputenv(name, value);
        else qunsetenv(name);
    }
    ~Environment()
    {
        if (old.isNull()) qunsetenv(key);
        else qputenv(key, old);
    }
};

#ifdef _WIN32
using Microsoft::WRL::ComPtr;
using playback::Nv12Input;
using playback::Nv12Color;
using playback::D3D11Nv12Blitter;

struct Device {
    ComPtr<ID3D11Device> dev;
    ComPtr<ID3D11DeviceContext> immediate;
    bool create()
    {
        if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
                D3D11_CREATE_DEVICE_VIDEO_SUPPORT, nullptr, 0, D3D11_SDK_VERSION,
                &dev, nullptr, &immediate))) return false;
        ComPtr<IDXGIDevice> dx;
        ComPtr<IDXGIAdapter> adapter;
        DXGI_ADAPTER_DESC desc{};
        LARGE_INTEGER driver{};
        if (FAILED(dev.As(&dx)) || FAILED(dx->GetAdapter(&adapter))
            || FAILED(adapter->GetDesc(&desc))) return false;
        adapter->CheckInterfaceSupport(__uuidof(IDXGIDevice), &driver);
        qInfo() << "[interop] adapter" << QString::fromWCharArray(desc.Description)
                << Qt::hex << desc.VendorId << desc.DeviceId << "LUID"
                << desc.AdapterLuid.HighPart << desc.AdapterLuid.LowPart
                << "driver" << driver.QuadPart << "RGBA8" << DXGI_FORMAT_R8G8B8A8_UNORM;
        ComPtr<ID3D11VideoDevice> video;
        return SUCCEEDED(dev.As(&video));
    }
};

struct Patch { int y, u, v; };
Patch patch(int index, bool full)
{
    switch (index) {
    case 0: return {90, 102, 212};
    case 1: return {full ? 255 : 235, 128, 128};
    case 2: return {65, 210, 112};
    default: return {full ? 0 : 16, 128, 128};
    }
}

QColor expected(Patch p, Nv12Color color)
{
    const double kr = color.bt709 ? .2126 : .299;
    const double kb = color.bt709 ? .0722 : .114;
    const double y = color.full ? p.y : (p.y - 16) * 255. / 219;
    const double scale = color.full ? 1 : 255. / 224;
    const double r = y + 2 * (1 - kr) * (p.v - 128) * scale;
    const double b = y + 2 * (1 - kb) * (p.u - 128) * scale;
    const double g = (y - kr*r - kb*b) / (1 - kr - kb);
    auto code = [](double x) { return qBound(0, qRound(x), 255); };
    return QColor(code(r), code(g), code(b));
}

bool closeRgb(QColor a, QColor b)
{
    return a.alpha() == 255 && qAbs(a.red()-b.red()) <= 3
        && qAbs(a.green()-b.green()) <= 3 && qAbs(a.blue()-b.blue()) <= 3;
}

struct Pattern {
    ComPtr<ID3D11Texture2D> texture;
    std::vector<unsigned char> data[2];
    int w = 0, h = 0, coded = 0;
    bool make(Device &device, int width = 320, int height = 180, int padding = 12,
              bool full = false, bool p010 = false)
    {
        w = width;
        h = height;
        coded = h + padding;
        D3D11_TEXTURE2D_DESC d{};
        d.Width = w;
        d.Height = coded;
        d.Format = p010 ? DXGI_FORMAT_P010 : DXGI_FORMAT_NV12;
        d.SampleDesc.Count = d.MipLevels = 1;
        d.ArraySize = 2;
        d.Usage = D3D11_USAGE_DEFAULT;
        d.BindFlags = D3D11_BIND_DECODER;
        D3D11_SUBRESOURCE_DATA initial[2]{};
        for (int i = 0; i < 2; ++i) {
            auto &v = data[i];
            v.assign(w*coded*3/2 + AV_INPUT_BUFFER_PADDING_SIZE, 128);
            for (int y = 0; y < h; y += 2) {
                for (int x = 0; x < w; x += 2) {
                    const Patch p = patch(((y >= h/2 ? 2 : 0) + (x >= w/2)) ^ (2*i), full);
                    const int l = y*w+x, c = coded*w + (y/2)*w+x;
                    v[l] = v[l+1] = v[l+w] = v[l+w+1] = static_cast<unsigned char>(p.y);
                    v[c] = static_cast<unsigned char>(p.u);
                    v[c+1] = static_cast<unsigned char>(p.v);
                }
            }
            if (p010) {
                // Ten significant bits, MSB-aligned in each little-endian word.
                const auto bytes = v.size();
                v.resize(bytes * 2);
                for (size_t j = bytes; j-- > 0;) {
                    v[2*j+1] = v[j];
                    v[2*j] = 0;
                }
            }
            initial[i] = {v.data(), UINT(w * (p010 ? 2 : 1)), UINT(v.size())};
        }
        texture.Reset();
        // Initial data on a decoder-bound NV12 array can hang the driver.
        HRESULT hr = device.dev->CreateTexture2D(&d, nullptr, &texture);
        if (FAILED(hr)) {
            qWarning("[interop] Pattern::make CreateTexture2D failed hr=0x%08lx NV12 %dx%d array=%u",
                     static_cast<unsigned long>(hr), w, coded, d.ArraySize);
            return false;
        }
        d.Usage = D3D11_USAGE_STAGING;
        d.BindFlags = 0;
        d.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        ComPtr<ID3D11Texture2D> staging;
        hr = device.dev->CreateTexture2D(&d, initial, &staging);
        if (FAILED(hr)) {
            qWarning("[interop] Pattern::make staging texture failed hr=0x%08lx NV12 %dx%d array=%u",
                     static_cast<unsigned long>(hr), w, coded, d.ArraySize);
            return false;
        }
        device.immediate->CopyResource(texture.Get(), staging.Get());
        device.immediate->Flush();
        return true;
    }
    Nv12Input input(int slice, Nv12Color color = {}) const
    {
        return {texture.Get(), slice, w, h, color, nullptr};
    }
};

bool readback(Device &dev, D3D11Nv12Blitter &blitter, int slice, Nv12Color color,
              int width, int height, const QImage &sw = {})
{
    auto *out = static_cast<ID3D11Texture2D *>(blitter.output());
    D3D11_TEXTURE2D_DESC d{};
    out->GetDesc(&d);
    if (d.Format != DXGI_FORMAT_R8G8B8A8_UNORM || d.Width != UINT(width)
        || d.Height != UINT(height) || d.ArraySize != 1 || d.MipLevels != 1
        || d.MiscFlags || d.CPUAccessFlags || d.SampleDesc.Count != 1) return false;
    d.Usage = D3D11_USAGE_STAGING;
    d.BindFlags = 0;
    d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> staging;
    if (FAILED(dev.dev->CreateTexture2D(&d, nullptr, &staging))) return false;
    dev.immediate->CopyResource(staging.Get(), out);
    D3D11_MAPPED_SUBRESOURCE map{};
    if (FAILED(dev.immediate->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &map))) return false;
    const auto unmap = qScopeGuard([&] { dev.immediate->Unmap(staging.Get(), 0); });
    for (int i = 0; i < 4; ++i) {
        const int x = i%2 ? width*3/4 : width/4;
        const int y = i/2 ? height-4 : height/4;
        const auto *pix = static_cast<const unsigned char *>(map.pData) + y*map.RowPitch + x*4;
        const QColor actual(pix[0], pix[1], pix[2], pix[3]);
        const auto ref = expected(patch(i ^ (slice*2), color.full), color);
        if (!closeRgb(actual, ref) || (!sw.isNull() && (!closeRgb(actual, sw.pixelColor(x, y))
            || !closeRgb(sw.pixelColor(x, y), ref)))) {
            qWarning() << "color mismatch" << color.bt709 << color.full << i << actual << ref;
            return false;
        }
    }
    return true;
}

bool slices(Device &d)
{
    Pattern p;
    D3D11Nv12Blitter b;
    if (!p.make(d, 1920, 1080, 8)) return false;
    void *first = nullptr;
    for (int i : {0, 1, 0}) {
        if (!b.blit(p.input(i)) || (first && first != b.output())
            || !readback(d, b, i, {}, p.w, p.h)) return false;
        first = b.output();
    }
    return true;
}

bool colors(Device &d, bool p010 = false)
{
    playback::PlaybackSwsBuffer buffer;
    SwsContext *ctx = nullptr;
    const auto cleanup = qScopeGuard([&] { sws_freeContext(ctx); });
    for (int i = 0; i < 6; ++i) {
        const Nv12Color color{bool(i&1), i == 2 || i == 3};
        Pattern p;
        if (!p.make(d, 320, i == 5 ? 720 : 240, 0, color.full, p010)) return false;
        AVFrame f{};
        f.width = p.w;
        f.height = p.h;
        f.format = p010 ? AV_PIX_FMT_P010 : AV_PIX_FMT_NV12;
        f.color_trc = AVCOL_TRC_UNSPECIFIED;
        f.color_primaries = AVCOL_PRI_UNSPECIFIED;
        f.colorspace = i >= 4 ? AVCOL_SPC_UNSPECIFIED
            : color.bt709 ? AVCOL_SPC_BT709 : AVCOL_SPC_SMPTE170M;
        f.color_range = i >= 4 ? AVCOL_RANGE_UNSPECIFIED
            : color.full ? AVCOL_RANGE_JPEG : AVCOL_RANGE_MPEG;
        f.linesize[0] = f.linesize[1] = p.w * (p010 ? 2 : 1);
        f.data[0] = p.data[0].data();
        f.data[1] = f.data[0] + f.linesize[0]*p.h;
        Nv12Color resolved;
        if (!playback::resolveNv12Color(f, resolved) || resolved.bt709 != color.bt709
            || resolved.full != color.full) return false;
        const auto sw = buffer.scaleFrameToQImagePadded(ctx, &f, QSize(p.w, p.h), AV_PIX_FMT_RGB24, true);
        D3D11Nv12Blitter b;
        if (sw.isNull() || !b.blit(p.input(0, resolved))
            || !readback(d, b, 0, color, p.w, p.h, sw)) return false;
    }
    return true;
}

#endif

// Shared with seek-perf-interop. Always run encoders on the fixture thread.
bool writeClip(const QString &path, int w, int h, const AVCodec *encoder,
               AVPixelFormat format, bool &opened, bool seek = false)
{
    auto *codec = avcodec_alloc_context3(encoder);
    auto *frame = av_frame_alloc();
    auto *packet = av_packet_alloc();
    AVFormatContext *mux = nullptr;
    AVDictionary *opts = nullptr;
    const auto cleanup = qScopeGuard([&] {
        if (mux) {
            if (mux->pb) avio_closep(&mux->pb);
            avformat_free_context(mux);
        }
        av_dict_free(&opts);
        avcodec_free_context(&codec);
        av_frame_free(&frame);
        av_packet_free(&packet);
    });
    const auto filename = path.toUtf8();
    if (!codec || !frame || !packet || avformat_alloc_output_context2(&mux, nullptr,
            "matroska", filename.constData()) < 0) return false;
    codec->width = frame->width = w;
    codec->height = frame->height = h;
    codec->pix_fmt = format;
    frame->format = codec->pix_fmt;
    const bool av1 = encoder->id == AV_CODEC_ID_AV1;
    const int rate = seek ? 30 : 60;
    const int count = !seek ? 90 : av1 ? 45 : 300;
    codec->time_base = {1, rate};
    codec->framerate = {rate, 1};
    // Force I pictures every 120. Leave reordering room so MPEG-4 does not
    // insert an extra closed GOP two pictures before each forced keyframe.
    codec->gop_size = seek ? 123 : 12;
    codec->max_b_frames = seek && !av1 ? 2 : 0;
    if (seek) {
        codec->color_range = AVCOL_RANGE_MPEG;
        codec->colorspace = AVCOL_SPC_BT709;
        codec->color_trc = AVCOL_TRC_BT709;
        codec->color_primaries = AVCOL_PRI_BT709;
        if (!av1) {
            codec->thread_count = 1;
            codec->flags |= AV_CODEC_FLAG_CLOSED_GOP;
            av_dict_set(&opts, "sc_threshold", "1000000000", 0);
        } else if (!std::strcmp(encoder->name, "libaom-av1")) {
            av_dict_set(&opts, "cpu-used", "8", 0);
        }
    }
    codec->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
    const bool x264 = std::strcmp(encoder->name, "libx264") == 0;
    if (x264) {
        av_dict_set(&opts, "preset", "ultrafast", 0);
        av_dict_set(&opts, "tune", "zerolatency", 0);
    } else {
        codec->bit_rate = 2000000;
    }
    const int openResult = avcodec_open2(codec, encoder, &opts);
    if (openResult < 0) {
        qWarning() << "[interop] avcodec_open2 failed" << encoder->name << "format" << format << openResult;
        return false;
    }
    opened = true;
    if (av_frame_get_buffer(frame, 32) < 0) return false;
    auto *stream = avformat_new_stream(mux, nullptr);
    if (!stream || avcodec_parameters_from_context(stream->codecpar, codec) < 0) return false;
    stream->time_base = codec->time_base;
    stream->avg_frame_rate = codec->framerate;
    if (avio_open(&mux->pb, filename.constData(), AVIO_FLAG_WRITE) < 0
        || avformat_write_header(mux, nullptr) < 0) return false;
    const int planes = format == AV_PIX_FMT_NV12 ? 2 : 3;
    int packets = 0;
    for (int i = 0; i <= count; ++i) {
        if (i < count) {
            if (av_frame_make_writable(frame) < 0) return false;
            frame->pts = i;
            for (int j = 0; j < planes; ++j)
                std::memset(frame->data[j], j ? 128 : (i%2 ? 180 : 80),
                            size_t(frame->linesize[j]) * (j ? h/2 : h));
            if (seek) {
                if (!av1 && i % 120 == 0) frame->pict_type = AV_PICTURE_TYPE_I;
                else frame->pict_type = AV_PICTURE_TYPE_NONE;
                for (int y = 0; y < h; ++y) {
                    auto *row = frame->data[0] + y * frame->linesize[0];
                    for (int x = 0; x < w; ++x) row[x] = 32 + ((x + y + i) % 176);
                }
            }
        }
        if (avcodec_send_frame(codec, i == count ? nullptr : frame) < 0) return false;
        int rc;
        while ((rc = avcodec_receive_packet(codec, packet)) >= 0) {
            ++packets;
            if (packet->duration <= 0) packet->duration = 1;
            packet->stream_index = stream->index;
            av_packet_rescale_ts(packet, codec->time_base, stream->time_base);
            if (av_interleaved_write_frame(mux, packet) < 0) return false;
        }
        if (rc != (i == count ? AVERROR_EOF : AVERROR(EAGAIN))) return false;
    }
    return av_write_trailer(mux) >= 0 && avio_closep(&mux->pb) >= 0 && packets == count;
}

#ifdef _WIN32
enum class Fixture { Written, Unavailable, Failed };

Fixture makeClip(const QString &path, int w, int h)
{
    QStringList attempted;
    bool opened = false;
    for (const char *name : {"libx264", "h264_nvenc", "h264_mf", "h264_qsv", "h264_amf"}) {
        attempted.append(QString::fromLatin1(name));
        const auto *encoder = avcodec_find_encoder_by_name(name);
        if (!encoder) continue;
        // Retry with a fresh codec and muxer, including after a delayed encode failure.
        for (auto format : {AV_PIX_FMT_NV12, AV_PIX_FMT_YUV420P}) {
            if (format == AV_PIX_FMT_NV12 && std::strcmp(name, "libx264") == 0) continue;
            if (writeClip(path, w, h, encoder, format, opened)) {
                qInfo() << "[interop] H.264 fixture" << name << w << h
                        << (format == AV_PIX_FMT_NV12 ? "NV12" : "YUV420P");
                return Fixture::Written;
            }
        }
    }
    qWarning() << "[interop] H.264 fixture failed" << w << h << "attempted" << attempted;
    return opened ? Fixture::Failed : Fixture::Unavailable;
}

bool upright(const QImage &image, int slice, double aspect)
{
    if (image.isNull()) {
        qWarning() << "[interop] upright: null framebuffer, slice" << slice;
        return false;
    }
    const int w = qMin(image.width(), qRound(image.height()*aspect));
    const int h = qMin(image.height(), qRound(image.width()/aspect));
    QColor samples[4], refs[4];
    bool ok = true;
    for (int i = 0; i < 4; ++i) {
        samples[i] = image.pixelColor((image.width()-w)/2 + (i%2 ? 3 : 1)*w/4,
                                      (image.height()-h)/2 + (i/2 ? 3 : 1)*h/4);
        refs[i] = expected(patch(i ^ (slice*2), false), {});
        if (!closeRgb(samples[i], refs[i])) ok = false;
    }
    // Sample halfway through the top bar, clear of the two-logical-pixel canvas pen.
    const int barHeight = (image.height() - h)/2;
    const bool hasBar = barHeight >= 4 * image.devicePixelRatio();
    const auto bar = hasBar ? image.pixelColor(image.width()/4, barHeight/2) : QColor();
    if (ok && (!hasBar || bar.value() < 40)) return true;

    const auto rgba = [](QColor c) {
        return QStringLiteral("(%1,%2,%3,%4)").arg(c.red()).arg(c.green()).arg(c.blue()).arg(c.alpha());
    };
    auto log = qWarning();
    log.noquote();
    log << "[interop] upright failed, slice" << slice << image.size()
        << "RGBA sampled/expected (TL TR BL BR)";
    for (int i = 0; i < 4; ++i)
        log << rgba(samples[i]) + "/" + rgba(refs[i]);
    if (hasBar) log << "bar" << rgba(bar) << "expected RGB < 40, clear RGBA (26,26,26,255)";
    return false;
}
#endif
} // namespace

bool writeSeekFixture(const QString &path, bool av1)
{
    bool opened = false;
    if (!av1) {
        const auto *codec = avcodec_find_encoder(AV_CODEC_ID_MPEG4);
        return codec && writeClip(path, 320, 192, codec, AV_PIX_FMT_YUV420P, opened, true);
    }
    for (const auto *name : {"libaom-av1", "libsvtav1", "av1_nvenc", "av1_qsv", "av1_amf", "av1_mf"}) {
        const auto *codec = avcodec_find_encoder_by_name(name);
        if (!codec) continue;
        for (auto fmt : {AV_PIX_FMT_YUV420P, AV_PIX_FMT_NV12})
            if (writeClip(path, 320, 192, codec, fmt, opened, true)) return true;
    }
    return false;
}

struct InteropProbe {
    using Fault = GLPreview::InteropFault;
    using Stats = GLPreview::InteropStats;

    static bool portable()
    {
        Environment deny("VEDITOR_D3D11_INTEROP", "0");
        GLPreview gl;
        playback::D3D11Nv12Blitter b;
        if (gl.isInteropAvailable() || gl.displayD3D11Frame({}, 1, 0) || b.blit({}) || b.output())
            return false;
        QImage sw(16, 16, QImage::Format_RGB888);
        sw.fill(Qt::red);
        gl.displayFrame(sw);
        return !gl.m_interopVisible && gl.m_currentFrame.pixelColor(5, 5) == QColor(Qt::red)
            && gpuvendor::resolveEffectiveInteropMode("0", gpuvendor::WglDxInteropMode::ForceEnable)
                == gpuvendor::WglDxInteropMode::ForceSafeCpu;
    }

#ifdef _WIN32
    static bool show(GLPreview &gl, Stats &stats)
    {
        gl.m_probe = &stats;
        gl.resize(480, 360);
        gl.show();
        QApplication::processEvents();
        if (!gl.isValid()) return false;
        gl.makeCurrent();
        qInfo() << "[interop] GL vendor/renderer"
                << reinterpret_cast<const char *>(gl.glGetString(GL_VENDOR))
                << reinterpret_cast<const char *>(gl.glGetString(GL_RENDERER))
                << "interop2" << gl.isInteropAvailable() << "DPR" << gl.devicePixelRatioF();
        gl.doneCurrent();
        return gl.isInteropAvailable();
    }

    static bool failed(const char *step, const Stats &s, int cycle = -1, int index = -1)
    {
        auto log = qWarning();
        log << "[interop]" << step << "failed";
        if (cycle >= 0) log << "cycle" << cycle;
        if (index >= 0) log << "iteration" << index;
        log << "opens" << s.opens << "closes" << s.closes << "registrations" << s.registrations
            << "releases" << s.releases << "draws" << s.draws << "uploads" << s.uploads
            << "ordered" << s.ordered;
        return false;
    }

    static bool changeFormat(Device &d, GLPreview &gl, Stats &s)
    {
        const auto before = s.registrations;
        for (bool p010 : {false, true, false}) {
            Pattern p;
            if (!p.make(d, 320, 180, 12, false, p010)
                || !gl.displayD3D11Frame(p.input(1), 16./9, 2000)
                || !upright(gl.grabFramebuffer(), 1, 16./9)) return false;
        }
        gl.flushInteropCache();
        return s.registrations == before + 3 && s.registrations == s.releases && s.ordered;
    }

    static bool draw(Device &d, GLPreview &gl, Stats &s)
    {
        Pattern p;
        int swaps = 0;
        gl.enablePerfHud();
        const auto connection = QObject::connect(&gl, &GLPreview::playbackPresented,
                                                  [&swaps](qint64) { ++swaps; });
        const auto disconnect = qScopeGuard([&] { QObject::disconnect(connection); });
        for (int frame = 0; frame < 3; ++frame) {
            const int slice = frame%2;
            if (!p.make(d)) return failed("G3 pattern", s, -1, frame);
            if (!gl.displayD3D11Frame(p.input(slice), 16./9, 1000 + swaps))
                return failed("G3 displayD3D11Frame", s, -1, frame);
            p.texture.Reset();
            const int before = swaps;
            for (int j = 0; j < 2; ++j) {
                const auto image = gl.grabFramebuffer();
                gl.consumeVideoSwap();
                const int expectedWidth = qRound(gl.width()*gl.devicePixelRatioF());
                const bool pixels = upright(image, slice, 16./9);
                if (!pixels || swaps != before+1 || image.width() != expectedWidth) {
                    qWarning() << "[interop] G3 grab" << j << "upright" << pixels
                               << "swaps" << swaps << "expected" << before+1
                               << "image.size()" << image.size() << "expected DPR width" << expectedWidth;
                    return failed("G3 framebuffer", s, -1, frame);
                }
                const auto canvas = gl.canvasFrameRect();
                const auto edge = image.pixelColor(qRound(canvas.center().x() * gl.devicePixelRatioF()),
                                                   qRound(canvas.top() * gl.devicePixelRatioF() - 0.5));
                if (edge.red() < 200 || edge.green() < 150 || edge.green() > 215 || edge.blue() > 45)
                    return failed("G3 yellow canvas border", s, -1, frame);
            }
        }
        const bool ok = s.registrations == 1 && !s.releases && swaps == 3 && !s.uploads;
        if (!ok) {
            qWarning() << "[interop] G3 swaps" << swaps << "expected 3";
            failed("G3 expected 1 registration, 0 releases and 0 uploads", s);
        }
        gl.flushInteropCache();
        s.bgra = true;
        bool candidate = false;
        if (!p.make(d)) failed("G3 optional BGRA pattern", s);
        else if (!gl.displayD3D11Frame(p.input(1), 16./9, 2000))
            failed("G3 optional BGRA displayD3D11Frame", s);
        else {
            candidate = upright(gl.grabFramebuffer(), 1, 16./9);
            if (!candidate) failed("G3 optional BGRA upright", s);
        }
        qInfo() << "[interop] RGBA8 pairing" << ok << "BGRA8 probe only" << candidate;
        gl.flushInteropCache();
        s.bgra = false;
        if (s.registrations != s.releases) return failed("G3 flush balance", s);
        return ok;
    }

    static bool lifetime(Device &a)
    {
        Device b;
        Stats stats;
        if (!b.create()) return failed("G4 second device", stats);
        for (int cycle = 0; cycle < 2; ++cycle) {
            GLPreview gl;
            if (!show(gl, stats)) return failed("G4 show", stats, cycle);
            Pattern p;
            for (int i = 0; i < 4; ++i) {
                const int w = i < 2 ? 320 : 640;
                const int h = i < 2 ? 180 : 360;
                if (!p.make(i == 3 ? b : a, w, h, i == 0 ? 12 : i == 1 ? 28 : 24))
                    return failed("G4 pattern", stats, cycle, i);
                if (!gl.displayD3D11Frame(p.input(i%2), 16./9, i))
                    return failed("G4 displayD3D11Frame", stats, cycle, i);
                if (!upright(gl.grabFramebuffer(), i%2, 16./9))
                    return failed("G4 upright before resize", stats, cycle, i);
                if (stats.registrations != stats.releases + 1)
                    return failed("G4 expected one live registration", stats, cycle, i);
                // Keep A open across both geometry changes, then switch to B.
                const int expectedOpens = cycle * 2 + (i == 3 ? 2 : 1);
                if (stats.opens != expectedOpens || stats.closes != expectedOpens - 1)
                    return failed("G4 device reuse or switch", stats, cycle, i);
                gl.resize(480 + i*8, 370);
                if (!upright(gl.grabFramebuffer(), i%2, 16./9))
                    return failed("G4 upright after resize", stats, cycle, i);
            }
            if (cycle == 0) {
                gl.flushInteropCache();
                gl.flushInteropCache();
                if (gl.interopDevice()) return failed("G4 device still open after flush", stats);
                if (stats.releases != stats.registrations) return failed("G4 flush balance", stats);
            }
        }
        if (stats.registrations != 8 || stats.releases != stats.registrations)
            return failed("G4 expected 8 registrations and releases", stats);
        // Reparent across top-level windows. Qt recreates the native context
        // unless global sharing is enabled, in which case explicitly retire it.
        QWidget first, second;
        GLPreview gl(&first);
        first.resize(500, 400);
        second.resize(500, 400);
        first.show();
        Pattern p;
        if (!show(gl, stats)) return failed("G4 show before reparent", stats);
        if (!p.make(a)) return failed("G4 reparent pattern", stats);
        if (!gl.displayD3D11Frame(p.input(0), 16./9, 0))
            return failed("G4 displayD3D11Frame before reparent", stats);
        if (!upright(gl.grabFramebuffer(), 0, 16./9))
            return failed("G4 upright before reparent", stats);
        gl.setParent(&second);
        second.show();
        if (!show(gl, stats)) return failed("G4 show after reparent", stats);
        if (gl.interopDevice()) gl.flushInteropCache();
        if (stats.registrations != stats.releases) return failed("G4 reparent balance", stats);
        if (!gl.displayD3D11Frame(p.input(1), 16./9, 1))
            return failed("G4 displayD3D11Frame after reparent", stats);
        if (!upright(gl.grabFramebuffer(), 1, 16./9))
            return failed("G4 upright after reparent", stats);
        gl.flushInteropCache();
        if (!stats.ordered) return failed("G4 retirement order", stats);
        if (stats.opens != stats.closes) return failed("G4 device balance", stats);
        if (stats.registrations != stats.releases) return failed("G4 final registration balance", stats);
        return true;
    }

#define INTEROP_CHECK(expr) do { if (!(expr)) return checkFailed(#expr, __LINE__); } while (false)

    static bool invalid(Device &d)
    {
        const auto checkFailed = [](const char *expr, int line) {
            qWarning() << "[interop] G5 invalid failed at line" << line << expr;
            return false;
        };
        Device other;
        Pattern p;
        D3D11Nv12Blitter b;
        INTEROP_CHECK(other.create());
        INTEROP_CHECK(p.make(d));
        INTEROP_CHECK(b.blit(p.input(0)));
        AVFrame tags{};
        tags.colorspace = AVCOL_SPC_BT709;
        tags.color_primaries = AVCOL_PRI_BT709;
        tags.color_trc = AVCOL_TRC_SMPTE2084;
        Nv12Color color;
        INTEROP_CHECK(!playback::resolveNv12Color(tags, color));
        tags.color_trc = AVCOL_TRC_BT709;
        tags.colorspace = AVCOL_SPC_BT2020_NCL;
        INTEROP_CHECK(!playback::resolveNv12Color(tags, color));
        auto bad = p.input(0);
        bad.texture = b.output();
        INTEROP_CHECK(!b.blit(bad));
        INTEROP_CHECK(!b.blit(p.input(-1)));
        INTEROP_CHECK(!b.blit(p.input(2)));
        bad = p.input(0);
        bad.width = 321;
        INTEROP_CHECK(!b.blit(bad));
        bad.width = p.w;
        bad.height = p.coded+2;
        INTEROP_CHECK(!b.blit(bad));
        AVD3D11VADeviceContext hw{};
        hw.device = other.dev.Get();
        hw.lock = hw.unlock = [](void *) {};
        AVHWDeviceContext device{};
        device.type = AV_HWDEVICE_TYPE_D3D11VA;
        device.hwctx = &hw;
        AVHWFramesContext frames{};
        frames.device_ctx = &device;
        frames.format = AV_PIX_FMT_D3D11;
        frames.sw_format = AV_PIX_FMT_NV12;
        bad = p.input(0);
        bad.frames = &frames;
        INTEROP_CHECK(!b.blit(bad));
        return true;
    }

    static bool player(const QString &path, const QString &alternate, int gate, bool async)
    {
        Environment mode("VEDITOR_V1_ASYNC_DECODE", async ? "1" : "0");
        const bool legacy = playback::legacySelftest.load();
        if (async) playback::legacySelftest = false;
        const auto restore = qScopeGuard([&] { if (async) playback::legacySelftest = legacy; });
        Stats s;
        std::atomic_int transfers{0}, presents{0};
        std::int64_t now = 1000000000;
        VideoPlayer::V1TestOptions opts;
        opts.manualTimers = true;
        opts.nowNs = [&] { return now; };
        opts.observe = [&](const VideoPlayer::V1TestEvent &e) {
            if (e.point == playback::V1TracePoint::BeforeTransfer) ++transfers;
            if (e.point == playback::V1TracePoint::Present) ++presents;
        };
        VideoPlayer p(nullptr, opts);
        auto &gl = *p.glPreview();
        gl.m_probe = &s;
        bool reported = false;
        const auto checkFailed = [&](const char *expr, int line) {
            // Keep the innermost failure when tick() or a rendering check propagates.
            if (reported) return false;
            reported = true;
            qWarning() << "[interop] player gate" << gate << "async" << async
                       << "fault" << int(s.fault) << "failed at line" << line << expr
                       << "pts" << p.m_currentPositionUs << "blits" << s.blits
                       << "draws" << s.draws << "uploads" << s.uploads;
            return false;
        };
        p.resize(640, 480);
        p.show();
        QApplication::processEvents();
        p.loadFile(path);
        gl.grabFramebuffer();
        INTEROP_CHECK(p.m_v1Enabled == async);
        INTEROP_CHECK(gl.isInteropAvailable());
        INTEROP_CHECK(p.m_frame);
        INTEROP_CHECK(p.m_frame->format == AV_PIX_FMT_D3D11);
        p.m_avSync.setModeForTesting(playback::AvSyncMode::Off);
        const auto play = [&] {
            p.m_lastPlayCallTimer.invalidate();
            QScopedValueRollback<AudioMixer *> noAudio(p.m_mixer, nullptr);
            p.play();
        };
        play();
        const auto tick = [&] {
            const auto before = presents.load();
            const auto pts = p.m_currentPositionUs;
            for (int retry = 0; retry < 4 && presents == before; ++retry) {
                const auto state = p.v1SnapshotForTest();
                now = std::max(now, state.deadlineNs);
                if (state.retryArmed) {
                    if (state.activeEpoch)
                        INTEROP_CHECK(p.waitForV1ReadyForTest(*state.activeEpoch, 1, false,
                                                              std::chrono::milliseconds(1000)));
                    p.driveV1TickForTest(VideoPlayer::V1TestTick::Retry, state.retryTicket);
                } else if (state.regularTimerArmed) {
                    p.driveV1TickForTest(VideoPlayer::V1TestTick::Regular);
                } else return checkFailed("no retry or regular timer armed", __LINE__);
            }
            INTEROP_CHECK(presents == before+1);
            INTEROP_CHECK(p.m_currentPositionUs > pts);
            INTEROP_CHECK(p.m_currentPositionUs - pts <= 18000);
            return true;
        };
        const auto software = [&] {
            const auto image = gl.grabFramebuffer();
            INTEROP_CHECK(!image.isNull());
            INTEROP_CHECK(!p.m_currentFrameImage.isNull());
            INTEROP_CHECK(!gl.m_interopVisible);
            INTEROP_CHECK(!p.m_rawFrameStale);
            INTEROP_CHECK(!gl.m_submittedFrame.interop);
            const int luma = image.pixelColor(image.width()/2, image.height()/2).red();
            const int index = qRound(p.m_currentPositionUs * 60. / 1e6);
            INTEROP_CHECK(qAbs(luma - (index%2 ? 191 : 75)) <= 7);
            return true;
        };
        const auto fast = [&] {
            const int n = s.blits, uploads = s.uploads, count = transfers.load();
            INTEROP_CHECK(tick());
            INTEROP_CHECK(gl.m_interopVisible);
            INTEROP_CHECK(s.blits == n+1);
            INTEROP_CHECK(gl.m_submittedFrame.timelineUs == p.m_currentPositionUs);
            const int draws = s.draws;
            const auto image = gl.grabFramebuffer();
            INTEROP_CHECK(!image.isNull());
            INTEROP_CHECK(s.draws > draws);
            INTEROP_CHECK(s.uploads == uploads);
            INTEROP_CHECK(transfers == count);
            const int index = qRound(p.m_currentPositionUs * 60. / 1e6);
            const int luma = image.pixelColor(image.width()/2, image.height()/2).red();
            INTEROP_CHECK(qAbs(luma - (index%2 ? 191 : 75)) <= 7);
            return true;
        };
        if (gate == 5) {
            for (auto f : {Fault::Setup, Fault::Blit, Fault::Register}) {
                gl.flushInteropCache();
                s.fault = f;
                INTEROP_CHECK(tick());
                INTEROP_CHECK(software());
                INTEROP_CHECK(!p.m_interopRejectedForDecoder);
                s.fault = Fault::None;
                INTEROP_CHECK(fast());
            }
            for (auto f : {Fault::Lock, Fault::Unlock}) {
                s.fault = f;
                INTEROP_CHECK(tick());
                INTEROP_CHECK(gl.m_interopVisible);
                const auto pts = p.m_currentPositionUs;
                gl.grabFramebuffer();
                QApplication::processEvents();
                INTEROP_CHECK(software());
                INTEROP_CHECK(p.m_currentPositionUs == pts);
                s.fault = Fault::None;
                if (f == Fault::Lock) INTEROP_CHECK(fast());
            }
            const int count = s.blits;
            INTEROP_CHECK(!gl.isInteropAvailable());
            INTEROP_CHECK(tick());
            INTEROP_CHECK(software());
            INTEROP_CHECK(count == s.blits);
            return true;
        }
        if (gate == 6) {
            for (auto *key : {"VEDITOR_D3D11_INTEROP", "VEDITOR_WGL_DX_INTEROP", "VEDITOR_GL_INTEROP"}) {
                Environment off(key, "0");
                if (gl.isInteropAvailable() || !tick() || !software() || s.blits || s.registrations)
                    return false;
            }
            s.fault = Fault::Blit;
            int failures = 0;
            while (gl.isInteropAvailable() && failures < 4) {
                ++failures;
                if (!tick() || !software()) return false;
            }
            s.fault = Fault::None;
            return failures >= 2 && failures <= 3 && !gl.isInteropAvailable()
                && tick() && software() && !s.blits;
        }

        INTEROP_CHECK(fast());
        // Pause on a bright frame so software() can detect stale frame 0.
        if (qRound(p.m_currentPositionUs * 60. / 1e6) % 2 == 0)
            INTEROP_CHECK(fast());
        const auto pausedPts = p.m_currentPositionUs;
        INTEROP_CHECK(qRound(pausedPts * 60. / 1e6) % 2 == 1);
        const int uploadsBeforePause = s.uploads;
        QImage pausedImage;
        const auto capture = QObject::connect(&p, &VideoPlayer::frameComposited,
            [&](const QImage &image) { pausedImage = image; });
        p.pause();
        QObject::disconnect(capture);
        INTEROP_CHECK(!p.m_currentFrameImage.isNull() && !p.m_rawFrameStale);
        INTEROP_CHECK(pausedImage == p.m_currentFrameImage);
        INTEROP_CHECK(p.m_lastV1RawFrame == p.m_currentFrameImage);
        INTEROP_CHECK(p.m_lastSourceFrame == p.m_currentFrameImage);
        INTEROP_CHECK(gl.m_interopVisible);
        INTEROP_CHECK(!gl.grabFramebuffer().isNull());
        INTEROP_CHECK(s.uploads == uploadsBeforePause);
        gl.setVideoTransformSelected(true);
        gl.grabFramebuffer();
        QApplication::processEvents();
        INTEROP_CHECK(p.m_currentPositionUs == pausedPts);
        INTEROP_CHECK(software());
        gl.setVideoTransformSelected(false);
        INTEROP_CHECK(p.seekInternal(200000, true, true));
        INTEROP_CHECK(p.seekInternal(100000, true, true));
        // Reproduce a software-primed cursor without replacing its decoder.
        auto *sw = p.ensureSwFrame(p.m_frame);
        INTEROP_CHECK(sw);
        INTEROP_CHECK(sw != p.m_frame);
        av_frame_unref(p.m_frame);
        av_frame_move_ref(p.m_frame, sw);
        play();
        INTEROP_CHECK(fast());
        p.setScopesVisible(true);
        INTEROP_CHECK(tick());
        INTEROP_CHECK(software());
        if (async) {
            INTEROP_CHECK(p.m_v1Epoch);
            INTEROP_CHECK(p.waitForV1ReadyForTest(*p.m_v1Epoch, 2, false, std::chrono::milliseconds(1000)));
        }
        p.setScopesVisible(false);
        if (async) {
            INTEROP_CHECK(tick());
            INTEROP_CHECK(software());
            INTEROP_CHECK(!p.m_v1Epoch);
        }
        for (int i = 0; i < 5 && !gl.m_interopVisible; ++i)
            INTEROP_CHECK(tick());
        INTEROP_CHECK(gl.m_interopVisible);
        INTEROP_CHECK(fast());
        // Reject one real decoder surface at submission. The next unmodified
        // frame must use the software path and admit the Phase 4A worker.
        {
            QScopedValueRollback<bool> inTick(p.m_playbackTickInProgress, true);
            QScopedValueRollback<bool> inlinePump(p.m_inlineInterop, true);
            INTEROP_CHECK(p.interopEligible(p.m_currentPositionUs));
            INTEROP_CHECK(!p.m_v1Epoch);
            INTEROP_CHECK(p.decodeNextFrame(false, nullptr, p.m_frame, true));
            INTEROP_CHECK(p.m_frame->format == AV_PIX_FMT_D3D11);
            if (async)
                p.m_frame->color_trc = AVCOL_TRC_SMPTE2084; // Reject during extraction.
            else
                --p.m_frame->height; // Odd visible height triggers Match::Invalid on a valid surface.
            INTEROP_CHECK(p.presentDecodedFrame(p.m_frame, true));
            INTEROP_CHECK(p.m_interopRejectedForDecoder);
            INTEROP_CHECK(!p.interopEligible(p.m_currentPositionUs));
            INTEROP_CHECK(software());
        }
        INTEROP_CHECK(tick());
        INTEROP_CHECK(software());
        if (async) {
            INTEROP_CHECK(p.m_v1Epoch);
            INTEROP_CHECK(p.waitForV1ReadyForTest(*p.m_v1Epoch, 1, false, std::chrono::milliseconds(1000)));
        }
        p.pause();
        p.loadFile(path);
        INTEROP_CHECK(!p.m_interopRejectedForDecoder);
        play();
        INTEROP_CHECK(fast());
        p.setExposureAidMode(exposureaid::AidMode::Zebra);
        INTEROP_CHECK(tick());
        INTEROP_CHECK(software());
        p.pause();
        p.setExposureAidMode(exposureaid::AidMode::None);
        p.loadFile(alternate);
        play();
        INTEROP_CHECK(fast());
        INTEROP_CHECK(p.m_frame);
        INTEROP_CHECK(p.m_frame->width == 640);
        QElapsedTimer elapsed;
        elapsed.start();
        for (int i = 0; i < 15; ++i)
            INTEROP_CHECK(fast());
        qInfo() << "[interop] playback async" << async << "fps" << 15000./qMax<qint64>(1, elapsed.elapsed())
                << "live handles" << s.registrations-s.releases;
        // A second layer starts between scheduling and the committed PTS.
        // Exercise the submission-time veto independently of worker admission.
        PlaybackEntry base;
        base.filePath = alternate;
        base.clipOut = base.timelineEnd = 1.5;
        auto overlay = base;
        overlay.sourceTrack = 1;
        overlay.timelineStart = (p.m_currentPositionUs + 8000) / 1e6;
        {
            QScopedValueRollback<QVector<PlaybackEntry>> entries(p.m_sequence, QVector<PlaybackEntry>{base, overlay});
            QScopedValueRollback<int> primary(p.m_activeEntry, 0);
            QScopedValueRollback<bool> inTick(p.m_playbackTickInProgress, true);
            INTEROP_CHECK(p.interopEligible(p.m_currentPositionUs));
            INTEROP_CHECK(!p.interopEligible(p.m_currentPositionUs + 17000));
            const int before = s.blits;
            QScopedValueRollback<bool> inlinePump(p.m_inlineInterop, true);
            INTEROP_CHECK(p.decodeNextFrame(true, nullptr, nullptr, true));
            INTEROP_CHECK(s.blits == before);
            INTEROP_CHECK(software());
        }
        Environment off("VEDITOR_D3D11_INTEROP", "0");
        elapsed.restart();
        const int blits = s.blits;
        for (int i = 0; i < 6; ++i) {
            INTEROP_CHECK(tick());
            INTEROP_CHECK(software());
        }
        qInfo() << "[interop] opt-out fps" << 6000./qMax<qint64>(1, elapsed.elapsed())
                << "blits" << s.blits-blits << "live handles" << s.registrations-s.releases;
        INTEROP_CHECK(s.blits == blits);
        return true;
    }

#undef INTEROP_CHECK

    static bool stress(Device &d)
    {
        Stats stats;
        GLPreview gl;
        Pattern p;
        const int seconds = qBound(0, qEnvironmentVariableIntValue("VEDITOR_D3D11_INTEROP_STRESS_SEC"), 3600);
        if (!show(gl, stats) || !p.make(d, 3840, 2160, 0)) return false;
        for (bool flush : {true, false}) {
            stats.flush = flush;
            QElapsedTimer elapsed;
            elapsed.start();
            std::vector<qint64> blits, locks;
            int frames = 0;
            do {
                const int slice = frames%2;
                if (!gl.displayD3D11Frame(p.input(slice), 16./9, frames*16667LL)
                    || !upright(gl.grabFramebuffer(), slice, 16./9)) return false;
                blits.push_back(stats.blitNs);
                locks.push_back(stats.lockNs);
                ++frames;
                if (seconds && !(frames%60)) QApplication::processEvents();
            } while (frames < 30 || elapsed.elapsed() < seconds*1000LL);
            const auto p95 = [](auto &v) {
                std::sort(v.begin(), v.end());
                return v[(v.size()-1)*95/100]/1e6;
            };
            qInfo() << "[interop] flush" << flush << "frames" << frames
                    << "fps" << frames*1000./qMax<qint64>(elapsed.elapsed(), 1)
                    << "p95 ms blit/lock" << p95(blits) << p95(locks)
                    << "handles" << stats.registrations-stats.releases
                    << "device status" << d.dev->GetDeviceRemovedReason();
            if (FAILED(d.dev->GetDeviceRemovedReason()) || stats.registrations != 1) return false;
        }
        return true;
    }
#endif
};

int runD3D11InteropBlitSelftest()
{
    selftest::GateTally tally;
    const bool strict = qgetenv("VEDITOR_D3D11_INTEROP_REQUIRE_HW") == "1";
    const auto missing = [&](int first, int last, const char *reason) {
        for (int i = first; i <= last; ++i) {
            if (strict) tally.gate(i, false, reason);
            else tally.skip(i, reason);
        }
    };
    const auto finish = [&] {
        tally.gate(8, InteropProbe::portable(), "portable dispatch");
        return tally.finish("d3d11-interop-blit");
    };
#ifdef _WIN32
    Environment enable("VEDITOR_D3D11_INTEROP", nullptr);
    Environment legacy("VEDITOR_GL_INTEROP", nullptr);
    Environment policy("VEDITOR_WGL_DX_INTEROP", nullptr);
    Environment hud("VEDITOR_PERF_HUD", "1");
    Device d;
    if (!d.create()) {
        missing(1, 7, "hardware D3D11 video device unavailable");
        return finish();
    }
    tally.gate(1, slices(d), "NV12 array and visible crop");
    tally.gate(2, colors(d) && (!strict || colors(d, true)), "matrix and range parity");
    InteropProbe::Stats stats;
    GLPreview gl;
    if (QApplication::platformName() != QStringLiteral("windows") || !InteropProbe::show(gl, stats)) {
        missing(3, 7, "desktop WGL_NV_DX_interop2 unavailable");
        return finish();
    }
    tally.gate(3, InteropProbe::draw(d, gl, stats)
        && (!strict || InteropProbe::changeFormat(d, gl, stats)), "RGBA draw and HUD");
    tally.gate(4, InteropProbe::lifetime(d), "registration lifetime");
    QTemporaryDir dir;
    const auto path = dir.filePath("primary.mkv");
    const auto alternate = dir.filePath("alternate.mkv");
    auto fixture = Fixture::Failed;
    if (dir.isValid()) {
        // h264_mf cannot run in the Qt GUI thread's COM STA.
        std::thread encoder([&] {
            fixture = makeClip(path, 320, 192);
            if (fixture == Fixture::Written) fixture = makeClip(alternate, 640, 352);
        });
        encoder.join();
    }
    if (fixture == Fixture::Unavailable) {
        missing(5, 7, "H.264 fixture encoder unavailable");
        return finish();
    }
    const bool written = fixture == Fixture::Written;
    tally.gate(5, written && InteropProbe::invalid(d) && InteropProbe::player(path, alternate, 5, false),
               "invalid input and synchronous/late recovery");
    tally.gate(6, written && InteropProbe::player(path, alternate, 6, false), "policy and breaker");
    tally.gate(7, written && InteropProbe::player(path, alternate, 7, true)
        && InteropProbe::player(path, alternate, 7, false) && InteropProbe::stress(d),
        "playback and alternating surfaces");
#else
    missing(1, 7, "Windows D3D11/WGL required");
#endif
    return finish();
}
