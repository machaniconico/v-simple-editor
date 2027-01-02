#include "V1DecodePrefetcher.h"
#include <cstring>
#include <limits>
#include <stdexcept>
extern "C" {
#include <libavutil/pixdesc.h>
}

namespace playback {
std::atomic_bool legacySelftest{false};
std::atomic_bool legacyAsyncSeekSelftest{false};

bool V1CancelToken::discardRequested() const noexcept { return control == Discard; }
bool V1CancelToken::preserveRequested() const noexcept { return control == Preserve; }

static int64_t queueTimeNs()
{
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

static V1TraceEvent eventFor(V1TracePoint point, V1Epoch epoch, V1CursorKey key,
                             const V1PollResult* item = nullptr)
{
    V1TraceEvent event{point, std::this_thread::get_id(), epoch, key};
    if (item) {
        event.pollKind = item->kind;
        event.errorStage = item->error.stage;
        event.resultCode = item->error.code;
        event.recoverable = item->error.recoverable;
        event.sentinel = item->frame.sentinel;
        if (item->frame.frame) {
            event.width = item->frame.frame->width;
            event.height = item->frame.frame->height;
        }
    }
    return event;
}

void V1Handoff::observe(const V1Observer& trace) const
{
    if (!trace) return;
    for (std::size_t i = 0; i < count; ++i) {
        const auto& item = items[(head + i) % items.size()];
        trace(eventFor(V1TracePoint::Handoff, item.epoch, key, &item));
    }
    if (terminal)
        trace(eventFor(V1TracePoint::Handoff, terminal->epoch, key, &*terminal));
}

void V1Handoff::push(V1PollResult&& item)
{
    if (item.kind == V1PollKind::EndOfStream ||
        (item.kind == V1PollKind::Error && !item.error.recoverable)) {
        terminal = std::move(item);
    } else if (item.kind == V1PollKind::Frame || item.kind == V1PollKind::Error) {
        items[tail] = std::move(item);
        tail = (tail + 1) % items.size();
        ++count;
    }
}

V1PollResult V1Handoff::tryPop()
{
    if (count) {
        auto item = std::move(items[head]);
        head = (head + 1) % items.size();
        --count;
        return item;
    }
    if (terminal)
        return {terminal->kind, terminal->epoch, {}, terminal->error};
    return {};
}

V1DecodePrefetcher::V1DecodePrefetcher(std::size_t n, std::chrono::milliseconds retry, V1Epoch last)
    : capacity(n), delay(retry), issued(last)
{
    if (!capacity || capacity > queue.items.size() || delay.count() < 1 || delay.count() > 10)
        throw std::invalid_argument("Invalid V1 prefetch capacity or retry delay");
}

V1DecodePrefetcher::~V1DecodePrefetcher()
{
    barrier();
    quiesce();
    {
        std::lock_guard lock(mutex);
        shutdown = true;
    }
    cv.notify_all();
    if (worker.joinable()) worker.join();
}

std::optional<V1Epoch> V1DecodePrefetcher::start(V1CursorKey key, V1DecodeOne fn, V1Handoff* seed,
                                                  std::function<void()> ready)
{
    std::unique_lock lock(mutex);
    if (executing || pending || phase != V1DecodeState::Idle || !fn || !key.decoderInstance ||
        issued == (std::numeric_limits<V1Epoch>::max)() ||
        (seed && (seed->count > capacity || !seed->compatible(key))))
        return std::nullopt;
    if (!worker.joinable()) {
        try { worker = std::thread(&V1DecodePrefetcher::run, this); }
        catch (...) { return std::nullopt; }
    }
    token = std::make_shared<V1CancelToken>();
    token->id = active = ++issued;
    if (seed) {
        queue = std::move(*seed);
        *seed = {};
        for (auto& item : queue.items) item.epoch = active;
        if (queue.terminal) queue.terminal->epoch = active;
    }
    queue.key = key;
    decode.swap(fn);
    firstReady.swap(ready);
    phase = V1DecodeState::Running;
    lock.unlock();
    if (trace) trace(eventFor(V1TracePoint::EpochStart, issued, key));
    cv.notify_all();
    return issued;
}

V1DecodeState V1DecodePrefetcher::state() const
{
    std::lock_guard lock(mutex);
    return phase;
}

V1DecodePrefetcher::Counts V1DecodePrefetcher::counts() const
{
    std::lock_guard lock(mutex);
    return {queue.count, reserved, queue.terminal.has_value()};
}

bool V1DecodePrefetcher::waitReady(V1Epoch epoch, std::size_t n, bool terminal,
                                   std::chrono::milliseconds timeout)
{
    std::unique_lock lock(mutex);
    return epoch && cv.wait_for(lock, timeout, [&] {
        return active != epoch || (!notifying && queue.count >= n && (!terminal || queue.terminal));
    }) && active == epoch;
}

V1PollResult V1DecodePrefetcher::tryPop(V1Epoch epoch)
{
    std::unique_lock lock(mutex);
    if (!epoch || epoch != active) return {V1PollKind::Inactive};
    const auto acquired = queueTrace ? queueTimeNs() : 0;
    auto item = queue.tryPop();
    item.epoch = epoch;
    const auto key = queue.key;
    const auto releasing = queueTrace ? queueTimeNs() : 0;
    lock.unlock();
    if (queueTrace) queueTrace(epoch, key, acquired, releasing);
    if (item.kind != V1PollKind::WouldBlock) {
        cv.notify_all();
        if (trace) trace(eventFor(V1TracePoint::Pop, epoch, key, &item));
    }
    return item;
}

V1Handoff V1DecodePrefetcher::quiesce(V1QuiesceMode mode)
{
    std::unique_lock lock(mutex);
    if (!active) return {};
    const bool keep = mode == V1QuiesceMode::PreserveCursor;
    const auto epoch = active;
    const auto key = queue.key;
    phase = V1DecodeState::Quiescing;
    active = 0;
    token->revoke(mode);
    lock.unlock();
    cv.notify_all();
    if (trace) trace(eventFor(V1TracePoint::Quiescing, epoch, key));
    lock.lock();
    cv.wait(lock, [&] { return !reserved && !notifying; });
    V1Handoff prefix = std::move(queue);
    queue = {};
    V1DecodeOne retired;
    retired.swap(decode);
    firstReady = {};
    lock.unlock();
    retired = {};
    if (!keep) prefix = {};
    lock.lock();
    phase = V1DecodeState::Idle;
    lock.unlock();
    if (trace) trace(eventFor(V1TracePoint::Idle, epoch, key));
    prefix.observe(trace);
    return prefix;
}

V1PollResult v1Result(V1DecodeStep&& step, V1Epoch epoch)
{
    switch (step.kind) {
    case V1DecodeKind::Frame: return {V1PollKind::Frame, epoch, std::move(step.frame)};
    case V1DecodeKind::EndOfStream: return {V1PollKind::EndOfStream, epoch};
    case V1DecodeKind::Error: return {V1PollKind::Error, epoch, {}, step.error};
    default: return {V1PollKind::WouldBlock, epoch};
    }
}

static V1DecodeStep failure(V1ErrorStage stage, int code, bool recoverable = false)
{
    return {V1DecodeKind::Error, {}, {code, stage, recoverable}};
}

void V1DecodePrefetcher::revoke(std::function<void(V1Handoff)> preserve)
{
    std::unique_lock lock(mutex);
    if (!active) return;
    const auto epoch = active;
    const auto key = queue.key;
    phase = V1DecodeState::Quiescing;
    active = 0;
    handback.swap(preserve);
    token->revoke(handback ? V1QuiesceMode::PreserveCursor : V1QuiesceMode::Discard);
    lock.unlock();
    if (trace) trace(eventFor(V1TracePoint::Quiescing, epoch, key));
    lock.lock();
    retiring = true;
    cv.notify_all();
}

bool V1DecodePrefetcher::submit(std::function<void()> command)
{
    std::unique_lock lock(mutex);
    if (active || shutdown) return false;
    if (!worker.joinable()) {
        try { worker = std::thread(&V1DecodePrefetcher::run, this); }
        catch (...) { return false; }
    }
    pending.swap(command);
    cv.notify_all();
    return true;
}

void V1DecodePrefetcher::barrier()
{
    std::unique_lock lock(mutex);
    cv.wait(lock, [&] { return !pending && !executing && !retiring; });
}

bool V1DecodePrefetcher::busy() const
{
    std::lock_guard lock(mutex);
    return pending || executing || retiring;
}

void V1DecodePrefetcher::run()
{
    std::unique_lock lock(mutex);
    for (;;) {
        cv.wait(lock, [&] { return shutdown || retiring || pending || (active && !queue.terminal && queue.count < capacity); });
        if (shutdown) return;
        if (retiring) {
            const auto epoch = token->epoch();
            const auto key = queue.key;
            auto retired = std::move(queue);
            queue = {};
            auto callback = std::move(decode);
            auto preserve = std::move(handback);
            firstReady = {};
            lock.unlock();
            callback = {};
            if (preserve) {
                retired.observe(trace);
                preserve(std::move(retired));
            }
            retired = {};
            preserve = {};
            if (trace) trace(eventFor(V1TracePoint::Idle, epoch, key));
            lock.lock();
            phase = V1DecodeState::Idle;
            retiring = false;
            cv.notify_all();
            continue;
        }
        if (pending) {
            std::function<void()> command;
            command.swap(pending);
            executing = true;
            lock.unlock();
            command();
            command = {};
            lock.lock();
            executing = false;
            cv.notify_all();
            continue;
        }
        const auto epoch = active;
        const auto key = queue.key;
        reserved = true;
        lock.unlock();
        V1DecodeStep step;
        try {
            if (trace) trace(eventFor(V1TracePoint::Reserve, epoch, key));
            if (!token->discardRequested() && !token->preserveRequested())
                step = decode(*token);
        } catch (const std::bad_alloc&) {
            step = failure(V1ErrorStage::CallbackException, AVERROR(ENOMEM));
        } catch (...) {
            step = failure(V1ErrorStage::CallbackException, AVERROR_EXTERNAL);
        }
        auto item = v1Result(std::move(step), epoch);
        step = {};
        const bool retry = item.kind == V1PollKind::WouldBlock;
        auto event = eventFor(retry ? V1TracePoint::WorkerRetryArmed : V1TracePoint::Publish,
                              epoch, key, &item);
        if (retry) event.delayMs = int(delay.count());
        lock.lock();
        const auto acquired = queueTrace ? queueTimeNs() : 0;
        const bool live = active == epoch;
        // Once revoked the queue is private handoff storage. Only the last
        // reservation can append to it, before the barrier acknowledges.
        if (live || token->preserveRequested()) queue.push(std::move(item));
        reserved = false;
        std::function<void()> ready;
        if (live && !retry) ready.swap(firstReady);
        if (!live || trace || ready || queueTrace) {
            notifying = true;
            const auto releasing = queueTrace ? queueTimeNs() : 0;
            lock.unlock();
            if (queueTrace) queueTrace(epoch, key, acquired, releasing);
            item = {};
            if (live && trace) trace(event);
            if (ready) ready();
            lock.lock();
            notifying = false;
        }
        cv.notify_all();
        if (retry && active == epoch)
            cv.wait_until(lock, std::chrono::steady_clock::now() + delay,
                          [&] { return active != epoch || shutdown; });
    }
}

bool v1HardwareFrame(const AVFrame* frame)
{
    const auto* desc = frame ? av_pix_fmt_desc_get(AVPixelFormat(frame->format)) : nullptr;
    return desc && (desc->flags & AV_PIX_FMT_FLAG_HWACCEL);
}

void V1FfmpegCursor::resetAfterFlush()
{
    if (packet) av_packet_unref(packet);
    pendingPacket = demuxEof = drainAccepted = sendBlocked = drained = false;
    receive = true;
    fatal.reset();
    deferredTransfer = {};
}

int V1FfmpegCursor::readNextPacket()
{
    const int rc = readFrame ? readFrame(format, packet) : av_read_frame(format, packet);
    if (rc == AVERROR_EOF) demuxEof = true;
    if (rc >= 0) {
        pendingPacket = packet->stream_index == stream;
        if (!pendingPacket) av_packet_unref(packet);
    }
    return rc;
}

V1DecodeStep decodeV1Frame(V1FfmpegCursor& c, const V1CancelToken& token)
{
    using Stage = V1ErrorStage;
    if (!c.format || !c.codec || !c.packet || c.stream < 0)
        return failure(Stage::AdapterSetup, AVERROR(EINVAL));
    if (c.fatal) return {V1DecodeKind::Error, {}, *c.fatal};
    if (c.drained) return {V1DecodeKind::EndOfStream};
    if (token.discardRequested()) return {V1DecodeKind::Cancelled};
    if (token.preserveRequested()) return {};
    const auto observe = [&](V1TracePoint point) {
        if (!c.observe) return;
        auto event = c.identity;
        event.point = point;
        event.thread = std::this_thread::get_id();
        event.epoch = token.epoch();
        c.observe(event);
    };
    const auto revoked = [&] { return token.discardRequested() || token.preserveRequested(); };
    const auto enter = [&](V1TracePoint point, bool drain = false) {
        if (revoked()) return false;
        observe(point);
        // The entry hook performs the final cancellation check before
        // reporting the actual invocation. Do not cancel between the two.
        return !revoked() && (!c.entering || c.entering(point, drain));
    };
    const auto release = [&] {
        av_packet_unref(c.packet);
        c.pendingPacket = false;
    };
    const auto fatal = [&](Stage stage, int rc) {
        release();
        c.fatal = V1DecodeError{rc, stage, false};
        return failure(stage, rc);
    };
    const auto alloc = [&] { return c.allocFrame ? c.allocFrame() : av_frame_alloc(); };
    V1Frame output;
    try {
        if (!c.deferredTransfer.frame) {
            output.frame.reset(alloc());
            if (!output.frame) return fatal(Stage::FrameAllocation, AVERROR(ENOMEM));
        }
        for (;;) {
            if (token.discardRequested()) return {V1DecodeKind::Cancelled};
            if (token.preserveRequested()) return {};
            const bool haveOutput = c.deferredTransfer.frame || c.receive;
            if (c.deferredTransfer.frame) {
                output = std::move(c.deferredTransfer);
            } else if (c.receive) {
                if (!enter(V1TracePoint::BeforeReceive)) return {V1DecodeKind::Cancelled};
                auto* frame = output.frame.get();
                const int rc = c.receiveFrame ? c.receiveFrame(c.codec, frame)
                                              : avcodec_receive_frame(c.codec, frame);
                if (c.exited) c.exited(V1TracePoint::BeforeReceive, rc);
                if (token.discardRequested()) return {V1DecodeKind::Cancelled};
                if (rc == AVERROR(EAGAIN)) {
                    if (c.sendBlocked || c.drainAccepted)
                        return fatal(Stage::Progress, AVERROR_BUG);
                    c.receive = false;
                    continue;
                }
                c.sendBlocked = false;
                if (rc == AVERROR_EOF && c.drainAccepted) {
                    c.drained = true;
                    return {V1DecodeKind::EndOfStream};
                }
                if (rc == AVERROR_INVALIDDATA && !c.drainAccepted) {
                    c.receive = false;
                    return failure(Stage::Receive, rc, true);
                }
                if (rc < 0) return fatal(Stage::Receive, rc);
                output.width = c.codec->width;
                output.height = c.codec->height;
                if (frame->opaque_ref && frame->opaque_ref->size >= sizeof(output.sentinel))
                    std::memcpy(&output.sentinel, frame->opaque_ref->data, sizeof(output.sentinel));
            }
            if (haveOutput) {
                auto* frame = output.frame.get();
                const auto defer = [&]() -> V1DecodeStep {
                    if (token.preserveRequested()) c.deferredTransfer = std::move(output);
                    return {V1DecodeKind::Cancelled};
                };
                if (c.download && v1HardwareFrame(frame)) {
                    const auto lease = c.transferLease ? c.transferLease(frame) : nullptr;
                    if (revoked()) return defer();
                    decltype(output.frame) sw(alloc());
                    if (!sw) return fatal(Stage::FrameAllocation, AVERROR(ENOMEM));
                    if (revoked()) return defer();
                    if (!enter(V1TracePoint::BeforeTransfer)) return defer();
                    int err = c.transferFrame ? c.transferFrame(sw.get(), frame, 0)
                                              : av_hwframe_transfer_data(sw.get(), frame, 0);
                    if (c.exited) c.exited(V1TracePoint::BeforeTransfer, err);
                    if (token.discardRequested()) return {V1DecodeKind::Cancelled};
                    if (err < 0) return failure(Stage::Transfer, err, true);
                    if (sw->width != frame->width || sw->height != frame->height || v1HardwareFrame(sw.get()))
                        return failure(Stage::Transfer, AVERROR(EINVAL), true);
                    if (revoked()) return defer();
                    if (!enter(V1TracePoint::BeforeCopyProps)) return defer();
                    err = c.copyFrameProps ? c.copyFrameProps(sw.get(), frame)
                                           : av_frame_copy_props(sw.get(), frame);
                    if (c.exited) c.exited(V1TracePoint::BeforeCopyProps, err);
                    if (token.discardRequested()) return {V1DecodeKind::Cancelled};
                    if (err < 0) return failure(Stage::FrameProperties, err, true);
                    sw->pts = frame->pts;
                    sw->best_effort_timestamp = frame->best_effort_timestamp;
#if LIBAVUTIL_VERSION_MAJOR >= 58
                    sw->duration = frame->duration;
#else
                    sw->pkt_duration = frame->pkt_duration;
#endif
                    output.frame = std::move(sw);
                }
                if (c.download) av_buffer_unref(&output.frame->hw_frames_ctx);
                return {V1DecodeKind::Frame, std::move(output)};
            }
            if (!c.pendingPacket && !c.demuxEof) {
                if (!enter(V1TracePoint::BeforeRead)) return {V1DecodeKind::Cancelled};
                const int rc = c.readNextPacket();
                if (c.exited) c.exited(V1TracePoint::BeforeRead, rc);
                if (token.discardRequested()) return {V1DecodeKind::Cancelled};
                if (rc == AVERROR(EAGAIN)) return {};
                if (rc < 0 && rc != AVERROR_EOF) return fatal(Stage::Read, rc);
                continue;
            }
            if (!enter(V1TracePoint::BeforeSend, !c.pendingPacket)) return {V1DecodeKind::Cancelled};
            const auto* packet = c.pendingPacket ? c.packet : nullptr;
            const int rc = c.sendPacket ? c.sendPacket(c.codec, packet)
                                        : avcodec_send_packet(c.codec, packet);
            if (c.exited) c.exited(V1TracePoint::BeforeSend, rc);
            if (token.discardRequested()) return {V1DecodeKind::Cancelled};
            c.receive = true;
            c.sendBlocked = rc == AVERROR(EAGAIN);
            if (c.sendBlocked) continue;
            if (packet) release();
            if (rc == AVERROR_INVALIDDATA && packet) return failure(Stage::Send, rc, true);
            if (rc < 0) return fatal(Stage::Send, rc);
            if (!packet) c.drainAccepted = true;
        }
    } catch (const std::bad_alloc&) {
        return fatal(Stage::CallbackException, AVERROR(ENOMEM));
    } catch (...) {
        return fatal(Stage::CallbackException, AVERROR_EXTERNAL);
    }
}
} // namespace playback
