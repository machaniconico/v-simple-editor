#include "SelftestGate.h"
#include "../EffectLibraryPanel.h"
#include "../ExternalGenerator.h"
#include "../GLPreview.h"
#include "../Timeline.h"
#include "../VideoPlayer.h"

#include <QApplication>
#include <QCheckBox>
#include <QDataStream>
#include <QDateTime>
#include <QDebug>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QOpenGLContext>
#include <QScopeGuard>
#include <QSettings>
#include <QTemporaryDir>

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <limits>
#include <map>
#include <random>
#include <tuple>
#include <utility>
#include <vector>

extern "C" {
#include <libavutil/hwcontext.h>
}

namespace {
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
constexpr auto watchdog = 2s;
constexpr AVRational timeBase{1, 90000};
constexpr int startTick = 90000;
constexpr int frameTicks = 3000;
constexpr int frameCount = 600;
constexpr int width = 320;
constexpr int height = 180;

#define REQUIRE(expr) do { \
    if (!(expr)) { qWarning() << "[async-seek-phase5b]" << __LINE__ << #expr; return false; } \
} while (false)

struct Environment {
    const char* name;
    QByteArray old;
    Environment(const char* key, const QByteArray& value) : name(key), old(qgetenv(key))
    {
        qputenv(name, value);
    }
    ~Environment()
    {
        if (old.isNull()) qunsetenv(name);
        else qputenv(name, old);
    }
};

struct LegacyFlags {
    bool oldV1;
    bool oldSeek;
    explicit LegacyFlags(bool registryDefault = false)
        : oldV1(playback::legacySelftest.exchange(false))
        , oldSeek(playback::legacyAsyncSeekSelftest.load())
    {
        if (!registryDefault) playback::legacyAsyncSeekSelftest = false;
    }
    ~LegacyFlags()
    {
        playback::legacyAsyncSeekSelftest = oldSeek;
        playback::legacySelftest = oldV1;
    }
};

struct FrameBuffer {
    AVFrame* frame = av_frame_alloc();
    ~FrameBuffer() { av_frame_free(&frame); }
};

struct FrameTag {
    std::uint64_t sentinel;
    std::shared_ptr<std::atomic_int> live;
};

void releaseTag(void* opaque, std::uint8_t*)
{
    std::unique_ptr<FrameTag> tag(static_cast<FrameTag*>(opaque));
    --*tag->live;
}

bool pattern(AVFrame* frame, int index, int variant)
{
    frame->format = AV_PIX_FMT_YUV420P;
    frame->width = width;
    frame->height = height;
    if (!frame->data[0] && av_frame_get_buffer(frame, 32) < 0) return false;
    if (av_frame_make_writable(frame) < 0) return false;
    for (int plane = 0; plane < 3; ++plane) {
        const int w = plane == 0 ? width : width / 2;
        const int h = plane == 0 ? height : height / 2;
        for (int y = 0; y < h; ++y) {
            auto* row = frame->data[plane] + y * frame->linesize[plane];
            for (int x = 0; x < w; ++x) {
                const int digit = (index >> ((x / 32) % 10)) & 1;
                row[x] = static_cast<std::uint8_t>(24 + (17 * variant + 51 * digit
                    + 13 * (x / 40) + 23 * (y / 45) + index + 29 * plane) % 196);
            }
        }
    }
    return true;
}

std::int64_t frameUs(int id)
{
    return av_rescale_q(id * frameTicks, timeBase, AVRational{1, 1000000});
}

bool writeFixture(const QString& path, int variant)
{
    const auto filename = path.toUtf8();
    AVFormatContext* format = nullptr;
    REQUIRE(avformat_alloc_output_context2(&format, nullptr, "nut", filename.constData()) >= 0);
    const auto closeOutput = qScopeGuard([&] {
        if (format->pb) avio_closep(&format->pb);
        avformat_free_context(format);
    });
    const auto* encoder = avcodec_find_encoder(AV_CODEC_ID_FFV1);
    REQUIRE(encoder);
    AVCodecContext* codec = avcodec_alloc_context3(encoder);
    AVPacket* packet = av_packet_alloc();
    FrameBuffer buffer;
    const auto freeEncoder = qScopeGuard([&] {
        av_packet_free(&packet);
        avcodec_free_context(&codec);
    });
    REQUIRE(codec && packet && buffer.frame);
    codec->width = width;
    codec->height = height;
    codec->pix_fmt = AV_PIX_FMT_YUV420P;
    codec->time_base = timeBase;
    codec->framerate = AVRational{30, 1};
    codec->gop_size = 120;
    codec->thread_count = 1;
    codec->color_range = AVCOL_RANGE_MPEG;
    codec->colorspace = AVCOL_SPC_BT709;
    codec->color_primaries = AVCOL_PRI_BT709;
    codec->color_trc = AVCOL_TRC_BT709;
    if (format->oformat->flags & AVFMT_GLOBALHEADER) codec->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
    REQUIRE(avcodec_open2(codec, encoder, nullptr) >= 0);
    auto* stream = avformat_new_stream(format, nullptr);
    REQUIRE(stream && avcodec_parameters_from_context(stream->codecpar, codec) >= 0);
    stream->time_base = timeBase;
    stream->avg_frame_rate = {30, 1};
    REQUIRE(avio_open(&format->pb, filename.constData(), AVIO_FLAG_WRITE) >= 0);
    REQUIRE(avformat_write_header(format, nullptr) >= 0);
    const auto drain = [&] {
        for (;;) {
            const int result = avcodec_receive_packet(codec, packet);
            if (result == AVERROR(EAGAIN) || result == AVERROR_EOF) return true;
            if (result < 0) return false;
            packet->duration = frameTicks;
            av_packet_rescale_ts(packet, timeBase, stream->time_base);
            packet->stream_index = stream->index;
            if (av_interleaved_write_frame(format, packet) < 0) return false;
        }
    };
    for (int id = 0; id < frameCount; ++id) {
        REQUIRE(pattern(buffer.frame, id, variant));
        buffer.frame->pts = startTick + id * frameTicks;
        REQUIRE(avcodec_send_frame(codec, buffer.frame) >= 0 && drain());
    }
    REQUIRE(avcodec_send_frame(codec, nullptr) >= 0 && drain());
    REQUIRE(av_write_trailer(format) >= 0);
    REQUIRE(avio_closep(&format->pb) >= 0);
    return true;
}

bool verifyFixture(const QString& path)
{
    AVFormatContext* format = nullptr;
    REQUIRE(avformat_open_input(&format, path.toUtf8().constData(), nullptr, nullptr) >= 0);
    AVPacket* packet = av_packet_alloc();
    const auto cleanup = qScopeGuard([&] {
        av_packet_free(&packet);
        avformat_close_input(&format);
    });
    REQUIRE(packet && avformat_find_stream_info(format, nullptr) >= 0);
    const int index = av_find_best_stream(format, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    REQUIRE(index >= 0);
    const auto* stream = format->streams[index];
    REQUIRE(stream->codecpar->width == width && stream->codecpar->height == height);
    int id = 0;
    while (av_read_frame(format, packet) >= 0) {
        if (packet->stream_index == index) {
            REQUIRE(id < frameCount && packet->pts != AV_NOPTS_VALUE);
            REQUIRE(av_rescale_q(packet->pts, stream->time_base, timeBase)
                == startTick + id * frameTicks);
            REQUIRE(bool(packet->flags & AV_PKT_FLAG_KEY) == (id % 120 == 0));
            ++id;
        }
        av_packet_unref(packet);
    }
    return id == frameCount;
}

bool writeAudioFixture(const QString& path)
{
    QFile file(path);
    REQUIRE(file.open(QIODevice::WriteOnly));
    QDataStream wav(&file);
    wav.setByteOrder(QDataStream::LittleEndian);
    constexpr quint32 rate = 48000;
    const QByteArray samples(int(25 * rate * sizeof(qint16)), '\0');
    wav.writeRawData("RIFF", 4);
    wav << quint32(36 + samples.size());
    wav.writeRawData("WAVEfmt ", 8);
    wav << quint32(16) << quint16(1) << quint16(1) << rate << quint32(2 * rate)
        << quint16(2) << quint16(16);
    wav.writeRawData("data", 4);
    wav << quint32(samples.size());
    return wav.writeRawData(samples.constData(), int(samples.size())) == samples.size()
        && wav.status() == QDataStream::Ok;
}

// A script supplies FFmpeg inputs/outputs only. The player selects frames, owns
// all generations and cursor transitions, and drives every call to the script.
struct CursorScript {
    enum class First { Key, Later, Unflagged, Missing, BestEffort, PtsOnly };
    bool enabled = false, delayed = false, emptyFirst = false, emptyBoth = false;
    bool readAgain = false, sendAgain = false, interleave = false, receiveError = false;
    bool hardware = false, releaseDelayed = false;
    std::shared_ptr<std::atomic_int> live = std::make_shared<std::atomic_int>(0);
    int gop = 120, variant = 0, attempts = 0;
    First first = First::Key;
    int next = 0, origin = 0, sent = 0, read = 0;
    bool drain = false;
    std::int64_t originTick = startTick;
    AVRational ticks = timeBase;
    int streamIndex = 0;
    int errorAfter = -1;
    int transferErrorAt = -1;
    int seekError = 0;

    int seek(AVFormatContext* f, int stream, std::int64_t ts)
    {
        ++attempts;
        if (seekError) return seekError;
        streamIndex = stream;
        ticks = f->streams[stream]->time_base;
        originTick = f->streams[stream]->start_time;
        const auto relative = av_rescale_q(ts - originTick, ticks, timeBase);
        origin = int(std::max<std::int64_t>(0, relative) / (gop * frameTicks)) * gop;
        if (first == First::Later) origin = int(relative / frameTicks) + 1;
        next = origin;
        sent = read = 0;
        drain = releaseDelayed = false;
        return 0;
    }

    int readFrame(AVPacket* packet)
    {
        if (readAgain) {
            readAgain = false;
            return AVERROR(EAGAIN);
        }
        if (emptyBoth || (emptyFirst && attempts == 1) || origin + read >= frameCount)
            return AVERROR_EOF;
        const int result = av_new_packet(packet, 1);
        if (result < 0) return result;
        if (interleave && read % 5 == 0) {
            packet->stream_index = streamIndex + 1;
            interleave = false;
        } else {
            packet->stream_index = streamIndex;
            ++read;
            if (gop == 300) interleave = true;
        }
        // Decode-order packet timestamps can differ from receive-order PTS.
        packet->pts = originTick + av_rescale_q((origin + (read ^ 1)) * frameTicks, timeBase, ticks);
        return 0;
    }

    int sendFrame(const AVPacket* packet)
    {
        if (!packet) drain = true;
        else if (sendAgain && origin + sent > next) {
            releaseDelayed = true;
            sendAgain = false;
            return AVERROR(EAGAIN);
        } else ++sent;
        return 0;
    }

    int receive(AVFrame* frame)
    {
        if (receiveError && next > origin) return AVERROR(EIO);
        if (next == errorAfter) return AVERROR(EIO);
        const int available = origin + sent - (delayed && !drain && !releaseDelayed ? 2 : 0);
        if (next >= available || next >= frameCount) return drain ? AVERROR_EOF : AVERROR(EAGAIN);
        av_frame_unref(frame);
        if (!pattern(frame, next, variant)) return AVERROR(ENOMEM);
        frame->color_range = AVCOL_RANGE_MPEG;
        frame->colorspace = AVCOL_SPC_BT709;
        frame->color_primaries = AVCOL_PRI_BT709;
        frame->color_trc = AVCOL_TRC_BT709;
        frame->pts = originTick + av_rescale_q(next * frameTicks, timeBase, ticks);
        frame->best_effort_timestamp = frame->pts;
        if (next == origin && first == First::Missing)
            frame->pts = frame->best_effort_timestamp = AV_NOPTS_VALUE;
        if (next == origin && first == First::BestEffort) frame->pts += frameTicks * 100;
        if (next == origin && first == First::PtsOnly) frame->best_effort_timestamp = AV_NOPTS_VALUE;
        const bool key = next % gop == 0 && first != First::Unflagged;
#ifdef AV_FRAME_FLAG_KEY
        if (key) frame->flags |= AV_FRAME_FLAG_KEY;
#else
        frame->key_frame = key;
#endif
        frame->pict_type = key ? AV_PICTURE_TYPE_I : AV_PICTURE_TYPE_P;
#if LIBAVUTIL_VERSION_MAJOR >= 58
        frame->duration = av_rescale_q(frameTicks, timeBase, ticks);
#else
        frame->pkt_duration = av_rescale_q(frameTicks, timeBase, ticks);
#endif
        auto tag = std::make_unique<FrameTag>(FrameTag{std::uint64_t(next), live});
        frame->opaque_ref = av_buffer_create(reinterpret_cast<std::uint8_t*>(&tag->sentinel),
            sizeof(tag->sentinel), releaseTag, tag.get(), AV_BUFFER_FLAG_READONLY);
        if (!frame->opaque_ref) return AVERROR(ENOMEM);
        ++*live;
        tag.release();
        if (hardware) frame->format = AV_PIX_FMT_D3D11;
        if (av_dict_set_int(&frame->metadata, "phase5b-sentinel", next, 0) < 0) return AVERROR(ENOMEM);
        ++next;
        releaseDelayed = false;
        return 0;
    }
};

PlaybackEntry entry(const QString& path, double start = 0, double end = 20,
                    double in = 0, double speed = 1)
{
    PlaybackEntry result;
    result.filePath = path;
    result.timelineStart = start;
    result.timelineEnd = end;
    result.clipIn = in;
    result.clipOut = in + (end - start) * speed;
    result.speed = speed;
    return result;
}

auto sampleFields(const VideoPlayer::SeekPerfSample& s)
{
    return std::make_tuple(s.requestId, s.precise, s.timeline, s.fileSwitch, s.eofRetry,
        s.interopUsed, s.requestedUs, s.sourceUs, s.decodedUs, s.result, s.route, s.seekCalls,
        s.frames, s.transfers, s.conversions, s.seekNs, s.decodeNs, s.imageNs, s.displayNs, s.totalNs);
}

bool equalPixels(const QImage& a, const QImage& b)
{
    return !a.isNull() && !b.isNull() && a.size() == b.size()
        && a.convertToFormat(QImage::Format_RGB32) == b.convertToFormat(QImage::Format_RGB32);
}
} // namespace

int runAsyncSeekPhase5bSelftest()
{
    using Event = VideoPlayer::AsyncSeekTestEvent;
    using Point = VideoPlayer::AsyncSeekTestPoint;
    using Op = VideoPlayer::AsyncSeekTestOp;
    using Fault = VideoPlayer::AsyncSeekTestFault;
    using State = VideoPlayer::AsyncSeekTestState;
    using Snapshot = VideoPlayer::V1TestSnapshot;
    using Predicate = std::function<bool(const Event&)>;
    using Generation = std::uint64_t;

    struct Observation {
        Event event;
        std::thread::id thread;
        bool actualCall = false;
    };
    struct Trace {
        std::mutex mutex;
        std::condition_variable changed;
        std::vector<Observation> events;
        std::map<std::thread::id, Event> calls;
        Predicate block;
        bool hit = false, released = false, expired = false;
        const std::thread::id gui = std::this_thread::get_id();

        void observe(Event event)
        {
            const auto thread = std::this_thread::get_id();
            const std::lock_guard<std::mutex> lock(mutex);
            if (event.point == Point::EnterCall) calls.insert_or_assign(thread, event);
            if (event.point == Point::ExitCall) calls.erase(thread);
            events.push_back({event, thread});
            changed.notify_all();
        }

        void holdAt(Predicate predicate)
        {
            const std::lock_guard<std::mutex> lock(mutex);
            block = std::move(predicate);
            hit = released = expired = false;
        }

        void blockAt(const Event& event)
        {
            std::unique_lock<std::mutex> lock(mutex);
            if (hit || !block || !block(event)) return;
            hit = true;
            changed.notify_all();
            if (!changed.wait_for(lock, watchdog, [&] { return released; })) expired = true;
        }

        void inCall(Op op, bool drain = false)
        {
            Event event{Point::EnterCall, op};
            {
                const std::lock_guard<std::mutex> lock(mutex);
                const auto call = calls.find(std::this_thread::get_id());
                if (call != calls.end() && call->second.operation == op) event = call->second;
                event.drain = event.drain || drain;
                events.push_back({event, std::this_thread::get_id(), true});
                changed.notify_all();
            }
            blockAt(event);
        }

        void release()
        {
            const std::lock_guard<std::mutex> lock(mutex);
            block = {};
            released = true;
            changed.notify_all();
        }

        bool entered()
        {
            const std::lock_guard<std::mutex> lock(mutex);
            return hit && !expired && !released;
        }

        bool timedOut()
        {
            const std::lock_guard<std::mutex> lock(mutex);
            return expired;
        }

        std::size_t mark()
        {
            const std::lock_guard<std::mutex> lock(mutex);
            return events.size();
        }

        std::vector<Observation> since(std::size_t from = 0)
        {
            const std::lock_guard<std::mutex> lock(mutex);
            return {events.begin() + from, events.end()};
        }

        // The event predicate is the oracle. The short condition-variable wait
        // only lets the GUI pump posted notifications while waiting for it.
        bool until(const std::function<bool()>& ready)
        {
            const auto end = Clock::now() + watchdog;
            do {
                if (ready()) return !timedOut();
                QCoreApplication::processEvents(QEventLoop::AllEvents, 1);
                std::unique_lock<std::mutex> lock(mutex);
                changed.wait_until(lock, std::min(end, Clock::now() + 1ms));
            } while (Clock::now() < end);
            return ready() && !timedOut();
        }

        int count(Point point, Generation generation = 0, int stage = 0, std::size_t from = 0)
        {
            const std::lock_guard<std::mutex> lock(mutex);
            return int(std::count_if(events.begin() + from, events.end(), [&](const Observation& item) {
                const auto& e = item.event;
                return e.point == point && (!generation || e.generation == generation)
                    && (!stage || e.stage == stage);
            }));
        }

        std::optional<Event> first(Point point, Generation generation = 0, int stage = 0,
                                   std::size_t from = 0)
        {
            const std::lock_guard<std::mutex> lock(mutex);
            for (auto it = events.begin() + from; it != events.end(); ++it) {
                const auto& e = it->event;
                if (e.point == point && (!generation || e.generation == generation)
                    && (!stage || e.stage == stage)) return e;
            }
            return std::nullopt;
        }

        void clear()
        {
            const std::lock_guard<std::mutex> lock(mutex);
            events.clear();
        }

        bool wait(Point point, Generation generation = 0, int stage = 0, std::size_t from = 0)
        {
            return until([&] { return count(point, generation, stage, from) > 0; });
        }
    };

    struct Case {
        // These scopes outlive the player, including reentrant destruction.
        LegacyFlags flags;
        Environment asyncMode;
        Environment v1Mode;
        std::optional<Environment> interopMode;
        Trace trace;
        CursorScript script;
        std::mutex faultMutex;
        std::map<Fault, int> faults;
        std::atomic<std::int64_t> nowNs{1000000000};
        std::atomic_int emptyRingRetries{0};
        playback::AudibleClockSnapshot mockClock;
        std::function<void(AudioMixer::PrerollResult)> preroll;
        std::function<void(const Event&)> onEvent;
        std::function<void(Op)> onCodecCall;
        const QString path;
        std::unique_ptr<VideoPlayer> player;
        std::vector<QImage> composited;
        std::vector<double> positions;
        bool ready = false;

        Case(const QString& file, bool hardware = false, bool legacyDefault = false,
             bool optOut = false, std::size_t capacity = 3, bool manualTimers = true,
             bool optIn = true, Generation initial = 0, bool v1Off = false,
             bool liveTiming = false, bool manualPreroll = false)
            : flags(legacyDefault)
            , asyncMode("VEDITOR_ASYNC_SEEK", optOut ? "0" : "1")
            , v1Mode("VEDITOR_V1_ASYNC_DECODE", v1Off ? "0" : "1")
            , path(file)
        {
            if (hardware) interopMode.emplace("VEDITOR_D3D11_INTEROP", "1");
            VideoPlayer::V1TestOptions options;
            options.forceSoftware = !hardware;
            options.capacity = capacity;
            options.manualTimers = manualTimers;
            options.asyncSeekOptIn = optIn;
            options.manualSeekDispatch = options.manualSeekDelivery = manualTimers;
            options.initialAsyncSeekGeneration = initial;
            if (!liveTiming) options.nowNs = [&] { return nowNs.load(); };
            options.audibleClockAt = [&](std::int64_t) { return mockClock; };
            if (manualPreroll) {
                options.asyncSeekPreroll = [&](auto completion) { preroll = std::move(completion); };
            }
            options.observe = [&](const playback::V1TraceEvent& v1) {
                if (v1.point == playback::V1TracePoint::WouldBlock) ++emptyRingRetries;
                if (v1.point == playback::V1TracePoint::Idle) {
                    Event event{Point::Acknowledge};
                    event.epoch = v1.epoch;
                    trace.observe(event);
                }
                if (v1.point == playback::V1TracePoint::Quiescing) {
                    Event event{Point::Revoke};
                    event.epoch = v1.epoch;
                    trace.observe(event);
                }
                if (v1.point == playback::V1TracePoint::Pop && v1.pollKind == playback::V1PollKind::Frame) {
                    Event event{Point::Consume};
                    event.epoch = v1.epoch;
                    event.sentinel = v1.sentinel;
                    trace.observe(event);
                }
            };
            options.observeAsyncSeek = [&](const Event& event) {
                trace.observe(event);
                if (onEvent) onEvent(event);
                if (event.point != Point::EnterCall || event.operation == Op::Retry)
                    trace.blockAt(event);
            };
            options.beforeWorkerDecode = [&](const playback::V1CancelToken& token) {
                Event event{Point::BeforeCall};
                event.epoch = token.epoch();
                trace.blockAt(event);
            };
            options.asyncSeekFault = [&](Fault fault) -> std::optional<int> {
                const std::lock_guard<std::mutex> lock(faultMutex);
                const auto found = faults.find(fault);
                return found == faults.end() ? std::nullopt : std::optional<int>(found->second);
            };
            options.seekFrame = [&](AVFormatContext* f, int stream, std::int64_t ts, int seekFlags) {
                trace.inCall(Op::Seek);
                return script.enabled ? script.seek(f, stream, ts) : av_seek_frame(f, stream, ts, seekFlags);
            };
            options.flushBuffers = [&](AVCodecContext* codec) {
                trace.inCall(Op::Flush);
                if (onCodecCall) onCodecCall(Op::Flush);
                if (!script.enabled) avcodec_flush_buffers(codec);
                return 0;
            };
            options.readFrame = [&](AVFormatContext* f, AVPacket* pkt) {
                if (std::this_thread::get_id() != trace.gui) {
                    trace.inCall(Op::Read);
                    if (f->interrupt_callback.callback
                        && f->interrupt_callback.callback(f->interrupt_callback.opaque)) return AVERROR_EXIT;
                }
                return script.enabled ? script.readFrame(pkt) : av_read_frame(f, pkt);
            };
            options.sendPacket = [&](AVCodecContext* codec, const AVPacket* pkt) {
                trace.inCall(Op::Send, !pkt);
                return script.enabled ? script.sendFrame(pkt) : avcodec_send_packet(codec, pkt);
            };
            options.receiveFrame = [&](AVCodecContext* codec, AVFrame* frame) {
                trace.inCall(Op::Receive);
                return script.enabled ? script.receive(frame) : avcodec_receive_frame(codec, frame);
            };
            options.transferFrame = [&](AVFrame* dst, const AVFrame* src, int transferFlags) {
                trace.inCall(Op::Transfer);
                if (onCodecCall) onCodecCall(Op::Transfer);
                if (!script.enabled || !script.hardware) return av_hwframe_transfer_data(dst, src, transferFlags);
                std::uint64_t tag = 0;
                if (src->opaque_ref && src->opaque_ref->size == sizeof(tag))
                    std::memcpy(&tag, src->opaque_ref->data, sizeof(tag));
                if (int(tag) == script.transferErrorAt) return AVERROR(EIO);
                return pattern(dst, int(tag), script.variant) ? 0 : AVERROR(ENOMEM);
            };
            options.copyFrameProps = [&](AVFrame* dst, const AVFrame* src) {
                trace.inCall(Op::CopyProps);
                return av_frame_copy_props(dst, src);
            };
            player.reset(new VideoPlayer(nullptr, options));
            player->m_proxyDivisor = 1;
            player->setPreviewMaxLongSide(0);
            player->setMuted(true);
            player->setGLAcceleration(hardware);
            if (hardware) {
                player->resize(900, 600);
                player->show();
                QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
            }
            QObject::connect(player.get(), &VideoPlayer::positionChanged, player.get(),
                [&](double seconds) { positions.push_back(seconds); }, Qt::DirectConnection);
            QObject::connect(player.get(), &VideoPlayer::frameComposited, player.get(),
                [&](const QImage& image) { composited.push_back(image); }, Qt::DirectConnection);
            if (!file.isEmpty()) player->loadFile(file);
            ready = file.isEmpty() || player->m_codecCtx;
            // NUT reports the last packet timestamp as duration, including
            // the deliberately nonzero clock start of these two fixtures.
            if (ready && (file.endsWith("phase5b-software.nut") || file.endsWith("phase5b-other.nut")))
                player->m_durationUs = 20000000;
            if (ready && hardware) {
                ready = player->glPreview()->isInteropAvailable()
                    && player->m_frame && player->m_frame->format == AV_PIX_FMT_D3D11;
            }
        }

        ~Case()
        {
            trace.release();
            player.reset();
        }

        void fault(Fault failure, std::optional<int> value = 1)
        {
            const std::lock_guard<std::mutex> lock(faultMutex);
            if (value) faults[failure] = *value;
            else faults.erase(failure);
        }

        VideoPlayer& p() { return *player; }
        Snapshot snapshot() { return p().v1SnapshotForTest(); }
        Generation gen() { return snapshot().asyncSeekGeneration; }

        bool ingress(int ms, bool precise = true)
        {
            REQUIRE(ready);
            const auto previous = gen();
            if (precise) p().seek(ms);
            else p().previewSeek(ms);
            REQUIRE(gen() > previous);
            return true;
        }

        void dispatch()
        {
            p().m_seekTimer->stop();
            p().performPendingSeek();
        }

        bool request(int ms, bool precise = true)
        {
            REQUIRE(ingress(ms, precise));
            dispatch();
            return trace.wait(Point::Dispatch, gen());
        }

        bool deliver(Generation generation, int stage)
        {
            REQUIRE(trace.wait(Point::Enqueue, generation, stage));
            REQUIRE(p().deliverAsyncSeekForTest(generation, stage));
            return true;
        }

        bool finish(Generation generation)
        {
            if (!trace.wait(Point::Enqueue, generation, 2)) return false;
            if (trace.count(Point::Enqueue, generation, 1) && !trace.count(Point::Submit, generation, 1))
                p().deliverAsyncSeekForTest(generation, 1);
            return deliver(generation, 2)
                && trace.wait(Point::Acknowledge, generation)
                && trace.until([&] { return !snapshot().asyncSeekBusy; });
        }

        bool finishWithCpuFallback(Generation generation)
        {
            REQUIRE(deliver(generation, 2));
            REQUIRE(trace.until([&] {
                return trace.count(Point::Submit, generation, 2)
                    || trace.count(Point::Enqueue, generation, 2) == 2;
            }));
            if (!trace.count(Point::Submit, generation, 2)) REQUIRE(deliver(generation, 2));
            REQUIRE(trace.count(Point::Submit, generation, 2) == 1);
            const auto selected = trace.first(Point::Selected, generation, 2);
            const auto submitted = trace.first(Point::Submit, generation, 2);
            return selected && submitted && selected->ptsUs == submitted->ptsUs && !submitted->hardware;
        }

        bool stage(Generation generation, int which, int id)
        {
            REQUIRE(deliver(generation, which));
            const auto event = trace.first(Point::Submit, generation, which);
            REQUIRE(event && event->sentinel == std::uint64_t(id) && event->ptsUs == frameUs(id));
            REQUIRE(event->serial && event->serial == snapshot().displaySerial);
            return true;
        }

        VideoPlayer::SeekPerfSample legacy(int ms, bool precise = true)
        {
            if (precise) p().seek(ms);
            else p().previewSeek(ms);
            dispatch();
            return p().lastSeekPerf();
        }
    };

    const auto committed = [](Case& c) {
        const auto s = c.snapshot();
        return std::make_tuple(s.sourceUs, s.timelineUs, s.activeEntry);
    };
    const auto noGuiDecode = [](Case& c, std::size_t from, Generation generation = 0) {
        for (const auto& item : c.trace.since(from)) {
            const auto& e = item.event;
            if (item.thread == c.trace.gui
                && (e.point == Point::EnterCall || e.point == Point::SeekInternal || e.point == Point::Wait)
                && (!generation || generation == e.generation)) return false;
        }
        return true;
    };
    const auto ordered = [](Case& c, std::size_t from, const std::vector<Predicate>& steps) {
        auto next = steps.begin();
        for (const auto& item : c.trace.since(from)) {
            if (next != steps.end() && (*next)(item.event)) ++next;
        }
        return next == steps.end();
    };
    const auto eventIs = [](Point point, Generation generation = 0) -> Predicate {
        return [=](const Event& e) { return e.point == point && (!generation || e.generation == generation); };
    };
    const auto exclusive = [](Case& c, std::size_t from = 0) {
        std::optional<Event> owner;
        for (const auto& item : c.trace.since(from)) {
            const auto& e = item.event;
            if (e.point == Point::Acquire) {
                if (owner || !e.cursor.decoderInstance) return false;
                owner = e;
            } else if (e.point == Point::Acknowledge && e.generation && owner) {
                if (e.generation != owner->generation) return false;
                owner.reset();
            } else if (e.point == Point::EnterCall && owner
                       && (item.thread == c.trace.gui || e.generation != owner->generation)) {
                return false;
            }
        }
        return !owner;
    };

    QTemporaryDir fixtures;
    const QString software = fixtures.filePath("phase5b-software.nut");
    const QString other = fixtures.filePath("phase5b-other.nut");
    const QString audio = fixtures.filePath("phase5b-clock.wav");
    const QString still = fixtures.filePath("phase5b-still.png");
    QImage rectangle(width, height, QImage::Format_RGB32);
    rectangle.fill(Qt::darkCyan);
    const bool fixturesReady = fixtures.isValid() && writeFixture(software, 0)
        && writeFixture(other, 1) && verifyFixture(software) && verifyFixture(other)
        && writeAudioFixture(audio) && rectangle.save(still);
    if (!fixturesReady) qWarning() << "[async-seek-phase5b] invalid lossless software fixture";

    const auto cpuOracle = [&](const QString& path, int ms, bool precise = true,
                               const QVector<PlaybackEntry>& sequence = {},
                               const QVector<VideoEffect>& effects = {}) {
        Case oracle(path, false, false, true);
        if (!oracle.ready) return QImage{};
        if (!sequence.isEmpty()) oracle.p().setSequence(sequence);
        if (!effects.isEmpty()) oracle.p().setPreviewEffects(effects, true);
        if (oracle.legacy(ms, precise).result != "ok") return QImage{};
        return oracle.p().currentPreviewPixels();
    };
    const auto warm = [&](Case& c, int ms = 6101, int id = 184) {
        REQUIRE(c.request(ms));
        const auto g = c.gen();
        REQUIRE(c.stage(g, 1, id / c.script.gop * c.script.gop));
        REQUIRE(c.stage(g, 2, id));
        REQUIRE(c.trace.wait(Point::Acknowledge, g));
        REQUIRE(c.trace.until([&] { return !c.snapshot().asyncSeekBusy; }));
        return true;
    };
    const auto enableLibrary = [](Case& c, EffectLibraryPanel& library) {
        auto* toggle = library.findChild<QCheckBox*>(QStringLiteral("EffectLibraryPreview"));
        REQUIRE(toggle);
        QObject::connect(&c.p(), &VideoPlayer::frameComposited, &library,
            [&](const QImage& image) { library.setThumbnailSource(image); }, Qt::DirectConnection);
        library.show();
        toggle->setChecked(true);
        c.p().setSpecialCompositeProvider({}, [&](qint64) { return library.previewEnabled(); });
        library.setThumbnailSource(c.p().currentPreviewPixels());
        return library.isVisible() && library.previewEnabled();
    };

    const auto g1 = [&] {
        for (const bool insideRead : {true, false}) {
            Case c(software, false, false, false, 1);
            REQUIRE(c.ready);
            c.trace.holdAt([=](const Event& e) {
                return insideRead ? e.point == Point::EnterCall && e.operation == Op::Read
                                  : e.point == Point::BeforeCall && e.epoch && !e.generation;
            });
            c.p().play();
            REQUIRE(c.trace.until([&] { return c.trace.entered(); }));
            const auto from = c.trace.mark();
            REQUIRE(c.ingress(6101));
            const auto g = c.gen();
            c.dispatch();
            int heartbeat = 0;
            QTimer::singleShot(0, &c.p(), [&] { ++heartbeat; });
            REQUIRE(c.trace.until([&] { return heartbeat == 1; }) && c.trace.entered());
            REQUIRE(c.trace.count(Point::Acquire, g) == 0);
            c.trace.release();
            REQUIRE(c.deliver(g, 1) && c.finish(g));
            REQUIRE(ordered(c, from, {eventIs(Point::Acknowledge), eventIs(Point::Acquire, g),
                eventIs(Point::Dispatch, g), eventIs(Point::Acknowledge, g)}));
            const auto acquire = c.trace.first(Point::Acquire, g);
            REQUIRE(acquire && acquire->packetIdentity);
            for (Op op : {Op::Seek, Op::Flush, Op::Read, Op::Send, Op::Receive}) {
                const auto list = c.trace.since(from);
                REQUIRE(std::any_of(list.begin(), list.end(), [&](const Observation& item) {
                    return item.actualCall && item.event.operation == op
                        && item.event.generation == g && item.thread != c.trace.gui
                        && item.event.packetIdentity == acquire->packetIdentity
                        && item.event.bindingIdentity == acquire->bindingIdentity
                        && item.event.cursor.decoderInstance == acquire->cursor.decoderInstance;
                }));
            }
            REQUIRE(noGuiDecode(c, from) && exclusive(c, from));
            c.player.reset();
        }
        return true;
    };

    const auto g2 = [&] {
        const auto cancel = [&](Op operation, Point boundary, bool tail, bool drain, bool again) {
            Case c(software);
            c.script.gop = 300;
            c.script.delayed = c.script.interleave = true;
            c.script.readAgain = c.script.sendAgain = again;
            c.script.emptyFirst = tail;
            c.script.hardware = operation == Op::Transfer || operation == Op::CopyProps;
            if (c.script.hardware) c.fault(Fault::PoolHeadroom, 0);
            c.script.enabled = true;
            const auto old = c.gen() + 1;
            c.trace.holdAt([=](const Event& e) {
                return e.generation == old && e.point == boundary && e.operation == operation
                    && (!drain || e.drain) && (!again || e.code == AVERROR(EAGAIN));
            });
            REQUIRE(c.request(tail || drain ? 20000 : 6101));
            REQUIRE(c.trace.until([&] { return c.trace.entered(); }));
            const auto at = c.trace.mark();
            REQUIRE(c.ingress(10101));
            const auto replacement = c.gen();
            c.dispatch();
            REQUIRE(c.trace.entered() && c.trace.count(Point::Acquire, replacement) == 0);
            c.trace.release();
            REQUIRE(c.trace.wait(Point::Acknowledge, old));
            REQUIRE(c.trace.count(Point::EnterCall, old, 0, at) == 0);
            REQUIRE(c.trace.count(Point::Enqueue, old, 0, at) == 0);
            REQUIRE(c.trace.count(Point::Acknowledge, old) == 1);
            REQUIRE(c.trace.count(Point::Cancelled, old) == 1 && c.snapshot().cursorUsable);
            if (operation == Op::Read && boundary == Point::EnterCall) {
                const auto after = c.trace.since(at);
                REQUIRE(std::any_of(after.begin(), after.end(), [=](const Observation& item) {
                    const auto& e = item.event;
                    return e.generation == old && e.point == Point::ExitCall
                        && e.operation == Op::Read && e.code == AVERROR_EXIT;
                }));
            }
            REQUIRE(ordered(c, at, {eventIs(Point::Revoke, old), eventIs(Point::Acknowledge, old),
                eventIs(Point::Acquire, replacement),
                [=](const Event& e) { return e.generation == replacement && e.point == Point::EnterCall && e.operation == Op::Seek; },
                [=](const Event& e) { return e.generation == replacement && e.point == Point::EnterCall && e.operation == Op::Flush; },
                eventIs(Point::ResetCursor, replacement), eventIs(Point::Selected, replacement)}));
            REQUIRE(c.finish(replacement));
            REQUIRE(c.trace.count(Point::ResetCursor, replacement) == 1);
            REQUIRE(exclusive(c));
            return true;
        };
        for (Op op : {Op::Seek, Op::Flush, Op::Read, Op::Send, Op::Receive, Op::Transfer,
                      Op::CopyProps, Op::Retry}) {
            REQUIRE(cancel(op, Point::BeforeCall, op == Op::Retry, false, false));
            if (op != Op::Retry)
                REQUIRE(cancel(op, Point::EnterCall, false, false, false));
        }
        REQUIRE(cancel(Op::Send, Point::EnterCall, false, true, false));
        REQUIRE(cancel(Op::Read, Point::ExitCall, false, false, true));
        return true;
    };

    const auto g3 = [&] {
        struct Selection {
            int ms, provisional, final;
            CursorScript::First first = CursorScript::First::Key;
            bool longGop = false, firstEmpty = false, bothEmpty = false;
        };
        using First = CursorScript::First;
        for (const auto& s : std::array<Selection, 11>{{
            {6101, 120, 184}, {4000, -1, 120}, {6101, -1, 184, First::Later},
            {6101, -1, 184, First::Unflagged}, {6101, -1, 184, First::Missing},
            {6101, 120, 184, First::BestEffort}, {6101, 120, 184, First::PtsOnly},
            {6101, 0, 184, First::Key, true}, {20000, 300, 599, First::Key, true},
            {20000, -1, 599, First::Key, true, true}, {20000, -1, -1, First::Key, true, true, true}
        }}) {
            Case c(software);
            c.script.gop = s.longGop ? 300 : 120;
            c.script.delayed = c.script.interleave = c.script.sendAgain = c.script.readAgain = s.longGop;
            c.script.first = s.first;
            c.script.emptyFirst = s.firstEmpty;
            c.script.emptyBoth = s.bothEmpty;
            c.script.enabled = true;
            if (s.provisional >= 0) {
                // Hold publication before the next Receive can reuse the scratch frame.
                c.trace.holdAt([](const Event& e) { return e.point == Point::Enqueue && e.stage == 1; });
            }
            REQUIRE(c.request(s.ms));
            const auto g = c.gen();
            if (s.provisional >= 0) {
                REQUIRE(c.trace.until([&] { return c.trace.entered(); }));
                REQUIRE(c.stage(g, 1, s.provisional));
                REQUIRE(c.trace.count(Point::Enqueue, g, 2) == 0 && c.trace.entered());
                c.trace.release();
            }
            if (s.final >= 0) REQUIRE(c.stage(g, 2, s.final));
            else REQUIRE(c.deliver(g, 2) && c.trace.count(Point::Failed, g) == 1
                         && c.trace.count(Point::Submit, g, 2) == 0);
            REQUIRE(c.trace.wait(Point::Acknowledge, g));
            if (s.firstEmpty && !s.bothEmpty) REQUIRE(c.trace.count(Point::Enqueue, g, 1) <= 1);
            else REQUIRE(c.trace.count(Point::Enqueue, g, 1) == (s.provisional >= 0 ? 1 : 0));
            const auto sample = c.p().lastSeekPerf();
            REQUIRE(sample.seekCalls == (s.firstEmpty ? 2 : 1));
            REQUIRE(sample.eofRetry == s.firstEmpty);
            if (s.firstEmpty) {
                const auto retry = c.trace.first(Point::EnterCall, g, 0);
                REQUIRE(retry && sample.requestedUs == 20000000);
                const auto list = c.trace.since();
                REQUIRE(std::any_of(list.begin(), list.end(), [g](const Observation& item) {
                    const auto& e = item.event;
                    return e.generation == g && e.point == Point::EnterCall && e.operation == Op::Seek
                        && qAbs(e.positionUs - frameUs(599)) <= 1;
                }));
            }
        }
        return true;
    };

    const auto refsWithinBudget = [](Case& c, std::size_t from = 0) {
        std::map<std::uintptr_t, int> live;
        int gui = 0, worker = 0;
        for (const auto& item : c.trace.since(from)) {
            const auto& e = item.event;
            if (e.hardware && (e.point == Point::SeedPush || e.point == Point::SeedAdopt)) return false;
            if (!e.hardware || (e.point != Point::FrameRetain && e.point != Point::FrameRelease)) continue;
            auto& refs = live[e.identity];
            const int delta = e.point == Point::FrameRetain ? 1 : -1;
            refs += delta;
            (e.guiHeld ? gui : worker) += delta;
            if (!e.identity || refs < 0 || gui < 0 || worker < 0 || gui > 3 || worker > 2) return false;
        }
        return gui == 0 && worker == 0;
    };

    const auto g4 = [&] {
        for (int spare : {0, 1, 5}) {
            Case c(software);
            c.script.hardware = true;
            c.script.enabled = true;
            c.fault(Fault::PoolHeadroom, spare);
            const auto oracle = cpuOracle(software, 9901);
            Generation previous = 0;
            for (int i = 0; i < 100; ++i) {
                REQUIRE(c.request(i % 2 == 0 ? 4100 : 9901));
                const auto g = c.gen();
                REQUIRE(c.trace.wait(Point::Enqueue, g, 2));
                REQUIRE(c.trace.wait(Point::Acknowledge, g));
                const auto s = c.snapshot();
                REQUIRE(s.pendingAsyncRequests <= 1 && s.stagePayloads <= 2
                    && s.guiHwRefs <= 3 && s.workerHwRefs <= 2);
                if (previous) REQUIRE(c.trace.count(Point::Drop, previous) > 0 && *c.script.live <= 5);
                if (spare < 2) {
                    const auto selected = c.trace.first(Point::Selected, g, 2);
                    REQUIRE(selected && !selected->hardware);
                }
                previous = g;
            }
            REQUIRE(c.stage(previous, 1, 240));
            REQUIRE(equalPixels(cpuOracle(software, 8000), c.p().currentPreviewPixels()));
            const auto provisional = c.trace.first(Point::Submit, previous, 1);
            REQUIRE(c.stage(previous, 2, 298));
            const auto final = c.trace.first(Point::Submit, previous, 2);
            REQUIRE(provisional && final && provisional->identity && final->identity
                && provisional->identity != final->identity && provisional->serial < final->serial);
            REQUIRE(equalPixels(oracle, c.p().currentPreviewPixels()));
            c.player.reset();
            REQUIRE(*c.script.live == 0 && refsWithinBudget(c));
        }
        return true;
    };

    const auto g5 = [&] {
        for (const bool coarseLast : {true, false}) {
            Case c(software);
            c.script.enabled = true;
            const auto before = c.trace.mark();
            REQUIRE(c.ingress(coarseLast ? 6101 : 7900, coarseLast));
            const auto discarded = c.gen();
            REQUIRE(c.ingress(coarseLast ? 7900 : 6101, !coarseLast));
            const auto g = c.gen();
            REQUIRE(g > discarded && c.trace.count(Point::Dispatch, 0, 0, before) == 0);
            const auto positions = c.positions.size();
            c.dispatch();
            if (!coarseLast) REQUIRE(c.stage(g, 1, 120));
            REQUIRE(c.stage(g, 2, coarseLast ? 120 : 184));
            REQUIRE(c.trace.wait(Point::Acknowledge, g));
            REQUIRE(c.trace.count(Point::Dispatch, 0, 0, before) == 1);
            REQUIRE(c.trace.count(Point::Submit, g, 1) == (coarseLast ? 0 : 1));
            REQUIRE(c.positions.size() == positions + 1);
            if (coarseLast) REQUIRE(c.trace.count(Point::Selected, g) == 1
                && c.trace.count(Point::WarmReserve, g) == 0 && c.p().lastSeekPerf().frames == 1);
        }
        {
            Case c(software);
            c.trace.holdAt([](const Event& e) { return e.point == Point::EnterCall && e.operation == Op::Receive; });
            REQUIRE(c.request(6101));
            const auto a = c.gen();
            REQUIRE(c.trace.until([&] { return c.trace.entered(); }));
            REQUIRE(c.ingress(10101) && c.trace.count(Point::Revoke, a) == 1);
            REQUIRE(c.trace.count(Point::Dispatch, c.gen()) == 0);
            c.trace.release();
            REQUIRE(c.trace.wait(Point::Acknowledge, a));
        }
        const auto maximum = std::numeric_limits<Generation>::max();
        Case c(software, false, false, false, 3, true, true, maximum - 1);
        REQUIRE(c.request(6101) && c.gen() == maximum && c.finish(maximum));
        const auto mark = c.trace.mark();
        REQUIRE(c.legacy(10101).result == "ok");
        REQUIRE(c.trace.count(Point::Dispatch, 0, 0, mark) == 0 && c.gen() == maximum);
        return true;
    };

    enum class Transport { Paused, Playing, PlayWaiting };
    const auto failedFinal = [&](std::optional<Fault> fault, Transport transport,
                                 bool backup, bool fatal, bool stage1, bool initialSeekError = false) {
        Case c(software);
        const auto oldCoordinates = committed(c);
        const auto oldImage = c.p().currentPreviewPixels();
        c.script.enabled = true;
        c.script.emptyBoth = !fault && !fatal;
        c.script.receiveError = fatal && !initialSeekError;
        if (initialSeekError) c.script.seekError = AVERROR(EIO);
        if (!backup) c.fault(Fault::RetainCommittedDisplay, 0);
        if (stage1) c.trace.holdAt([](const Event& e) {
            return e.point == Point::Enqueue && e.stage == 1;
        });
        if (fault && !stage1) c.fault(*fault);
        if (transport == Transport::Playing) {
            c.p().play();
            REQUIRE(c.snapshot().playing);
        }
        REQUIRE(c.ingress(6101));
        if (transport == Transport::PlayWaiting) {
            c.p().play();
            REQUIRE(c.snapshot().playStartPending && !c.snapshot().playing);
        }
        c.dispatch();
        const auto g = c.gen();
        const auto from = c.trace.mark();
        int reentrantPauses = 0;
        QMetaObject::Connection reenter;
        const auto disconnect = qScopeGuard([&] { QObject::disconnect(reenter); });
        if (fatal) {
            reenter = QObject::connect(&c.p(), &VideoPlayer::stateChanged, &c.p(), [&](bool playing) {
                if (!playing && ++reentrantPauses == 1) c.p().deliverAsyncSeekForTest(g, 2);
            }, Qt::DirectConnection);
        }
        QImage provisional;
        std::uint64_t provisionalSerial = 0;
        if (stage1) {
            REQUIRE(c.stage(g, 1, 120));
            provisional = c.p().currentPreviewPixels();
            provisionalSerial = c.snapshot().displaySerial;
            REQUIRE(!provisional.isNull());
            if (fault) c.fault(*fault);
            c.trace.release();
        }
        REQUIRE(c.deliver(g, 2));
        c.p().deliverAsyncSeekForTest(g, 2);
        const auto failure = c.trace.first(Point::Failed, g);
        REQUIRE(failure && c.trace.count(Point::Failed, g) == 1);
        REQUIRE(c.p().lastSeekPerf().result == "failed" && committed(c) == oldCoordinates);
        const int pauses = fatal || transport != Transport::Paused ? 1 : 0;
        REQUIRE(c.trace.count(Point::Pause, 0, 0, from) == pauses);
        REQUIRE(c.trace.count(Point::Preserve, 0, 0, from) == 0);
        REQUIRE(c.trace.count(Point::MixerStop, 0, 0, from) == (fatal ? 1 : 0));
        if (pauses && !fatal) {
            const auto pause = c.trace.first(Point::Pause, 0, 0, from);
            REQUIRE(pause && pause->busy);
        }
        REQUIRE(c.p().m_v1Invalid == fatal && !c.snapshot().playing && !c.snapshot().playStartPending);
        REQUIRE(equalPixels(c.p().currentPreviewPixels(), stage1 && !backup ? provisional : oldImage));
        if (stage1) REQUIRE(backup ? c.snapshot().displaySerial > provisionalSerial
                                   : c.snapshot().displaySerial == provisionalSerial);
        if (fatal) {
            REQUIRE(reentrantPauses == 1);
            REQUIRE(failure->code == AVERROR(EIO));
            REQUIRE(failure->errorStage == (initialSeekError ? playback::V1ErrorStage::Seek
                                                             : playback::V1ErrorStage::Receive));
        } else if (stage1) {
            REQUIRE(c.snapshot().asyncCursorDirty && !c.snapshot().hasLookahead && !c.snapshot().handedBack);
        }
        REQUIRE(c.trace.wait(Point::Acknowledge, g));
        c.script.enabled = false;
        if (fault) c.fault(*fault, std::nullopt);
        c.fault(Fault::RetainCommittedDisplay, std::nullopt);
        if (fatal) {
            REQUIRE(c.legacy(4101).result == "ok" && !c.p().m_v1Invalid);
        } else {
            REQUIRE(c.request(4101) && c.finish(c.gen()));
        }
        return true;
    };

    const auto g6 = [&] {
        for (const int stage : {1, 2}) {
            for (const bool afterB : {false, true}) {
                Case c(software);
                REQUIRE(c.request(6101));
                const auto a = c.gen();
                REQUIRE(c.trace.wait(Point::Enqueue, a, stage));
                REQUIRE(c.request(10101));
                const auto b = c.gen();
                if (afterB) REQUIRE(c.deliver(b, 1) && c.finish(b));
                const auto state = committed(c);
                const auto sample = sampleFields(c.p().lastSeekPerf());
                const auto before = c.snapshot();
                const auto pixels = c.p().currentPreviewPixels();
                const auto notifications = c.composited.size();
                const auto positions = c.positions.size();
                const auto from = c.trace.mark();
                c.p().deliverAsyncSeekForTest(a, stage);
                const auto after = c.snapshot();
                REQUIRE(state == committed(c) && sample == sampleFields(c.p().lastSeekPerf())
                    && before.displaySerial == after.displaySerial && before.retryTicket == after.retryTicket
                    && before.deadlineToken == after.deadlineToken && c.composited.size() == notifications
                    && c.positions.size() == positions && equalPixels(pixels, c.p().currentPreviewPixels()));
                for (Point p : {Point::Pause, Point::MixerStop, Point::MixerSeek, Point::Deadline, Point::Submit})
                    REQUIRE(c.trace.count(p, 0, 0, from) == 0);
                if (!afterB) REQUIRE(c.deliver(b, 1) && c.finish(b));
                c.p().deliverAsyncSeekForTest(b, 2);
                c.p().deliverAsyncSeekForTest(b, 1);
                REQUIRE(c.trace.count(Point::Submit, b, 1) == 1 && c.trace.count(Point::Submit, b, 2) == 1);
            }
        }
        for (int action = 0; action < 4; ++action) {
            Case c(software);
            if (action == 0 || action == 3) c.p().setGLAcceleration(true);
            if (action == 1) c.p().play();
            REQUIRE(c.request(6101));
            const auto a = c.gen();
            REQUIRE(c.trace.wait(Point::Enqueue, a, 2));
            int callbacks = 0;
            const auto reenter = [&] {
                if (++callbacks != 1) return;
                if (action == 0) c.p().seek(10101);
                if (action == 1) c.p().pause();
                if (action == 2) c.p().setSequence({entry(software, 0, 9, 1)});
                if (action == 3) c.player.reset();
            };
            const auto connection = action == 0 || action == 3
                ? QObject::connect(&c.p(), &VideoPlayer::aboutToDisplayGlFrame, &c.p(), reenter, Qt::DirectConnection)
                : QObject::connect(&c.p(), &VideoPlayer::positionChanged, &c.p(), reenter, Qt::DirectConnection);
            const auto disconnect = qScopeGuard([&] { QObject::disconnect(connection); });
            c.p().deliverAsyncSeekForTest(a, 2);
            REQUIRE(callbacks >= 1);
            if (action == 3) REQUIRE(!c.player && c.trace.count(Point::CodecClose) >= 1);
            else if (action == 0) {
                REQUIRE(c.gen() > a && c.p().lastSeekPerf().sourceUs != 6101000);
                c.dispatch();
                REQUIRE(c.finish(c.gen()));
            }
            REQUIRE(c.trace.count(Point::Deadline, a) == 0 && c.trace.count(Point::MixerStop, a) == 0);
        }
        REQUIRE(failedFinal({}, Transport::Paused, true, true, true));
        for (auto transport : {Transport::Paused, Transport::Playing, Transport::PlayWaiting}) {
            for (bool backup : {true, false})
                REQUIRE(failedFinal(Fault::Present, transport, backup, false, true));
        }
        return true;
    };

    const auto g7 = [&] {
        for (const auto speed : {1., 2.}) {
            const QVector<PlaybackEntry> sequence{entry(software, 10, speed == 1. ? 20 : 19, 2, speed)};
            const int ms = speed == 1. ? 14101 : 12051;
            const int keyMs = speed == 1. ? 12000 : 11000;
            const auto keyPixels = cpuOracle(software, keyMs, true, sequence);
            const auto finalPixels = cpuOracle(software, ms, true, sequence);
            for (const bool playing : {false, true}) {
                Case c(software, false, false, false, 3, true, true, 0, false, false, true);
                REQUIRE(c.ready);
                c.p().setSequence(sequence);
                c.p().setAudioSequence({entry(audio, 0, 25)});
                if (playing) {
                    c.p().play();
                    REQUIRE(c.snapshot().playing);
                    c.p().setMuted(false);
                    c.mockClock = {10100000, 10100000, c.nowNs.load(), 10140000, 7, 3, true, true};
                }
                c.trace.holdAt([](const Event& e) { return e.point == Point::Enqueue && e.stage == 1; });
                REQUIRE(c.request(ms));
                const auto g = c.gen();
                REQUIRE(c.trace.until([&] { return c.trace.entered(); }));
                const auto exclusions = [&] {
                    auto& p = c.p();
                    const auto s = c.snapshot();
                    const auto cache = p.m_frameCache.stats();
                    return std::make_tuple(committed(c), p.m_lastDecodedFramePtsUs, p.m_lastFrameTimestamp,
                        p.m_v1Current.sentinel, p.m_v1Current.epoch, p.m_v1Current.width, p.m_v1Current.height,
                        p.m_deliveredPtsUs, p.m_unreachedSyncUs, p.m_lastWindowSyncPlayheadUs,
                        p.m_lastWindowSyncEntry, p.m_ptsPeriodNs, p.m_lastRawFrameDurationNs,
                        p.m_frame ? p.m_frame->pts : AV_NOPTS_VALUE,
                        p.m_frame ? p.m_frame->buf[0] : nullptr,
                        s.deadlineToken, s.deadlineNs, s.lastSyncAdjustNs, s.retryTicket,
                        p.m_avSync.inStartupGuard(c.nowNs.load(), c.mockClock),
                        p.m_mixer->masterClockUs(), p.m_mixer->audibleClockSnapshot().generation,
                        p.m_perfClockReads, p.m_perfAudioReads, p.m_perfRefreshes,
                        cache.hits, cache.misses, cache.bytes, cache.count, c.positions.size(),
                        sampleFields(p.lastSeekPerf()));
                };
                const auto before = exclusions();
                REQUIRE(c.stage(g, 1, 120));
                REQUIRE(equalPixels(keyPixels, c.p().currentPreviewPixels()));
                REQUIRE(before == exclusions() && c.trace.entered());
                REQUIRE(c.trace.count(Point::MixerSeek, g) == 0 && c.trace.count(Point::Deadline, g) == 0
                    && c.trace.count(Point::PlaybackTick, g) == 0);
                if (playing) REQUIRE(!c.p().audioMixer()->audibleClockSnapshot().validForSync);
                c.trace.release();
                REQUIRE(c.stage(g, 2, 184));
                REQUIRE(equalPixels(finalPixels, c.p().currentPreviewPixels()));
                REQUIRE(committed(c) == std::make_tuple(std::int64_t(speed == 1. ? 6101000 : 6102000),
                                                        std::int64_t(ms) * 1000, 0));
                const auto seek = c.trace.first(Point::MixerSeek, g);
                REQUIRE(seek && seek->precise && seek->positionUs == std::int64_t(ms) * 1000
                    && c.trace.count(Point::MixerSeek, g) == 1);
                REQUIRE(ordered(c, 0, {eventIs(Point::Submit, g), eventIs(Point::MixerSeek, g)}));
                if (playing) {
                    REQUIRE(c.trace.until([&] { return bool(c.preroll); }));
                    const auto preroll = c.trace.first(Point::Preroll, g);
                    REQUIRE(preroll && preroll->positionUs == std::int64_t(ms) * 1000
                        && c.trace.count(Point::Deadline, g) == 0);
                    c.mockClock = {std::int64_t(ms) * 1000, std::int64_t(ms) * 1000,
                        c.nowNs.load(), std::int64_t(ms) * 1000 + 40000, 8, 3, true, true};
                    const auto complete = std::exchange(c.preroll, {});
                    complete(AudioMixer::PrerollResult::Ready);
                    REQUIRE(c.trace.wait(Point::Deadline, g));
                    REQUIRE(c.trace.count(Point::MixerPause, g) == 1 && c.trace.count(Point::MixerPlay, g) == 1);
                } else REQUIRE(!c.snapshot().playing && c.trace.count(Point::Deadline, g) == 0);
                REQUIRE(c.request(ms, false) && c.finish(c.gen()));
                const auto scrub = c.trace.first(Point::MixerSeek, c.gen());
                REQUIRE(scrub && !scrub->precise && scrub->positionUs == std::int64_t(ms) * 1000);
            }
        }
        Case standalone(software);
        REQUIRE(warm(standalone));
        return standalone.trace.count(Point::MixerSeek, standalone.gen()) == 0;
    };

    const auto g8 = [&] {
        {
            // Isolate registry forcing from the V1 switch and manual timers.
            Case c(software, false, true, false, 3, false);
            REQUIRE(playback::legacyAsyncSeekSelftest.load() && !playback::legacySelftest.load());
            REQUIRE(c.ready && c.p().m_v1Enabled && !c.p().m_v1Options.manualTimers);
            const auto old = c.p().lastSeekPerf().requestId;
            const auto immediate = c.legacy(6101);
            REQUIRE(immediate.requestId > old && immediate.result == "ok" && immediate.seekCalls == 1
                && c.trace.count(Point::Dispatch) == 0);
        }
        const auto compare = [&](Case& c, Case& oracle, int ms, bool precise = true) {
            const auto from = c.trace.mark();
            const auto expected = oracle.legacy(ms, precise);
            const auto actual = c.legacy(ms, precise);
            const auto a = c.p().currentPreviewPixels();
            const auto b = oracle.p().currentPreviewPixels();
            return c.trace.count(Point::Dispatch, 0, 0, from) == 0
                && actual.result == expected.result && actual.route == expected.route
                && actual.sourceUs == expected.sourceUs && actual.decodedUs == expected.decodedUs
                && actual.seekCalls == expected.seekCalls && committed(c) == committed(oracle)
                && ((a.isNull() && b.isNull()) || equalPixels(a, b));
        };
        for (int mode = 0; mode < 5; ++mode) {
            Case c(software, false, false, mode == 0, 3, true, mode != 1, 0, mode == 2);
            REQUIRE(c.ready);
            if (mode == 3) c.fault(Fault::Admission, 0);
            if (mode == 4) c.fault(Fault::CursorAdapter, 0);
            const auto mark = c.trace.mark();
            c.p().seek(6101);
            c.p().previewSeek(7900);
            c.dispatch();
            const auto actual = c.p().lastSeekPerf();
            REQUIRE(actual.result == "ok" && actual.seekCalls == 1
                && c.trace.count(Point::Dispatch, 0, 0, mark) == 0);
            if (mode == 0) REQUIRE(actual.precise);
        }
        for (const QString& path : {audio, still}) {
            Case c(path);
            Case oracle(path, false, false, true);
            REQUIRE(compare(c, oracle, 1100) && compare(c, oracle, 1100)
                && compare(c, oracle, 0));
        }
        for (int kind = 0; kind < 5; ++kind) {
            Timeline timeline;
            ClipInfo media;
            media.filePath = software;
            media.duration = media.outPoint = 8.;
            TimelineSequence child;
            child.id = child.name = QStringLiteral("phase5b-child");
            child.videoTracks = {{media}};
            child.audioTracks = {{}};
            TimelineSequence root;
            root.id = root.name = QStringLiteral("phase5b-root");
            root.audioTracks = {{}};
            auto clip = media;
            if (kind == 0) {
                clip.sequenceRefId = child.id;
                clip.filePath = timeline_nesting::sequenceClipFilePath(child.id);
            }
            if (kind == 1) clip.shapes = {Shape{}};
            if (kind == 2) clip.filePath = extgen::buildGeneratorUri({});
            if (kind == 3) clip.timeRemapCurve.keys = {{0., 0.}, {8., 4.}};
            if (kind == 4) clip.effects = {VideoEffect::createEcho()};
            root.videoTracks = {{clip}};
            timeline.setSequences({root, child}, root.id);
            Case c(software);
            Case oracle(software, false, false, true);
            for (auto* player : {&c.p(), &oracle.p()}) {
                player->glPreview()->setTimeline(&timeline);
                player->setSequence(timeline.computePlaybackSequence());
            }
            REQUIRE(compare(c, oracle, 6101) && compare(c, oracle, 6101) && compare(c, oracle, 0));
        }
        for (int route = 0; route < 8; ++route) {
            const QString path = route == 0 ? QString{} : software;
            Case c(path);
            Case oracle(path, false, false, true);
            for (auto* check : {&c, &oracle}) {
                auto clip = entry(software, 0, 8);
                if (route == 1) check->p().setSequence({clip, entry(software, 12, 20)});
                if (route == 2) check->p().setSequence({clip}, {true});
                if (route == 3) {
                    auto top = clip;
                    top.sourceTrack = 1;
                    check->p().setSequence({clip, top});
                }
                if (route == 4) {
                    clip.sourceTrack = 1;
                    check->p().setSequence({clip});
                }
                if (route == 5) {
                    check->p().setSequence({clip});
                    speedramp::SpeedRamp ramp;
                    ramp.keyframes = {{0, .5}, {8000000, 1.5}};
                    check->p().setSpeedRamps({ramp});
                }
                if (route == 6) {
                    check->p().setPlaybackSpeed(-1.);
                }
                if (route == 7) {
                    check->p().setSequence({clip});
                    check->p().setSpecialCompositeProvider([&](qint64) {
                        QImage image(320, 180, QImage::Format_RGB32);
                        image.fill(Qt::red);
                        return image;
                    }, [](qint64) { return true; });
                }
            }
            const int t = route == 1 ? 10101 : 6101;
            for (int ms : {t, t, route == 1 ? 8000 : 0})
                REQUIRE(compare(c, oracle, ms));
        }
        for (bool pooled : {false, true}) {
            Case c(software);
            Case oracle(software, false, false, true);
            const auto next = entry(other, 10, 20, 2);
            for (auto* test : {&c, &oracle}) {
                test->p().setSequence({entry(software, 0, 10), next});
                if (pooled) REQUIRE(test->p().acquireDecoderForClip(next));
            }
            REQUIRE(compare(c, oracle, 14101, false));
            REQUIRE(c.p().lastSeekPerf().result == "suppressed" && c.p().m_loadedFilePath == software);
            REQUIRE(compare(c, oracle, 14101) && c.p().m_loadedFilePath == other);
        }
        for (bool scopes : {false, true}) {
            Case c(software);
            c.p().setScopesVisible(scopes);
            c.p().setSequence({entry(software, 0, 10), entry(software, 10, 20, 2)});
            REQUIRE(c.request(14101) && c.deliver(c.gen(), 1) && c.finish(c.gen()));
            REQUIRE(c.snapshot().activeEntry == 1 && c.snapshot().sourceUs == 6101000);
            const auto from = c.trace.mark();
            REQUIRE(c.legacy(14101).result == "ok" && c.p().lastSeekPerf().seekCalls == 0);
            REQUIRE(c.trace.count(Point::Dispatch, 0, 0, from) == 0);
            REQUIRE(c.request(15101) && c.deliver(c.gen(), 1));
            c.p().seek(15101);
            c.dispatch();
            REQUIRE(c.trace.wait(Point::Dispatch, c.gen()) && c.finish(c.gen()));
            for (auto identity : {Fault::MappingIdentity, Fault::DecoderIdentity}) {
                REQUIRE(c.request(14101));
                const auto g = c.gen();
                REQUIRE(c.trace.wait(Point::Enqueue, g, 2));
                const auto before = committed(c);
                c.fault(identity, 1);
                c.p().deliverAsyncSeekForTest(g, 2);
                REQUIRE(committed(c) == before && c.trace.count(Point::Drop, g) > 0);
                c.fault(identity, std::nullopt);
            }
        }
        return true;
    };

    const auto g9 = [&] {
        using Action = std::function<void(Case&)>;
        const std::vector<Action> barriers{
            [](Case& c) { c.p().stepForward(); }, [](Case& c) { c.p().stepBackward(); },
            [](Case& c) { c.p().stop(); }, [](Case& c) { c.p().setPlaybackSpeed(2.); },
            [](Case& c) { speedramp::SpeedRamp ramp; ramp.keyframes = {{0, .5}, {20000000, 1.5}};
                          c.p().setSpeedRamps({ramp}); },
            [](Case& c) { c.p().loadFile(c.path); }, [](Case& c) { c.p().loadFile(QString{}); },
            [](Case& c) { c.p().resetDecoder(); }, [](Case& c) { c.player.reset(); },
            [](Case& c) { c.p().setSequence({entry(c.path, 0, 12, 1)}); },
            [](Case& c) { c.p().setGLAcceleration(true); },
            [](Case& c) {
                QSettings settings("VSimpleEditor", "Preferences");
                const auto previous = settings.value("proxyDivisor");
                const auto restore = qScopeGuard([&] {
                    if (previous.isValid()) settings.setValue("proxyDivisor", previous);
                    else settings.remove("proxyDivisor");
                });
                c.p().setProxyDivisor(2);
            },
            [](Case& c) { c.p().applyPlaybackQualityChanged(); },
            [](Case& c) { c.p().advanceToEntry(1, true); },
            [](Case& c) { c.p().tryPromotePoolDecoderTo(1); },
            [](Case& c) { c.p().syncDecoderToPlayheadIfBehind(true); },
            [](Case& c) { c.p().nextDecodedSourceUsForTest(); },
            [](Case& c) { c.p().refreshDisplayedFrame(); }
        };
        for (const auto& barrier : barriers) {
            Case c(software);
            REQUIRE(c.ready);
            const auto next = entry(other, 10, 20);
            c.p().setSequence({entry(software, 0, 10), next});
            REQUIRE(c.p().acquireDecoderForClip(next));
            c.trace.holdAt([](const Event& e) {
                return e.point == Point::EnterCall && e.operation == Op::Receive && e.sentinel == 121;
            });
            REQUIRE(c.request(6101));
            const auto g = c.gen();
            REQUIRE(c.trace.wait(Point::Enqueue, g, 1) && c.trace.until([&] { return c.trace.entered(); }));
            const auto from = c.trace.mark();
            std::atomic_bool sawRevoke{false};
            std::thread release([&] {
                std::unique_lock<std::mutex> lock(c.trace.mutex);
                sawRevoke = c.trace.changed.wait_for(lock, watchdog, [&] {
                    const auto& events = c.trace.events;
                    return std::any_of(events.begin() + from, events.end(), [&](const Observation& item) {
                        return item.event.point == Point::Revoke && item.event.generation == g;
                    });
                });
                lock.unlock();
                c.trace.release();
            });
            barrier(c);
            release.join();
            REQUIRE(sawRevoke && c.trace.wait(Point::Acknowledge, g));
            bool acknowledged = false;
            for (const auto& item : c.trace.since(from)) {
                if (item.event.point == Point::Acknowledge && item.event.generation == g) acknowledged = true;
                if (item.event.point == Point::CodecClose
                    || (item.event.point == Point::EnterCall && item.thread == c.trace.gui)) REQUIRE(acknowledged);
                if (item.event.generation == g)
                    REQUIRE(item.event.point != Point::EnterCall && item.event.point != Point::Submit);
            }
            if (c.player) {
                c.p().deliverAsyncSeekForTest(g, 1);
                REQUIRE(!c.snapshot().playing && c.trace.count(Point::Submit, g) == 0);
            }
        }
        for (int path = 0; path < 4; ++path) {
            Case c(software);
            if (path == 0) REQUIRE(c.ingress(6101, false));
            else REQUIRE(c.request(6101));
            const auto old = c.gen();
            if (path == 0) c.p().startPlayback(false);
            if (path == 1) c.p().togglePlay();
            if (path >= 2) {
                REQUIRE(c.stage(old, 1, 120));
                const auto serial = c.snapshot().displaySerial;
                const auto coordinates = committed(c);
                const auto before = c.trace.mark();
                const bool seekTimer = c.p().m_seekTimer->isActive();
                if (path == 2) c.p().pause();
                else c.p().setScopesVisible(true);
                c.p().driveV1TickForTest(VideoPlayer::V1TestTick::PendingSeekWindow);
                c.p().playbackTimeout(c.snapshot().retryTicket);
                c.p().armV1Retry();
                c.p().admitV1();
                c.p().scheduleNextFrame();
                REQUIRE(!c.p().interopEligible(c.snapshot().timelineUs, false));
                REQUIRE(c.gen() == old && c.p().m_seekTimer->isActive() == seekTimer
                    && c.snapshot().displaySerial == serial && committed(c) == coordinates);
                REQUIRE(noGuiDecode(c, before) && c.trace.count(Point::Preserve, 0, 0, before) == 0);
                REQUIRE(!c.snapshot().retryArmed && !c.snapshot().regularTimerArmed && !c.snapshot().activeEpoch);
            }
            c.dispatch();
            const auto g = c.gen();
            REQUIRE(c.finish(g));
            if (path < 2) {
                REQUIRE(c.trace.wait(Point::Deadline, g));
                REQUIRE(c.trace.count(Point::PlayAccepted) == 1 && c.trace.count(Point::Deadline, g) == 1);
            } else REQUIRE(c.trace.count(Point::Deadline, g) == 0 && !c.snapshot().playing);
        }
        {
            Case c(software, false, false, false, 3, true, true, 0, false, false, true);
            REQUIRE(c.ready);
            c.p().setSequence({entry(software, 0, 10), entry(software, 10, 20, 2)});
            c.p().setAudioSequence({entry(audio, 0, 25)});
            c.p().setMuted(false);
            // Exercise the re-anchor used by startPlayback Fix L/M.
            c.p().m_timelinePositionUs = 14101000;
            REQUIRE(c.p().m_activeEntry == 0);
            c.p().startPlayback(false);
            REQUIRE(c.gen() && c.finish(c.gen()));
            const auto g = c.gen();
            REQUIRE(c.trace.until([&] { return bool(c.preroll); }));
            const auto preroll = c.trace.first(Point::Preroll, g);
            REQUIRE(preroll && preroll->positionUs == 14101000 && !c.snapshot().playing);
            std::exchange(c.preroll, {})(AudioMixer::PrerollResult::Ready);
            REQUIRE(c.trace.wait(Point::Deadline, g) && c.trace.count(Point::Deadline, g) == 1);
            REQUIRE(c.trace.count(Point::PlayAccepted) == 1 && c.snapshot().activeEntry == 1);
        }
        return true;
    };

    const auto g10 = [&] {
        for (std::size_t capacity : {1, 3}) {
            for (int playMode = 0; playMode < 6; ++playMode) {
                Case c(software, false, false, false, capacity);
                c.script.enabled = true;
                if (playMode == 2) c.p().play();
                if (playMode == 3) c.fault(Fault::WarmAdmission, 0);
                if (playMode == 4) c.fault(Fault::SeedWorkerBusy);
                if (playMode == 5) c.fault(Fault::InlineConsumer);
                if (playMode == 0) {
                    c.trace.holdAt([](const Event& e) {
                        return e.warm && e.point == Point::EnterCall && e.operation == Op::Receive;
                    });
                }
                REQUIRE(c.request(6101));
                const auto g = c.gen();
                REQUIRE(c.stage(g, 1, 120) && c.stage(g, 2, 184));
                if (playMode == 0) {
                    REQUIRE(c.trace.until([&] { return c.trace.entered(); }));
                    c.p().play();
                    const auto serial = c.snapshot().displaySerial;
                    c.p().driveV1TickForTest(VideoPlayer::V1TestTick::Regular);
                    REQUIRE(c.trace.entered() && !c.snapshot().playing
                        && c.snapshot().displaySerial == serial && c.trace.count(Point::MixerPlay, g) == 0);
                    c.trace.release();
                }
                if (playMode == 1 || playMode >= 4) {
                    REQUIRE(c.trace.wait(Point::Acknowledge, g));
                    REQUIRE(c.snapshot().handedBack == capacity);
                    std::uint64_t successor = 185;
                    for (const auto& item : c.trace.since()) {
                        const auto& e = item.event;
                        if (e.point == Point::SeedPush) REQUIRE(e.sentinel == successor++ && !e.hardware);
                    }
                    REQUIRE(successor == 185 + capacity);
                }
                if (playMode != 0 && playMode != 2) c.p().play();
                REQUIRE(c.trace.wait(Point::Deadline, g));
                const auto from = c.trace.mark();
                const int emptyRetries = c.emptyRingRetries.load();
                c.nowNs += 34000000;
                c.p().driveV1TickForTest(VideoPlayer::V1TestTick::Regular);
                const auto first = c.trace.first(Point::SeedPop, g);
                const auto consumed = first ? first : c.trace.first(Point::Consume, 0, 0, from);
                REQUIRE(consumed && consumed->sentinel == 185);
                REQUIRE(noGuiDecode(c, from) && !c.snapshot().retryArmed && c.emptyRingRetries == emptyRetries);
                if (playMode == 5) {
                    for (std::size_t i = 1; i < capacity; ++i) {
                        c.nowNs += 33333333;
                        c.p().driveV1TickForTest(VideoPlayer::V1TestTick::Regular);
                    }
                    REQUIRE(noGuiDecode(c, from) && c.snapshot().handedBack == 0);
                    c.nowNs += 33333333;
                    c.p().driveV1TickForTest(VideoPlayer::V1TestTick::Regular);
                    REQUIRE(c.trace.count(Point::SeedPop, g, 0, from) == int(capacity));
                }
            }
            for (const auto rejection : {Fault::SeedWorkerBusy, Fault::SeedOversize,
                                         Fault::SeedWorkerKey, Fault::SeedEpochExhausted}) {
                Case c(software, false, false, false, capacity);
                c.script.enabled = true;
                c.fault(rejection);
                REQUIRE(warm(c) && c.snapshot().handedBack == capacity);
                const auto g = c.gen();
                c.p().play();
                REQUIRE(c.trace.wait(Point::Deadline, g));
                const auto from = c.trace.mark();
                for (std::size_t i = 0; i < capacity; ++i) {
                    c.nowNs += 33333333;
                    c.p().driveV1TickForTest(VideoPlayer::V1TestTick::Regular);
                }
                std::uint64_t expected = 185;
                for (const auto& item : c.trace.since(from))
                    if (item.event.point == Point::SeedPop) REQUIRE(item.event.sentinel == expected++);
                REQUIRE(expected == 185 + capacity && noGuiDecode(c, from));
            }
            for (bool step : {false, true}) {
                Case c(software, false, false, false, capacity);
                c.script.enabled = true;
                REQUIRE(warm(c) && c.snapshot().handedBack == capacity);
                const auto g = c.gen();
                auto from = c.trace.mark();
                if (step) {
                    c.p().stepForward();
                    const auto pop = c.trace.first(Point::SeedPop, g);
                    REQUIRE(pop && pop->sentinel == 185 && c.trace.count(Point::SeedPop, g) == 1);
                    REQUIRE(c.snapshot().handedBack == capacity - 1 && noGuiDecode(c, from));
                    c.p().forceNextSeekCanonicalForTest();
                    REQUIRE(warm(c));
                    continue;
                }
                const auto before = c.snapshot();
                const auto positions = c.positions.size();
                const auto composited = c.composited.size();
                const auto sample = c.legacy(6101);
                REQUIRE(sample.result == "ok" && sample.frames == 0 && sample.seekCalls == 0);
                REQUIRE(c.trace.count(Point::Dispatch, 0, 0, from) == 0
                    && c.trace.count(Point::EnterCall, 0, 0, from) == 0
                    && c.trace.count(Point::MixerSeek, 0, 0, from) == 0);
                REQUIRE(c.positions.size() == positions && c.composited.size() == composited
                    && c.snapshot().displaySerial == before.displaySerial && c.snapshot().handedBack == capacity);
            }
        }
        {
            Case c(software);
            c.script.enabled = true;
            REQUIRE(warm(c));
            const auto g = c.gen();
            c.p().play();
            REQUIRE(c.trace.wait(Point::Deadline, g) && c.snapshot().activeEpoch);
            const auto firstEpoch = *c.snapshot().activeEpoch;
            c.trace.holdAt([=](const Event& e) {
                return e.point == Point::BeforeCall && e.epoch == firstEpoch && e.operation == Op::None;
            });
            const auto from = c.trace.mark();
            c.nowNs += 33333333;
            c.p().driveV1TickForTest(VideoPlayer::V1TestTick::Regular);
            REQUIRE(c.trace.until([&] { return c.trace.entered(); }));
            std::atomic_bool preserving{false};
            std::thread release([&] {
                std::unique_lock<std::mutex> lock(c.trace.mutex);
                preserving = c.trace.changed.wait_for(lock, watchdog, [&] {
                    return std::any_of(c.trace.events.begin() + from, c.trace.events.end(),
                        [=](const Observation& item) {
                            return item.event.point == Point::Revoke && item.event.epoch == firstEpoch;
                        });
                });
                lock.unlock();
                c.trace.release();
            });
            c.p().pause();
            release.join();
            REQUIRE(preserving && c.snapshot().handedBack > 0);
            c.p().m_lastPlayCallTimer.invalidate();
            c.p().play();
            for (int id = 186; id <= 190; ++id) {
                REQUIRE(c.trace.until([&] { return c.snapshot().queued || c.snapshot().handedBack; }));
                c.nowNs += 33333333;
                c.p().driveV1TickForTest(VideoPlayer::V1TestTick::Regular);
            }
            std::vector<std::uint64_t> popped;
            for (const auto& item : c.trace.since(from))
                if (item.event.point == Point::Consume) popped.push_back(item.event.sentinel);
            REQUIRE((popped == std::vector<std::uint64_t>{185, 186, 187, 188, 189, 190}));
            REQUIRE(!c.snapshot().activeEpoch || *c.snapshot().activeEpoch != firstEpoch);
            REQUIRE(noGuiDecode(c, from));
        }
        {
            Case c(software);
            c.script.enabled = true;
            c.trace.holdAt([](const Event& e) {
                return e.point == Point::EnterCall && e.warm && e.operation == Op::Receive;
            });
            REQUIRE(c.request(6101));
            const auto g = c.gen();
            REQUIRE(c.deliver(g, 1) && c.deliver(g, 2)
                && c.trace.until([&] { return c.trace.entered(); }));
            c.p().play();
            c.trace.release();
            REQUIRE(c.trace.wait(Point::Deadline, g));
            REQUIRE(c.trace.count(Point::WarmReserve, g) < 3);
            c.nowNs += 33333333;
            c.p().driveV1TickForTest(VideoPlayer::V1TestTick::Regular);
            const auto pop = c.trace.first(Point::SeedPop, g);
            REQUIRE(pop && pop->sentinel == 185);
        }
        Case timeout(software);
        REQUIRE(timeout.request(6101));
        const auto g = timeout.gen();
        timeout.trace.holdAt([](const Event& e) {
            return e.warm && e.point == Point::EnterCall && e.operation == Op::Receive;
        });
        REQUIRE(timeout.deliver(g, 2));
        REQUIRE(timeout.trace.until([&] { return timeout.trace.entered(); }));
        timeout.p().play();
        timeout.nowNs += 50000000;
        REQUIRE(timeout.p().expireAsyncSeekFirstReadyForTest());
        REQUIRE(timeout.trace.wait(Point::FirstReadyTimeout, g) && timeout.trace.entered());
        REQUIRE(timeout.trace.count(Point::Deadline, g) == 0);
        timeout.trace.release();
        REQUIRE(timeout.trace.wait(Point::Deadline, g));
        REQUIRE(ordered(timeout, 0, {eventIs(Point::FirstReadyTimeout, g),
            eventIs(Point::Acknowledge, g), eventIs(Point::Deadline, g)}));
        return exclusive(timeout);
    };

    const auto g11 = [&] {
        for (const auto [ms, selected, successors] : std::array<std::array<int, 3>, 3>{{
            {19900, 597, 2}, {19967, 599, 0}, {19999, 599, 0}
        }}) {
            Case c(software);
            c.script.gop = 300;
            c.script.delayed = true;
            c.script.enabled = true;
            REQUIRE(c.request(ms) && c.stage(c.gen(), 1, 300) && c.stage(c.gen(), 2, selected));
            const auto g = c.gen();
            REQUIRE(c.trace.wait(Point::Acknowledge, g) && c.trace.wait(Point::SeedTerminal, g));
            REQUIRE(c.snapshot().handedBack == std::size_t(successors));
            int next = selected + 1;
            bool terminal = false;
            for (const auto& item : c.trace.since()) {
                if (item.event.point == Point::SeedTerminal) terminal = true;
                if (item.event.point == Point::SeedPush) {
                    REQUIRE(!terminal && item.event.sentinel == std::uint64_t(next));
                    ++next;
                }
            }
            REQUIRE(next == selected + successors + 1);
            c.p().play();
            for (int i = 0; i <= successors; ++i) {
                c.nowNs += 34000000;
                c.p().driveV1TickForTest(VideoPlayer::V1TestTick::Regular);
            }
            REQUIRE(!c.snapshot().playing && !c.snapshot().retryArmed && c.snapshot().cursorUsable);
        }
        {
            Case c(software);
            c.p().setSequence({entry(software, 0, 6.2), entry(other, 6.2, 20)});
            c.script.enabled = true;
            REQUIRE(warm(c));
            for (const auto& item : c.trace.since()) {
                if (item.event.point == Point::SeedPush) REQUIRE(item.event.ptsUs < 6200000);
            }
        }
        {
            Case c(software);
            c.script.hardware = true;
            c.script.transferErrorAt = 185;
            c.script.errorAfter = 187;
            c.fault(Fault::PoolHeadroom, 0);
            c.script.enabled = true;
            REQUIRE(c.request(6101) && c.stage(c.gen(), 1, 120) && c.stage(c.gen(), 2, 184));
            const auto g = c.gen();
            REQUIRE(c.trace.wait(Point::SeedTerminal, g) && c.trace.wait(Point::Acknowledge, g));
            const auto error = c.trace.first(Point::SeedTerminal, g);
            REQUIRE(error && error->code == AVERROR(EIO) && error->errorStage == playback::V1ErrorStage::Receive);
            REQUIRE(ordered(c, 0, {
                [=](const Event& e) { return e.generation == g && e.point == Point::ExitCall
                    && e.operation == Op::Transfer && e.code == AVERROR(EIO); },
                [=](const Event& e) { return e.generation == g && e.point == Point::SeedPush && e.sentinel == 186; },
                eventIs(Point::SeedTerminal, g)}));
            REQUIRE(c.trace.count(Point::SeedPush, g) >= 1 && c.trace.count(Point::Failed, g) == 0);
            REQUIRE(c.snapshot().sourceUs == 6101000);
        }
        for (int invalidate = 0; invalidate < 7; ++invalidate) {
            Case c(software);
            c.p().setSequence({entry(software, 0, 10), entry(other, 10, 20)});
            REQUIRE(c.p().acquireDecoderForClip(entry(other, 10, 20)));
            REQUIRE(warm(c));
            const auto g = c.gen();
            const auto from = c.trace.mark();
            if (invalidate == 0) c.p().stepBackward();
            if (invalidate == 1) REQUIRE(c.request(8101) && c.finish(c.gen()));
            if (invalidate == 2) c.p().setPlaybackSpeed(1.5);
            if (invalidate == 3) { speedramp::SpeedRamp ramp; ramp.keyframes = {{0, .5}, {2000000, 1.5}};
                                   c.p().setSpeedRamps({ramp}); }
            if (invalidate == 4) c.p().setSequence({entry(software, 0, 10, 2)});
            if (invalidate == 5) c.p().loadFile(other);
            if (invalidate == 6) c.p().advanceToEntry(1, true);
            REQUIRE(c.trace.count(Point::SeedDiscard, g, 0, from) == 1
                && c.trace.count(Point::SeedPop, g, 0, from) == 0);
        }
        for (int replace = 0; replace < 3; ++replace) {
            Case c(software);
            c.trace.holdAt([](const Event& e) {
                return e.point == Point::SeedPush;
            });
            REQUIRE(c.request(6101));
            const auto g = c.gen();
            REQUIRE(c.deliver(g, 2) && c.trace.until([&] { return c.trace.entered(); }));
            const auto from = c.trace.mark();
            std::thread release([&] {
                std::unique_lock<std::mutex> lock(c.trace.mutex);
                c.trace.changed.wait_for(lock, watchdog, [&] {
                    return std::any_of(c.trace.events.begin() + from, c.trace.events.end(),
                        [=](const Observation& row) {
                            return row.event.generation == g && row.event.point == Point::Revoke;
                        });
                });
                lock.unlock();
                c.trace.release();
            });
            if (replace == 0) c.p().seek(8101);
            if (replace == 1) c.p().loadFile(other);
            if (replace == 2) c.p().setSequence({entry(software, 0, 10, 3)});
            release.join();
            if (replace == 0) {
                c.dispatch();
                REQUIRE(c.finish(c.gen()));
            }
            REQUIRE(ordered(c, from, {eventIs(Point::Revoke, g), eventIs(Point::Acknowledge, g)}));
            REQUIRE(c.trace.count(Point::SeedAdopt, g, 0, from) == 0
                && c.trace.count(Point::SeedPop, g, 0, from) == 0);
        }
        return true;
    };

    const auto g12 = [&] {
        VideoEffect sepia;
        sepia.type = VideoEffectType::Sepia;
        const auto keyPixels = cpuOracle(software, 4000);
        const auto effected = cpuOracle(software, 6101, true, {}, {sepia});
        for (int consumer = 0; consumer < 5; ++consumer) {
            EffectLibraryPanel library;
            Case c(software);
            if (consumer == 0) {
                c.p().setScopesVisible(true);
                REQUIRE(enableLibrary(c, library));
            }
            c.trace.holdAt([](const Event& e) { return e.point == Point::Enqueue && e.stage == 1; });
            REQUIRE(c.request(6101) && c.stage(c.gen(), 1, 120));
            REQUIRE(c.trace.until([&] { return c.trace.entered(); }));
            const auto g = c.gen();
            const auto first = c.snapshot().displaySerial;
            const auto from = c.trace.mark();
            const auto initialNotifications = c.composited.size();
            if (consumer == 0) {
                REQUIRE(!c.composited.empty() && equalPixels(keyPixels, c.composited.back()));
                c.p().setPreviewEffects({sepia}, true);
            }
            if (consumer == 1) c.p().pause();
            if (consumer == 2) REQUIRE(equalPixels(keyPixels, c.p().currentPreviewPixels()));
            if (consumer == 3) c.p().setScopesVisible(true);
            if (consumer == 4) c.p().refreshDisplayedFrame();
            REQUIRE(noGuiDecode(c, from));
            REQUIRE(c.composited.size() <= initialNotifications + 1);
            if (c.composited.size() > initialNotifications && consumer != 0)
                REQUIRE(equalPixels(keyPixels, c.composited.back()));
            if (consumer != 0 && consumer != 4) REQUIRE(first == c.snapshot().displaySerial);
            c.trace.release();
            if (consumer == 4) {
                REQUIRE(c.trace.wait(Point::Acknowledge, g) && c.trace.count(Point::Revoke, g) == 1
                    && c.trace.count(Point::Submit, g, 2) == 0);
            } else {
                REQUIRE(c.finish(g));
                if (consumer == 0)
                    REQUIRE(equalPixels(effected, c.p().currentPreviewPixels())
                        && equalPixels(effected, c.composited.back()));
            }
        }
        REQUIRE(failedFinal({}, Transport::Paused, true, true, false, true));
        REQUIRE(failedFinal({}, Transport::Paused, true, true, true));
        for (auto transport : {Transport::Paused, Transport::Playing, Transport::PlayWaiting}) {
            REQUIRE(failedFinal({}, transport, true, false, false));
            for (auto fault : {Fault::EnsureSwFrame, Fault::FrameToImage, Fault::Present})
                for (bool backup : {false, true})
                    REQUIRE(failedFinal(fault, transport, backup, false, true));
        }
        return true;
    };

    const auto g13 = [&] {
        std::mt19937 random(0x5b);
        auto c = std::make_unique<Case>(software);
        const auto expected = cpuOracle(software, 10101);
        for (int round = 1; round <= 500; ++round) {
            c->trace.clear();
            const auto from = c->trace.mark();
            std::vector<Generation> queued;
            for (int ms : {4100, 6101, 7900, 10101}) {
                const bool precise = ms == 6101 || ms == 10101;
                if (ms == 10101) c->p().forceNextSeekCanonicalForTest();
                REQUIRE(c->ingress(ms, precise));
                if (ms == 10101 || (random() & 1)) {
                    c->dispatch();
                    queued.push_back(c->gen());
                    if (random() & 1) {
                        const int stage = precise ? 1 : 2;
                        REQUIRE(c->deliver(c->gen(), stage));
                    }
                }
            }
            const auto latest = c->gen();
            if (round % 10 == 0) {
                switch ((round / 10 - 1) % 5) {
                case 0: c->p().pause(); c->p().play(); break;
                case 1: c->p().loadFile(software); continue;
                case 2: c->p().setSequence({entry(software)}); c->p().setSequence({}); continue;
                case 3: c->p().loadFile({}); c->p().loadFile(software); continue;
                case 4: c.reset(); c = std::make_unique<Case>(software); continue;
                }
            }
            for (auto stale : queued) {
                if (stale == latest) continue;
                const auto serial = c->snapshot().displaySerial;
                c->p().deliverAsyncSeekForTest(stale, 1);
                c->p().deliverAsyncSeekForTest(stale, 2);
                REQUIRE(c->snapshot().displaySerial == serial);
            }
            const auto surviving = c->gen();
            if (!c->trace.count(Point::Submit, surviving, 2)) REQUIRE(c->finish(surviving));
            REQUIRE(c->p().lastSeekPerf().decodedUs == frameUs(304));
            REQUIRE(equalPixels(expected, c->p().currentPreviewPixels()));
            REQUIRE(c->trace.count(Point::Submit, surviving) <= 2
                && c->trace.count(Point::MixerSeek, surviving) <= 1
                && !c->snapshot().retryArmed && c->snapshot().stagePayloads == 0 && exclusive(*c, from));
            std::map<Generation, int> retiredRefs;
            for (const auto& row : c->trace.since(from)) {
                const auto& e = row.event;
                if (std::find(queued.begin(), queued.end(), e.generation) == queued.end()
                    || e.generation == surviving) continue;
                if (e.point == Point::FrameRetain) ++retiredRefs[e.generation];
                if (e.point == Point::FrameRelease) --retiredRefs[e.generation];
            }
            REQUIRE(std::all_of(retiredRefs.begin(), retiredRefs.end(),
                [](const auto& owner) { return owner.second == 0; }));
            c->p().pause();
            c->composited.clear();
            c->positions.clear();
        }
        return true;
    };

    struct HardwareFixture {
        QString file;
        AVCodecID codec;
        AVPixelFormat surface;
        int gop;
    };
    const std::array<HardwareFixture, 3> hardware{{
        {qEnvironmentVariable("VEDITOR_SEEK_PERF_FIXTURE"), AV_CODEC_ID_HEVC, AV_PIX_FMT_NV12, 120},
        {qEnvironmentVariable("VEDITOR_SEEK_PERF_MAIN10_FIXTURE"), AV_CODEC_ID_HEVC, AV_PIX_FMT_P010LE, 300},
        {qEnvironmentVariable("VEDITOR_SEEK_PERF_AV1_FIXTURE"), AV_CODEC_ID_AV1, AV_PIX_FMT_NV12, 300}
    }};
    const HardwareFixture perf{qEnvironmentVariable("VEDITOR_ASYNC_SEEK_PERF_FIXTURE"),
        AV_CODEC_ID_HEVC, AV_PIX_FMT_NV12, 120};

    const auto nativeMetadata = [&](Case& c, const HardwareFixture& fixture, bool shortFile = false) {
        REQUIRE(c.ready && c.p().m_frame && c.p().m_frame->hw_frames_ctx);
        const auto* frames = reinterpret_cast<const AVHWFramesContext*>(c.p().m_frame->hw_frames_ctx->data);
        REQUIRE(frames && frames->sw_format == fixture.surface && frames->format == AV_PIX_FMT_D3D11);
        auto& gl = *c.p().glPreview();
        gl.makeCurrent();
        auto* context = QOpenGLContext::currentContext();
        const QByteArray renderer = context
            ? QByteArray(reinterpret_cast<const char*>(context->functions()->glGetString(GL_RENDERER))) : QByteArray{};
        const QByteArray driver = context
            ? QByteArray(reinterpret_cast<const char*>(context->functions()->glGetString(GL_VERSION))) : QByteArray{};
        gl.doneCurrent();
        REQUIRE(renderer.contains("5090") && !driver.isEmpty());
        AVFormatContext* format = nullptr;
        REQUIRE(avformat_open_input(&format, fixture.file.toUtf8().constData(), nullptr, nullptr) >= 0);
        AVPacket* packet = av_packet_alloc();
        const auto cleanup = qScopeGuard([&] {
            av_packet_free(&packet);
            avformat_close_input(&format);
        });
        REQUIRE(packet && avformat_find_stream_info(format, nullptr) >= 0);
        const int video = av_find_best_stream(format, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
        REQUIRE(video >= 0);
        auto* stream = format->streams[video];
        const auto* codec = stream->codecpar;
        REQUIRE(codec->codec_id == fixture.codec && codec->width == 2560 && codec->height == 1440);
        REQUIRE(codec->color_space == AVCOL_SPC_BT709 && codec->color_trc == AVCOL_TRC_BT709
            && codec->color_primaries == AVCOL_PRI_BT709);
        const int profile = fixture.codec == AV_CODEC_ID_AV1 ? AV_PROFILE_AV1_MAIN
            : fixture.surface == AV_PIX_FMT_P010LE ? AV_PROFILE_HEVC_MAIN_10 : AV_PROFILE_HEVC_MAIN;
        REQUIRE(codec->profile == profile && av_cmp_q(stream->avg_frame_rate, AVRational{30, 1}) == 0);
        REQUIRE(shortFile ? qAbs(format->duration - 10000000) <= 33334 : format->duration >= 7200000000LL);
        const auto tb = stream->time_base;
        const auto start = stream->start_time == AV_NOPTS_VALUE ? 0 : stream->start_time;
        const std::vector<int> keySeconds = shortFile ? std::vector<int>{0, 4, 8}
                                                     : std::vector<int>{3600};
        for (int second : keySeconds) {
            const auto keyTick = start + av_rescale_q(second, AVRational{1, 1}, tb);
            REQUIRE(av_seek_frame(format, video, keyTick, AVSEEK_FLAG_BACKWARD) >= 0);
            int videoPackets = 0;
            int keys = 0;
            while (videoPackets <= fixture.gop && av_read_frame(format, packet) >= 0) {
                if (packet->stream_index == video) {
                    if (packet->flags & AV_PKT_FLAG_KEY) {
                        const int normalFrame = int(av_rescale_q(packet->pts - keyTick, tb, AVRational{1, 30}));
                        REQUIRE(normalFrame == videoPackets && videoPackets % fixture.gop == 0);
                        ++keys;
                    }
                    ++videoPackets;
                }
                av_packet_unref(packet);
            }
            REQUIRE(keys == ((shortFile && second == 8) ? 1 : 2));
            qInfo() << "[async-seek-phase5b] fixture keyframe" << second << "GOP" << fixture.gop;
        }
        const QFileInfo source(fixture.file);
        qInfo() << "[async-seek-phase5b] native fixture" << source.canonicalFilePath()
                << source.size() << source.lastModified() << format->duration
                << avcodec_get_name(fixture.codec) << int(frames->sw_format) << renderer << driver;
        return true;
    };
    const auto patches = [](GLPreview& gl, const QImage& actual, const QImage& expected) {
        REQUIRE(!actual.isNull() && actual.size() == expected.size());
        const auto canvas = gl.canvasFrameRect();
        const double dpr = gl.devicePixelRatioF();
        const auto delta = [](QColor a, QColor b) {
            return std::max({qAbs(a.red() - b.red()), qAbs(a.green() - b.green()), qAbs(a.blue() - b.blue())});
        };
        const QPoint edge(qRound(canvas.center().x() * dpr), qRound(canvas.top() * dpr - .5));
        REQUIRE(actual.rect().contains(edge));
        const auto color = actual.pixelColor(edge);
        REQUIRE(color.red() >= 200 && color.green() >= 150 && color.green() <= 215 && color.blue() <= 45);
        int checked = 0;
        for (int y = 1; y < 10; ++y) {
            for (int x = 1; x < 16; ++x) {
                const QPoint pt(qRound((canvas.left() + x * canvas.width() / 16.) * dpr),
                                qRound((canvas.top() + y * canvas.height() / 10.) * dpr));
                REQUIRE(expected.rect().contains(pt + QPoint(2, 2))
                    && expected.rect().contains(pt - QPoint(2, 2)));
                const auto ref = expected.pixelColor(pt);
                if (delta(ref, expected.pixelColor(pt + QPoint(2, 2))) > 2
                    || delta(ref, expected.pixelColor(pt - QPoint(2, 2))) > 2) continue;
                REQUIRE(delta(ref, actual.pixelColor(pt)) <= 3);
                ++checked;
            }
        }
        return checked >= 8;
    };
    const auto gpuStage = [&](Case& c, Generation g, int stage, int ms, int keyMs) {
        REQUIRE(c.deliver(g, stage) && c.trace.wait(Point::Draw, g, stage));
        const auto submit = c.trace.first(Point::Submit, g, stage);
        const auto draw = c.trace.first(Point::Draw, g, stage);
        REQUIRE(submit && draw && submit->hardware && draw->serial == submit->serial);
        REQUIRE(stage == 1 ? submit->ptsUs == std::int64_t(keyMs) * 1000
            : submit->ptsUs >= std::int64_t(ms) * 1000 && submit->ptsUs < std::int64_t(ms) * 1000 + 33334);
        REQUIRE(c.trace.count(Point::Blit, g, stage) == 1 && c.trace.count(Point::Upload, g, stage) == 0
            && c.trace.count(Point::Conversion, g, stage) == 0);
        for (const auto& item : c.trace.since()) {
            const auto& e = item.event;
            if (e.generation == g && e.stage == stage && !e.warm && e.point == Point::EnterCall)
                REQUIRE(e.operation != Op::Transfer);
        }
        return true;
    };
    const auto balancedInterop = [](Case& c) {
        return c.trace.count(Point::Register) == c.trace.count(Point::Unregister)
            && c.trace.count(Point::DeviceOpen) == c.trace.count(Point::DeviceClose);
    };

    const auto g14 = [&] {
        for (const auto& fixture : hardware) {
            Case c(fixture.file, true);
            REQUIRE(nativeMetadata(c, fixture));
            for (bool playing : {false, true}) {
                for (int ms : {3600501, 3603501, 3609501}) {
                    if (ms == 3609501 && fixture.gop != 300) continue;
                    Case oracle(fixture.file, true, false, true);
                    REQUIRE(oracle.ready);
                    Environment cpu("VEDITOR_D3D11_INTEROP", "0");
                    REQUIRE(oracle.legacy(ms, false).result == "ok");
                    const auto ref1 = oracle.p().glPreview()->grabFramebuffer();
                    REQUIRE(oracle.legacy(ms).result == "ok");
                    const auto ref2 = oracle.p().glPreview()->grabFramebuffer();
                    qputenv("VEDITOR_D3D11_INTEROP", "1");
                    if (playing && !c.snapshot().playing) c.p().play();
                    c.trace.holdAt([](const Event& e) { return e.point == Point::Enqueue && e.stage == 1; });
                    REQUIRE(c.request(ms));
                    const auto g = c.gen();
                    REQUIRE(gpuStage(c, g, 1, ms, 3600000) && c.trace.entered());
                    REQUIRE(patches(*c.p().glPreview(), c.p().glPreview()->grabFramebuffer(), ref1));
                    c.trace.release();
                    REQUIRE(gpuStage(c, g, 2, ms, 3600000));
                    REQUIRE(patches(*c.p().glPreview(), c.p().glPreview()->grabFramebuffer(), ref2));
                    REQUIRE(c.trace.wait(Point::Acknowledge, g));
                    REQUIRE(c.trace.count(Point::DeviceOpen) == 1);
                }
            }
            c.player.reset();
            REQUIRE(balancedInterop(c));
        }
        return true;
    };

    const auto g15 = [&] {
        for (const auto& fixture : hardware) {
            const auto key = cpuOracle(fixture.file, 3600000);
            const auto final = cpuOracle(fixture.file, 3603501);
            for (int consumer = 0; consumer < 10; ++consumer) {
                EffectLibraryPanel library;
                Case c(fixture.file, true);
                REQUIRE(nativeMetadata(c, fixture));
                c.trace.holdAt([](const Event& e) { return e.point == Point::Enqueue && e.stage == 1; });
                REQUIRE(c.request(3603501));
                const auto g = c.gen();
                const bool finalVisible = consumer == 1 || consumer >= 8;
                if (finalVisible) {
                    REQUIRE(c.trace.wait(Point::Enqueue, g, 1));
                    c.trace.release();
                    REQUIRE(gpuStage(c, g, 2, 3603501, 3600000));
                } else REQUIRE(gpuStage(c, g, 1, 3603501, 3600000));
                const auto state = c.snapshot();
                const auto notifications = c.composited.size();
                const auto from = c.trace.mark();
                const QImage& ref = finalVisible ? final : key;
                if (consumer <= 1) {
                    REQUIRE(equalPixels(c.p().currentPreviewPixels(), ref));
                    REQUIRE(equalPixels(c.p().currentPreviewPixels(), ref) && c.composited.size() == notifications);
                    c.p().pause();
                    REQUIRE(c.composited.size() == notifications + 1 && equalPixels(c.composited.back(), ref));
                }
                if (consumer == 2 || consumer == 8) c.p().pause();
                if (consumer == 3) c.p().setScopesVisible(true);
                if (consumer == 4 || consumer == 9) c.p().refreshDisplayedFrame();
                if (consumer == 5) REQUIRE(enableLibrary(c, library));
                if (consumer == 6) c.fault(Fault::InteropVeto);
                if (consumer == 7) {
                    c.fault(Fault::Materialize);
                    REQUIRE(c.p().currentPreviewPixels().isNull());
                }
                REQUIRE(noGuiDecode(c, from, g));
                if (consumer <= 3) {
                    REQUIRE(c.composited.size() <= notifications + 1);
                    REQUIRE(c.snapshot().displaySerial == state.displaySerial && c.snapshot().cursor == state.cursor);
                    const auto events = c.trace.since(from);
                    const auto transfers = std::count_if(events.begin(), events.end(), [](const Observation& row) {
                        return row.actualCall && row.event.operation == Op::Transfer;
                    });
                    REQUIRE(transfers <= 1);
                }
                c.trace.release();
                if (consumer == 5 || consumer == 6) {
                    REQUIRE(c.finishWithCpuFallback(g));
                } else if (consumer == 7) {
                    REQUIRE(gpuStage(c, g, 2, 3603501, 3600000));
                    c.fault(Fault::Materialize, std::nullopt);
                    REQUIRE(equalPixels(final, c.p().currentPreviewPixels()));
                }
                c.player.reset();
                REQUIRE(balancedInterop(c));
            }
            for (auto fault : {Fault::InteropVeto, Fault::InteropSetup, Fault::InteropRegister, Fault::InteropBlit}) {
                Case c(fixture.file, true);
                REQUIRE(c.request(3603501));
                const auto g = c.gen();
                c.fault(fault);
                REQUIRE(c.trace.wait(Point::Enqueue, g, 1));
                const auto from = c.trace.mark();
                c.p().deliverAsyncSeekForTest(g, 1);
                REQUIRE(c.trace.count(Point::Submit, g, 1) == 0);
                for (const auto& item : c.trace.since(from))
                    REQUIRE(!(item.event.stage == 1 && item.actualCall && item.event.operation == Op::Transfer));
                REQUIRE(c.finishWithCpuFallback(g));
                REQUIRE(noGuiDecode(c, 0, g));
            }
        }
        return true;
    };

    const auto g16 = [&] {
        for (const auto& fixture : hardware) {
            Case c(fixture.file, true);
            REQUIRE(nativeMetadata(c, fixture));
        }
        Case c(hardware.front().file, true);
        for (int i = 0; i < 300; ++i) {
            const int ms = 3600017 + (i % 80) * 47;
            if (i % 10 == 0) {
                c.p().loadFile(hardware[(i / 10) % hardware.size()].file);
                c.fault(Fault::PoolHeadroom, i % 20 == 0 ? 1 : 5);
            }
            if (i % 3 == 0) c.trace.holdAt([](const Event& e) {
                return e.point == Point::Enqueue && e.stage == 1;
            });
            c.p().forceNextSeekCanonicalForTest();
            REQUIRE(c.request(ms));
            const auto g = c.gen();
            if (i % 3 == 0) {
                REQUIRE(c.trace.until([&] { return c.trace.entered(); }));
                REQUIRE(c.ingress(ms + 9));
                c.dispatch();
                c.trace.release();
                REQUIRE(c.trace.wait(Point::Acknowledge, g) && c.trace.count(Point::Submit, g) == 0);
            } else if (i % 3 == 1) {
                REQUIRE(c.deliver(g, 1) && c.finish(g));
            } else REQUIRE(c.trace.wait(Point::Enqueue, g, 2) && c.snapshot().stagePayloads <= 2);
        }
        c.player.reset();
        REQUIRE(exclusive(c) && refsWithinBudget(c) && balancedInterop(c));
        // HRESULT bit patterns for DXGI_ERROR_DEVICE_REMOVED and DEVICE_RESET.
        for (const int error : {-2005270523, -2005270521}) {
            Case faulted(hardware.front().file, true);
            REQUIRE(faulted.request(3603501));
            const auto g = faulted.gen();
            faulted.fault(Fault::DeviceStatus, error);
            REQUIRE(faulted.deliver(g, 2) && faulted.trace.count(Point::Failed, g) == 1);
            const auto failed = faulted.trace.first(Point::Failed, g);
            REQUIRE(failed && failed->code == error && !faulted.p().m_v1Invalid);
            faulted.fault(Fault::DeviceStatus, std::nullopt);
            const auto recovery = faulted.legacy(3600501);
            REQUIRE(recovery.result == "ok" && recovery.route == "cpu");
        }
        return true;
    };

    const auto g17 = [&] {
#ifdef NDEBUG
        struct Samples {
            std::vector<double> ingress, stage1, stage2, lateness, gui, enqueue;
        };
        const auto ns = [] { return std::chrono::duration_cast<std::chrono::nanoseconds>(
            Clock::now().time_since_epoch()).count(); };
        const auto ms = [](std::int64_t delta) { return double(delta) / 1e6; };
        const auto run = [&](const HardwareFixture& fixture, bool shortFile, bool sync, Samples& samples) {
            Case c(fixture.file, true, false, sync, 3, false, true, 0, false, true);
            REQUIRE(nativeMetadata(c, fixture, shortFile));
            const std::array<int, 6> targets{{6101, 2101, 9101, 3101, 7101, 5101}};
            const int discard = shortFile ? 3 : 10;
            const int count = shortFile ? 30 : 100;
            int space = 0;
            std::int64_t previousPlay = 0;
            for (int i = -discard; i < count; ++i) {
                const int target = shortFile ? targets[(i + discard) % targets.size()]
                    : ((i + discard) % 2 == 0 ? 3600501 : 3603501);
                const bool spaceTrial = !sync && i >= 0 && space < 30;
                if (spaceTrial) REQUIRE(c.trace.until([&] { return ns() > previousPlay + 201000000; }));
                const auto from = c.trace.mark();
                const auto oldRequest = c.p().lastSeekPerf().requestId;
                const auto ingress = ns();
                c.p().seek(target);
                const auto returned = ns();
                if (sync) {
                    REQUIRE(c.trace.until([&] { return c.p().lastSeekPerf().requestId != oldRequest; }));
                    const auto sample = c.p().lastSeekPerf();
                    REQUIRE(sample.result == "ok" && sample.decodedUs >= std::int64_t(target) * 1000);
                    if (i >= 0) {
                        samples.stage2.push_back(ms(sample.totalNs));
                        qInfo() << "[async-seek-phase5b] G17 sync" << fixture.file << i << target
                                << ms(returned - ingress) << ms(sample.totalNs);
                    }
                    continue;
                }
                const auto g = c.gen();
                REQUIRE(g && c.trace.wait(Point::Submit, g, 2, from));
                std::size_t playFrom = 0;
                int emptyRetries = 0;
                if (spaceTrial) {
                    if (shortFile) REQUIRE(c.trace.wait(Point::Acknowledge, g, 0, from));
                    playFrom = c.trace.mark();
                    emptyRetries = c.emptyRingRetries;
                    previousPlay = ns();
                    c.p().play();
                }
                REQUIRE(c.trace.wait(Point::Draw, g, 1, from) && c.trace.wait(Point::Draw, g, 2, from));
                const auto dispatch = c.trace.first(Point::Dispatch, g, 0, from);
                const auto keySubmit = c.trace.first(Point::Submit, g, 1, from);
                const auto finalSubmit = c.trace.first(Point::Submit, g, 2, from);
                const auto keyDraw = c.trace.first(Point::Draw, g, 1, from);
                const auto finalDraw = c.trace.first(Point::Draw, g, 2, from);
                const auto keyEnqueue = c.trace.first(Point::Enqueue, g, 1, from);
                const auto finalEnqueue = c.trace.first(Point::Enqueue, g, 2, from);
                REQUIRE(dispatch && keySubmit && finalSubmit && keyDraw && finalDraw && keyEnqueue && finalEnqueue);
                REQUIRE(dispatch->timeNs >= returned && dispatch->durationNs >= 0 && keyEnqueue->durationNs >= 0
                    && keySubmit->timeNs >= dispatch->timeNs && finalSubmit->timeNs >= keySubmit->timeNs);
                REQUIRE(keySubmit->hardware && finalSubmit->hardware && noGuiDecode(c, from));
                if (i < 0) {
                    REQUIRE(c.trace.wait(Point::Acknowledge, g, 0, from));
                    continue;
                }
                samples.ingress.push_back(ms(returned - ingress));
                samples.stage1.push_back(ms(keySubmit->timeNs - dispatch->timeNs));
                samples.stage2.push_back(ms(finalSubmit->timeNs - dispatch->timeNs));
                samples.gui.push_back(ms(returned - ingress + dispatch->durationNs));
                samples.enqueue.push_back(ms(keyEnqueue->durationNs));
                qInfo() << "[async-seek-phase5b] G17 async" << fixture.file << i << target
                        << ingress << returned << dispatch->timeNs << dispatch->durationNs
                        << keyEnqueue->timeNs << finalEnqueue->timeNs
                        << keySubmit->timeNs << finalSubmit->timeNs << keyDraw->timeNs << finalDraw->timeNs
                        << keyEnqueue->durationNs;
                if (spaceTrial) {
                    REQUIRE(c.trace.wait(Point::Deadline, g, 0, playFrom));
                    REQUIRE(c.trace.until([&] {
                        const auto events = c.trace.since(playFrom);
                        return std::any_of(events.begin(), events.end(), [g](const Observation& row) {
                            return row.event.generation == g && row.event.point == Point::Draw
                                && row.event.stage == 0;
                        });
                    }));
                    const auto deadline = c.trace.first(Point::Deadline, g, 0, playFrom);
                    std::optional<Event> firstDraw;
                    for (const auto& row : c.trace.since(playFrom)) {
                        if (row.event.generation == g && row.event.point == Point::Draw && row.event.stage == 0) {
                            firstDraw = row.event;
                            break;
                        }
                    }
                    REQUIRE(deadline && firstDraw && deadline->timeNs >= previousPlay
                        && qAbs(deadline->durationNs - 33333333) <= 1
                        && firstDraw->timeNs >= deadline->timeNs);
                    REQUIRE(qAbs(firstDraw->ptsUs - finalSubmit->ptsUs - 33333) <= 1);
                    REQUIRE(c.trace.count(Point::SeedPop, g, 0, playFrom) > 0
                        && noGuiDecode(c, playFrom) && c.emptyRingRetries == emptyRetries);
                    const double lateness = ms(firstDraw->timeNs - (deadline->timeNs + deadline->durationNs));
                    samples.lateness.push_back(lateness);
                    qInfo() << "[async-seek-phase5b] G17 Space" << fixture.file << space
                            << previousPlay << deadline->timeNs << deadline->durationNs
                            << firstDraw->timeNs << lateness;
                    ++space;
                    c.p().pause();
                    REQUIRE(!c.snapshot().retryArmed);
                }
                REQUIRE(c.trace.wait(Point::Acknowledge, g, 0, from));
                for (const auto& row : c.trace.since(from)) {
                    const auto& e = row.event;
                    if (e.point == Point::Blit || e.point == Point::Preroll || e.point == Point::PrerollDone
                        || e.point == Point::PlaybackTick || (e.warm && e.operation == Op::Transfer
                                                             && e.point == Point::ExitCall))
                        qInfo() << "[async-seek-phase5b] G17 diagnostic" << fixture.file << i << int(e.point)
                                << e.stage << e.timeNs << e.durationNs;
                }
            }
            return sync || space == 30;
        };
        const auto percentiles = [](std::vector<double> values) {
            std::sort(values.begin(), values.end());
            return std::pair<double, double>{values.at(14), values.at(28)};
        };
        Samples baseline, async;
        REQUIRE(run(perf, true, false, async) && run(perf, true, true, baseline));
        REQUIRE(async.ingress.size() == 30 && async.stage1.size() == 30 && async.stage2.size() == 30
            && baseline.stage2.size() == 30 && async.lateness.size() == 30);
        const auto ingress = percentiles(async.ingress);
        const auto stage1 = percentiles(async.stage1);
        const auto stage2 = percentiles(async.stage2);
        const auto reference = percentiles(baseline.stage2);
        const auto late = percentiles(async.lateness);
        REQUIRE(ingress.first <= 1. && ingress.second <= 2.);
        REQUIRE(stage1.first <= 5. && stage1.second <= 12.);
        REQUIRE(stage2.first <= std::max(35., 1.15 * reference.first + 5.)
            && stage2.second <= std::max(95., 1.15 * reference.second + 5.));
        REQUIRE(late.first <= 5. && late.second <= 12.);
        REQUIRE(percentiles(async.gui).second <= 5. && percentiles(async.enqueue).second <= 2.);
        for (const auto& fixture : hardware) {
            Samples longAsync, longBaseline;
            REQUIRE(run(fixture, false, false, longAsync) && run(fixture, false, true, longBaseline));
            REQUIRE(longAsync.stage2.size() == 100 && longBaseline.stage2.size() == 100
                && longAsync.lateness.size() == 30);
        }
        return true;
#else
        qWarning() << "[async-seek-phase5b] G17 requires a Release executable";
        return false;
#endif
    };

    const auto lockOrder = [](Case& c, std::size_t from) {
        std::map<std::thread::id, std::vector<Point>> held;
        for (const auto& item : c.trace.since(from)) {
            const auto& e = item.event;
            auto& current = held[item.thread];
            const auto holds = [&](Point p) { return std::find(current.begin(), current.end(), p) != current.end(); };
            if ((e.point == Point::Wait || e.point == Point::QueueLock)
                && (holds(Point::FfmpegLock) || holds(Point::DeviceLock) || holds(Point::WglLock))) return false;
            if (e.point != Point::FfmpegLock && e.point != Point::DeviceLock
                && e.point != Point::WglLock && e.point != Point::QueueLock) continue;
            if (e.code == 0) { // acquired
                if (e.point == Point::FfmpegLock && !current.empty()) return false;
                if (e.point == Point::DeviceLock && (holds(Point::QueueLock) || holds(Point::WglLock))) return false;
                if (e.point == Point::WglLock && (!holds(Point::FfmpegLock) || holds(Point::DeviceLock) || holds(Point::QueueLock))) return false;
                current.push_back(e.point);
            } else if (e.code == 1) { // releasing
                if (current.empty() || current.back() != e.point) return false;
                current.pop_back();
            }
        }
        return std::all_of(held.begin(), held.end(), [](const auto& locks) { return locks.second.empty(); });
    };

    const auto g18 = [&](bool native) {
        {
            std::timed_mutex context;
            std::atomic_bool tryingFlush{false}, flushEntered{false};
            Case c(software);
            c.script.enabled = true;
            c.trace.holdAt([](const Event& e) {
                return e.point == Point::BeforeCall && e.operation == Op::Flush;
            });
            c.onCodecCall = [&](Op op) {
                if (op != Op::Flush) return;
                tryingFlush = true;
                const std::unique_lock<std::timed_mutex> guard(context, watchdog);
                flushEntered = guard.owns_lock();
            };
            REQUIRE(c.request(6101) && c.trace.until([&] { return c.trace.entered(); }));
            {
                const std::unique_lock<std::timed_mutex> gui(context, watchdog);
                REQUIRE(gui.owns_lock());
                c.trace.release();
                REQUIRE(c.trace.until([&] { return tryingFlush.load(); }) && !flushEntered);
            }
            REQUIRE(c.trace.until([&] { return flushEntered.load(); }));
            REQUIRE(c.deliver(c.gen(), 1) && c.finish(c.gen()));
        }
        for (bool hardwareRun : {false, true}) {
            if (hardwareRun && !native) continue;
            for (bool workerFirst : {false, true}) {
                std::mutex orderMutex;
                std::condition_variable orderChanged;
                std::timed_mutex portableFfmpeg, portableDevice;
                std::atomic_bool queued{false}, failed{false};
                bool allowWalk = false, guiAttempt = false, workerAttempt = false;
                bool workerHolding = false, guiReleased = false, workerReleased = false;
                Case c(hardwareRun ? hardware.front().file : software, hardwareRun);
                if (hardwareRun) REQUIRE(nativeMetadata(c, hardware.front()));
                else {
                    c.script.hardware = c.script.enabled = true;
                    c.fault(Fault::PoolHeadroom, 0);
                }
                const auto lockEvent = [&](const Event& e) {
                    if (!queued) return;
                    const bool gui = std::this_thread::get_id() == c.trace.gui;
                    std::unique_lock<std::mutex> lock(orderMutex);
                    if ((e.point == Point::FfmpegLock || e.point == Point::DeviceLock) && e.code == 2) {
                        (gui ? guiAttempt : workerAttempt) = true;
                        orderChanged.notify_all();
                    }
                    if (e.point == Point::DeviceLock && e.code == 1) {
                        (gui ? guiReleased : workerReleased) = true;
                        orderChanged.notify_all();
                    }
                    if (e.point == Point::DeviceLock && e.code == 0 && gui != workerFirst) {
                        if (gui) allowWalk = true;
                        else workerHolding = true;
                        orderChanged.notify_all();
                        if (!orderChanged.wait_for(lock, watchdog, [&] {
                            return gui ? workerAttempt : guiAttempt;
                        })) failed = true;
                    }
                };
                const auto withPortableLocks = [&] {
                    Event ffmpeg{Point::FfmpegLock};
                    ffmpeg.code = 2;
                    c.trace.observe(ffmpeg);
                    lockEvent(ffmpeg);
                    std::unique_lock<std::timed_mutex> ff(portableFfmpeg, std::defer_lock);
                    if (!ff.try_lock_for(watchdog)) {
                        failed = true;
                        return;
                    }
                    ffmpeg.code = 0;
                    c.trace.observe(ffmpeg);
                    std::unique_lock<std::timed_mutex> context(portableDevice, watchdog);
                    if (!context.owns_lock()) {
                        failed = true;
                        return;
                    }
                    Event device{Point::DeviceLock};
                    c.trace.observe(device);
                    lockEvent(device);
                    device.code = 1;
                    c.trace.observe(device);
                    lockEvent(device);
                    context.unlock();
                    ffmpeg.code = 1;
                    c.trace.observe(ffmpeg);
                };
                c.onEvent = [&](const Event& e) {
                    if (e.point == Point::Enqueue && e.stage == 1) {
                        std::unique_lock<std::mutex> lock(orderMutex);
                        queued = true;
                        if (!orderChanged.wait_for(lock, watchdog, [&] { return allowWalk; })) failed = true;
                    }
                    if (!hardwareRun && e.point == Point::BeforeSubmit && e.stage == 1) withPortableLocks();
                    if (hardwareRun) lockEvent(e);
                };
                c.onCodecCall = [&](Op op) {
                    if (!hardwareRun && queued && op == Op::Transfer) withPortableLocks();
                };
                const auto cleanup = qScopeGuard([&] {
                    {
                        const std::lock_guard<std::mutex> lock(orderMutex);
                        allowWalk = guiAttempt = workerAttempt = true;
                        orderChanged.notify_all();
                    }
                    c.player.reset();
                });
                const int target = hardwareRun ? 3603501 : 6101;
                const auto from = c.trace.mark();
                REQUIRE(c.request(target));
                const auto g = c.gen();
                REQUIRE(c.trace.until([&] { return queued.load(); }));
                if (hardwareRun) c.fault(Fault::PoolCapacity, 1);
                if (workerFirst) {
                    {
                        const std::lock_guard<std::mutex> lock(orderMutex);
                        allowWalk = true;
                        orderChanged.notify_all();
                    }
                    REQUIRE(c.trace.until([&] {
                        const std::lock_guard<std::mutex> lock(orderMutex);
                        return workerHolding;
                    }));
                }
                REQUIRE(c.deliver(g, 1) && c.finish(g));
                {
                    const std::lock_guard<std::mutex> lock(orderMutex);
                    REQUIRE(guiAttempt && workerAttempt && guiReleased && workerReleased && !failed);
                }
                REQUIRE(lockOrder(c, from));
            }
        }
        return true;
    };

    const auto g19 = [&] {
        Case c(hardware.front().file, true);
        REQUIRE(nativeMetadata(c, hardware.front()));
        REQUIRE(c.p().m_codecCtx->extra_hw_frames >= 5);
        c.fault(Fault::PoolCapacity, 1);
        REQUIRE(c.request(3603501));
        const auto g = c.gen();
        // Delivery is manual. The worker must complete while the GUI holds
        // the provisional mailbox payload and its associated decoder surface.
        REQUIRE(c.trace.wait(Point::Enqueue, g, 2) && c.trace.wait(Point::Acknowledge, g));
        REQUIRE(c.trace.count(Point::PoolExhausted, g) == 1 && c.trace.count(Point::PoolRetry, g) <= 1
            && c.trace.count(Point::Failed, g) == 0);
        const auto result = c.trace.first(Point::Enqueue, g, 2);
        REQUIRE(result && !result->hardware && result->ptsUs >= 3603501000LL && result->ptsUs < 3603534334LL);
        REQUIRE(c.finish(g) && !c.p().m_v1Invalid);
        REQUIRE(equalPixels(c.p().currentPreviewPixels(), cpuOracle(hardware.front().file, 3603501)));
        c.player.reset();
        return refsWithinBudget(c) && balancedInterop(c);
    };

    const auto g20 = [&] {
        const auto recover = [&](Case& c, std::size_t from, bool fatal) {
            bool sought = false, flushed = false, reset = false, consumed = false;
            auto revision = c.snapshot().cursor.cursorRevision;
            for (const auto& item : c.trace.since(from)) {
                const auto& e = item.event;
                if (item.actualCall && e.operation == Op::Seek) {
                    REQUIRE(!sought);
                    sought = true;
                    revision = e.cursor.cursorRevision;
                    REQUIRE(e.positionUs == 0 || e.positionUs == 4101000);
                }
                if (item.actualCall && e.operation == Op::Flush) {
                    REQUIRE(sought && !flushed && revision == e.cursor.cursorRevision);
                    flushed = true;
                }
                if (e.point == Point::ResetCursor) {
                    REQUIRE(flushed && !reset && revision == e.cursor.cursorRevision);
                    reset = true;
                }
                if (e.point == Point::Consume || e.point == Point::SeedPop || e.point == Point::WarmReserve) {
                    REQUIRE(!fatal && sought && flushed && reset);
                    consumed = true;
                }
                if (item.actualCall && e.operation == Op::Send) REQUIRE(reset);
            }
            REQUIRE(sought);
            return fatal ? !consumed && c.p().m_v1Invalid
                         : flushed && reset && consumed && !c.snapshot().asyncCursorDirty && c.snapshot().cursorUsable;
        };
        for (Op op : {Op::Read, Op::Send, Op::Receive}) {
            for (int action = 0; action < 5; ++action) {
                Case c(software);
                c.script.enabled = true;
                c.script.delayed = true;
                const bool drain = action >= 3;
                c.trace.holdAt([=](const Event& e) {
                    return e.point == Point::ExitCall && e.operation == op
                        && (!drain || e.code == AVERROR_EOF || e.drain);
                });
                REQUIRE(c.request(drain ? 20000 : 6101));
                const auto old = c.gen();
                REQUIRE(c.trace.until([&] { return c.trace.entered(); }));
                // Explicit refresh revokes the walk and can redraw the already
                // retained display without entering the borrowed decoder.
                c.p().refreshDisplayedFrame();
                c.trace.release();
                REQUIRE(c.trace.wait(Point::Acknowledge, old));
                const auto dirty = c.snapshot();
                REQUIRE(dirty.asyncCursorDirty && !c.p().m_v1Invalid && !dirty.handedBack);
                const auto from = c.trace.mark();
                const bool fatal = action == 4;
                if (fatal) c.fault(Fault::Flush, AVERROR(EIO));
                if (action == 0 || fatal) c.p().stepForward();
                if (action == 1) c.p().play();
                if (action == 2 || action == 3) REQUIRE(c.request(4101, false) && c.finish(c.gen()));
                if (action == 1) {
                    REQUIRE(c.trace.until([&] { return c.snapshot().playing; }));
                    c.p().driveV1TickForTest(VideoPlayer::V1TestTick::Regular);
                }
                REQUIRE(c.snapshot().cursor.cursorRevision > dirty.cursor.cursorRevision);
                REQUIRE(recover(c, from, fatal));
            }
        }
        for (bool play : {false, true}) {
            Case c(software);
            c.fault(Fault::Present);
            REQUIRE(c.request(6101) && c.deliver(c.gen(), 1) && c.deliver(c.gen(), 2));
            REQUIRE(c.trace.wait(Point::Acknowledge, c.gen()));
            REQUIRE(c.snapshot().asyncCursorDirty && !c.snapshot().hasLookahead && !c.snapshot().handedBack
                && !c.p().m_v1Invalid);
            c.fault(Fault::Present, std::nullopt);
            const auto from = c.trace.mark();
            if (play) {
                c.p().play();
                REQUIRE(c.trace.until([&] { return c.snapshot().playing; }));
                c.p().driveV1TickForTest(VideoPlayer::V1TestTick::Regular);
            } else c.p().stepForward();
            REQUIRE(recover(c, from, false));
        }
        return true;
    };

    const bool strict = qgetenv("VEDITOR_ASYNC_SEEK_REQUIRE_HW") == "1"
        || qgetenv("VEDITOR_SEEK_PERF_REQUIRE_HW") == "1";
    const bool windows = QApplication::platformName() == "windows";
    const bool fixturesPresent = std::all_of(hardware.begin(), hardware.end(),
        [](const HardwareFixture& row) { return QFileInfo(row.file).isFile(); });
    bool native = false;
    if (windows && fixturesPresent) {
        Case probe(hardware.front().file, true);
        native = probe.ready;
        if (native) {
            auto& gl = *probe.p().glPreview();
            gl.makeCurrent();
            auto* context = QOpenGLContext::currentContext();
            const QByteArray renderer = context
                ? QByteArray(reinterpret_cast<const char*>(context->functions()->glGetString(GL_RENDERER)))
                : QByteArray{};
            gl.doneCurrent();
            native = renderer.contains("5090");
        }
    }

    struct Gate {
        const char* name;
        std::function<bool()> run;
        bool needsHardware = false;
        bool needsPerfFixture = false;
    };
    const std::array<Gate, 20> gates{{
        {"worker_exclusive_cursor_and_off_gui_seek", g1},
        {"worker_cancel_at_each_ffmpeg_operation", g2},
        {"worker_keyframe_precise_eof_and_pts_selection", g3},
        {"worker_mailbox_bounds_and_frame_ownership", g4},
        {"player_request_precision_and_generation_at_ingress", g5},
        {"player_discard_stale_and_reentrant_deliveries", g6},
        {"player_two_stage_positions_and_audio_commit", g7},
        {"player_eligibility_and_phase5a_fallback_matrix", g8},
        {"player_exclusive_transport_and_lifecycle_barriers", g9},
        {"player_warm_seed_first_tick_and_preserve_cursor", g10},
        {"player_warm_eof_boundary_error_and_invalidation", g11},
        {"player_effect_scopes_pixels_failure_and_refresh", g12},
        {"player_rapid_scrub_transport_lifecycle_stress", g13},
        {"rtx5090_two_stage_nv12_p010_av1_zero_copy", g14, true},
        {"rtx5090_stage_cpu_consumers_and_interop_recovery", g15, true},
        {"rtx5090_surface_budget_device_swap_and_cancel_stress", g16, true},
        {"rtx5090_seek_latency_and_space_first_frame", g17, true, true},
        {"player_lock_order_blit_vs_worker_no_deadlock", [&] { return g18(native) && (!strict || native); }},
        {"rtx5090_pool_exhaustion_degrades_to_sw_not_fatal", g19, true},
        {"player_dirty_cursor_recovery_before_any_consume", g20}
    }};
    selftest::GateTally tally;
    for (std::size_t i = 0; i < gates.size(); ++i) {
        const auto& gate = gates[i];
        std::string detail = gate.name;
        const char* missing = nullptr;
        if (gate.needsHardware && !native) {
            if (!windows) missing = "requires native Win32 Qt/WGL";
            else if (!fixturesPresent) missing = "requires the HEVC Main/Main10 and AV1 fixture files";
            else missing = "requires a visible RTX 5090 WGL interop2 surface and D3D11VA";
        } else if (gate.needsPerfFixture && !QFileInfo(perf.file).isFile()) {
            missing = "requires VEDITOR_ASYNC_SEEK_PERF_FIXTURE";
        }
        const int id = int(i) + 1;
        if (missing) {
            detail += std::string(" - ") + missing;
            if (strict) tally.gate(id, false, detail);
            else tally.skip(id, detail.c_str());
        } else {
            const bool testReady = gate.needsHardware || fixturesReady;
            tally.gate(id, testReady && gate.run(), testReady ? detail : detail + " - invalid software fixture");
        }
    }
    return tally.finish("async-seek-phase5b");
}
