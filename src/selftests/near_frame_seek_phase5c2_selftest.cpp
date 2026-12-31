// Seam Manifest (S6 A53). The types below are private members of VideoPlayer
// unless qualified otherwise. S8 wires these at the real operation boundaries.
//
// NearFrameTestSnapshot nearFrameSnapshotForTest() const
//   GUI read-only snapshot, also safe in the synchronous NearRouteVeto observer.
//   size_t records, chargedBytes, cacheHwRefs include cache-owned staging in the
//   resource checks. uint64_t inserts, hits, evictions, invalidations, rejects,
//   releases count committed cache actions and released cache-owned frame refs.
//   QVector<uint64_t> prefix lists ordered sentinels without consuming anything.
//   bool terminal, boundary, lookahead are the actual latches. uint64_t
//   seedGeneration, epoch identify the adopted seed and current namespace.
//   int64_t watermarkUs, framePeriodUs, windowUs, toleranceUs give physical
//   output PTS (AV_NOPTS_VALUE if absent) and the active F/W/T limits.
//
// bool setNearFrameInputForTest(NearFrameTestInput)
//   Return true on installing the requested input. Use real handoff items for
//   EofTerminal, ErrorTerminal, BoundaryFrame (exclusive out), SeedKeyMismatch,
//   SeedEpochMismatch, PrefixMissingPts, PrefixNonIncreasingPts, PrefixErrorItem,
//   Lookahead and Draining. MissingIndex removes coverage, RoundedAnchor supplies
//   an index/timestamp pair for which canonical rounding crosses the GOP start.
//   SuppressNextWarm omits further decode after the next selected frame.
//   DelayFirstReady holds the next ready response until ReleaseFirstReady or
//   expiry/handback.
//   DecoderReset, StreamChange, DeviceRebind, ProxyReplacement,
//   FormatDiscontinuity, ContentRevision, DisableAsync and ExhaustGeneration
//   deliver the corresponding input through the normal lifecycle/invalidation
//   entry point. PoolExhaustion arms the existing recovery path at the next
//   speculative hardware output. SyntheticPool supplies a fake device/binding
//   for the existing pool policy and accepts only test textures at the
//   presentation boundary. PoolAdmission reports measured reserve in code and
//   native admission in hardware.
//   Never force an admission result or fabricate a successful trace.
//
// bool setNearFrameScriptTimingForTest(AVRational timeBase, int64_t start)
//   Install test demux timing for the scripted packet shim. Rescale the fixture
//   index/anchors into that domain as well. The real run in G4 never uses this.
//
// NearFrameReason insertNearFrameForTest(qint64 timelineUs, const AVFrame *frame)
//   Synchronous borrowed input. Resolve a precise target in the current player
//   namespace, then use the production raw-frame admission, charge, ref and
//   eviction code. None means admitted/replaced. Hardware, Backing, Opaque,
//   Extent, Overflow, Oversize and Allocation distinguish rejection causes.
//   No display or decoder mutation. The test retains ownership of the argument.
//
// void seekPreciseUsForTest(qint64 positionUs)
//   Same ingress, resolver and dispatcher as seek(int), in UI coordinates with
//   exact microseconds. Honor the manual dispatch/timer options.
// void forceNextSeekCanonicalForTest()
//   Suppress only the three new routes for the next precise request (A48).
//   Leave cache population, retained, arrows and playback behavior active.
//
// V1TestOptions::forwardOutputPreincrement, forwardCallPreincrement (size_t)
//   Seed only the budget counters for each attempt. Actual work statistics and
//   the 8/128 limits stay unchanged. forwardNowNs (function<int64_t()>) is the
//   attempt's monotonic clock, checked around each counted call.
// V1TestOptions::nearFrameSentinel (function<uint64_t(const AVFrame*)>)
//   Read a fixture tag from real output and carry it through all handoffs.
// AsyncSeekTestFault::NearCacheReference (asyncSeekFault's optional<int> result)
//   Negative one-shot result at the real reference acquisition, at insertion or
//   hit as applicable. FrameToImage/Present/Admission/PoolHeadroom retain their
//   existing semantics at the corresponding local or worker boundary.
//
// V1TestOptions existing seams used here: capacity (size_t), manualTimers,
//   manualSeekDispatch, manualSeekDelivery, forceSoftware, asyncSeekOptIn (bool),
//   nowNs (function<int64_t()>), initialAsyncSeekGeneration (uint64_t),
//   readFrame (int(AVFormatContext*, AVPacket*)), sendPacket
//   (int(AVCodecContext*, const AVPacket*)), receiveFrame
//   (int(AVCodecContext*, AVFrame*)), transferFrame (int(AVFrame*, const AVFrame*, int)),
//   copyFrameProps (int(AVFrame*, const AVFrame*)), seekFrame
//   (int(AVFormatContext*, int, int64_t, int)), flushBuffers (int(AVCodecContext*)),
//   asyncSeekPreroll (void(function<void(AudioMixer::PrerollResult)>)),
//   asyncSeekFault (optional<int>(AsyncSeekTestFault)), observeAsyncSeek
//   (void(const AsyncSeekTestEvent&)). These run at their existing boundaries.
//   Test receive/transfer shims in G7/G16 return the instrumented D3D11-format
//   output and its software download through the actual pump call boundary.
//
// AsyncSeekTestEvent extends the existing observer with NearFrameRoute nearRoute,
//   NearFrameReason nearReason, uint64_t consumerGeneration, requestId, and
//   bool lockHeld (acquire=true, release=false for lock events) and cursorDirty
//   (retired cursor disposition at acknowledgement). Preserve existing
//   generation, cursor, serial, stage, operation, hardware and GUI lease tags.
//   NearRouteVeto is synchronous before handoff mutation (A54), at each rejected
//   route. ForwardAttempt carries the starting physical watermark in ptsUs.
//   DecodedOutput marks every actual output counted in the seek sample.
//   ForwardOutput identifies the speculative subset, excluding pre-increments.
//   ForwardFallback identifies the attempt revision and reason.
//   CacheInsert/Hit/Evict/Invalidate/Reject/Release trace real LRU actions (source
//   request in positionUs). Cache FrameRetain/FrameRelease tags use nearRoute=Cache.
//   SeedPop retains the seed generation and adds the consuming generation.
//   EnterCall is emitted only for actual invocations, even on failure. ResetCursor
//   and Consume expose canonical/recovery ordering. Consume denotes decoder
//   consumption, with stage 0 for transport/recovery. BeforeAcknowledge is a
//   worker boundary before ownership changes. PositionPublish/FrameSignal are
//   just before the respective final callbacks. PlaybackPresented tags the
//   actual playback frame (ptsUs, sentinel). Preroll/MixerSeek use UI coordinates.
//   Lock and Wait traces cover actual ownership transitions.
//
// Existing controls: VideoPlayer(QWidget*, const V1TestOptions&),
//   V1TestSnapshot v1SnapshotForTest() const, bool dispatchAsync(),
//   bool deliverAsyncSeekForTest(uint64_t, int), void performPendingSeek(),
//   void driveV1TickForTest(V1TestTick, uint64_t = 0), void revokeAsync(),
//   bool expireAsyncSeekFirstReadyForTest(), void refreshDisplayedFrame().
//   The friend probe reads committed timestamp/cadence, stream and mapping
//   metadata for parity and calls these controls on the GUI thread.

#if defined(_WIN32) && !defined(NOMINMAX)
#define NOMINMAX
#endif

#include "SelftestGate.h"
#include "../VideoPlayer.h"

#include <QApplication>
#include <QEventLoop>
#include <QFileInfo>
#include <QPointer>
#include <QTemporaryDir>
#include <QWindow>

#ifdef _WIN32
#include <d3d11.h>
#include <dxgi.h>
#endif

extern "C" {
#include <libavutil/buffer.h>
#include <libavutil/error.h>
#include <libavutil/hwcontext.h>
#ifdef _WIN32
#include <libavutil/hwcontext_d3d11va.h>
#endif
#include <libavutil/mathematics.h>
#include <libavutil/mem.h>
#include <libavutil/opt.h>
}

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <functional>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

using namespace std::chrono_literals;

constexpr qint64 frameUs(int n) { return n * 40'000LL; }
constexpr qint64 timelineOffset = 1'600'000;
constexpr int width = 320, height = 180, fixtureFrames = 96;
constexpr int streamStartFrames = 25;
constexpr std::size_t MiB = 1024 * 1024;
constexpr std::uint64_t noSentinel = UINT64_MAX;

void require(bool condition, const char *detail)
{
    if (!condition) throw std::runtime_error(detail);
}

void ff(int result, const char *detail)
{
    if (result >= 0) return;
    char error[AV_ERROR_MAX_STRING_SIZE]{};
    av_strerror(result, error, sizeof(error));
    throw std::runtime_error(std::string(detail) + " (" + error + ")");
}

class GateWatchdog {
public:
    explicit GateWatchdog(const char *name) : worker([this, name] {
        std::unique_lock<std::mutex> lock(mutex);
        if (!changed.wait_for(lock, 90s, [this] { return done; })) {
            std::fprintf(stderr, "TIMEOUT %s\n", name);
            std::fflush(stderr);
            std::_Exit(124);
        }
    }) {}

    ~GateWatchdog()
    {
        {
            std::lock_guard<std::mutex> lock(mutex);
            done = true;
        }
        changed.notify_one();
        worker.join();
    }

private:
    std::mutex mutex;
    std::condition_variable changed;
    bool done = false;
    std::thread worker;
};

template<class Predicate>
void waitFor(Predicate predicate, const char *detail)
{
    const auto limit = std::chrono::steady_clock::now() + 3s;
    while (!predicate()) {
        require(std::chrono::steady_clock::now() < limit, detail);
        QApplication::processEvents(QEventLoop::AllEvents, 5);
        std::this_thread::sleep_for(1ms);
    }
}

struct FreeFrame { void operator()(AVFrame *f) const { av_frame_free(&f); } };
struct FreePacket { void operator()(AVPacket *p) const { av_packet_free(&p); } };
struct FreeCodec { void operator()(AVCodecContext *c) const { avcodec_free_context(&c); } };
struct FreeOutput {
    void operator()(AVFormatContext *f) const
    {
        if (f->pb) avio_closep(&f->pb);
        avformat_free_context(f);
    }
};
using Frame = std::unique_ptr<AVFrame, FreeFrame>;

Frame newFrame()
{
    Frame frame(av_frame_alloc());
    require(bool(frame), "allocate AVFrame");
    return frame;
}

void pattern(AVFrame *frame, int n, int variant)
{
    for (int y = 0; y < height; ++y) {
        auto *row = frame->data[0] + y * frame->linesize[0];
        for (int x = 0; x < width; ++x) {
            if (y < 24 && x < 7 * 24)
                row[x] = (n & (1 << (x / 24))) ? 212 : 40;
            else
                row[x] = static_cast<uint8_t>(36 + (x / 8 + y / 8 + n * 5 + variant * 61) % 165);
        }
    }
    for (int plane = 1; plane <= 2; ++plane)
        for (int y = 0; y < height / 2; ++y)
            std::fill_n(frame->data[plane] + y * frame->linesize[plane], width / 2,
                        static_cast<uint8_t>(100 + plane * 12 + variant * 10));
}

std::uint64_t readSentinel(const AVFrame *frame)
{
    if (frame->format != AV_PIX_FMT_YUV420P || !frame->data[0] || frame->width < 168)
        return noSentinel;
    std::uint64_t n = 0;
    for (int bit = 0; bit < 7; ++bit)
        if (frame->data[0][12 * frame->linesize[0] + bit * 24 + 12] > 126)
            n |= std::uint64_t{1} << bit;
    return n;
}

enum class Media { Regular, Distinct, Delayed, Vfr };

void writeMedia(const QString& path, Media media)
{
    // MPEG-4 Part 2 is a native libavcodec encoder. Its Matroska key-packet
    // cues are available to the production demuxer during ordinary seeks.
    const AVCodec *encoder = avcodec_find_encoder_by_name("mpeg4");
    require(encoder && encoder->id == AV_CODEC_ID_MPEG4, "A55 native P-frame encoder mpeg4 unavailable");
    const QByteArray name = path.toUtf8();
    AVFormatContext *raw = nullptr;
    ff(avformat_alloc_output_context2(&raw, nullptr, "matroska", name.constData()),
       "allocate Matroska fixture");
    std::unique_ptr<AVFormatContext, FreeOutput> output(raw);
    require(bool(output), "allocate Matroska output");
    std::unique_ptr<AVCodecContext, FreeCodec> codec(avcodec_alloc_context3(encoder));
    require(bool(codec), "allocate native encoder context");
    codec->width = width;
    codec->height = height;
    codec->pix_fmt = AV_PIX_FMT_YUV420P;
    codec->time_base = AVRational{1, 1000};
    codec->framerate = AVRational{25, 1};
    codec->bit_rate = 4'000'000;
    codec->gop_size = 16;
    codec->max_b_frames = media == Media::Delayed ? 1 : 0;
    codec->thread_count = 1;
    codec->flags |= AV_CODEC_FLAG_CLOSED_GOP;
    if (output->oformat->flags & AVFMT_GLOBALHEADER) codec->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
    ff(av_opt_set_int(codec->priv_data, "sc_threshold", 1'000'000'000, 0), "disable scene cut");
    ff(avcodec_open2(codec.get(), encoder, nullptr), "open native MPEG-4 encoder");

    AVStream *stream = avformat_new_stream(output.get(), nullptr);
    require(stream != nullptr, "create Matroska stream");
    ff(avcodec_parameters_from_context(stream->codecpar, codec.get()), "copy stream parameters");
    stream->time_base = codec->time_base;
    stream->avg_frame_rate = codec->framerate;
    output->avoid_negative_ts = AVFMT_AVOID_NEG_TS_DISABLED;
    ff(avio_open(&output->pb, name.constData(), AVIO_FLAG_WRITE), "open fixture output");
    ff(avformat_write_header(output.get(), nullptr), "write fixture header");

    Frame frame = newFrame();
    frame->width = width;
    frame->height = height;
    frame->format = AV_PIX_FMT_YUV420P;
    ff(av_frame_get_buffer(frame.get(), 32), "allocate YUV planes");
    std::unique_ptr<AVPacket, FreePacket> packet(av_packet_alloc());
    require(bool(packet), "allocate encoder packet");
    std::vector<int64_t> keys;
    int packets = 0;
    const auto drain = [&] {
        for (int poll = 0; poll <= fixtureFrames; ++poll) {
            const int rc = avcodec_receive_packet(codec.get(), packet.get());
            if (rc == AVERROR_EOF || rc == AVERROR(EAGAIN)) return;
            ff(rc, "receive encoded packet");
            if (packet->flags & AV_PKT_FLAG_KEY) keys.push_back(packet->pts);
            packet->duration = 40;
            av_packet_rescale_ts(packet.get(), codec->time_base, stream->time_base);
            packet->stream_index = stream->index;
            ff(av_interleaved_write_frame(output.get(), packet.get()), "mux encoded packet");
            ++packets;
        }
        require(false, "encoder drain bound");
    };
    for (int n = 0; n < fixtureFrames; ++n) {
        ff(av_frame_make_writable(frame.get()), "make fixture frame writable");
        pattern(frame.get(), n, media == Media::Distinct ? 1 : 0);
        frame->pts = (streamStartFrames + n) * 40;
        if (media == Media::Vfr && (n % 16) == 7) frame->pts += 13;
        frame->pict_type = n % 16 == 0 ? AV_PICTURE_TYPE_I :
            (media == Media::Delayed && n % 2 && n % 16 != 15
                ? AV_PICTURE_TYPE_B : AV_PICTURE_TYPE_P);
        ff(avcodec_send_frame(codec.get(), frame.get()), "send fixture frame");
        drain();
    }
    ff(avcodec_send_frame(codec.get(), nullptr), "flush fixture encoder");
    drain();
    ff(av_write_trailer(output.get()), "write fixture index");
    require(packets == fixtureFrames, "encoded 96 frames");
    std::vector<int64_t> expected;
    for (int n = 0; n < fixtureFrames; n += 16) expected.push_back((streamStartFrames + n) * 40);
    require(keys == expected, "native encoder did not produce the six closed GOP starts");
}

struct MediaSet {
    QTemporaryDir directory;
    std::array<bool, 4> made{};

    QString get(Media media = Media::Regular)
    {
        require(directory.isValid(), "create temporary fixture directory");
        const auto i = static_cast<unsigned>(media);
        const QString path = directory.filePath(QStringLiteral("seek-%1.mkv").arg(i));
        if (!made[i]) {
            writeMedia(path, media);
            made[i] = true;
        }
        return path;
    }
};

struct Subcases {
    std::string failures;

    template<class F>
    void run(const char *name, F&& body)
    {
        try {
            body();
        } catch (const std::exception& e) {
            if (!failures.empty()) failures += " | ";
            failures += std::string(name) + ": " + e.what();
        }
    }

    void finish() const
    {
        if (!failures.empty()) throw std::runtime_error(failures);
    }
};

} // namespace

struct NearFrameSeekPhase5c2Probe {
    using Options = VideoPlayer::V1TestOptions;
    using Event = VideoPlayer::AsyncSeekTestEvent;
    using Point = VideoPlayer::AsyncSeekTestPoint;
    using Op = VideoPlayer::AsyncSeekTestOp;
    using Fault = VideoPlayer::AsyncSeekTestFault;
    using Near = VideoPlayer::NearFrameTestSnapshot;
    using State = VideoPlayer::V1TestSnapshot;
    using Input = VideoPlayer::NearFrameTestInput;
    using Reason = VideoPlayer::NearFrameReason;
    using Route = VideoPlayer::NearFrameRoute;
    using Sample = VideoPlayer::SeekPerfSample;
    using Preroll = AudioMixer::PrerollResult;
    using Index = std::size_t;

    struct Observed {
        Event event;
        bool gui;
        std::thread::id thread;
    };
    using Trace = std::vector<Observed>;

    enum class Patch { None, Eof, Recoverable, Fatal, NoPts, Earlier, NonIncreasing, Key, Pts, Hardware };
    enum class Scope { Any, Forward, Recovery };

    struct Settings {
        std::size_t capacity = 3, outputs = 0, calls = 0;
        bool native = false, async = true, scripted = false, delayPreroll = false;
    };

    struct View {
        State state;
        Near nearSnapshot;
        Sample sample;
        QImage pixels;
        std::int64_t pts, timestamp;
        std::uint64_t sentinel;
        double cadence, duration;
    };

    static QVector<PlaybackEntry> sequence(const QString& path, qint64 outUs, qint64 startUs = 2'000'000)
    {
        PlaybackEntry first;
        first.filePath = path;
        first.clipIn = 0.4;
        first.clipOut = outUs / 1e6;
        first.timelineStart = startUs / 1e6;
        first.timelineEnd = first.timelineStart + (first.clipOut - first.clipIn);
        first.sourceClipIndex = 0;
        PlaybackEntry next = first;
        next.timelineStart = first.timelineEnd;
        next.clipIn = 2.0;
        next.clipOut = 3.6;
        next.timelineEnd = next.timelineStart + (next.clipOut - next.clipIn);
        next.sourceClipIndex = 1;
        return {first, next};
    }

    static void freeRef(void *opaque, uint8_t *data)
    {
        static_cast<std::atomic<int>*>(opaque)->fetch_add(1);
        av_free(data);
    }

    static AVBufferRef *trackedBuffer(std::size_t bytes, std::atomic<int>& releases)
    {
        auto *data = static_cast<uint8_t*>(av_malloc(bytes));
        if (!data) return nullptr;
        auto *ref = av_buffer_create(data, bytes, freeRef, &releases, 0);
        if (!ref) av_free(data);
        return ref;
    }

    // D3D11 shape and reference traffic, backed only by ordinary test buffers.
    // No code in the test interprets the fake data pointer as a GPU texture.
    static bool makeHardware(AVFrame *frame, std::atomic<int>& releases, int64_t pts)
    {
        const auto widthBefore = frame->width;
        const auto heightBefore = frame->height;
        av_frame_unref(frame);
        frame->format = AV_PIX_FMT_D3D11;
        frame->width = widthBefore;
        frame->height = heightBefore;
        frame->pts = frame->best_effort_timestamp = pts;
        frame->buf[0] = trackedBuffer(32, releases);
        if (!frame->buf[0]) return false;
        frame->data[0] = frame->buf[0]->data;
        return true;
    }

    struct Session {
        const std::thread::id gui = std::this_thread::get_id();
        std::mutex mutex;
        std::condition_variable changed;
        Trace events;
        std::vector<double> positions;
        int frames = 0;
        std::function<void(const Event&)> guiObserver;
        std::function<void()> frameObserver;
        std::atomic<std::int64_t> clock{1'000'000'000}, forwardClock{0};
        std::atomic<std::uint64_t> attempt{0};
        std::atomic<bool> inForward{false}, inspectPackets{false};
        std::atomic<std::int64_t> clockAtOutput{-1};
        std::atomic<unsigned> forwardClockReads{0}, jumpOnClockRead{0};
        std::atomic<int> packetsRead{0}, packetsSent{0}, reorderedPackets{0}, hwMade{0}, hwReleased{0};
        std::atomic<Patch> patch{Patch::None};
        std::atomic<Scope> patchScope{Scope::Any};
        std::atomic<std::int64_t> patchPts{0};
        std::atomic<std::uint64_t> patchSentinel{noSentinel};
        std::atomic<int> fault{-1}, secondFault{-1}, faultCalls{0}, seekError{0}, flushError{0};
        std::atomic<int> reserve{-1};
        std::atomic<int> lastSeekFlags{0};
        std::atomic<std::int64_t> lastSeekTimestamp{AV_NOPTS_VALUE};
        std::atomic<bool> vetoInterop{false}, recovering{false}, scriptEnabled{false};
        std::atomic<std::int64_t> scriptStart{0};
        AVRational demuxBase{1, 1000};
        std::function<void(Preroll)> preroll;
        bool delayPreroll = false;
        std::optional<Point> holdPoint;
        Op holdOp = Op::None;
        bool held = false, released = false, holdTimedOut = false, releaseOnRevoke = false;
        std::uint64_t holdGeneration = 0;
        QString path;
        bool timeline = false;
        qint64 offset = 0;
        QPointer<VideoPlayer> player;

        explicit Session(const QString& file, Settings settings, bool inTimeline = false,
                         qint64 outUs = frameUs(70)) : path(file)
        {
            Options options;
            options.capacity = settings.capacity;
            options.forceSoftware = !settings.native;
            options.asyncSeekOptIn = settings.async;
            options.manualTimers = true;
            options.manualSeekDispatch = options.manualSeekDelivery = true;
            options.nowNs = [this] { return clock.fetch_add(1); };
            options.forwardNowNs = [this] {
                if (const auto jump = jumpOnClockRead.load(); jump && ++forwardClockReads >= jump)
                    forwardClock = 20'000'001;
                return forwardClock.load();
            };
            options.forwardOutputPreincrement = settings.outputs;
            options.forwardCallPreincrement = settings.calls;
            if (!settings.native) options.nearFrameSentinel = readSentinel;
            options.observeAsyncSeek = [this](const Event& event) { observe(event); };
            options.asyncSeekFault = [this](Fault which) { return onFault(which); };
            delayPreroll = settings.delayPreroll;
            options.asyncSeekPreroll = [this](std::function<void(Preroll)> ready) {
                if (delayPreroll) preroll = std::move(ready);
                else ready(Preroll::Ready);
            };
            options.readFrame = [this](AVFormatContext *format, AVPacket *packet) {
                if (takePatch(Patch::Recoverable)) return AVERROR_INVALIDDATA;
                const int rc = av_read_frame(format, packet);
                if (rc >= 0 && inspectPackets) {
                    ++packetsRead;
                    if (packet->pts != AV_NOPTS_VALUE && packet->dts != AV_NOPTS_VALUE &&
                        packet->pts != packet->dts) ++reorderedPackets;
                }
                return rc;
            };
            options.sendPacket = [this](AVCodecContext *codec, const AVPacket *packet) {
                if (takePatch(Patch::Fatal)) return AVERROR_EXTERNAL;
                if (packet && inspectPackets) ++packetsSent;
                return avcodec_send_packet(codec, packet);
            };
            options.receiveFrame = [this](AVCodecContext *codec, AVFrame *frame) {
                return receive(codec, frame);
            };
            options.seekFrame = [this](AVFormatContext *format, int stream, int64_t ts, int flags) {
                lastSeekFlags = flags;
                lastSeekTimestamp = ts;
                const int rc = seekError.exchange(0);
                if (rc) return rc;
                if (scriptEnabled && stream >= 0) ts = av_rescale_q(ts, AVRational{1, 1'000'000}, demuxBase);
                return av_seek_frame(format, stream, ts, flags);
            };
            options.flushBuffers = [this](AVCodecContext *codec) {
                const int rc = flushError.exchange(0);
                if (rc) return rc;
                avcodec_flush_buffers(codec);
                return 0;
            };
            options.transferFrame = [](AVFrame *dst, const AVFrame *src, int flags) {
                if (src->format != AV_PIX_FMT_D3D11 || !src->buf[0] || src->buf[0]->size != 32)
                    return av_hwframe_transfer_data(dst, src, flags);
                dst->format = AV_PIX_FMT_YUV420P;
                dst->width = src->width;
                dst->height = src->height;
                const int rc = av_frame_get_buffer(dst, 32);
                if (rc < 0) return rc;
                pattern(dst, 25, 0);
                return 0;
            };
            options.copyFrameProps = [](AVFrame *dst, const AVFrame *src) { return av_frame_copy_props(dst, src); };
            try {
                player = new VideoPlayer(nullptr, options);
                QObject::connect(player.data(), &VideoPlayer::positionChanged, player.data(),
                                 [this](double pos) { positions.push_back(pos); });
                QObject::connect(player.data(), &VideoPlayer::frameComposited, player.data(),
                                 [this](const QImage&) {
                    ++frames;
                    if (const auto callback = frameObserver) callback();
                });
                player->resize(640, 360);
                player->setGLAcceleration(settings.native);
                if (settings.native) player->show();
                player->loadFile(file);
                if (inTimeline) setTimeline(outUs);
                require(player->m_formatCtx && player->m_videoStreamIndex >= 0, "load generated/native media");
                if (settings.scripted) {
                    demuxBase = player->m_v1TimeBase;
                    scriptStart = av_rescale_q(player->m_v1Start, demuxBase, AVRational{1, 1'000'000});
                    inputTiming();
                }
            } catch (...) {
                destroy();
                throw;
            }
        }

        ~Session()
        {
            // Trial-local observer captures may already have unwound.
            guiObserver = {};
            frameObserver = {};
            destroy();
        }
        Session(const Session&) = delete;
        Session& operator=(const Session&) = delete;

        void inputTiming()
        {
            require(player->setNearFrameScriptTimingForTest(AVRational{1, 1'000'000}, scriptStart),
                    "install scripted microsecond demux timing");
            scriptEnabled = true;
        }

        void setTimeline(qint64 outUs = frameUs(70), qint64 startUs = 2'000'000)
        {
            timeline = true;
            offset = startUs - 400'000;
            auto entries = sequence(path, outUs, startUs);
            player->setSequence(entries);
            player->setAudioSequence(entries);
        }

        void setEffect(VideoEffectType type)
        {
            VideoEffect effect;
            effect.type = type;
            effect.param1 = 1.0;
            player->setPreviewEffects({effect});
        }

        void destroy()
        {
            release();
            delete player.data();
        }

        void observe(const Event& event)
        {
            const auto thread = std::this_thread::get_id();
            const bool onGui = thread == gui;
            if (event.point == Point::ForwardAttempt) {
                attempt = event.generation;
                inForward = true;
            }
            if (event.point == Point::ForwardFallback ||
                (event.point == Point::Acknowledge && event.generation == attempt))
                inForward = false;
            {
                std::unique_lock<std::mutex> lock(mutex);
                events.push_back({event, onGui, thread});
                if (releaseOnRevoke && event.point == Point::Revoke) {
                    released = true;
                    changed.notify_all();
                }
                if (!onGui && holdPoint == event.point && holdOp == event.operation && !held &&
                    (!holdGeneration || holdGeneration == event.generation)) {
                    held = true;
                    changed.notify_all();
                    if (!changed.wait_for(lock, 4s, [this] { return released; })) holdTimedOut = true;
                }
            }
            if (onGui) {
                if (const auto callback = guiObserver) callback(event);
            }
        }

        std::optional<int> onFault(Fault which)
        {
            int expected = static_cast<int>(which);
            if (fault.compare_exchange_strong(expected, -1)) {
                ++faultCalls;
                return AVERROR(EIO);
            }
            expected = static_cast<int>(which);
            if (secondFault.compare_exchange_strong(expected, -1)) {
                ++faultCalls;
                return AVERROR(EIO);
            }
            if (which == Fault::PoolHeadroom && reserve >= 0) return reserve.load();
            if (which == Fault::InteropVeto && vetoInterop) return AVERROR(ENOSYS);
            return std::nullopt;
        }

        void arm(Fault which) { fault = static_cast<int>(which); }

        bool patchApplies() const
        {
            return patchScope == Scope::Any ||
                (patchScope == Scope::Forward && inForward) ||
                (patchScope == Scope::Recovery && recovering);
        }

        bool takePatch(Patch kind)
        {
            if (!patchApplies()) return false;
            return patch.compare_exchange_strong(kind, Patch::None);
        }

        int receive(AVCodecContext *codec, AVFrame *frame)
        {
            if (takePatch(Patch::Eof)) return AVERROR_EOF;
            const int rc = avcodec_receive_frame(codec, frame);
            if (rc < 0) return rc;
            const auto rescale = [this](int64_t value) {
                return value == AV_NOPTS_VALUE ? value
                    : av_rescale_q(value, demuxBase, AVRational{1, 1'000'000});
            };
            if (scriptEnabled) {
                frame->pts = rescale(frame->pts);
                frame->best_effort_timestamp = rescale(frame->best_effort_timestamp);
                frame->duration = rescale(frame->duration);
            }
            if (patchApplies() && (patchSentinel == noSentinel || patchSentinel == readSentinel(frame))) {
                const Patch next = patch.load();
                if (next == Patch::NoPts || next == Patch::Earlier || next == Patch::NonIncreasing ||
                    next == Patch::Key || next == Patch::Pts || next == Patch::Hardware) {
                    patch = Patch::None;
                    const int64_t pts = frame->best_effort_timestamp;
                    if (next == Patch::Key) {
#ifdef AV_FRAME_FLAG_KEY
                        frame->flags |= AV_FRAME_FLAG_KEY;
#else
                        frame->key_frame = 1;
#endif
                    } else if (next == Patch::Hardware) {
                        if (!makeHardware(frame, hwReleased, pts)) return AVERROR(ENOMEM);
                        ++hwMade;
                    } else {
                        const int64_t replacement = next == Patch::NoPts ? AV_NOPTS_VALUE
                            : scriptStart + patchPts;
                        frame->pts = frame->best_effort_timestamp = replacement;
                    }
                }
            }
            if (inForward && clockAtOutput >= 0) forwardClock = clockAtOutput.load();
            return rc;
        }

        void script(Patch change, Scope scope, qint64 pts = 0, std::uint64_t sentinel = noSentinel)
        {
            patchPts = pts;
            patchScope = scope;
            patchSentinel = sentinel;
            patch = change;
        }

        void hold(Point point, Op op, bool onRevoke = false)
        {
            std::lock_guard<std::mutex> lock(mutex);
            holdPoint = point;
            holdOp = op;
            held = released = holdTimedOut = false;
            holdGeneration = player->m_asyncGen;
            releaseOnRevoke = onRevoke;
        }

        bool atBarrier()
        {
            std::lock_guard<std::mutex> lock(mutex);
            return held && !holdTimedOut;
        }

        void release()
        {
            std::lock_guard<std::mutex> lock(mutex);
            released = true;
            changed.notify_all();
        }

        Index mark()
        {
            std::lock_guard<std::mutex> lock(mutex);
            return events.size();
        }

        Trace trace(Index start = 0)
        {
            std::lock_guard<std::mutex> lock(mutex);
            return Trace(events.begin() + start, events.end());
        }

        void input(Input what)
        {
            require(player->setNearFrameInputForTest(what), "install specified test input");
        }

        qint64 ui(qint64 source) const { return source + offset; }
        void ingress(qint64 source, bool precise = true)
        {
            const auto target = ui(source);
            if (!precise) player->previewSeek(static_cast<int>(target / 1000));
            else if (target % 1000) player->seekPreciseUsForTest(target);
            else player->seek(static_cast<int>(target / 1000));
        }

        void dispatch() { player->performPendingSeek(); }

        void drain(Index start, bool deliverProvisional = false)
        {
            std::set<std::pair<std::uint64_t, int>> delivered;
            waitFor([&] {
                if (!player) return true;
                for (const auto& row : trace(start)) {
                    const auto& e = row.event;
                    // A7 compares the cold stage-2 publications. With manual
                    // delivery, stage 1 can remain queued until stage 2 retires it.
                    if (e.stage == 1 && !deliverProvisional) continue;
                    if (e.point == Point::Enqueue && e.stage > 0 &&
                        delivered.emplace(e.generation, e.stage).second) {
                        player->deliverAsyncSeekForTest(e.generation, e.stage);
                        if (!player) return true;
                    }
                }
                const State s = player->v1SnapshotForTest();
                return !s.asyncSeekBusy && !s.pendingSeek && !s.seekInProgress && !s.stagePayloads;
            }, "acknowledge decoder and settle deliveries");
        }

        Trace seek(qint64 source, bool precise = true, bool cold = false)
        {
            const auto at = mark();
            if (cold) player->forceNextSeekCanonicalForTest();
            ingress(source, precise);
            dispatch();
            drain(at, !precise);
            return trace(at);
        }

        void prime(int frame = 21)
        {
            const auto log = seek(frameUs(frame), true, true);
            require(canonical(player->lastSeekPerf()), "prime must commit via cold canonical seek");
            require(count(log, Point::Submit, 2) == 1, "prime needs one final stage");
            require(player->lastSeekPerf().decodedUs == frameUs(frame), "prime decoded PTS");
        }

        void primeAhead()
        {
            prime();
            prime(27);
            seek(frameUs(21));
            require(player->lastSeekPerf().route == QStringLiteral("near-cache"), "dirty setup needs near-cache");
            require(state().asyncCursorDirty && nearSnapshot().watermarkUs >= frameUs(27), "cache hit leaves decoder ahead");
        }

        State state() const { return player->v1SnapshotForTest(); }
        Near nearSnapshot() const { return player->nearFrameSnapshotForTest(); }

        View view()
        {
            return {state(), nearSnapshot(), player->lastSeekPerf(), player->currentPreviewPixels(),
                    player->m_lastDecodedFramePtsUs, player->m_lastFrameTimestamp,
                    player->m_v1Current.sentinel, player->m_ptsPeriodNs, player->m_lastRawFrameDurationNs};
        }

        void ready()
        {
            require(bool(preroll), "audio preroll callback held");
            auto callback = std::exchange(preroll, {});
            callback(Preroll::Ready);
        }

        void tick()
        {
            clock.fetch_add(40'000'000);
            player->driveV1TickForTest(VideoPlayer::V1TestTick::Regular, state().deadlineToken);
        }
    };

    static bool canonical(const Sample& s)
    {
        return s.route == QStringLiteral("cpu") || s.route == QStringLiteral("d3d11");
    }

    static int count(const Trace& trace, Point point, int stage = -1)
    {
        return static_cast<int>(std::count_if(trace.begin(), trace.end(), [=](const Observed& row) {
            return row.event.point == point && (stage < 0 || row.event.stage == stage);
        }));
    }

    static Index index(const Trace& trace, Point point, Index after = 0, Op op = Op::None)
    {
        for (; after < trace.size(); ++after)
            if (trace[after].event.point == point &&
                (op == Op::None || trace[after].event.operation == op))
                return after;
        return trace.size();
    }

    static Trace generation(const Trace& log, std::uint64_t id)
    {
        Trace result;
        for (const auto& row : log)
            if (row.event.generation == id || (id && row.event.consumerGeneration == id))
                result.push_back(row);
        return result;
    }

    static int calls(const Trace& log, Op op)
    {
        return static_cast<int>(std::count_if(log.begin(), log.end(), [op](const Observed& row) {
            return row.event.point == Point::EnterCall && row.event.operation == op;
        }));
    }

    static int countedCalls(const Trace& log)
    {
        return calls(log, Op::Read) + calls(log, Op::Send) + calls(log, Op::Receive)
            + calls(log, Op::Transfer) + calls(log, Op::CopyProps);
    }

    static void zeroWork(const Trace& log)
    {
        require(countedCalls(log) == 0 && !calls(log, Op::Seek) && !calls(log, Op::Flush)
                && !count(log, Point::ResetCursor), "expected zero actual decoder work");
    }

    static void reportCalls(const char *route, const Trace& log)
    {
        std::fprintf(stderr, "phase5c2 %s actual seek=%d flush=%d read=%d send=%d receive=%d"
                     " transfer=%d copy-props=%d reset=%d consume=%d\n",
                     route, calls(log, Op::Seek), calls(log, Op::Flush), calls(log, Op::Read),
                     calls(log, Op::Send), calls(log, Op::Receive), calls(log, Op::Transfer),
                     calls(log, Op::CopyProps), count(log, Point::ResetCursor), count(log, Point::Consume));
    }

    static void committed(const View& view, qint64 source, qint64 ui, qint64 pts)
    {
        const auto& s = view.sample;
        require(s.requestId && s.generation && s.precise, "precise request identity");
        require(s.finalSubmitNs >= 0 && s.failureCode == 0 && s.failureOperation.isEmpty()
                && s.result != QStringLiteral("failed"), "successful final sample");
        require(s.requestedUs == ui && s.sourceUs == source && s.decodedUs == pts,
                "sample requested/resolved/decoded coordinates");
        require(view.state.sourceUs == source && view.state.timelineUs == ui && view.pts == pts,
                "committed UI, source and decoded coordinates");
        require(s.ingressNs >= 0 && s.returnedNs >= s.ingressNs && s.dispatchNs >= s.returnedNs &&
                s.finalSubmitNs >= s.dispatchNs, "ordered ingress/return/dispatch/submit timing");
    }

    static void local(Session& c, const Trace& log, const char *route, qint64 source, qint64 pts)
    {
        const auto view = c.view();
        const auto& s = view.sample;
        require(s.route == QLatin1String(route), route);
        committed(view, source, c.ui(source), pts);
        require(s.timeline == c.timeline && s.seekCalls == 0 && s.frames == 0 && s.transfers == 0 &&
                s.warmTransfers == 0 && !s.interopUsed && s.seekNs == -1 && s.decodeNs == -1 &&
                s.warmNs == -1 && s.finalEnqueueNs == -1 &&
                s.keyEnqueueNs == -1 && s.keySubmitNs == -1, "local sample stage and work shape");
        zeroWork(log);
        const auto at = index(log, Point::Submit, 0);
        require(at < log.size() && log[at].gui && log[at].event.requestId == s.requestId &&
                log[at].event.generation == s.generation && count(log, Point::Submit, 2) == 1 &&
                count(log, Point::Submit) == 1 && !count(log, Point::Enqueue) &&
                !count(log, Point::Dispatch) && !count(log, Point::WarmReserve) &&
                !count(log, Point::Acquire), "one synchronous final submit without worker stages");
    }

    static void forward(Session& c, const Trace& full, qint64 request, qint64 pts, qint64 watermark)
    {
        const auto view = c.view();
        const auto& s = view.sample;
        require(s.route == QStringLiteral("forward"), "forward route");
        committed(view, request, c.ui(request), pts);
        const auto log = generation(full, s.generation);
        require(s.seekCalls == 0 && s.seekNs == -1 && s.keyEnqueueNs == -1 && s.keySubmitNs == -1 &&
                s.finalEnqueueNs >= s.dispatchNs && s.finalSubmitNs >= s.finalEnqueueNs &&
                s.frames > 0 && s.frames <= 8 && s.frames == count(log, Point::ForwardOutput),
                "forward reports actual final-only attempt work");
        require(count(log, Point::ForwardAttempt) == 1 && !count(log, Point::ForwardFallback) &&
                count(log, Point::Enqueue, 2) == 1 && count(log, Point::Enqueue) == 1 &&
                count(log, Point::Submit, 2) == 1 && count(log, Point::Submit) == 1 &&
                !calls(log, Op::Seek) && !calls(log, Op::Flush) && !count(log, Point::ResetCursor) &&
                !view.state.asyncCursorDirty && !view.state.asyncSeekBusy, "clean acknowledged continuation");
        const auto at = index(log, Point::ForwardAttempt);
        require(log[at].event.ptsUs == watermark, "forward starts from physical output watermark");
        const auto read = index(log, Point::EnterCall, at + 1, Op::Receive);
        require(read < log.size() && !log[read].gui &&
                log[read].event.cursor == log[at].event.cursor, "actual receive on exclusive worker revision");
    }

    static void parity(const View& actual, const View& oracle, bool timing = true)
    {
        require(actual.pts == oracle.pts && actual.timestamp == oracle.timestamp &&
                actual.sentinel == oracle.sentinel && !oracle.pixels.isNull() &&
                actual.pixels == oracle.pixels, "exact cold oracle PTS/timestamp/sentinel/image parity");
        require(actual.state.presentationWidth == oracle.state.presentationWidth &&
                actual.state.presentationHeight == oracle.state.presentationHeight, "presentation dimensions");
        if (timing)
            require(actual.cadence == oracle.cadence && actual.duration == oracle.duration,
                    "preserved cadence inputs");
    }

    static void samePrefix(const Near& before, const Near& after)
    {
        require(before.prefix == after.prefix && before.terminal == after.terminal &&
                before.boundary == after.boundary && before.seedGeneration == after.seedGeneration,
                "nondestructive prefix probe");
    }

    static void orderedReset(const Trace& log, Index start, bool consume = true)
    {
        const auto seek = index(log, Point::EnterCall, start, Op::Seek);
        const auto flush = index(log, Point::EnterCall, seek + 1, Op::Flush);
        const auto reset = index(log, Point::ResetCursor, flush + 1);
        require(reset < log.size(), "actual seek -> flush -> reset");
        require(log[seek].event.cursor == log[flush].event.cursor &&
                log[seek].event.cursor == log[reset].event.cursor, "one reset revision");
        if (consume) require(index(log, Point::Consume, reset + 1) < log.size(), "consume after reset");
        for (Index i = start; i < reset; ++i)
            require(log[i].event.point != Point::Consume && !(log[i].event.point == Point::EnterCall &&
                    (log[i].event.operation == Op::Read || log[i].event.operation == Op::Send ||
                     log[i].event.operation == Op::Receive)),
                    "no consumption before reset");
    }

    static void vetoed(const Trace& log, Route route, Reason reason = Reason::None)
    {
        const auto veto = std::find_if(log.begin(), log.end(), [=](const Observed& row) {
            const auto& e = row.event;
            return e.point == Point::NearRouteVeto && e.nearRoute == route &&
                (reason == Reason::None ? e.nearReason != Reason::None : e.nearReason == reason);
        });
        require(veto != log.end(), "reasoned route veto");
        if (route == Route::Forward) {
            const auto first = index(log, Point::EnterCall, 0);
            require(!count(log, Point::ForwardAttempt) && first < log.size() &&
                    log[first].event.operation == Op::Seek, "canonical seek is the first actual call");
        }
    }

    static void pops(const Trace& log, const QVector<std::uint64_t>& expected,
                     std::uint64_t seed, std::uint64_t consumer)
    {
        QVector<std::uint64_t> found;
        for (const auto& row : log) {
            if (row.event.point != Point::SeedPop) continue;
            found.push_back(row.event.sentinel);
            require(row.event.generation == seed && row.event.consumerGeneration == consumer,
                    "seed and consuming generation identities");
        }
        require(found == expected, "prefix pop order and count");
    }

    static void effects(const Trace& actual, const Trace& oracle, qint64 ui, bool timeline)
    {
        require(count(actual, Point::MixerSeek) == count(oracle, Point::MixerSeek), "mixer seek parity");
        if (timeline) {
            const auto mixer = index(actual, Point::MixerSeek);
            require(count(actual, Point::MixerSeek) == 1 && actual[mixer].event.positionUs == ui,
                    "single committed mixer seek at timeline coordinate");
        }
    }

    static Settings sized(std::size_t capacity)
    {
        Settings s;
        s.capacity = capacity;
        return s;
    }

    static Settings scripted()
    {
        Settings s;
        s.scripted = true;
        return s;
    }

    static void g1(MediaSet& media)
    {
        Subcases checks;
        const auto path = media.get();
        for (const bool timeline : {false, true}) {
            checks.run(timeline ? "timeline arrows" : "file arrows", [&] {
                Session c(path, {}, timeline), oracle(path, {}, timeline);
                c.prime();
                oracle.prime(22);
                const State before = c.state();
                const auto right = c.mark();
                c.player->stepForward();
                local(c, c.trace(right), "prefix", frameUs(22), frameUs(22));
                parity(c.view(), oracle.view(), false);
                require(c.state().displaySerial == before.displaySerial + 1, "one Right advancement");

                const auto left = c.mark();
                c.player->stepBackward();
                local(c, c.trace(left), "near-cache", frameUs(21), frameUs(21));
                require(c.state().displaySerial == before.displaySerial + 2, "one Left advancement");
                require(!count(c.trace(right), Point::ForwardAttempt), "arrows cannot dispatch forward");
            });
        }
        checks.run("retained and dirty exact repeat", [&] {
            Session c(path, {});
            c.prime();
            const auto s = c.state();
            const auto publications = std::make_pair(c.frames, c.positions.size());
            const auto repeat = c.seek(frameUs(21));
            const auto sample = c.player->lastSeekPerf();
            require(sample.route == QStringLiteral("retained") && sample.seekCalls == 0 &&
                    sample.frames == 0 && sample.seekNs == -1, "clean repeat priority and sample");
            zeroWork(repeat);
            require(s.displaySerial == c.state().displaySerial && count(repeat, Point::Submit) == 0 &&
                    publications == std::make_pair(c.frames, c.positions.size()), "retained emits nothing");
            c.prime(22);
            c.seek(frameUs(21));
            local(c, c.seek(frameUs(21)), "near-cache", frameUs(21), frameUs(21));
        });
        checks.run("prefix before cache and cache before continuation", [&] {
            Session c(path, {});
            c.prime(22);
            c.prime(25);
            c.prime(21);
            local(c, c.seek(frameUs(22)), "prefix", frameUs(22), frameUs(22));
            c.prime(21);
            local(c, c.seek(frameUs(25)), "near-cache", frameUs(25), frameUs(25));
        });
        checks.run("coarse, veto and opt-out", [&] {
            for (int variant = 0; variant < 3; ++variant) {
                Settings settings;
                settings.async = variant != 2;
                const Environment asyncSetting("VEDITOR_ASYNC_SEEK", settings.async ? "1" : "0");
                Session c(path, settings), legacy(path, settings);
                if (settings.async) c.prime();
                if (variant == 1) c.arm(Fault::Admission);
                if (variant == 1) legacy.arm(Fault::Admission);
                const auto log = c.seek(frameUs(22), variant != 0);
                legacy.seek(frameUs(22), variant != 0, true);
                require(canonical(c.player->lastSeekPerf()) && !count(log, Point::ForwardAttempt) &&
                        !count(log, Point::CacheHit), "preserve coarse/veto/disabled route");
                parity(c.view(), legacy.view(), false);
                require(c.player->lastSeekPerf().seekCalls == legacy.player->lastSeekPerf().seekCalls,
                        "preserve legacy seek sample");
            }
        });
        checks.run("arrow supersedes pending slider timer", [&] {
            Session c(path, {});
            c.prime();
            const auto before = c.state().displaySerial;
            const auto at = c.mark();
            c.ingress(frameUs(28));
            c.player->stepForward();
            c.dispatch();
            c.drain(at);
            require(c.state().displaySerial == before + 1 && c.view().pts == frameUs(22) &&
                    c.player->m_seekTimer && !c.player->m_seekTimer->isActive() && !c.state().pendingSeek,
                    "superseded timer cannot overwrite Right");
        });
        checks.run("playing ingress cannot become quiescent", [&] {
            Session c(path, {});
            c.prime();
            c.player->togglePlay();
            waitFor([&] { return c.state().playing; }, "playing before slider ingress");
            const auto log = c.seek(frameUs(22));
            require(canonical(c.player->lastSeekPerf()) && !count(log, Point::CacheHit) &&
                    !count(log, Point::ForwardAttempt), "playing ingress keeps existing route");
        });
        checks.finish();
    }

    static void g2(MediaSet& media)
    {
        Subcases checks;
        for (const bool timeline : {false, true}) {
            for (const std::size_t capacity : {3u, 1u}) {
                checks.run(timeline ? (capacity == 1 ? "timeline capacity 1" : "timeline capacity 3")
                                    : (capacity == 1 ? "file capacity 1" : "file capacity 3"), [&] {
                    Session c(media.get(), sized(capacity), timeline), oracle(media.get(), {}, timeline);
                    c.prime();
                    const auto before = c.view();
                    const int target = capacity == 1 ? 22 : 23;
                    const QVector<std::uint64_t> warm = capacity == 1
                        ? QVector<std::uint64_t>{22} : QVector<std::uint64_t>{22, 23, 24};
                    require(before.nearSnapshot.prefix == warm, "ordered warm handoff before probe");
                    const int frameSignals = c.frames, oracleFrames = oracle.frames;
                    const auto posSignals = c.positions.size(), oraclePositions = oracle.positions.size();
                    const auto oracleSerial = oracle.state().displaySerial;
                    const auto cold = oracle.seek(frameUs(target), true, true);
                    const auto at = c.mark();
                    c.ingress(frameUs(target));
                    c.dispatch();
                    const auto log = c.trace(at);
                    local(c, log, "prefix", frameUs(target), frameUs(target));
                    const auto selected = c.view();
                    parity(selected, oracle.view());
                    const QVector<std::uint64_t> removed = capacity == 1
                        ? QVector<std::uint64_t>{22} : QVector<std::uint64_t>{22, 23};
                    pops(log, removed, before.nearSnapshot.seedGeneration, selected.sample.generation);
                    require(selected.nearSnapshot.prefix == (capacity == 1
                            ? QVector<std::uint64_t>{} : QVector<std::uint64_t>{24}) &&
                            selected.state.cursor == before.state.cursor && !selected.state.asyncCursorDirty &&
                            selected.nearSnapshot.seedGeneration == before.nearSnapshot.seedGeneration &&
                            selected.nearSnapshot.terminal == before.nearSnapshot.terminal &&
                            selected.nearSnapshot.boundary == before.nearSnapshot.boundary &&
                            selected.state.guiHwRefs <= before.state.guiHwRefs,
                            "prefix tail, key, provenance and leases survive commit");
                    require(selected.state.displaySerial - before.state.displaySerial == 1 &&
                            selected.state.displaySerial - before.state.displaySerial ==
                                oracle.state().displaySerial - oracleSerial &&
                            c.frames - frameSignals == oracle.frames - oracleFrames &&
                            c.positions.size() - posSignals == oracle.positions.size() - oraclePositions,
                            "A7 final signal and serial parity");
                    effects(log, cold, c.ui(frameUs(target)), timeline);
                    if (!timeline && capacity == 3) reportCalls("prefix", log);

                    const auto next = c.mark();
                    if (capacity == 1) {
                        c.player->togglePlay();
                        waitFor([&] { return count(c.trace(next), Point::Deadline) == 1; }, "Space deadline");
                        firstPlayback(c, next, target + 1);
                    } else {
                        c.player->stepForward();
                        const auto step = c.trace(next);
                        local(c, step, "prefix", frameUs(24), frameUs(24));
                        pops(step, {24}, before.nearSnapshot.seedGeneration, c.player->lastSeekPerf().generation);
                    }
                });
            }
        }
        checks.finish();
    }

    static void g3(MediaSet& media)
    {
        Subcases checks;
        for (const Input terminal : {Input::EofTerminal, Input::ErrorTerminal}) {
            checks.run(terminal == Input::EofTerminal ? "latched EOF" : "latched error", [&] {
                Session c(media.get(), sized(1));
                c.prime();
                c.input(terminal);
                const auto before = c.nearSnapshot();
                require(before.terminal && before.prefix == QVector<std::uint64_t>{22}, "fixture terminal after head");
                local(c, c.seek(frameUs(22)), "prefix", frameUs(22), frameUs(22));
                require(c.nearSnapshot().terminal && c.nearSnapshot().prefix.isEmpty() &&
                        c.nearSnapshot().boundary == before.boundary, "terminal stays behind consumed frame");
                const auto at = c.mark();
                c.player->togglePlay();
                waitFor([&] {
                    const auto log = c.trace(at);
                    return count(log, Point::SeedTerminal) || count(log, Point::Failed) ||
                           count(log, Point::Pause) || count(log, Point::MixerStop);
                }, "normal terminal result after draining the tail");
                require(c.view().pts == frameUs(22), "terminal does not publish an extra frame");
            });
        }
        struct Trial { Input input; qint64 request; bool outPoint; const char *name; };
        for (const auto& t : {
                Trial{Input::BoundaryFrame, frameUs(23) - 1'000, true, "exclusive boundary"},
                Trial{Input::SeedKeyMismatch, frameUs(23), false, "cursor key mismatch"},
                Trial{Input::SeedEpochMismatch, frameUs(23), false, "epoch mismatch"},
                Trial{Input::Lookahead, frameUs(23), false, "unaccounted lookahead"},
                Trial{Input::PrefixMissingPts, frameUs(23), false, "missing PTS"},
                Trial{Input::PrefixNonIncreasingPts, frameUs(23), false, "non-increasing PTS"},
                Trial{Input::PrefixErrorItem, frameUs(23), false, "intervening recoverable error"},
                Trial{Input::EofTerminal, frameUs(25), false, "beyond terminal"}}) {
            checks.run(t.name, [&] {
                Session c(media.get(), {}, t.outPoint, t.outPoint ? frameUs(23) : frameUs(70));
                c.prime();
                c.input(t.input);
                const auto before = c.nearSnapshot();
                std::optional<Near> atVeto;
                c.guiObserver = [&](const Event& e) {
                    if (e.point == Point::NearRouteVeto && e.nearRoute == Route::Prefix && !atVeto)
                        atVeto = c.nearSnapshot();
                };
                const auto log = c.seek(t.request);
                c.guiObserver = {};
                require(atVeto.has_value(), "A54 prefix miss observer");
                samePrefix(before, *atVeto);
                require(!count(log, Point::SeedPop) && c.player->lastSeekPerf().route != QStringLiteral("prefix"),
                        "miss neither pops nor commits the prefix");
            });
        }
        checks.finish();
    }

    static void g4(MediaSet& media)
    {
        Subcases checks;
        for (int variant = 0; variant < 3; ++variant) {
            checks.run(variant == 0 ? "real indexed P-frame GOP" :
                       variant == 1 ? "empty prefix" : "delayed output/pending packet", [&] {
                const auto path = media.get(variant == 2 ? Media::Delayed : Media::Regular);
                Session c(path, {}), oracle(path, {});
                c.inspectPackets = true;
                if (variant == 1) c.input(Input::SuppressNextWarm);
                c.prime();
                const auto before = c.view();
                require(before.nearSnapshot.framePeriodUs == frameUs(1) && before.nearSnapshot.windowUs == 250'000 &&
                        before.nearSnapshot.toleranceUs == frameUs(1), "fixture F/W/T");
                require(c.player->m_v1Start > 0, "nonzero stream start");
                if (variant == 0) {
                    auto *stream = c.player->m_formatCtx->streams[c.player->m_videoStreamIndex];
                    require(avformat_index_get_entries_count(stream) >= 2, "real sync index");
                }
                const auto warm = variant == 1 ? QVector<std::uint64_t>{} : QVector<std::uint64_t>{22, 23, 24};
                require(before.nearSnapshot.prefix == warm, "expected actual prefix");
                if (variant == 2)
                    require(c.reorderedPackets > 0, "delayed fixture has actual reordered B-frame packets");
                const auto readsBefore = c.packetsRead.load();
                const auto log = c.seek(frameUs(25));
                forward(c, log, frameUs(25), frameUs(25), frameUs(variant == 1 ? 21 : 24));
                require(c.state().cursor.cursorRevision == before.state.cursor.cursorRevision + 1,
                        "one logical revision without decoder reset");
                if (variant != 1) {
                    const auto discard = index(log, Point::SeedDiscard);
                    require(count(log, Point::SeedDiscard) == 1 && !count(log, Point::SeedPop) &&
                            log[discard].event.generation == before.nearSnapshot.seedGeneration,
                            "retire full prefix with original provenance");
                }
                if (variant == 2) {
                    const auto attemptAt = index(log, Point::ForwardAttempt);
                    const auto outputAt = index(log, Point::ForwardOutput, attemptAt + 1);
                    const auto readAt = index(log, Point::EnterCall, attemptAt + 1, Op::Read);
                    require((before.state.pendingPacket &&
                             index(log, Point::EnterCall, attemptAt + 1, Op::Send) < readAt) ||
                            (outputAt < readAt && c.packetsRead >= readsBefore),
                            "pending input or delayed output survives continuation");
                }
                oracle.prime(25);
                parity(c.view(), oracle.view());
                if (variant == 0) reportCalls("forward", log);
            });
        }
        checks.finish();
    }

    static void g5(MediaSet& media)
    {
        Subcases checks;
        const auto path = media.get();
        checks.run("inclusive W", [&] {
            Session c(path, {}), oracle(path, {});
            c.input(Input::SuppressNextWarm);
            c.prime();
            forward(c, c.seek(1'090'000), 1'090'000, frameUs(28), frameUs(21));
            oracle.seek(1'090'000, true, true);
            parity(c.view(), oracle.view(), false);
        });
        struct Trial { qint64 source; qint64 target; Reason reason; const char *name; };
        for (const auto& t : {
                Trial{840'000, 1'091'000, Reason::Window, "W + 1 ms"},
                Trial{821'000, 840'000, Reason::Window, "zero displayed delta"},
                Trial{840'000, 799'000, Reason::Window, "backward delta"},
                Trial{1'200'000, 1'320'000, Reason::NoProof, "next GOP within W"}}) {
            checks.run(t.name, [&] {
                Session c(path, {});
                c.input(Input::SuppressNextWarm);
                c.seek(t.source, true, true);
                const auto log = c.seek(t.target);
                vetoed(log, Route::Forward, t.reason);
                require(canonical(c.player->lastSeekPerf()), "admission veto commits canonical result");
            });
        }
        for (const auto& item : {
                std::make_pair(Input::MissingIndex, Reason::NoProof),
                std::make_pair(Input::RoundedAnchor, Reason::RoundedAnchor),
                std::make_pair(Input::SeedKeyMismatch, Reason::CursorKey),
                std::make_pair(Input::EofTerminal, Reason::Terminal),
                std::make_pair(Input::Draining, Reason::Drain),
                std::make_pair(Input::Lookahead, Reason::Lookahead)}) {
            checks.run("cursor or proof input", [&] {
                Session c(path, {});
                c.prime();
                c.input(item.first);
                vetoed(c.seek(frameUs(25)), Route::Forward, item.second);
            });
        }
        checks.run("half-open out point", [&] {
            Session c(path, {}, true, frameUs(25));
            c.prime();
            const auto log = c.seek(frameUs(25));
            require(!count(log, Point::ForwardAttempt) && !count(log, Point::SeedPop),
                    "clip out point cannot reuse the outgoing cursor");
            require(c.state().activeEntry == 1, "clamped request lands in the adjacent entry");
        });
        checks.run("dirty cursor", [&] {
            Session c(path, {});
            c.primeAhead();
            vetoed(c.seek(frameUs(25)), Route::Forward, Reason::Dirty);
        });
        checks.run("unacknowledged at ingress", [&] {
            Session c(path, {});
            c.prime();
            const auto at = c.mark();
            c.player->forceNextSeekCanonicalForTest();
            c.ingress(frameUs(27));
            c.hold(Point::BeforeCall, Op::Seek, true);
            c.dispatch();
            waitFor([&] { return c.atBarrier(); }, "held canonical decoder reservation");
            const auto old = c.player->m_asyncGen;
            c.ingress(frameUs(25));
            c.release();
            c.dispatch();
            c.drain(at);
            const auto log = c.trace(at);
            const auto next = c.player->lastSeekPerf().generation;
            require(next != old && canonical(c.player->lastSeekPerf()), "busy ingress takes canonical path");
            vetoed(generation(log, next), Route::Forward, Reason::Unacknowledged);
        });
        checks.finish();
    }

    static Trace fallback(Session& c, const Trace& log, Reason reason, bool success)
    {
        const auto at = index(log, Point::ForwardFallback);
        require(at < log.size() && count(log, Point::ForwardFallback) == 1 &&
                count(log, Point::ForwardAttempt) == 1 && log[at].event.nearReason == reason,
                "one reasoned forward fallback");
        require(index(log, Point::Submit) > at && index(log, Point::Enqueue) > at &&
                index(log, Point::SeedAdopt) > at, "no speculative publication");
        const auto seek = index(log, Point::EnterCall, at + 1, Op::Seek);
        require(seek < log.size() &&
                log[seek].event.cursor.cursorRevision > log[at].event.cursor.cursorRevision &&
                (c.lastSeekFlags & AVSEEK_FLAG_BACKWARD),
                "fallback allocates a fresh reset revision and seeks backward");
        if (success) {
            orderedReset(log, at + 1);
            const auto s = c.player->lastSeekPerf();
            require(canonical(s) && s.seekCalls == calls(log, Op::Seek) &&
                    s.frames == count(log, Point::DecodedOutput) &&
                    s.transfers == calls(log, Op::Transfer) && count(log, Point::Submit, 2) == 1 &&
                    c.state().cursor == log[seek].event.cursor, "truthful combined fallback counters and cursor");
        } else {
            require(count(log, Point::Failed) && !count(log, Point::Submit, 2) &&
                    c.player->lastSeekPerf().result == QStringLiteral("failed") &&
                    c.player->lastSeekPerf().failureCode < 0 &&
                    !c.player->lastSeekPerf().failureOperation.isEmpty(), "canonical failure is observable");
        }
        return Trace(log.begin(), log.begin() + at);
    }

    static void g6(MediaSet& media)
    {
        Subcases checks;
        const auto path = media.get();
        struct Trial { Patch patch; Reason reason; int prime; qint64 target, pts; const char *name; };
        for (const auto& t : {
                Trial{Patch::Eof, Reason::Eof, 21, frameUs(25), 0, "unexpected EOF"},
                Trial{Patch::Recoverable, Reason::Recoverable, 21, frameUs(25), 0, "read error"},
                Trial{Patch::Fatal, Reason::Fatal, 21, frameUs(25), 0, "send error"},
                Trial{Patch::NonIncreasing, Reason::NonIncreasingPts, 21, frameUs(25), frameUs(21), "reordered PTS"},
                Trial{Patch::NoPts, Reason::MissingPts, 21, frameUs(25), 0, "missing PTS"},
                Trial{Patch::Key, Reason::NewGop, 30, 1'250'000, 0, "new key output"},
                Trial{Patch::Pts, Reason::NewGop, 30, 1'250'000, frameUs(32), "new indexed GOP without key flag"},
                Trial{Patch::Pts, Reason::Overshoot, 21, frameUs(22), frameUs(23) + 1, "T + 1 us"}}) {
            checks.run(t.name, [&] {
                Session c(path, scripted()), oracle(path, scripted());
                c.input(Input::SuppressNextWarm);
                c.prime(t.prime);
                c.script(t.patch, Scope::Forward, t.pts);
                const auto log = c.seek(t.target);
                fallback(c, log, t.reason, true);
                require(c.patch == Patch::None && c.player->lastSeekPerf().sourceUs == t.target,
                        "fault was consumed and fallback uses original target");
                oracle.seek(t.target, true, true);
                parity(c.view(), oracle.view(), false);
            });
        }
        checks.run("T exactly with microsecond scripted output", [&] {
            Session c(path, scripted()), oracle(path, scripted());
            c.input(Input::SuppressNextWarm);
            c.prime();
            c.script(Patch::Pts, Scope::Forward, frameUs(23));
            oracle.script(Patch::Pts, Scope::Any, frameUs(23), 22);
            oracle.seek(frameUs(22), true, true);
            const auto log = c.seek(frameUs(22));
            forward(c, log, frameUs(22), frameUs(23), frameUs(21));
            parity(c.view(), oracle.view(), false);
        });
        checks.run("inclusive output/call/time limits", [&] {
            Session baseline(path, {});
            baseline.input(Input::SuppressNextWarm);
            baseline.prime();
            const auto log = baseline.seek(frameUs(22));
            forward(baseline, log, frameUs(22), frameUs(22), frameUs(21));
            const auto end = index(log, Point::ForwardOutput);
            require(end < log.size(), "one baseline speculative output");
            const auto ops = countedCalls(Trace(log.begin(), log.begin() + end));
            require(ops > 0 && ops <= 128, "baseline call count");
            Settings cfg;
            cfg.outputs = 7;
            cfg.calls = static_cast<std::size_t>(128 - ops);
            Session c(path, cfg);
            c.input(Input::SuppressNextWarm);
            c.prime();
            // Enter at elapsed zero and move to 20 ms inside the candidate call.
            c.clockAtOutput = 20'000'000;
            const auto result = c.seek(frameUs(22));
            forward(c, result, frameUs(22), frameUs(22), frameUs(21));
            require(c.player->lastSeekPerf().frames == 1, "pre-increments excluded from actual work");
        });
        for (const auto reason : {Reason::OutputBudget, Reason::CallBudget, Reason::TimeBudget}) {
            checks.run("independent exhausted budget", [&] {
                Settings cfg;
                if (reason == Reason::OutputBudget) cfg.outputs = 8;
                if (reason == Reason::CallBudget) cfg.calls = 128;
                Session c(path, cfg), oracle(path, {});
                c.input(Input::SuppressNextWarm);
                c.prime();
                if (reason == Reason::TimeBudget) c.clockAtOutput = 20'000'001;
                const auto partial = fallback(c, c.seek(frameUs(22)), reason, true);
                if (reason == Reason::TimeBudget)
                    require(calls(partial, Op::Receive) > 0, "timeout checked after candidate-producing call");
                else
                    require(countedCalls(partial) == 0 && !count(partial, Point::ForwardOutput),
                            "no ninth output attempt or 129th counted operation");
                oracle.prime(22);
                parity(c.view(), oracle.view(), false);
            });
        }
        checks.run("time budget expired before entering next call", [&] {
            Session c(path, {});
            c.input(Input::SuppressNextWarm);
            c.prime();
            c.jumpOnClockRead = 2;
            const auto partial = fallback(c, c.seek(frameUs(22)), Reason::TimeBudget, true);
            require(countedCalls(partial) == 0, "expiration before entry suppresses actual work");
        });
        for (const bool failSeek : {false, true}) {
            checks.run(failSeek ? "fallback seek failure" : "fallback flush failure", [&] {
                Session c(path, {});
                c.input(Input::SuppressNextWarm);
                c.prime();
                const auto serial = c.state().displaySerial;
                c.script(Patch::Eof, Scope::Forward);
                if (failSeek) c.seekError = AVERROR(EIO);
                else c.flushError = AVERROR(EIO);
                const auto log = c.seek(frameUs(22));
                fallback(c, log, Reason::Eof, false);
                require(c.state().displaySerial == serial && c.view().pts == frameUs(21),
                        "failed fallback leaves committed display");
            });
        }
        checks.finish();
    }

    static void ownership(const Trace& log)
    {
        std::optional<std::uint64_t> active;
        for (const auto& row : log) {
            const auto& e = row.event;
            if (e.point == Point::Acquire) {
                require(!active.has_value(), "exclusive decoder owner");
                active = e.generation;
            } else if (e.point == Point::Acknowledge && active == e.generation) {
                active.reset();
            } else if (e.point == Point::CodecClose) {
                require(!active.has_value(), "acknowledgement before decoder close");
            } else if (e.point == Point::EnterCall && row.gui) {
                require(!active.has_value(), "GUI cannot call FFmpeg while worker owns it");
            } else if (e.point == Point::EnterCall && !row.gui && active) {
                require(e.generation == *active, "worker invocation belongs to current reservation");
            }
        }
        require(!active, "worker returned decoder ownership");
    }

    static void leases(const Trace& log)
    {
        std::map<std::pair<std::uintptr_t, bool>, int> refs;
        int gui = 0, worker = 0;
        for (const auto& row : log) {
            const auto& e = row.event;
            if (!e.hardware || (e.point != Point::FrameRetain && e.point != Point::FrameRelease)) continue;
            require(e.nearRoute != Route::Cache, "cache cannot acquire a hardware lease");
            const int delta = e.point == Point::FrameRetain ? 1 : -1;
            auto& held = refs[{e.identity, e.guiHeld}];
            held += delta;
            (e.guiHeld ? gui : worker) += delta;
            require(held >= 0 && gui >= 0 && worker >= 0 && gui <= 3 && worker <= 2,
                    "hardware identity and lease bounds");
        }
        require(gui == 0 && worker == 0, "balanced hardware lease release");
    }

    static void g7(MediaSet& media)
    {
        Subcases checks;
        const std::array<Op, 4> operations{Op::Read, Op::Send, Op::Receive, Op::Transfer};
        const std::array<Point, 3> boundaries{Point::BeforeCall, Point::EnterCall, Point::ExitCall};
        for (std::size_t op = 0; op < operations.size(); ++op) {
            for (std::size_t phase = 0; phase < boundaries.size(); ++phase) {
                const std::string name = "operation " + std::to_string(static_cast<int>(operations[op]))
                    + " boundary " + std::to_string(static_cast<int>(boundaries[phase]));
                checks.run(name.c_str(), [&] {
                    Session c(media.get(), {});
                    c.prime();
                    if (operations[op] == Op::Transfer) {
                        c.input(Input::SyntheticPool);
                        c.reserve = 0;
                        c.vetoInterop = true;
                        c.script(Patch::Hardware, Scope::Forward);
                    }
                    const auto at = c.mark();
                    c.ingress(frameUs(28));
                    const auto old = c.player->m_asyncGen;
                    c.hold(boundaries[phase], operations[op], true);
                    c.dispatch();
                    waitFor([&] { return c.atBarrier(); }, "worker reached real call boundary");

                    const auto action = (op + phase) % 3;
                    if (action == 0) {
                        c.ingress(frameUs(44));
                        c.release();
                        c.dispatch();
                        c.drain(at);
                    } else if (action == 1) {
                        c.player->stop();
                        c.drain(at);
                    } else {
                        // Revoke in the destructor releases the gate. Releasing it
                        // before destruction would leave a race with publication.
                        delete c.player.data();
                    }
                    const auto log = c.trace(at);
                    const auto revoked = generation(log, old);
                    const auto ack = index(revoked, Point::Acknowledge);
                    require(ack < revoked.size() && revoked[ack].event.cursorDirty,
                            "revoked forward movement/retired prefix leaves dirty");
                    require(!count(revoked, Point::Submit) && !count(revoked, Point::SeedAdopt) &&
                            !count(revoked, Point::ForwardFallback), "no late submit, seed or fallback");
                    const auto holdAt = index(revoked, boundaries[phase], 0, operations[op]);
                    require(holdAt < ack, "boundary precedes acknowledgement");
                    if (phase == 0)
                        require(index(revoked, Point::EnterCall, holdAt + 1, operations[op]) == revoked.size(),
                                "revoke at BeforeCall suppresses that invocation");
                    else
                        require(index(revoked, Point::EnterCall, 0, operations[op]) < ack,
                                "entered invocation traced before acknowledgement");
                    ownership(log);
                    c.destroy();
                    leases(c.trace());
                    if (operations[op] == Op::Transfer)
                        require(c.hwMade > 0 && c.hwMade == c.hwReleased, "A57 synthetic transfer refs released");
                });
            }
        }
        checks.finish();
    }

    static void g8(MediaSet& media)
    {
        Subcases checks;
        for (const bool timeline : {false, true}) {
            checks.run(timeline ? "timeline revisits" : "file revisits", [&] {
                Session c(media.get(), {}, timeline), oracle(media.get(), {}, timeline);
                c.prime();
                c.prime(22);
                std::array<View, 2> oracleViews;
                std::array<Trace, 2> oracleLogs;
                std::array<int, 2> oracleFrames{};
                std::array<std::size_t, 2> oraclePositions{};
                for (int i = 0; i < 2; ++i) {
                    const auto frames = oracle.frames;
                    const auto positions = oracle.positions.size();
                    oracleLogs[i] = oracle.seek(frameUs(21 + i), true, true);
                    oracleViews[i] = oracle.view();
                    oracleFrames[i] = oracle.frames - frames;
                    oraclePositions[i] = oracle.positions.size() - positions;
                }
                const auto cursor = c.state().cursor;
                const auto records = c.nearSnapshot().records;
                require(records == 2, "only committed software selections prime the LRU");
                for (int i = 0; i < 20; ++i) {
                    const auto n = i % 2;
                    const auto source = frameUs(21 + n);
                    const auto prior = c.view();
                    const auto posCount = c.positions.size();
                    const auto frames = c.frames;
                    bool dirtyAtSubmit = false;
                    c.guiObserver = [&](const Event& e) {
                        if (e.point == Point::Submit) dirtyAtSubmit = c.state().asyncCursorDirty;
                    };
                    const auto log = c.seek(source);
                    c.guiObserver = {};
                    local(c, log, "near-cache", source, source);
                    const auto hit = c.view();
                    parity(hit, oracleViews[n]);
                    effects(log, oracleLogs[n], c.ui(source), timeline);
                    require(dirtyAtSubmit && hit.state.asyncCursorDirty && hit.state.cursor == cursor &&
                            hit.nearSnapshot.hits == prior.nearSnapshot.hits + 1 && hit.nearSnapshot.records == records &&
                            hit.nearSnapshot.cacheHwRefs == 0 && !count(log, Point::SeedPop) &&
                            count(log, Point::SeedDiscard) <= 1, "dirty/cache state published atomically");
                    require(hit.state.displaySerial == prior.state.displaySerial + 1 &&
                            c.frames - frames == oracleFrames[n] &&
                            c.positions.size() - posCount == oraclePositions[n] &&
                            !c.positions.empty() && std::llround(c.positions.back() * 1e6) == c.ui(source),
                            "one final publication with oracle side effects");
                    if (!timeline && i == 0) reportCalls("near-cache", log);
                }
            });
        }
        checks.finish();
    }

    static void g9(MediaSet& media)
    {
        Subcases checks;
        for (const qint64 key : {860'000LL, 859'000LL}) {
            checks.run(key == 860'000 ? "500,000 us inclusive" : "501,000 us miss", [&] {
                Session c(media.get(), {}), oracle(media.get(), {});
                c.seek(key, true, true);
                require(c.view().pts == frameUs(22), "off-grid key primes selected frame 22");
                c.prime(34);
                const auto log = c.seek(key);
                oracle.seek(key, true, true);
                if (key == 860'000)
                    local(c, log, "near-cache", key, frameUs(22));
                else {
                    vetoed(log, Route::Cache, Reason::Radius);
                    require(canonical(c.player->lastSeekPerf()), "outside radius uses canonical");
                }
                parity(c.view(), oracle.view(), false);
            });
        }
        checks.run("one microsecond difference on VFR", [&] {
            Session c(media.get(Media::Vfr), {}), oracle(media.get(Media::Vfr), {});
            c.seek(932'000, true, true);
            require(c.view().pts == 933'000, "irregular decoded VFR PTS");
            c.prime(26);
            const auto log = c.seek(932'001);
            vetoed(log, Route::Cache, Reason::ExactKey);
            oracle.seek(932'001, true, true);
            require(canonical(c.player->lastSeekPerf()) && c.player->lastSeekPerf().sourceUs == 932'001,
                    "no alias for adjacent microsecond keys");
            parity(c.view(), oracle.view(), false);
        });
        checks.run("different entry mappings at equal source PTS", [&] {
            Session c(media.get(), {}, true), oracle(media.get(), {}, true);
            c.prime();
            auto entries = sequence(media.get(), frameUs(23));
            entries[1].clipIn = 0.4;
            entries[1].timelineEnd = entries[1].timelineStart + 2.0;
            entries[1].clipOut = 2.4;
            c.player->setSequence(entries);
            oracle.player->setSequence(entries);
            c.offset = oracle.offset = std::llround(entries[1].timelineStart * 1e6) - 400'000;
            const auto log = c.seek(frameUs(21));
            oracle.seek(frameUs(21), true, true);
            require(!count(log, Point::CacheHit) && c.state().activeEntry == 1 &&
                    c.player->lastSeekPerf().requestedUs == c.ui(frameUs(21)), "source PTS does not alias entries");
            parity(c.view(), oracle.view(), false);
        });
        for (const auto p : {Patch::None, Patch::NoPts, Patch::Pts, Patch::Earlier, Patch::Eof}) {
            const char *name = p == Patch::None ? "coarse result" :
                p == Patch::NoPts ? "estimated NOPTS" : p == Patch::Pts ? "lateness above T" :
                p == Patch::Earlier ? "earlier-than-target EOF result" : "natural EOF hold";
            checks.run(name, [&] {
                Session c(media.get(), scripted()), oracle(media.get(), scripted());
                const bool tail = p == Patch::Earlier || p == Patch::Eof;
                const qint64 source = p == Patch::Eof ? frameUs(95) + 20'000 :
                    p == Patch::Earlier ? frameUs(95) - 1'000 : frameUs(22);
                c.prime(tail ? 89 : 21);
                const auto before = c.nearSnapshot();
                if (p != Patch::None && p != Patch::Eof) {
                    const qint64 timestamp = p == Patch::Earlier ? source - 1 : source + frameUs(1) + 1;
                    c.script(p, Scope::Any, timestamp, tail ? 95 : 22);
                }
                const auto unproven = c.seek(source, p != Patch::None, true);
                require(c.nearSnapshot().inserts == before.inserts && c.nearSnapshot().hits == before.hits,
                        "unproven selection excluded from LRU");
                if (p != Patch::None)
                    require(c.nearSnapshot().rejects > before.rejects, "unproven selection rejection traced");
                if (tail)
                    require(count(unproven, Point::Submit, 2) == 1 && c.view().pts < source,
                            "canonical path can publish an earlier EOF frame");
                if (p == Patch::Pts)
                    require(c.view().pts == source + frameUs(1) + 1,
                            "canonical selection is valid above the fast-path tolerance");
                c.patch = Patch::None;
                c.prime(tail ? 89 : 26);
                const auto log = c.seek(source);
                oracle.seek(source, true, true);
                require(!count(log, Point::CacheHit) && canonical(c.player->lastSeekPerf()),
                        "unproven selection cannot be revisited as precise cache hit");
                parity(c.view(), oracle.view(), false);
            });
        }
        checks.finish();
    }

    static Frame backed(int n, std::size_t charge, std::atomic<int>& releases)
    {
        Frame frame = newFrame();
        frame->format = AV_PIX_FMT_YUV420P;
        frame->width = width;
        frame->height = height;
        frame->pts = frame->best_effort_timestamp = (streamStartFrames + n) * 40;
        frame->duration = 40;
        frame->buf[0] = trackedBuffer(charge, releases);
        require(frame->buf[0], "allocate instrumented pixel backing");
        frame->data[0] = frame->buf[0]->data;
        frame->data[1] = frame->data[0] + width * height;
        frame->data[2] = frame->data[1] + width * height / 4;
        frame->linesize[0] = width;
        frame->linesize[1] = frame->linesize[2] = width / 2;
        pattern(frame.get(), n, 0);
        return frame;
    }

    static void cacheCounts(const Session& c, std::size_t records, std::size_t bytes)
    {
        const auto cache = c.nearSnapshot();
        require(cache.records == records && cache.chargedBytes == bytes && cache.cacheHwRefs == 0,
                "exact record/charge/lease accounting");
    }

    static void insert(Session& c, const Frame& frame, qint64 source, Reason expected = Reason::None)
    {
        const auto at = c.mark();
        const auto before = c.nearSnapshot();
        require(c.player->insertNearFrameForTest(c.ui(source), frame.get()) == expected,
                "production cache insertion result");
        const auto after = c.nearSnapshot();
        const auto log = c.trace(at);
        if (expected == Reason::None) {
            require(after.inserts == before.inserts + 1 && count(log, Point::CacheInsert) == 1,
                    "one raw frame insertion");
        } else {
            require(after.inserts == before.inserts && after.records == before.records &&
                    after.chargedBytes == before.chargedBytes && after.evictions == before.evictions &&
                    after.releases == before.releases && after.rejects == before.rejects + 1 &&
                    count(log, Point::CacheReject) == 1, "rejected staging leaves residents intact");
        }
    }

    static void g10(MediaSet& media)
    {
        Subcases checks;
        constexpr auto smallBufferBytes = std::size_t{128 * 1024};
        checks.run("record limit and promotion", [&] {
            std::atomic<int> releases{0};
            Session c(media.get(), {});
            for (int n = 1; n <= 12; ++n) {
                insert(c, backed(n, smallBufferBytes, releases), frameUs(n));
                cacheCounts(c, n, n * smallBufferBytes);
                require(releases == 0, "resident backing alive");
            }
            local(c, c.seek(frameUs(1)), "near-cache", frameUs(1), frameUs(1));
            insert(c, backed(13, smallBufferBytes, releases), frameUs(13));
            cacheCounts(c, 12, 12 * smallBufferBytes);
            require(c.nearSnapshot().releases == 1 && c.nearSnapshot().evictions == 1 && releases == 1,
                    "13th record evicts the former second-oldest");
            local(c, c.seek(frameUs(1)), "near-cache", frameUs(1), frameUs(1));
            const auto miss = c.seek(frameUs(2));
            vetoed(miss, Route::Cache, Reason::ExactKey);
            require(!count(miss, Point::CacheHit), "evicted key remains absent");
            c.destroy();
            require(releases == 13, "all instrumented record backing released");
        });
        checks.run("byte limit, replacement, side data and rejected staging", [&] {
            std::atomic<int> releases{0};
            Session c(media.get(), {});
            for (int n = 1; n <= 5; ++n) {
                insert(c, backed(n, 16 * MiB, releases), frameUs(n));
                const auto residents = static_cast<std::size_t>(std::min(n, 4));
                cacheCounts(c, residents, residents * 16 * MiB);
                require(c.nearSnapshot().releases == (n == 5 ? 1u : 0u) &&
                        c.nearSnapshot().evictions == (n == 5 ? 1u : 0u), "inclusive byte limit release/eviction");
            }

            auto padded = backed(5, smallBufferBytes, releases);
            constexpr std::size_t extra = 130, side = 777;
            padded->extended_buf = static_cast<AVBufferRef**>(av_calloc(1, sizeof(AVBufferRef*)));
            require(padded->extended_buf != nullptr, "allocate extended buffer table");
            padded->extended_buf[0] = trackedBuffer(extra, releases);
            require(padded->extended_buf[0] != nullptr, "allocate extended backing");
            padded->nb_extended_buf = 1;
            require(av_frame_new_side_data(padded.get(), AV_FRAME_DATA_A53_CC, side) != nullptr,
                    "allocate known side-data backing");
            insert(c, padded, frameUs(5));
            padded.reset();
            cacheCounts(c, 4, 48 * MiB + smallBufferBytes + extra + side);
            require(c.nearSnapshot().releases == 2 && c.nearSnapshot().evictions == 1 && releases == 2,
                    "replacement recharges padded extent and releases old reference");

            insert(c, backed(6, 64 * MiB + 1, releases), frameUs(6), Reason::Oversize);
            auto unknown = backed(6, smallBufferBytes, releases);
            unknown->buf[0]->size = 0;
            insert(c, unknown, frameUs(6), Reason::Extent);
            unknown.reset();
            auto overflow = backed(6, smallBufferBytes, releases);
            overflow->buf[1] = trackedBuffer(1, releases);
            require(overflow->buf[1], "allocate overflow metadata backing");
            overflow->buf[1]->size = std::numeric_limits<std::size_t>::max();
            insert(c, overflow, frameUs(6), Reason::Overflow);
            overflow.reset();
            c.arm(Fault::NearCacheReference);
            insert(c, backed(6, smallBufferBytes, releases), frameUs(6), Reason::Allocation);
            require(c.faultCalls == 1, "one-shot allocation fault reached actual reference acquisition");
            cacheCounts(c, 4, 48 * MiB + smallBufferBytes + extra + side);
            for (const int n : {2, 3, 4, 5})
                local(c, c.seek(frameUs(n)), "near-cache", frameUs(n), frameUs(n));
            c.destroy();
            require(releases == 12, "replacement, rejected sources and resident backing balance at teardown");
        });
        checks.finish();
    }

    static void g11(MediaSet& media)
    {
        Subcases checks;
        using Change = std::pair<const char*, std::function<void(Session&)>>;
        const auto path = media.get();
        const auto distinct = media.get(Media::Distinct);
        const std::vector<Change> changes{
            {"same-path reopen", [](Session& c) { c.player->loadFile(c.path); }},
            {"second file at equal PTS", [&](Session& c) { c.player->loadFile(distinct); }},
            {"proxy replacement", [](Session& c) { c.input(Input::ProxyReplacement); }},
            {"stream change", [](Session& c) { c.input(Input::StreamChange); }},
            {"primary decoder reset/promotion", [](Session& c) { c.input(Input::DecoderReset); }},
            {"device rebind", [](Session& c) { c.input(Input::DeviceRebind); }},
            {"format discontinuity", [](Session& c) { c.input(Input::FormatDiscontinuity); }},
            {"entry trim and remap", [](Session& c) { c.setTimeline(frameUs(65), 2'040'000); }},
            {"entry speed mapping", [](Session& c) {
                auto entries = sequence(c.path, frameUs(70));
                entries[0].speed = 1.25;
                entries[0].timelineEnd = entries[0].timelineStart +
                    (entries[0].clipOut - entries[0].clipIn) / entries[0].speed;
                entries[1].timelineStart = entries[0].timelineEnd;
                entries[1].timelineEnd = entries[1].timelineStart + 1.6;
                c.player->setSequence(entries);
            }},
            {"entry reverse state", [](Session& c) {
                c.player->setSequence(sequence(c.path, frameUs(70)), {true, false});
            }},
            {"timeline/content revision", [](Session& c) { c.input(Input::ContentRevision); }},
            {"effect epoch without mapping change", [](Session& c) {
                const auto mapping = c.player->m_mapping;
                c.setEffect(VideoEffectType::Invert);
                require(c.player->m_mapping == mapping, "effect update leaves mapping unchanged");
            }},
            {"preview quality", [](Session& c) { c.player->setPreviewMaxLongSide(160); }},
            {"display acceleration", [](Session& c) { c.player->setGLAcceleration(true); }},
            {"project output", [](Session& c) { c.player->setProjectOutputSize(QSize(160, 90)); }},
            {"proxy divisor", [](Session& c) { c.player->setProxyDivisor(2); }},
            {"stop", [](Session& c) { c.player->stop(); }},
            {"disable async", [](Session& c) { c.input(Input::DisableAsync); }},
            {"generation exhaustion", [](Session& c) { c.input(Input::ExhaustGeneration); }},
        };
        for (const auto& changeCase : changes) {
            checks.run(changeCase.first, [&] {
                const auto& [label, change] = changeCase;
                const bool timeline = std::string(label).find("entry ") == 0;
                Session c(path, {}, timeline), oracle(path, {}, timeline);
                c.prime(20);
                c.prime(21);
                oracle.prime(21);
                const auto before = c.view();
                require(before.nearSnapshot.records >= 2 && !before.nearSnapshot.prefix.isEmpty(), "cache and warm cursor primed");
                const auto at = c.mark();
                change(c);
                change(oracle);
                const auto retired = c.nearSnapshot();
                require(retired.epoch > before.nearSnapshot.epoch && retired.records == 0 && retired.chargedBytes == 0 &&
                        retired.invalidations > before.nearSnapshot.invalidations &&
                        retired.releases >= before.nearSnapshot.releases + before.nearSnapshot.records &&
                        count(c.trace(at), Point::CacheInvalidate) > 0, "invalidate records before readmission");
                const auto barrier = c.trace(at);
                const auto close = index(barrier, Point::CodecClose);
                if (close != barrier.size())
                    require(index(barrier, Point::CacheInvalidate) < close, "cache clears before closing decoder");
                const auto log = c.seek(frameUs(20));
                oracle.seek(frameUs(20), true, true);
                require(canonical(c.player->lastSeekPerf()) && !count(log, Point::SeedPop) &&
                        !count(log, Point::CacheHit) && !count(log, Point::ForwardAttempt), "cold after epoch change");
                parity(c.view(), oracle.view(), false);
                if (std::string(label) == "second file at equal PTS") {
                    Session old(path, {});
                    old.prime(20);
                    require(old.view().pixels != c.view().pixels, "new file's equal PTS uses distinct pixels");
                }
            });
        }
        checks.run("cancel keeps current-namespace history", [&] {
            Session c(path, {});
            c.prime();
            c.prime(22);
            const auto before = c.nearSnapshot();
            const auto at = c.mark();
            c.player->forceNextSeekCanonicalForTest();
            c.ingress(frameUs(30));
            const auto old = c.player->m_asyncGen;
            c.hold(Point::EnterCall, Op::Seek, true);
            c.dispatch();
            waitFor([&] { return c.atBarrier(); }, "canonical candidate enters call");
            c.player->revokeAsync();
            c.release();
            c.drain(at);
            const auto log = generation(c.trace(at), old);
            require(count(log, Point::Acknowledge) == 1 && !count(log, Point::CacheInsert) &&
                    !count(log, Point::Submit), "revoked candidate cannot populate");
            require(c.nearSnapshot().epoch == before.epoch && c.nearSnapshot().records == before.records,
                    "cancel preserves committed cache history");
            local(c, c.seek(frameUs(21)), "near-cache", frameUs(21), frameUs(21));
        });
        checks.run("teardown", [&] {
            Session c(path, {});
            c.prime();
            const auto at = c.mark();
            c.destroy();
            const auto log = c.trace(at);
            require(index(log, Point::CacheInvalidate) < index(log, Point::CodecClose) &&
                    count(log, Point::CacheRelease) == 1, "teardown releases records before decoder close");
        });
        checks.finish();
    }

    static void primeLocal(Session& c, bool cache)
    {
        c.prime();
        if (cache) c.prime(22);
    }

    static void g12(MediaSet& media)
    {
        Subcases checks;
        for (const bool cache : {false, true}) {
            const auto request = frameUs(cache ? 21 : 23);
            for (const Fault fault : {Fault::FrameToImage, Fault::Present, Fault::NearCacheReference}) {
                for (const bool failFallback : {false, true}) {
                    if (!cache && fault == Fault::NearCacheReference && failFallback) continue;
                    checks.run(cache ? "cache reference/presentation fault" : "prefix presentation/insertion fault", [&] {
                        Session c(media.get(), {}, true), oracle(media.get(), {}, true);
                        primeLocal(c, cache);
                        const auto before = c.view();
                        c.arm(fault);
                        if (failFallback) c.seekError = AVERROR(EIO);
                        std::optional<Near> beforeFallback;
                        bool dirtyAtVeto = false;
                        c.guiObserver = [&](const Event& e) {
                            if (e.point == Point::NearRouteVeto &&
                                e.nearRoute == (cache ? Route::Cache : Route::Prefix)) {
                                beforeFallback = c.nearSnapshot();
                                dirtyAtVeto = c.state().asyncCursorDirty;
                            }
                        };
                        const auto log = c.seek(request);
                        c.guiObserver = {};
                        require(c.faultCalls == 1, "configured fault reached production call site");
                        if (!cache && fault == Fault::NearCacheReference) {
                            local(c, log, "prefix", request, request);
                            require(c.nearSnapshot().inserts == before.nearSnapshot.inserts &&
                                    c.nearSnapshot().rejects == before.nearSnapshot.rejects + 1, "insertion failure preserves seek success");
                            return;
                        }
                        require(beforeFallback.has_value(), "local failure reported before fallback");
                        samePrefix(before.nearSnapshot, *beforeFallback);
                        require(dirtyAtVeto == before.state.asyncCursorDirty && !count(log, Point::SeedPop) &&
                                count(log, Point::SeedDiscard) == 1 && calls(log, Op::Seek) == 1,
                                "no local mutation and one canonical fallback");
                        if (failFallback) {
                            const auto after = c.view();
                            require(after.sample.result == QStringLiteral("failed") && count(log, Point::Failed) &&
                                    count(log, Point::Submit, 2) == 0 && after.pixels == before.pixels &&
                                    after.pts == before.pts && after.state.displaySerial == before.state.displaySerial &&
                                    (after.state.asyncCursorDirty || !after.state.cursorUsable ||
                                     after.state.cursor == before.state.cursor), "old display coherent on fallback failure");
                        } else {
                            require(canonical(c.player->lastSeekPerf()) && count(log, Point::Submit, 2) == 1,
                                    "one successful fallback final");
                            oracle.seek(request, true, true);
                            parity(c.view(), oracle.view(), false);
                        }
                    });
                }
            }
            for (const auto point : {Point::BeforeSubmit, Point::Submit, Point::FrameSignal}) {
                for (int action = 0; action < 4; ++action) {
                    checks.run(cache ? "cache reentrancy" : "prefix reentrancy", [&] {
                        Session c(media.get(), {}, true), oracle(media.get(), {}, true);
                        primeLocal(c, cache);
                        const auto before = c.view();
                        const auto at = c.mark();
                        Index revokedAt = 0;
                        std::uint64_t old = 0;
                        bool fired = false;
                        const auto reenter = [&] {
                            if (fired) return;
                            fired = true;
                            revokedAt = c.mark();
                            if (action == 0) c.ingress(frameUs(32));
                            else if (action == 1) c.setTimeline(frameUs(67), 2'040'000);
                            else if (action == 2) c.setEffect(VideoEffectType::Echo);
                            else c.destroy();
                        };
                        c.guiObserver = [&](const Event& e) {
                            if (e.point == point && e.stage == 2 &&
                                (e.nearRoute == (cache ? Route::Cache : Route::Prefix))) {
                                old = e.generation;
                                if (point != Point::FrameSignal) reenter();
                            }
                        };
                        if (point == Point::FrameSignal)
                            c.frameObserver = [&] { if (old) reenter(); };
                        c.ingress(request);
                        c.dispatch();
                        if (fired && action == 0 && c.player) c.dispatch();
                        c.drain(at);
                        require(fired && old, "direct local commit callback reentered");
                        c.guiObserver = {};
                        c.frameObserver = {};
                        const auto stale = generation(c.trace(revokedAt), old);
                        require(!count(stale, Point::FrameSignal) && !count(stale, Point::PositionPublish) &&
                                !count(stale, Point::MixerSeek) && !count(stale, Point::CacheHit) &&
                                !count(stale, Point::CacheInsert) && !count(stale, Point::Deadline),
                                "no remaining old-generation effects after reentry");
                        if (action == 3) {
                            require(c.player.isNull(), "player destroyed in direct callback");
                            return;
                        }
                        require(c.player->lastSeekPerf().generation != old, "stale generation cannot write sample");
                        if (point == Point::BeforeSubmit)
                            require(!count(generation(c.trace(at), old), Point::SeedPop) &&
                                    c.nearSnapshot().hits == before.nearSnapshot.hits, "precommit reentry performs no pop or promotion");
                        if (action == 0) {
                            oracle.prime(32);
                            parity(c.view(), oracle.view(), false);
                        }
                    });
                }
            }
        }
        checks.finish();
    }

    static void firstPlayback(Session& c, Index at, int expected = -1, qint64 expectedPts = AV_NOPTS_VALUE)
    {
        const auto limit = std::chrono::steady_clock::now() + 3s;
        do {
            require(std::chrono::steady_clock::now() < limit, "first playback frame watchdog");
            c.tick();
            QApplication::processEvents(QEventLoop::AllEvents, 5);
        } while (!count(c.trace(at), Point::PlaybackPresented));
        const auto log = c.trace(at);
        const auto tick = index(log, Point::PlaybackPresented);
        require(count(log, Point::PlaybackPresented) == 1 &&
                (expected < 0 || log[tick].event.sentinel == static_cast<unsigned>(expected)) &&
                log[tick].event.ptsUs == (expectedPts == AV_NOPTS_VALUE ? frameUs(expected) : expectedPts),
                "actual immediate successor presented exactly once");
    }

    static void noPlayback(const Trace& log)
    {
        require(!count(log, Point::PlaybackPresented) && !count(log, Point::Deadline) &&
                !count(log, Point::MixerPlay) && !count(log, Point::Preroll), "no playback/preroll on retired intent");
    }

    static void g13(MediaSet& media)
    {
        Subcases checks;
        checks.run("Right recovers from cached display before consume", [&] {
            Session c(media.get(), {}), oracle(media.get(), {});
            c.primeAhead();
            const auto prior = c.view();
            const auto expectedAnchor = c.player->streamTimestampForPosition(frameUs(21));
            const auto at = c.mark();
            c.player->stepForward();
            const auto log = c.trace(at);
            orderedReset(log, 0);
            require(calls(log, Op::Seek) == 1 && calls(log, Op::Flush) == 1 &&
                    (c.lastSeekFlags & AVSEEK_FLAG_BACKWARD) && c.lastSeekTimestamp == expectedAnchor &&
                    !count(log, Point::SeedPop) && !count(log, Point::ForwardAttempt),
                    "one recovery of the actual cached anchor without retired prefix");
            require(!c.state().asyncCursorDirty && c.view().pts == frameUs(22) &&
                    c.state().displaySerial == prior.state.displaySerial + 1, "Right lands on true successor");
            oracle.prime(22);
            parity(c.view(), oracle.view(), false);
            reportCalls("recovery", log);
        });
        checks.run("precise forward seek while dirty", [&] {
            Session c(media.get(), {}), oracle(media.get(), {});
            c.primeAhead();
            const auto log = c.seek(frameUs(24));
            vetoed(log, Route::Forward, Reason::Dirty);
            orderedReset(log, 0);
            require(calls(log, Op::Seek) == 1 && !count(log, Point::SeedPop) && !c.state().asyncCursorDirty,
                    "dirty precise seek repositions for its own target");
            oracle.prime(24);
            parity(c.view(), oracle.view(), false);
        });
        for (const auto failure : {Patch::None, Patch::Pts, Patch::NoPts, Patch::Eof, Patch::Recoverable}) {
            checks.run("strict cache recovery failure", [&] {
                Session c(media.get(), scripted());
                c.primeAhead();
                c.recovering = true;
                if (failure == Patch::None) c.flushError = AVERROR(EIO);
                else c.script(failure, Scope::Recovery, frameUs(21) + 1,
                              failure == Patch::Pts || failure == Patch::NoPts ? 21 : noSentinel);
                const auto prior = c.view();
                const auto at = c.mark();
                c.player->stepForward();
                const auto log = c.trace(at);
                require(calls(log, Op::Seek) == 1 && calls(log, Op::Flush) == 1 &&
                        c.view().pts == prior.pts && c.state().displaySerial == prior.state.displaySerial &&
                        (!c.state().cursorUsable || c.state().asyncCursorDirty) &&
                        !count(log, Point::SeedPop) && !count(log, Point::Submit, 2),
                        "failed exact recovery exposes no successor or clean cursor");
                noPlayback(log);
            });
        }
        checks.finish();
    }

    static void started(const Trace& log, qint64 ui)
    {
        const auto preroll = index(log, Point::Preroll);
        const auto play = index(log, Point::MixerPlay, preroll + 1);
        const auto deadline = index(log, Point::Deadline, preroll + 1);
        require(preroll < play && play < log.size() && deadline < log.size() &&
                count(log, Point::Deadline) == 1 && log[preroll].event.positionUs == ui,
                "one deadline and mixer start after preroll at committed UI anchor");
    }

    static void g14(MediaSet& media)
    {
        Subcases checks;
        for (const bool worker : {false, true}) {
            for (int variant = 0; variant < 5; ++variant) {
                checks.run(worker ? "Space after forward" : "Space after prefix", [&] {
                    Settings cfg;
                    cfg.delayPreroll = true;
                    Session c(media.get(), cfg, true);
                    c.prime();
                    if (variant == 2 || variant == 3) c.input(Input::DelayFirstReady);
                    const int n = worker ? 25 : 23;
                    const auto source = frameUs(n);
                    const auto at = c.mark();
                    c.ingress(source);
                    if (variant == 1 || (!worker && variant == 4)) c.player->togglePlay();
                    if (worker && variant == 4) c.hold(Point::BeforeAcknowledge, Op::None);
                    c.dispatch();
                    if (worker && variant == 4) {
                        waitFor([&] {
                            return c.atBarrier() && count(c.trace(at), Point::Enqueue, 2);
                        }, "queued final while decoder acknowledgement is held");
                        c.player->deliverAsyncSeekForTest(c.player->m_asyncGen, 2);
                        c.player->togglePlay();
                        require(!count(c.trace(at), Point::Deadline), "Space waits for worker handback");
                        c.release();
                    }
                    c.drain(at);
                    const auto committedLog = c.trace(at);
                    if (worker) forward(c, committedLog, source, source, frameUs(24));
                    else local(c, committedLog, "prefix", source, source);
                    require(c.state().timelineUs == c.ui(source), "Space keeps requested head before playback");
                    if (variant == 0 || variant == 2 || variant == 3) c.player->togglePlay();
                    if (variant == 2 || variant == 3) {
                        require(!count(c.trace(at), Point::Deadline), "held first-ready cannot start deadline");
                        if (variant == 2) c.input(Input::ReleaseFirstReady);
                        else {
                            require(c.player->expireAsyncSeekFirstReadyForTest(), "expire first-ready watchdog");
                            const auto delayed = c.trace(at);
                            require(count(delayed, Point::FirstReadyTimeout) == 1 &&
                                    !count(delayed, Point::Deadline), "timeout preserves bounded handback");
                            c.player->pause();
                            require(!count(c.trace(at), Point::PlaybackPresented), "stale play intent never ticks");
                            return;
                        }
                    }
                    waitFor([&] { return bool(c.preroll); }, "controllable preroll requested");
                    require(!count(c.trace(at), Point::Deadline), "preroll remains a transport barrier");
                    c.ready();
                    waitFor([&] { return count(c.trace(at), Point::Deadline) == 1; }, "playback starts once");
                    started(c.trace(at), c.ui(source));
                    firstPlayback(c, at, n + 1);
                    const auto log = c.trace(at);
                    require(!calls(log, Op::Seek) && !calls(log, Op::Flush),
                            "zero recovery seek/flush after clean fast commit");
                });
            }
        }
        checks.finish();
    }

    static void g15(MediaSet& media)
    {
        Subcases checks;
        for (int variant = 0; variant < 4; ++variant) {
            checks.run("cached Space recovery and play intent", [&] {
                Settings cfg;
                cfg.delayPreroll = true;
                Session c(media.get(), cfg, true);
                c.prime();
                c.prime(27);
                const auto at = c.mark();
                c.ingress(frameUs(21));
                if (variant == 1 || variant == 2) c.player->togglePlay();
                if (variant == 3) c.flushError = AVERROR(EIO);
                c.dispatch();
                const auto committedLog = c.trace(at);
                const auto submit = index(committedLog, Point::Submit);
                require(submit < committedLog.size(), "cache final is synchronous");
                const Trace hit(committedLog.begin(), committedLog.begin() + submit + 1);
                local(c, hit, "near-cache", frameUs(21), frameUs(21));
                if (variant == 0 || variant == 3) c.player->togglePlay();
                if (variant == 2) {
                    waitFor([&] { return bool(c.preroll); }, "pending play intent reached preroll");
                    const auto cancelled = c.mark();
                    c.player->pause();
                    c.ready();
                    c.seek(frameUs(33));
                    noPlayback(c.trace(cancelled));
                    return;
                }
                if (variant == 3) {
                    const auto failed = c.trace(at);
                    noPlayback(failed);
                    require(calls(failed, Op::Seek) == 1 && calls(failed, Op::Flush) == 1 &&
                            count(failed, Point::Submit, 2) == 1 && c.view().pts == frameUs(21),
                            "recovery failure keeps cache display without playback");
                    return;
                }
                waitFor([&] { return bool(c.preroll); }, "recovery completes before preroll");
                const auto recovered = c.trace(at);
                orderedReset(recovered, submit + 1);
                const auto reset = index(recovered, Point::ResetCursor, submit + 1);
                const auto consume = index(recovered, Point::Consume, reset + 1);
                require(consume < index(recovered, Point::Preroll) && !c.state().asyncCursorDirty &&
                        !count(recovered, Point::Deadline), "verified cached timestamp before preroll");
                c.ready();
                waitFor([&] { return count(c.trace(at), Point::Deadline) == 1; }, "recovered play start");
                started(c.trace(at), c.ui(frameUs(21)));
                firstPlayback(c, at, 22);
                require(count(c.trace(at), Point::Submit, 2) == 1 && c.player->lastSeekPerf().seekCalls == 0 &&
                        c.player->lastSeekPerf().seekNs == -1, "no cache re-publication or recovery work in hit sample");
            });
        }
        checks.finish();
    }

    static void g16(MediaSet& media)
    {
        Subcases checks;
        checks.run("hardware format, hardware context and unsafe backing/opaque owner", [&] {
            std::atomic<int> releases{0};
            Session c(media.get(), {});
            auto hardware = backed(21, 128 * 1024, releases);
            require(makeHardware(hardware.get(), releases, hardware->pts), "make instrumented D3D11 frame");
            insert(c, hardware, frameUs(21), Reason::Hardware);
            require(av_buffer_get_ref_count(hardware->buf[0]) == 1, "no transient D3D11 ownership after rejection");
            auto tagged = backed(21, 128 * 1024, releases);
            tagged->hw_frames_ctx = trackedBuffer(32, releases);
            require(tagged->hw_frames_ctx, "instrument hw_frames_ctx owner");
            insert(c, tagged, frameUs(21), Reason::Hardware);
            require(av_buffer_get_ref_count(tagged->hw_frames_ctx) == 1, "no context ownership acquired");
            auto opaque = backed(21, 128 * 1024, releases);
            opaque->opaque_ref = trackedBuffer(32, releases);
            require(opaque->opaque_ref, "instrument unsafe opaque owner");
            insert(c, opaque, frameUs(21), Reason::Opaque);
            auto unowned = backed(21, 128 * 1024, releases);
            auto *unownedPixels = std::exchange(unowned->buf[0], nullptr);
            insert(c, unowned, frameUs(21), Reason::Backing);
            av_buffer_unref(&unownedPixels);
            cacheCounts(c, 0, 0);
            const auto log = c.trace();
            zeroWork(Trace(log.begin() + index(log, Point::CacheReject), log.end()));
            c.destroy();
            leases(c.trace());
            hardware.reset();
            tagged.reset();
            opaque.reset();
            unowned.reset();
            require(releases == 7, "every rejected fake backing/context released by its sole owner");
        });
        for (const int reserve : {0, 4, 5}) {
            checks.run("synthetic pool reserve threshold", [&] {
                Session c(media.get(), {});
                c.input(Input::SyntheticPool);
                c.reserve = reserve;
                c.script(Patch::Hardware, Scope::Any, 0, 21);
                const auto log = c.seek(frameUs(21), true, true);
                const auto pool = index(log, Point::PoolAdmission);
                require(pool < log.size() && log[pool].event.code == reserve &&
                        log[pool].event.hardware == (reserve >= 5), "inclusive five-surface reserve");
                require(c.state().guiHwRefs <= 3 && c.state().workerHwRefs <= 2 &&
                        c.nearSnapshot().cacheHwRefs == 0, "bounded leases and no cache-owned hardware");
                if (reserve < 5)
                    require(c.player->lastSeekPerf().route == QStringLiteral("cpu"), "low reserve keeps CPU policy");
                else
                    require(c.player->lastSeekPerf().interopUsed && c.nearSnapshot().records == 0,
                            "native admission cannot insert the zero-copy result");
                for (const auto& row : log)
                    require(!(row.event.point == Point::EnterCall && row.event.operation == Op::Transfer &&
                              row.event.nearRoute == Route::Cache), "cache triggers no transfers");
                c.destroy();
                require(c.hwMade > 0 && c.hwMade == c.hwReleased, "synthetic decoded refs released");
                leases(c.trace());
            });
        }
        checks.run("pool exhaustion retires speculative HW before reset", [&] {
            Session c(media.get(), {}), oracle(media.get(), {});
            c.prime();
            c.input(Input::SyntheticPool);
            c.input(Input::PoolExhaustion);
            c.reserve = 5;
            c.script(Patch::Hardware, Scope::Forward, 0, 25);
            const auto log = c.seek(frameUs(25));
            fallback(c, log, Reason::Pool, true);
            const auto reset = index(log, Point::ResetCursor);
            const auto released = std::find_if(log.begin(), log.end(), [](const Observed& row) {
                return row.event.point == Point::FrameRelease && row.event.hardware;
            });
            require(count(log, Point::PoolExhausted) == 1 && count(log, Point::PoolRetry) == 1 &&
                    released < log.begin() + reset && c.hwMade && c.hwMade == c.hwReleased &&
                    c.nearSnapshot().cacheHwRefs == 0,
                    "existing downgrade/retry releases speculative hardware before reset");
            oracle.prime(25);
            parity(c.view(), oracle.view(), false);
            c.destroy();
            leases(c.trace());
        });
        checks.finish();
    }

    struct Environment {
        const char *key;
        QByteArray previous;

        Environment(const char *name, const char *value) : key(name), previous(qgetenv(name))
        {
            qputenv(key, value);
        }

        ~Environment()
        {
            if (previous.isNull()) qunsetenv(key);
            else qputenv(key, previous);
        }
    };

    static bool native5090()
    {
#ifdef _WIN32
        struct ReleaseFactory {
            void operator()(IDXGIFactory1 *factory) const { factory->Release(); }
        };
        IDXGIFactory1 *factory = nullptr;
        if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(&factory)))) return false;
        std::unique_ptr<IDXGIFactory1, ReleaseFactory> owner(factory);
        for (UINT i = 0; i < 32; ++i) {
            IDXGIAdapter1 *adapter = nullptr;
            if (FAILED(factory->EnumAdapters1(i, &adapter))) break;
            DXGI_ADAPTER_DESC1 desc{};
            const auto hr = adapter->GetDesc1(&desc);
            adapter->Release();
            if (SUCCEEDED(hr) && desc.VendorId == 0x10de &&
                QString::fromWCharArray(desc.Description).contains(QStringLiteral("RTX 5090"))) return true;
        }
#endif
        return false;
    }

    static bool selectedNative5090(const Session& c)
    {
#ifdef _WIN32
        const auto *context = reinterpret_cast<const AVHWDeviceContext*>(c.player->m_hwDeviceCtx->data);
        if (context->type != AV_HWDEVICE_TYPE_D3D11VA || !context->hwctx) return false;
        const auto *d3d = static_cast<const AVD3D11VADeviceContext*>(context->hwctx);
        IDXGIDevice *device = nullptr;
        if (!d3d->device || FAILED(d3d->device->QueryInterface(
                __uuidof(IDXGIDevice), reinterpret_cast<void**>(&device)))) return false;
        IDXGIAdapter *adapter = nullptr;
        const auto attached = device->GetAdapter(&adapter);
        device->Release();
        if (FAILED(attached)) return false;
        DXGI_ADAPTER_DESC desc{};
        const auto described = adapter->GetDesc(&desc);
        adapter->Release();
        return SUCCEEDED(described) && desc.VendorId == 0x10de &&
            QString::fromWCharArray(desc.Description).contains(QStringLiteral("RTX 5090"));
#else
        (void)c;
        return false;
#endif
    }

    static bool strictNative()
    {
        return qEnvironmentVariableIntValue("VEDITOR_ASYNC_SEEK_REQUIRE_HW") != 0 ||
               qEnvironmentVariableIntValue("VEDITOR_SEEK_PERF_REQUIRE_HW") != 0;
    }

    static constexpr std::array<const char*, 3> nativeVars{
        "VEDITOR_SEEK_PERF_FIXTURE", "VEDITOR_SEEK_PERF_MAIN10_FIXTURE", "VEDITOR_SEEK_PERF_AV1_FIXTURE"
    };

    static QString missingNative()
    {
        if (QApplication::platformName() != QStringLiteral("windows") || !native5090())
            return QStringLiteral("visible Windows RTX 5090 WGL/D3D11VA host unavailable");
        for (const auto name : nativeVars)
            if (!QFileInfo(qEnvironmentVariable(name)).isFile())
                return QStringLiteral("missing fixture %1").arg(QString::fromLatin1(name));
        return {};
    }

    static void g17(MediaSet&)
    {
        const Environment interop("VEDITOR_D3D11_INTEROP", "1");
        Settings native;
        native.native = true;
        Subcases checks;
        unsigned nativeForward = 0, examined = 0;
        for (unsigned i = 0; i < nativeVars.size(); ++i) {
            checks.run(nativeVars[i], [&] {
                const auto path = qEnvironmentVariable(nativeVars[i]);
                Session c(path, native), oracle(path, {});
                waitFor([&] {
                    return c.player->isVisible() && c.player->windowHandle() &&
                        c.player->windowHandle()->isExposed();
                }, "native preview is visible");
                require(c.player->m_hwPixFmt == AV_PIX_FMT_D3D11 && c.player->m_hwDeviceCtx,
                        "fixture opens with a real D3D11VA decoder");
                require(selectedNative5090(c), "actual D3D11 decoder is bound to RTX 5090");
                const auto codec = c.player->m_codecCtx->codec_id;
                require(codec == (i == 2 ? AV_CODEC_ID_AV1 : AV_CODEC_ID_HEVC), "fixture codec identity");
                const qint64 anchor = 2'000'000;
                const auto coldAt = c.mark();
                c.seek(anchor, true, true);
                waitFor([&] { return count(c.trace(coldAt), Point::Blit) > 0; }, "native final blit");
                const auto cold = c.trace(coldAt);
                oracle.seek(anchor, true, true);
                const auto sample = c.player->lastSeekPerf();
                require(sample.interopUsed && sample.route == QStringLiteral("d3d11") &&
                        calls(cold, Op::Seek) > 0 && count(cold, Point::Blit) > 0 &&
                        !count(cold, Point::CacheInsert) && !c.nearSnapshot().cacheHwRefs,
                        "native zero-copy canonical selection cannot populate cache");
                const AVFrame *surface = c.player->m_displayFrame.frame.get();
                if (!surface || !surface->hw_frames_ctx) surface = c.player->m_frame;
                require(surface && surface->hw_frames_ctx, "committed hardware surface");
                const auto *hardware = reinterpret_cast<const AVHWFramesContext*>(surface->hw_frames_ctx->data);
                require(hardware->sw_format == (i == 1 ? AV_PIX_FMT_P010LE : AV_PIX_FMT_NV12),
                        "native Main10/P010 or 8-bit NV12 format");
                require(sample.decodedUs == oracle.player->lastSeekPerf().decodedUs,
                        "native canonical frame matches cold software PTS");
                const auto head = std::find_if(cold.begin(), cold.end(), [&](const Observed& row) {
                    return row.event.point == Point::SeedPush &&
                           row.event.ptsUs > sample.decodedUs && !row.event.hardware;
                });
                require(head != cold.end() && !c.nearSnapshot().prefix.isEmpty(), "already-downloaded software prefix");
                const auto nextPts = head->event.ptsUs;
                local(c, c.seek(nextPts), "prefix", nextPts, nextPts);
                require(c.state().guiHwRefs == 0, "CPU prefix commit releases native GUI display leases");
                oracle.seek(nextPts, true, true);
                require(c.view().pixels == oracle.view().pixels, "native warm-prefix CPU pixel parity");
                const auto b = c.mark();
                c.player->togglePlay();
                waitFor([&] { return count(c.trace(b), Point::Deadline) == 1; }, "native prefix starts Space");
                const auto next = std::find_if(std::next(head), cold.end(), [&](const Observed& row) {
                    return row.event.point == Point::SeedPush && row.event.ptsUs > nextPts;
                });
                require(next != cold.end(), "native fixture has a second warm successor");
                firstPlayback(c, b, -1, next->event.ptsUs);
                require(!calls(c.trace(b), Op::Seek) && !calls(c.trace(b), Op::Flush),
                        "native prefix playback needs no recovery");
                c.player->pause();

                for (const qint64 start : {anchor, anchor + 360'000, anchor + 720'000}) {
                    c.seek(start, true, true);
                    const auto base = c.nearSnapshot().watermarkUs;
                    require(base >= start, "warm native physical output watermark");
                    const auto target = base + 1;
                    const auto log = c.seek(target);
                    const auto result = c.player->lastSeekPerf();
                    const bool admitted = count(log, Point::ForwardAttempt) == 1;
                    const bool abandoned = count(log, Point::ForwardFallback) > 0;
                    require((result.route == QStringLiteral("forward")) == (admitted && !abandoned),
                            "forward iff native proof admits and continuation completes");
                    oracle.seek(target, true, true);
                    require(result.decodedUs == oracle.player->lastSeekPerf().decodedUs,
                            "native near-scrub output matches cold oracle");
                    if (admitted && !abandoned) {
                        forward(c, log, target, result.decodedUs, base);
                        ++nativeForward;
                    }
                }
                c.seek(anchor, true, true);
                c.input(Input::MissingIndex);
                const auto noProof = c.seek(anchor + 240'000);
                require(canonical(c.player->lastSeekPerf()) && !count(noProof, Point::ForwardAttempt),
                        "unproved native cursor falls back canonically");
                for (int n = 0; n < 8; ++n) {
                    const auto target = anchor + (n % 2 ? 5'000 : 0);
                    const auto log = c.seek(target);
                    oracle.seek(target, true, true);
                    const auto result = c.player->lastSeekPerf();
                    require(result.decodedUs == oracle.player->lastSeekPerf().decodedUs,
                            "short oscillatory scrubs preserve selection");
                    if (result.interopUsed)
                        require(!count(log, Point::CacheInsert) && !count(log, Point::CacheHit),
                                "zero-copy selection excludes cache actions");
                    for (const auto& row : log)
                        require(!(row.event.point == Point::EnterCall && row.event.operation == Op::Transfer &&
                                  row.event.nearRoute == Route::Cache), "native cache triggers no transfer");
                    require(!c.nearSnapshot().cacheHwRefs, "zero native cache HW ownership");
                }
                c.destroy();
                leases(c.trace());
                ++examined;
            });
        }
        checks.finish();
        require(examined == 3 && (!strictNative() || nativeForward > 0),
                "strict native run requires at least one proven forward success");
    }

    static void lockOrder(const Trace& log)
    {
        struct Held { int ffmpeg = 0, device = 0, wgl = 0, queue = 0; };
        std::map<std::thread::id, Held> threads;
        for (const auto& row : log) {
            auto& h = threads[row.thread];
            const auto& e = row.event;
            const int change = e.lockHeld ? 1 : -1;
            switch (e.point) {
            case Point::FfmpegLock:
                if (e.lockHeld) require(!h.device && !h.wgl && !h.queue, "FFmpeg lock acquisition order");
                h.ffmpeg += change;
                break;
            case Point::DeviceLock:
                if (e.lockHeld) require(!h.wgl && !h.queue, "D3D11 device lock acquisition order");
                h.device += change;
                break;
            case Point::WglLock:
                if (e.lockHeld) require(!h.device && !h.queue, "WGL may nest under FFmpeg with device released");
                h.wgl += change;
                break;
            case Point::QueueLock:
                if (e.lockHeld) require(!h.ffmpeg && !h.device && !h.wgl, "queue/mailbox under codec/graphics lock");
                h.queue += change;
                break;
            case Point::Wait:
                require(!h.ffmpeg && !h.device && !h.wgl, "no wait holding a codec/graphics lock");
                break;
            default:
                break;
            }
            require(h.ffmpeg >= 0 && h.device >= 0 && h.wgl >= 0 && h.queue >= 0, "balanced lock events");
        }
        for (const auto& entry : threads) {
            const auto& h = entry.second;
            require(!h.ffmpeg && !h.device && !h.wgl && !h.queue, "no lock survives teardown");
        }
    }

    static void g18(MediaSet& media)
    {
        constexpr std::uint32_t seed = 0x5C2A0056u;
        std::uint32_t rng = seed;
        const auto pick = [&] {
            rng ^= rng << 13;
            rng ^= rng >> 17;
            rng ^= rng << 5;
            return rng;
        };
        int last = 21, action = -1;
        try {
            Session c(media.get(), {}, true);
            QString path = media.get();
            c.prime();
            const auto heldAt = c.mark();
            c.player->forceNextSeekCanonicalForTest();
            c.ingress(frameUs(45));
            const auto old = c.player->m_asyncGen;
            c.hold(Point::BeforeCall, Op::Receive);
            c.dispatch();
            waitFor([&] { return c.atBarrier(); }, "stress worker held at receive");
            c.ingress(frameUs(24));
            c.player->refreshDisplayedFrame();
            c.release();
            c.dispatch();
            c.drain(heldAt);
            require(!count(generation(c.trace(heldAt), old), Point::Submit) &&
                    c.view().pts == frameUs(24), "new seek and pending redraw retire old worker");
            last = 24;
            action = 0;
            for (; action < 256; ++action) {
                const auto value = pick();
                const int destination = 20 + static_cast<int>((value >> 8) % 13);
                const auto at = c.mark();
                const auto display = c.state().displaySerial;
                switch (value % 9) {
                case 0: {
                    c.ingress(frameUs(std::max(18, last - 1)));
                    const auto obsolete = c.player->m_asyncGen;
                    c.ingress(frameUs(std::min(34, last + 2)));
                    c.ingress(frameUs(destination));
                    c.dispatch();
                    c.drain(at);
                    require(!count(generation(c.trace(at), obsolete), Point::Submit), "coalesced request never submits");
                    last = destination;
                    break;
                }
                case 1:
                    c.seek(frameUs(destination));
                    last = destination;
                    break;
                case 2:
                    c.seek(frameUs(last));
                    break;
                case 3:
                    c.player->stepForward();
                    ++last;
                    require(c.state().displaySerial <= display + 1, "Right advances at most once");
                    break;
                case 4:
                    c.player->stepBackward();
                    --last;
                    require(c.state().displaySerial <= display + 1, "Left advances at most once");
                    break;
                case 5:
                    c.player->togglePlay();
                    c.player->pause();
                    c.drain(at);
                    break;
                case 6:
                    c.player->refreshDisplayedFrame();
                    c.drain(at);
                    break;
                case 7:
                    path = path == media.get() ? media.get(Media::Distinct) : media.get();
                    c.player->loadFile(path);
                    c.path = path;
                    c.setTimeline();
                    c.seek(frameUs(destination), true, true);
                    last = destination;
                    break;
                case 8:
                    c.player->stop();
                    c.seek(frameUs(destination), true, true);
                    last = destination;
                    break;
                }
                const auto s = c.state();
                const auto nearState = c.nearSnapshot();
                require(s.pendingAsyncRequests <= 1 && s.stagePayloads <= 2 &&
                        s.queued + s.reserved + s.handedBack <= 3 && nearState.prefix.size() <= 3 &&
                        nearState.records <= 12 && nearState.chargedBytes <= 64 * MiB && !nearState.cacheHwRefs,
                        "bounded mailbox, queue and cache");
                require(c.view().pts == frameUs(last) && s.timelineUs == c.ui(frameUs(last)),
                        "last accepted frame and position agree with action stream");
                require(!s.asyncSeekBusy, "every action reaches a quiescent owner state");
            }
            Session oracle(path, {}, true);
            oracle.prime(last);
            parity(c.view(), oracle.view(), false);
            c.destroy();
            const auto log = c.trace();
            ownership(log);
            lockOrder(log);
            leases(log);
            require(count(log, Point::CacheInsert) > 0 && count(log, Point::CacheRelease) > 0,
                    "stress exercises actual cache ownership");
        } catch (const std::exception& e) {
            char id[80];
            std::snprintf(id, sizeof(id), "seed=0x%08x action=%d: ", static_cast<unsigned>(seed), action);
            throw std::runtime_error(std::string(id) + e.what());
        }
    }

    static int run()
    {
        struct Gate { const char *name; void (*run)(MediaSet&); };
        const std::array<Gate, 18> gates{{
            {"public_entry_points_and_route_priority", g1},
            {"prefix_partial_pop_commit_and_tail", g2},
            {"prefix_boundary_terminal_and_nondestructive_probe", g3},
            {"forward_same_gop_from_physical_watermark", g4},
            {"forward_admission_window_gop_and_cursor_vetoes", g5},
            {"forward_abort_reposition_and_budget_limits", g6},
            {"forward_revoke_at_codec_boundary", g7},
            {"cache_software_revisit_pixels_and_audio", g8},
            {"cache_exact_key_vfr_and_radius", g9},
            {"cache_lru_count_bytes_and_rejected_insert", g10},
            {"cache_and_cursor_invalidation_matrix", g11},
            {"local_commit_reentrancy_and_failure", g12},
            {"cache_dirty_recovery_before_forward_consume", g13},
            {"space_after_prefix_or_forward_commit", g14},
            {"space_after_cache_hit_recovers_before_preroll", g15},
            {"synthetic_hw_cache_rejection_and_pool_budget", g16},
            {"native_d3d11_zero_copy_and_near_scrub", g17},
            {"mixed_scrub_transport_stress_and_lock_order", g18},
        }};
        const Environment prefetch("VEDITOR_V1_ASYNC_DECODE", "1");
        MediaSet media;
        selftest::GateTally tally;
        for (std::size_t i = 0; i < gates.size(); ++i) {
            const auto& gate = gates[i];
            const int number = static_cast<int>(i + 1);
            GateWatchdog watchdog(gate.name);
            try {
                if (number == 17) {
                    const auto missing = missingNative();
                    if (!missing.isEmpty()) {
                        const auto description = std::string(gate.name) + " (" + missing.toStdString() + ")";
                        if (strictNative()) tally.gate(number, false, description);
                        else tally.skip(number, description.c_str());
                        continue;
                    }
                }
                gate.run(media);
                tally.gate(number, true, std::string(gate.name));
            } catch (const std::exception& e) {
                tally.gate(number, false, std::string(gate.name) + " (" + e.what() + ")");
            }
        }
        return tally.finish("near-frame-seek-phase5c2");
    }
};

int runNearFrameSeekPhase5c2Selftest()
{
    return NearFrameSeekPhase5c2Probe::run();
}
