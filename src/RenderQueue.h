#pragma once

#include <atomic>
#include <functional>
#include <optional>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QVector>
#include <QDateTime>
#include <QJsonObject>
#include <QMutex>

#include "SubtitleTrackRenderer.h"
#include "libavcore/Encode.h"
#include "AcesColor.h"  // AC: ACES カラーマネジメント パイプライン (production export 配線)

class QThread;
class QProcess;
class Timeline;

enum class RenderJobStatus {
    Pending,
    Rendering,
    Completed,
    Failed,
    Cancelled
};

// Flat-field RenderJob — Premiere Media Encoder / Resolve Deliver style.
// `uuid` is a stable QString id for the spec API (RenderQueueDialog uses it);
// the legacy `id` int field is preserved so existing MainWindow code keeps
// compiling unchanged.
struct RenderJob {
    int id = 0;                  // legacy int id (preserved for MainWindow)
    QString uuid;                // spec API id (QString)
    QString name;
    QString projectFilePath;
    QString outputPath;

    // Preset description + flat encoder params (Render Queue dialog uses these).
    QString preset;              // e.g. "1080p H.264 / 50 Mbps"
    int width = 1920;
    int height = 1080;
    QString codec = "h264";      // "h264" | "hevc" | "av1" | "prores"
    int bitrateBps = 50000000;
    qint64 startUs = 0;          // timeline range start
    qint64 endUs = 0;            // timeline range end (0 = whole timeline)
    int passes = 1;              // 1 or 2 (2-pass VBR)

    // Live state.
    RenderJobStatus status = RenderJobStatus::Pending;  // legacy enum (MainWindow reads this)
    int progressPercent = 0;
    QString error;

    // Legacy fields (still populated for backwards compatibility).
    QJsonObject exportConfig;
    double loudnessGainDb = 0.0;
    // ACES pipeline this job renders with. Unset: addJob copies the queue's
    // setAcesPipeline value, so a later setAcesPipeline does not reach queued jobs.
    std::optional<aces::AcesPipeline> acesPipeline;
    QString dolbyVisionXml;
    int progress = 0;
    QDateTime startTime;
    QDateTime endTime;
    QString errorMessage;

    // S8 (NLE-parity): additive, NON-persisted in-memory render seam. When a
    // caller already holds a live edit-graph Timeline (the parity selftest, or
    // any in-process exporter), it can point this at it so RenderQueue renders
    // THAT timeline through tlrender::renderFrameAt directly. Mirrors the exact
    // additive pattern ClipInfo::lutFilePath / ClipInfo::maskSystem use
    // (Timeline.h:108-138): saveQueue/loadQueue and the JSON round-trip never
    // touch it. When null (every production / dialog caller — RenderQueueDialog
    // leaves it unset), RenderQueue loads `projectFilePath` into a Timeline via
    // the genuine ProjectFile::load + Timeline::restoreFromProject path. NOT
    // owned by RenderJob; the caller guarantees the pointee outlives the job.
    Timeline *timeline = nullptr;

    // Convenience accessor — returns the spec's lowercase status string.
    QString statusString() const {
        switch (status) {
        case RenderJobStatus::Pending:   return QStringLiteral("pending");
        case RenderJobStatus::Rendering: return QStringLiteral("running");
        case RenderJobStatus::Completed: return QStringLiteral("completed");
        case RenderJobStatus::Failed:    return QStringLiteral("failed");
        case RenderJobStatus::Cancelled: return QStringLiteral("cancelled");
        }
        return QStringLiteral("pending");
    }
};

// Built-in preset descriptor — RenderQueueDialog populates the catalogue
// from RenderQueue::availablePresets().
struct RenderPreset {
    QString name;
    int width;
    int height;
    QString codec;       // "h264" | "hevc" | "av1" | "prores"
    int bitrateBps;
    QString container;   // "mp4" | "mov" | "mkv" | "webm"
};

class RenderQueue : public QObject
{
    Q_OBJECT

public:
    explicit RenderQueue(QObject *parent = nullptr);
    ~RenderQueue();

    // Convert persisted exportConfig hardware selection into libavcore::EncodeRequest.
    static void applyHardwareEncodingConfig(
        const QJsonObject &config,
        libavcore::EncodeRequest &request);

    // Spec API — preferred for new code (uuid-keyed).
    void addJob(const RenderJob &job);
    void removeJob(const QString &uuid);
    // Cancels only this job: a pending one is removed, the running one is cancelled,
    // anything else (unknown / finished uuid) is left alone. The queue keeps running.
    void cancelJob(const QString &uuid);
    void clear();
    QVector<RenderJob> jobs() const { return m_jobs; }
    bool isRunning() const { return m_running; }
    void start();   // process pending jobs sequentially
    void stop();    // cancel current and stop queue

    // AC: production export 経路 (RenderQueue→tlrender::renderFrameAt) に適用する
    // ACES カラーマネジメント パイプラインを設定する。MainWindow の SSOT
    // m_acesPipeline を start() 前に push する想定 (UI スレッドから呼ばれる)。
    // enabled=false (既定) のときレンダーワーカーは一切適用せずビット同一。
    // 以後 addJob されるジョブの既定値になる (投入済みのジョブは addJob 時の値を保つ)。
    void setAcesPipeline(const aces::AcesPipeline &p);
    void setLoudnessGainDb(double gainDb);

    static void appendSubtitleTrack(QJsonObject &config,
        const QVector<SubtitleSegment> &segments, const SubtitleStyle &style,
        const QObject *rendererOwner);
    static std::vector<libavcore::SubtitleCue> subtitleCues(
        const QJsonObject &config, qint64 startUs, qint64 durationUs);
    static void paintSubtitles(QImage &frame, const QJsonObject &config, qint64 timeUs);

    static QString alphaExportError(const QJsonObject &config);
    static void resetBlackCompositeCountForTest();
    static int blackCompositeCountForTest();

    // Bounded render-to-encode pipeline queue depth:
    // <= 1 disables pipelining (pure serial render+encode); >= 2 enables bounded async encode queue (default 4).
    static void setExportPipelineQueueDepthForTest(int depth);
    static int exportPipelineQueueDepthForTest();

    static QStringList buildLoudnessAudioFilterArgs(double gainDb);
    // Called before submission by MainWindow; OFF does not access the file.
    static QString measureAutoLoudness(QJsonObject &config, const QString &mixPath);
    static void resetAutoLoudnessMeasurementCountForTest();
    static int autoLoudnessMeasurementCountForTest();

    // RenderJob::projectFilePath は音声 mux 元 (メディア or 事前ミックス) を兼ねる。
    // プロジェクト JSON (.veditor / .vsep / .json) を音声ソースとして開かないための判定。
    static bool isProjectFilePath(const QString &path);

    // Export temporaries (audio-mix intermediates) live in exportConfig["tempFiles"]
    // (string array). Creators only append; the queue consumes them once per job end
    // (jobCompletedUuid: success / failure / cancel / rejection) or job removal.
    static void addTempFile(QJsonObject &config, const QString &path);
    // Points job.projectFilePath at an audio intermediate (a temp file). The previous
    // path is kept once in exportConfig["sourceProjectFilePath"] so saveQueue can
    // persist it instead of the temp path. Every such replacement goes through here.
    static void setIntermediateProjectFile(RenderJob &job, const QString &path);
    // Consumes job->exportConfig["tempFiles"] and deletes them (see the private notes
    // below); public so a caller that abandons a prepared job before addJob can clean up.
    void removeTempFiles(RenderJob *job);

    static QVector<RenderPreset> availablePresets();
    static RenderJob jobFromPreset(const RenderPreset &preset,
                                   const QString &outputPath,
                                   qint64 startUs = 0,
                                   qint64 endUs = 0);

    // Legacy API — kept so existing callers compile unchanged.
    int addJob(const QString &name, const QString &projectFilePath,
               const QString &outputPath, const QJsonObject &exportConfig);
    void removeJob(int id);
    void clearCompleted();
    void clearAll();

    void startQueue();
    void pauseQueue();
    void resumeQueue();
    void cancelCurrent();

    const RenderJob *currentJob() const;
    int pendingCount() const;
    int completedCount() const;

    void moveJobUp(int id);
    void moveJobDown(int id);
    void moveJobUpUuid(const QString &uuid);
    void moveJobDownUuid(const QString &uuid);

    int totalEstimatedTime() const;

    bool saveQueue(const QString &filePath) const;
    bool loadQueue(const QString &filePath);

signals:
    // Spec signals (QString uuid keyed).
    void jobsChanged();
    void jobProgressUuid(QString uuid, int percent);
    void jobCompletedUuid(QString uuid, bool success, QString error);
    void allCompleted();

    // Legacy signals (still emitted alongside the spec signals).
    void jobStarted(int id);
    void jobProgress(int id, int percent);
    void jobCompleted(int id);
    void jobFailed(int id, const QString &error);
    void queueFinished();
    void queueProgress(int overallPercent);

private:
    void startNextJob();
    // S8/US-MF-5: the SSOT render-pipe. Renders every output frame of `job`
    // through tlrender::renderFrameAt and feeds flattened RGB24 frames into
    // libavcore::FrameEncoder in-process. Runs on a worker QThread so the
    // queue stays responsive; emits jobProgress per frame and finishes via
    // finishCurrentJob().
    //
    // US-MF-6 / US-B3-7: startRenderPipe is a 3-way dispatcher.
    //   1) 8-bit jobs (H.264 / H.265 / ProRes / AV1) → in-process
    //      libavcore::FrameEncoder path (unchanged from US-MF-5).
    //   2) 10-bit HDR (HDR10 / HLG) AND the loaded avcodec DLL exposes a
    //      10-bit HEVC encoder (libavcore::tenBitHevcEncoderAvailable
    //      returns true) → in-process FrameEncoder path with
    //      videoCodecName overridden to libavcore::firstTenBitHevcEncoder()
    //      and isHdr10/isHlg + hdrMaster* populated. FrameEncoder writes
    //      a genuine 10-bit HEVC yuv420p10le stream with BT.2020/PQ|HLG
    //      colour signalling.
    //   3) 10-bit HDR but the DLL has no 10-bit HEVC encoder (the bundled
    //      avcodec-62.dll: libx264/libx265 absent, h264_mf/hevc_mf 8-bit
    //      only) → startRenderPipeSubprocess fallback (ffmpeg.exe QProcess
    //      encode, rawvideo rgb24 stdin → libx265 yuv420p10le + the genuine
    //      BT.2020/PQ|HLG HDR metadata). Drop-in replacing the bundled DLL
    //      with a libx265-enabled build flips HDR jobs to the in-process
    //      path automatically — no recompile needed.
    void startRenderPipe(int jobIndex);
    void startSequenceExport(int jobIndex);
    // US-MF-6 / US-B3-7: ffmpeg.exe subprocess encode for 10-bit HDR
    // (HDR10 / HLG) jobs — reached only when no 10-bit HEVC encoder is
    // available in the loaded avcodec DLL. A worker QThread renders every
    // frame via tlrender::renderFrameAt and streams flattened rgb24 to
    // ffmpeg's stdin; ffmpeg encodes libx265 main10 yuv420p10le with the
    // HDR10/HLG colour signalling + master-display / MaxCLL params (sourced
    // from libavcore::hdr10MasterDisplayString — the SSOT shared with the
    // in-process FrameEncoder), muxing the source audio. Finishes via
    // finishCurrentJob().
    void startRenderPipeSubprocess(int jobIndex);
    void finishCurrentJob(bool success, const QString &errorMsg);
    int findJobIndex(int id) const;
    int findJobIndexByUuid(const QString &uuid) const;
    static QString mapCodecToEncoderName(const QString &codec);
    static QString defaultContainerFor(const QString &codec);
    // US-MF-6 / US-B3-7: locate the ffmpeg.exe binary for the HDR subprocess
    // fallback branch. PATH first, then app dir, %LOCALAPPDATA%\Microsoft\
    // WinGet\Links, C:\ffmpeg\bin, and the macOS/Linux install dirs.
    static QString findFFmpegBinary();
    // Resolve the Timeline a job renders: the in-memory job.timeline seam if
    // set, otherwise ProjectFile::load(projectFilePath) -> a freshly built
    // Timeline via Timeline::restoreFromProject. `*ownedOut` receives a
    // heap Timeline the caller must delete (only when loaded from file);
    // null when job.timeline was used.
    static Timeline *resolveTimeline(const RenderJob &job, Timeline **ownedOut);
    friend int runProjectPersistSelftest();

    QVector<RenderJob> m_jobs;
    int m_nextId = 1;
    int m_currentJobIndex = -1;
    bool m_running = false;
    bool m_paused = false;

    // The render worker owns the optional pipeline for the duration of one job.
    QThread *m_renderThread = nullptr;
    std::atomic<bool> m_cancelRequested{false};
    struct ExportPipeline;
    QMutex m_pipelineMutex;
    ExportPipeline *m_pipeline = nullptr;
    void requestRenderCancellation();

    // US-MF-6: ffmpeg.exe subprocess handle for the 10-bit HDR (HDR10/HLG)
    // render branch. Only the HDR subprocess path sets this; the in-process
    // FrameEncoder path leaves it null. m_processMutex guards it so
    // cancelCurrent() / ~RenderQueue() can kill the encoder from the queue
    // thread while the worker thread owns it.
    QMutex m_processMutex;
    QProcess *m_process = nullptr;

    // AC: production export 経路に適用する ACES パイプライン (SSOT は MainWindow
    // の m_acesPipeline)。setAcesPipeline は UI スレッドから start() 前に呼ばれ、
    // レンダーワーカーはフレームループ開始前に 1 度だけスナップショットを取る。
    // 設定とスナップショット取得を m_acesMutex で保護する (Exporter の前例に倣う)。
    mutable QMutex m_acesMutex;
    aces::AcesPipeline m_acesPipeline;

    double m_loudnessGainDb = 0.0;

    // removeTempFiles (public above) is the single temp-file cleanup: it moves
    // job->exportConfig["tempFiles"] (if job) into m_pendingTempFiles, clears the key so
    // a path is consumed once, then deletes every pending path. Paths whose delete fails
    // (still open by a worker) stay pending and are retried at the next call (any job
    // end, finishCurrentJob, destructor).
    // Every removal of a job from m_jobs goes through here (removeTempFiles first).
    void discardJob(int idx);
    QStringList m_pendingTempFiles;
};

// MainWindow export submission seam, shared by normal and batch/mobile export.
namespace loudnessauto {
QString prepareJob(RenderJob &job);
// GUI normal / mobile entry (call on the GUI thread): plans on the calling thread, runs the mix,
// measurement and silent track (executeMixPlan + measureAndConvert) on a worker that gets a value
// copy of the job with job.timeline cleared, then finishes on the GUI thread and calls
// done(prepared job, status). cancelled is polled from the worker before each ffmpeg run (a running
// ffmpeg is not stopped); once it returns true the remaining steps are skipped, the worker removes
// the job's temp files and done still runs: the caller drops the job. autoLoudness OFF calls done
// at once with the job untouched.
void prepareJobAsync(RenderJob job, std::function<void(RenderJob, QString)> done,
                     std::function<bool()> cancelled);
// Number of prepareJob / prepareJobAsync calls that ran with autoLoudness ON (selftest counter).
int prepareJobCallCountForTest();
// Selftest: makes one prepareJob step report failure (after it ran). None (default) = production.
enum class ForcedFailure { None, PcmMix, SilentMix, AacConvert };
void setForcedFailureForTest(ForcedFailure failure);
// Number of silent tracks prepareJob made for an empty audio playback sequence (selftest counter).
int silentMixCallCountForTest();
// True when the ordinary export needs no audio mix (RenderQueue muxes the V1 source audio as is).
bool timelineAudioMatchesPassthrough(Timeline *timeline);
}
