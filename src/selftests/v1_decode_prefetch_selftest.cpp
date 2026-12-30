#include "SelftestGate.h"
#include "../AudioMixer.h"
#include "../GLPreview.h"
#include "../Timeline.h"
#include "../VideoPlayer.h"
#include "../playback/V1DecodePrefetcher.h"

#include <QByteArray>
#include <QFile>
#include <QScopedValueRollback>
#include <QTemporaryDir>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/buffer.h>
#include <libavutil/error.h>
#include <libavutil/version.h>
}

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <exception>
#include <initializer_list>
#include <limits>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

namespace {
using namespace playback;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
constexpr auto watchdog = 5s;
constexpr std::int64_t ms = 1'000'000;
constexpr V1CursorKey key{17, 1};

#define REQUIRE(...) do { if (!(__VA_ARGS__)) \
    throw std::runtime_error(std::string("line ") + std::to_string(__LINE__) \
                             + ": " #__VA_ARGS__); } while (false)

template<class Gate>
void runGate(selftest::GateTally& tally, int number, const char* name, Gate&& gate)
{
    try {
        gate();
        tally.gate(number, true, std::string(name));
    } catch (const std::exception& error) {
        tally.gate(number, false, std::string(name) + " " + error.what());
    } catch (...) {
        tally.gate(number, false, std::string(name) + " unexpected exception");
    }
}

struct FrameDeleter {
    void operator()(AVFrame* frame) const { av_frame_free(&frame); }
};
using FramePtr = std::unique_ptr<AVFrame, FrameDeleter>;

struct RefCounts {
    std::atomic<int> created{0};
    std::atomic<int> live{0};
    std::atomic<int> peak{0};
};

void freeSentinel(void* opaque, std::uint8_t* data)
{
    if (auto* counts = static_cast<RefCounts*>(opaque))
        --counts->live;
    av_free(data);
}

bool tagFrame(AVFrame* frame, std::uint64_t tag, RefCounts* counts = nullptr)
{
    auto* data = static_cast<std::uint8_t*>(av_malloc(sizeof(tag)));
    if (!data)
        return false;
    std::memcpy(data, &tag, sizeof(tag));
    frame->opaque_ref = av_buffer_create(data, sizeof(tag), freeSentinel, counts, 0);
    if (!frame->opaque_ref) {
        av_free(data);
        return false;
    }
    if (counts) {
        ++counts->created;
        const int live = ++counts->live;
        int peak = counts->peak.load();
        while (peak < live && !counts->peak.compare_exchange_weak(peak, live)) {}
    }
    return true;
}

std::uint64_t sentinel(const AVFrame* frame)
{
    std::uint64_t value = 0;
    if (frame && frame->opaque_ref && frame->opaque_ref->size == sizeof(value))
        std::memcpy(&value, frame->opaque_ref->data, sizeof(value));
    return value;
}

void setDuration(AVFrame* frame, std::int64_t ticks)
{
#if LIBAVUTIL_VERSION_MAJOR >= 58
    frame->duration = ticks;
#else
    frame->pkt_duration = ticks;
#endif
}

std::int64_t duration(const AVFrame* frame)
{
#if LIBAVUTIL_VERSION_MAJOR >= 58
    return frame->duration;
#else
    return frame->pkt_duration;
#endif
}

bool fillFrame(AVFrame* frame, std::uint64_t tag, std::int64_t pts,
               int width = 64, int height = 64, bool hardware = false,
               RefCounts* counts = nullptr)
{
    frame->format = hardware ? AV_PIX_FMT_D3D11 : AV_PIX_FMT_YUV420P;
    frame->width = width;
    frame->height = height;
    frame->pts = pts;
    frame->best_effort_timestamp = pts;
    setDuration(frame, 40);
    frame->sample_aspect_ratio = {4, 3};
    frame->crop_right = 2;
    frame->colorspace = AVCOL_SPC_BT709;
    frame->color_range = AVCOL_RANGE_JPEG;
    frame->color_primaries = AVCOL_PRI_BT709;
    frame->color_trc = AVCOL_TRC_BT709;
    frame->chroma_location = AVCHROMA_LOC_LEFT;
    auto* side = av_frame_new_side_data(frame, AV_FRAME_DATA_A53_CC, 3);
    if (!side || !tagFrame(frame, tag, hardware ? nullptr : counts))
        return false;
    std::memset(side->data, 0x5b, side->size);
    if (hardware) {
        // The surface has an independent lifetime from the copied opaque_ref.
        FramePtr surface(av_frame_alloc());
        if (!surface || !tagFrame(surface.get(), tag, counts))
            return false;
        frame->buf[0] = surface->opaque_ref;
        surface->opaque_ref = nullptr;
        return true;
    }
    if (av_frame_get_buffer(frame, 32) < 0)
        return false;
    for (int plane = 0; plane < 3; ++plane)
        std::memset(frame->data[plane], plane == 0 ? 16 + tag % 200 : 128,
                    frame->linesize[plane] * (plane == 0 ? height : height / 2));
    return true;
}

V1DecodeStep frameStep(std::uint64_t tag, std::int64_t pts, RefCounts* counts = nullptr)
{
    FramePtr raw(av_frame_alloc());
    if (!raw || !fillFrame(raw.get(), tag, pts, 64, 64, false, counts))
        throw std::bad_alloc();
    // A1 defines these members through the selftest. The native frame owns its
    // FFmpeg reference independently of the copied presentation metadata.
    V1DecodeStep step{};
    step.kind = V1DecodeKind::Frame;
    step.frame.frame.reset(raw.release());
    return step;
}

V1DecodeStep statusStep(V1DecodeKind kind, int code = 0,
                       V1ErrorStage stage = V1ErrorStage::Read, bool recoverable = false)
{
    V1DecodeStep step{};
    step.kind = kind;
    step.error = {code, stage, recoverable};
    return step;
}

void expectFrame(const V1PollResult& result, std::uint64_t tag, std::int64_t pts)
{
    REQUIRE(result.kind == V1PollKind::Frame);
    const auto* raw = result.frame.frame.get();
    REQUIRE(sentinel(raw) == tag);
    REQUIRE(raw->pts == pts && raw->best_effort_timestamp == pts && duration(raw) == 40);
    REQUIRE(raw->width == 64 && raw->height == 64 && raw->format == AV_PIX_FMT_YUV420P);
    REQUIRE(raw->sample_aspect_ratio.num == 4 && raw->sample_aspect_ratio.den == 3);
    REQUIRE(raw->crop_right == 2 && raw->colorspace == AVCOL_SPC_BT709);
    REQUIRE(raw->data[0] && raw->data[0][0] == 16 + tag % 200);
    const auto* side = av_frame_get_side_data(raw, AV_FRAME_DATA_A53_CC);
    REQUIRE(side && side->size == 3 && side->data[2] == 0x5b);
}

template<class Predicate>
bool awaitState(Predicate predicate)
{
    const auto until = Clock::now() + watchdog;
    do {
        if (predicate())
            return true;
        std::this_thread::yield();
    } while (Clock::now() < until);
    return false;
}

V1PollResult next(V1DecodePrefetcher& worker, V1Epoch epoch)
{
    V1PollResult result{};
    REQUIRE(awaitState([&] {
        result = worker.tryPop(epoch);
        return result.kind != V1PollKind::WouldBlock;
    }));
    REQUIRE(result.epoch == epoch);
    return result;
}

// Each reservation can be released independently. A failed assertion cannot
// strand a worker in a test callback during stack unwinding.
class StepLatch {
public:
    int enter()
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const int call = ++entered_;
        cv_.notify_all();
        return call;
    }

    bool waitFor(int count)
    {
        std::unique_lock<std::mutex> lock(mutex_);
        return cv_.wait_for(lock, watchdog, [&] { return entered_ >= count; });
    }

    bool hold(int call)
    {
        std::unique_lock<std::mutex> lock(mutex_);
        if (cv_.wait_for(lock, watchdog, [&] { return released_ >= call; }))
            return true;
        timedOut_ = true;
        return false;
    }

    void release(int through = std::numeric_limits<int>::max())
    {
        std::lock_guard<std::mutex> lock(mutex_);
        released_ = std::max(released_, through);
        cv_.notify_all();
    }

    int calls()
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return entered_;
    }

    bool timedOut() const { return timedOut_; }

private:
    std::mutex mutex_;
    std::condition_variable cv_;
    int entered_ = 0;
    int released_ = 0;
    std::atomic<bool> timedOut_{false};
};

struct ReleaseLatch {
    StepLatch& latch;
    ~ReleaseLatch() { latch.release(); }
};

struct JoinThread {
    std::thread thread;
    ~JoinThread() { if (thread.joinable()) thread.join(); }
};

void capacity_default_range_and_backpressure()
{
    for (const auto capacity : {1u, 3u, 8u}) {
        RefCounts refs;
        StepLatch steps;
        std::unique_ptr<V1DecodePrefetcher> worker =
            capacity == 3 ? std::make_unique<V1DecodePrefetcher>()
                          : std::make_unique<V1DecodePrefetcher>(capacity);
        ReleaseLatch release{steps};
        const auto epoch = worker->start(key, [&](const V1CancelToken&) {
            const auto call = steps.enter();
            if (!steps.hold(call))
                return statusStep(V1DecodeKind::Cancelled);
            return frameStep(call, call, &refs);
        });
        REQUIRE(epoch);
        steps.release(capacity);
        REQUIRE(steps.waitFor(capacity));
        REQUIRE(awaitState([&] { return refs.created >= static_cast<int>(capacity); }));
        REQUIRE(steps.calls() == static_cast<int>(capacity));
        expectFrame(next(*worker, *epoch), 1, 1);
        REQUIRE(steps.waitFor(capacity + 1));
        REQUIRE(steps.calls() == static_cast<int>(capacity + 1));
        REQUIRE(refs.live == static_cast<int>(capacity - 1));
        steps.release(capacity + 1);
        REQUIRE(awaitState([&] { return refs.created >= static_cast<int>(capacity + 1); }));
        worker->quiesce();
        REQUIRE(steps.calls() == static_cast<int>(capacity + 1));
        REQUIRE(refs.peak == static_cast<int>(capacity) && refs.live == 0);
        REQUIRE(!steps.timedOut());
    }
    const auto rejects = [](std::size_t capacity, std::chrono::milliseconds delay) {
        try {
            V1DecodePrefetcher worker(capacity, delay);
        } catch (const std::exception&) {
            return true;
        }
        return false;
    };
    REQUIRE(rejects(0, 2ms) && rejects(9, 2ms));
    REQUIRE(rejects(3, 0ms) && rejects(3, 11ms));
}

void fifo_order_and_frame_ownership()
{
    for (const auto capacity : {1u, 3u}) {
        RefCounts refs;
        std::uint64_t tag = 0;
        V1DecodePrefetcher worker(capacity);
        const auto epoch = worker.start(key, [&](const V1CancelToken&) {
            ++tag;
            return frameStep(tag, tag * 3, &refs);
        });
        REQUIRE(epoch);
        auto held = next(worker, *epoch);
        for (std::uint64_t i = 2; i <= 4 * capacity + 1; ++i) {
            auto item = next(worker, *epoch);
            expectFrame(item, i, i * 3);
            expectFrame(held, 1, 3);
            REQUIRE(item.frame.frame.get() != held.frame.frame.get());
            REQUIRE(item.frame.frame->data[0] != held.frame.frame->data[0]);
        }
        worker.quiesce();
        REQUIRE(refs.live == 1);
        expectFrame(held, 1, 3);
        held.frame.frame.reset();
        REQUIRE(refs.live == 0);
    }
}

void quiesce_waits_for_inflight_and_returns_exclusive_access()
{
    StepLatch decode;
    StepLatch retire;
    std::atomic<bool> returned{false}, sawQuiescing{false}, sawRetirement{false};
    std::atomic<bool> captureFinished{false}, captureWasQuiescing{false};
    std::atomic<int> active{0}, accesses{0}, decoder{17}, format{23}, packet{29};
    std::atomic<bool> touchedPoison{false};
    V1DecodePrefetcher worker;
    ReleaseLatch releaseDecode{decode}, releaseRetire{retire};
    struct Capture {
        V1DecodePrefetcher& worker;
        StepLatch& retire;
        std::atomic<bool>& finished;
        std::atomic<bool>& wasQuiescing;
        ~Capture()
        {
            wasQuiescing = worker.state() == V1DecodeState::Quiescing;
            retire.hold(retire.enter());
            finished = true;
        }
    };
    auto capture = std::shared_ptr<Capture>(
        new Capture{worker, retire, captureFinished, captureWasQuiescing});
    const auto epoch = worker.start(key, [&, capture](const V1CancelToken& token) {
        ++active;
        decode.hold(decode.enter());
        touchedPoison = decoder != 17 || format != 23 || packet != 29;
        ++accesses;
        --active;
        return statusStep(token.discardRequested() ? V1DecodeKind::Cancelled
                                                    : V1DecodeKind::EndOfStream);
    });
    capture.reset();
    REQUIRE(epoch && decode.waitFor(1));
    JoinThread observer{std::thread([&] {
        sawQuiescing = awaitState([&] {
            return worker.state() == V1DecodeState::Quiescing;
        }) && !returned && active == 1;
        decode.release();
        sawRetirement = retire.waitFor(1) && !returned && !captureFinished
                     && worker.state() == V1DecodeState::Quiescing;
        retire.release();
    })};
    worker.quiesce();
    returned = true;
    decoder = format = packet = -1;
    observer.thread.join();
    REQUIRE(sawQuiescing && sawRetirement && captureFinished && captureWasQuiescing);
    REQUIRE(active == 0 && accesses == 1 && !touchedPoison);
    REQUIRE(worker.state() == V1DecodeState::Idle);
    REQUIRE(worker.tryPop(*epoch).kind == V1PollKind::Inactive);
    worker.quiesce();
    REQUIRE(worker.state() == V1DecodeState::Idle && accesses == 1);
    REQUIRE(!decode.timedOut() && !retire.timedOut());
}

void discard_drops_stale_epoch_frames_and_terminal()
{
    RefCounts refs;
    V1DecodePrefetcher worker;
    V1Epoch previous = 0;
    for (const auto late : {V1DecodeKind::Frame, V1DecodeKind::EndOfStream, V1DecodeKind::Error}) {
        StepLatch steps;
        ReleaseLatch release{steps};
        std::atomic<bool> revoked{false}, sawDiscard{false};
        const auto old = worker.start(key, [&](const V1CancelToken& token) {
            const int call = steps.enter();
            if (call < 3)
                return frameStep(call, call, &refs);
            steps.hold(call);
            sawDiscard = token.discardRequested() && !token.preserveRequested();
            return late == V1DecodeKind::Frame ? frameStep(3, 3, &refs)
                                              : statusStep(late, AVERROR(EIO));
        });
        REQUIRE(old && *old > previous && steps.waitFor(3) && refs.live == 2);
        JoinThread observer{std::thread([&] {
            revoked = awaitState([&] { return worker.state() == V1DecodeState::Quiescing; });
            steps.release();
        })};
        worker.quiesce();
        observer.thread.join();
        REQUIRE(revoked && sawDiscard && refs.live == 0 && steps.calls() == 3);
        REQUIRE(worker.tryPop(*old).kind == V1PollKind::Inactive);
        const auto fresh = worker.start({key.decoderInstance, key.cursorRevision + 1},
            [](const V1CancelToken&) { return frameStep(90, 9); });
        REQUIRE(fresh && *fresh > *old);
        REQUIRE(worker.tryPop(*old).kind == V1PollKind::Inactive);
        expectFrame(next(worker, *fresh), 90, 9);
        worker.quiesce();
        previous = *fresh;
    }

    const auto max = std::numeric_limits<V1Epoch>::max();
    std::atomic<int> calls{0};
    V1DecodePrefetcher exhausted(1, 2ms, max - 1);
    auto decode = [&](const V1CancelToken&) {
        ++calls;
        return frameStep(71, 71, &refs);
    };
    const auto last = exhausted.start(key, decode);
    REQUIRE(last == max);
    REQUIRE(awaitState([&] { return refs.live == 1; }));
    auto seed = exhausted.quiesce(V1QuiesceMode::PreserveCursor);
    REQUIRE(!exhausted.start(key, decode, &seed));
    REQUIRE(exhausted.state() == V1DecodeState::Idle && calls == 1);
    REQUIRE(exhausted.tryPop(max).kind == V1PollKind::Inactive);
    REQUIRE(exhausted.tryPop(0).kind == V1PollKind::Inactive);
    expectFrame(seed.tryPop(), 71, 71);
    REQUIRE(refs.live == 0);
}

void preserve_cursor_handoff_keeps_undisplayed_frames()
{
    for (const auto terminal : {V1DecodeKind::EndOfStream, V1DecodeKind::Error}) {
        StepLatch steps;
        RefCounts refs;
        std::atomic<bool> preserved{false}, sawPreserve{false};
        V1DecodePrefetcher worker(4), tooSmall(1);
        ReleaseLatch release{steps};
        auto decode = [&](const V1CancelToken& token) {
            const int call = steps.enter();
            if (call == 3) {
                steps.hold(call);
                sawPreserve = token.preserveRequested() && !token.discardRequested();
            }
            if (call == 5)
                return statusStep(terminal, AVERROR(ENOSPC), V1ErrorStage::Receive);
            return frameStep(call, call <= 2 ? 10 : AV_NOPTS_VALUE, &refs);
        };
        const auto first = worker.start(key, decode);
        REQUIRE(first && steps.waitFor(3));
        JoinThread observer{std::thread([&] {
            preserved = awaitState([&] { return worker.state() == V1DecodeState::Quiescing; });
            steps.release();
        })};
        auto seed = worker.quiesce(V1QuiesceMode::PreserveCursor);
        observer.thread.join();
        REQUIRE(preserved && sawPreserve && steps.calls() == 3 && refs.live == 3);
        REQUIRE(worker.tryPop(*first).kind == V1PollKind::Inactive);
        REQUIRE(!worker.start({key.decoderInstance + 1, key.cursorRevision}, decode, &seed));
        REQUIRE(!worker.start({key.decoderInstance, key.cursorRevision + 1}, decode, &seed));
        REQUIRE(!tooSmall.start(key, decode, &seed) && steps.calls() == 3 && refs.live == 3);
        expectFrame(seed.tryPop(), 1, 10);
        const auto second = worker.start(key, decode, &seed);
        REQUIRE(second && *second > *first);
        REQUIRE(steps.waitFor(5));
        auto withTerminal = worker.quiesce(V1QuiesceMode::PreserveCursor);
        const auto third = worker.start(key, decode, &withTerminal);
        REQUIRE(third && *third > *second && steps.calls() == 5);
        expectFrame(next(worker, *third), 2, 10);
        expectFrame(next(worker, *third), 3, AV_NOPTS_VALUE);
        expectFrame(next(worker, *third), 4, AV_NOPTS_VALUE);
        for (int poll = 0; poll < 3; ++poll) {
            auto result = next(worker, *third);
            REQUIRE(result.kind == (terminal == V1DecodeKind::Error ? V1PollKind::Error
                                                                     : V1PollKind::EndOfStream));
            REQUIRE(!result.frame.frame);
            if (terminal == V1DecodeKind::Error)
                REQUIRE(result.error.code == AVERROR(ENOSPC)
                        && result.error.stage == V1ErrorStage::Receive && !result.error.recoverable);
        }
        worker.quiesce();
        REQUIRE(steps.calls() == 5 && refs.live == 0);
    }

    StepLatch steps;
    V1DecodePrefetcher single(1);
    ReleaseLatch release{steps};
    auto decode = [&](const V1CancelToken&) { return frameStep(steps.enter(), 0); };
    const auto first = single.start(key, decode);
    REQUIRE(first && steps.waitFor(1));
    auto seed = single.quiesce(V1QuiesceMode::PreserveCursor);
    const auto second = single.start(key, decode, &seed);
    REQUIRE(second && *second > *first && steps.calls() == 1);
    expectFrame(next(single, *second), 1, 0);
    REQUIRE(steps.waitFor(2));
    single.quiesce();
}

void rapid_start_quiesce_restart_stress()
{
    RefCounts refs;
    std::atomic<int> active{0}, peak{0}, late{0}, completedCycle{-1};
    auto begin = Clock::now();
    V1DecodePrefetcher worker(1);
    V1Epoch previous = 0;
    for (int cycle = 0; cycle < 1000; ++cycle) {
        StepLatch steps;
        ReleaseLatch release{steps};
        const auto epoch = worker.start({key.decoderInstance, std::uint64_t(cycle + 1)},
            [&, cycle](const V1CancelToken&) {
                const int concurrent = ++active;
                peak = std::max(peak.load(), concurrent);
                const auto call = steps.enter();
                if (cycle % 4 == 1)
                    steps.hold(call);
                if (completedCycle >= cycle)
                    ++late;
                --active;
                if (cycle % 4 == 0)
                    return statusStep(V1DecodeKind::Retry);
                if (cycle % 4 == 3)
                    return statusStep(V1DecodeKind::EndOfStream);
                return frameStep(cycle + 1, cycle, &refs);
            });
        REQUIRE(epoch && *epoch > previous);
        REQUIRE(worker.tryPop(previous).kind == V1PollKind::Inactive);
        REQUIRE(steps.waitFor(1));
        if (cycle % 4 == 1) {
            REQUIRE(worker.tryPop(*epoch).kind == V1PollKind::WouldBlock);
            JoinThread controller{std::thread([&] {
                awaitState([&] { return worker.state() == V1DecodeState::Quiescing; });
                steps.release();
            })};
            worker.quiesce();
        } else {
            if (cycle % 4 == 2)
                REQUIRE(awaitState([&] { return refs.live == 1; }));
            if (cycle % 4 == 3)
                REQUIRE(next(worker, *epoch).kind == V1PollKind::EndOfStream);
            worker.quiesce();
        }
        completedCycle = cycle;
        REQUIRE(worker.state() == V1DecodeState::Idle && active == 0 && refs.live == 0);
        REQUIRE(worker.tryPop(*epoch).kind == V1PollKind::Inactive);
        REQUIRE(!steps.timedOut());
        previous = *epoch;
        REQUIRE(Clock::now() - begin < 60s);
    }
    REQUIRE(peak == 1 && late == 0);
}

void destructor_joins_while_blocked_or_full()
{
    for (int mode = 0; mode < 3; ++mode) {
        StepLatch steps;
        RefCounts refs;
        std::atomic<bool> returned{false}, cancelled{false}, sawJoinWait{false};
        std::atomic<const V1CancelToken*> currentToken{nullptr};
        std::atomic<int> active{0};
        auto worker = std::make_unique<V1DecodePrefetcher>(1);
        ReleaseLatch release{steps};
        const auto epoch = worker->start(key, [&](const V1CancelToken& token) {
            ++active;
            const auto call = steps.enter();
            auto frame = frameStep(call, call, &refs);
            if (mode == 2) {
                currentToken = &token;
                steps.hold(call);
                cancelled = token.discardRequested();
            }
            --active;
            return frame;
        });
        REQUIRE(epoch && steps.waitFor(1));
        REQUIRE(awaitState([&] { return refs.live == 1; }));
        if (mode == 0)
            worker->quiesce();
        if (mode == 2) {
            REQUIRE(awaitState([&] { return currentToken.load() != nullptr; }));
            JoinThread observer{std::thread([&] {
                const auto* token = currentToken.load();
                sawJoinWait = awaitState([&] { return token->discardRequested(); })
                           && active == 1 && !returned;
                steps.release();
            })};
            worker.reset();
            returned = true;
        } else {
            worker.reset();
        }
        REQUIRE(active == 0 && refs.live == 0 && steps.calls() == 1 && !steps.timedOut());
        REQUIRE(mode != 2 || (sawJoinWait && cancelled));
    }
}

class ScopedTestEnv {
public:
    ScopedTestEnv(const char* name, std::optional<QByteArray> value)
        : name_(name), previous_(qEnvironmentVariableIsSet(name)
                                    ? std::optional<QByteArray>(qgetenv(name)) : std::nullopt)
    {
        set(value);
    }
    ~ScopedTestEnv() { set(previous_); }
    ScopedTestEnv(const ScopedTestEnv&) = delete;
    ScopedTestEnv& operator=(const ScopedTestEnv&) = delete;

private:
    void set(const std::optional<QByteArray>& value) const
    {
        if (value)
            qputenv(name_, *value);
        else
            qunsetenv(name_);
    }
    const char* name_;
    std::optional<QByteArray> previous_;
};

class ScopedV1AsyncDecodeEnv : public ScopedTestEnv {
public:
    explicit ScopedV1AsyncDecodeEnv(std::optional<QByteArray> value)
        : ScopedTestEnv(name, std::move(value)) {}

    static constexpr auto name = "VEDITOR_V1_ASYNC_DECODE";
};

template<class Event>
class EventLog {
public:
    void append(const Event& event)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        entries_.push_back(event);
        cv_.notify_all();
    }

    std::vector<Event> entries() const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return entries_;
    }

    template<class Point>
    std::vector<Event> at(Point point) const
    {
        auto result = entries();
        result.erase(std::remove_if(result.begin(), result.end(),
                                    [point](const Event& e) { return e.point != point; }),
                     result.end());
        return result;
    }

    template<class Point>
    bool waitFor(Point point, std::size_t count)
    {
        std::unique_lock<std::mutex> lock(mutex_);
        return cv_.wait_for(lock, watchdog, [&] {
            return std::count_if(entries_.begin(), entries_.end(),
                                 [point](const Event& e) { return e.point == point; })
                >= static_cast<std::ptrdiff_t>(count);
        });
    }

    void clear()
    {
        std::lock_guard<std::mutex> lock(mutex_);
        entries_.clear();
    }

private:
    mutable std::mutex mutex_;
    std::condition_variable cv_;
    std::vector<Event> entries_;
};

struct CodecDeleter {
    void operator()(AVCodecContext* codec) const { avcodec_free_context(&codec); }
};
struct PacketDeleter {
    void operator()(AVPacket* packet) const { av_packet_free(&packet); }
};
struct MuxDeleter {
    void operator()(AVFormatContext* format) const
    {
        if (format) {
            if (format->pb)
                avio_closep(&format->pb);
            avformat_free_context(format);
        }
    }
};

constexpr int fixtureFrames = 32;
constexpr int framePeriodUs = 40'000;

// FFV1 provides exact pixels for the controlled cadence fixtures. The MPEG-4
// fixture has B-frames, irregular PTS and interleaved PCM packets.
void writeFixture(const QString& path, bool reordered, unsigned seed, bool gap = false)
{
    const QByteArray filename = path.toUtf8();
    AVFormatContext* output = nullptr;
    const int allocated = avformat_alloc_output_context2(&output, nullptr, "matroska",
                                                         filename.constData());
    std::unique_ptr<AVFormatContext, MuxDeleter> mux(output);
    REQUIRE(allocated >= 0 && mux);
    const auto* encoder = avcodec_find_encoder(reordered ? AV_CODEC_ID_MPEG4 : AV_CODEC_ID_FFV1);
    REQUIRE(encoder);
    std::unique_ptr<AVCodecContext, CodecDeleter> codec(avcodec_alloc_context3(encoder));
    REQUIRE(codec);
    codec->width = codec->height = 64;
    codec->pix_fmt = AV_PIX_FMT_YUV420P;
    codec->time_base = reordered ? AVRational{1, 1000} : AVRational{1, 25};
    codec->framerate = {25, 1};
    codec->gop_size = 12;
    codec->max_b_frames = reordered ? 2 : 0;
    codec->bit_rate = 500'000;
    codec->thread_count = 1;
    if (mux->oformat->flags & AVFMT_GLOBALHEADER)
        codec->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
    REQUIRE(avcodec_open2(codec.get(), encoder, nullptr) >= 0);
    auto* video = avformat_new_stream(mux.get(), nullptr);
    REQUIRE(video && avcodec_parameters_from_context(video->codecpar, codec.get()) >= 0);
    video->time_base = codec->time_base;
    video->avg_frame_rate = codec->framerate;
    AVStream* audio = nullptr;
    if (reordered) {
        audio = avformat_new_stream(mux.get(), nullptr);
        REQUIRE(audio);
        audio->time_base = {1, 48000};
        audio->codecpar->codec_type = AVMEDIA_TYPE_AUDIO;
        audio->codecpar->codec_id = AV_CODEC_ID_PCM_S16LE;
        audio->codecpar->sample_rate = 48000;
        audio->codecpar->block_align = 2;
        audio->codecpar->bits_per_coded_sample = 16;
        av_channel_layout_default(&audio->codecpar->ch_layout, 1);
    }
    REQUIRE(avio_open(&mux->pb, filename.constData(), AVIO_FLAG_WRITE) >= 0);
    REQUIRE(avformat_write_header(mux.get(), nullptr) >= 0);
    std::unique_ptr<AVPacket, PacketDeleter> packet(av_packet_alloc());
    REQUIRE(packet);
    const auto writeVideo = [&](bool draining) {
        int result = 0;
        while ((result = avcodec_receive_packet(codec.get(), packet.get())) >= 0) {
            packet->stream_index = video->index;
            av_packet_rescale_ts(packet.get(), codec->time_base, video->time_base);
            REQUIRE(av_interleaved_write_frame(mux.get(), packet.get()) >= 0);
        }
        REQUIRE(result == (draining ? AVERROR_EOF : AVERROR(EAGAIN)));
    };
    for (int i = 0; i < fixtureFrames; ++i) {
        FramePtr frame(av_frame_alloc());
        const auto pts = reordered ? 40 * i + (i % 3) * 4 : i + (gap && i >= 3 ? 1 : 0);
        REQUIRE(frame && fillFrame(frame.get(), seed + i * 5, pts));
        // Keep the coded picture un-cropped and independent of scripted metadata.
        frame->sample_aspect_ratio = {1, 1};
        frame->crop_right = 0;
        av_frame_remove_side_data(frame.get(), AV_FRAME_DATA_A53_CC);
        setDuration(frame.get(), reordered ? 40 : 1);
        REQUIRE(avcodec_send_frame(codec.get(), frame.get()) >= 0);
        writeVideo(false);
        if (audio) {
            REQUIRE(av_new_packet(packet.get(), 1920 * 2) >= 0);
            std::memset(packet->data, 0, packet->size);
            packet->stream_index = audio->index;
            packet->pts = packet->dts = i * 1920;
            packet->duration = 1920;
            av_packet_rescale_ts(packet.get(), {1, 48000}, audio->time_base);
            REQUIRE(av_interleaved_write_frame(mux.get(), packet.get()) >= 0);
        }
    }
    REQUIRE(avcodec_send_frame(codec.get(), nullptr) >= 0);
    writeVideo(true);
    REQUIRE(av_write_trailer(mux.get()) >= 0);
}

enum class PumpCall { ReadVideo, ReadOther, Read, SendPacket, SendDrain, Receive };
struct PumpAction {
    PumpCall call;
    int result;
    int packet = 0;
    std::uint64_t tag = 0;
    std::int64_t pts = 0;
    int width = 64;
    int height = 64;
    bool hardware = false;
};

PumpAction receiveFrame(std::uint64_t tag, std::int64_t pts, int width = 64,
                        int height = 64, bool hardware = false)
{
    return {PumpCall::Receive, 0, 0, tag, pts, width, height, hardware};
}

constexpr int again = AVERROR(EAGAIN);
constexpr PumpAction receiveAgain{PumpCall::Receive, again};
constexpr PumpAction readEof{PumpCall::Read, AVERROR_EOF};
constexpr PumpAction sendDrain{PumpCall::SendDrain, 0};
constexpr PumpAction receiveEof{PumpCall::Receive, AVERROR_EOF};

class PumpScript {
public:
    explicit PumpScript(std::vector<PumpAction> sequence) : sequence_(std::move(sequence)) {}

    int read(AVFormatContext* format, AVPacket* packet)
    {
        if (!armed)
            return av_read_frame(format, packet);
        const auto action = take(PumpCall::Read);
        if (action.result < 0)
            return action.result;
        int video = -1;
        for (unsigned i = 0; i < format->nb_streams; ++i) {
            if (format->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_VIDEO) {
                video = static_cast<int>(i);
                break;
            }
        }
        if (video < 0 || packet->buf || !makePacket(packet, action.packet)) {
            mismatch = true;
            return AVERROR_BUG;
        }
        packet->stream_index = action.call == PumpCall::ReadVideo ? video : video + 1;
        return action.result;
    }

    int send(AVCodecContext* codec, const AVPacket* packet)
    {
        if (!armed)
            return avcodec_send_packet(codec, packet);
        const auto action = take(packet ? PumpCall::SendPacket : PumpCall::SendDrain);
        if (packet && (!packet->buf || packet->size != 1 || packet->data[0] != action.packet))
            mismatch = true;
        if (!packet && action.result >= 0)
            ++acceptedDrains;
        return action.result;
    }

    int receive(AVCodecContext* codec, AVFrame* frame)
    {
        if (!armed)
            return avcodec_receive_frame(codec, frame);
        const auto action = take(PumpCall::Receive);
        if (action.result < 0)
            return action.result;
        if (!fillFrame(frame, action.tag, action.pts, action.width, action.height,
                       action.hardware, action.hardware ? &hardwareRefs : nullptr)) {
            mismatch = true;
            return AVERROR(ENOMEM);
        }
        return 0;
    }

    bool complete() const { return !mismatch && position == sequence_.size(); }
    std::atomic<bool> armed{false}, mismatch{false};
    std::atomic<std::size_t> position{0};
    std::atomic<int> acceptedDrains{0};
    RefCounts packetRefs, hardwareRefs;

private:
    bool makePacket(AVPacket* packet, int byte)
    {
        FramePtr tag(av_frame_alloc());
        if (!tag || !tagFrame(tag.get(), byte, &packetRefs))
            return false;
        packet->buf = tag->opaque_ref;
        tag->opaque_ref = nullptr;
        packet->data = packet->buf->data;
        packet->size = 1;
        return true;
    }

    PumpAction take(PumpCall requested)
    {
        const auto index = position++;
        if (index < sequence_.size()) {
            const auto& action = sequence_[index];
            if (action.call == requested ||
                (requested == PumpCall::Read && (action.call == PumpCall::ReadVideo ||
                                                 action.call == PumpCall::ReadOther)))
                return action;
        }
        mismatch = true;
        return {requested, AVERROR_BUG};
    }

    const std::vector<PumpAction> sequence_;
};

std::uint64_t lumaChecksum(const AVFrame* frame)
{
    if (!frame || !frame->data[0] || frame->width <= 0 || frame->height <= 0)
        return 0;
    std::uint64_t sum = 14695981039346656037ull;
    for (int y = 0; y < frame->height; ++y) {
        const auto* row = frame->data[0] + y * frame->linesize[0];
        for (int x = 0; x < frame->width; ++x)
            sum = (sum ^ row[x]) * 1099511628211ull;
    }
    return sum;
}

bool sameCursor(V1CursorKey a, V1CursorKey b)
{
    return a.decoderInstance == b.decoderInstance && a.cursorRevision == b.cursorRevision;
}

} // namespace

int runV1DecodePrefetchSelftest()
{
    using Tick = VideoPlayer::V1TestTick;
    using Point = VideoPlayer::V1TestPoint;
    using Event = VideoPlayer::V1TestEvent;
    using Options = VideoPlayer::V1TestOptions;
    using Snapshot = VideoPlayer::V1TestSnapshot;
    using Log = EventLog<Event>;

    struct Harness {
        Log log;
        std::int64_t now = 1000 * ms;
        std::optional<std::int64_t> audibleUs;
        std::function<void(const Event&)> onEvent;
        StepLatch worker;
    };
    struct PlayerFixture {
        ScopedV1AsyncDecodeEnv env;
        std::unique_ptr<VideoPlayer> player;
    };
    struct Commit {
        std::int64_t sourceUs;
        std::int64_t timelineUs;
        std::int64_t frameDuration;
        std::uint64_t pixels;
        int entry;
        int width;
        int height;

        auto values() const
        {
            return std::tie(sourceUs, timelineUs, frameDuration, pixels, entry, width, height);
        }
    };

    selftest::GateTally tally;
    runGate(tally, 1, "capacity_default_range_and_backpressure", capacity_default_range_and_backpressure);
    runGate(tally, 2, "fifo_order_and_frame_ownership", fifo_order_and_frame_ownership);
    runGate(tally, 3, "quiesce_waits_for_inflight_and_returns_exclusive_access",
            quiesce_waits_for_inflight_and_returns_exclusive_access);
    runGate(tally, 4, "discard_drops_stale_epoch_frames_and_terminal",
            discard_drops_stale_epoch_frames_and_terminal);
    runGate(tally, 5, "preserve_cursor_handoff_keeps_undisplayed_frames",
            preserve_cursor_handoff_keeps_undisplayed_frames);

    const auto owner = std::this_thread::get_id();
    const QByteArray enabled("1"), disabled("0");
    QTemporaryDir directory;
    const auto fixturePath = [&](bool reordered = false, bool alternate = false) {
        REQUIRE(directory.isValid());
        const auto path = directory.filePath(reordered ? QStringLiteral("reordered.mkv")
            : alternate ? QStringLiteral("alternate.mkv") : QStringLiteral("cadence.mkv"));
        if (!QFile::exists(path))
            writeFixture(path, reordered, alternate ? 43 : 7);
        return path;
    };
    const auto optionsFor = [&](Harness& harness, PumpScript* script = nullptr) {
        Options options;
        options.forceSoftware = true;
        options.manualTimers = true;
        options.nowNs = [&harness] { return harness.now; };
        options.audibleClockAt = [&harness](std::int64_t) {
            AudibleClockSnapshot audio;
            audio.validForSync = harness.audibleUs.has_value();
            audio.confirmedConsumptionCount = audio.validForSync ? 2 : 0;
            audio.audibleUs = harness.audibleUs.value_or(0);
            return audio;
        };
        options.observe = [&harness](const Event& event) {
            harness.log.append(event);
            if (harness.onEvent)
                harness.onEvent(event);
        };
        if (script) {
            options.readFrame = [script](AVFormatContext* format, AVPacket* packet) {
                return script->read(format, packet);
            };
            options.sendPacket = [script](AVCodecContext* codec, const AVPacket* packet) {
                return script->send(codec, packet);
            };
            options.receiveFrame = [script](AVCodecContext* codec, AVFrame* frame) {
                return script->receive(codec, frame);
            };
        }
        return options;
    };
    const auto makePlayer = [](std::optional<QByteArray> mode, const Options& options) {
        return PlayerFixture{ScopedV1AsyncDecodeEnv(std::move(mode)),
                             std::unique_ptr<VideoPlayer>(new VideoPlayer(nullptr, options))};
    };
    const auto entryFor = [](const QString& path, double start = 0, double out = 1.28) {
        PlaybackEntry entry;
        entry.filePath = path;
        entry.sourceTrack = 0;
        entry.clipOut = out;
        entry.timelineStart = start;
        entry.timelineEnd = start + out;
        return entry;
    };
    const auto load = [&](VideoPlayer& player, const QString& path, bool timeline) {
        if (timeline)
            player.setSequence({entryFor(path)});
        else
            player.loadFile(path);
        const auto state = player.v1SnapshotForTest();
        REQUIRE(!state.playing && !state.activeEpoch && state.queued == 0);
    };
    const auto play = [](VideoPlayer& player) {
        // Keep the OS sink stopped, as in the tick-driven A/V sync fixture.
        player.m_lastPlayCallTimer.invalidate();
        QScopedValueRollback<AudioMixer*> noDevice(player.m_mixer, nullptr);
        player.play();
        REQUIRE(player.v1SnapshotForTest().playing);
    };
    const auto start = [&](VideoPlayer& player, AvSyncMode mode = AvSyncMode::Off) {
        player.m_avSync.setModeForTesting(mode);
        play(player);
        REQUIRE(player.v1SnapshotForTest().regularTimerArmed);
    };
    const auto commit = [](VideoPlayer& player) {
        const auto state = player.v1SnapshotForTest();
        const auto* frame = player.m_frame;
        return Commit{state.sourceUs, state.timelineUs, frame ? duration(frame) : 0,
                      lumaChecksum(frame), state.activeEntry,
                      state.presentationWidth, state.presentationHeight};
    };
    const auto armBlock = [](Options& options, Harness& harness) {
        options.beforeWorkerDecode = [&harness](const V1CancelToken& token) {
            const auto call = harness.worker.enter();
            if (!token.discardRequested() && !token.preserveRequested())
                harness.worker.hold(call);
        };
    };
    const auto waitReady = [](VideoPlayer& player, std::size_t queued, bool terminal = false) {
        const auto active = player.v1SnapshotForTest().activeEpoch;
        REQUIRE(active && player.waitForV1ReadyForTest(*active, queued, terminal, watchdog));
    };
    const auto drive = [](VideoPlayer& player, Harness& harness) {
        const auto state = player.v1SnapshotForTest();
        harness.now = std::max(harness.now, state.deadlineNs);
        if (state.retryArmed)
            player.driveV1TickForTest(Tick::Retry, state.retryTicket);
        else {
            REQUIRE(state.regularTimerArmed);
            player.driveV1TickForTest(Tick::Regular);
        }
    };
    const auto firstEmpty = [&](VideoPlayer& player, Harness& harness) {
        drive(player, harness);
        REQUIRE(harness.worker.waitFor(1));
        const auto state = player.v1SnapshotForTest();
        REQUIRE(state.activeEpoch && state.retryArmed && state.queued == 0 && state.reserved == 1);
        REQUIRE(harness.log.at(Point::WouldBlock).size() == 1);
    };
    const auto checkError = [&](const Event& event, V1ErrorStage stage, int code, bool recoverable) {
        REQUIRE(event.thread == owner && event.errorStage == stage);
        REQUIRE(event.resultCode == code && event.recoverable == recoverable);
    };
    const auto onlyWorker = [&](const Log& log, Point point) {
        const auto calls = log.at(point);
        REQUIRE(!calls.empty());
        for (const auto& call : calls)
            REQUIRE(call.thread != owner && call.epoch != 0);
    };
    const auto presentTags = [](const Log& log) {
        std::vector<std::uint64_t> tags;
        for (const auto& event : log.at(Point::Present)) {
            if (event.sentinel)
                tags.push_back(event.sentinel);
        }
        return tags;
    };

    runGate(tally, 6, "eof_drains_delayed_frames_before_terminal", [&] {
        {
            Harness harness;
            auto options = optionsFor(harness);
            armBlock(options, harness);
            auto fixture = makePlayer(enabled, options);
            auto& player = *fixture.player;
            ReleaseLatch release{harness.worker};
            load(player, fixturePath(true), false);
            const auto prime = commit(player);
            REQUIRE(prime.sourceUs == 0 && prime.pixels);
            harness.log.clear();
            start(player);
            firstEmpty(player, harness);
            harness.worker.release();
            auto previousPixels = prime.pixels;
            for (int i = 1; i < fixtureFrames; ++i) {
                waitReady(player, 1);
                drive(player, harness);
                const auto frame = commit(player);
                REQUIRE(frame.sourceUs == (40 * i + 4 * (i % 3)) * 1000);
                REQUIRE(frame.pixels != 0 && frame.pixels != previousPixels);
                previousPixels = frame.pixels;
            }
            waitReady(player, 0, true);
            const auto reserves = harness.log.at(Point::Reserve).size();
            drive(player, harness);
            REQUIRE(player.v1SnapshotForTest().decoderEof);
            REQUIRE(harness.log.at(Point::Present).size() == fixtureFrames - 1);
            REQUIRE(harness.log.at(Point::Reserve).size() == reserves);
            REQUIRE(harness.log.at(Point::ErrorReported).empty());
            onlyWorker(harness.log, Point::BeforeRead);
        }
        Harness harness;
        PumpScript script({receiveAgain, {PumpCall::ReadOther, 0, 23},
            {PumpCall::ReadVideo, 0, 51}, {PumpCall::SendPacket, again, 51},
            receiveFrame(101, 40), receiveAgain, {PumpCall::SendPacket, 0, 51},
            receiveAgain, readEof, {PumpCall::SendDrain, again},
            receiveFrame(102, 84), receiveAgain, sendDrain, receiveFrame(103, 120), receiveEof});
        auto options = optionsFor(harness, &script);
        armBlock(options, harness);
        auto fixture = makePlayer(enabled, options);
        auto& player = *fixture.player;
        ReleaseLatch release{harness.worker};
        load(player, fixturePath(), false);
        start(player);
        harness.log.clear();
        script.armed = true;
        firstEmpty(player, harness);
        harness.worker.release(1);
        REQUIRE(harness.worker.waitFor(2));
        waitReady(player, 1);
        REQUIRE(script.packetRefs.created == 2 && script.packetRefs.live == 1);
        drive(player, harness);
        harness.worker.release();
        waitReady(player, 2, true);
        drive(player, harness);
        drive(player, harness);
        drive(player, harness);
        REQUIRE(player.v1SnapshotForTest().decoderEof && script.complete());
        REQUIRE(script.packetRefs.live == 0 && script.acceptedDrains == 1);
        REQUIRE(presentTags(harness.log) == std::vector<std::uint64_t>({101, 102, 103}));
        const auto publications = harness.log.at(Point::Publish);
        REQUIRE(publications.size() == 4 && publications.back().pollKind == V1PollKind::EndOfStream);
        REQUIRE(harness.log.at(Point::Reserve).size() == 4);
        REQUIRE(harness.log.at(Point::ErrorReported).empty());
    });

    runGate(tally, 7, "errors_keep_code_stage_and_fifo_order", [&] {
        const int invalid = AVERROR_INVALIDDATA;
        struct ErrorCase {
            std::vector<PumpAction> calls;
            V1ErrorStage stage;
            int code;
            bool hasFrame = false;
        };
        const std::vector<ErrorCase> cases{
            {{receiveFrame(201, 40), receiveAgain, {PumpCall::Read, AVERROR(EIO)}},
                V1ErrorStage::Read, AVERROR(EIO), true},
            {{receiveFrame(201, 40), receiveAgain, {PumpCall::ReadVideo, 0, 7},
              {PumpCall::SendPacket, AVERROR_EOF, 7}},
                V1ErrorStage::Send, AVERROR_EOF, true},
            {{receiveFrame(201, 40), {PumpCall::Receive, AVERROR(EIO)}},
                V1ErrorStage::Receive, AVERROR(EIO), true},
            {{receiveEof}, V1ErrorStage::Receive, AVERROR_EOF},
            {{receiveAgain, readEof, {PumpCall::SendDrain, invalid}}, V1ErrorStage::Send, invalid},
            {{receiveAgain, readEof, sendDrain, {PumpCall::Receive, invalid}},
                V1ErrorStage::Receive, invalid},
            {{receiveAgain, {PumpCall::ReadVideo, 0, 7}, {PumpCall::SendPacket, again, 7}, receiveAgain},
                V1ErrorStage::Progress, AVERROR_BUG},
            {{receiveAgain, readEof, {PumpCall::SendDrain, again}, receiveAgain},
                V1ErrorStage::Progress, AVERROR_BUG},
            {{receiveAgain, readEof, sendDrain, receiveAgain}, V1ErrorStage::Progress, AVERROR_BUG},
            {{}, V1ErrorStage::FrameAllocation, AVERROR(ENOMEM)},
        };
        for (const auto& test : cases) {
            Harness harness;
            PumpScript script(test.calls);
            auto options = optionsFor(harness, &script);
            if (test.stage == V1ErrorStage::FrameAllocation)
                options.allocFrame = [&] { return script.armed ? nullptr : av_frame_alloc(); };
            armBlock(options, harness);
            auto fixture = makePlayer(enabled, options);
            auto& player = *fixture.player;
            ReleaseLatch release{harness.worker};
            load(player, fixturePath(), false);
            start(player);
            harness.log.clear();
            script.armed = true;
            firstEmpty(player, harness);
            harness.worker.release();
            waitReady(player, test.hasFrame ? 1 : 0, true);
            if (test.hasFrame) {
                drive(player, harness);
                REQUIRE(presentTags(harness.log) == std::vector<std::uint64_t>{201});
                REQUIRE(harness.log.at(Point::ErrorReported).empty());
            }
            drive(player, harness);
            const auto reports = harness.log.at(Point::ErrorReported);
            REQUIRE(reports.size() == 1 && !player.v1SnapshotForTest().decoderEof);
            checkError(reports.front(), test.stage, test.code, false);
            REQUIRE(script.complete() && script.packetRefs.live == 0);
            REQUIRE(harness.log.at(Point::Reserve).size() == (test.hasFrame ? 2 : 1));
            const auto publications = harness.log.at(Point::Publish);
            REQUIRE(publications.size() == (test.hasFrame ? 2 : 1));
            REQUIRE(publications.back().pollKind == V1PollKind::Error);
        }
        for (const auto delay : {1ms, 10ms}) {
            Harness harness;
            PumpScript script({receiveAgain, {PumpCall::Read, again},
                {PumpCall::ReadVideo, 0, 23}, {PumpCall::SendPacket, invalid, 23},
                receiveAgain, {PumpCall::ReadVideo, 0, 51}, {PumpCall::SendPacket, again, 51},
                {PumpCall::Receive, invalid}, {PumpCall::SendPacket, 0, 51},
                receiveFrame(211, 40), receiveAgain, readEof, sendDrain, receiveEof});
            auto options = optionsFor(harness, &script);
            options.workerRetry = delay;
            armBlock(options, harness);
            auto fixture = makePlayer(enabled, options);
            auto& player = *fixture.player;
            ReleaseLatch release{harness.worker};
            load(player, fixturePath(), false);
            start(player);
            harness.log.clear();
            script.armed = true;
            firstEmpty(player, harness);
            harness.worker.release(1);
            REQUIRE(harness.log.waitFor(Point::WorkerRetryArmed, 1) && harness.worker.waitFor(2));
            const auto retry = harness.log.at(Point::WorkerRetryArmed).front();
            REQUIRE(retry.delayMs == delay.count() && retry.thread != owner);
            REQUIRE(harness.log.at(Point::Publish).empty() && script.position == 2);
            harness.worker.release(3);
            REQUIRE(harness.worker.waitFor(4));
            waitReady(player, 2);
            REQUIRE(script.packetRefs.live == 1);
            harness.worker.release(4);
            waitReady(player, 3);
            drive(player, harness);
            REQUIRE(presentTags(harness.log) == std::vector<std::uint64_t>{211});
            const auto reports = harness.log.at(Point::ErrorReported);
            REQUIRE(reports.size() == 2);
            checkError(reports[0], V1ErrorStage::Send, invalid, true);
            checkError(reports[1], V1ErrorStage::Receive, invalid, true);
            harness.worker.release();
            waitReady(player, 0, true);
            drive(player, harness);
            REQUIRE(script.complete() && script.packetRefs.live == 0);
            REQUIRE(player.v1SnapshotForTest().decoderEof);
        }
        for (const bool allocation : {true, false}) {
            std::atomic<int> calls{0};
            V1DecodePrefetcher worker;
            const auto epoch = worker.start(key, [&](const V1CancelToken&) -> V1DecodeStep {
                ++calls;
                if (allocation)
                    throw std::bad_alloc();
                throw std::runtime_error("scripted decoder exception");
            });
            REQUIRE(epoch);
            for (int poll = 0; poll < 2; ++poll) {
                const auto result = next(worker, *epoch);
                REQUIRE(result.kind == V1PollKind::Error && !result.frame.frame);
                REQUIRE(result.error.stage == V1ErrorStage::CallbackException && !result.error.recoverable);
                REQUIRE(result.error.code == (allocation ? AVERROR(ENOMEM) : AVERROR_EXTERNAL));
            }
            worker.quiesce();
            REQUIRE(calls == 1);
        }
        V1DecodePrefetcher worker;
        V1FfmpegCursor invalidCursor{};
        const auto epoch = worker.start(key, [&](const V1CancelToken& token) {
            return decodeV1Frame(invalidCursor, token);
        });
        REQUIRE(epoch);
        const auto setup = next(worker, *epoch);
        REQUIRE(setup.kind == V1PollKind::Error && setup.error.stage == V1ErrorStage::AdapterSetup);
        REQUIRE(setup.error.code == AVERROR(EINVAL) && !setup.error.recoverable);
        worker.quiesce();
    });

    runGate(tally, 8, "rapid_start_quiesce_restart_stress", rapid_start_quiesce_restart_stress);
    runGate(tally, 9, "destructor_joins_while_blocked_or_full", destructor_joins_while_blocked_or_full);

    runGate(tally, 10, "hw_transfer_on_worker_and_no_hw_refs_in_queue", [&] {
        Harness harness;
        PumpScript script({receiveFrame(301, 40, 64, 64, true),
                           receiveFrame(302, 80, 64, 64, true),
                           receiveFrame(303, 120, 64, 64, true),
                           receiveFrame(304, 160, 64, 64, true),
                           receiveFrame(305, 200), receiveAgain, readEof, sendDrain, receiveEof});
        StepLatch transfer;
        RefCounts destinations;
        std::atomic<bool> valid{true};
        std::atomic<int> copies{0};
        auto options = optionsFor(harness, &script);
        options.transferFrame = [&](AVFrame* destination, const AVFrame* source, int flags) {
            if (!script.armed)
                return av_hwframe_transfer_data(destination, source, flags);
            const auto tag = sentinel(source);
            const auto call = transfer.enter();
            if (call == 1 && !transfer.hold(call))
                valid = false;
            if (std::this_thread::get_id() == owner || destination == source || flags != 0 ||
                source->format != AV_PIX_FMT_D3D11 || script.hardwareRefs.live != 1)
                valid = false;
            destination->format = AV_PIX_FMT_YUV420P;
            destination->width = source->width;
            destination->height = source->height;
            if (av_frame_get_buffer(destination, 32) < 0)
                return AVERROR(ENOMEM);
            FramePtr ref(av_frame_alloc());
            if (!ref || destination->buf[AV_NUM_DATA_POINTERS - 1] ||
                !tagFrame(ref.get(), tag, &destinations))
                return AVERROR(ENOMEM);
            destination->buf[AV_NUM_DATA_POINTERS - 1] = ref->opaque_ref;
            ref->opaque_ref = nullptr;
            std::memset(destination->data[0], 16 + tag % 200,
                        destination->linesize[0] * destination->height);
            for (int plane : {1, 2})
                std::memset(destination->data[plane], 128,
                            destination->linesize[plane] * (destination->height / 2));
            return tag == 302 ? again : 0;
        };
        options.copyFrameProps = [&](AVFrame* destination, const AVFrame* source) {
            ++copies;
            if (std::this_thread::get_id() == owner || destination == source ||
                destination->format != AV_PIX_FMT_YUV420P)
                valid = false;
            return sentinel(source) == 303 ? AVERROR_EOF : av_frame_copy_props(destination, source);
        };
        harness.onEvent = [&](const Event& event) {
            if (event.point == Point::Publish && script.hardwareRefs.live != 0)
                valid = false;
        };
        armBlock(options, harness);
        auto fixture = makePlayer(enabled, options);
        auto& player = *fixture.player;
        ReleaseLatch releaseWorker{harness.worker}, releaseTransfer{transfer};
        load(player, fixturePath(), false);
        start(player);
        harness.log.clear();
        script.armed = true;
        firstEmpty(player, harness);
        harness.worker.release(1);
        REQUIRE(transfer.waitFor(1));
        REQUIRE(script.hardwareRefs.live == 1 && player.v1SnapshotForTest().queued == 0);
        drive(player, harness);
        REQUIRE(harness.log.at(Point::WouldBlock).size() == 2);
        transfer.release();
        harness.worker.release(3);
        waitReady(player, 3);
        REQUIRE(script.hardwareRefs.live == 0 && destinations.live == 1);
        drive(player, harness);
        const auto* raw = player.m_frame;
        REQUIRE(raw && sentinel(raw) == 301 && raw->format == AV_PIX_FMT_YUV420P);
        REQUIRE(raw->pts == 40 && raw->best_effort_timestamp == 40 && duration(raw) == 40);
        REQUIRE(raw->width == 64 && raw->height == 64 && raw->crop_right == 2);
        REQUIRE(raw->sample_aspect_ratio.num == 4 && raw->sample_aspect_ratio.den == 3);
        REQUIRE(raw->colorspace == AVCOL_SPC_BT709 && raw->color_range == AVCOL_RANGE_JPEG);
        REQUIRE(raw->color_primaries == AVCOL_PRI_BT709 && raw->color_trc == AVCOL_TRC_BT709
                && raw->chroma_location == AVCHROMA_LOC_LEFT);
        const auto* side = av_frame_get_side_data(raw, AV_FRAME_DATA_A53_CC);
        REQUIRE(side && side->size == 3 && side->data[2] == 0x5b);
        harness.worker.release(4);
        waitReady(player, 3);
        player.pause();
        REQUIRE(player.v1SnapshotForTest().handedBack == 3 && script.hardwareRefs.live == 0);
        REQUIRE(player.nextDecodedSourceUsForTest() == 160'000);
        REQUIRE(sentinel(player.m_frame) == 304);
        const auto reports = harness.log.at(Point::ErrorReported);
        REQUIRE(reports.size() == 2);
        checkError(reports[0], V1ErrorStage::Transfer, again, true);
        checkError(reports[1], V1ErrorStage::FrameProperties, AVERROR_EOF, true);
        start(player);
        harness.worker.release();
        drive(player, harness);
        if (player.v1SnapshotForTest().retryArmed) {
            waitReady(player, 1);
            drive(player, harness);
        }
        REQUIRE(sentinel(player.m_frame) == 305);
        REQUIRE(transfer.calls() == 4 && copies == 3 && script.hardwareRefs.peak == 1);
        REQUIRE(script.hardwareRefs.created == 4 && script.hardwareRefs.live == 0);
        onlyWorker(harness.log, Point::BeforeTransfer);
        REQUIRE(valid && !transfer.timedOut() && !player.v1SnapshotForTest().decoderEof);
    });

    runGate(tally, 11, "env_zero_uses_legacy_decoder", [&] {
        Harness sync, normal, explicitOn;
        auto syncFixture = makePlayer(disabled, optionsFor(sync));
        auto& legacy = *syncFixture.player;
        load(legacy, fixturePath(), true);
        const auto syncPrime = commit(legacy);
        {
            ScopedV1AsyncDecodeEnv unset(std::nullopt);
            REQUIRE(!qEnvironmentVariableIsSet(ScopedV1AsyncDecodeEnv::name));
            auto options = optionsFor(normal);
            armBlock(options, normal);
            auto fixture = makePlayer(std::nullopt, options);
            auto& player = *fixture.player;
            ReleaseLatch release{normal.worker};
            load(player, fixturePath(), true);
            REQUIRE(commit(player).values() == syncPrime.values());
            {
                ScopedV1AsyncDecodeEnv empty(QByteArray(""));
                REQUIRE(qEnvironmentVariableIsSet(ScopedV1AsyncDecodeEnv::name));
                {
                    ScopedV1AsyncDecodeEnv value(disabled);
                    REQUIRE(qgetenv(ScopedV1AsyncDecodeEnv::name) == disabled);
                }
                REQUIRE(qEnvironmentVariableIsSet(ScopedV1AsyncDecodeEnv::name)
                        && qgetenv(ScopedV1AsyncDecodeEnv::name).isEmpty());
            }
            REQUIRE(!qEnvironmentVariableIsSet(ScopedV1AsyncDecodeEnv::name));
            auto onOptions = optionsFor(explicitOn);
            armBlock(onOptions, explicitOn);
            auto onFixture = makePlayer(enabled, onOptions);
            ReleaseLatch releaseOn{explicitOn.worker};
            auto& on = *onFixture.player;
            load(on, fixturePath(), true);
            start(legacy, AvSyncMode::Full);
            start(player, AvSyncMode::Full);
            start(on, AvSyncMode::Full);
            REQUIRE(sync.log.at(Point::EpochStart).empty() && normal.log.at(Point::EpochStart).empty());
            sync.log.clear();
            firstEmpty(player, normal);
            firstEmpty(on, explicitOn);
            normal.worker.release();
            explicitOn.worker.release();
            for (int frame = 1; frame <= 4; ++frame) {
                waitReady(player, 1);
                waitReady(on, 1);
                drive(legacy, sync);
                drive(player, normal);
                drive(on, explicitOn);
                const auto sample = commit(legacy);
                REQUIRE(sample.timelineUs == frame * framePeriodUs && sample.pixels);
                REQUIRE(commit(player).values() == sample.values() && commit(on).values() == sample.values());
            }
            REQUIRE(sync.log.at(Point::EpochStart).empty() && sync.log.at(Point::Reserve).empty());
            REQUIRE(sync.log.at(Point::Publish).empty() && sync.log.at(Point::WouldBlock).empty());
            REQUIRE(sync.log.at(Point::RetryArmed).empty());
            const auto reads = sync.log.at(Point::BeforeRead);
            REQUIRE(!reads.empty());
            for (const auto& event : reads)
                REQUIRE(event.thread == owner && event.epoch == 0);
            REQUIRE(normal.log.at(Point::EpochStart).size() == 1);
            REQUIRE(explicitOn.log.at(Point::EpochStart).size() == 1);
            player.pause();
            legacy.pause();
            REQUIRE(player.seekToTimelineUs(240'000, true));
            REQUIRE(legacy.seekToTimelineUs(240'000, true));
            REQUIRE(commit(player).values() == commit(legacy).values());
        }
        REQUIRE(qgetenv(ScopedV1AsyncDecodeEnv::name) == disabled);
    });

    runGate(tally, 12, "player_single_v1_forward_playback_parity", [&] {
        for (const bool timeline : {false, true}) {
            Harness sync, async;
            auto reference = makePlayer(disabled, optionsFor(sync));
            auto options = optionsFor(async);
            armBlock(options, async);
            auto fixture = makePlayer(enabled, options);
            ReleaseLatch release{async.worker};
            auto& legacy = *reference.player;
            auto& player = *fixture.player;
            load(legacy, fixturePath(), timeline);
            load(player, fixturePath(), timeline);
            REQUIRE(commit(player).values() == commit(legacy).values());
            start(legacy);
            start(player);
            sync.log.clear();
            async.log.clear();
            firstEmpty(player, async);
            async.worker.release();
            for (int frame = 1; frame < fixtureFrames; ++frame) {
                waitReady(player, 1);
                drive(legacy, sync);
                drive(player, async);
                REQUIRE(commit(player).values() == commit(legacy).values());
                REQUIRE(commit(player).sourceUs == frame * framePeriodUs);
                REQUIRE(player.v1SnapshotForTest().playing == legacy.v1SnapshotForTest().playing);
            }
            waitReady(player, 0, true);
            drive(legacy, sync);
            drive(player, async);
            const auto a = player.v1SnapshotForTest(), b = legacy.v1SnapshotForTest();
            REQUIRE(a.playing == b.playing && a.decoderEof == b.decoderEof);
            REQUIRE(a.sourceUs == b.sourceUs && a.timelineUs == b.timelineUs);
            REQUIRE(sync.log.at(Point::Present).size() == fixtureFrames - 1);
            REQUIRE(async.log.at(Point::Present).size() == sync.log.at(Point::Present).size());
            onlyWorker(async.log, Point::BeforeReceive);
        }

        for (const bool timeline : {false, true}) {
            Harness harness;
            const int corrupt = AVERROR_INVALIDDATA;
            const int fatal = AVERROR(EIO);
            PumpScript script({{PumpCall::Receive, corrupt}, {PumpCall::ReadVideo, 0, 21},
                {PumpCall::SendPacket, corrupt, 21}, receiveFrame(401, 40),
                receiveFrame(402, 80, 80, 48), receiveAgain, {PumpCall::Read, fatal}});
            auto options = optionsFor(harness, &script);
            options.capacity = 4;
            armBlock(options, harness);
            auto fixture = makePlayer(enabled, options);
            auto& player = *fixture.player;
            ReleaseLatch release{harness.worker};
            load(player, fixturePath(), timeline);
            start(player);
            harness.log.clear();
            script.armed = true;
            firstEmpty(player, harness);
            harness.worker.release();
            waitReady(player, 4);
            drive(player, harness);
            waitReady(player, 1, true);
            REQUIRE(presentTags(harness.log) == std::vector<std::uint64_t>{401});
            const auto first = commit(player);
            REQUIRE(first.width == 64 && first.height == 64 && first.pixels);
            REQUIRE(player.m_frame->sample_aspect_ratio.num == 4 && player.m_frame->crop_right == 2);
            auto reports = harness.log.at(Point::ErrorReported);
            REQUIRE(reports.size() == 2 && !player.v1SnapshotForTest().decoderEof);
            checkError(reports[0], V1ErrorStage::Receive, corrupt, true);
            checkError(reports[1], V1ErrorStage::Send, corrupt, true);
            REQUIRE(player.v1SnapshotForTest().skippedThisTick == 0);
            drive(player, harness);
            const auto second = commit(player);
            REQUIRE(second.width == 80 && second.height == 48 && second.pixels != first.pixels);
            const auto reads = harness.log.at(Point::BeforeRead).size();
            const auto stepUs = player.m_deadline.timelineStepUs(1.0);
            drive(player, harness);
            const auto after = player.v1SnapshotForTest();
            reports = harness.log.at(Point::ErrorReported);
            REQUIRE(reports.size() == 3);
            checkError(reports.back(), V1ErrorStage::Read, fatal, false);
            REQUIRE(!after.decoderEof && commit(player).pixels == second.pixels);
            REQUIRE(harness.log.at(Point::BeforeRead).size() == reads);
            if (timeline) {
                REQUIRE(after.playing && after.regularTimerArmed);
                REQUIRE(after.sourceUs == second.sourceUs + stepUs
                        && after.timelineUs == second.timelineUs + stepUs);
                REQUIRE(harness.log.at(Point::Walk).size() == 1
                        && harness.log.at(Point::MixerStop).empty());
                drive(player, harness);
                REQUIRE(harness.log.at(Point::ErrorReported).size() == 3);
                player.pause();
            } else {
                REQUIRE(!after.playing && after.sourceUs == fixtureFrames * framePeriodUs);
                REQUIRE(!after.regularTimerArmed && harness.log.at(Point::Walk).empty());
                REQUIRE(harness.log.at(Point::MixerStop).size() == 1);
            }
            REQUIRE(script.complete());
            script.armed = false;
            player.seek(240);
            player.performPendingSeek();
            REQUIRE(player.v1SnapshotForTest().cursorUsable && commit(player).sourceUs == 240'000);
        }
    });

    const auto sameHeldState = [](const Snapshot& a, const Snapshot& b) {
        return std::tie(a.sourceUs, a.timelineUs, a.activeEntry, a.playing,
                        a.deadlineNs, a.lastSyncAdjustNs, a.unreachedSyncUs, a.decoderEof,
                        a.skippedThisTick, a.presentationWidth, a.presentationHeight)
            == std::tie(b.sourceUs, b.timelineUs, b.activeEntry, b.playing,
                        b.deadlineNs, b.lastSyncAdjustNs, b.unreachedSyncUs, b.decoderEof,
                        b.skippedThisTick, b.presentationWidth, b.presentationHeight);
    };
    runGate(tally, 13, "player_underflow_holds_frame_and_retries", [&] {
        for (const bool timeline : {false, true}) {
            for (const int retryMs : {1, 5}) {
                Harness sync, async;
                auto legacyOptions = optionsFor(sync);
                auto reference = makePlayer(disabled, legacyOptions);
                auto options = optionsFor(async);
                options.uiRetryMs = retryMs;
                armBlock(options, async);
                auto fixture = makePlayer(enabled, options);
                auto& legacy = *reference.player;
                auto& player = *fixture.player;
                ReleaseLatch release{async.worker};
                load(player, fixturePath(), timeline);
                load(legacy, fixturePath(), timeline);
                start(player, AvSyncMode::Soft);
                start(legacy, AvSyncMode::Soft);
                player.m_avSync.resetGuard(async.now - 300 * ms);
                legacy.m_avSync.resetGuard(sync.now - 300 * ms);
                async.log.clear();
                sync.log.clear();
                for (int acquisition = 1; acquisition <= 2; ++acquisition) {
                    const auto before = player.v1SnapshotForTest();
                    const auto image = commit(player);
                    const auto presentCount = async.log.at(Point::Present).size();
                    const auto scheduleCount = async.log.at(Point::ScheduleRegular).size();
                    const auto armCount = async.log.at(Point::RetryArmed).size();
                    async.now = sync.now = std::max(async.now, before.deadlineNs);
                    drive(player, async);
                    REQUIRE(async.worker.waitFor(acquisition));
                    const auto blocked = player.v1SnapshotForTest();
                    REQUIRE(blocked.retryArmed && !blocked.regularTimerArmed && blocked.reserved == 1);
                    REQUIRE(sameHeldState(before, blocked) && commit(player).pixels == image.pixels);
                    player.driveV1TickForTest(Tick::Retry, blocked.retryTicket);
                    const auto nextArm = player.v1SnapshotForTest();
                    REQUIRE(nextArm.retryArmed && nextArm.retryTicket != blocked.retryTicket);
                    REQUIRE(sameHeldState(before, nextArm) && commit(player).pixels == image.pixels);
                    const auto fired = async.log.at(Point::RetryFired).size();
                    player.driveV1TickForTest(Tick::Retry, blocked.retryTicket);
                    REQUIRE(async.log.at(Point::RetryFired).size() == fired);
                    REQUIRE(player.v1SnapshotForTest().retryTicket == nextArm.retryTicket);
                    const auto arms = async.log.at(Point::RetryArmed);
                    REQUIRE(arms.size() == armCount + 2);
                    REQUIRE(arms[armCount].delayMs == retryMs && arms.back().delayMs == retryMs);
                    REQUIRE(arms[armCount].timerToken != arms.back().timerToken);
                    for (const auto point : {Point::Walk, Point::MixerStop, Point::SyncUnreached})
                        REQUIRE(async.log.at(point).empty());
                    REQUIRE(async.log.at(Point::Present).size() == presentCount);
                    REQUIRE(async.log.at(Point::ScheduleRegular).size() == scheduleCount);
                    const std::int64_t delta = acquisition == 1 ? 11 * ms : 94 * ms;
                    const std::int64_t completed = async.now + delta;
                    async.audibleUs = sync.audibleUs = (acquisition + 1) * framePeriodUs + 13'000;
                    bool enteredDecode = false;
                    sync.onEvent = [&](const Event& event) {
                        if (event.point == Point::BeforeRead && !enteredDecode) {
                            enteredDecode = true;
                            sync.now = completed;
                        }
                    };
                    async.worker.release(acquisition);
                    waitReady(player, 1);
                    async.now = completed;
                    drive(legacy, sync);
                    sync.onEvent = {};
                    drive(player, async);
                    REQUIRE(enteredDecode && commit(player).values() == commit(legacy).values());
                    REQUIRE(sameHeldState(player.v1SnapshotForTest(), legacy.v1SnapshotForTest()));
                    const auto a = async.log.at(Point::ScheduleRegular);
                    const auto b = sync.log.at(Point::ScheduleRegular);
                    REQUIRE(a.size() == scheduleCount + 1 && !b.empty());
                    REQUIRE(a.back().delayMs == b.back().delayMs);
                }
                async.worker.release(3);
                waitReady(player, 1);
                sync.now = async.now;
                drive(player, async);
                drive(legacy, sync);
                REQUIRE(commit(player).values() == commit(legacy).values());
                REQUIRE(sameHeldState(player.v1SnapshotForTest(), legacy.v1SnapshotForTest()));
                REQUIRE(async.log.at(Point::ScheduleRegular).back().delayMs
                        == sync.log.at(Point::ScheduleRegular).back().delayMs);
                drive(player, async);
                const auto staleTicket = player.v1SnapshotForTest().retryTicket;
                REQUIRE(player.v1SnapshotForTest().retryArmed);
                // Pause invalidates the ticket and can wait on the reserved decode.
                JoinThread controller{std::thread([&] {
                    async.log.waitFor(Point::Quiescing, 1);
                    async.worker.release();
                })};
                player.pause();
                const auto polls = async.log.at(Point::Pop).size();
                player.driveV1TickForTest(Tick::Retry, staleTicket);
                REQUIRE(async.log.at(Point::Pop).size() == polls);
                REQUIRE(!player.v1SnapshotForTest().retryArmed);
            }
        }

        Harness harness;
        auto options = optionsFor(harness);
        armBlock(options, harness);
        auto fixture = makePlayer(enabled, options);
        auto& player = *fixture.player;
        ReleaseLatch release{harness.worker};
        load(player, fixturePath(), true);
        start(player, AvSyncMode::Full);
        firstEmpty(player, harness);
        harness.worker.release(1);
        waitReady(player, 1);
        drive(player, harness);
        player.m_timelinePositionUs += 3 * framePeriodUs;
        harness.audibleUs = 360'000;
        drive(player, harness);
        const auto held = player.v1SnapshotForTest();
        REQUIRE(held.retryArmed && held.skippedThisTick == 0 && held.unreachedSyncUs == 0);
        REQUIRE(harness.log.at(Point::SyncUnreached).empty());
        const auto before = harness.log.at(Point::Present).size();
        harness.worker.release(2);
        REQUIRE(harness.worker.waitFor(3));
        waitReady(player, 1);
        drive(player, harness);
        REQUIRE(player.v1SnapshotForTest().retryArmed);
        REQUIRE(harness.log.at(Point::Present).size() == before);
        REQUIRE(harness.log.at(Point::SyncUnreached).empty());
        harness.worker.release();
        for (int retries = 0; retries < 8 && player.v1SnapshotForTest().retryArmed; ++retries) {
            waitReady(player, 1);
            drive(player, harness);
        }
        REQUIRE(!player.v1SnapshotForTest().retryArmed && player.v1SnapshotForTest().skippedThisTick == 0);
        REQUIRE(harness.log.at(Point::SyncUnreached).empty());
    });

    const auto eventIndex = [](const std::vector<Event>& events, Point point,
                               std::size_t from = 0) {
        for (std::size_t i = from; i < events.size(); ++i) {
            if (events[i].point == point)
                return i;
        }
        return events.size();
    };
    const auto isDecoderCall = [](Point point) {
        return point == Point::BeforeRead || point == Point::BeforeSend
            || point == Point::BeforeReceive || point == Point::BeforeTransfer
            || point == Point::BeforeCopyProps;
    };
    const auto checkBarrier = [&](const Log& log, Point operation) {
        const auto events = log.entries();
        const auto quiescing = eventIndex(events, Point::Quiescing);
        const auto idle = eventIndex(events, Point::Idle, quiescing);
        const auto exclusiveCall = eventIndex(events, operation, idle);
        REQUIRE(quiescing < idle && idle < exclusiveCall && exclusiveCall < events.size());
        REQUIRE(events[exclusiveCall].thread == owner);
        for (std::size_t i = idle + 1; i < events.size(); ++i) {
            REQUIRE(events[i].point != Point::EpochStart);
            if (isDecoderCall(events[i].point) || events[i].point == Point::BeforeFlush)
                REQUIRE(events[i].thread == owner);
        }
    };
    const auto releaseOnQuiesce = [](Harness& harness) {
        const auto nextQuiesce = harness.log.at(Point::Quiescing).size() + 1;
        return std::thread([&harness, nextQuiesce] {
            harness.log.waitFor(Point::Quiescing, nextQuiesce);
            harness.worker.release();
        });
    };
    const auto checkNoCarry = [](const Snapshot& state) {
        REQUIRE(!state.activeEpoch && state.queued == 0 && state.reserved == 0);
        REQUIRE(state.handedBack == 0 && !state.hasLookahead && !state.terminal);
        REQUIRE(!state.pendingPacket && !state.demuxEof && !state.drainAccepted);
    };
    const auto enableCatchup = [](VideoPlayer& player, Harness& harness, std::int64_t audioUs) {
        player.m_avSync.resetGuard(harness.now - 300 * ms);
        harness.audibleUs = audioUs;
    };

    runGate(tally, 14, "player_seek_stop_and_restart_epoch_parity", [&] {
        Harness sync, async;
        auto reference = makePlayer(disabled, optionsFor(sync));
        auto options = optionsFor(async);
        armBlock(options, async);
        int tailAttempt = 0;
        bool forceTail = false;
        options.seekFrame = [&](AVFormatContext* format, int stream, std::int64_t pts, int flags) {
            if (forceTail)
                ++tailAttempt;
            return av_seek_frame(format, stream, pts, flags);
        };
        options.readFrame = [&](AVFormatContext* format, AVPacket* packet) {
            // Make the first successful seek land at an empty tail. The second
            // seek and its prime use the actual fixture and demuxer.
            return std::this_thread::get_id() == owner && forceTail && tailAttempt == 1
                ? AVERROR_EOF : av_read_frame(format, packet);
        };
        auto fixture = makePlayer(enabled, options);
        auto& player = *fixture.player;
        auto& legacy = *reference.player;
        ReleaseLatch release{async.worker};
        const auto first = entryFor(fixturePath());
        const auto second = entryFor(fixturePath(false, true), first.timelineEnd);
        player.setSequence({first, second});
        legacy.setSequence({first, second});
        start(player);
        start(legacy);
        firstEmpty(player, async);
        async.worker.release(2);
        waitReady(player, 2);
        REQUIRE(async.worker.waitFor(3));
        const auto admitted = player.v1SnapshotForTest();
        player.seek(240);
        legacy.seek(240);
        async.log.clear();
        for (int frame = 1; frame <= 2; ++frame) {
            player.driveV1TickForTest(Tick::PendingSeekWindow);
            legacy.driveV1TickForTest(Tick::PendingSeekWindow);
            const auto state = player.v1SnapshotForTest();
            REQUIRE(commit(player).values() == commit(legacy).values());
            REQUIRE(state.sourceUs == frame * framePeriodUs && state.skippedThisTick == 0);
            REQUIRE(state.pendingSeek && state.activeEpoch == admitted.activeEpoch);
            REQUIRE(!state.retryArmed && !state.regularTimerArmed);
        }
        const auto held = commit(player);
        player.driveV1TickForTest(Tick::PendingSeekWindow);
        REQUIRE(commit(player).values() == held.values());
        REQUIRE(async.log.at(Point::WouldBlock).size() == 1);
        REQUIRE(async.log.at(Point::EpochStart).empty() && async.log.at(Point::RetryArmed).empty());
        REQUIRE(async.log.at(Point::ScheduleRegular).empty() && async.log.at(Point::Quiescing).empty());

        // Clear the precise request via the real seek, then use a distinct
        // preview request so its cross-file rejection cannot become precise.
        {
            JoinThread controller{releaseOnQuiesce(async)};
            player.performPendingSeek();
        }
        legacy.performPendingSeek();
        checkBarrier(async.log, Point::BeforeSeek);
        checkNoCarry(player.v1SnapshotForTest());
        REQUIRE(!sameCursor(admitted.cursor, player.v1SnapshotForTest().cursor));
        REQUIRE(commit(player).values() == commit(legacy).values());
        REQUIRE(commit(player).sourceUs == 240'000);

        drive(player, async);
        waitReady(player, 1);
        if (player.v1SnapshotForTest().retryArmed)
            drive(player, async);
        drive(legacy, sync);
        REQUIRE(commit(player).values() == commit(legacy).values());
        waitReady(player, 2);
        const auto beforePreview = player.v1SnapshotForTest();
        player.previewSeek(1360);
        legacy.previewSeek(1360);
        async.log.clear();
        player.performPendingSeek();
        legacy.performPendingSeek();
        const auto afterPreview = player.v1SnapshotForTest();
        REQUIRE(!afterPreview.pendingSeek && afterPreview.activeEpoch == beforePreview.activeEpoch);
        REQUIRE(sameCursor(afterPreview.cursor, beforePreview.cursor));
        REQUIRE(afterPreview.queued >= beforePreview.queued);
        REQUIRE(async.log.at(Point::BeforeSeek).empty() && async.log.at(Point::Quiescing).empty());
        drive(player, async);
        drive(legacy, sync);
        REQUIRE(commit(player).values() == commit(legacy).values());
        REQUIRE(commit(player).sourceUs == 320'000);

        waitReady(player, 2);
        const auto beforePause = player.v1SnapshotForTest();
        player.pause();
        legacy.pause();
        REQUIRE(player.v1SnapshotForTest().handedBack >= 2);
        start(player);
        start(legacy);
        drive(player, async);
        drive(legacy, sync);
        const auto resumed = player.v1SnapshotForTest();
        REQUIRE(resumed.activeEpoch && resumed.activeEpoch != beforePause.activeEpoch);
        REQUIRE(sameCursor(resumed.cursor, beforePause.cursor));
        REQUIRE(commit(player).values() == commit(legacy).values());
        REQUIRE(commit(player).sourceUs == 360'000);

        player.stop();
        legacy.stop();
        checkNoCarry(player.v1SnapshotForTest());
        REQUIRE(commit(player).values() == commit(legacy).values());
        REQUIRE(commit(player).timelineUs == 0 && !player.v1SnapshotForTest().playing);
        for (auto* subject : {&player, &legacy}) {
            subject->previewSeek(120);
            subject->performPendingSeek();
            subject->stepForward();
        }
        REQUIRE(commit(player).values() == commit(legacy).values());
        REQUIRE(commit(player).sourceUs == 160'000);
        start(player);
        start(legacy);
        drive(player, async);
        waitReady(player, 1);
        if (player.v1SnapshotForTest().retryArmed)
            drive(player, async);
        drive(legacy, sync);
        REQUIRE(commit(player).values() == commit(legacy).values());
        REQUIRE(player.v1SnapshotForTest().activeEpoch != resumed.activeEpoch);

        player.pause();
        legacy.pause();
        async.log.clear();
        forceTail = true;
        REQUIRE(player.seekInternal(player.m_durationUs, true, true));
        forceTail = false;
        REQUIRE(legacy.seekInternal(legacy.m_durationUs, true, true));
        REQUIRE(commit(player).values() == commit(legacy).values());
        const auto nearTail = async.log.at(Point::BeforeSeek);
        REQUIRE(tailAttempt == 2 && nearTail.size() == 2);
        REQUIRE(!nearTail[0].tailSeek && nearTail[1].tailSeek);
        REQUIRE(async.log.at(Point::BeforeFlush).size() == 2);
        REQUIRE(async.log.at(Point::EpochStart).empty());

        for (const bool failTail : {false, true}) {
            Harness harness;
            const int code = failTail ? AVERROR(EIO) : AVERROR(EACCES);
            bool inject = false;
            int attempt = 0;
            bool oldPacketReleasedBeforeSeek = false;
            PumpScript script({receiveFrame(141, 40), receiveFrame(142, 80), receiveAgain,
                               {PumpCall::ReadVideo, 0, 43}, {PumpCall::SendPacket, again, 43},
                               receiveFrame(143, 160, 80, 48)});
            auto failureOptions = optionsFor(harness, &script);
            armBlock(failureOptions, harness);
            failureOptions.seekFrame = [&](AVFormatContext* format, int stream,
                                            std::int64_t pts, int flags) {
                if (inject) {
                    script.armed = false;
                    if (attempt == 0)
                        oldPacketReleasedBeforeSeek = script.packetRefs.live == 0;
                    if (++attempt == (failTail ? 2 : 1))
                        return code;
                }
                return av_seek_frame(format, stream, pts, flags);
            };
            failureOptions.readFrame = [&](AVFormatContext* format, AVPacket* packet) {
                if (std::this_thread::get_id() == owner && inject && failTail && attempt == 1)
                    return AVERROR_EOF;
                return script.read(format, packet);
            };
            int positions = 0;
            auto subject = makePlayer(enabled, failureOptions);
            auto& failing = *subject.player;
            ReleaseLatch failureRelease{harness.worker};
            load(failing, fixturePath(), true);
            start(failing, AvSyncMode::Full);
            script.armed = true;
            firstEmpty(failing, harness);
            harness.worker.release(3);
            waitReady(failing, 3);
            drive(failing, harness);
            enableCatchup(failing, harness, 145'000);
            drive(failing, harness);
            REQUIRE(failing.v1SnapshotForTest().hasLookahead && script.complete());
            REQUIRE(commit(failing).width == 64 && commit(failing).height == 64);
            REQUIRE(harness.worker.waitFor(4) && script.packetRefs.live == 1);
            const auto previous = failing.v1SnapshotForTest();
            const auto previousCommit = commit(failing);
            const auto image = failing.m_currentFrameImage;
            const auto mixerPosition = failing.m_mixer->masterClockUs();
            QObject::connect(&failing, &VideoPlayer::positionChanged, &failing,
                             [&](double) { ++positions; });
            harness.log.clear();
            inject = true;
            {
                JoinThread controller{releaseOnQuiesce(harness)};
                REQUIRE(!failing.seekToTimelineUs(failTail ? failing.m_durationUs : 240'000, true));
            }
            inject = false;
            checkBarrier(harness.log, Point::BeforeSeek);
            const auto failed = failing.v1SnapshotForTest();
            checkNoCarry(failed);
            REQUIRE(oldPacketReleasedBeforeSeek && script.packetRefs.live == 0);
            REQUIRE(!failed.cursorUsable && !failed.decoderEof);
            REQUIRE(!failed.playing && !failed.retryArmed && !failed.regularTimerArmed);
            REQUIRE(commit(failing).values() == previousCommit.values());
            REQUIRE(failing.m_currentFrameImage == image && positions == 0);
            REQUIRE(failing.m_mixer->masterClockUs() == mixerPosition && !failing.m_mixer->isPlaying());
            REQUIRE(harness.log.at(Point::MixerStop).size() == 1);
            REQUIRE(harness.log.at(Point::BeforeFlush).size() == (failTail ? 1u : 0u));
            const auto seekEvents = harness.log.entries();
            const auto initial = eventIndex(seekEvents, Point::BeforeSeek);
            const auto last = failTail ? eventIndex(seekEvents, Point::BeforeSeek, initial + 1) : initial;
            REQUIRE(last < eventIndex(seekEvents, Point::SeekFailed));
            REQUIRE(eventIndex(seekEvents, Point::BeforeFlush, last) == seekEvents.size());
            if (failTail)
                REQUIRE(eventIndex(seekEvents, Point::BeforeFlush, initial) < last);
            const auto failures = harness.log.at(Point::SeekFailed);
            REQUIRE(attempt == (failTail ? 2 : 1) && failures.size() == 1);
            REQUIRE(failures[0].thread == owner && failures[0].resultCode == code);
            REQUIRE(failures[0].tailSeek == failTail);
            harness.log.clear();
            failing.m_lastPlayCallTimer.invalidate();
            {
                QScopedValueRollback<AudioMixer*> noDevice(failing.m_mixer, nullptr);
                failing.play();
            }
            failing.driveV1TickForTest(Tick::Regular);
            failing.driveV1TickForTest(Tick::Retry, previous.retryTicket);
            REQUIRE(failing.nextDecodedSourceUsForTest() == -1);
            REQUIRE(!failing.v1SnapshotForTest().playing && positions == 0);
            REQUIRE(harness.log.at(Point::EpochStart).empty() && harness.log.at(Point::Present).empty());
            for (const auto& event : harness.log.entries())
                REQUIRE(!isDecoderCall(event.point) && event.point != Point::BeforeSeek);

            if (failTail)
                failing.setSequence({entryFor(fixturePath(false, true))});
            else
                REQUIRE(failing.seekToTimelineUs(240'000, true));
            const auto recovered = failing.v1SnapshotForTest();
            REQUIRE(recovered.cursorUsable && !recovered.playing);
            REQUIRE(!sameCursor(previous.cursor, recovered.cursor));
            checkNoCarry(recovered);
            harness.log.clear();
            start(failing);
            drive(failing, harness);
            waitReady(failing, 1);
            if (failing.v1SnapshotForTest().retryArmed)
                drive(failing, harness);
            REQUIRE(failing.v1SnapshotForTest().activeEpoch != previous.activeEpoch);
            REQUIRE(commit(failing).sourceUs == (failTail ? 40'000 : 280'000));
            REQUIRE(presentTags(harness.log).empty());
        }
    });

    runGate(tally, 15, "player_catchup_successor_lookahead_parity", [&] {
        struct CatchupCase {
            std::int64_t audibleUs;
            int skips;
            std::int64_t committedUs;
            std::int64_t nextUs;
            bool gap = false;
        };
        const auto gapPath = directory.filePath(QStringLiteral("catchup-gap.mkv"));
        writeFixture(gapPath, false, 7, true);
        const CatchupCase cases[] = {
            {145'000, 1, 120'000, 160'000},
            {145'000, 0, 80'000, 160'000, true},
            {290'000, 2, 160'000, 200'000},
        };
        for (const auto& scenario : cases) {
            Harness sync, async;
            const auto path = scenario.gap ? gapPath : fixturePath();
            auto reference = makePlayer(disabled, optionsFor(sync));
            auto options = optionsFor(async);
            armBlock(options, async);
            auto fixture = makePlayer(enabled, options);
            auto& legacy = *reference.player;
            auto& player = *fixture.player;
            ReleaseLatch release{async.worker};
            load(legacy, path, true);
            load(player, path, true);
            start(legacy, AvSyncMode::Full);
            start(player, AvSyncMode::Full);
            firstEmpty(player, async);
            async.worker.release();
            waitReady(player, 3);
            drive(legacy, sync);
            drive(player, async);
            REQUIRE(commit(player).values() == commit(legacy).values());
            REQUIRE(commit(player).timelineUs == 40'000);
            waitReady(player, 3);

            enableCatchup(legacy, sync, scenario.audibleUs);
            enableCatchup(player, async, scenario.audibleUs);
            sync.log.clear();
            async.log.clear();
            drive(legacy, sync);
            drive(player, async);
            const auto a = player.v1SnapshotForTest(), b = legacy.v1SnapshotForTest();
            REQUIRE(a.skippedThisTick == scenario.skips && b.skippedThisTick == scenario.skips);
            REQUIRE(a.hasLookahead == scenario.gap && b.hasLookahead == scenario.gap);
            REQUIRE(commit(player).values() == commit(legacy).values());
            REQUIRE(a.sourceUs == scenario.committedUs && a.timelineUs == scenario.committedUs);
            REQUIRE(a.deadlineNs == b.deadlineNs && a.lastSyncAdjustNs == b.lastSyncAdjustNs);
            if (scenario.skips)
                REQUIRE(a.deadlineNs == async.now + framePeriodUs * 1000LL);
            REQUIRE(async.log.at(Point::Present).size() == 1 && sync.log.at(Point::Present).size() == 1);
            sync.audibleUs.reset();
            async.audibleUs.reset();
            waitReady(player, 2);
            const auto pops = async.log.at(Point::Pop).size();
            drive(legacy, sync);
            drive(player, async);
            REQUIRE(commit(player).values() == commit(legacy).values());
            REQUIRE(commit(player).sourceUs == scenario.nextUs && commit(player).timelineUs == scenario.nextUs);
            REQUIRE(!player.v1SnapshotForTest().hasLookahead && !legacy.v1SnapshotForTest().hasLookahead);
            if (scenario.gap)
                REQUIRE(async.log.at(Point::Pop).size() == pops);
            drive(legacy, sync);
            drive(player, async);
            REQUIRE(commit(player).values() == commit(legacy).values());
            REQUIRE(commit(player).timelineUs == scenario.nextUs + framePeriodUs);
            REQUIRE(async.log.at(Point::Present).size() == 3 && sync.log.at(Point::Present).size() == 3);
        }

        Harness async;
        auto options = optionsFor(async);
        options.capacity = 1;
        armBlock(options, async);
        auto fixture = makePlayer(enabled, options);
        auto& player = *fixture.player;
        ReleaseLatch release{async.worker};
        load(player, fixturePath(), true);
        start(player, AvSyncMode::Full);
        firstEmpty(player, async);
        async.worker.release();
        waitReady(player, 1);
        drive(player, async);
        enableCatchup(player, async, 290'000);
        async.log.clear();
        for (int index = 2; index <= 4; ++index) {
            waitReady(player, 1);
            drive(player, async);
            const auto state = player.v1SnapshotForTest();
            REQUIRE(state.activeEpoch && state.skippedThisTick == 0 && !state.hasLookahead);
            REQUIRE(state.sourceUs == index * framePeriodUs && state.timelineUs == state.sourceUs);
        }
        REQUIRE(async.log.at(Point::Present).size() == 3);
        REQUIRE(async.log.at(Point::Pop).size() == 3);
        onlyWorker(async.log, Point::Publish);
    });

    runGate(tally, 16, "player_catchup_empty_error_and_eof_keep_candidate", [&] {
        enum class Successor { Empty, Allocation, Recoverable, Terminal, Eof, Handoff };
        for (auto scenario : {Successor::Empty, Successor::Allocation, Successor::Recoverable,
                              Successor::Terminal, Successor::Eof, Successor::Handoff}) {
            Harness harness;
            const int corrupt = AVERROR_INVALIDDATA;
            const int fatal = AVERROR(EIO);
            std::vector<PumpAction> sequence{receiveFrame(161, 40), receiveFrame(162, 80)};
            switch (scenario) {
            case Successor::Empty:
                sequence.push_back(receiveFrame(163, 120));
                break;
            case Successor::Allocation:
                break;
            case Successor::Recoverable:
                sequence.insert(sequence.end(), {{PumpCall::Receive, corrupt},
                    {PumpCall::ReadVideo, 0, 44}, {PumpCall::SendPacket, 0, 44}, receiveFrame(163, 120)});
                break;
            case Successor::Terminal:
            case Successor::Handoff:
                sequence.insert(sequence.end(), {receiveAgain, {PumpCall::Read, fatal}});
                break;
            case Successor::Eof:
                sequence.insert(sequence.end(), {receiveAgain, readEof, sendDrain, receiveEof});
                break;
            }
            PumpScript script(std::move(sequence));
            auto options = optionsFor(harness, &script);
            options.capacity = 4;
            armBlock(options, harness);
            std::atomic<int> failedAllocations{0};
            if (scenario == Successor::Allocation) {
                options.allocFrame = [&]() -> AVFrame* {
                    if (script.armed && script.position >= 2) {
                        ++failedAllocations;
                        return nullptr;
                    }
                    return av_frame_alloc();
                };
            }
            auto fixture = makePlayer(enabled, options);
            auto& player = *fixture.player;
            ReleaseLatch release{harness.worker};
            load(player, fixturePath(), true);
            start(player, AvSyncMode::Full);
            script.armed = true;
            firstEmpty(player, harness);
            harness.worker.release(2);
            waitReady(player, 2);
            drive(player, harness);
            REQUIRE(commit(player).timelineUs == 40'000);
            REQUIRE(harness.worker.waitFor(3));
            const bool terminal = scenario == Successor::Allocation || scenario == Successor::Terminal
                || scenario == Successor::Handoff || scenario == Successor::Eof;
            if (terminal) {
                harness.worker.release(3);
                waitReady(player, 1, true);
            } else if (scenario == Successor::Recoverable) {
                harness.worker.release(4);
                waitReady(player, 3);
            }

            enableCatchup(player, harness, 240'000);
            harness.log.clear();
            drive(player, harness);
            const auto candidate = commit(player);
            const auto afterProbe = player.v1SnapshotForTest();
            REQUIRE(afterProbe.activeEpoch && afterProbe.skippedThisTick == 0);
            REQUIRE(!afterProbe.decoderEof && !afterProbe.retryArmed && !afterProbe.hasLookahead);
            REQUIRE(candidate.sourceUs == 80'000 && candidate.timelineUs == 80'000);
            REQUIRE(harness.log.at(Point::Present).size() == 1);
            REQUIRE(presentTags(harness.log) == std::vector<std::uint64_t>{162});
            auto errors = harness.log.at(Point::ErrorReported);
            if (scenario == Successor::Recoverable) {
                REQUIRE(errors.size() == 1 && afterProbe.queued == 1);
                checkError(errors[0], V1ErrorStage::Receive, corrupt, true);
            } else {
                REQUIRE(errors.empty());
            }
            harness.audibleUs.reset();

            if (!terminal) {
                if (scenario == Successor::Empty) {
                    REQUIRE(afterProbe.queued == 0 && afterProbe.reserved == 1);
                    harness.worker.release(3);
                    waitReady(player, 1);
                }
                drive(player, harness);
                REQUIRE(presentTags(harness.log) == std::vector<std::uint64_t>{162, 163});
                REQUIRE(commit(player).timelineUs == 120'000);
                REQUIRE(harness.log.at(Point::ErrorReported).size() == errors.size());
            } else {
                REQUIRE(afterProbe.terminal && afterProbe.queued == 0);
                const auto beforePrimary = harness.log.entries().size();
                if (scenario == Successor::Handoff) {
                    int positions = 0;
                    const auto image = player.m_currentFrameImage;
                    const auto signal = QObject::connect(&player, &VideoPlayer::positionChanged, &player,
                                                         [&](double) { ++positions; });
                    const auto result = player.nextDecodedSourceUsForTest();
                    QObject::disconnect(signal);
                    REQUIRE(result == -1 && positions == 0);
                    REQUIRE(commit(player).values() == candidate.values() && player.m_currentFrameImage == image);
                    const auto handoff = player.v1SnapshotForTest();
                    REQUIRE(handoff.playing && !handoff.activeEpoch && handoff.terminal && !handoff.decoderEof);
                    REQUIRE(sameCursor(handoff.cursor, afterProbe.cursor));
                    const auto events = harness.log.at(Point::Handoff);
                    REQUIRE(std::any_of(events.begin(), events.end(), [](const Event& event) {
                        return event.pollKind == V1PollKind::Error;
                    }));
                }

                drive(player, harness);
                REQUIRE(commit(player).pixels == candidate.pixels);
                REQUIRE(harness.log.at(Point::Present).size() == 1);
                const auto observed = player.v1SnapshotForTest();
                errors = harness.log.at(Point::ErrorReported);
                if (scenario == Successor::Eof) {
                    REQUIRE(observed.decoderEof && errors.empty() && script.acceptedDrains == 1);
                } else {
                    REQUIRE(!observed.decoderEof && errors.size() == 1);
                    if (scenario == Successor::Allocation) {
                        REQUIRE(failedAllocations == 1);
                        checkError(errors[0], V1ErrorStage::FrameAllocation, AVERROR(ENOMEM), false);
                    } else {
                        checkError(errors[0], V1ErrorStage::Read, fatal, false);
                    }
                    if (scenario == Successor::Handoff) {
                        const auto epochs = harness.log.at(Point::EpochStart);
                        REQUIRE(epochs.size() == 1 && epochs[0].epoch != *afterProbe.activeEpoch);
                        REQUIRE(sameCursor(epochs[0].cursor, afterProbe.cursor));
                    }
                }
                const auto events = harness.log.entries();
                for (std::size_t i = beforePrimary; i < events.size(); ++i)
                    REQUIRE(!isDecoderCall(events[i].point) && events[i].point != Point::BeforeSeek);
            }
            REQUIRE(script.complete());
        }
    });

    runGate(tally, 17, "player_hot_swap_and_nonforward_barriers", [&] {
        {
            Harness sync, async;
            auto reference = makePlayer(disabled, optionsFor(sync));
            auto options = optionsFor(async);
            armBlock(options, async);
            auto fixture = makePlayer(enabled, options);
            auto& player = *fixture.player;
            auto& legacy = *reference.player;
            ReleaseLatch release{async.worker};
            const auto first = entryFor(fixturePath(), 0, 0.32);
            const auto second = entryFor(fixturePath(false, true), 0.32, 0.32);
            auto third = entryFor(second.filePath, 0.64, 0.92);
            third.clipIn = 0.60;
            third.timelineEnd = 0.96;
            third.sourceClipIndex = 2;
            for (auto* subject : {&player, &legacy})
                subject->setSequence({first, second, third});
            start(player);
            start(legacy);
            firstEmpty(player, async);
            async.worker.release();
            const auto forwardFrame = [&] {
                drive(player, async);
                if (player.v1SnapshotForTest().retryArmed) {
                    waitReady(player, 1);
                    drive(player, async);
                }
                drive(legacy, sync);
                REQUIRE(commit(player).values() == commit(legacy).values());
                REQUIRE(player.v1SnapshotForTest().activeEpoch);
            };
            for (int frame = 1; frame <= 7; ++frame) {
                forwardFrame();
                REQUIRE(commit(player).entry == 0 && commit(player).sourceUs == frame * framePeriodUs);
            }
            waitReady(player, 2);
            const auto old = player.v1SnapshotForTest();
            const auto* warm = player.acquireDecoderForClip(second);
            REQUIRE(warm && warm->codecCtx);
            const auto* incoming = warm->codecCtx;
            legacy.clearAllPoolDecoders();
            // Keep the control cold through the cut tick's preroll check.
            legacy.m_prerolledEntryIdx = 1;
            async.log.clear();
            const auto cut = [&](VideoPlayer& subject, Harness& harness) {
                // Suppress the boundary's physical audio startup.
                QScopedValueRollback<AudioMixer*> noDevice(subject.m_mixer, nullptr);
                drive(subject, harness);
            };
            cut(player, async);
            cut(legacy, sync);
            checkBarrier(async.log, Point::BeforePrimarySwap);
            const auto cross = async.log.entries();
            const auto swap = eventIndex(cross, Point::BeforePrimarySwap);
            const auto seek = eventIndex(cross, Point::BeforeSeek, swap);
            const auto flush = eventIndex(cross, Point::BeforeFlush, seek);
            REQUIRE(swap < seek && seek < flush && flush < cross.size());
            REQUIRE(player.m_codecCtx == incoming);
            REQUIRE(!sameCursor(old.cursor, player.v1SnapshotForTest().cursor));
            checkNoCarry(player.v1SnapshotForTest());
            REQUIRE(commit(player).entry == 1 && commit(player).values() == commit(legacy).values());
            for (int frame = 1; frame <= 7; ++frame) {
                forwardFrame();
                REQUIRE(commit(player).entry == 1 && commit(player).sourceUs == frame * framePeriodUs);
            }
            waitReady(player, 2);
            const auto beforeSameFile = player.v1SnapshotForTest();
            async.log.clear();
            cut(player, async);
            cut(legacy, sync);
            checkBarrier(async.log, Point::BeforeSeek);
            REQUIRE(async.log.at(Point::BeforePrimarySwap).empty() && player.m_codecCtx == incoming);
            REQUIRE(!sameCursor(beforeSameFile.cursor, player.v1SnapshotForTest().cursor));
            REQUIRE(commit(player).entry == 2 && commit(player).sourceUs == 600'000);
            REQUIRE(commit(player).values() == commit(legacy).values());
            forwardFrame();
            forwardFrame();
            const auto beforeReverse = player.v1SnapshotForTest();
            async.log.clear();
            for (auto* subject : {&player, &legacy}) {
                QScopedValueRollback<AudioMixer*> noDevice(subject->m_mixer, nullptr);
                subject->setPlaybackSpeed(-1.0);
            }
            REQUIRE(!player.v1SnapshotForTest().activeEpoch);
            drive(player, async);
            drive(legacy, sync);
            REQUIRE(commit(player).values() == commit(legacy).values());
            REQUIRE(commit(player).sourceUs == beforeReverse.sourceUs - framePeriodUs);
            REQUIRE(async.log.at(Point::EpochStart).empty());
            checkBarrier(async.log, Point::BeforeSeek);
            for (auto* subject : {&player, &legacy}) {
                QScopedValueRollback<AudioMixer*> noDevice(subject->m_mixer, nullptr);
                subject->setPlaybackSpeed(1.0);
            }
            forwardFrame();
            REQUIRE(player.v1SnapshotForTest().activeEpoch != beforeReverse.activeEpoch);
        }

        {
            Harness harness;
            PumpScript script({receiveFrame(171, 40), receiveFrame(172, 80)});
            auto options = optionsFor(harness, &script);
            armBlock(options, harness);
            const AVCodecContext* incoming = nullptr;
            constexpr AVPixelFormat oldPreferred = AV_PIX_FMT_D3D11;
            constexpr AVPixelFormat newPreferred = AV_PIX_FMT_VAAPI;
            options.formatForBinding = [&](const AVCodecContext* codec) -> std::optional<AVPixelFormat> {
                return codec == incoming ? newPreferred : oldPreferred;
            };
            auto fixture = makePlayer(enabled, options);
            auto& player = *fixture.player;
            ReleaseLatch release{harness.worker};
            const auto first = entryFor(fixturePath(), 0, 0.32);
            const auto second = entryFor(fixturePath(false, true), 0.32, 0.32);
            player.setSequence({first, second});
            auto* outgoing = player.m_codecCtx;
            REQUIRE(outgoing && outgoing->opaque && outgoing->get_format);
            const auto* oldBinding = outgoing->opaque;
            const auto* target = player.acquireDecoderForClip(second);
            REQUIRE(target && target->codecCtx);
            incoming = target->codecCtx;
            REQUIRE(incoming != outgoing);
            start(player);
            script.armed = true;
            firstEmpty(player, harness);
            harness.worker.release(2);
            waitReady(player, 2);
            REQUIRE(harness.worker.waitFor(3));
            const auto before = player.v1SnapshotForTest();
            harness.log.clear();
            bool promoted;
            {
                JoinThread controller{releaseOnQuiesce(harness)};
                promoted = player.tryPromotePoolDecoderTo(1);
            }
            REQUIRE(promoted && player.m_codecCtx == incoming);
            checkBarrier(harness.log, Point::FormatRebound);
            const auto rebound = harness.log.at(Point::FormatRebound);
            REQUIRE(rebound.size() == 2);
            const auto events = harness.log.entries();
            const auto firstRebound = eventIndex(events, Point::FormatRebound);
            const auto secondRebound = eventIndex(events, Point::FormatRebound, firstRebound + 1);
            const auto swap = eventIndex(events, Point::BeforePrimarySwap);
            REQUIRE(firstRebound < secondRebound && secondRebound < swap && swap < events.size());
            REQUIRE(harness.log.at(Point::Handoff).empty());
            REQUIRE(outgoing->opaque == oldBinding && player.m_codecCtx->opaque != oldBinding);
            for (const auto& event : rebound) {
                REQUIRE(event.thread == owner);
                REQUIRE((event.codec == outgoing && event.formatBinding == oldBinding)
                        || (event.codec == incoming && event.formatBinding == player.m_codecCtx->opaque));
            }
            REQUIRE(rebound[0].codec != rebound[1].codec);
            const AVPixelFormat offers[] = {AV_PIX_FMT_YUV420P, newPreferred, oldPreferred, AV_PIX_FMT_NONE};
            const AVPixelFormat fallback[] = {AV_PIX_FMT_NV12, AV_PIX_FMT_YUV420P, AV_PIX_FMT_NONE};
            REQUIRE(outgoing->get_format && player.m_codecCtx->get_format);
            REQUIRE(outgoing->get_format(outgoing, offers) == oldPreferred);
            REQUIRE(player.m_codecCtx->get_format(player.m_codecCtx, offers) == newPreferred);
            REQUIRE(outgoing->get_format(outgoing, fallback) == AV_PIX_FMT_NV12);
            REQUIRE(player.m_codecCtx->get_format(player.m_codecCtx, fallback) == AV_PIX_FMT_NV12);

            player.clearAllPoolDecoders();
            const auto closed = harness.log.at(Point::CodecClosed);
            REQUIRE(std::count_if(closed.begin(), closed.end(), [&](const Event& event) {
                return event.codec == outgoing && event.formatBinding == oldBinding && event.thread == owner;
            }) == 1);
            REQUIRE(player.m_codecCtx->get_format(player.m_codecCtx, offers) == newPreferred);
            script.armed = false;
            REQUIRE(player.seekToTimelineUs(320'000, true));
            checkNoCarry(player.v1SnapshotForTest());
            REQUIRE(!sameCursor(player.v1SnapshotForTest().cursor, before.cursor));
            REQUIRE(presentTags(harness.log).empty() && script.complete());
        }

        {
            Harness harness;
            Timeline timeline;
            const auto path = fixturePath();
            ClipInfo clip;
            clip.filePath = path;
            clip.displayName = QStringLiteral("Redraw fixture");
            clip.duration = clip.outPoint = 1.28;
            clip.speed = clip.opacity = 1.0;
            clip.visible = true;
            if (timeline.videoTracks().isEmpty())
                timeline.addVideoTrack();
            REQUIRE(!timeline.videoTracks().isEmpty());
            timeline.videoTracks().front()->addClip(clip);
            timeline.refreshPlaybackSequence();

            PumpScript script({receiveFrame(173, 40), receiveFrame(174, 80), receiveFrame(175, 160),
                               receiveFrame(176, 200), receiveFrame(177, 240), receiveFrame(178, 280)});
            auto options = optionsFor(harness, &script);
            armBlock(options, harness);
            std::atomic<bool> workerRetry{false};
            options.receiveFrame = [&](AVCodecContext* codec, AVFrame* frame) {
                if (std::this_thread::get_id() != owner && workerRetry)
                    return again;
                return script.receive(codec, frame);
            };
            options.readFrame = [&](AVFormatContext* format, AVPacket* packet) {
                if (std::this_thread::get_id() != owner && workerRetry)
                    return again;
                return script.read(format, packet);
            };
            auto fixture = makePlayer(enabled, options);
            auto& player = *fixture.player;
            ReleaseLatch release{harness.worker};
            REQUIRE(player.glPreview());
            player.glPreview()->setTimeline(&timeline);
            player.setCanvasSize(64, 64);
            player.setSequence(timeline.computePlaybackSequence());
            start(player, AvSyncMode::Full);
            script.armed = true;
            firstEmpty(player, harness);
            harness.worker.release(3);
            waitReady(player, 3);
            drive(player, harness);
            enableCatchup(player, harness, 145'000);
            drive(player, harness);
            REQUIRE(player.v1SnapshotForTest().hasLookahead && sentinel(player.m_frame) == 174);
            harness.worker.release(4);
            waitReady(player, 1);
            REQUIRE(harness.worker.waitFor(5));
            workerRetry = true;
            const auto beforeRedraw = player.v1SnapshotForTest();
            REQUIRE(beforeRedraw.playing && beforeRedraw.activeEpoch && beforeRedraw.regularTimerArmed);
            const auto raw = player.m_lastV1RawFrame;
            REQUIRE(!raw.isNull());
            player.m_timelinePositionUs = 240'000;
            player.m_fullPreviewEffects = {VideoEffect::createFilmGrain(0.3, 1, 0.0, false)};
            player.m_previewEffects = player.m_fullPreviewEffects;
            player.m_previewEffectsLive = true;
            REQUIRE(player.activePreviewClipCpuStack(240'000));
            harness.log.clear();
            int composites = 0;
            bool ownerComposite = false;
            std::size_t cursorAtComposite = 0;
            const auto signal = QObject::connect(&player, &VideoPlayer::frameComposited, &player,
                [&](const QImage& image) {
                    ++composites;
                    ownerComposite = !image.isNull() && std::this_thread::get_id() == owner;
                    cursorAtComposite = script.position.load();
                });
            {
                JoinThread controller{std::thread([&] {
                    harness.log.waitFor(Point::Quiescing, 1);
                    harness.worker.release(5);
                })};
                player.refreshDisplayedFrame();
            }
            QObject::disconnect(signal);
            workerRetry = false;
            checkBarrier(harness.log, Point::BeforeReceive);
            const auto redraw = player.v1SnapshotForTest();
            REQUIRE(redraw.playing && !redraw.activeEpoch && !redraw.hasLookahead);
            REQUIRE(sameCursor(redraw.cursor, beforeRedraw.cursor));
            REQUIRE(redraw.regularTimerArmed && redraw.deadlineToken == beforeRedraw.deadlineToken);
            REQUIRE(redraw.sourceUs == 240'000 && sentinel(player.m_frame) == 177);
            REQUIRE(player.m_lastV1RawFrame != raw && !player.m_lastV1RawFrame.isNull());
            REQUIRE(composites == 1 && ownerComposite && cursorAtComposite == 5);
            const auto redrawEvents = harness.log.entries();
            const auto handoff = eventIndex(redrawEvents, Point::Handoff);
            const auto ownerReceive = std::find_if(redrawEvents.begin(), redrawEvents.end(), [&](const Event& event) {
                return event.point == Point::BeforeReceive && event.thread == owner;
            });
            REQUIRE(ownerReceive != redrawEvents.end());
            REQUIRE(handoff < static_cast<std::size_t>(ownerReceive - redrawEvents.begin()));
            REQUIRE(redrawEvents[handoff].sentinel == 176);
            REQUIRE(harness.log.at(Point::BeforeSeek).empty() && harness.log.at(Point::BeforeFlush).empty());
            harness.audibleUs.reset();
            drive(player, harness);
            REQUIRE(harness.worker.waitFor(6));
            harness.worker.release(6);
            waitReady(player, 1);
            drive(player, harness);
            REQUIRE(player.v1SnapshotForTest().activeEpoch != beforeRedraw.activeEpoch);
            REQUIRE(commit(player).sourceUs == 280'000 && sentinel(player.m_frame) == 178);
            REQUIRE(script.complete());
        }

        {
            Harness harness;
            ScopedTestEnv sdrOverlay("VEDITOR_HDR_OVERLAY", disabled);
            auto options = optionsFor(harness);
            armBlock(options, harness);
            auto fixture = makePlayer(enabled, options);
            auto& player = *fixture.player;
            ReleaseLatch release{harness.worker};
            auto primary = entryFor(fixturePath());
            primary.colorMeta.isHdr = true;
            auto overlay = entryFor(fixturePath(false, true));
            overlay.sourceTrack = 1;
            player.setSequence({primary, overlay});
            start(player);
            firstEmpty(player, harness);
            harness.worker.release();
            waitReady(player, 3);
            drive(player, harness);
            player.pause();
            const auto paused = player.v1SnapshotForTest();
            REQUIRE(paused.handedBack > 0);
            REQUIRE(player.hasOverlayActive(player.findActiveEntriesAt(paused.timelineUs)));
            REQUIRE(!player.m_lastV1RawFrame.isNull() && player.m_lastV1RawFrame.depth() != 64);
            harness.log.clear();
            {
                ScopedTestEnv hdrOverlay("VEDITOR_HDR_OVERLAY", enabled);
                player.reloadGpuCompositeSettings();
            }
            const auto calls = harness.log.entries();
            const auto seek = eventIndex(calls, Point::BeforeSeek);
            const auto flush = eventIndex(calls, Point::BeforeFlush, seek);
            const auto receive = eventIndex(calls, Point::BeforeReceive, flush);
            REQUIRE(seek < flush && flush < receive && receive < calls.size());
            for (const auto& event : calls) {
                REQUIRE(event.point != Point::EpochStart);
                if (isDecoderCall(event.point) || event.point == Point::BeforeSeek
                    || event.point == Point::BeforeFlush)
                    REQUIRE(event.thread == owner);
            }
            const auto after = player.v1SnapshotForTest();
            checkNoCarry(after);
            REQUIRE(!after.playing && after.timelineUs == paused.timelineUs);
            REQUIRE(!sameCursor(after.cursor, paused.cursor));
            REQUIRE(!player.m_lastV1RawFrame.isNull() && player.m_lastV1RawFrame.depth() == 64);
        }
    });

    return tally.finish("v1-decode-prefetch");
}
