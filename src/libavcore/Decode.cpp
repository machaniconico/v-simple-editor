#include "Decode.h"

#include <cmath>
#include <cstdio>
#include <string>
#include <utility>

extern "C" {
#include <libavutil/avutil.h>
#include <libavutil/error.h>
#include <libavutil/hwcontext.h>
#include <libavutil/mathematics.h>
}

namespace libavcore {

namespace {

bool prepareHardwareDecode(AVCodecContext* ctx, const AVCodec* codec)
{
#ifdef _WIN32
    for (int i = 0; const auto* config = avcodec_get_hw_config(codec, i); ++i) {
        if (config->device_type != AV_HWDEVICE_TYPE_D3D11VA
            || config->pix_fmt != AV_PIX_FMT_D3D11
            || !(config->methods & AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX))
            continue;
        if (av_hwdevice_ctx_create(&ctx->hw_device_ctx, config->device_type,
                                   nullptr, nullptr, 0) < 0)
            return false;
        ctx->thread_count = 1;
        ctx->get_format = [](AVCodecContext*, const AVPixelFormat* formats) {
            for (; *formats != AV_PIX_FMT_NONE; ++formats)
                if (*formats == AV_PIX_FMT_D3D11) return AV_PIX_FMT_D3D11;
            return AV_PIX_FMT_NONE;
        };
        return true;
    }
#else
    (void)ctx;
    (void)codec;
#endif
    return false;
}

std::string ffmpegErrorString(int err)
{
    char buf[AV_ERROR_MAX_STRING_SIZE] = {};
    if (av_strerror(err, buf, sizeof(buf)) < 0) {
        return std::to_string(err);
    }
    return std::string(buf);
}

bool validRational(AVRational r)
{
    return r.num > 0 && r.den > 0;
}

std::string codecNameFor(const AVCodecParameters* par)
{
    if (!par) return std::string();
    const char* name = avcodec_get_name(par->codec_id);
    return name ? std::string(name) : std::string();
}

int64_t streamDurationUs(const AVFormatContext* format, const AVStream* stream)
{
    if (stream && stream->duration != AV_NOPTS_VALUE && stream->duration >= 0
        && validRational(stream->time_base)) {
        const AVRational usTimeBase = {1, AV_TIME_BASE};
        return av_rescale_q(stream->duration, stream->time_base,
                            usTimeBase);
    }
    if (format && format->duration != AV_NOPTS_VALUE
        && format->duration >= 0) {
        return static_cast<int64_t>(format->duration);
    }
    return 0;
}

AVRational bestFrameRate(AVFormatContext* format, AVStream* stream)
{
    if (!stream) return AVRational{0, 1};

    const AVRational guessed = av_guess_frame_rate(format, stream, nullptr);
    if (validRational(guessed)) return guessed;
    if (validRational(stream->avg_frame_rate)) return stream->avg_frame_rate;
    if (validRational(stream->r_frame_rate)) return stream->r_frame_rate;
    return AVRational{0, 1};
}

} // namespace

MediaDecoder::MediaDecoder() = default;

MediaDecoder::~MediaDecoder()
{
    releaseAll();
}

AudioStreamProps::AudioStreamProps() = default;

AudioStreamProps::AudioStreamProps(const AudioStreamProps& other)
{
    *this = other;
}

AudioStreamProps& AudioStreamProps::operator=(const AudioStreamProps& other)
{
    if (this == &other) return *this;

    av_channel_layout_uninit(&channelLayout);
    channelLayout = AVChannelLayout{};

    sampleRate = other.sampleRate;
    channels = other.channels;
    sampleFormat = other.sampleFormat;
    timeBase = other.timeBase;
    codecName = other.codecName;

    if (other.channelLayout.nb_channels > 0) {
        av_channel_layout_copy(&channelLayout, &other.channelLayout);
    }

    return *this;
}

AudioStreamProps::AudioStreamProps(AudioStreamProps&& other) noexcept
{
    *this = std::move(other);
}

AudioStreamProps& AudioStreamProps::operator=(AudioStreamProps&& other) noexcept
{
    if (this == &other) return *this;

    av_channel_layout_uninit(&channelLayout);

    sampleRate = other.sampleRate;
    channels = other.channels;
    channelLayout = other.channelLayout;
    sampleFormat = other.sampleFormat;
    timeBase = other.timeBase;
    codecName = std::move(other.codecName);

    other.sampleRate = 0;
    other.channels = 0;
    other.channelLayout = AVChannelLayout{};
    other.sampleFormat = AV_SAMPLE_FMT_NONE;
    other.timeBase = AVRational{0, 1};

    return *this;
}

AudioStreamProps::~AudioStreamProps()
{
    av_channel_layout_uninit(&channelLayout);
}

void MediaDecoder::clearPacketQueue(std::deque<AVPacket*>& queue)
{
    for (AVPacket* pkt : queue) {
        av_packet_free(&pkt);
    }
    queue.clear();
}

void MediaDecoder::resetProps()
{
    m_videoProps = VideoStreamProps{};
    m_audioProps = AudioStreamProps{};
}

void MediaDecoder::releaseAll()
{
    clearPacketQueue(m_hwStartupPackets);
    clearPacketQueue(m_videoPackets);
    clearPacketQueue(m_audioPackets);

    if (m_readPacket) { av_packet_free(&m_readPacket); }
    if (m_videoFrame) { av_frame_free(&m_videoFrame); }
    if (m_audioFrame) { av_frame_free(&m_audioFrame); }
    if (m_videoCtx) { avcodec_free_context(&m_videoCtx); }
    if (m_audioCtx) { avcodec_free_context(&m_audioCtx); }
    if (m_format) { avformat_close_input(&m_format); }

    m_audioFrameCallback = {};
    m_options = {};
    m_usedHwDecode = false;
    m_hwDecodeFallbackTriggered = false;
    m_videoFailed = false;
    m_audioFailed = false;
    m_corruptPacketCount = 0;
    m_readFailed = false;
    resetProps();

    m_videoStreamIndex = -1;
    m_audioStreamIndex = -1;
    m_inputEnded = true;
    m_videoFlushSent = false;
    m_audioFlushSent = false;
    m_videoEnded = true;
    m_audioEnded = true;
}

std::optional<std::string> MediaDecoder::openDecoderForStream(
    int streamIndex,
    AVCodecContext** outCtx,
    const char* label)
{
    if (!m_format || !outCtx || streamIndex < 0
        || static_cast<unsigned>(streamIndex) >= m_format->nb_streams) {
        return std::string("MediaDecoder: invalid ") + label + " stream";
    }

    AVStream* stream = m_format->streams[streamIndex];
    if (!stream || !stream->codecpar) {
        return std::string("MediaDecoder: missing codec parameters for ")
               + label + " stream";
    }

    const AVCodec* decoder = avcodec_find_decoder(stream->codecpar->codec_id);
    if (!decoder) {
        return std::string("MediaDecoder: no decoder for ") + label
               + " codec '" + codecNameFor(stream->codecpar) + "'";
    }

    AVCodecContext* ctx = avcodec_alloc_context3(decoder);
    if (!ctx) {
        return std::string("MediaDecoder: failed to allocate ") + label
               + " decoder context";
    }

    int rc = avcodec_parameters_to_context(ctx, stream->codecpar);
    if (rc < 0) {
        avcodec_free_context(&ctx);
        return std::string("MediaDecoder: failed to copy ") + label
               + " codec parameters: " + ffmpegErrorString(rc);
    }
    ctx->pkt_timebase = stream->time_base;
    if (m_options.threadCount >= 0) ctx->thread_count = m_options.threadCount;
    if (m_options.audioPacketCallback && streamIndex == m_audioStreamIndex) ctx->thread_count = 1;
    if (m_options.threadType != 0) ctx->thread_type = m_options.threadType;

    if (streamIndex == m_videoStreamIndex && m_options.allowHwDecode
        && !m_hwDecodeFallbackTriggered) {
        if (!m_options.injectHwDecodeInitFailureForTest && prepareHardwareDecode(ctx, decoder)) {
            if (avcodec_open2(ctx, decoder, nullptr) >= 0) {
                *outCtx = ctx;
                return std::nullopt;
            }
            avcodec_free_context(&ctx);
            m_hwDecodeFallbackTriggered = true;
            return openDecoderForStream(streamIndex, outCtx, label);
        }
        m_hwDecodeFallbackTriggered = true;
    }
    if (streamIndex == m_videoStreamIndex && m_hwDecodeFallbackTriggered
        && m_options.threadCount == 1)
        ctx->thread_count = 0; // Default single-thread option becomes automatic MT on fallback.
    rc = avcodec_open2(ctx, decoder, nullptr);
    if (rc < 0) {
        avcodec_free_context(&ctx);
        return std::string("MediaDecoder: failed to open ") + label
               + " decoder: " + ffmpegErrorString(rc);
    }

    *outCtx = ctx;
    return std::nullopt;
}

std::optional<std::string> MediaDecoder::open(const std::string& path,
                                              bool wantAudio)
{
    DecodeOptions opts;
    opts.decodeAudio = wantAudio;
    return open(path, opts);
}

std::optional<std::string> MediaDecoder::open(const std::string& path,
                                              const DecodeOptions& opts)
{
    releaseAll();

    if (path.empty()) {
        return std::string("MediaDecoder: input path is empty");
    }

    m_options = opts;
    if (opts.shouldCancel) {
        m_format = avformat_alloc_context();
        if (!m_format) return std::string("MediaDecoder: cannot allocate input context");
        m_format->interrupt_callback = {
            [](void* opaque) -> int {
                return static_cast<MediaDecoder*>(opaque)->m_options.shouldCancel();
            }, this
        };
    }

    int rc = avformat_open_input(&m_format, path.c_str(), nullptr, nullptr);
    if (rc < 0) {
        releaseAll();
        return std::string("MediaDecoder: cannot open input '") + path
               + "': " + ffmpegErrorString(rc);
    }

    rc = avformat_find_stream_info(m_format, nullptr);
    if (rc < 0) {
        releaseAll();
        return std::string("MediaDecoder: cannot read stream info for '")
               + path + "': " + ffmpegErrorString(rc);
    }

    for (unsigned i = 0; i < m_format->nb_streams; ++i) {
        AVStream* stream = m_format->streams[i];
        if (!stream || !stream->codecpar) continue;

        if (!opts.audioOnly && m_videoStreamIndex < 0
            && stream->codecpar->codec_type == AVMEDIA_TYPE_VIDEO) {
            m_videoStreamIndex = static_cast<int>(i);
        } else if ((opts.audioOnly || opts.decodeAudio || opts.audioPacketCallback)
                   && m_audioStreamIndex < 0
                   && stream->codecpar->codec_type == AVMEDIA_TYPE_AUDIO) {
            m_audioStreamIndex = static_cast<int>(i);
        } else if (opts.audioOnly || !opts.decodeAudio) {
            stream->discard = AVDISCARD_ALL;
        }
    }

    if (opts.audioOnly && m_audioStreamIndex < 0) {
        releaseAll();
        return std::string("MediaDecoder: no audio stream in input '")
               + path + "'";
    }
    if (!opts.audioOnly && m_videoStreamIndex < 0) {
        releaseAll();
        return std::string("MediaDecoder: no video stream in input '")
               + path + "'";
    }

    if (!opts.audioOnly) {
        if (auto err = openDecoderForStream(m_videoStreamIndex, &m_videoCtx,
                                            "video")) {
            releaseAll();
            return err;
        }
    }

    if ((opts.audioOnly || opts.decodeAudio) && m_audioStreamIndex >= 0) {
        if (auto err = openAudioDecoder()) {
            releaseAll();
            return err;
        }
    }

    m_readPacket = av_packet_alloc();
    if (m_videoCtx) m_videoFrame = av_frame_alloc();
    if (!m_readPacket || (m_videoCtx && !m_videoFrame)) {
        releaseAll();
        return std::string("MediaDecoder: failed to allocate decode buffers");
    }

    if (m_videoCtx) {
        AVStream* videoStream = m_format->streams[m_videoStreamIndex];
        m_videoProps.width = m_videoCtx->width;
        m_videoProps.height = m_videoCtx->height;
        m_videoProps.frameRate = bestFrameRate(m_format, videoStream);
        m_videoProps.pixelFormat = m_videoCtx->pix_fmt;
        m_videoProps.timeBase = videoStream->time_base;
        m_videoProps.startTime = videoStream->start_time;
        m_videoProps.durationUs = streamDurationUs(m_format, videoStream);
        m_videoProps.codecName = codecNameFor(videoStream->codecpar);

        // Container duration can include trailing audio, and guessed fps can
        // describe the peak rate of a variable-frame-rate stream.
        if (videoStream->nb_frames > 0) {
            m_videoProps.expectedFrames = static_cast<double>(videoStream->nb_frames);
        } else if (videoStream->duration > 0 && validRational(videoStream->time_base)
                   && validRational(videoStream->avg_frame_rate)) {
            m_videoProps.expectedFrames = videoStream->duration * av_q2d(videoStream->time_base)
                                          * av_q2d(videoStream->avg_frame_rate);
        }
    }

    m_inputEnded = false;
    m_videoFlushSent = (m_videoCtx == nullptr);
    m_audioFlushSent = (m_audioCtx == nullptr);
    m_videoEnded = (m_videoCtx == nullptr);
    m_audioEnded = (m_audioCtx == nullptr);

    return std::nullopt;
}

const AVStream* MediaDecoder::audioStream() const
{
    return m_audioStreamIndex >= 0 ? m_format->streams[m_audioStreamIndex] : nullptr;
}

std::optional<std::string> MediaDecoder::openAudioDecoder()
{
    if (auto err = openDecoderForStream(m_audioStreamIndex, &m_audioCtx, "audio"))
        return err;
    m_audioFrame = av_frame_alloc();
    if (!m_audioFrame) return std::string("Failed to allocate audio frame");

    m_audioProps.sampleRate = m_audioCtx->sample_rate;
    m_audioProps.channels = m_audioCtx->ch_layout.nb_channels;
    m_audioProps.sampleFormat = m_audioCtx->sample_fmt;
    m_audioProps.timeBase = audioStream()->time_base;
    m_audioProps.codecName = codecNameFor(audioStream()->codecpar);
    if (m_audioProps.channels > 0) {
        const int rc = av_channel_layout_copy(&m_audioProps.channelLayout, &m_audioCtx->ch_layout);
        if (rc < 0)
            return std::string("MediaDecoder: failed to copy audio channel layout: ")
                   + ffmpegErrorString(rc);
    }
    return std::nullopt;
}

std::optional<std::string> MediaDecoder::setAudioFrameCallback(
    std::function<bool(const AVFrame*)> callback)
{
    if (!callback || !audioStream() || m_audioCtx || !m_options.audioPacketCallback)
        return std::string("Audio packet delivery is not active");
    if (auto err = openAudioDecoder()) {
        releaseAll();
        return err;
    }
    m_audioFrameCallback = std::move(callback);
    m_audioEnded = m_audioFlushSent = false;
    return std::nullopt;
}

bool MediaDecoder::deliverAudio(const AVPacket* packet)
{
    const auto cancelled = [&] { return m_options.shouldCancel && m_options.shouldCancel(); };
    if (cancelled()) return false;
    if (!m_audioFrameCallback)
        return !packet || m_options.audioPacketCallback(packet);

    const auto skipAudio = [&](int error) {
        if (cancelled()) return false;
        std::fprintf(stderr, "MediaDecoder: warning: skipping damaged audio: %s\n",
                     ffmpegErrorString(error).c_str());
        return true;
    };
    const int sent = avcodec_send_packet(m_audioCtx, packet);
    if (sent < 0) return skipAudio(sent);
    while (!cancelled()) {
        const int rc = avcodec_receive_frame(m_audioCtx, m_audioFrame);
        if (rc == AVERROR_EOF || rc == AVERROR(EAGAIN)) return true;
        if (rc < 0) return skipAudio(rc);
        // Matroska PCM often carries only a channel count. swresample
        // resolves that to a default layout and checks it on every frame.
        auto &layout = m_audioFrame->ch_layout;
        if (layout.order == AV_CHANNEL_ORDER_UNSPEC && layout.nb_channels > 0)
            av_channel_layout_default(&layout, layout.nb_channels);
        if (!m_audioFrameCallback(m_audioFrame)) return false;
    }
    return false;
}

bool MediaDecoder::queuePacket(std::deque<AVPacket*>& queue,
                               const AVPacket* pkt)
{
    AVPacket* queued = av_packet_alloc();
    if (!queued) return false;

    const int rc = av_packet_ref(queued, pkt);
    if (rc < 0) {
        av_packet_free(&queued);
        return false;
    }

    queue.push_back(queued);
    return true;
}

void MediaDecoder::dispatchPacketToQueue(const AVPacket* pkt)
{
    if (!pkt) return;
    if (pkt->stream_index == m_videoStreamIndex && m_videoCtx) {
        if (!queuePacket(m_videoPackets, pkt)) {
            m_videoEnded = true;
        }
    } else if (pkt->stream_index == m_audioStreamIndex && m_audioCtx) {
        if (!queuePacket(m_audioPackets, pkt)) {
            m_audioEnded = true;
        }
    }
}

AVFrame* MediaDecoder::nextFrame(bool video)
{
    AVCodecContext* ctx = video ? m_videoCtx : m_audioCtx;
    AVFrame* frame = video ? m_videoFrame : m_audioFrame;
    bool& ended = video ? m_videoEnded : m_audioEnded;
    bool& failed = video ? m_videoFailed : m_audioFailed;
    bool& flushSent = video ? m_videoFlushSent : m_audioFlushSent;
    std::deque<AVPacket*>& ownQueue =
        video ? m_videoPackets : m_audioPackets;
    const int targetStream = video ? m_videoStreamIndex : m_audioStreamIndex;

    if (!ctx || !frame || ended) return nullptr;

    av_frame_unref(frame);

    const bool hwStartup = video && ctx->hw_device_ctx && !m_usedHwDecode;
    auto send = [&](const AVPacket* packet) {
        if (hwStartup && !queuePacket(m_hwStartupPackets, packet)) {
            m_readFailed = true;
            return AVERROR(ENOMEM);
        }
        // Bound retained packets even on malformed streams with no output.
        if (hwStartup && m_hwStartupPackets.size() >= 64) return AVERROR_INVALIDDATA;
        return avcodec_send_packet(ctx, packet);
    };
    // A returned frame resets the budget. A successful send alone does not:
    // threaded decoders may report corruption only on receive.
    int errors = 0;
    auto recover = [&](int error) {
        if (!hwStartup && error == AVERROR_INVALIDDATA && errors < m_options.maxConsecutiveErrors) {
            ++errors;
            if (video) ++m_corruptPacketCount;
            return true;
        }
        ended = true;
        if (error != AVERROR_EOF) failed = true;
        return false;
    };

    while (true) {
        if (m_options.shouldCancel && m_options.shouldCancel()) return nullptr;
        int rc = avcodec_receive_frame(ctx, frame);
        if (rc == 0) {
            return frame;
        }
        if (rc != AVERROR(EAGAIN)) {
            if (recover(rc)) continue;
            return nullptr;
        }

        if (!ownQueue.empty()) {
            AVPacket* pkt = ownQueue.front();
            ownQueue.pop_front();
            rc = send(pkt);
            av_packet_free(&pkt);
            if (rc < 0 && !recover(rc)) return nullptr;
            continue;
        }

        if (m_inputEnded) {
            if (!flushSent) {
                rc = avcodec_send_packet(ctx, nullptr);
                if (rc == 0 || rc == AVERROR_EOF) {
                    flushSent = true;
                    continue;
                }
                if (rc != AVERROR(EAGAIN) && !recover(rc)) return nullptr;
            } else {
                ended = true;
                return nullptr;
            }
            continue;
        }

        rc = av_read_frame(m_format, m_readPacket);
        if (rc < 0) {
            av_packet_unref(m_readPacket);
            m_readFailed = rc != AVERROR_EOF;
            if (!m_readFailed && m_audioFrameCallback) {
                m_audioEnded = m_audioFlushSent = true;
                if (!deliverAudio(nullptr)) {
                    if (m_options.shouldCancel && m_options.shouldCancel()) return nullptr;
                    m_readFailed = true;
                }
            }
            m_inputEnded = true;
            continue;
        }

        if (m_readPacket->stream_index == targetStream) {
            if (video && (m_readPacket->flags & AV_PKT_FLAG_CORRUPT))
                ++m_corruptPacketCount;
            rc = send(m_readPacket);
            av_packet_unref(m_readPacket);
            if (rc < 0 && !recover(rc)) return nullptr;
        } else {
            if (video && !m_options.decodeAudio && m_options.audioPacketCallback
                && m_readPacket->stream_index == m_audioStreamIndex) {
                if (!deliverAudio(m_readPacket)) {
                    av_packet_unref(m_readPacket);
                    if (m_options.shouldCancel && m_options.shouldCancel()) return nullptr;
                    m_readFailed = m_videoEnded = true;
                    return nullptr;
                }
            } else {
                dispatchPacketToQueue(m_readPacket);
            }
            av_packet_unref(m_readPacket);
        }
    }
}

AVFrame* MediaDecoder::nextVideoFrame()
{
    AVFrame* frame = nextFrame(true);
    if (!m_videoCtx || !m_videoCtx->hw_device_ctx) return frame;
    if (!frame && (m_readFailed || !m_videoEnded
                   || (m_hwStartupPackets.empty() && !m_videoFailed)))
        return nullptr;

    if (frame && frame->format == AV_PIX_FMT_D3D11) {
        AVFrame* sw = av_frame_alloc();
        const bool ok = sw && av_hwframe_transfer_data(sw, frame, 0) >= 0
                        && av_frame_copy_props(sw, frame) >= 0;
        av_frame_unref(frame);
        if (ok) av_frame_move_ref(frame, sw);
        av_frame_free(&sw);
        if (ok) {
            m_usedHwDecode = true;
            clearPacketQueue(m_hwStartupPackets);
            return frame;
        }
    }
    if (m_usedHwDecode) {
        m_videoFailed = m_videoEnded = true;
        return nullptr;
    }

    // Replay only compressed video already submitted. The demux position,
    // audio callbacks, and packets queued by an audio pull stay intact.
    m_hwDecodeFallbackTriggered = true;
    av_frame_unref(m_videoFrame);
    avcodec_free_context(&m_videoCtx);
    if (openDecoderForStream(m_videoStreamIndex, &m_videoCtx, "video")) {
        m_videoFailed = m_videoEnded = true;
        return nullptr;
    }
    while (!m_hwStartupPackets.empty()) {
        m_videoPackets.push_front(m_hwStartupPackets.back());
        m_hwStartupPackets.pop_back();
    }
    m_videoFailed = m_videoEnded = m_videoFlushSent = false;
    return nextFrame(true);
}

AVFrame* MediaDecoder::nextAudioFrame()
{
    return m_audioFrameCallback ? nullptr : nextFrame(false);
}

void MediaDecoder::resetDecodeStateAfterSeek()
{
    m_videoFailed = false;
    m_audioFailed = false;
    m_corruptPacketCount = 0;
    m_readFailed = false;
    if (m_videoCtx) avcodec_flush_buffers(m_videoCtx);
    if (m_audioCtx) avcodec_flush_buffers(m_audioCtx);
    if (m_readPacket) av_packet_unref(m_readPacket);
    if (m_videoFrame) av_frame_unref(m_videoFrame);
    if (m_audioFrame) av_frame_unref(m_audioFrame);
    clearPacketQueue(m_hwStartupPackets);
    clearPacketQueue(m_videoPackets);
    clearPacketQueue(m_audioPackets);

    m_inputEnded = false;
    m_videoFlushSent = false;
    m_audioFlushSent = (m_audioCtx == nullptr);
    m_videoEnded = (m_videoCtx == nullptr);
    m_audioEnded = (m_audioCtx == nullptr);
}

std::optional<std::string> MediaDecoder::seek(double seconds)
{
    if (!m_format || !m_videoCtx || m_videoStreamIndex < 0) {
        return std::string("MediaDecoder: seek called before open");
    }
    if (!std::isfinite(seconds)) {
        return std::string("MediaDecoder: seek target is not finite");
    }
    if (seconds < 0.0) seconds = 0.0;

    AVStream* videoStream = m_format->streams[m_videoStreamIndex];
    const int64_t targetUs = static_cast<int64_t>(
        seconds * static_cast<double>(AV_TIME_BASE));
    const AVRational usTimeBase = {1, AV_TIME_BASE};
    const int64_t targetTs =
        av_rescale_q(targetUs, usTimeBase, videoStream->time_base);

    int rc = av_seek_frame(m_format, m_videoStreamIndex, targetTs,
                           AVSEEK_FLAG_BACKWARD);
    if (rc < 0) {
        rc = av_seek_frame(m_format, -1, targetUs, AVSEEK_FLAG_BACKWARD);
    }
    if (rc < 0) {
        return std::string("MediaDecoder: seek failed: ")
               + ffmpegErrorString(rc);
    }

    resetDecodeStateAfterSeek();
    return std::nullopt;
}

} // namespace libavcore
