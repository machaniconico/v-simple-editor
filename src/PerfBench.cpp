#include "PerfBench.h"

#include "ProxyTranscoder.h"
#include "RenderQueue.h"
#include "Timeline.h"
#include "VideoEffectRef.h"
#include "gpu/GpuShaderPipeline.h"
#include "libavcore/Decode.h"
#include "libavcore/Encode.h"
#include "playback/CompositeFrameCache.h"

#include <QApplication>
#include <QByteArray>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QScopeGuard>
#include <QString>
#include <QTemporaryDir>
#include <QUuid>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <functional>
#include <thread>
#include <utility>
#include <vector>

#ifdef Q_OS_WIN
#include <fcntl.h>
#include <io.h>
#include <qt_windows.h>
#endif

namespace perfbench {
namespace {

constexpr int kWidth = 1920;
constexpr int kHeight = 1080;
constexpr int kWarmups = 2;
constexpr int kSamples = 7;
using Clock = std::chrono::steady_clock;

double elapsedMs(Clock::time_point start)
{
    return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}

struct Timings {
    double medianMs;
    double p95Ms;

    QJsonObject toJson() const
    {
        return {{QStringLiteral("median_ms"), medianMs},
                {QStringLiteral("p95_ms"), p95Ms}};
    }
};

template<typename Samples>
Timings summarize(Samples &samples)
{
    std::sort(samples.begin(), samples.end());
    const auto count = samples.size();
    const auto p95 = static_cast<std::size_t>(std::ceil(0.95 * static_cast<double>(count))) - 1;
    const double median = (samples[(count - 1) / 2] + samples[count / 2]) / 2.0;
    return {median, samples[p95]};
}

QJsonObject errorResult(const QString &message)
{
    return {{QStringLiteral("error"), message}};
}

QImage makePattern(int width, int height)
{
    QImage image(width, height, QImage::Format_RGBA8888);
    if (image.isNull())
        return image;

    std::uint32_t state = 0x45d9f3bu;
    for (int y = 0; y < height; ++y) {
        uchar *row = image.scanLine(y);
        const int green = y * 255 / (height - 1);
        for (int x = 0; x < width; ++x) {
            state = state * 1664525u + 1013904223u;
            const int noise = static_cast<int>(state >> 27) - 16;
            const int red = x * 255 / (width - 1);
            row[4 * x] = static_cast<uchar>(std::clamp(red + noise, 0, 255));
            row[4 * x + 1] = static_cast<uchar>(std::clamp(green + noise, 0, 255));
            row[4 * x + 2] = static_cast<uchar>(std::clamp((red + green) / 2 - noise, 0, 255));
            row[4 * x + 3] = 255;
        }
    }
    return image;
}

template<typename Apply>
double measure(const Apply &apply, bool *hasOutput = nullptr)
{
    const auto start = Clock::now();
    const QImage result = apply();
    const double ms = elapsedMs(start);
    if (hasOutput)
        *hasOutput = !result.isNull();
    return ms;
}

template<typename Reference, typename Production>
QJsonObject benchEffect(const QString &name, Reference reference, Production production)
{
    for (int i = 0; i < kWarmups; ++i) {
        reference();
        production();
    }

    std::array<double, kSamples> refSamples{};
    std::array<double, kSamples> optSamples{};
    for (std::size_t i = 0; i < refSamples.size(); ++i) {
        // Alternate which implementation sees the input first.
        if (i % 2 == 0) {
            refSamples[i] = measure(reference);
            optSamples[i] = measure(production);
        } else {
            optSamples[i] = measure(production);
            refSamples[i] = measure(reference);
        }
    }
    const Timings ref = summarize(refSamples);
    const Timings opt = summarize(optSamples);
    const QJsonValue speedup = opt.medianMs > 0.0
        ? QJsonValue(ref.medianMs / opt.medianMs) : QJsonValue(QJsonValue::Null);
    return {{QStringLiteral("name"), name},
            {QStringLiteral("ref"), ref.toJson()},
            {QStringLiteral("opt"), opt.toJson()},
            {QStringLiteral("speedup_ref_over_opt"), speedup}};
}

QJsonObject benchEffects()
{
    const QImage input = makePattern(kWidth, kHeight);
    if (input.isNull())
        return errorResult(QStringLiteral("Unable to allocate the effects input image"));

    ColorCorrection lgg;
    lgg.liftR = 0.08;
    lgg.liftB = -0.06;
    lgg.gammaG = 0.15;
    lgg.gainR = -0.08;
    lgg.gainB = 0.12;

    ColorCorrection chain = lgg;
    chain.exposure = 0.35;
    chain.contrast = 18.0;
    chain.gamma = 1.2;

    ClipCurveData curves;
    auto points = ClipCurveData::identityEditorPoints();
    points[ClipCurveData::ChannelR].insert(1, QPointF(120.0, 145.0));
    points[ClipCurveData::ChannelLuma].insert(1, QPointF(128.0, 110.0));
    curves.setPoints(points);

    auto grade = [&](const QString &name, const ColorCorrection &cc) {
        return benchEffect(name,
                           [&] { return veditor_ref::applyColorCorrection(input, cc); },
                           [&] { return VideoEffectProcessor::applyColorCorrection(input, cc); });
    };
    auto effect = [&](const QString &name, const VideoEffect &fx) {
        return benchEffect(name,
                           [&] { return veditor_ref::applyEffect(input, fx); },
                           [&] { return VideoEffectProcessor::applyEffect(input, fx); });
    };
    const QJsonArray results{
        grade(QStringLiteral("LGG"), lgg),
        effect(QStringLiteral("Levels"), VideoEffect::createLevels(16.0, 235.0, 1.2)),
        benchEffect(QStringLiteral("Curves"),
                    [&] { return veditor_ref::applyRgbLumaCurves(input, curves); },
                    [&] { return VideoEffectProcessor::applyRgbLumaCurves(input, curves); }),
        grade(QStringLiteral("Exposure+Contrast+Gamma+LGG"), chain),
        effect(QStringLiteral("Box Blur"), VideoEffect::createBlur(20.0)),
        effect(QStringLiteral("Bloom"), VideoEffect::createBloom(128.0, 20.0, 1.0)),
        effect(QStringLiteral("GaussianBlur"), VideoEffect::createGaussianBlur(10.0)),
        effect(QStringLiteral("WaveWarp"), VideoEffect::createWaveWarp(12.0, 80.0, 30.0))
    };
    return {{QStringLiteral("width"), kWidth}, {QStringLiteral("height"), kHeight},
            {QStringLiteral("warmups"), kWarmups}, {QStringLiteral("samples"), kSamples},
            {QStringLiteral("results"), results}};
}

QJsonObject benchGpu4k()
{
    constexpr int width = 3840;
    constexpr int height = 2160;
    constexpr int warmups = 1;
    constexpr int samples = 5;

    gpupipe::GpuShaderPipeline pipe;
    QString err;
    pipe.initialize(true, &err);
    if (!pipe.isInitialized()) {
        return {{QStringLiteral("available"), false}, {QStringLiteral("reason"), err}};
    }

    const QImage input = makePattern(width, height);
    if (input.isNull())
        return errorResult(QStringLiteral("Unable to allocate the 4K effects input image"));

    using Fx = VideoEffectType;
    constexpr double gaussianRadius = 10.0;
    constexpr double bloomThreshold = 180.0;
    constexpr double bloomRadius = 12.0;
    constexpr double glowThreshold = 170.0;
    constexpr double glowRadius = 10.0;
    constexpr double intensity = 1.2;
    constexpr double spinAmount = 12.0;
    constexpr int spinMode = 0;
    constexpr gpupipe::GpuEffectOp lens{Fx::LensDistortion, -0.26, 0.04, 1.1};
    const auto gaussian = VideoEffect::createGaussianBlur(gaussianRadius);
    const auto glow = VideoEffect::createGlow(glowThreshold, glowRadius, intensity);
    const auto distortion = VideoEffect::createLensDistortion(lens.param1, lens.param2, lens.param3,
                                                              lens.centerX, lens.centerY);
    const auto sharpen = VideoEffect::createSharpen();
    const auto vignette = VideoEffect::createVignette();
    const auto split = VideoEffect::createRGBSplit();
    const auto edges = VideoEffect::createFindEdges();
    const auto boxBlur = VideoEffect::createBlur();

    ColorCorrection lgg;
    lgg.liftR = 0.2;
    lgg.gammaG = 0.3;
    lgg.gainB = -0.25;
    gpupipe::GpuClipChainParams grade;
    grade.hasGrade = true;
    grade.grade.lift[0] = 0.1f;
    grade.grade.gain[0] = 1.1f;
    grade.grade.gamma[1] = float(std::pow(2.0, lgg.gammaG));
    grade.grade.gain[2] = float(std::pow(2.0, 2 * lgg.gainB));
    const std::vector<gpupipe::GpuEffectOp> gradedOps{
        {Fx::GaussianBlur, gaussianRadius}, {Fx::Sharpen, sharpen.param1},
        {Fx::Vignette, vignette.param1, vignette.param2}};

    auto gpuChain = [&](std::vector<gpupipe::GpuEffectOp> ops) {
        return [&, ops = std::move(ops)](QString *error) {
            return pipe.applyEffectChain(input, ops, nullptr, error);
        };
    };
    struct Case {
        QString name;
        QVector<VideoEffect> effects;
        std::function<QImage(QString *)> applyGpu;
        bool gradeFirst = false;
    };
    const Case cases[] = {
        {QStringLiteral("DirectionalBlur"), {VideoEffect::createDirectionalBlur(35, 12)},
         gpuChain({{Fx::DirectionalBlur, 35, 12}})},
        {QStringLiteral("WaveWarp"), {VideoEffect::createWaveWarp(10, 64, 30)},
         gpuChain({{Fx::WaveWarp, 10, 64, 30}})},
        {QStringLiteral("Ripple"), {VideoEffect::createRipple(10, 64, 30)},
         gpuChain({{Fx::Ripple, 10, 64, 30}})},
        {QStringLiteral("Fused: Grade(LGG)->GaussianBlur->Sharpen->Vignette"), {gaussian, sharpen, vignette},
         [&](QString *error) { return pipe.applyGradeAndEffectChain(input, grade, gradedOps, nullptr, error); }, true},
        {QStringLiteral("GaussianBlur"), {gaussian}, [&](QString *error) {
            return pipe.applyGaussianBlur(input, gaussianRadius, nullptr, error);
        }},
        {QStringLiteral("Bloom"), {VideoEffect::createBloom(bloomThreshold, bloomRadius, intensity)},
         [&](QString *error) {
            return pipe.applyBloom(input, bloomThreshold, bloomRadius, intensity, nullptr, error);
        }},
        {QStringLiteral("Glow"), {glow}, [&](QString *error) {
            return pipe.applyGlow(input, glowThreshold, glowRadius, intensity, nullptr, error);
        }},
        {QStringLiteral("RadialBlur Spin"), {VideoEffect::createRadialBlur(spinAmount, spinMode)},
         [&](QString *error) {
            return pipe.applyRadialBlur(input, spinAmount, spinMode, nullptr, error);
        }},
        {QStringLiteral("LensDistortion"), {distortion}, [&](QString *error) {
            return pipe.applyLensDistortion(input, lens.param1, lens.param2, lens.param3,
                                            lens.centerX, lens.centerY, lens.transparentEdge, nullptr, error);
        }},
        {QStringLiteral("Chain: GaussianBlur->Sharpen->Vignette"), {gaussian, sharpen, vignette},
         gpuChain({{Fx::GaussianBlur, gaussianRadius}, {Fx::Sharpen, sharpen.param1},
                   {Fx::Vignette, vignette.param1, vignette.param2}})},
        {QStringLiteral("Chain: Glow->RGBSplit->FindEdges"), {glow, split, edges},
         gpuChain({{Fx::Glow, glowThreshold, glowRadius, intensity},
                   {Fx::RGBSplit, split.param1, split.param2}, {Fx::FindEdges, edges.param1}})},
        {QStringLiteral("Chain: LensDistortion->BoxBlur->Vignette"), {distortion, boxBlur, vignette},
         gpuChain({lens, {Fx::Blur, boxBlur.param1}, {Fx::Vignette, vignette.param1, vignette.param2}})},
    };

    QJsonArray results;
    for (const Case &test : cases) {
        auto cpu = [&] {
            QImage output = test.gradeFirst ? VideoEffectProcessor::applyColorCorrection(input, lgg)
                                                 .convertToFormat(QImage::Format_RGBA8888)
                                            : input;
            for (const VideoEffect &effect : test.effects)
                output = VideoEffectProcessor::applyEffect(output, effect);
            return test.gradeFirst ? output.convertToFormat(QImage::Format_RGBA8888) : output;
        };
        QString gpuError;
        auto gpu = [&] { return test.applyGpu(&gpuError); };
        std::array<double, samples> cpuSamples{};
        std::array<double, samples> gpuSamples{};
        for (int pass = 0; pass < warmups + samples; ++pass) {
            // Alternate the order and time the full GPU call, including upload and readback.
            const bool cpuFirst = pass % 2 == 0;
            double cpuMs = cpuFirst ? measure(cpu) : 0.0;
            bool hasGpuOutput = false;
            const double gpuMs = measure(gpu, &hasGpuOutput);
            if (!hasGpuOutput) {
                if (gpuError.isEmpty())
                    gpuError = QStringLiteral("null output");
                return errorResult(QStringLiteral("GPU benchmark %1 failed: %2").arg(test.name, gpuError));
            }
            if (!cpuFirst)
                cpuMs = measure(cpu);
            if (pass >= warmups) {
                cpuSamples[pass - warmups] = cpuMs;
                gpuSamples[pass - warmups] = gpuMs;
            }
        }

        const Timings cpuTiming = summarize(cpuSamples);
        const Timings gpuTiming = summarize(gpuSamples);
        const bool hasRate = gpuTiming.medianMs > 0.0;
        results.append(QJsonObject{
            {QStringLiteral("name"), test.name},
            {QStringLiteral("cpu"), cpuTiming.toJson()},
            {QStringLiteral("gpu"), gpuTiming.toJson()},
            {QStringLiteral("speedup_cpu_over_gpu"), hasRate
                ? QJsonValue(cpuTiming.medianMs / gpuTiming.medianMs) : QJsonValue(QJsonValue::Null)},
            {QStringLiteral("gpu_fps"), hasRate
                ? QJsonValue(1000.0 / gpuTiming.medianMs) : QJsonValue(QJsonValue::Null)},
        });
    }

    return {{QStringLiteral("available"), true},
            {QStringLiteral("adapter"), pipe.adapterName()}, {QStringLiteral("warp"), pipe.isWarp()},
            {QStringLiteral("width"), width}, {QStringLiteral("height"), height},
            {QStringLiteral("warmups"), warmups}, {QStringLiteral("samples"), samples},
            {QStringLiteral("results"), results}};
}

constexpr int kProxyFps = 30;
constexpr int kProxySeconds = 3;
constexpr int kProxyFrames = kProxyFps * kProxySeconds;

QString writeH264Fixture(libavcore::EncodeRequest request, int frames,
                        const QString &allocationError)
{
    request.encoderAvailableHook = [](const std::string &name) {
        const AVCodec *codec = avcodec_find_encoder_by_name(name.c_str());
        return codec && codec->id == AV_CODEC_ID_H264;
    };

    libavcore::FrameEncoder encoder;
    if (const auto err = encoder.open(request))
        return QString::fromStdString(*err);

    const int width = request.width;
    const int height = request.height;
    QImage image(width, height, QImage::Format_RGB888);
    if (image.isNull())
        return allocationError;
    for (int frame = 0; frame < frames; ++frame) {
        for (int y = 0; y < height; ++y) {
            uchar *row = image.scanLine(y);
            const int green = (y * 255 / (height - 1) + frame) % 256;
            for (int x = 0; x < width; ++x) {
                row[3 * x] = static_cast<uchar>((x * 255 / (width - 1) + 3 * frame) % 256);
                row[3 * x + 1] = static_cast<uchar>(green);
                row[3 * x + 2] = static_cast<uchar>(((x / 64 + y / 64 + frame / 3) % 2) * 192);
            }
        }
        if (!encoder.pushFrameRgb24(image.constBits(), static_cast<int>(image.bytesPerLine()), frame))
            return QStringLiteral("H.264 fixture encoder rejected frame %1").arg(frame);
    }

    if (const auto err = encoder.finalize())
        return QString::fromStdString(*err);
    return {};
}

QString writeProxyFixture(const QString &path, int frames = kProxyFrames)
{
    libavcore::EncodeRequest request;
    request.width = kWidth;
    request.height = kHeight;
    request.fps = kProxyFps;
    request.videoBitrateBits = 8'000'000;
    request.outputPath = path.toUtf8().toStdString();
    request.videoCodecName = "libx264";
    return writeH264Fixture(std::move(request), frames,
                            QStringLiteral("Unable to allocate a proxy fixture frame"));
}

QJsonObject benchExport4k()
{
    constexpr int width = 3840;
    constexpr int height = 2160;
    constexpr int fps = 30;
    constexpr int seconds = 2;
    constexpr int frames = fps * seconds;
    constexpr int bitrate = 50'000'000;

    // Timeline is a QWidget. Keep the synthetic argv alive as long as the app.
    int argc = 1;
    char appName[] = "v-simple-editor";
    char *argv[] = {appName, nullptr};
    std::optional<QApplication> app;
    if (!QCoreApplication::instance())
        app.emplace(argc, argv);
    if (!qobject_cast<QApplication *>(QCoreApplication::instance()))
        return errorResult(QStringLiteral("Export benchmark requires QApplication"));

    const QTemporaryDir files;
    if (!files.isValid())
        return errorResult(files.errorString());

    const QString source = files.filePath(QStringLiteral("source4k.mp4"));
    libavcore::EncodeRequest request;
    request.outputPath = source.toUtf8().toStdString();
    request.width = width;
    request.height = height;
    request.fps = request.fpsNum = fps;
    request.fpsDen = 1;
    request.videoBitrateBits = bitrate;
    // Keep the source on software Media Foundation, as in the baseline run.
    request.videoCodecName = "h264_mf";

    // Keep the Media Foundation fallback off QApplication's STA thread.
    QString fixtureError;
    std::thread fixtureWorker([&] {
        fixtureError = writeH264Fixture(std::move(request), frames,
                                       QStringLiteral("Unable to allocate a 4K fixture frame"));
    });
    fixtureWorker.join();
    if (!fixtureError.isEmpty())
        return errorResult(fixtureError);

    ClipInfo clip;
    clip.filePath = source;
    clip.duration = clip.outPoint = seconds;
    clip.colorCorrection.liftR = 0.04;
    clip.colorCorrection.gammaG = 0.06;
    clip.colorCorrection.gainB = 0.05;
    clip.effects = {VideoEffect::createGaussianBlur(4.0),
                    VideoEffect::createSharpen(0.4),
                    VideoEffect::createVignette(0.5, 0.6)};
    Timeline timeline;
    timeline.restoreFromProject(QVector<QVector<ClipInfo>>{{clip}},
                                QVector<QVector<ClipInfo>>{}, 0, -1, -1, 10);

    constexpr char gpuPipeEnv[] = "VEDITOR_GPU_SHADER_PIPE";
    const QByteArray previousGpuPipe = qgetenv(gpuPipeEnv);
    const auto restoreGpuPipe = qScopeGuard([&] {
        if (previousGpuPipe.isNull())
            qunsetenv(gpuPipeEnv);
        else
            qputenv(gpuPipeEnv, previousGpuPipe);
    });
    const int previousDepth = RenderQueue::exportPipelineQueueDepthForTest();
    const auto restoreDepth = qScopeGuard([previousDepth] {
        RenderQueue::setExportPipelineQueueDepthForTest(previousDepth);
    });

    auto run = [&](const QString &name, bool gpu, int depth, double &successfulMs) {
        qputenv(gpuPipeEnv, gpu ? "1" : "0");
        RenderQueue::setExportPipelineQueueDepthForTest(depth);

        RenderJob job;
        job.uuid = QUuid::createUuid().toString(QUuid::WithoutBraces);
        job.name = name;
        job.outputPath = files.filePath(name + QStringLiteral(".mp4"));
        job.width = width;
        job.height = height;
        job.codec = QStringLiteral("h264");
        job.bitrateBps = bitrate;
        job.timeline = &timeline;
        job.exportConfig = {{QStringLiteral("fps"), fps},
                            {QStringLiteral("videoCodec"), QStringLiteral("h264_mf")},
                            {QStringLiteral("useHardwareAccel"), true}};

        RenderQueue queue;
        QEventLoop loop;
        bool finished = false;
        bool success = false;
        QString error;
        QObject::connect(&queue, &RenderQueue::jobCompletedUuid, &loop,
                         [&](const QString &uuid, bool ok, const QString &detail) {
            if (uuid != job.uuid)
                return;
            finished = true;
            success = ok;
            error = detail;
            loop.quit();
        });
        const auto start = Clock::now();
        queue.addJob(job);
        queue.start();
        if (!finished)
            loop.exec();
        const double ms = elapsedMs(start);

        // Check the exported stream outside the timed RenderQueue path.
        const qint64 bytes = QFileInfo(job.outputPath).size();
        if (success) {
            libavcore::MediaDecoder output;
            if (const auto probeError = output.open(job.outputPath.toUtf8().toStdString(), false)) {
                error = QString::fromStdString(*probeError);
            } else {
                const auto video = output.videoProps();
                if (video.codecName != "h264" || video.width != width || video.height != height
                    || video.expectedFrames != frames) {
                    error = QStringLiteral("Expected a 60-frame 3840x2160 H.264 export");
                }
            }
            success = error.isEmpty() && bytes > 0;
        }

        QJsonObject result{{QStringLiteral("name"), name},
                           {QStringLiteral("elapsed_ms"), ms},
                           {QStringLiteral("frames"), QJsonValue(QJsonValue::Null)},
                           {QStringLiteral("fps"), QJsonValue(QJsonValue::Null)},
                           {QStringLiteral("realtime_ratio"), ms / (1000.0 * seconds)},
                           {QStringLiteral("output_bytes"), bytes},
                           {QStringLiteral("status"), success ? QStringLiteral("completed")
                                                              : QStringLiteral("failed")}};
        if (success) {
            successfulMs = ms;
            result.insert(QStringLiteral("frames"), frames);
            result.insert(QStringLiteral("fps"), frames / (ms / 1000.0));
        } else {
            result.insert(QStringLiteral("error"), error.isEmpty()
                          ? QStringLiteral("Export did not produce a completed video") : error);
        }
        return result;
    };

    double cpuMs = 0.0;
    double serialMs = 0.0;
    double pipelinedMs = 0.0;
    const QJsonArray results{
        run(QStringLiteral("cpu_pipelined_d4"), false, 4, cpuMs),
        run(QStringLiteral("gpu_serial_d1"), true, 1, serialMs),
        run(QStringLiteral("gpu_pipelined_d4"), true, 4, pipelinedMs)};
    const auto speedup = [pipelinedMs](double baselineMs) {
        return baselineMs > 0.0 && pipelinedMs > 0.0
            ? QJsonValue(baselineMs / pipelinedMs) : QJsonValue(QJsonValue::Null);
    };
    QJsonObject report{{QStringLiteral("width"), width}, {QStringLiteral("height"), height},
                       {QStringLiteral("source_fps"), fps}, {QStringLiteral("source_duration_ms"), seconds * 1000},
                       {QStringLiteral("results"), results},
                       {QStringLiteral("speedup_gpu_pipelined_over_cpu"), speedup(cpuMs)},
                       {QStringLiteral("speedup_pipelined_over_serial"), speedup(serialMs)}};
    if (cpuMs <= 0.0 || serialMs <= 0.0 || pipelinedMs <= 0.0)
        report.insert(QStringLiteral("error"), QStringLiteral("One or more 4K exports failed"));
    return report;
}

// 120ms 後のキャンセルでも変換中であるように、計測用は本体より長くする。
constexpr int kCancelSeconds = 6;
constexpr std::array<int, 5> kCancelDelaysMs{10, 30, 60, 90, 120};

QJsonObject benchProxyCancel(const QTemporaryDir &files)
{
    ProxyTranscodeJob job;
    job.originalPath = files.filePath(QStringLiteral("cancel-source.mp4"));
    job.proxyPath = files.filePath(QStringLiteral("cancel-proxy.mp4"));
    job.durationUs = kCancelSeconds * 1'000'000;
    const QString fixtureError =
        writeProxyFixture(job.originalPath, kProxyFps * kCancelSeconds);
    if (!fixtureError.isEmpty())
        return errorResult(fixtureError);

    std::vector<double> samples;
    QJsonArray sampleJson;
    for (const int delayMs : kCancelDelaysMs) {
        std::atomic_bool cancelled{false};
        Clock::time_point cancelledAt;
        std::thread canceller([&] {
            std::this_thread::sleep_for(std::chrono::milliseconds(delayMs));
            cancelledAt = Clock::now();
            cancelled.store(true);
        });
        const ProxyTranscodeResult result = runProxyTranscode(job, cancelled);
        const auto returnedAt = Clock::now();
        canceller.join();
        if (!result.cancelled)
            return errorResult(QStringLiteral("Proxy transcode was not cancelled at %1 ms: %2")
                               .arg(delayMs).arg(result.error));
        const double ms =
            std::chrono::duration<double, std::milli>(returnedAt - cancelledAt).count();
        samples.push_back(ms);
        sampleJson.append(ms);
    }

    return {{QStringLiteral("cancel_latency_p95_ms"), summarize(samples).p95Ms},
            {QStringLiteral("cancel_samples_ms"), sampleJson}};
}

QJsonObject benchProxy()
{
    const QTemporaryDir files;
    if (!files.isValid())
        return errorResult(files.errorString());

    ProxyTranscodeJob job;
    job.originalPath = files.filePath(QStringLiteral("source.mp4"));
    job.proxyPath = files.filePath(QStringLiteral("proxy.mp4"));
    job.durationUs = kProxySeconds * 1'000'000;
    const QString fixtureError = writeProxyFixture(job.originalPath);
    if (!fixtureError.isEmpty())
        return errorResult(fixtureError);

    std::atomic_bool cancelled{false};
    const auto start = Clock::now();
    const ProxyTranscodeResult result = runProxyTranscode(job, cancelled);
    const double ms = elapsedMs(start);
    if (!result.success)
        return errorResult(result.error.isEmpty() ? QStringLiteral("Proxy transcode failed")
                                                  : result.error);
    if (result.framesEncoded != kProxyFrames)
        return errorResult(QStringLiteral("Expected %1 proxy frames, got %2")
                           .arg(kProxyFrames).arg(result.framesEncoded));

    const QJsonObject cancel = benchProxyCancel(files);
    if (cancel.contains(QStringLiteral("error")))
        return cancel;

    constexpr int sourceMs = kProxySeconds * 1000;
    return {{QStringLiteral("elapsed_ms"), ms},
            {QStringLiteral("source_duration_ms"), sourceMs},
            {QStringLiteral("realtime_ratio"), ms / sourceMs},
            {QStringLiteral("source_width"), kWidth},
            {QStringLiteral("source_height"), kHeight},
            {QStringLiteral("source_fps"), kProxyFps},
            {QStringLiteral("proxy_width"), job.config.proxyWidth},
            {QStringLiteral("proxy_height"), job.config.proxyHeight},
            {QStringLiteral("frames_encoded"), result.framesEncoded},
            {QStringLiteral("encoder"), result.activeEncoderName},
            {QStringLiteral("cancel_latency_p95_ms"),
             cancel.value(QStringLiteral("cancel_latency_p95_ms"))},
            {QStringLiteral("cancel_samples_ms"),
             cancel.value(QStringLiteral("cancel_samples_ms"))}};
}

QJsonObject benchCacheSize(int count)
{
    constexpr int width = 256;
    constexpr int height = 144;
    constexpr qint64 budgetBytes = 256 * 1024 * 1024;
    auto keyFor = [](int i) {
        return playback::CompositeFrameKey{1, i * 33, width, height, 0, false};
    };

    playback::CompositeFrameCache cache;
    cache.setMemoryBudgetBytes(budgetBytes);
    for (int i = 0; i < count; ++i) {
        QImage image(width, height, QImage::Format_RGBA8888);
        if (image.isNull())
            return errorResult(QStringLiteral("Unable to allocate a cache frame"));
        image.fill(qRgb(i % 256, i / 256, 0));
        cache.put(keyFor(i), image);
    }
    const auto stats = cache.stats();
    if (stats.count != count)
        return errorResult(QStringLiteral("Only %1 of %2 frames fit in the cache")
                           .arg(stats.count).arg(count));

    QImage image;
    std::vector<double> samples;
    samples.reserve(static_cast<std::size_t>(count) * kSamples);
    for (int pass = 0; pass < kWarmups + kSamples; ++pass) {
        for (int i = 0; i < count; ++i) {
            // 37 is coprime with both entry counts, so each pass hits every key once.
            const auto key = keyFor((i * 37 + pass) % count);
            const auto start = Clock::now();
            const bool hit = cache.tryGet(key, image);
            const double ms = elapsedMs(start);
            if (!hit)
                return errorResult(QStringLiteral("Unexpected cache miss"));
            if (pass >= kWarmups)
                samples.push_back(ms);
        }
    }
    QJsonObject result = summarize(samples).toJson();
    result.insert(QStringLiteral("entries"), stats.count);
    result.insert(QStringLiteral("frame_width"), width);
    result.insert(QStringLiteral("frame_height"), height);
    result.insert(QStringLiteral("cache_bytes"), stats.bytes);
    result.insert(QStringLiteral("samples"), static_cast<int>(samples.size()));
    return result;
}

QJsonObject benchCache()
{
    const QJsonObject smallResult = benchCacheSize(100);
    const QJsonObject largeResult = benchCacheSize(1000);
    for (const auto &result : {smallResult, largeResult}) {
        if (result.contains(QStringLiteral("error")))
            return result;
    }
    return {{QStringLiteral("results"), QJsonArray{smallResult, largeResult}}};
}

bool writeStdout(const QByteArray &json)
{
#ifdef Q_OS_WIN
    // The GUI subsystem may start with no CRT stdout in an interactive shell.
    // Keep inherited pipes and file redirections intact.
    if (_fileno(stdout) < 0) {
        AttachConsole(ATTACH_PARENT_PROCESS);
        FILE *console = nullptr;
        if (freopen_s(&console, "CONOUT$", "w", stdout) != 0)
            return false;
    }
    if (_setmode(_fileno(stdout), _O_BINARY) == -1)
        return false;
#endif
    const auto size = static_cast<std::size_t>(json.size());
    return std::fwrite(json.constData(), 1, size, stdout) == size
        && std::fflush(stdout) == 0;
}

} // namespace

std::optional<int> dispatchPreQApplication(int argc, char *argv[])
{
    std::optional<QString> suiteArg;
    std::optional<QString> outPath;
    for (int i = 1; i < argc; ++i) {
        const QByteArray arg(argv[i]);
        if (arg.startsWith("--bench="))
            suiteArg = QString::fromLocal8Bit(arg.mid(8));
        else if (arg.startsWith("--bench-out="))
            outPath = QFile::decodeName(arg.mid(12));
    }
    if (!suiteArg)
        return std::nullopt;

    const QString &suite = *suiteArg;
    QJsonObject report{{QStringLiteral("suite"), suite}};
    int status = 0;
    auto run = [&](const QString &name, QJsonObject (*bench)(), bool includeInAll = true) {
        if (suite == name || (includeInAll && suite == QStringLiteral("all"))) {
            const QJsonObject result = bench();
            if (result.contains(QStringLiteral("error")))
                status = 1;
            report.insert(name, result);
        }
    };
    run(QStringLiteral("effects"), benchEffects);
    run(QStringLiteral("proxy"), benchProxy);
    run(QStringLiteral("cache"), benchCache);
    run(QStringLiteral("gpu4k"), benchGpu4k);
    run(QStringLiteral("export4k"), benchExport4k, false);
    if (report.size() == 1) {
        report.insert(QStringLiteral("error"),
                      QStringLiteral("Expected --bench=effects, proxy, cache, gpu4k, export4k, or all"));
        status = 2;
    }

    const QByteArray json = QJsonDocument(report).toJson(QJsonDocument::Indented);
    if (!writeStdout(json)) {
        std::fputs("Unable to write benchmark JSON to stdout\n", stderr);
        if (status == 0)
            status = 1;
    }
    if (outPath) {
        QSaveFile out(*outPath);
        if (!out.open(QIODevice::WriteOnly) || out.write(json) != json.size() || !out.commit()) {
            std::fprintf(stderr, "Unable to save benchmark JSON: %s\n",
                         qPrintable(out.errorString()));
            return status ? status : 1;
        }
    }
    return status;
}

} // namespace perfbench
