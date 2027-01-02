#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
}

namespace playback {
using V1Epoch = std::uint64_t;

enum class V1DecodeState { Idle, Running, Quiescing };
enum class V1QuiesceMode { Discard, PreserveCursor };
enum class V1PollKind { Frame, WouldBlock, EndOfStream, Error, Inactive };
enum class V1DecodeKind { Frame, Retry, EndOfStream, Error, Cancelled };
enum class V1ErrorStage {
    Read, Send, Receive, Transfer, FrameProperties, FrameAllocation,
    AdapterSetup, CallbackException, Progress, Seek, Flush
};

struct V1FrameFree {
    void operator()(AVFrame* f) const noexcept { av_frame_free(&f); }
};
struct V1Frame {
    std::unique_ptr<AVFrame, V1FrameFree> frame;
    int width = 0, height = 0;
    std::uint64_t sentinel = 0;
};
struct V1DecodeError {
    int code;
    V1ErrorStage stage;
    bool recoverable;
};

struct V1DecodeStep {
    V1DecodeKind kind = V1DecodeKind::Retry;
    V1Frame frame;
    V1DecodeError error{};
};
struct V1PollResult {
    V1PollKind kind = V1PollKind::WouldBlock;
    V1Epoch epoch = 0;
    V1Frame frame;
    V1DecodeError error{};
};
struct V1CursorKey {
    std::uint64_t decoderInstance;
    std::uint64_t cursorRevision;
};

inline bool operator==(V1CursorKey a, V1CursorKey b)
{
    return a.decoderInstance == b.decoderInstance && a.cursorRevision == b.cursorRevision;
}

enum class V1TracePoint {
    EpochStart, Reserve, BeforeRead, BeforeSend, BeforeReceive,
    BeforeTransfer, BeforeCopyProps, Publish, WorkerRetryArmed,
    Quiescing, Idle, Pop, Handoff, BeforeSeek, BeforeFlush,
    FormatRebound, BeforePrimarySwap, CodecClosed, ErrorReported,
    WouldBlock, RetryArmed, RetryFired, RetryInvalidated,
    ScheduleRegular, Present, Walk, MixerStop, SyncUnreached, SeekFailed
};
struct V1TraceEvent {
    V1TracePoint point;
    std::thread::id thread;
    playback::V1Epoch epoch;  // 0 when no epoch applies
    playback::V1CursorKey cursor;
    std::uint64_t sentinel;   // 0 for events without a tagged frame
    int resultCode;
    bool tailSeek;           // meaningful for BeforeSeek and SeekFailed
    playback::V1ErrorStage errorStage;  // meaningful for Error results
    bool recoverable;
    const AVCodecContext* codec;        // identity only
    const void* formatBinding;          // identity only
    std::uint64_t timerToken;
    int delayMs;
    int width;
    int height;
    playback::V1PollKind pollKind;      // meaningful for Publish, Pop and Handoff
};

using V1Observer = std::function<void(const V1TraceEvent&)>;

struct V1Handoff {
    V1PollResult tryPop();
    const V1PollResult* probe(std::size_t offset) const {
        return offset < count ? &items[(head + offset) % items.size()] : nullptr;
    }
    std::size_t size() const { return count; }
    bool hasTerminal() const { return terminal.has_value(); }
    bool compatible(V1CursorKey cursor) const {
        return (!count && !terminal) || key == cursor;
    }
    void append(V1CursorKey cursor, V1PollResult&& item) {
        key = cursor;
        push(std::move(item));
    }
    void latch(V1CursorKey cursor, V1PollResult&& item) {
        key = cursor;
        terminal = std::move(item);
    }
private:
    friend class V1DecodePrefetcher;
    void push(V1PollResult&&);
    void observe(const V1Observer&) const;

    V1CursorKey key{};
    std::array<V1PollResult, 8> items;
    std::size_t head = 0, tail = 0, count = 0;
    std::optional<V1PollResult> terminal;
};

class V1CancelToken {
    friend class V1DecodePrefetcher;
    V1Epoch id = 0;
    enum Request { NoneRequested, Preserve, Discard };
    std::atomic<Request> control{NoneRequested};

public:
    void revoke(V1QuiesceMode mode = V1QuiesceMode::Discard) {
        if (mode == V1QuiesceMode::Discard) control = Discard;
        else {
            auto expected = NoneRequested;
            control.compare_exchange_strong(expected, Preserve);
        }
    }
    V1Epoch epoch() const { return id; }
    bool discardRequested() const noexcept;
    bool preserveRequested() const noexcept;
};
using V1DecodeOne = std::function<V1DecodeStep(const V1CancelToken&)>;

class V1DecodePrefetcher {
public:
    explicit V1DecodePrefetcher(
        std::size_t capacity = 3,
        std::chrono::milliseconds retryDelay = std::chrono::milliseconds{2},
        V1Epoch initialEpoch = 0);
    ~V1DecodePrefetcher();
    V1DecodePrefetcher(const V1DecodePrefetcher&) = delete;
    V1DecodePrefetcher& operator=(const V1DecodePrefetcher&) = delete;

    std::optional<V1Epoch> start(V1CursorKey, V1DecodeOne,
                                 V1Handoff* seed = nullptr, std::function<void()> ready = {});
    V1PollResult tryPop(V1Epoch);
    V1Handoff quiesce(V1QuiesceMode = V1QuiesceMode::Discard);
    // Exclusive commands share the decoder thread with ordinary prefetch.
    // Revoke never waits for a reservation. A queued command can be replaced.
    void revoke(std::function<void(V1Handoff)> preserve = {});
    bool submit(std::function<void()> command);
    void barrier();
    bool busy() const;
    V1DecodeState state() const;
    // Owner only, before the first start. Observers run outside the queue lock.
    void setObserver(V1Observer observer) { trace = std::move(observer); }
    using QueueObserver = std::function<void(V1Epoch, V1CursorKey, int64_t, int64_t)>;
    void setQueueObserver(QueueObserver observer) { queueTrace = std::move(observer); }
    struct Counts { std::size_t queued, reserved; bool terminal; };
    Counts counts() const;
    bool waitReady(V1Epoch, std::size_t, bool, std::chrono::milliseconds);

private:
    void run();
    const std::size_t capacity;
    const std::chrono::milliseconds delay;
    mutable std::mutex mutex;
    std::condition_variable cv;
    std::thread worker;
    V1Epoch issued, active = 0;
    V1DecodeState phase = V1DecodeState::Idle;
    bool reserved = false, notifying = false, shutdown = false;
    std::shared_ptr<V1CancelToken> token;
    std::function<void()> pending, firstReady;
    std::function<void(V1Handoff)> handback;
    bool retiring = false, executing = false;
    V1DecodeOne decode;
    V1Observer trace;
    QueueObserver queueTrace;
    V1Handoff queue;
};

struct V1FfmpegCursor {
    AVFormatContext* format = nullptr;
    AVCodecContext* codec = nullptr;
    AVPacket* packet = nullptr;
    int stream = -1;
    bool pendingPacket = false, demuxEof = false, drainAccepted = false;
    bool receive = true, sendBlocked = false;
    bool download = true;  // Seek priming keeps the original UI transfer path.
    std::optional<V1DecodeError> fatal;
    bool drained = false;
    V1Frame deferredTransfer;
    void resetAfterFlush();
    int readNextPacket();
    // Report actual call boundaries independently of the cancellable trace.
    std::function<bool(V1TracePoint, bool)> entering;
    std::function<void(V1TracePoint, int)> exited;
    std::function<std::shared_ptr<void>(const AVFrame*)> transferLease;
    V1TraceEvent identity{};
    V1Observer observe;
    std::function<AVFrame*()> allocFrame;
    std::function<int(AVFormatContext*, AVPacket*)> readFrame;
    std::function<int(AVCodecContext*, const AVPacket*)> sendPacket;
    std::function<int(AVCodecContext*, AVFrame*)> receiveFrame;
    std::function<int(AVFrame*, const AVFrame*, int)> transferFrame;
    std::function<int(AVFrame*, const AVFrame*)> copyFrameProps;
};

V1DecodeStep decodeV1Frame(V1FfmpegCursor&, const V1CancelToken&);
V1PollResult v1Result(V1DecodeStep&&, V1Epoch);
bool v1HardwareFrame(const AVFrame*);
extern std::atomic_bool legacySelftest;
extern std::atomic_bool legacyAsyncSeekSelftest;
} // namespace playback
