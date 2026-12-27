#include "playback/AudibleClockTracker.h"

#include <QDebug>
#include <atomic>
#include <cstdlib>
#include <limits>
#include <thread>

namespace {
using Clock = playback::AudibleClockTracker;
using Seek = Clock::Seek;
using Action = Clock::Action;
using Output = Clock::Output;
constexpr int64_t ms = 1'000'000;
constexpr int64_t anchor = 1'234'567;
constexpr int64_t capacity = 9600 * 4;

#define CHECK_CLOCK(condition) do { if (!(condition)) { \
    qCritical() << "audio-audible-clock failed at" << __LINE__ << #condition; \
    return false; } } while (false)

void pull(Clock &clock, int before, int frames, int64_t now, Output output = Output::Mapped)
{
    clock.pull(capacity, capacity - before * 4, frames * 4, now, output);
}

bool queueAccounting()
{
    Clock clock;
    for (int duration : {50, 83, 170}) {
        clock.reset(anchor);
        pull(clock, 0, duration * 48, 0);
        const auto s = clock.snapshot(20 * ms);
        CHECK_CLOCK(!s.validForSync && s.hasAudiblePosition && s.audibleUs == anchor);
        CHECK_CLOCK(s.ceilingUs == anchor + duration * 1000);
    }

    clock.reset(anchor);
    pull(clock, 0, 123, 0);
    pull(clock, 123, 357, 0);
    CHECK_CLOCK(!clock.snapshot(ms).validForSync && clock.writeUs() == anchor + 10'000);
    // Non-integral microseconds per callback. The fake sink consumes 127
    // frames between pulls while maintaining a partially filled queue.
    int64_t last = anchor;
    int64_t ringUs = anchor + 10'000 + 20; // one sub-frame residual
    int64_t remainder = 0;
    for (int i = 1; i <= 100'000; ++i) {
        const int64_t frames = i * 127LL;
        const auto now = frames * 1'000'000'000 / 48'000;
        const bool mapped = Clock::isMappedBlock(ringUs, clock.writeUs(), 127 * 4, 127 * 4);
        CHECK_CLOCK(mapped);
        pull(clock, 353, 127, now, mapped ? Output::Mapped : Output::Silence);
        // Mirror AudioDecoderEntry::advanceRingTime across fractional pulls.
        const auto scaled = 127 * 1'000'000 + remainder;
        ringUs += scaled / 48'000;
        remainder = scaled % 48'000;
        const auto s = clock.snapshot(now + ms);
        CHECK_CLOCK(s.validForSync && s.confirmedConsumptionCount == static_cast<uint32_t>(i));
        CHECK_CLOCK(s.observedMonoNs == now && s.observedUs == anchor + now / 1000);
        CHECK_CLOCK(s.audibleUs >= last && s.audibleUs <= s.ceilingUs);
        CHECK_CLOCK(std::abs(s.audibleUs - anchor - now / 1000 - 1000) * 48 <= 2000);
        CHECK_CLOCK(s.ceilingUs == anchor + (frames + 480) * 1'000'000 / 48'000);
        last = s.audibleUs;
    }
    const auto end = clock.snapshot(300'000 * ms);
    CHECK_CLOCK(!end.validForSync && end.audibleUs == end.ceilingUs);

    // Distinguish queue exhaustion from stale observations with PCM left.
    clock.reset(anchor);
    clock.pull(192'000, 192'000, 96'000, 0, Output::Mapped);
    clock.pull(192'000, 97'920, 1920, 10 * ms, Output::Mapped);
    CHECK_CLOCK(clock.snapshot(11 * ms).validForSync);
    const auto stale = clock.snapshot(10 * ms + Clock::maxStaleNs + 1);
    CHECK_CLOCK(!stale.validForSync && stale.audibleUs < stale.ceilingUs);
    clock.pull(192'000, 153'600, 1920, 310 * ms, Output::Mapped);
    CHECK_CLOCK(!clock.snapshot(310 * ms).validForSync);

    // A slightly late pull reports less consumption than the estimate.
    // Hold the previous floor until the raw observation catches up.
    clock.reset(anchor);
    pull(clock, 0, 2400, 0);
    pull(clock, 1920, 480, 10 * ms);
    const auto interpolated = clock.snapshot(25 * ms);
    pull(clock, 1920, 480, 25 * ms);
    const auto jitter = clock.snapshot(25 * ms);
    CHECK_CLOCK(jitter.validForSync && jitter.observedUs < interpolated.audibleUs
                && jitter.audibleUs == interpolated.audibleUs);
    const auto exhausted = clock.snapshot(75 * ms);
    CHECK_CLOCK(!exhausted.validForSync && exhausted.audibleUs == exhausted.ceilingUs);

    constexpr auto huge = std::numeric_limits<int64_t>::max();
    const int64_t invalid[][3] = {
        {0, 0, 4}, {-4, 0, 4}, {400, -4, 4}, {400, 404, 4},
        {400, 40, 44}, {400, 400, 0}, {400, 400, -4}, {400, 400, 3},
        {400, 399, 4}, {huge, huge, 4}, {400, 400, huge},
        {capacity, capacity - 481 * 4, 4} // unexplained read-ahead
    };
    for (const auto &v : invalid) {
        clock.reset(anchor);
        pull(clock, 0, 480, 0);
        pull(clock, 0, 480, 10 * ms);
        CHECK_CLOCK(clock.snapshot(10 * ms).validForSync);
        clock.pull(v[0], v[1], v[2], 11 * ms, Output::Mapped);
        CHECK_CLOCK(!clock.snapshot(11 * ms).validForSync);
    }
    clock.reset(huge - 1);
    pull(clock, 0, 1, 0);
    CHECK_CLOCK(!clock.snapshot(0).validForSync && clock.writeUs() == huge - 1);
    return true;
}

bool ringMapping()
{
    for (int sign : {-1, 1}) {
        CHECK_CLOCK(Clock::isRingAlignedForSync(anchor + sign * 100, anchor));
        CHECK_CLOCK(!Clock::isRingAlignedForSync(anchor + sign * 101, anchor));
    }
    CHECK_CLOCK(!Clock::isRingAlignedForSync(std::numeric_limits<int64_t>::min(),
                                             std::numeric_limits<int64_t>::max()));

    Clock clock;
    clock.reset(anchor);
    int64_t now = 0;
    // Single routed entry, sink consumes the entire previous callback.
    auto mix = [&](int64_t ringUs, int copied, int requested) {
        const bool mapped = Clock::isMappedBlock(ringUs, clock.writeUs(), copied * 4, requested * 4);
        pull(clock, 0, requested, now, mapped ? Output::Mapped : Output::Silence);
        return mapped;
    };

    // Callback 50 exhausts the freeze budget. The ring refills at the anchor.
    for (int i = 1; i <= 60; ++i) {
        pull(clock, 0, 480, now, i < 50 ? Output::Stalled : Output::Silence);
        now += 10 * ms;
    }
    CHECK_CLOCK(clock.writeUs() == anchor + 110'000);
    int64_t ringUs = anchor;
    for (int i = 1; i <= 55; ++i) {
        ringUs += 2'000; // capped late drop before copying
        if (i == 20) CHECK_CLOCK(clock.writeUs() - ringUs == 70'000);
        CHECK_CLOCK(Clock::isRingAlignedForSync(ringUs, clock.writeUs()) == (i == 55));
        CHECK_CLOCK(mix(ringUs, 480, 480) == (i == 55));
        CHECK_CLOCK(!clock.snapshot(now).validForSync);
        ringUs += 10'000;
        now += 10 * ms;
    }
    CHECK_CLOCK(mix(ringUs, 480, 480));
    CHECK_CLOCK(clock.snapshot(now).validForSync);

    // Half a block of PCM advances the cursor by a whole block. Even after
    // two late drops the following full blocks are still 3 ms and 1 ms late.
    now += 10 * ms;
    ringUs += 10'000;
    CHECK_CLOCK(!mix(ringUs, 240, 480));
    CHECK_CLOCK(!clock.snapshot(now).validForSync);
    ringUs += 5'000;
    for (int i = 0; i < 2; ++i) {
        now += 10 * ms;
        ringUs += 2'000;
        CHECK_CLOCK(!mix(ringUs, 480, 480));
        CHECK_CLOCK(!clock.snapshot(now).validForSync);
        ringUs += 10'000;
    }

    // A 15 ms lead passes the mixer's half-block check for a 40 ms pull.
    clock.reset(anchor);
    for (int i = 0; i < 3; ++i) {
        now += 40 * ms;
        CHECK_CLOCK(!mix(clock.writeUs() + 15'000, 1920, 1920));
        CHECK_CLOCK(!clock.snapshot(now).validForSync);
    }
    return true;
}

bool lifecycle()
{
    Clock clock;
    clock.reset(anchor);
    pull(clock, 0, 8160, 0);
    pull(clock, 7680, 480, 10 * ms);
    const auto start = clock.snapshot(12 * ms);
    CHECK_CLOCK(start.validForSync);
    const auto cursor = clock.writeUs();
    CHECK_CLOCK(clock.seek(cursor, Seek::Committed, true, false) == Action::Preserve);
    CHECK_CLOCK(clock.snapshot(12 * ms).audibleUs == start.audibleUs);
    // A1 spans the V1/V2 cut. Even a full 170 ms lead must preserve A1.
    CHECK_CLOCK(clock.seek(start.audibleUs, Seek::ContinuousBoundary, true, false)
                == Action::Preserve);
    const auto cut = clock.snapshot(12 * ms);
    CHECK_CLOCK(cut.validForSync && cut.generation == start.generation
                && cut.audibleUs == start.audibleUs && clock.writeUs() == cursor);

    for (const auto target : {cursor + 5000, anchor}) {
        const auto gen = clock.snapshot(12 * ms).generation;
        CHECK_CLOCK(clock.seek(target, Seek::Committed, true, true) == Action::ResetSink);
        const auto s = clock.snapshot(12 * ms);
        CHECK_CLOCK(s.generation > gen && !s.validForSync && s.audibleUs == target);
        pull(clock, 0, 960, 13 * ms);
        CHECK_CLOCK(!clock.snapshot(13 * ms).validForSync);
        pull(clock, 480, 480, 23 * ms);
        CHECK_CLOCK(clock.snapshot(23 * ms).validForSync);
    }

    const auto gen = clock.snapshot(23 * ms).generation;
    CHECK_CLOCK(clock.seek(0, Seek::Scrub, true, true) == Action::RetainQueue);
    CHECK_CLOCK(clock.snapshot(23 * ms).generation > gen);
    for (int i = 0; i <= 2; ++i) {
        pull(clock, 960, 480, (23 + i * 10) * ms);
        CHECK_CLOCK(!clock.snapshot((23 + i * 10) * ms).validForSync);
    }
    pull(clock, 960, 480, 53 * ms);
    CHECK_CLOCK(clock.snapshot(53 * ms).validForSync && clock.snapshot(53 * ms).observedUs == 10'000);

    clock.invalidate(55 * ms); // suspend
    const auto paused = clock.snapshot(500 * ms);
    CHECK_CLOCK(!paused.validForSync && paused.audibleUs == 12'000);
    pull(clock, 0, 480, 501 * ms);
    CHECK_CLOCK(!clock.snapshot(501 * ms).validForSync);
    pull(clock, 0, 480, 511 * ms);
    CHECK_CLOCK(clock.snapshot(511 * ms).validForSync);

    // Decoder warmup freezes the cursor. After the stall budget, unmapped
    // blocks (including all-muted routes and gaps) advance only the cursor.
    const auto frozen = clock.writeUs();
    pull(clock, 0, 480, 521 * ms, Output::Stalled);
    CHECK_CLOCK(!clock.snapshot(521 * ms).validForSync && clock.writeUs() == frozen);
    CHECK_CLOCK(Clock::hasOutput(false, 1.0, 0.0, true)); // envelope at zero
    CHECK_CLOCK(Clock::hasOutput(false, 0.5, 1.0, false)); // active pre-fader send
    const bool silent[] = {
        !Clock::hasOutput(true, 1.0, 1.0, false),  // muted clip
        !Clock::hasOutput(false, 0.0, 1.0, true),  // mute/solo or bus blocks all routes
        !Clock::hasOutput(false, 1.0, 0.0, false), // static zero volume
        true // gap or stall after the freeze budget
    };
    int64_t now = 531 * ms;
    for (const bool absent : silent) {
        CHECK_CLOCK(absent);
        const auto write = clock.writeUs();
        pull(clock, 0, 480, now, Output::Silence);
        CHECK_CLOCK(!clock.snapshot(now).validForSync && clock.writeUs() == write + 10'000);
        pull(clock, 480, 480, now);
        pull(clock, 480, 480, now + 10 * ms);
        CHECK_CLOCK(!clock.snapshot(now + 10 * ms).validForSync);
        pull(clock, 480, 480, now + 20 * ms);
        CHECK_CLOCK(clock.snapshot(now + 20 * ms).validForSync);
        now += 40 * ms;
    }

    now -= 15 * ms;
    const auto old = clock.snapshot(now);
    CHECK_CLOCK(old.validForSync);
    clock.reset(clock.writeUs()); // device loss / restart
    const auto lost = clock.snapshot(now);
    CHECK_CLOCK(!lost.validForSync && lost.generation > old.generation);
    pull(clock, 0, 4800, 700 * ms);
    pull(clock, 4320, 480, 710 * ms);
    CHECK_CLOCK(clock.snapshot(710 * ms).validForSync);
    pull(clock, 4319, 1, 750 * ms); // much slower than interpolation
    CHECK_CLOCK(!clock.snapshot(750 * ms).validForSync);
    pull(clock, 0, 480, 751 * ms); // impossible forward jump
    CHECK_CLOCK(!clock.snapshot(751 * ms).validForSync);
    return true;
}

bool concurrentSnapshots()
{
    Clock clock;
    clock.reset(ms);
    pull(clock, 0, 960, 1);
    pull(clock, 480, 480, 1 + 10 * ms);
    CHECK_CLOCK(clock.snapshot(11 * ms).validForSync);
    std::atomic<bool> ready{false}, done{false};
    std::thread writer([&] {
        while (!ready.load()) std::this_thread::yield();
        for (int64_t i = 2; i <= 100'000; ++i) {
            clock.reset(i * ms);
            pull(clock, 0, 960, i);
            pull(clock, 480, 480, i + 10 * ms);
        }
        done = true;
    });
    int valid = 0;
    bool coherent = true;
    do {
        const auto s = clock.snapshot(11 * ms);
        if (!ready.load()) ready = true;
        if (!s.validForSync) continue;
        const auto gen = static_cast<int64_t>(s.generation);
        coherent &= s.hasAudiblePosition && s.confirmedConsumptionCount == 1
            && s.observedMonoNs == gen + 10 * ms && s.observedUs == gen * ms + 10'000
            && s.ceilingUs == gen * ms + 30'000
            && s.audibleUs == s.observedUs + (ms - gen) / 1000;
        ++valid;
    } while (!done.load());
    writer.join();
    CHECK_CLOCK(valid > 0 && coherent);
    return true;
}
} // namespace

int runAudioAudibleClockSelftest()
{
    if (!queueAccounting() || !ringMapping() || !lifecycle() || !concurrentSnapshots()) return 1;
    qInfo() << "audio-audible-clock PASS";
    return 0;
}
