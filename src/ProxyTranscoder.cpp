#include "ProxyTranscoder.h"
#include "PerformanceProfile.h"

#include "libavcore/Decode.h"
#include "libavcore/Encode.h"
#include "libavcore/Probe.h"

#include <QFile>
#include <QFileInfo>
#include <QLibrary>
#include <QSettings>
#include <QUuid>
#include <cstdio>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include <algorithm>
#include <mutex>
#include <unordered_set>

extern "C" {
#include <libavutil/avutil.h>
#include <libavutil/frame.h>
#include <libavutil/mathematics.h>
}

namespace {
AVRational proxyFrameRate(AVRational fps)
{
    if (fps.num <= 0 || fps.den <= 0) return {30, 1};
    if (fps.num < fps.den) return {1, 1};
    if (fps.num > 240LL * fps.den) return {240, 1};

    // MPEG-4 limits the time base denominator (the fps numerator) to 16 bits.
    AVRational reduced;
    av_reduce(&reduced.num, &reduced.den, fps.num, fps.den, 65535);
    return reduced;
}

perfprofile::ProfileRecommendation proxyProfile(perfprofile::ExecutionMode mode)
{
    if (mode == perfprofile::ExecutionMode::CpuFirst) return {};
    return perfprofile::resolveProfile(mode, perfprofile::detectHardwareCapabilities());
}

bool benefitsFromHwDecode(const libavcore::VideoStreamProps &source)
{
    const auto &codec = source.codecName;
    return source.width >= 3840 || source.height >= 2160
        || codec == "hevc" || codec == "h265" || codec == "av1" || codec == "vp9";
}

std::mutex failedEncoderMutex;
std::unordered_set<std::string> failedEncoders;

bool automaticCandidate(const std::string &name, perfprofile::ExecutionMode mode)
{
    if (!libavcore::isHardwareVideoEncoderName(name)) return true;
    if (mode == perfprofile::ExecutionMode::CpuFirst) return false;
    const auto hardware = perfprofile::detectHardwareCapabilities();
    return perfprofile::resolveProfile(mode, hardware).enableHwProxyEncode
        && hardware.availableH264HwEncoders.contains(QString::fromStdString(name));
}

bool previouslyFailed(const std::string &name)
{
    std::lock_guard<std::mutex> lock(failedEncoderMutex);
    return failedEncoders.count(name) != 0;
}

QString automaticEncoder(bool skipFailed)
{
    const auto mode = perfprofile::currentExecutionMode();
    libavcore::EncodeRequest request;
    request.videoCodecName = "h264_mf";
    request.useHardwareAccel = proxyProfile(mode).enableHwProxyEncode;
    for (const auto &name : libavcore::videoEncoderCandidateNames(request)) {
        if (libavcore::encoderAvailable(name) && automaticCandidate(name, mode)
            && (!skipFailed || !previouslyFailed(name)))
            return QString::fromStdString(name);
    }
    return QStringLiteral("mpeg4");
}
} // namespace

QString inProcessH264FallbackEncoderName()
{
    return automaticEncoder(true);
}

namespace ProxyTranscoder {
// Session failures must not invalidate existing proxy paths or fingerprints.
QString automaticEncoderForFingerprint()
{
    return automaticEncoder(false);
}
} // namespace ProxyTranscoder

std::int64_t proxyVideoBitrateBits(const ProxyConfig &config, QualityPreset preset, double fps)
{
    const double bitsPerPixel =
        (preset == QualityPreset::High) ? 0.18 :
        (preset == QualityPreset::Low)  ? 0.07 : 0.11;
    const double safeFps = std::clamp(fps, 1.0, 240.0);
    const double target =
        static_cast<double>(std::max(1, config.proxyWidth))
        * static_cast<double>(std::max(1, config.proxyHeight))
        * safeFps
        * bitsPerPixel;

    const std::int64_t floor =
        (preset == QualityPreset::High) ? 1'200'000 :
        (preset == QualityPreset::Low)  ?   400'000 : 800'000;
    return std::max(floor, static_cast<std::int64_t>(target));
}

ProxyTranscodeResult runProxyTranscode(const ProxyTranscodeJob &job,
                                       std::atomic_bool &cancelRequested)
{
    ProxyTranscodeJob combined = job;
    combined.shouldCancel = [&] {
        return cancelRequested.load() || (job.shouldCancel && job.shouldCancel());
    };
    return ProxyTranscoder::transcode(combined);
}

bool ProxyTranscoder::atomicReplace(const QString &source, const QString &destination)
{
#ifdef Q_OS_WIN
    return MoveFileExW(source.toStdWString().c_str(), destination.toStdWString().c_str(),
                       MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
#else
    return std::rename(QFile::encodeName(source).constData(),
                       QFile::encodeName(destination).constData()) == 0;
#endif
}

ProxyTranscodeResult ProxyTranscoder::transcode(const ProxyTranscodeJob &job)
{
    return transcode(job, ProxyTranscodeOptions{});
}

namespace ProxyTranscoder {
ProxyTranscodeResult transcodeWithEncoder(const ProxyTranscodeJob &job,
                                          const ProxyTranscodeOptions &options,
                                          const QString &encoderOverride)
{
    ProxyTranscodeResult result;
    const QString output = options.atomicCommit
        ? job.proxyPath + QStringLiteral(".part-") + QUuid::createUuid().toString(QUuid::WithoutBraces)
        : job.proxyPath;
    bool cancelled = false;
    libavcore::FrameEncoder encoder;
    libavcore::DecodeOptions opts;
    opts.threadCount = std::max(0, options.decodeThreads);
    opts.threadType = FF_THREAD_FRAME | FF_THREAD_SLICE;
    opts.allowHwDecode = false;
    opts.decodeAudio = false;
    opts.maxConsecutiveErrors = 16;
    opts.shouldCancel = [&] {
        if (!cancelled)
            cancelled = (options.cancelToken && options.cancelToken->load())
                     || (job.shouldCancel && job.shouldCancel());
        return cancelled;
    };
    if (options.singlePassAudio) {
        opts.audioPacketCallback = [&, lastDts = int64_t{AV_NOPTS_VALUE}](const AVPacket *packet) mutable {
            if (packet->dts != AV_NOPTS_VALUE && packet->dts <= lastDts) {
                if (opts.shouldCancel()) return false;
                std::fprintf(stderr, "ProxyTranscoder: warning: skipping non-monotonic audio DTS\n");
                return true;
            }
            if (!encoder.pushAudioPacket(packet)) return false;
            if (packet->dts != AV_NOPTS_VALUE) lastDts = packet->dts;
            return true;
        };
    }

    bool outputStarted = false;
    auto discardOutput = [&]() {
        result.audioReopenCount = encoder.audioReopenCount();
        encoder.abort(); // Close the Windows file handle before removing it.
        if (options.atomicCommit || outputStarted) QFile::remove(output);
        result.success = false;
        result.cancelled = opts.shouldCancel();
        if (result.cancelled) result.error.clear();
        return result;
    };

    if (opts.shouldCancel()) return discardOutput();
    if (job.proxyPath.isEmpty() || QFileInfo(job.originalPath) == QFileInfo(job.proxyPath)) {
        result.error = QStringLiteral("Invalid proxy output path");
        return result;
    }
    libavcore::MediaDecoder decoder;
    const auto sourcePath = job.originalPath.toStdString();
    if (auto err = decoder.open(sourcePath, opts)) {
        result.error = QString::fromStdString(*err);
        return discardOutput();
    }

    // Keep ordinary HD on the first multithreaded decoder. Hardware frames
    // require a GPU-to-CPU transfer before the software scaler can use them.
    if (opts.shouldCancel()) return discardOutput();
    const auto mode = perfprofile::currentExecutionMode();
    auto props = decoder.videoProps();
    const bool automatic = encoderOverride.isEmpty();
    // In Auto, try the ordinary H.264 encoders first for HD. Only probe
    // adapters if opening them fails and we reach a vendor fallback.
    const bool softwareFirst = mode == perfprofile::ExecutionMode::Auto
        && props.codecName == "h264" && props.width <= 1920 && props.height <= 1080;
    if (benefitsFromHwDecode(props) && proxyProfile(mode).enableHwProxyDecode) {
        opts.allowHwDecode = true;
        if (auto err = decoder.open(sourcePath, opts)) {
            result.error = QString::fromStdString(*err);
            return discardOutput();
        }
        props = decoder.videoProps();
    }
    const AVRational fps = proxyFrameRate(props.frameRate);
    const qint64 durationUs = props.durationUs > 0 ? props.durationUs : job.durationUs;
    result.sourceCodec = QString::fromStdString(props.codecName);
    if (job.progressCallback && durationUs <= 0) job.progressCallback(-1);
    if (opts.shouldCancel()) return discardOutput();

    libavcore::EncodeRequest request;
    request.width = job.config.proxyWidth;
    request.height = job.config.proxyHeight;
    request.fpsNum = fps.num;
    request.fpsDen = fps.den;
    request.shouldCancel = opts.shouldCancel;
    request.videoBitrateBits =
        proxyVideoBitrateBits(job.config, job.preset, av_q2d(fps));
    result.videoBitrateBits = request.videoBitrateBits;
    request.outputPath = output.toStdString();
    request.outputFormat = "mp4";
    request.singlePassAudio = options.singlePassAudio;
    if (!options.singlePassAudio) {
        request.audioSourcePath = job.originalPath.toStdString();
    } else if (const AVStream *audio = decoder.audioStream()) {
        request.audioStream = audio;
        if (!libavcore::FrameEncoder::isAudioCodecMp4Compatible(audio->codecpar->codec_id)) {
            request.audioEncode = true;
            request.audioChannels = audio->codecpar->ch_layout.nb_channels == 1 ? 1 : 2;
            if (auto err = decoder.setAudioFrameCallback([&](const AVFrame *frame) {
                    return encoder.pushDecodedAudioFrame(frame);
                })) {
                result.error = QString::fromStdString(*err);
                return discardOutput();
            }
        }
    }
    request.videoCodecName = automatic ? "h264_mf" : encoderOverride.toStdString();
    request.useHardwareAccel = automatic && !softwareFirst && proxyProfile(mode).enableHwProxyEncode;

    std::unordered_set<std::string> admitted;
    request.encoderAvailableHook = [&](const std::string &name) {
        const bool explicitChoice = !automatic && name == request.videoCodecName;
        if (!libavcore::encoderAvailable(name)) return false;
        if (!explicitChoice && (previouslyFailed(name) || !automaticCandidate(name, mode)))
            return false;
#ifdef Q_OS_LINUX
        // WSL can expose the CUDA loader without a usable device. Some FFmpeg
        // builds crash while formatting the driver error from cuInit.
        if (name == "h264_nvenc") {
            using CuInit = int (*)(unsigned);
            static const auto init = reinterpret_cast<CuInit>(
                QLibrary::resolve(QStringLiteral("libcuda.so.1"), "cuInit"));
            if (!init || init(0) != 0) return false;
        }
#endif
        admitted.insert(name);
        return true;
    };

    const auto openError = encoder.open(request);
    // FrameEncoder also queries the primary name before its ordered open
    // loop. Only admitted candidates preceding the winner actually failed.
    // Keep a successful video encoder even if mux/audio setup failed later.
    const auto active = encoder.activeEncoderName();
    if (!admitted.empty()) {
        const auto candidates = libavcore::videoEncoderCandidateNames(request);
        std::lock_guard<std::mutex> lock(failedEncoderMutex);
        for (const auto &name : candidates) {
            if (name == active) break;
            if (admitted.count(name)) failedEncoders.insert(name);
        }
        // FrameEncoder appends MPEG-4 as a last resort for H.264/H.265.
        if (active.empty() && admitted.count("mpeg4")) failedEncoders.insert("mpeg4");
    }
    if (openError) {
        result.error = QString::fromStdString(*openError);
        return discardOutput();
    }
    outputStarted = true;
    result.activeEncoderName = QString::fromStdString(active);
    result.audioReencoded = request.audioEncode;
    if (opts.shouldCancel()) return discardOutput();
    {
        AVFrame *scaledFrame = av_frame_alloc();
        SwsContext *sws = nullptr;
        if (!scaledFrame) {
            result.error = QStringLiteral("Failed to allocate proxy frame");
        } else {
            const AVPixelFormat dstFmt = encoder.outputPixelFormat();
            scaledFrame->format = dstFmt;
            scaledFrame->width = job.config.proxyWidth;
            scaledFrame->height = job.config.proxyHeight;
            int rc = av_frame_get_buffer(scaledFrame, 32);
            if (rc < 0) {
                result.error =
                    QStringLiteral("Failed to allocate proxy frame buffer");
            }

            const AVRational frameTimeBase = av_inv_q(fps);
            // Keep the source timeline when the first GOP cannot be decoded.
            const int64_t videoOrigin = std::max<int64_t>(0, props.startTime);
            int64_t nextPts = 0;
            int lastProgress = -1;
            const AVRational usTimeBase{1, AV_TIME_BASE};
            AVFrame *frame = nullptr;

            while (result.error.isEmpty()
                   && (frame = decoder.nextVideoFrame())) {
                if (opts.shouldCancel()) break;

                const AVPixelFormat srcFmt =
                    static_cast<AVPixelFormat>(frame->format);
                sws = sws_getCachedContext(sws,
                                           frame->width,
                                           frame->height,
                                           srcFmt,
                                           job.config.proxyWidth,
                                           job.config.proxyHeight,
                                           dstFmt,
                                           SWS_BILINEAR,
                                           nullptr,
                                           nullptr,
                                           nullptr);
                if (!sws) {
                    result.error =
                        QStringLiteral("Failed to create proxy scaler");
                    break;
                }

                rc = av_frame_make_writable(scaledFrame);
                if (rc < 0) {
                    result.error =
                        QStringLiteral("Proxy frame buffer is not writable");
                    break;
                }

                rc = sws_scale(sws,
                          frame->data,
                          frame->linesize,
                          0,
                          frame->height,
                          scaledFrame->data,
                          scaledFrame->linesize);

                if (rc != scaledFrame->height) {
                    result.error = QStringLiteral("Failed to scale proxy frame");
                    break;
                }
                scaledFrame->color_primaries = frame->color_primaries;
                scaledFrame->color_trc = frame->color_trc;
                scaledFrame->colorspace = frame->colorspace;
                scaledFrame->color_range = frame->color_range;

                if (opts.shouldCancel()) break;
                // Quantize absolute offsets once so rounding never accumulates.
                // Missing or regressing timestamps still advance by one frame.
                const int64_t ts = frame->best_effort_timestamp != AV_NOPTS_VALUE
                    ? frame->best_effort_timestamp : frame->pts;
                if (ts > videoOrigin && props.timeBase.num > 0 && props.timeBase.den > 0) {
                    const int64_t offset = av_rescale_q(ts - videoOrigin,
                                                        props.timeBase, frameTimeBase);
                    nextPts = std::max(nextPts, offset);
                }
                if (!encoder.pushFrameNative(scaledFrame, nextPts)) {
                    result.error =
                        QStringLiteral("Encoder rejected proxy frame");
                    break;
                }
                ++nextPts;
                ++result.framesEncoded;

                if (job.progressCallback && durationUs > 0) {
                    const int64_t elapsedUs = av_rescale_q(nextPts, frameTimeBase, usTimeBase);
                    const int percent = std::clamp<int>(
                        static_cast<int>(av_rescale(elapsedUs, 100, durationUs)),
                        0,
                        100);
                    if (percent != lastProgress) {
                        lastProgress = percent;
                        job.progressCallback(percent);
                    }
                }
            }
        }

        sws_freeContext(sws);
        av_frame_free(&scaledFrame);
    }

    if (opts.shouldCancel() || !result.error.isEmpty()) return discardOutput();
    if (decoder.readFailed()) {
        result.error = QStringLiteral("Proxy input read failed");
    } else if (decoder.videoFailed()) {
        result.error = QStringLiteral("Proxy video decoding failed");
    } else if (result.framesEncoded <= 0) {
        result.error = QStringLiteral("No video frames decoded");
    } else if (decoder.corruptPacketCount() > 0 && props.expectedFrames > 0
               && result.framesEncoded < props.expectedFrames * 0.98) {
        result.error = QStringLiteral("Incomplete proxy: encoded %1 of %2 expected frames")
                           .arg(result.framesEncoded).arg(props.expectedFrames, 0, 'f', 2);
    }

    if (!result.error.isEmpty() || opts.shouldCancel()) return discardOutput();
    if (auto err = encoder.finalize()) {
        result.error = QString::fromStdString(*err);
        return discardOutput();
    }
    if (opts.shouldCancel()) return discardOutput();
    if (QFileInfo(output).size() <= 0) {
        result.error = QStringLiteral("Empty proxy output");
        return discardOutput();
    }
    if (options.atomicCommit) {
        if (opts.shouldCancel()) return discardOutput();
        if (!atomicReplace(output, job.proxyPath)) {
            result.error = QStringLiteral("Failed to commit proxy output");
            return discardOutput();
        }
        result.usedAtomicCommit = true;
    }
    result.audioReopenCount = encoder.audioReopenCount();
    result.success = true;
    return result;
}

ProxyTranscodeResult transcode(const ProxyTranscodeJob &job, const ProxyTranscodeOptions &options)
{
    const QString overrideName = QSettings("VSimpleEditor", "Preferences")
                                     .value("proxyEncoderOverride").toString();
    const QString encoder = !overrideName.isEmpty() && libavcore::encoderAvailable(overrideName.toStdString())
        ? overrideName : QString();
    return transcodeWithEncoder(job, options, encoder);
}
} // namespace ProxyTranscoder
