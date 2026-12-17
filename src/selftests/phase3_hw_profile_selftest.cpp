// Phase 3 Track C (P3-5 R3) 独立受け入れテスト:
// Runtime Hardware Auto-Profile / 診断モード (PerformanceProfile)、
// D3D11VA HW decode の SW fallback、HW/SW encoder 解決を伴う proxy transcode。
//
// 実装より先に公開 API の契約から作成し、ロックする。PerformanceProfile.h と
// DecodeOptions の追加フィールドが揃うまでこのファイルはコンパイルできないので、
// CMakeLists.txt / SelftestRegistry.cpp への登録は実装と同時に行う。
//
//   --selftest=perf-profile-autodetect  runPerfProfileAutoDetectSelftest  (4 gates)
//   --selftest=proxy-hw-fallback        runProxyHwFallbackSelftest        (3 gates)
//
// どちらも needsQApplication = false。ユーザーの QSettings は書き換えない。

#include "SelftestRegistry.h"

#include "../PerformanceProfile.h"
#include "../ProxyTranscoder.h"
#include "../libavcore/Decode.h"
#include "../libavcore/Encode.h"

#include <QByteArray>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QImage>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <memory>
#include <string>
#include <vector>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/avutil.h>
#include <libavutil/frame.h>
#include <libavutil/imgutils.h>
#include <libswscale/swscale.h>
}

namespace {

struct Tally {
    int passed = 0;
    int failed = 0;

    void gate(const char *name, bool ok, const QString &detail = QString())
    {
        if (ok)
            ++passed;
        else
            ++failed;
        std::printf("[%s] %s%s%s\n", ok ? "PASS" : "FAIL", name,
                    detail.isEmpty() ? "" : " : ", detail.toUtf8().constData());
        std::fflush(stdout);
    }

    int finish(const char *suite) const
    {
        std::printf("%s: %d passed, %d failed\n", suite, passed, failed);
        std::fflush(stdout);
        selftests::reportTally(passed, failed, 0);
        return failed == 0 ? 0 : 1;
    }
};

// gate 内の個々の条件。最初に破れた条件を detail に残す。
struct Checks {
    QStringList failures;

    void require(bool condition, const QString &what)
    {
        if (!condition)
            failures << what;
    }

    bool ok() const { return failures.isEmpty(); }

    QString detail(const QString &info = QString()) const
    {
        if (failures.isEmpty())
            return info;
        const QString joined = failures.mid(0, 6).join(QStringLiteral("; "));
        return info.isEmpty() ? joined : joined + QStringLiteral(" | ") + info;
    }
};

std::unique_ptr<QCoreApplication> ensureApplication()
{
    static int argc = 1;
    static char name[] = "phase3-hw-profile-selftest";
    static char *argv[] = {name, nullptr};
    if (QCoreApplication::instance())
        return nullptr;
    return std::make_unique<QCoreApplication>(argc, argv);
}

// --- performance profile -----------------------------------------------------

constexpr qint64 kMiB = 1024LL * 1024;
constexpr qint64 kGiB = 1024LL * kMiB;

perfprofile::HardwareCapabilities syntheticHw(int cores, qint64 ramBytes, qint64 vramBytes,
                                              bool realGpu, const QString &adapter,
                                              const QStringList &hwEncoders)
{
    perfprofile::HardwareCapabilities hw;
    hw.logicalCores = cores;
    hw.totalRamBytes = ramBytes;
    hw.gpuAdapterName = adapter;
    hw.dedicatedVramBytes = vramBytes;
    hw.hasRealD3D11Gpu = realGpu;
    hw.hasD3D11VaDecode = realGpu;
    hw.availableH264HwEncoders = hwEncoders;
    return hw;
}

perfprofile::HardwareCapabilities highEndHw()
{
    return syntheticHw(16, 32 * kGiB, 8 * kGiB, true, QStringLiteral("Synthetic dGPU 8GB"),
                       {QStringLiteral("h264_nvenc"), QStringLiteral("h264_mf")});
}

perfprofile::HardwareCapabilities midRangeHw()
{
    return syntheticHw(8, 16 * kGiB, 2 * kGiB, true, QStringLiteral("Synthetic iGPU 2GB"),
                       {QStringLiteral("h264_qsv"), QStringLiteral("h264_mf")});
}

perfprofile::HardwareCapabilities warpOnlyHw()
{
    return syntheticHw(4, 8 * kGiB, 0, false, QStringLiteral("Microsoft Basic Render Driver"),
                       {});
}

QString describe(const char *label, const perfprofile::ProfileRecommendation &rec)
{
    return QStringLiteral("%1{mode=%2 chain=%3 hwDec=%4 hwEnc=%5 cacheMiB=%6}")
        .arg(QLatin1String(label))
        .arg(static_cast<int>(rec.resolvedMode))
        .arg(static_cast<int>(rec.enableGpuShaderChain))
        .arg(static_cast<int>(rec.enableHwProxyDecode))
        .arg(static_cast<int>(rec.enableHwProxyEncode))
        .arg(rec.smartCacheBudgetBytes / kMiB);
}

// --- proxy / decode fixtures -------------------------------------------------

constexpr int kWidth = 640;
constexpr int kHeight = 360;
constexpr int kFps = 30;
constexpr int kFrames = 2 * kFps;
constexpr int kProxyWidth = 320;
constexpr int kProxyHeight = 180;

// 動くグラデーション + 動く矩形。フレーム間で内容が確実に変わる。
QImage clipFrame(int index)
{
    QImage image(kWidth, kHeight, QImage::Format_RGB888);
    const int boxX = (index * 9) % (kWidth - 96);
    const int boxY = (index * 5) % (kHeight - 96);
    for (int y = 0; y < kHeight; ++y) {
        uchar *line = image.scanLine(y);
        for (int x = 0; x < kWidth; ++x) {
            const bool inBox = x >= boxX && x < boxX + 96 && y >= boxY && y < boxY + 96;
            line[3 * x + 0] = static_cast<uchar>(inBox ? 235 : ((x + index * 7) & 255));
            line[3 * x + 1] = static_cast<uchar>(inBox ? 40 : ((y + index * 3) & 255));
            line[3 * x + 2] = static_cast<uchar>(inBox ? 200 : (((x + y) / 4 + index) & 255));
        }
    }
    return image;
}

bool writeClip(const QString &path, QString *detail)
{
    libavcore::EncodeRequest request;
    request.width = kWidth;
    request.height = kHeight;
    request.fps = kFps;
    request.fpsNum = kFps;
    request.fpsDen = 1;
    request.videoBitrateBits = 4'000'000;
    request.outputPath = path.toUtf8().constData();
    request.videoCodecName = inProcessH264FallbackEncoderName().toUtf8().constData();

    libavcore::FrameEncoder encoder;
    if (auto err = encoder.open(request)) {
        *detail = QStringLiteral("fixture open failed: %1").arg(QString::fromStdString(*err));
        return false;
    }
    const QString encoderName = QString::fromStdString(encoder.activeEncoderName());
    if (!encoderName.contains(QStringLiteral("264"))) {
        *detail = QStringLiteral("fixture encoder is not H.264: %1").arg(encoderName);
        return false;
    }
    for (int i = 0; i < kFrames; ++i) {
        if (!encoder.pushFrame(clipFrame(i), i)) {
            *detail = QStringLiteral("fixture push failed at frame %1").arg(i);
            return false;
        }
    }
    if (auto err = encoder.finalize()) {
        *detail = QStringLiteral("fixture finalize failed: %1").arg(QString::fromStdString(*err));
        return false;
    }
    return true;
}

struct DecodedFrame {
    int width = 0;
    int height = 0;
    int format = AV_PIX_FMT_NONE;
    std::int64_t timestamp = AV_NOPTS_VALUE;
    QByteArray raw; // decoder の pix_fmt のまま詰めた全プレーン。
    QByteArray rgb; // YUV420P 経由で変換した RGB24。
};

struct DecodeRun {
    QString error;
    std::vector<DecodedFrame> frames;
    bool usedHw = false;
    bool fallbackTriggered = false;
    bool videoFailed = false;
    bool readFailed = false;
    std::int64_t corruptPackets = 0;
};

QByteArray packPlanes(const AVFrame *frame)
{
    const auto format = static_cast<AVPixelFormat>(frame->format);
    const int size = av_image_get_buffer_size(format, frame->width, frame->height, 1);
    if (size <= 0)
        return QByteArray();
    QByteArray bytes(size, Qt::Uninitialized);
    if (av_image_copy_to_buffer(reinterpret_cast<std::uint8_t *>(bytes.data()), size,
                                frame->data, frame->linesize, format, frame->width,
                                frame->height, 1) != size)
        return QByteArray();
    return bytes;
}

AVFrame *convertFrame(const AVFrame *source, AVPixelFormat target)
{
    AVFrame *output = av_frame_alloc();
    if (!output)
        return nullptr;
    output->format = target;
    output->width = source->width;
    output->height = source->height;
    SwsContext *sws = sws_getContext(source->width, source->height,
                                     static_cast<AVPixelFormat>(source->format),
                                     source->width, source->height, target,
                                     SWS_BILINEAR | SWS_ACCURATE_RND, nullptr, nullptr, nullptr);
    const bool ok = sws && av_frame_get_buffer(output, 32) >= 0
        && sws_scale(sws, source->data, source->linesize, 0, source->height, output->data,
                     output->linesize) == source->height;
    sws_freeContext(sws);
    if (!ok)
        av_frame_free(&output);
    return output;
}

// NV12 (HW) と YUV420P (SW) で swscale の RGB 変換経路が分かれると同じ画素でも
// 数 LSB ずれるため、必ず YUV420P に揃えてから RGB24 にする。
QByteArray toRgb(const AVFrame *frame)
{
    AVFrame *planar = convertFrame(frame, AV_PIX_FMT_YUV420P);
    AVFrame *rgb = planar ? convertFrame(planar, AV_PIX_FMT_RGB24) : nullptr;
    const QByteArray bytes = rgb ? packPlanes(rgb) : QByteArray();
    av_frame_free(&rgb);
    av_frame_free(&planar);
    return bytes;
}

DecodeRun decodeAll(libavcore::MediaDecoder &decoder, const QString &path,
                    const libavcore::DecodeOptions &options)
{
    DecodeRun run;
    if (auto err = decoder.open(path.toUtf8().constData(), options)) {
        run.error = QString::fromStdString(*err);
    } else {
        while (AVFrame *frame = decoder.nextVideoFrame()) {
            // 呼び出し側 (proxy / playback) はシステムメモリの画素を前提にする。
            if (frame->hw_frames_ctx) {
                run.error = QStringLiteral("decoder returned a HW surface frame");
                break;
            }
            DecodedFrame decoded;
            decoded.width = frame->width;
            decoded.height = frame->height;
            decoded.format = frame->format;
            decoded.timestamp = frame->best_effort_timestamp != AV_NOPTS_VALUE
                ? frame->best_effort_timestamp : frame->pts;
            decoded.raw = packPlanes(frame);
            decoded.rgb = toRgb(frame);
            if (decoded.raw.isEmpty() || decoded.rgb.isEmpty()) {
                run.error = QStringLiteral("failed to read decoded frame %1")
                                .arg(run.frames.size());
                break;
            }
            run.frames.push_back(decoded);
            if (run.frames.size() > static_cast<std::size_t>(kFrames) * 2) {
                run.error = QStringLiteral("decoder did not reach EOF");
                break;
            }
        }
        run.videoFailed = decoder.videoFailed();
        run.readFailed = decoder.readFailed();
        run.corruptPackets = decoder.corruptPacketCount();
    }
    run.usedHw = decoder.usedHwDecode();
    run.fallbackTriggered = decoder.hwDecodeFallbackTriggered();
    return run;
}

libavcore::DecodeOptions videoOptions(bool allowHw, bool injectFailure)
{
    libavcore::DecodeOptions options;
    options.decodeAudio = false;
    options.allowHwDecode = allowHw;
    options.injectHwDecodeInitFailureForTest = injectFailure;
    return options;
}

void requireCleanRun(Checks &checks, const DecodeRun &run, const char *label)
{
    const QString prefix = QLatin1String(label);
    checks.require(run.error.isEmpty(), prefix + QStringLiteral(": ") + run.error);
    checks.require(run.frames.size() == static_cast<std::size_t>(kFrames),
                   prefix + QStringLiteral(": frames=%1").arg(run.frames.size()));
    checks.require(!run.videoFailed, prefix + QStringLiteral(": videoFailed"));
    checks.require(!run.readFailed, prefix + QStringLiteral(": readFailed"));
    checks.require(run.corruptPackets == 0,
                   prefix + QStringLiteral(": corrupt=%1").arg(run.corruptPackets));
}

struct Difference {
    int maxDiff = 0;
    double psnr = std::numeric_limits<double>::infinity();
};

Difference compareBytes(const QByteArray &a, const QByteArray &b)
{
    Difference result;
    double squared = 0.0;
    for (qsizetype i = 0; i < a.size(); ++i) {
        const int delta = std::abs(static_cast<int>(static_cast<uchar>(a[i]))
                                   - static_cast<int>(static_cast<uchar>(b[i])));
        result.maxDiff = std::max(result.maxDiff, delta);
        squared += static_cast<double>(delta) * delta;
    }
    if (squared > 0.0)
        result.psnr = 10.0 * std::log10(255.0 * 255.0 * a.size() / squared);
    return result;
}

} // namespace

// ---------------------------------------------------------------------------

int runPerfProfileAutoDetectSelftest()
{
    using perfprofile::ExecutionMode;
    const std::unique_ptr<QCoreApplication> localApp = ensureApplication();
    Tally tally;

    // G1: 合成ハードウェアに対する Auto の判定表。
    {
        Checks checks;
        const auto high = perfprofile::resolveProfile(ExecutionMode::Auto, highEndHw());
        checks.require(high.resolvedMode == ExecutionMode::GpuFirst,
                       QStringLiteral("high-end must resolve to GpuFirst"));
        checks.require(high.enableGpuShaderChain,
                       QStringLiteral("high-end must enable GPU chain"));
        checks.require(high.smartCacheBudgetBytes >= 512 * kMiB,
                       QStringLiteral("high-end cache budget < 512 MiB"));

        const auto mid = perfprofile::resolveProfile(ExecutionMode::Auto, midRangeHw());
        checks.require(mid.resolvedMode == ExecutionMode::Hybrid,
                       QStringLiteral("2GiB GPU must resolve to Hybrid"));
        checks.require(mid.enableGpuShaderChain,
                       QStringLiteral("2GiB GPU must enable GPU chain"));
        checks.require(mid.smartCacheBudgetBytes > 0, QStringLiteral("mid cache budget <= 0"));

        const auto low = perfprofile::resolveProfile(ExecutionMode::Auto, warpOnlyHw());
        checks.require(low.resolvedMode == ExecutionMode::CpuFirst,
                       QStringLiteral("WARP-only must resolve to CpuFirst"));
        checks.require(!low.enableGpuShaderChain,
                       QStringLiteral("WARP-only must disable GPU chain"));
        checks.require(!low.enableHwProxyDecode,
                       QStringLiteral("WARP-only must disable HW proxy decode"));
        checks.require(low.smartCacheBudgetBytes > 0, QStringLiteral("low cache budget <= 0"));

        tally.gate("G1 auto decision matrix", checks.ok(),
                   checks.detail(describe("high", high) + describe(" mid", mid)
                                 + describe(" low", low)));
    }

    // G2: ユーザーの明示指定。WARP はどの指定でも有効化しない。
    {
        Checks checks;
        const auto cpu = perfprofile::resolveProfile(ExecutionMode::CpuFirst, highEndHw());
        checks.require(cpu.resolvedMode == ExecutionMode::CpuFirst,
                       QStringLiteral("CpuFirst override must be kept"));
        checks.require(!cpu.enableGpuShaderChain,
                       QStringLiteral("CpuFirst must disable GPU chain on dGPU"));

        const auto gpu = perfprofile::resolveProfile(ExecutionMode::GpuFirst, highEndHw());
        checks.require(gpu.resolvedMode == ExecutionMode::GpuFirst && gpu.enableGpuShaderChain,
                       QStringLiteral("GpuFirst override on dGPU not honored"));

        // 共有メモリを大きく報告するソフトウェアアダプタでも VRAM 量で判断しないこと。
        auto warpWithMemory = warpOnlyHw();
        warpWithMemory.dedicatedVramBytes = 8 * kGiB;
        for (const auto &hw : {warpOnlyHw(), warpWithMemory}) {
            for (const ExecutionMode mode : {ExecutionMode::Auto, ExecutionMode::GpuFirst,
                                             ExecutionMode::Hybrid}) {
                const auto rec = perfprofile::resolveProfile(mode, hw);
                const QString at = QStringLiteral("no-GPU mode=%1 vramGiB=%2")
                                       .arg(static_cast<int>(mode))
                                       .arg(hw.dedicatedVramBytes / kGiB);
                checks.require(rec.resolvedMode != ExecutionMode::Auto,
                               at + QStringLiteral(": unresolved"));
                checks.require(!rec.enableGpuShaderChain,
                               at + QStringLiteral(": GPU chain enabled"));
                checks.require(!rec.enableHwProxyDecode,
                               at + QStringLiteral(": HW decode enabled"));
            }
        }
        tally.gate("G2 explicit override and safe degrade", checks.ok(),
                   checks.detail(describe("cpu", cpu) + describe(" gpu", gpu)));
    }

    // G3: 実機検出。
    {
        Checks checks;
        const auto hw = perfprofile::detectHardwareCapabilities();
        const auto rec = perfprofile::resolveProfile(ExecutionMode::Auto, hw);
        checks.require(hw.logicalCores >= 1, QStringLiteral("logicalCores < 1"));
        checks.require(hw.totalRamBytes > 0, QStringLiteral("totalRamBytes <= 0"));
        checks.require(hw.dedicatedVramBytes >= 0, QStringLiteral("negative VRAM"));
        checks.require(rec.resolvedMode != ExecutionMode::Auto,
                       QStringLiteral("resolved mode is Auto"));
        checks.require(hw.hasRealD3D11Gpu || !rec.enableGpuShaderChain,
                       QStringLiteral("GPU chain without a real GPU"));
        for (const QString &encoder : hw.availableH264HwEncoders) {
            checks.require(encoder.startsWith(QStringLiteral("h264_")),
                           QStringLiteral("not an H.264 HW encoder: %1").arg(encoder));
        }
        tally.gate("G3 host detection", checks.ok(),
                   checks.detail(
                       QStringLiteral("cores=%1 ramMiB=%2 vramMiB=%3 gpu=%4 real=%5 enc=%6 ")
                           .arg(hw.logicalCores)
                           .arg(hw.totalRamBytes / kMiB)
                           .arg(hw.dedicatedVramBytes / kMiB)
                           .arg(hw.gpuAdapterName)
                           .arg(static_cast<int>(hw.hasRealD3D11Gpu))
                           .arg(hw.availableH264HwEncoders.join(QLatin1Char(',')))
                       + describe("auto", rec)));
    }

    // G4: 軽量診断。
    {
        Checks checks;
        QElapsedTimer timer;
        timer.start();
        const auto diagnostic = perfprofile::runQuickDiagnostic();
        const qint64 elapsedMs = timer.elapsed();
        checks.require(elapsedMs < 5000, QStringLiteral("diagnostic took >= 5000 ms"));
        checks.require(diagnostic.passed, QStringLiteral("passed == false"));
        checks.require(std::isfinite(diagnostic.cpuEffectMs) && diagnostic.cpuEffectMs > 0.0,
                       QStringLiteral("cpuEffectMs not positive"));
        checks.require(std::isfinite(diagnostic.gpuEffectMs) && diagnostic.gpuEffectMs >= 0.0,
                       QStringLiteral("gpuEffectMs invalid"));
        checks.require(diagnostic.hw.hasRealD3D11Gpu || diagnostic.gpuEffectMs == 0.0,
                       QStringLiteral("gpuEffectMs without a real GPU"));
        checks.require(std::isfinite(diagnostic.gpuSpeedupRatio),
                       QStringLiteral("gpuSpeedupRatio not finite"));
        checks.require(diagnostic.recommended.resolvedMode != ExecutionMode::Auto,
                       QStringLiteral("recommended mode is Auto"));
        tally.gate("G4 quick diagnostic", checks.ok(),
                   checks.detail(QStringLiteral("elapsedMs=%1 cpuMs=%2 gpuMs=%3 ")
                                     .arg(elapsedMs)
                                     .arg(diagnostic.cpuEffectMs)
                                     .arg(diagnostic.gpuEffectMs)
                                 + describe("rec", diagnostic.recommended)));
    }

    return tally.finish("perf-profile-autodetect");
}

int runProxyHwFallbackSelftest()
{
    const std::unique_ptr<QCoreApplication> localApp = ensureApplication();
    Tally tally;

    static const char *const kG1 = "G1 injected HW init failure falls back to SW";
    static const char *const kG2 = "G2 HW-allowed decode matches SW";
    static const char *const kG3 = "G3 proxy transcode records resolved encoder";

    QTemporaryDir dir;
    QString fixtureError;
    const QString source = dir.filePath(QStringLiteral("source.mp4"));
    if (!dir.isValid() || !writeClip(source, &fixtureError)) {
        if (fixtureError.isEmpty())
            fixtureError = QStringLiteral("temporary dir unavailable");
        tally.gate(kG1, false, fixtureError);
        tally.gate(kG2, false, fixtureError);
        tally.gate(kG3, false, fixtureError);
        return tally.finish("proxy-hw-fallback");
    }

    // 比較基準: 既定オプション (HW 不使用) の SW decode。
    libavcore::MediaDecoder swDecoder;
    libavcore::DecodeOptions swOptions;
    swOptions.decodeAudio = false;
    const DecodeRun sw = decodeAll(swDecoder, source, swOptions);

    Checks baseline;
    requireCleanRun(baseline, sw, "sw");
    baseline.require(!sw.usedHw, QStringLiteral("sw: default options used HW decode"));
    baseline.require(!sw.fallbackTriggered, QStringLiteral("sw: fallback flag set"));
    baseline.require(sw.frames.size() > 1 && sw.frames.front().raw != sw.frames.back().raw,
                     QStringLiteral("sw: fixture frames do not change"));

    // G1: fault injection。
    {
        Checks checks = baseline;
        const libavcore::DecodeOptions defaults;
        checks.require(!defaults.allowHwDecode,
                       QStringLiteral("allowHwDecode must default to false"));
        checks.require(!defaults.injectHwDecodeInitFailureForTest,
                       QStringLiteral("fault injection must default to false"));

        libavcore::MediaDecoder decoder;
        const DecodeRun injected = decodeAll(decoder, source, videoOptions(true, true));
        requireCleanRun(checks, injected, "injected");
        checks.require(injected.fallbackTriggered,
                       QStringLiteral("hwDecodeFallbackTriggered == false"));
        checks.require(!injected.usedHw, QStringLiteral("usedHwDecode == true"));
        const std::size_t count = std::min(sw.frames.size(), injected.frames.size());
        for (std::size_t i = 0; i < count; ++i) {
            const DecodedFrame &a = sw.frames[i];
            const DecodedFrame &b = injected.frames[i];
            if (a.width != b.width || a.height != b.height || a.format != b.format
                || a.timestamp != b.timestamp || a.raw != b.raw) {
                checks.require(false, QStringLiteral("frame %1 differs from SW decode").arg(i));
                break;
            }
        }

        // 同じ decoder を開き直したら前回の fallback 状態を持ち越さない。
        const DecodeRun reopened = decodeAll(decoder, source, swOptions);
        requireCleanRun(checks, reopened, "reopened");
        checks.require(!reopened.fallbackTriggered && !reopened.usedHw,
                       QStringLiteral("HW flags survived reopen"));

        tally.gate(kG1, checks.ok(), checks.detail());
    }

    // G2: 注入なし。HW が使えても使えなくても 60 フレームが一致する。
    {
        Checks checks = baseline;
        libavcore::MediaDecoder decoder;
        const DecodeRun hw = decodeAll(decoder, source, videoOptions(true, false));
        requireCleanRun(checks, hw, "hw-allowed");
        double worstPsnr = std::numeric_limits<double>::infinity();
        int worstDiff = 0;
        const std::size_t count = std::min(sw.frames.size(), hw.frames.size());
        for (std::size_t i = 0; i < count; ++i) {
            const DecodedFrame &a = sw.frames[i];
            const DecodedFrame &b = hw.frames[i];
            if (a.width != b.width || a.height != b.height || a.rgb.size() != b.rgb.size()) {
                checks.require(false, QStringLiteral("frame %1 size %2x%3")
                                          .arg(i).arg(b.width).arg(b.height));
                break;
            }
            // HW→システムメモリ転送で timestamp が落ちると proxy の時間軸が壊れる。
            if (a.timestamp != b.timestamp) {
                checks.require(false, QStringLiteral("frame %1 timestamp differs").arg(i));
                break;
            }
            const Difference difference = compareBytes(a.rgb, b.rgb);
            worstPsnr = std::min(worstPsnr, difference.psnr);
            worstDiff = std::max(worstDiff, difference.maxDiff);
            if (difference.psnr < 50.0 && difference.maxDiff > 2) {
                checks.require(false, QStringLiteral("frame %1 PSNR=%2 maxDiff=%3")
                                          .arg(i).arg(difference.psnr).arg(difference.maxDiff));
                break;
            }
        }
        tally.gate(kG2, checks.ok(),
                   checks.detail(QStringLiteral("usedHw=%1 fallback=%2 worstPsnr=%3 maxDiff=%4")
                                     .arg(static_cast<int>(hw.usedHw))
                                     .arg(static_cast<int>(hw.fallbackTriggered))
                                     .arg(worstPsnr)
                                     .arg(worstDiff)));
    }

    // G3: proxy transcode。
    {
        Checks checks;
        ProxyTranscodeJob job;
        job.originalPath = source;
        job.proxyPath = dir.filePath(QStringLiteral("proxy.mp4"));
        job.config.proxyWidth = kProxyWidth;
        job.config.proxyHeight = kProxyHeight;
        job.durationUs = 1'000'000LL * kFrames / kFps;

        const ProxyTranscodeResult result = ProxyTranscoder::transcode(job);
        checks.require(result.success, QStringLiteral("transcode failed: ") + result.error);
        checks.require(!result.cancelled, QStringLiteral("cancelled"));
        checks.require(result.error.isEmpty(), QStringLiteral("error: ") + result.error);
        const QStringList allowed{
            QStringLiteral("h264_nvenc"), QStringLiteral("h264_qsv"),
            QStringLiteral("h264_amf"), QStringLiteral("h264_mf"), QStringLiteral("libx264")};
        checks.require(allowed.contains(result.activeEncoderName),
                       QStringLiteral("unexpected encoder '%1'").arg(result.activeEncoderName));
        checks.require(result.framesEncoded == kFrames,
                       QStringLiteral("framesEncoded=%1").arg(result.framesEncoded));
        checks.require(QFileInfo(job.proxyPath).size() > 0, QStringLiteral("no proxy file"));
        checks.require(QDir(dir.path())
                           .entryList({QStringLiteral("*.part*")}, QDir::Files | QDir::Hidden)
                           .isEmpty(),
                       QStringLiteral("temporary .part file left behind"));

        libavcore::MediaDecoder decoder;
        const DecodeRun proxy = decodeAll(decoder, job.proxyPath, swOptions);
        requireCleanRun(checks, proxy, "proxy");
        checks.require(decoder.videoProps().codecName == "h264",
                       QStringLiteral("proxy codec is not h264"));
        checks.require(!proxy.frames.empty() && proxy.frames.front().width == kProxyWidth
                           && proxy.frames.front().height == kProxyHeight,
                       QStringLiteral("proxy resolution mismatch"));

        tally.gate(kG3, checks.ok(),
                   checks.detail(QStringLiteral("encoder=%1 frames=%2")
                                     .arg(result.activeEncoderName)
                                     .arg(result.framesEncoded)));
    }

    return tally.finish("proxy-hw-fallback");
}
