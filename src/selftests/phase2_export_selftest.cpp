// Phase 2 Track C (P2-6) R3 独立受け入れテスト: render → encode の有界キュー分離。
//
// 実装より先に公開テスト契約から作成し、ロックする。
//
// 契約 (src/RenderQueue.h):
//   static void setExportPipelineQueueDepthForTest(int depth);
//       // <= 1: 直列 (render + encode) / >= 2: 有界非同期 encode キュー (既定 4)
//   static int exportPipelineQueueDepthForTest();
//
//   --selftest=render-export-parallel-parity  (runRenderExportParallelParitySelftest)
//     G1: depth=1 (直列基準) と depth=4 の出力が 60 フレーム・PTS 単調増加・復号内容一致
//     G2: depth=2 / depth=8 も基準と一致
//     G3: depth=2 のアルファ付き ProRes 4444 (無ければ H.264) が欠落なく完了し基準と一致
//   --selftest=render-export-cancel           (runRenderExportCancelSelftest)
//     G1: depth=4 の書き出し中キャンセルが 2000ms 以内に完了
//     G2: ジョブは Cancelled / Failed (Completed にならない)、部分出力ファイルが残らない
//     G3: 同じ RenderQueue で直後の 1 秒書き出しが成功

#include "SelftestGate.h"

#include "../ProxyTranscoder.h"
#include "../RenderQueue.h"
#include "../Timeline.h"
#include "../VideoEffect.h"
#include "../libavcore/Decode.h"
#include "../libavcore/Encode.h"

#include <QApplication>
#include <QByteArray>
#include <QCryptographicHash>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFileInfo>
#include <QImage>
#include <QJsonObject>
#include <QObject>
#include <QSet>
#include <QString>
#include <QTemporaryDir>
#include <QTimer>
#include <QUuid>
#include <QVector>

#include <cstdint>
#include <memory>
#include <string>
#include <thread>
#include <vector>

extern "C" {
#include <libavutil/avutil.h>
#include <libavutil/common.h>
#include <libavutil/frame.h>
#include <libavutil/imgutils.h>
#include <libavutil/pixdesc.h>
}

namespace {

constexpr int kWidth = 640;
constexpr int kHeight = 360;
constexpr int kFps = 30;
constexpr int kExportTimeoutMs = 180000;

// テスト中だけ queue depth を差し替え、抜けるときに元へ戻す。
class DepthGuard {
public:
    DepthGuard() : m_previous(RenderQueue::exportPipelineQueueDepthForTest()) {}
    ~DepthGuard() { RenderQueue::setExportPipelineQueueDepthForTest(m_previous); }
    DepthGuard(const DepthGuard &) = delete;
    DepthGuard &operator=(const DepthGuard &) = delete;

private:
    const int m_previous;
};

// フレーム順の入れ替わりが復号結果に現れるよう、毎フレーム動くパターンにする。
QImage sourceFrame(int index)
{
    QImage image(kWidth, kHeight, QImage::Format_RGB888);
    const int barX = (index * 9) % (kWidth - 40);
    for (int y = 0; y < kHeight; ++y) {
        uchar *line = image.scanLine(y);
        for (int x = 0; x < kWidth; ++x) {
            const bool bar = x >= barX && x < barX + 40;
            line[3 * x + 0] = static_cast<uchar>(bar ? 235 : ((x + index * 7) & 255));
            line[3 * x + 1] = static_cast<uchar>(bar ? 235 : ((y + index * 3) & 255));
            line[3 * x + 2] = static_cast<uchar>((index * 4) & 255);
        }
    }
    return image;
}

bool writeSourceClip(const QString &path, int frames, QString *detail)
{
    libavcore::EncodeRequest request;
    request.outputPath = path.toUtf8().constData();
    request.width = kWidth;
    request.height = kHeight;
    request.fps = request.fpsNum = kFps;
    request.fpsDen = 1;
    request.videoBitrateBits = 4'000'000;
    request.videoCodecName = inProcessH264FallbackEncoderName().toUtf8().constData();
    request.useHardwareAccel = false;
    request.hwVendorHint = "none";

    // h264_mf は STA の GUI スレッドで開けない ("COM must not be in STA mode" の後、
    // 終了時に 0xC0000005)。encoder の生成から破棄まで専用の MTA ワーカーで行う。
    bool ok = false;
    std::thread worker([&] {
        libavcore::FrameEncoder encoder;
        if (auto err = encoder.open(request)) {
            *detail = QStringLiteral("fixture open failed: %1")
                .arg(QString::fromStdString(*err));
            return;
        }
        for (int i = 0; i < frames; ++i) {
            if (!encoder.pushFrame(sourceFrame(i), i)) {
                *detail = QStringLiteral("fixture push failed at frame %1").arg(i);
                return;
            }
        }
        if (auto err = encoder.finalize()) {
            *detail = QStringLiteral("fixture finalize failed: %1")
                .arg(QString::fromStdString(*err));
            return;
        }
        ok = true;
    });
    worker.join();
    return ok;
}

// QTemporaryDir と live Timeline。ハング時はワーカーが参照し続けるので丸ごと leak する。
struct Fixture {
    QTemporaryDir dir;
    Timeline timeline;

    bool build(int frames, const QVector<VideoEffect> &effects, QString *detail)
    {
        if (!dir.isValid()) {
            *detail = QStringLiteral("temporary directory unavailable");
            return false;
        }
        const QString source = dir.filePath(QStringLiteral("source.mp4"));
        if (!writeSourceClip(source, frames, detail))
            return false;

        ClipInfo clip;
        clip.filePath = source;
        clip.duration = clip.outPoint = static_cast<double>(frames) / kFps;
        clip.colorCorrection.brightness = 8.0;
        clip.colorCorrection.contrast = 15.0;
        clip.colorCorrection.saturation = 20.0;
        clip.effects = effects;
        const QVector<QVector<ClipInfo>> noAudioTracks;
        timeline.restoreFromProject(QVector<QVector<ClipInfo>>{{clip}},
                                    noAudioTracks, 0, -1, -1, 10);
        return true;
    }
};

RenderJob makeJob(Fixture &fixture, const QString &outputName, bool alpha)
{
    RenderJob job;
    job.uuid = QUuid::createUuid().toString(QUuid::WithoutBraces);
    job.name = outputName;
    job.outputPath = fixture.dir.filePath(outputName);
    job.width = kWidth;
    job.height = kHeight;
    job.bitrateBps = 4'000'000;
    job.timeline = &fixture.timeline;
    job.exportConfig["fps"] = static_cast<double>(kFps);
    job.exportConfig["useHardwareAccel"] = false;
    if (alpha) {
        job.codec = QStringLiteral("prores");
        job.exportConfig["videoCodec"] = QStringLiteral("prores_ks");
        job.exportConfig["keepAlpha"] = true;
        job.exportConfig["proresProfile"] = 4;
    } else {
        job.codec = QStringLiteral("h264");
        job.exportConfig["videoCodec"] = inProcessH264FallbackEncoderName();
    }
    return job;
}

struct RunResult {
    bool finished = false;  // jobCompletedUuid が届いた
    bool success = false;
    QString error;
};

// job を投入して完了まで待つ。finished=false はハング扱い (呼び出し側で leak する)。
RunResult runJob(RenderQueue &queue, const RenderJob &job)
{
    RunResult result;
    QEventLoop loop;
    QTimer timeout;
    timeout.setSingleShot(true);
    QObject::connect(&timeout, &QTimer::timeout, &loop, &QEventLoop::quit);
    QObject::connect(&queue, &RenderQueue::jobCompletedUuid, &loop,
                     [&](const QString &uuid, bool success, const QString &error) {
        if (uuid != job.uuid)
            return;
        result.finished = true;
        result.success = success;
        result.error = error;
        loop.quit();
    });
    queue.addJob(job);
    queue.start();
    if (!result.finished) {
        timeout.start(kExportTimeoutMs);
        loop.exec();
    }
    return result;
}

struct Decoded {
    bool opened = false;
    bool ptsMonotonic = true;
    std::vector<std::int64_t> pts;
    std::vector<QByteArray> hashes;  // 可視画素のみの SHA-256

    int frames() const { return static_cast<int>(hashes.size()); }
};

Decoded decodeVideo(const QString &path)
{
    Decoded out;
    libavcore::MediaDecoder decoder;
    if (decoder.open(path.toUtf8().constData(), false))
        return out;
    out.opened = true;
    while (AVFrame *frame = decoder.nextVideoFrame()) {
        const std::int64_t ts = frame->best_effort_timestamp != AV_NOPTS_VALUE
            ? frame->best_effort_timestamp : frame->pts;
        if (ts == AV_NOPTS_VALUE || (!out.pts.empty() && ts <= out.pts.back()))
            out.ptsMonotonic = false;
        out.pts.push_back(ts);

        const auto format = static_cast<AVPixelFormat>(frame->format);
        const AVPixFmtDescriptor *desc = av_pix_fmt_desc_get(format);
        const int planes = av_pix_fmt_count_planes(format);
        QCryptographicHash hash(QCryptographicHash::Sha256);
        for (int p = 0; desc && p < planes; ++p) {
            const int rowBytes = av_image_get_linesize(format, frame->width, p);
            const int rows = (p == 1 || p == 2)
                ? AV_CEIL_RSHIFT(frame->height, desc->log2_chroma_h)
                : frame->height;
            for (int y = 0; rowBytes > 0 && y < rows; ++y) {
                hash.addData(QByteArray::fromRawData(
                    reinterpret_cast<const char *>(frame->data[p] + y * frame->linesize[p]),
                    rowBytes));
            }
        }
        out.hashes.push_back(hash.result());
    }
    return out;
}

int firstHashMismatch(const Decoded &a, const Decoded &b)
{
    const int n = qMin(a.frames(), b.frames());
    for (int i = 0; i < n; ++i) {
        if (a.hashes[i] != b.hashes[i])
            return i;
    }
    return a.frames() == b.frames() ? -1 : n;
}

struct Export {
    bool hung = false;
    bool success = false;
    QString error;
    Decoded decoded;
};

Export exportWithDepth(Fixture &fixture, int depth, const QString &outputName, bool alpha)
{
    Export out;
    RenderQueue::setExportPipelineQueueDepthForTest(depth);
    auto queue = std::make_unique<RenderQueue>();
    const RenderJob job = makeJob(fixture, outputName, alpha);
    const RunResult run = runJob(*queue, job);
    if (!run.finished) {
        out.hung = true;
        out.error = QStringLiteral("export timed out (deadlock?)");
        queue.release();  // 走行中のワーカーを破棄しない
        return out;
    }
    out.success = run.success;
    out.error = run.error;
    queue.reset();
    if (out.success)
        out.decoded = decodeVideo(job.outputPath);
    return out;
}

QString describe(const char *label, const Export &e)
{
    return QStringLiteral("%1{ok=%2 frames=%3 monotonic=%4 error=%5}")
        .arg(QLatin1String(label)).arg(e.success).arg(e.decoded.frames())
        .arg(e.decoded.ptsMonotonic).arg(e.error);
}

bool complete(const Export &e, int frames)
{
    return !e.hung && e.success && e.decoded.opened && e.decoded.frames() == frames
        && e.decoded.ptsMonotonic;
}

bool matches(const Export &reference, const Export &other, int frames, QString *detail)
{
    const int mismatch = firstHashMismatch(reference.decoded, other.decoded);
    const bool ptsEqual = reference.decoded.pts == other.decoded.pts;
    *detail += QStringLiteral(" mismatchAt=%1 ptsEqual=%2").arg(mismatch).arg(ptsEqual);
    return complete(reference, frames) && complete(other, frames) && mismatch < 0 && ptsEqual;
}

int distinctFrames(const Decoded &decoded)
{
    QSet<QByteArray> set;
    for (const QByteArray &h : decoded.hashes)
        set.insert(h);
    return static_cast<int>(set.size());
}

RenderJobStatus statusOf(const RenderQueue &queue, const QString &uuid, bool *found)
{
    const QVector<RenderJob> jobs = queue.jobs();
    for (const RenderJob &job : jobs) {
        if (job.uuid == uuid) {
            *found = true;
            return job.status;
        }
    }
    *found = false;
    return RenderJobStatus::Pending;
}

} // namespace

int runRenderExportParallelParitySelftest()
{
    selftest::GateTally tally;
    const char *const suite = "[render-export-parallel-parity]";
    constexpr int kFrames = 2 * kFps;

    auto failAll = [&](const QString &why) {
        for (int gate = 1; gate <= 3; ++gate)
            tally.gate(gate, false, why.toStdString());
        tally.finish(suite);
        return 1;
    };
    if (!qobject_cast<QApplication *>(QCoreApplication::instance()))
        return failAll(QStringLiteral("QApplication is unavailable"));

    auto fixture = std::make_unique<Fixture>();
    QString detail;
    if (!fixture->build(kFrames, {VideoEffect::createBlur(4.0)}, &detail))
        return failAll(detail);

    DepthGuard guard;
    // ハングした書き出しがあれば、以降は実行せず fixture を leak して FAIL にする。
    auto abandon = [&](int fromGate, const QString &why) {
        for (int gate = fromGate; gate <= 3; ++gate)
            tally.gate(gate, false, why.toStdString());
        fixture->dir.setAutoRemove(false);
        fixture.release();
        tally.finish(suite);
        return 1;
    };

    // G1: 直列基準と depth=4。
    RenderQueue::setExportPipelineQueueDepthForTest(4);
    const bool setterRoundTrips = RenderQueue::exportPipelineQueueDepthForTest() == 4;
    const Export serial = exportWithDepth(*fixture, 1, QStringLiteral("serial.mp4"), false);
    if (serial.hung)
        return abandon(1, describe("serial", serial));
    const Export four = exportWithDepth(*fixture, 4, QStringLiteral("depth4.mp4"), false);
    if (four.hung)
        return abandon(1, describe("depth4", four));

    detail = describe("serial", serial) + describe(" depth4", four);
    const bool g1Match = matches(serial, four, kFrames, &detail);
    const int distinct = distinctFrames(serial.decoded);
    detail += QStringLiteral(" distinct=%1 setter=%2").arg(distinct).arg(setterRoundTrips);
    if (!g1Match) {
        // 診断のみ (合否は変えない): 直列同士が一致しなければ encoder 非決定性を疑う。
        const Export again = exportWithDepth(*fixture, 1, QStringLiteral("serial-again.mp4"), false);
        if (again.hung)
            return abandon(1, describe("serialAgain", again));
        detail += QStringLiteral(" serialVsSerialMismatchAt=%1")
            .arg(firstHashMismatch(serial.decoded, again.decoded));
    }
    // ほぼ同一のフレーム列では順序の入れ替わりを検出できないため、多様性も要求する。
    tally.gate(1, g1Match && setterRoundTrips && distinct >= kFrames - 5, detail.toStdString());

    // G2: 最小の非同期 depth と深い depth。
    const Export two = exportWithDepth(*fixture, 2, QStringLiteral("depth2.mp4"), false);
    if (two.hung)
        return abandon(2, describe("depth2", two));
    const Export eight = exportWithDepth(*fixture, 8, QStringLiteral("depth8.mp4"), false);
    if (eight.hung)
        return abandon(2, describe("depth8", eight));
    detail = describe("depth2", two);
    const bool twoMatches = matches(serial, two, kFrames, &detail);
    detail += describe(" depth8", eight);
    const bool eightMatches = matches(serial, eight, kFrames, &detail);
    tally.gate(2, twoMatches && eightMatches, detail.toStdString());

    // G3: アルファ経路 (pushFrameRgba32) は別分岐なので、使える場合はそちらを通す。
    const bool alpha = selftest::requireEncoder(QStringLiteral("prores_ks"));
    const QString suffix = alpha ? QStringLiteral("mov") : QStringLiteral("mp4");
    const Export reference = exportWithDepth(*fixture, 1,
        QStringLiteral("g3-serial.") + suffix, alpha);
    if (reference.hung)
        return abandon(3, describe("g3Serial", reference));
    const Export piped = exportWithDepth(*fixture, 2,
        QStringLiteral("g3-depth2.") + suffix, alpha);
    if (piped.hung)
        return abandon(3, describe("g3Depth2", piped));
    detail = QStringLiteral("alpha=%1 ").arg(alpha)
        + describe("serial", reference) + describe(" depth2", piped);
    const bool g3 = matches(reference, piped, kFrames, &detail);
    tally.gate(3, g3, detail.toStdString());

    return tally.finish(suite) == 0 ? 0 : 1;
}

int runRenderExportCancelSelftest()
{
    selftest::GateTally tally;
    const char *const suite = "[render-export-cancel]";
    constexpr int kFrames = 6 * kFps;
    constexpr int kCancelBudgetMs = 2000;
    constexpr int kCancelHangMs = 15000;

    auto failFrom = [&](int fromGate, const QString &why) {
        for (int gate = fromGate; gate <= 3; ++gate)
            tally.gate(gate, false, why.toStdString());
        tally.finish(suite);
        return 1;
    };
    if (!qobject_cast<QApplication *>(QCoreApplication::instance()))
        return failFrom(1, QStringLiteral("QApplication is unavailable"));

    auto fixture = std::make_unique<Fixture>();
    QString detail;
    if (!fixture->build(kFrames,
                        {VideoEffect::createBlur(5.0), VideoEffect::createGaussianBlur(6.0)},
                        &detail))
        return failFrom(1, detail);

    DepthGuard guard;
    RenderQueue::setExportPipelineQueueDepthForTest(4);

    auto queue = std::make_unique<RenderQueue>();
    const RenderJob job = makeJob(*fixture, QStringLiteral("cancelled.mp4"), false);

    int percent = 0;
    bool completed = false;
    bool reportedSuccess = false;
    int legacyCompleted = 0;
    QEventLoop loop;
    QTimer timeout;
    timeout.setSingleShot(true);
    QObject::connect(&timeout, &QTimer::timeout, &loop, &QEventLoop::quit);
    QObject::connect(queue.get(), &RenderQueue::jobProgressUuid, &loop,
                     [&](const QString &uuid, int value) {
        if (uuid != job.uuid)
            return;
        percent = qMax(percent, value);
        if (value >= 5)
            loop.quit();
    });
    QObject::connect(queue.get(), &RenderQueue::jobCompletedUuid, &loop,
                     [&](const QString &uuid, bool success, const QString &) {
        if (uuid != job.uuid)
            return;
        completed = true;
        reportedSuccess = reportedSuccess || success;
        loop.quit();
    });
    QObject::connect(queue.get(), &RenderQueue::jobCompleted, &loop,
                     [&](int) { ++legacyCompleted; });

    // ハング時は queue / fixture を leak する (走行中の QThread 破棄は abort する)。
    auto abandon = [&](int fromGate, const QString &why) {
        QObject::disconnect(queue.get(), nullptr, &loop, nullptr);
        queue.release();
        fixture->dir.setAutoRemove(false);
        fixture.release();
        return failFrom(fromGate, why);
    };

    queue->addJob(job);
    queue->start();
    if (!completed && percent < 5) {
        timeout.start(kExportTimeoutMs);
        loop.exec();
        timeout.stop();
    }

    bool found = false;
    const bool midFlight = !completed && percent >= 5 && percent < 100
        && statusOf(*queue, job.uuid, &found) == RenderJobStatus::Rendering && found;
    if (!midFlight && !completed && percent < 5)
        return abandon(1, QStringLiteral("export never reached 5% (percent=%1)").arg(percent));

    // G1: cancel から完了通知 (ワーカー join 後に発火) までを計測。
    QElapsedTimer elapsed;
    elapsed.start();
    queue->cancelCurrent();
    if (!completed) {
        timeout.start(kCancelHangMs);
        while (!completed && timeout.isActive())
            loop.exec();  // 滞留した progress による quit を読み飛ばす
        timeout.stop();
    }
    const qint64 cancelMs = elapsed.elapsed();
    if (!completed)
        return abandon(1, QStringLiteral("cancel did not finish within %1 ms").arg(kCancelHangMs));
    tally.gate(1, midFlight && cancelMs <= kCancelBudgetMs,
               QStringLiteral("midFlight=%1 percent=%2 cancelMs=%3")
                   .arg(midFlight).arg(percent).arg(cancelMs).toStdString());

    // 遅れて届く完了シグナルも拾う。
    QEventLoop settle;
    QTimer::singleShot(300, &settle, &QEventLoop::quit);
    settle.exec();

    // G2: Completed にならないこと。パイプライン経路 (depth=4) の途中キャンセル後は、
    // 部分的・破損した出力ファイルが一切残らないこと。
    const RenderJobStatus status = statusOf(*queue, job.uuid, &found);
    const bool cancelledStatus = found
        && (status == RenderJobStatus::Cancelled || status == RenderJobStatus::Failed);
    const bool outputExists = QFileInfo::exists(job.outputPath);
    const qint64 leftoverBytes = outputExists ? QFileInfo(job.outputPath).size() : 0;
    tally.gate(2, cancelledStatus && !reportedSuccess && legacyCompleted == 0
                      && !outputExists,
               QStringLiteral("status=%1 success=%2 legacyCompleted=%3 outputExists=%4 "
                              "leftoverBytes=%5")
                   .arg(static_cast<int>(status)).arg(reportedSuccess).arg(legacyCompleted)
                   .arg(outputExists).arg(leftoverBytes).toStdString());

    // G3: 同じ queue で直後に 1 秒分を書き出す。
    const bool idle = !queue->isRunning();
    RenderJob next = makeJob(*fixture, QStringLiteral("after-cancel.mp4"), false);
    next.startUs = 0;
    next.endUs = 1'000'000;
    const RunResult run = runJob(*queue, next);
    if (!run.finished)
        return abandon(3, QStringLiteral("follow-up export stuck (idleBefore=%1)").arg(idle));
    const Decoded decoded = decodeVideo(next.outputPath);
    const bool nextCompleted = statusOf(*queue, next.uuid, &found) == RenderJobStatus::Completed
        && found;
    tally.gate(3, idle && run.success && nextCompleted && decoded.opened
                      && decoded.frames() == kFps && decoded.ptsMonotonic,
               QStringLiteral("idleBefore=%1 success=%2 completed=%3 frames=%4 monotonic=%5 error=%6")
                   .arg(idle).arg(run.success).arg(nextCompleted).arg(decoded.frames())
                   .arg(decoded.ptsMonotonic).arg(run.error).toStdString());

    QObject::disconnect(queue.get(), nullptr, &loop, nullptr);
    queue.reset();  // Timeline より先に queue を破棄する
    return tally.finish(suite) == 0 ? 0 : 1;
}
