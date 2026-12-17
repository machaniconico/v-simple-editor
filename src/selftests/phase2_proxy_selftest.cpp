// Phase 2 Track B (P2-3〜P2-5) R3 独立受け入れテスト:
// 複数ジョブスケジューラ / ジョブ単位キャンセル / 再生中スロットル、
// atomic commit (.part-<jobId>) + index v2、Single Pass 音声 mux + AAC フォールバック。
//
// 実装より先に SPEC の契約から作成し、ロックする。Phase 2 の公開 API が揃うまで
// このファイルはコンパイルできないので、CMakeLists.txt への追加は実装と同時に行う。
//
// 呼び出し形の前提 (ProxyTranscoder.h):
//   ProxyTranscodeResult ProxyTranscoder::transcode(const ProxyTranscodeJob &,
//                                                   const ProxyTranscodeOptions &);
//   job.progressCallback は従来どおり呼び出しスレッドで呼ばれる。
//
// 各 selftest は --selftest=<name> で 1 プロセス 1 本ずつ実行する。proxy-atomic-commit
// の G3 は、プロセス内で最初の ProxyManager::instance() が index を読むことを使う。

#include "SelftestRegistry.h"

#include "../ProxyManager.h"
#include "../ProxyTranscoder.h"
#include "../libavcore/Decode.h"
#include "../libavcore/Encode.h"

#include <QByteArray>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QEvent>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QImage>
#include <QJsonDocument>
#include <QObject>
#include <QSettings>
#include <QStandardPaths>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
#include <QThread>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <optional>
#include <string>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/avutil.h>
#include <libavutil/channel_layout.h>
#include <libavutil/frame.h>
}

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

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

#ifdef Q_OS_WIN
constexpr Qt::CaseSensitivity kPathCase = Qt::CaseInsensitive;
#else
constexpr Qt::CaseSensitivity kPathCase = Qt::CaseSensitive;
#endif

// --- fixtures ----------------------------------------------------------------

constexpr int kFps = 30;
constexpr int kSampleRate = 48000;
constexpr int kChannels = 2;
constexpr int kSamplesPerVideoFrame = kSampleRate / kFps;

// 動くグラデーション + 擬似ノイズ (エンコードが自明にならない内容)。
QImage clipFrame(int width, int height, int index)
{
    QImage image(width, height, QImage::Format_RGB888);
    std::uint32_t state = 0x12345u + static_cast<std::uint32_t>(index);
    for (int y = 0; y < height; ++y) {
        uchar *line = image.scanLine(y);
        for (int x = 0; x < width; ++x) {
            state = state * 1664525u + 1013904223u;
            line[3 * x + 0] = static_cast<uchar>((x + index * 7) & 255);
            line[3 * x + 1] = static_cast<uchar>((y + index * 3) & 255);
            line[3 * x + 2] = static_cast<uchar>((state >> 26) + 96u);
        }
    }
    return image;
}

// 440Hz の正弦波 (FLTP stereo)。native AAC encoder の入力形式。
bool pushSine(libavcore::FrameEncoder &encoder, std::int64_t firstSample, int samples)
{
    AVFrame *frame = av_frame_alloc();
    if (!frame)
        return false;
    frame->nb_samples = samples;
    frame->format = AV_SAMPLE_FMT_FLTP;
    frame->sample_rate = kSampleRate;
    av_channel_layout_default(&frame->ch_layout, kChannels);
    bool ok = av_frame_get_buffer(frame, 0) >= 0;
    if (ok) {
        constexpr double kTwoPi = 6.283185307179586;
        for (int channel = 0; channel < kChannels; ++channel) {
            float *data = reinterpret_cast<float *>(frame->extended_data[channel]);
            for (int i = 0; i < samples; ++i) {
                data[i] = static_cast<float>(
                    0.25 * std::sin(kTwoPi * 440.0 * (firstSample + i) / kSampleRate));
            }
        }
        ok = encoder.pushAudioFrame(frame, firstSample);
    }
    av_frame_free(&frame);
    return ok;
}

bool writeClip(const QString &path, int width, int height, int frames, bool withAac,
               QString *detail)
{
    libavcore::EncodeRequest request;
    request.width = width;
    request.height = height;
    request.fps = kFps;
    request.fpsNum = kFps;
    request.fpsDen = 1;
    request.videoBitrateBits = 4'000'000;
    request.outputPath = path.toUtf8().constData();
    request.videoCodecName = inProcessH264FallbackEncoderName().toUtf8().constData();
    if (withAac) {
        request.audioEncode = true;
        request.audioSampleRate = kSampleRate;
        request.audioChannels = kChannels;
        request.audioBitrateBits = 128000;
    }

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
    for (int i = 0; i < frames; ++i) {
        if (!encoder.pushFrame(clipFrame(width, height, i), i)
            || (withAac
                && !pushSine(encoder, static_cast<std::int64_t>(i) * kSamplesPerVideoFrame,
                             kSamplesPerVideoFrame))) {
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

// videoOnly の H.264 packet をそのまま写し、pcm_s16le stereo を足した MKV を作る。
bool writePcmClip(const QString &videoOnly, const QString &target, int audioSamples,
                  QString *detail)
{
    AVFormatContext *in = nullptr;
    AVFormatContext *out = nullptr;
    AVPacket *packet = av_packet_alloc();
    auto cleanup = [&]() {
        av_packet_free(&packet);
        if (in)
            avformat_close_input(&in);
        if (out) {
            if (out->pb)
                avio_closep(&out->pb);
            avformat_free_context(out);
            out = nullptr;
        }
    };
    auto fail = [&](const char *what) {
        *detail = QStringLiteral("pcm fixture: %1").arg(QLatin1String(what));
        cleanup();
        return false;
    };

    const QByteArray source = videoOnly.toUtf8();
    const QByteArray destination = target.toUtf8();
    if (!packet
        || avformat_open_input(&in, source.constData(), nullptr, nullptr) < 0
        || avformat_find_stream_info(in, nullptr) < 0)
        return fail("input open failed");
    const int videoIndex = av_find_best_stream(in, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    if (videoIndex < 0)
        return fail("no video stream");
    if (avformat_alloc_output_context2(&out, nullptr, "matroska", destination.constData()) < 0
        || !out)
        return fail("output alloc failed");

    AVStream *video = avformat_new_stream(out, nullptr);
    AVStream *audio = avformat_new_stream(out, nullptr);
    if (!video || !audio
        || avcodec_parameters_copy(video->codecpar, in->streams[videoIndex]->codecpar) < 0)
        return fail("stream setup failed");
    video->codecpar->codec_tag = 0;
    video->time_base = in->streams[videoIndex]->time_base;
    audio->codecpar->codec_type = AVMEDIA_TYPE_AUDIO;
    audio->codecpar->codec_id = AV_CODEC_ID_PCM_S16LE;
    audio->codecpar->format = AV_SAMPLE_FMT_S16;
    audio->codecpar->sample_rate = kSampleRate;
    av_channel_layout_default(&audio->codecpar->ch_layout, kChannels);
    audio->codecpar->bits_per_coded_sample = 16;
    audio->codecpar->block_align = kChannels * 2;
    audio->time_base = AVRational{1, kSampleRate};

    if (avio_open(&out->pb, destination.constData(), AVIO_FLAG_WRITE) < 0
        || avformat_write_header(out, nullptr) < 0)
        return fail("header write failed");

    while (av_read_frame(in, packet) >= 0) {
        if (packet->stream_index != videoIndex) {
            av_packet_unref(packet);
            continue;
        }
        av_packet_rescale_ts(packet, in->streams[videoIndex]->time_base, video->time_base);
        packet->stream_index = video->index;
        packet->pos = -1;
        if (av_interleaved_write_frame(out, packet) < 0)
            return fail("video write failed");
    }

    constexpr int kChunk = 1024;
    for (int offset = 0; offset < audioSamples; offset += kChunk) {
        const int samples = std::min(kChunk, audioSamples - offset);
        if (av_new_packet(packet, samples * kChannels * 2) < 0)
            return fail("packet alloc failed");
        for (int i = 0; i < samples; ++i) {
            // 約 440Hz の三角波。little-endian で書く。
            const int phase = (offset + i) % 109;
            const std::int16_t value =
                static_cast<std::int16_t>((phase < 55 ? phase : 109 - phase) * 300 - 8100);
            const std::uint16_t raw = static_cast<std::uint16_t>(value);
            for (int channel = 0; channel < kChannels; ++channel) {
                const int at = (i * kChannels + channel) * 2;
                packet->data[at] = static_cast<std::uint8_t>(raw & 0xff);
                packet->data[at + 1] = static_cast<std::uint8_t>(raw >> 8);
            }
        }
        packet->stream_index = audio->index;
        packet->pts = packet->dts =
            av_rescale_q(offset, AVRational{1, kSampleRate}, audio->time_base);
        packet->duration =
            av_rescale_q(samples, AVRational{1, kSampleRate}, audio->time_base);
        packet->flags |= AV_PKT_FLAG_KEY;
        if (av_interleaved_write_frame(out, packet) < 0)
            return fail("audio write failed");
    }

    if (av_write_trailer(out) < 0)
        return fail("trailer write failed");
    cleanup();
    return true;
}

// --- probes ------------------------------------------------------------------

struct StreamProbe {
    bool opened = false;
    AVCodecID videoCodec = AV_CODEC_ID_NONE;
    AVCodecID audioCodec = AV_CODEC_ID_NONE;
    double videoStartSec = 0.0;
    double audioStartSec = 0.0;
    bool startsKnown = false;
};

StreamProbe probeStreams(const QString &path)
{
    StreamProbe probe;
    AVFormatContext *format = nullptr;
    if (avformat_open_input(&format, path.toUtf8().constData(), nullptr, nullptr) < 0)
        return probe;
    if (avformat_find_stream_info(format, nullptr) >= 0) {
        probe.opened = true;
        bool videoStart = false;
        bool audioStart = false;
        for (unsigned int i = 0; i < format->nb_streams; ++i) {
            const AVStream *stream = format->streams[i];
            const bool hasStart = stream->start_time != AV_NOPTS_VALUE;
            const double start =
                hasStart ? stream->start_time * av_q2d(stream->time_base) : 0.0;
            if (stream->codecpar->codec_type == AVMEDIA_TYPE_VIDEO
                && probe.videoCodec == AV_CODEC_ID_NONE) {
                probe.videoCodec = stream->codecpar->codec_id;
                probe.videoStartSec = start;
                videoStart = hasStart;
            } else if (stream->codecpar->codec_type == AVMEDIA_TYPE_AUDIO
                       && probe.audioCodec == AV_CODEC_ID_NONE) {
                probe.audioCodec = stream->codecpar->codec_id;
                probe.audioStartSec = start;
                audioStart = hasStart;
            }
        }
        probe.startsKnown = videoStart && audioStart;
    }
    avformat_close_input(&format);
    return probe;
}

int decodedVideoFrames(const QString &path)
{
    libavcore::MediaDecoder decoder;
    if (decoder.open(path.toUtf8().constData(), false))
        return 0;
    int frames = 0;
    while (decoder.nextVideoFrame())
        ++frames;
    return frames;
}

double decodedAudioSeconds(const QString &path)
{
    libavcore::MediaDecoder decoder;
    if (decoder.open(path.toUtf8().constData(), true) || !decoder.hasAudio())
        return 0.0;
    const int sampleRate = decoder.audioProps().sampleRate;
    std::int64_t samples = 0;
    while (AVFrame *frame = decoder.nextAudioFrame())
        samples += frame->nb_samples;
    return sampleRate > 0 ? static_cast<double>(samples) / sampleRate : 0.0;
}

// dir 配下の一時ファイル (名前に ".part" を含むもの)。
QStringList partFiles(const QString &dir)
{
    QStringList found;
    QDirIterator it(dir, QDir::Files | QDir::Hidden | QDir::System,
                    QDirIterator::Subdirectories);
    while (it.hasNext()) {
        it.next();
        if (it.fileName().contains(QStringLiteral(".part"), Qt::CaseInsensitive))
            found << it.fileName();
    }
    return found;
}

QStringList allFiles(const QString &dir)
{
    return QDir(dir).entryList(QDir::Files | QDir::Hidden | QDir::System);
}

QByteArray fileSha256(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return QByteArray();
    return QCryptographicHash::hash(file.readAll(), QCryptographicHash::Sha256);
}

bool writeBytes(const QString &path, const QByteArray &bytes)
{
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size();
}

// --- transcoder --------------------------------------------------------------

ProxyTranscodeJob makeJob(const QString &source, const QString &target, qint64 durationUs)
{
    ProxyTranscodeJob job;
    job.originalPath = source;
    job.proxyPath = target;
    job.durationUs = durationUs;
    return job;
}

ProxyTranscodeOptions makeOptions()
{
    ProxyTranscodeOptions options;
    options.cancelToken = std::make_shared<std::atomic_bool>(false);
    options.atomicCommit = true;
    options.singlePassAudio = true;
    return options;
}

struct MidCancel {
    ProxyTranscodeResult result;
    bool triggered = false;
    double latencyMs = -1.0;
};

// 進捗が 10% に達した時点で cancelToken を立て、戻るまでの時間を測る。
MidCancel transcodeWithMidCancel(ProxyTranscodeJob job)
{
    using Clock = std::chrono::steady_clock;
    MidCancel run;
    const ProxyTranscodeOptions options = makeOptions();
    Clock::time_point cancelledAt;
    job.progressCallback = [&](int percent) {
        if (run.triggered || percent < 10)
            return;
        run.triggered = true;
        cancelledAt = Clock::now();
        options.cancelToken->store(true);
    };
    run.result = ProxyTranscoder::transcode(job, options);
    if (run.triggered) {
        run.latencyMs =
            std::chrono::duration<double, std::milli>(Clock::now() - cancelledAt).count();
    }
    return run;
}

// --- ProxyManager isolation --------------------------------------------------

// 利用者の QSettings を隔離する (phase1_proxy_selftest.cpp と同じ方式)。
//  - Windows: このプロセスの HKCU を作業用キーへ差し替える。
//  - Unix: NativeFormat の保存先を一時ディレクトリへ移す。
// 隔離を確認できなければ ok() は false。その場合は ProxyManager にも QSettings の
// 書き込みにも触れないこと。
class SettingsSandbox {
public:
    SettingsSandbox()
    {
#ifdef Q_OS_WIN
        const QString localData =
            QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
        const DWORD mark = static_cast<DWORD>(QCoreApplication::applicationPid());
        m_keyPath = QStringLiteral("Software\\VSimpleEditorSelftest\\%1")
                        .arg(mark).toStdWString();
        RegDeleteTreeW(HKEY_CURRENT_USER, m_keyPath.c_str()); // 同じ pid の残骸
        if (RegCreateKeyExW(HKEY_CURRENT_USER, m_keyPath.c_str(), 0, nullptr,
                            REG_OPTION_NON_VOLATILE, KEY_ALL_ACCESS, nullptr,
                            &m_key, nullptr) != ERROR_SUCCESS)
            return;
        if (RegSetKeyValueW(m_key, L"Software\\VSimpleEditor\\Preferences",
                            L"selftestSandbox", REG_DWORD, &mark, sizeof(mark))
                != ERROR_SUCCESS)
            return;
        if (RegOverridePredefKey(HKEY_CURRENT_USER, m_key) != ERROR_SUCCESS)
            return;
        m_overridden = true;
        // 作業用キーに直接置いた印が QSettings から読めることを確かめる。
        // AppLocalDataLocation の解決が変わる場合も中止する。
        const QSettings probe(QStringLiteral("VSimpleEditor"), QStringLiteral("Preferences"));
        m_ok = probe.value(QStringLiteral("selftestSandbox")).toUInt() == mark
            && QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)
                   == localData;
#else
        // fileName() は <base>/VSimpleEditor/Preferences.conf。
        m_previousBase = QFileInfo(QFileInfo(prefsFileName()).path()).path();
        if (!m_dir.isValid())
            return;
        QSettings::setPath(QSettings::NativeFormat, QSettings::UserScope, m_dir.path());
        // setPath() が効かない環境 (macOS) はここで false になる。
        m_ok = prefsFileName().startsWith(m_dir.path());
#endif
    }

    ~SettingsSandbox()
    {
#ifdef Q_OS_WIN
        if (m_overridden)
            RegOverridePredefKey(HKEY_CURRENT_USER, nullptr);
        if (m_key) {
            RegCloseKey(m_key);
            RegDeleteTreeW(HKEY_CURRENT_USER, m_keyPath.c_str());
            RegDeleteKeyW(HKEY_CURRENT_USER, m_keyPath.c_str());
            // 他の pid の作業用キーが無ければ親も消える。
            RegDeleteKeyW(HKEY_CURRENT_USER, L"Software\\VSimpleEditorSelftest");
        }
#else
        QSettings::setPath(QSettings::NativeFormat, QSettings::UserScope, m_previousBase);
#endif
    }

    SettingsSandbox(const SettingsSandbox &) = delete;
    SettingsSandbox &operator=(const SettingsSandbox &) = delete;

    bool ok() const { return m_ok; }

private:
    bool m_ok = false;
#ifdef Q_OS_WIN
    std::wstring m_keyPath;
    HKEY m_key = nullptr;
    bool m_overridden = false;
#else
    static QString prefsFileName()
    {
        return QSettings(QStringLiteral("VSimpleEditor"), QStringLiteral("Preferences"))
            .fileName();
    }

    QTemporaryDir m_dir;
    QString m_previousBase;
#endif
};

class ScopedTestMode {
public:
    ScopedTestMode()
        : m_previous(QStandardPaths::isTestModeEnabled())
    {
        QStandardPaths::setTestModeEnabled(true);
    }
    ~ScopedTestMode() { QStandardPaths::setTestModeEnabled(m_previous); }

    ScopedTestMode(const ScopedTestMode &) = delete;
    ScopedTestMode &operator=(const ScopedTestMode &) = delete;

private:
    bool m_previous;
};

// SelftestRegistry は QApplication 構築前に呼ぶ。完了通知の配送に必要。
std::unique_ptr<QCoreApplication> ensureApplication()
{
    static int argc = 1;
    static char arg0[] = "v-simple-editor";
    static char *argv[] = {arg0, nullptr};
    if (QCoreApplication::instance())
        return nullptr;
    return std::make_unique<QCoreApplication>(argc, argv);
}

template <typename Predicate>
bool pumpUntil(Predicate done, int timeoutMs)
{
    QElapsedTimer timer;
    timer.start();
    for (;;) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        if (done())
            return true;
        if (timer.elapsed() >= timeoutMs)
            return false;
        QThread::msleep(2);
    }
}

void settle(int ms)
{
    pumpUntil([] { return false; }, ms);
}

// entries() のキーは ProxyManager 内部で正規化される (Windows では小文字化)。
ProxyEntry findEntry(const ProxyManager &pm, const QString &sourcePath)
{
    const QString wanted = QDir::cleanPath(sourcePath);
    for (auto it = pm.entries().cbegin(); it != pm.entries().cend(); ++it) {
        if (it.key().compare(wanted, kPathCase) == 0)
            return it.value();
    }
    return ProxyEntry();
}

int entryCount(const ProxyManager &pm, const QString &sourcePath)
{
    const QString wanted = QDir::cleanPath(sourcePath);
    int count = 0;
    for (auto it = pm.entries().cbegin(); it != pm.entries().cend(); ++it) {
        if (it.key().compare(wanted, kPathCase) == 0)
            ++count;
    }
    return count;
}

bool noneGenerating(const ProxyManager &pm, const QStringList &sources)
{
    for (const QString &source : sources) {
        if (pm.isGenerating(source))
            return false;
    }
    return true;
}

bool isReadyOnDisk(const ProxyManager &pm, const QString &source)
{
    const ProxyEntry entry = findEntry(pm, source);
    return entry.status == ProxyStatus::Ready && QFileInfo(entry.proxyPath).size() > 0;
}

int readyCount(const ProxyManager &pm, const QStringList &sources)
{
    int count = 0;
    for (const QString &source : sources) {
        if (isReadyOnDisk(pm, source))
            ++count;
    }
    return count;
}

// このプロセスで ManagerGuard が ProxyManager を構築済みか。
bool s_managerTouched = false;

// 本物の ProxyManager を使う間の global state を退避し、抜けるときに戻す。
// SettingsSandbox と ScopedTestMode の内側で使う。
class ManagerGuard {
public:
    ManagerGuard(const QStringList &sources, const QString &proxyDir)
        : m_sources(sources)
    {
        // instance() の初回構築が利用者の保存先に触れないよう先に設定する。
        ProxyManager::setProxyStorageDir(proxyDir);
        ProxyManager &pm = ProxyManager::instance();
        s_managerTouched = true;
        for (auto it = pm.entries().cbegin(); it != pm.entries().cend(); ++it) {
            if (it.value().status == ProxyStatus::Generating)
                m_busyOnEntry = true;
        }
        if (m_busyOnEntry)
            return;
        m_config = pm.config();
        m_preset = pm.qualityPreset();
        m_playback = pm.isPlaybackActive();
        ProxyConfig config;
        config.proxyWidth = 320;
        config.proxyHeight = 180;
        pm.setConfig(config);
        pm.setQualityPreset(QualityPreset::Low);
        pm.setPlaybackActive(false);
    }

    ~ManagerGuard()
    {
        ProxyManager &pm = ProxyManager::instance();
        if (!m_busyOnEntry) {
            for (const QString &source : m_sources) {
                if (pm.isGenerating(source))
                    pm.cancelJob(source);
            }
            pumpUntil([&] { return noneGenerating(pm, m_sources); }, 10'000);
            settle(200);
            QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
            for (const QString &source : m_sources)
                pm.deleteProxy(source);
            pm.setPlaybackActive(m_playback);
            pm.setMaxConcurrentJobsForTest(0);
            pm.resetMetricsForTest();
            pm.setConfig(m_config);
            pm.setQualityPreset(m_preset);
        }
        ProxyManager::setProxyStorageDir(QString());
    }

    bool busyOnEntry() const { return m_busyOnEntry; }

    ManagerGuard(const ManagerGuard &) = delete;
    ManagerGuard &operator=(const ManagerGuard &) = delete;

private:
    QStringList m_sources;
    bool m_busyOnEntry = false;
    bool m_playback = false;
    ProxyConfig m_config;
    QualityPreset m_preset = QualityPreset::Medium;
};

// ProxyManager のシグナルを clip 名ごとに数える。
struct QueueWatch {
    QObject context;
    QHash<QString, int> started;
    QHash<QString, int> finishedOk;
    QHash<QString, int> finishedFail;
    int allReady = 0;
    bool allReadyWhileGenerating = false;

    QueueWatch(ProxyManager &pm, const QStringList &sources)
    {
        QObject::connect(&pm, &ProxyManager::proxyStarted, &context,
                         [this](const QString &name) { ++started[name.toLower()]; });
        QObject::connect(&pm, &ProxyManager::proxyFinished, &context,
                         [this](const QString &name, bool ok) {
            ++(ok ? finishedOk : finishedFail)[name.toLower()];
        });
        QObject::connect(&pm, &ProxyManager::allProxiesReady, &context,
                         [this, &pm, sources]() {
            ++allReady;
            if (!noneGenerating(pm, sources))
                allReadyWhileGenerating = true;
        });
    }

    static QString key(const QString &source)
    {
        return QFileInfo(source).fileName().toLower();
    }

    bool drain(const ProxyManager &pm, const QStringList &sources, int timeoutMs)
    {
        return pumpUntil([&] { return allReady > 0 && noneGenerating(pm, sources); },
                         timeoutMs);
    }
};

void deleteProxies(ProxyManager &pm, const QStringList &sources)
{
    for (const QString &source : sources)
        pm.deleteProxy(source);
}

QString testIndexDir()
{
    return QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
}

} // namespace

int runProxyQueueConcurrencySelftest()
{
    constexpr int kClipCount = 6;
    constexpr int kClipFrames = 45; // 1.5 秒
    constexpr int kTimeoutMs = 90'000;

    Tally tally;
    const std::unique_ptr<QCoreApplication> localApp = ensureApplication();

    bool g1 = false;
    bool g2 = false;
    bool g3 = false;
    bool g4 = false;
    bool g5 = false;
    QString detail1;
    QString detail2;
    QString detail3;
    QString detail4;
    QString detail5;

    QTemporaryDir dir;
    std::optional<SettingsSandbox> sandbox; // guard より後に破棄される
    if (!dir.isValid()) {
        detail1 = QStringLiteral("temporary directory unavailable");
    } else if (sandbox.emplace(); !sandbox->ok()) {
        detail1 = QStringLiteral("QSettings isolation failed; ProxyManager not touched");
    } else {
        QStringList clips;
        bool fixtures = true;
        for (int i = 0; fixtures && i < kClipCount; ++i) {
            const QString path = dir.filePath(QStringLiteral("queue-%1.mp4").arg(i));
            fixtures = writeClip(path, 640, 360, kClipFrames, false, &detail1);
            clips << path;
        }

        if (fixtures) {
            const ScopedTestMode testMode;
            const QString proxies = dir.filePath(QStringLiteral("proxies"));
            const ManagerGuard guard(clips, proxies);
            ProxyManager &pm = ProxyManager::instance();
            if (guard.busyOnEntry()) {
                detail1 = QStringLiteral(
                    "ProxyManager already has an active job; refusing to clobber queue");
            } else {
                // G5: スレッド予算。
                const int budget = pm.effectiveThreadBudget();
                const int ideal = QThread::idealThreadCount();
                g5 = budget >= 1 && budget <= std::max(1, ideal)
                    && budget == std::max(1, ideal - 2);
                detail5 = QStringLiteral("budget=%1 idealThreadCount=%2").arg(budget).arg(ideal);

                // G1: 上限 2 で 6 本。
                {
                    pm.setMaxConcurrentJobsForTest(2);
                    pm.resetMetricsForTest();
                    QueueWatch watch(pm, clips);
                    pm.generateAllProxies(clips);
                    const bool drained = watch.drain(pm, clips, kTimeoutMs);
                    const int ready = readyCount(pm, clips);
                    const int peak = pm.peakConcurrentJobsForTest();
                    g1 = drained && !watch.allReadyWhileGenerating
                        && pm.maxConcurrentJobsForTest() == 2
                        && ready == kClipCount && peak >= 1 && peak <= 2;
                    detail1 = QStringLiteral(
                                  "drained=%1 earlyAllReady=%2 ready=%3/%4 peak=%5 limit=%6")
                                  .arg(int(drained))
                                  .arg(int(watch.allReadyWhileGenerating))
                                  .arg(ready).arg(kClipCount).arg(peak)
                                  .arg(pm.maxConcurrentJobsForTest());
                }

                // G2: 同じ clip を 3 回投入しても job は 1 本。
                {
                    deleteProxies(pm, clips);
                    settle(100);
                    pm.resetMetricsForTest();
                    const QString clip = clips.first();
                    const QStringList one{clip};
                    QueueWatch watch(pm, one);
                    pm.generateProxy(clip);
                    pm.generateProxy(clip);
                    pm.generateAllProxies(one);
                    const bool drained = watch.drain(pm, one, kTimeoutMs);
                    settle(500); // 遅れて始まる重複 job を拾う。
                    const QString key = QueueWatch::key(clip);
                    const int outputs = QDir(proxies)
                        .entryList({QStringLiteral("*.mp4")}, QDir::Files).size();
                    g2 = drained && watch.started.value(key) == 1
                        && watch.finishedOk.value(key) == 1
                        && watch.finishedFail.value(key) == 0
                        && entryCount(pm, clip) == 1 && isReadyOnDisk(pm, clip)
                        && outputs == 1 && partFiles(proxies).isEmpty();
                    detail2 = QStringLiteral(
                                  "drained=%1 started=%2 ok=%3 fail=%4 entries=%5 outputs=%6")
                                  .arg(int(drained))
                                  .arg(watch.started.value(key))
                                  .arg(watch.finishedOk.value(key))
                                  .arg(watch.finishedFail.value(key))
                                  .arg(entryCount(pm, clip)).arg(outputs);
                }

                // G3: A だけをキャンセルし、B は完走する。
                {
                    deleteProxies(pm, clips);
                    settle(100);
                    pm.setMaxConcurrentJobsForTest(2);
                    pm.resetMetricsForTest();
                    const QString clipA = clips.at(1);
                    const QString clipB = clips.at(2);
                    const QStringList pair{clipA, clipB};
                    QueueWatch watch(pm, pair);
                    pm.generateAllProxies(pair);
                    const QString proxyA = findEntry(pm, clipA).proxyPath;
                    pm.cancelJob(clipA);
                    const QString keyA = QueueWatch::key(clipA);
                    const QString keyB = QueueWatch::key(clipB);
                    const bool drained = pumpUntil([&] {
                        return watch.finishedOk.value(keyB) + watch.finishedFail.value(keyB) > 0
                            && noneGenerating(pm, pair);
                    }, kTimeoutMs);
                    pumpUntil([&] { return partFiles(proxies).isEmpty(); }, 3'000);
                    settle(500); // A の worker が後から出力しないことを確かめる。
                    const bool aReady = findEntry(pm, clipA).status == ProxyStatus::Ready;
                    const bool aFile = !proxyA.isEmpty() && QFile::exists(proxyA);
                    const QStringList parts = partFiles(proxies);
                    g3 = drained && isReadyOnDisk(pm, clipB)
                        && watch.finishedOk.value(keyB) == 1 && !proxyA.isEmpty()
                        && !aReady && !pm.hasProxy(clipA) && !aFile
                        && watch.finishedOk.value(keyA) == 0 && parts.isEmpty();
                    detail3 = QStringLiteral(
                                  "drained=%1 bReady=%2 aReady=%3 aFile=%4 parts=%5")
                                  .arg(int(drained))
                                  .arg(int(isReadyOnDisk(pm, clipB)))
                                  .arg(int(aReady)).arg(int(aFile))
                                  .arg(parts.isEmpty() ? QStringLiteral("none")
                                                       : parts.join(','));
                }

                // G4: 再生中は同時 1 本。上限 2 のままでスロットルを確かめる。
                {
                    deleteProxies(pm, clips);
                    settle(100);
                    pm.setMaxConcurrentJobsForTest(2);
                    pm.setPlaybackActive(true);
                    const bool active = pm.isPlaybackActive();
                    pm.resetMetricsForTest();
                    const QStringList three = clips.mid(3, 3);
                    QueueWatch watch(pm, three);
                    pm.generateAllProxies(three);
                    const bool drained = watch.drain(pm, three, kTimeoutMs);
                    const int peak = pm.peakConcurrentJobsForTest();
                    const int ready = readyCount(pm, three);
                    pm.setPlaybackActive(false);
                    g4 = active && !pm.isPlaybackActive() && drained && ready == 3 && peak == 1;
                    detail4 = QStringLiteral("active=%1 drained=%2 ready=%3/3 peak=%4")
                                  .arg(int(active)).arg(int(drained)).arg(ready).arg(peak);
                }
            }
        }
    }

    tally.gate("G1 6 jobs all become Ready with at most 2 concurrent", g1, detail1);
    tally.gate("G2 duplicate enqueue results in one job", g2, detail2);
    tally.gate("G3 cancelJob() cancels only its own job", g3, detail3);
    tally.gate("G4 playback throttles to one concurrent job", g4, detail4);
    tally.gate("G5 effective thread budget is sane", g5, detail5);
    return tally.finish("proxy-queue-concurrency");
}

int runProxyAtomicCommitSelftest()
{
    constexpr int kFrames = 60;
    constexpr qint64 kDurationUs = 2'000'000;

    Tally tally;
    const std::unique_ptr<QCoreApplication> localApp = ensureApplication();

    bool g1 = false;
    bool g2 = false;
    bool g3 = false;
    bool g4 = false;
    QString detail1;
    QString detail2;
    QString detail3;
    QString detail4;

    QTemporaryDir dir;
    const QString sourcePath = dir.filePath(QStringLiteral("atomic-source.mp4"));
    const bool fixture = dir.isValid()
        && writeClip(sourcePath, 640, 360, kFrames, false, &detail1);

    // G1: 成功時は最終ファイルだけが残る。
    const QString outDir = dir.filePath(QStringLiteral("atomic"));
    const QString outPath = QDir(outDir).filePath(QStringLiteral("proxy.mp4"));
    if (fixture && QDir().mkpath(outDir)) {
        const ProxyTranscodeResult result = ProxyTranscoder::transcode(
            makeJob(sourcePath, outPath, kDurationUs), makeOptions());
        const int frames = decodedVideoFrames(outPath);
        const QStringList parts = partFiles(outDir);
        g1 = result.success && !result.cancelled && result.usedAtomicCommit
            && std::abs(frames - kFrames) <= 1 && parts.isEmpty();
        detail1 = QStringLiteral("success=%1 atomic=%2 frames=%3 parts=%4 error=%5")
                      .arg(int(result.success)).arg(int(result.usedAtomicCommit))
                      .arg(frames).arg(parts.size()).arg(result.error);
    }

    // G2: 同じ出力先への失敗は既存 proxy を 1 byte も変えない。
    const QByteArray before = fileSha256(outPath);
    if (fixture && !before.isEmpty() && decodedVideoFrames(outPath) > 0) {
        const QString corruptPath = dir.filePath(QStringLiteral("corrupt.mp4"));
        const bool madeCorrupt = writeBytes(corruptPath, QByteArray(4096, '\x5a'));
        auto intact = [&](const char *name, const ProxyTranscodeResult &result,
                          bool expectCancelled) {
            const bool same = fileSha256(outPath) == before;
            const QStringList parts = partFiles(outDir);
            detail2 += QStringLiteral("%1[success=%2 cancelled=%3 intact=%4 parts=%5] ")
                           .arg(QLatin1String(name))
                           .arg(int(result.success)).arg(int(result.cancelled))
                           .arg(int(same)).arg(parts.size());
            return !result.success && same && parts.isEmpty()
                && (!expectCancelled || result.cancelled);
        };

        const bool missing = intact(
            "missing",
            ProxyTranscoder::transcode(
                makeJob(dir.filePath(QStringLiteral("missing.mp4")), outPath, kDurationUs),
                makeOptions()),
            false);
        const bool corrupt = intact(
            "corrupt",
            ProxyTranscoder::transcode(makeJob(corruptPath, outPath, kDurationUs),
                                       makeOptions()),
            false);
        const ProxyTranscodeOptions cancelled = makeOptions();
        cancelled.cancelToken->store(true);
        const bool preCancelled = intact(
            "pre-cancel",
            ProxyTranscoder::transcode(makeJob(sourcePath, outPath, kDurationUs), cancelled),
            true);
        const MidCancel mid =
            transcodeWithMidCancel(makeJob(sourcePath, outPath, kDurationUs));
        const bool midCancelled = intact("mid-cancel", mid.result, true) && mid.triggered;
        g2 = madeCorrupt && missing && corrupt && preCancelled && midCancelled;
    } else {
        detail2 = QStringLiteral("no valid existing proxy to protect");
    }

    // G3 / G4: 本物の ProxyManager。
    std::optional<SettingsSandbox> sandbox; // guard より後に破棄される
    if (!fixture) {
        detail3 = QStringLiteral("fixture unavailable");
    } else if (s_managerTouched) {
        detail3 = QStringLiteral(
            "ProxyManager already constructed in this process; index load not exercised");
    } else if (sandbox.emplace(); !sandbox->ok()) {
        detail3 = QStringLiteral("QSettings isolation failed; ProxyManager not touched");
    } else {
        const QString realIndexDir = testIndexDir();
        const ScopedTestMode testMode;
        const QString indexDir = testIndexDir();
        const QString indexPath = QDir(indexDir).filePath(QStringLiteral("proxy_index.json"));
        const QString backupPath = indexPath + QStringLiteral(".bak");
        const QByteArray truncated =
            "{\n    \"version\": 2,\n    \"entries\": [\n        {\n"
            "            \"originalPath\": \"/trunc";
        // test mode で保存先が変わらない環境では利用者の index に触れない。
        const bool isolated = !indexDir.isEmpty() && indexDir != realIndexDir;
        if (isolated && QDir().mkpath(indexDir)) {
            QFile::remove(backupPath);
        }
        if (!isolated || !writeBytes(indexPath, truncated)) {
            detail3 = QStringLiteral("cannot write an isolated proxy_index.json");
        } else {
            const QStringList sources{sourcePath};
            const ManagerGuard guard(sources, dir.filePath(QStringLiteral("proxies")));
            ProxyManager &pm = ProxyManager::instance();
            if (guard.busyOnEntry()) {
                detail3 = QStringLiteral(
                    "ProxyManager already has an active job; refusing to clobber queue");
            } else {
                QueueWatch watch(pm, sources);
                pm.generateProxy(sourcePath);
                const bool finished = pumpUntil([&] {
                    const QString key = QueueWatch::key(sourcePath);
                    return watch.finishedOk.value(key) + watch.finishedFail.value(key) > 0
                        && !pm.isGenerating(sourcePath);
                }, 30'000);
                settle(200);

                QByteArray saved;
                QFile index(indexPath);
                if (index.open(QIODevice::ReadOnly))
                    saved = index.readAll();
                index.close();
                QJsonParseError parseError;
                const QJsonDocument document = QJsonDocument::fromJson(saved, &parseError);
                const bool recovered = parseError.error == QJsonParseError::NoError
                    && document.isObject()
                    && QString::fromUtf8(saved).contains(
                        QFileInfo(sourcePath).fileName(), Qt::CaseInsensitive);
                const bool backedUp = QFileInfo(backupPath).size() > 0;
                const bool ready = isReadyOnDisk(pm, sourcePath);
                g3 = finished && ready && (recovered || backedUp);
                detail3 = QStringLiteral("finished=%1 ready=%2 recovered=%3 backup=%4")
                              .arg(int(finished)).arg(int(ready))
                              .arg(int(recovered)).arg(int(backedUp));

                // G4: 切り詰められた proxy は stale。
                const ProxyEntry entry = findEntry(pm, sourcePath);
                if (ready) {
                    const bool freshStale = pm.isEntryStale(entry);
                    QFile proxy(entry.proxyPath);
                    const bool to16 = proxy.resize(16);
                    const bool stale16 = pm.isEntryStale(entry);
                    const bool to0 = proxy.resize(0);
                    const bool stale0 = pm.isEntryStale(entry);
                    g4 = !freshStale && to16 && stale16 && to0 && stale0;
                    detail4 = QStringLiteral("freshStale=%1 stale16=%2 stale0=%3")
                                  .arg(int(freshStale)).arg(int(stale16)).arg(int(stale0));
                } else {
                    detail4 = QStringLiteral("no Ready entry to truncate");
                }
            }
        }
    }

    tally.gate("G1 atomic commit leaves only the final proxy", g1, detail1);
    tally.gate("G2 failed or cancelled run preserves the existing proxy", g2, detail2);
    tally.gate("G3 truncated proxy_index.json is survived and recovered", g3, detail3);
    tally.gate("G4 truncated proxy file is detected as stale", g4, detail4);
    return tally.finish("proxy-atomic-commit");
}

int runProxyAudioSinglePassSelftest()
{
    constexpr int kFrames = 60; // 2 秒
    constexpr qint64 kDurationUs = 2'000'000;
    constexpr double kMaxStartDeltaSec = 0.023;

    Tally tally;
    QTemporaryDir dir;

    bool g1 = false;
    bool g2 = false;
    bool g3 = false;
    QString detail1;
    QString detail2;
    QString detail3;

    if (!dir.isValid()) {
        detail1 = detail2 = detail3 = QStringLiteral("temporary directory unavailable");
    } else {
        // G1: H.264 + AAC は再オープンなしの 1 パスで写す。
        const QString aacPath = dir.filePath(QStringLiteral("aac-source.mp4"));
        if (writeClip(aacPath, 640, 360, kFrames, true, &detail1)) {
            const StreamProbe source = probeStreams(aacPath);
            const QString target = dir.filePath(QStringLiteral("aac-proxy.mp4"));
            const ProxyTranscodeResult result = ProxyTranscoder::transcode(
                makeJob(aacPath, target, kDurationUs), makeOptions());
            const StreamProbe proxy = probeStreams(target);
            const double delta = std::abs(proxy.audioStartSec - proxy.videoStartSec);
            const double audioSec = decodedAudioSeconds(target);
            g1 = source.audioCodec == AV_CODEC_ID_AAC && result.success
                && result.audioReopenCount == 0 && !result.audioReencoded
                && proxy.videoCodec != AV_CODEC_ID_NONE && proxy.audioCodec == AV_CODEC_ID_AAC
                && proxy.startsKnown && delta <= kMaxStartDeltaSec
                && audioSec >= 1.8 && audioSec <= 2.2;
            detail1 = QStringLiteral(
                          "success=%1 reopen=%2 reencoded=%3 video=%4 audio=%5 "
                          "startDelta=%6ms audioSec=%7 error=%8")
                          .arg(int(result.success)).arg(result.audioReopenCount)
                          .arg(int(result.audioReencoded))
                          .arg(QLatin1String(avcodec_get_name(proxy.videoCodec)),
                               QLatin1String(avcodec_get_name(proxy.audioCodec)))
                          .arg(delta * 1000.0, 0, 'f', 2).arg(audioSec, 0, 'f', 3)
                          .arg(result.error);
        }

        // G2: MP4 に写さない音声 (PCM) は AAC へ再エンコードする。
        const QString videoOnly = dir.filePath(QStringLiteral("video-only.mp4"));
        const QString pcmPath = dir.filePath(QStringLiteral("pcm-source.mkv"));
        if (writeClip(videoOnly, 640, 360, kFrames, false, &detail2)
            && writePcmClip(videoOnly, pcmPath, kFrames * kSamplesPerVideoFrame, &detail2)) {
            const StreamProbe source = probeStreams(pcmPath);
            const QString target = dir.filePath(QStringLiteral("pcm-proxy.mp4"));
            const ProxyTranscodeResult result = ProxyTranscoder::transcode(
                makeJob(pcmPath, target, kDurationUs), makeOptions());
            const StreamProbe proxy = probeStreams(target);
            const double audioSec = decodedAudioSeconds(target);
            g2 = source.audioCodec == AV_CODEC_ID_PCM_S16LE && result.success
                && result.audioReencoded && result.audioReopenCount == 0
                && proxy.videoCodec != AV_CODEC_ID_NONE && proxy.audioCodec == AV_CODEC_ID_AAC
                && audioSec >= 1.8 && audioSec <= 2.2;
            detail2 = QStringLiteral(
                          "source=%1 success=%2 reencoded=%3 reopen=%4 audio=%5 "
                          "audioSec=%6 error=%7")
                          .arg(QLatin1String(avcodec_get_name(source.audioCodec)))
                          .arg(int(result.success)).arg(int(result.audioReencoded))
                          .arg(result.audioReopenCount)
                          .arg(QLatin1String(avcodec_get_name(proxy.audioCodec)))
                          .arg(audioSec, 0, 'f', 3).arg(result.error);
        }

        // G3: 映像 + 音声の変換途中でのキャンセル。10 秒の 720p。
        const QString longPath = dir.filePath(QStringLiteral("long-source.mp4"));
        const QString cancelDir = dir.filePath(QStringLiteral("cancel"));
        if (writeClip(longPath, 1280, 720, 300, true, &detail3) && QDir().mkpath(cancelDir)) {
            const bool hasAudio = probeStreams(longPath).audioCodec == AV_CODEC_ID_AAC;
            const MidCancel mid = transcodeWithMidCancel(makeJob(
                longPath, QDir(cancelDir).filePath(QStringLiteral("proxy.mp4")), 10'000'000));
            const QStringList files = allFiles(cancelDir);
            g3 = hasAudio && mid.triggered && mid.result.cancelled && !mid.result.success
                && mid.latencyMs >= 0.0 && mid.latencyMs <= 250.0 && files.isEmpty();
            detail3 = QStringLiteral(
                          "audio=%1 triggered=%2 cancelled=%3 success=%4 latency=%5ms leftovers=%6")
                          .arg(int(hasAudio)).arg(int(mid.triggered))
                          .arg(int(mid.result.cancelled)).arg(int(mid.result.success))
                          .arg(mid.latencyMs, 0, 'f', 1)
                          .arg(files.isEmpty() ? QStringLiteral("none") : files.join(','));
        }
    }

    tally.gate("G1 AAC audio is muxed in a single pass", g1, detail1);
    tally.gate("G2 PCM audio falls back to AAC", g2, detail2);
    tally.gate("G3 mid-transcode cancel returns within 250ms and leaves nothing", g3, detail3);
    return tally.finish("proxy-audio-singlepass");
}
