// Phase 1 (P1-1〜P1-7) R3 独立受け入れテスト: プロキシ変換 / FrameEncoder::abort() / キャンセル。
//
// 最適化実装より先に SPEC の契約から作成し、ロックする。
//
// frame-encoder-abort の契約: P1-2 が libavcore/Encode.h に
//   #define VEDITOR_FRAME_ENCODER_ABORT_READY 1
//   void abort();
// を追加すると、このファイルを変更せずに G1〜G3 が有効になる。
// 未定義の間は G1〜G3 は FAIL (ビルドは通る)。

#include "SelftestRegistry.h"

#include "../ProxyManager.h"
#include "../ProxyTranscoder.h"
#include "../libavcore/Decode.h"
#include "../libavcore/Encode.h"

#include <QByteArray>
#include <QCoreApplication>
#include <QDir>
#include <QEvent>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QObject>
#include <QSettings>
#include <QSize>
#include <QStandardPaths>
#include <QString>
#include <QTemporaryDir>
#include <QTimer>
#include <QVariant>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

extern "C" {
#include <libavformat/avformat.h>
#include <libavutil/avutil.h>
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

libavcore::EncodeRequest clipRequest(const QString &path, int width, int height,
                                     int fpsNum, int fpsDen)
{
    libavcore::EncodeRequest request;
    request.width = width;
    request.height = height;
    request.fps = (fpsNum + fpsDen / 2) / fpsDen;
    request.fpsNum = fpsNum;
    request.fpsDen = fpsDen;
    request.videoBitrateBits = 4'000'000;
    request.outputPath = path.toUtf8().constData();
    request.videoCodecName = inProcessH264FallbackEncoderName().toUtf8().constData();
    return request;
}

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

bool pushFrames(libavcore::FrameEncoder &encoder, int width, int height, int frames)
{
    for (int i = 0; i < frames; ++i) {
        if (!encoder.pushFrame(clipFrame(width, height, i), i))
            return false;
    }
    return true;
}

bool writeClip(const QString &path, int width, int height, int fpsNum, int fpsDen,
               int frames, QString *detail)
{
    libavcore::FrameEncoder encoder;
    if (auto err = encoder.open(clipRequest(path, width, height, fpsNum, fpsDen))) {
        *detail = QStringLiteral("fixture open failed: %1").arg(QString::fromStdString(*err));
        return false;
    }
    const QString encoderName = QString::fromStdString(encoder.activeEncoderName());
    if (!encoderName.contains(QStringLiteral("264"))) {
        *detail = QStringLiteral("fixture encoder is not H.264: %1").arg(encoderName);
        return false;
    }
    if (!pushFrames(encoder, width, height, frames)) {
        *detail = QStringLiteral("fixture push failed");
        return false;
    }
    if (auto err = encoder.finalize()) {
        *detail = QStringLiteral("fixture finalize failed: %1").arg(QString::fromStdString(*err));
        return false;
    }
    return true;
}

struct DecodedInfo {
    bool opened = false;
    int frames = 0;
    double headerFps = 0.0;
    double measuredFps = 0.0;  // (frames - 1) / (最終 pts - 先頭 pts)
    double durationSec = 0.0;  // 復号 pts の範囲 + 1 フレーム
};

DecodedInfo decodeInfo(const QString &path)
{
    DecodedInfo info;
    libavcore::MediaDecoder decoder;
    if (decoder.open(path.toUtf8().constData(), false))
        return info;
    info.opened = true;
    const libavcore::VideoStreamProps props = decoder.videoProps();
    if (props.frameRate.num > 0 && props.frameRate.den > 0)
        info.headerFps = av_q2d(props.frameRate);

    std::int64_t first = AV_NOPTS_VALUE;
    std::int64_t last = AV_NOPTS_VALUE;
    while (AVFrame *frame = decoder.nextVideoFrame()) {
        const std::int64_t ts = frame->best_effort_timestamp != AV_NOPTS_VALUE
            ? frame->best_effort_timestamp : frame->pts;
        if (info.frames == 0)
            first = ts;
        last = ts;
        ++info.frames;
    }
    if (info.frames > 1 && first != AV_NOPTS_VALUE && last != AV_NOPTS_VALUE
        && last > first && props.timeBase.num > 0 && props.timeBase.den > 0) {
        const double span = static_cast<double>(last - first) * av_q2d(props.timeBase);
        info.measuredFps = (info.frames - 1) / span;
        info.durationSec = span * info.frames / (info.frames - 1);
    }
    return info;
}

// 29.97 (30000/1001) は通し、30/1 への丸めは落とす。
bool isNtscRate(double fps)
{
    return fps >= 29.9 && fps < 29.999;
}

// --- proxy corrupt-input helpers --------------------------------------------

struct DecodeHealth {
    bool opened = false;
    int frames = 0;
    std::int64_t corruptPackets = 0;
    bool readFailed = false;
    bool videoFailed = false;
    double expectedFrames = 0.0;
};

// runProxyTranscode と同じ復号設定で最後まで読み、decoder の診断値を返す。
DecodeHealth decodeHealth(const QString &path)
{
    DecodeHealth health;
    libavcore::DecodeOptions options;
    options.threadCount = 0;
    options.threadType = FF_THREAD_FRAME | FF_THREAD_SLICE;
    options.decodeAudio = false;
    options.maxConsecutiveErrors = 16;
    libavcore::MediaDecoder decoder;
    if (decoder.open(path.toUtf8().constData(), options))
        return health;
    health.opened = true;
    health.expectedFrames = decoder.videoProps().expectedFrames;
    while (decoder.nextVideoFrame())
        ++health.frames;
    health.corruptPackets = decoder.corruptPacketCount();
    health.readFailed = decoder.readFailed();
    health.videoFailed = decoder.videoFailed();
    return health;
}

// moov は残し、6 個おきの非キー映像 packet の payload を 0xFF で潰す。AVCC の
// NAL 長が不正になるので decoder は AVERROR_INVALIDDATA を返す。破損は孤立して
// いるため連続エラー上限 (16) には届かない。
bool writeCorruptedCopy(const QString &source, const QString &target, QString *detail)
{
    struct Range { qint64 offset; int size; };
    std::vector<Range> ranges;

    AVFormatContext *format = nullptr;
    if (avformat_open_input(&format, source.toUtf8().constData(), nullptr, nullptr) < 0) {
        *detail = QStringLiteral("corrupt fixture: demuxer open failed");
        return false;
    }
    AVPacket *packet = av_packet_alloc();
    int videoIndex = 0;
    while (packet && av_read_frame(format, packet) >= 0) {
        if (format->streams[packet->stream_index]->codecpar->codec_type == AVMEDIA_TYPE_VIDEO) {
            if (videoIndex > 0 && videoIndex % 6 == 0 && packet->pos >= 0
                && !(packet->flags & AV_PKT_FLAG_KEY))
                ranges.push_back({packet->pos, packet->size});
            ++videoIndex;
        }
        av_packet_unref(packet);
    }
    av_packet_free(&packet);
    avformat_close_input(&format);

    if (ranges.empty() || !QFile::copy(source, target)) {
        *detail = QStringLiteral("corrupt fixture: nothing to corrupt or copy failed");
        return false;
    }
    QFile file(target);
    if (!file.open(QIODevice::ReadWrite)) {
        *detail = QStringLiteral("corrupt fixture: reopen failed");
        return false;
    }
    for (const Range &range : ranges) {
        if (!file.seek(range.offset)
            || file.write(QByteArray(range.size, '\xff')) != range.size) {
            *detail = QStringLiteral("corrupt fixture: overwrite failed");
            return false;
        }
    }
    return true;
}

// --- proxy fingerprint access -----------------------------------------------

// computeConfigFingerprint は private static だが、明示的実体化の引数には
// アクセス検査がかからないので、本番ヘッダを変えずに実体を呼べる。
using FingerprintFn = QString (*)(const ProxyConfig &, const QString &, QualityPreset);

struct FingerprintTag {
    friend FingerprintFn fingerprintFunction(FingerprintTag);
};

template <FingerprintFn Fn>
struct FingerprintAccess {
    friend FingerprintFn fingerprintFunction(FingerprintTag) { return Fn; }
};

template struct FingerprintAccess<&ProxyManager::computeConfigFingerprint>;

QString configFingerprint(const ProxyConfig &config, const QString &encoder,
                          QualityPreset preset)
{
    return fingerprintFunction(FingerprintTag{})(config, encoder, preset);
}

// --- proxy-stale-snapshot helpers -------------------------------------------

// 利用者の QSettings を隔離する。ProxyManager が使う
// QSettings("VSimpleEditor", "Preferences") は常に NativeFormat なので、
// setDefaultFormat() では行き先が変わらない (Windows では setPath() も無効)。
//  - Windows: このプロセスの HKCU を作業用キーへ差し替える。差し替えはプロセスと
//    一緒に消えるので、watchdog の _Exit(124) でも利用者の設定は書き換わらない
//    (その場合は作業用キー Software\VSimpleEditorSelftest\<pid> だけが残る)。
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

// 本物の ProxyManager を使う間の global state を退避し、抜けるときに戻す。
// SettingsSandbox の内側で使う (利用者の QSettings には書かない)。
// テスト用の保存先は instance() より先に設定する (初回構築時の mkpath と
// 旧 index の移行が利用者のディレクトリに触れないように)。proxy_index.json と
// encoder_log.txt は QStandardPaths の test mode で隔離する。
class ProxyManagerStateGuard {
public:
    ProxyManagerStateGuard(const QString &sourcePath, const QString &proxyDir)
        : m_sourcePath(sourcePath)
        , m_testMode(QStandardPaths::isTestModeEnabled())
    {
        QStandardPaths::setTestModeEnabled(true);
        ProxyManager::setProxyStorageDir(proxyDir);
        // config / preset を触る前に、無関係な job が走っていないか確認する。
        // 走っていれば cancelGeneration() が他人の job と queue を巻き込むので、
        // このガードは何も変更しない (保存先と test mode の復元だけ行う)。
        ProxyManager &pm = ProxyManager::instance();
        m_busyOnEntry = hasUnrelatedActiveJob(pm, m_sourcePath);
        if (m_busyOnEntry)
            return;
        m_config = pm.config();
        m_preset = pm.qualityPreset();
    }

    ~ProxyManagerStateGuard()
    {
        ProxyManager &pm = ProxyManager::instance();
        if (!m_busyOnEntry) {
            // 自分が投入した job が残っていて、かつ他の job が走っていないときだけ止める。
            if (m_enqueued && pm.isGenerating(m_sourcePath)
                && !hasUnrelatedActiveJob(pm, m_sourcePath))
                pm.cancelGeneration();
            // timeout 時は完了 lambda が未配送で残る。配送して in-flight を解除する。
            QCoreApplication::sendPostedEvents(&pm, QEvent::MetaCall);
            QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
            pm.deleteProxy(m_sourcePath);
            pm.setConfig(m_config);
            pm.setQualityPreset(m_preset);
        }
        // proxyDir() の cache を無効化し、次の参照で sandbox 外の設定を読み直させる。
        ProxyManager::setProxyStorageDir(QString());
        QStandardPaths::setTestModeEnabled(m_testMode);
    }

    // 構築時に無関係な job が active (Generating。queue 待ちの entry も Generating) だった。
    bool busyOnEntry() const { return m_busyOnEntry; }
    // generateProxy を呼ぶ直前に呼ぶ。これ以前の job は自分のものではない。
    void markEnqueued() { m_enqueued = true; }

    ProxyManagerStateGuard(const ProxyManagerStateGuard &) = delete;
    ProxyManagerStateGuard &operator=(const ProxyManagerStateGuard &) = delete;

private:
    // entries() のキーは正規化済み (Windows では小文字化)。findEntry と同じ比較規則。
    static bool hasUnrelatedActiveJob(const ProxyManager &pm, const QString &sourcePath)
    {
#ifdef Q_OS_WIN
        constexpr Qt::CaseSensitivity kPathCase = Qt::CaseInsensitive;
#else
        constexpr Qt::CaseSensitivity kPathCase = Qt::CaseSensitive;
#endif
        const QString own = QDir::cleanPath(sourcePath);
        for (auto it = pm.entries().cbegin(); it != pm.entries().cend(); ++it) {
            if (it.value().status == ProxyStatus::Generating
                && it.key().compare(own, kPathCase) != 0)
                return true;
        }
        return false;
    }

    QString m_sourcePath;
    bool m_testMode = false;
    bool m_busyOnEntry = false;
    bool m_enqueued = false;
    ProxyConfig m_config;
    QualityPreset m_preset = QualityPreset::Medium;
};

struct ProxyRun {
    bool started = false;
    bool finished = false;
    bool ok = false;
};

// generateProxy を呼び、proxyFinished まで event loop を回す。proxyStarted は
// generateProxy 内で同期発火するので、再投入されなければ待たずに返る。
ProxyRun generateAndWait(ProxyManager &pm, const QString &sourcePath)
{
    constexpr int kTimeoutMs = 15'000;
    const QString clipName = QFileInfo(sourcePath).fileName();
    ProxyRun run;
    QEventLoop loop;
    QObject context;
    QObject::connect(&pm, &ProxyManager::proxyStarted, &context, [&](const QString &name) {
        if (name.compare(clipName, Qt::CaseInsensitive) == 0)
            run.started = true;
    });
    QObject::connect(&pm, &ProxyManager::proxyFinished, &context,
                     [&](const QString &name, bool ok) {
        if (name.compare(clipName, Qt::CaseInsensitive) != 0)
            return;
        run.finished = true;
        run.ok = ok;
        loop.quit();
    });
    QObject::connect(&pm, &ProxyManager::proxyCancelled, &context,
                     [&](const QString &) { loop.quit(); });

    pm.generateProxy(sourcePath);
    if (!run.finished && (run.started || pm.isGenerating(sourcePath))) {
        QTimer::singleShot(kTimeoutMs, &loop, &QEventLoop::quit);
        loop.exec();
    }
    return run;
}

// entries() のキーは ProxyManager 内部で正規化される (Windows では小文字化)。
ProxyEntry findEntry(const ProxyManager &pm, const QString &sourcePath)
{
#ifdef Q_OS_WIN
    constexpr Qt::CaseSensitivity kPathCase = Qt::CaseInsensitive;
#else
    constexpr Qt::CaseSensitivity kPathCase = Qt::CaseSensitive;
#endif
    const QString wanted = QDir::cleanPath(sourcePath);
    for (auto it = pm.entries().cbegin(); it != pm.entries().cend(); ++it) {
        if (it.key().compare(wanted, kPathCase) == 0)
            return it.value();
    }
    return ProxyEntry();
}

QSize decodedSize(const QString &path)
{
    libavcore::MediaDecoder decoder;
    if (decoder.open(path.toUtf8().constData(), false))
        return QSize();
    const libavcore::VideoStreamProps props = decoder.videoProps();
    return QSize(props.width, props.height);
}

QString describeRun(const ProxyRun &run, const ProxyEntry &entry, bool stale)
{
    return QStringLiteral("started=%1 finished=%2 ok=%3 size=%4x%5 stale=%6 fingerprint=%7")
        .arg(int(run.started))
        .arg(int(run.finished))
        .arg(int(run.ok))
        .arg(entry.proxySize.width())
        .arg(entry.proxySize.height())
        .arg(int(stale))
        .arg(entry.configFingerprint);
}

// --- frame-encoder-abort helpers --------------------------------------------

// MP4 のトップレベル box に moov (トレーラ) があるか。
[[maybe_unused]] bool hasTrailer(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return false;
    qint64 offset = 0;
    while (offset + 8 <= file.size()) {
        if (!file.seek(offset))
            break;
        const QByteArray header = file.read(16);
        if (header.size() < 8)
            break;
        auto bigEndian = [&header](int from, int count) {
            quint64 value = 0;
            for (int i = 0; i < count; ++i)
                value = (value << 8) | static_cast<uchar>(header[from + i]);
            return value;
        };
        quint64 boxSize = bigEndian(0, 4);
        if (header.mid(4, 4) == "moov")
            return true;
        if (boxSize == 1 && header.size() == 16)
            boxSize = bigEndian(8, 8);
        if (boxSize < 8 || boxSize > static_cast<quint64>(file.size() - offset))
            break;
        offset += static_cast<qint64>(boxSize);
    }
    return false;
}

constexpr int kAbortWidth = 320;
constexpr int kAbortHeight = 180;
constexpr int kAbortFrames = 30;

#if defined(VEDITOR_FRAME_ENCODER_ABORT_READY)

bool openAndPush(libavcore::FrameEncoder &encoder, const QString &path, QString *detail)
{
    if (auto err = encoder.open(clipRequest(path, kAbortWidth, kAbortHeight, 30, 1))) {
        *detail = QStringLiteral("open failed: %1").arg(QString::fromStdString(*err));
        return false;
    }
    if (!pushFrames(encoder, kAbortWidth, kAbortHeight, kAbortFrames)) {
        *detail = QStringLiteral("push failed");
        return false;
    }
    return true;
}

bool abortLeavesNoTrailerGate(const QString &path, QString *detail)
{
    auto encoder = std::make_unique<libavcore::FrameEncoder>();
    if (!openAndPush(*encoder, path, detail))
        return false;
    encoder->abort();
    if (hasTrailer(path)) {
        *detail = QStringLiteral("trailer present after abort()");
        return false;
    }
    encoder.reset();
    if (hasTrailer(path)) {
        *detail = QStringLiteral("destructor wrote a trailer after abort()");
        return false;
    }
    return true;
}

bool doubleAbortGate(const QString &path, QString *detail)
{
    {
        libavcore::FrameEncoder encoder;
        if (!openAndPush(encoder, path, detail))
            return false;
        encoder.abort();
        encoder.abort();
    }
    if (hasTrailer(path)) {
        *detail = QStringLiteral("trailer present after double abort()");
        return false;
    }
    return true;
}

bool finalizeAfterAbortGate(const QString &path, QString *detail)
{
    {
        libavcore::FrameEncoder encoder;
        if (!openAndPush(encoder, path, detail))
            return false;
        encoder.abort();
        (void)encoder.finalize(); // 戻り値は契約外。クラッシュしないことを要求する。
    }
    if (hasTrailer(path)) {
        *detail = QStringLiteral("finalize() after abort() completed the file");
        return false;
    }
    return true;
}

#endif

bool normalFinalizeGate(const QString &path, QString *detail)
{
    {
        libavcore::FrameEncoder encoder;
        if (auto err = encoder.open(clipRequest(path, kAbortWidth, kAbortHeight, 30, 1))) {
            *detail = QStringLiteral("open failed: %1").arg(QString::fromStdString(*err));
            return false;
        }
        if (!pushFrames(encoder, kAbortWidth, kAbortHeight, kAbortFrames)) {
            *detail = QStringLiteral("push failed");
            return false;
        }
        if (auto err = encoder.finalize()) {
            *detail = QStringLiteral("finalize failed: %1").arg(QString::fromStdString(*err));
            return false;
        }
        if (encoder.isOpen()) {
            *detail = QStringLiteral("encoder still open after finalize()");
            return false;
        }
    }
    if (!hasTrailer(path)) {
        *detail = QStringLiteral("no trailer after finalize()");
        return false;
    }
    const DecodedInfo info = decodeInfo(path);
    if (!info.opened || info.frames != kAbortFrames) {
        *detail = QStringLiteral("decoded %1 frames, expected %2")
                      .arg(info.frames).arg(kAbortFrames);
        return false;
    }
    return true;
}

} // namespace

int runProxyTranscodeParitySelftest()
{
    Tally tally;
    QTemporaryDir dir;
    QString detail;

    DecodedInfo source;
    DecodedInfo proxy;
    ProxyTranscodeResult result;
    bool ready = false;
    if (dir.isValid()) {
        const QString sourcePath = dir.filePath(QStringLiteral("source.mp4"));
        if (writeClip(sourcePath, 640, 360, 30000, 1001, 60, &detail)) {
            source = decodeInfo(sourcePath);
            ProxyTranscodeJob job;
            job.originalPath = sourcePath;
            job.proxyPath = dir.filePath(QStringLiteral("proxy.mp4"));
            job.durationUs = 60LL * 1001 * 1000000 / 30000;
            std::atomic_bool cancel{false};
            result = runProxyTranscode(job, cancel);
            proxy = decodeInfo(job.proxyPath);
            ready = true;
            detail = QStringLiteral("success=%1 error=%2 sourceFrames=%3 proxyFrames=%4")
                         .arg(result.success).arg(result.error)
                         .arg(source.frames).arg(proxy.frames);
        }
    } else {
        detail = QStringLiteral("temporary directory unavailable");
    }

    const bool g1 = ready && result.success && !result.cancelled && proxy.opened
        && source.frames >= 59 && source.frames <= 61
        && std::abs(proxy.frames - source.frames) <= 1;
    tally.gate("G1 proxy decodes with matching frame count", g1, detail);

    const double frameSec = 1001.0 / 30000.0;
    const bool g2 = ready && result.success && proxy.opened
        && isNtscRate(source.headerFps) && isNtscRate(source.measuredFps)
        && isNtscRate(proxy.headerFps) && isNtscRate(proxy.measuredFps)
        && std::abs(proxy.durationSec - source.frames * frameSec) <= frameSec;
    tally.gate("G2 proxy keeps 29.97fps", g2,
               QStringLiteral("source header=%1 measured=%2 / proxy header=%3 measured=%4 duration=%5s")
                   .arg(source.headerFps, 0, 'f', 5).arg(source.measuredFps, 0, 'f', 5)
                   .arg(proxy.headerFps, 0, 'f', 5).arg(proxy.measuredFps, 0, 'f', 5)
                   .arg(proxy.durationSec, 0, 'f', 5));

    // F4: 正常入力は診断値がクリーン、欠損入力は Ready にならない。
    const QString sourcePath = dir.filePath(QStringLiteral("source.mp4"));
    const DecodeHealth clean = ready ? decodeHealth(sourcePath) : DecodeHealth();
    const bool g3 = ready && result.success && clean.opened && clean.frames > 0
        && clean.corruptPackets == 0 && !clean.readFailed && !clean.videoFailed;
    tally.gate("G3 clean input succeeds without decoder errors", g3,
               QStringLiteral("success=%1 frames=%2 corrupt=%3 readFailed=%4")
                   .arg(result.success).arg(clean.frames)
                   .arg(clean.corruptPackets).arg(clean.readFailed));

    ProxyTranscodeResult broken;
    DecodeHealth damaged;
    bool proxyLeft = true;
    bool brokenReady = false;
    detail.clear();
    const QString brokenPath = dir.filePath(QStringLiteral("broken.mp4"));
    if (ready && writeCorruptedCopy(sourcePath, brokenPath, &detail)) {
        damaged = decodeHealth(brokenPath);
        ProxyTranscodeJob job;
        job.originalPath = brokenPath;
        job.proxyPath = dir.filePath(QStringLiteral("broken-proxy.mp4"));
        job.durationUs = 60LL * 1001 * 1000000 / 30000;
        std::atomic_bool cancel{false};
        broken = runProxyTranscode(job, cancel);
        proxyLeft = QFile::exists(job.proxyPath);
        brokenReady = true;
        detail = QStringLiteral("success=%1 error=%2 frames=%3/%4 corrupt=%5 proxyExists=%6")
                     .arg(broken.success).arg(broken.error)
                     .arg(damaged.frames).arg(damaged.expectedFrames, 0, 'f', 0)
                     .arg(damaged.corruptPackets).arg(proxyLeft);
    }
    // 前提 (破損が 98% 判定まで届く形か) も検証し、別の失敗経路での PASS を防ぐ。
    const bool g4 = brokenReady && damaged.opened && damaged.corruptPackets > 0
        && !damaged.readFailed && !damaged.videoFailed
        && damaged.frames > 0 && damaged.frames < damaged.expectedFrames * 0.98
        && !broken.success && !broken.cancelled && !proxyLeft
        && broken.error.startsWith(QStringLiteral("Incomplete proxy"));
    tally.gate("G4 input below 98% is rejected and never becomes Ready", g4, detail);
    return tally.finish("proxy-transcode-parity");
}

int runFrameEncoderAbortSelftest()
{
    Tally tally;
    QTemporaryDir dir;
    QString detail;
    const bool usable = dir.isValid();

#if defined(VEDITOR_FRAME_ENCODER_ABORT_READY)
    bool ok = usable && abortLeavesNoTrailerGate(dir.filePath(QStringLiteral("abort.mp4")), &detail);
    tally.gate("G1 abort() leaves no trailer", ok, detail);
    detail.clear();
    ok = usable && doubleAbortGate(dir.filePath(QStringLiteral("double.mp4")), &detail);
    tally.gate("G2 double abort() is safe", ok, detail);
    detail.clear();
    ok = usable && finalizeAfterAbortGate(dir.filePath(QStringLiteral("after.mp4")), &detail);
    tally.gate("G3 finalize() after abort() is safe", ok, detail);
    detail.clear();
#else
    const QString missing = QStringLiteral(
        "FrameEncoder::abort() not implemented (VEDITOR_FRAME_ENCODER_ABORT_READY undefined)");
    tally.gate("G1 abort() leaves no trailer", false, missing);
    tally.gate("G2 double abort() is safe", false, missing);
    tally.gate("G3 finalize() after abort() is safe", false, missing);
#endif

    const bool g4 = usable && normalFinalizeGate(dir.filePath(QStringLiteral("normal.mp4")), &detail);
    tally.gate("G4 normal finalize() path unchanged", g4, detail);
    return tally.finish("frame-encoder-abort");
}

int runProxyCancelSafetySelftest()
{
    using Clock = std::chrono::steady_clock;
    constexpr std::array<int, 5> kDelaysMs{10, 30, 60, 90, 120};

    Tally tally;
    QTemporaryDir dir;
    QString detail;

    std::vector<double> latencies;
    bool allCancelled = false;
    bool noLeftovers = false;
    QString leftovers;
    if (dir.isValid()) {
        // 10 秒 / 300 フレーム。120ms 後でも変換中であるように入力は 720p。
        const QString sourcePath = dir.filePath(QStringLiteral("source.mp4"));
        if (writeClip(sourcePath, 1280, 720, 30, 1, 300, &detail)) {
            allCancelled = true;
            noLeftovers = true;
            for (const int delayMs : kDelaysMs) {
                // 出力先を専用ディレクトリにして .part 等の残骸も検出する。
                const QString outName = QStringLiteral("out-%1").arg(delayMs);
                const bool madeDir = QDir(dir.path()).mkpath(outName);
                const QDir outDir(dir.filePath(outName));
                ProxyTranscodeJob job;
                job.originalPath = sourcePath;
                job.proxyPath = outDir.filePath(QStringLiteral("proxy.mp4"));
                job.durationUs = 10'000'000;

                std::atomic_bool cancel{false};
                Clock::time_point cancelledAt;
                std::thread canceller([&] {
                    std::this_thread::sleep_for(std::chrono::milliseconds(delayMs));
                    cancelledAt = Clock::now();
                    cancel.store(true);
                });
                const ProxyTranscodeResult result = runProxyTranscode(job, cancel);
                const Clock::time_point returnedAt = Clock::now();
                canceller.join();

                const double latencyMs =
                    std::chrono::duration<double, std::milli>(returnedAt - cancelledAt).count();
                latencies.push_back(latencyMs);
                allCancelled = allCancelled && result.cancelled && !result.success;

                const QStringList files =
                    outDir.entryList(QDir::Files | QDir::Hidden | QDir::System);
                noLeftovers = noLeftovers && madeDir && files.isEmpty();
                if (!files.isEmpty())
                    leftovers += QStringLiteral("%1ms:%2 ").arg(delayMs).arg(files.join(','));

                std::printf("  cancel after %dms: cancelled=%d success=%d latency=%.1fms\n",
                            delayMs, result.cancelled ? 1 : 0, result.success ? 1 : 0,
                            latencyMs);
            }
        }
    } else {
        detail = QStringLiteral("temporary directory unavailable");
    }

    double p95Ms = -1.0;
    double maxMs = -1.0;
    if (latencies.size() == kDelaysMs.size()) {
        std::sort(latencies.begin(), latencies.end());
        // nearest-rank。5 サンプルでは最大値と一致する。
        p95Ms = latencies[static_cast<std::size_t>(std::ceil(0.95 * latencies.size())) - 1];
        maxMs = latencies.back();
        detail = QStringLiteral("allCancelled=%1 p95=%2ms (limit 250) max=%3ms (limit 1000)")
                     .arg(allCancelled).arg(p95Ms, 0, 'f', 1).arg(maxMs, 0, 'f', 1);
    }

    const bool g1 = allCancelled && p95Ms >= 0.0 && p95Ms <= 250.0 && maxMs <= 1000.0;
    tally.gate("G1 all 5 cancels return cancelled=true with p95 <= 250ms", g1, detail);

    const bool g2 = allCancelled && noLeftovers;
    tally.gate("G2 cancel leaves no partial or proxy file", g2,
               QStringLiteral("allCancelled=%1 leftovers=%2")
                   .arg(allCancelled)
                   .arg(leftovers.isEmpty() ? QStringLiteral("none") : leftovers));
    return tally.finish("proxy-cancel-safety");
}

// F5/F6。本物の ProxyManager::instance() で生成し、isEntryStale と完了処理を通す。
int runProxyStaleAndSnapshotSelftest()
{
    Tally tally;

    // SelftestRegistry は QApplication 構築前に呼ぶ。完了通知の配送に必要。
    std::unique_ptr<QCoreApplication> localApp;
    static int argc = 1;
    static char arg0[] = "v-simple-editor";
    static char *argv[] = {arg0, nullptr};
    if (!QCoreApplication::instance())
        localApp = std::make_unique<QCoreApplication>(argc, argv);

    const QString encoder = inProcessH264FallbackEncoderName();

    ProxyConfig configA;
    configA.proxyWidth = 320;
    configA.proxyHeight = 180;
    ProxyConfig configB = configA;
    configB.proxyWidth = 640;
    configB.proxyHeight = 360;
    const QSize sizeA(configA.proxyWidth, configA.proxyHeight);
    const QSize sizeB(configB.proxyWidth, configB.proxyHeight);
    const QString fingerprintA = configFingerprint(configA, encoder, QualityPreset::Low);

    bool g1 = false;
    bool g2 = false;
    bool g3 = false;
    QString detail1;
    QString detail2;
    QString detail3;

    QTemporaryDir dir;
    const QString sourcePath = dir.filePath(QStringLiteral("stale-source.mp4"));
    std::optional<SettingsSandbox> sandbox; // guard より後に破棄される
    if (!dir.isValid()) {
        detail1 = QStringLiteral("temporary directory unavailable");
    } else if (sandbox.emplace(); !sandbox->ok()) {
        detail1 = QStringLiteral("QSettings isolation failed; ProxyManager not touched");
    } else if (writeClip(sourcePath, 640, 360, 30, 1, 60, &detail1)) {
        ProxyManagerStateGuard guard(sourcePath, dir.filePath(QStringLiteral("proxies")));
        ProxyManager &pm = ProxyManager::instance();
        if (guard.busyOnEntry()) {
            // 無関係な job の queue を cancelGeneration() で巻き込まないよう何も投入しない。
            detail1 = QStringLiteral(
                "ProxyManager already has an active unrelated job; refusing to clobber queue");
            detail2 = detail1;
            detail3 = detail1;
        } else {

        // G1: config A で生成した直後は Ready かつ stale でない。
        pm.setConfig(configA);
        pm.setQualityPreset(QualityPreset::Low);
        guard.markEnqueued();
        const ProxyRun first = generateAndWait(pm, sourcePath);
        const ProxyEntry initial = findEntry(pm, sourcePath);
        const bool initialStale = pm.isEntryStale(initial);
        g1 = first.started && first.finished && first.ok
            && initial.status == ProxyStatus::Ready && !initialStale
            && initial.proxySize == sizeA && QFile::exists(initial.proxyPath)
            && decodedSize(initial.proxyPath) == sizeA;
        // stale でない Ready entry の再要求は no-op (再投入しない)。
        int restarted = -1; // -1 = 前提が崩れていて未確認
        if (g1) {
            restarted = 0;
            QObject counter;
            QObject::connect(&pm, &ProxyManager::proxyStarted, &counter,
                             [&](const QString &) { ++restarted; });
            pm.generateProxy(sourcePath);
            QEventLoop settle;
            QTimer::singleShot(100, &settle, &QEventLoop::quit);
            settle.exec();
            g1 = restarted == 0 && !pm.isGenerating(sourcePath);
        }
        detail1 = QStringLiteral("%1 restarted=%2")
                      .arg(describeRun(first, initial, initialStale))
                      .arg(restarted);

        // G2: 設定変更で stale になった Ready entry は再投入される。
        pm.setConfig(configB);
        const bool staleAfterChange = pm.isEntryStale(initial);
        const ProxyRun second = generateAndWait(pm, sourcePath);
        const ProxyEntry updated = findEntry(pm, sourcePath);
        const bool updatedStale = pm.isEntryStale(updated);
        g2 = g1 && staleAfterChange && second.started && second.finished && second.ok
            && updated.status == ProxyStatus::Ready && !updatedStale
            && updated.proxySize == sizeB && decodedSize(updated.proxyPath) == sizeB;
        detail2 = QStringLiteral("staleAfterChange=%1 %2")
                      .arg(int(staleAfterChange))
                      .arg(describeRun(second, updated, updatedStale));

        // G3: 開始直後に設定を変えても、完了処理は開始時の snapshot を記録する。
        pm.deleteProxy(sourcePath);
        pm.setConfig(configA);
        pm.setQualityPreset(QualityPreset::Low);
        bool switched = false;
        QObject switcher;
        QObject::connect(&pm, &ProxyManager::proxyStarted, &switcher, [&](const QString &) {
            if (switched)
                return;
            switched = true;
            pm.setConfig(configB);
            pm.setQualityPreset(QualityPreset::High);
        });
        const ProxyRun third = generateAndWait(pm, sourcePath);
        const ProxyEntry completed = findEntry(pm, sourcePath);
        const bool completedStale = pm.isEntryStale(completed);
        g3 = switched && third.started && third.finished && third.ok
            && completed.status == ProxyStatus::Ready
            && completed.configFingerprint == fingerprintA
            && completedStale && completed.proxySize == sizeA
            && decodedSize(completed.proxyPath) == sizeA;
        detail3 = QStringLiteral("switched=%1 expected=%2 %3")
                      .arg(int(switched))
                      .arg(fingerprintA, describeRun(third, completed, completedStale));
        }
    }

    tally.gate("G1 F5 generated proxy is Ready and not stale", g1, detail1);
    tally.gate("G2 F5 stale Ready proxy is re-queued under the new config", g2, detail2);
    tally.gate("G3 F6 completion records the start-time config/preset snapshot", g3, detail3);

    // G4: fingerprint の形式と、各入力の変化に対する感度。
    ProxyConfig wider = configA;
    wider.proxyWidth = 480;
    ProxyConfig taller = configA;
    taller.proxyHeight = 270;
    const bool g4 = fingerprintA == QStringLiteral("v2|%1|L|320x180").arg(encoder)
        && fingerprintA == configFingerprint(configA, encoder, QualityPreset::Low)
        && configFingerprint(configA, encoder, QualityPreset::Medium)
               == QStringLiteral("v2|%1|M|320x180").arg(encoder)
        && configFingerprint(configA, encoder, QualityPreset::High)
               == QStringLiteral("v2|%1|H|320x180").arg(encoder)
        && fingerprintA != configFingerprint(wider, encoder, QualityPreset::Low)
        && fingerprintA != configFingerprint(taller, encoder, QualityPreset::Low)
        && fingerprintA != configFingerprint(configA, encoder + QStringLiteral("-other"),
                                             QualityPreset::Low);
    tally.gate("G4 fingerprint is deterministic and tracks size / preset / encoder", g4,
               fingerprintA);
    return tally.finish("proxy-stale-snapshot");
}
