#pragma once

#include <QImage>
#include "../color/SwsColorParams.h"
#include "D3D11Nv12Blitter.h"
#include <cstring>
extern "C" {
#include <libavutil/frame.h>
#include <libavutil/imgutils.h>
#include <libavutil/mem.h>
#include <libswscale/swscale.h>
}

namespace playback {

inline bool resolveNv12Color(const AVFrame &f, Nv12Color &color)
{
    const auto cs = swscolor::resolveColorspace(f.colorspace, f.width, f.height);
    const auto range = swscolor::resolveRange(f.color_range);
    if ((cs != AVCOL_SPC_BT709 && cs != AVCOL_SPC_SMPTE170M && cs != AVCOL_SPC_BT470BG)
        || (range != AVCOL_RANGE_MPEG && range != AVCOL_RANGE_JPEG)
        || (f.color_primaries != AVCOL_PRI_UNSPECIFIED && f.color_primaries != AVCOL_PRI_BT709
            && f.color_primaries != AVCOL_PRI_SMPTE170M && f.color_primaries != AVCOL_PRI_BT470BG)
        || (f.color_trc != AVCOL_TRC_UNSPECIFIED && f.color_trc != AVCOL_TRC_BT709
            && f.color_trc != AVCOL_TRC_SMPTE170M && f.color_trc != AVCOL_TRC_IEC61966_2_1))
        return false;
    color = {cs == AVCOL_SPC_BT709, range == AVCOL_RANGE_JPEG};
    return true;
}

// Confined to one decoder. Only the copied QImage may outlive that decoder.
class PlaybackSwsBuffer {
public:
    PlaybackSwsBuffer() = default;
    PlaybackSwsBuffer(const PlaybackSwsBuffer &) = delete;
    PlaybackSwsBuffer &operator=(const PlaybackSwsBuffer &) = delete;
    ~PlaybackSwsBuffer() { reset(); }

    void reset()
    {
        sws_freeContext(nv12_);
        nv12_ = nullptr;
        av_freep(&data_[0]);
        for (auto &slot : images_)
            slot = {};
    }

    quint64 allocCount() const { return allocations_; }

    QImage scaleFrameToQImagePadded(SwsContext *&ctx, const AVFrame *frame,
                                   QSize size, AVPixelFormat format, bool d3d11 = false)
    {
        const auto imageFormat = format == AV_PIX_FMT_RGB24 ? QImage::Format_RGB888
            : format == AV_PIX_FMT_RGBA ? QImage::Format_RGBA8888
            : format == AV_PIX_FMT_RGBA64LE ? QImage::Format_RGBA64 : QImage::Format_Invalid;
        if (!frame || frame->width <= 0 || frame->height <= 0 || size.isEmpty()
            || imageFormat == QImage::Format_Invalid
            || av_image_check_size(frame->width, frame->height, 0, nullptr) < 0
            || av_image_check_size(size.width(), size.height(), 0, nullptr) < 0)
            return {};

        const auto source = static_cast<AVPixelFormat>(frame->format);
        int minimum[4] = {};
        if (!frame->data[0] || (source == AV_PIX_FMT_PAL8 && !frame->data[1])
            || av_image_fill_linesizes(minimum, source, frame->width) < 0)
            return {};
        for (int i = 0; i < 4; ++i) {
            if (minimum[i] && (!frame->data[i] || qAbs(qint64(frame->linesize[i])) < minimum[i]))
                return {};
        }
        const int rowBytes = av_image_get_linesize(format, size.width(), 0);
        if (rowBytes <= 0)
            return {};
        if (!data_[0] || size_ != size || format_ != format) {
            reset();
            if (av_image_alloc(data_, stride_, size.width(), size.height(), format, 64) < 0)
                return {};
            ++allocations_;
            size_ = size;
            format_ = format;
        }
        if (!data_[0] || stride_[0] < rowBytes)
            return {};
        const auto cached = [&](SwsContext *old) {
            return sws_getCachedContext(old, frame->width, frame->height, source,
                size.width(), size.height(), format, SWS_BILINEAR, nullptr, nullptr, nullptr);
        };
        SwsContext **selected = &ctx;
        Nv12Color color;
        if (d3d11 && (source == AV_PIX_FMT_NV12 || source == AV_PIX_FMT_P010)
            && format == AV_PIX_FMT_RGB24
            && resolveNv12Color(*frame, color)) {
            nv12_ = cached(nv12_);
            const auto *coeff = sws_getCoefficients(swscolor::swsCoeffsId(
                color.bt709 ? AVCOL_SPC_BT709 : AVCOL_SPC_SMPTE170M));
            if (nv12_ && coeff && sws_setColorspaceDetails(nv12_, coeff, color.full, coeff,
                                                          1, 0, 1 << 16, 1 << 16) >= 0)
                selected = &nv12_;
        }
        if (selected == &ctx) ctx = cached(ctx);
        if (!*selected) return {};
        if (sws_scale(*selected, frame->data, frame->linesize, 0, frame->height,
                      data_, stride_) != size.height()) {
            // Drop any partial slice state before the next frame.
            sws_freeContext(*selected);
            *selected = nullptr;
            return {};
        }

        QImage overflow;
        QImage *out = &overflow;
        for (auto &slot : images_) {
            if (slot.isNull() || slot.isDetached()) {
                out = &slot;
                break;
            }
        }
        if (out->size() != size || out->format() != imageFormat)
            *out = QImage(size, imageFormat);
        if (out->isNull() || out->bytesPerLine() < rowBytes)
            return {};
        auto *dst = out->bits();
        for (int y = 0; y < size.height(); ++y)
            std::memcpy(dst + qsizetype(y) * out->bytesPerLine(),
                        data_[0] + qsizetype(y) * stride_[0], rowBytes);
        return *out;
    }

private:
    SwsContext *nv12_ = nullptr;
    uint8_t *data_[4] = {};
    int stride_[4] = {};
    QSize size_;
    AVPixelFormat format_ = AV_PIX_FMT_NONE;
    quint64 allocations_ = 0;
    QImage images_[2];
};

} // namespace playback
