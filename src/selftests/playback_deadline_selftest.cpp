#include "playback/PlaybackDeadlineScheduler.h"
#include "SpeedRampData.h"

#include <QDebug>
#include <algorithm>
#include <cmath>

namespace {

using playback::PlaybackDeadlineScheduler;
constexpr int64_t ms = 1'000'000;

bool checkDay(int fps, int quarters)
{
    PlaybackDeadlineScheduler clock;
    clock.setClipBoundaryRate(fps, 1001);
    clock.reset(0);
    const int64_t num = 4'000'000'000LL * 1001;
    const int64_t den = fps * quarters;
    const int64_t frames = (86400 * den + 4003) / 4004;
    int64_t now = 0;
    for (int64_t n = 1; n <= frames; ++n) {
        const int delay = clock.advanceFixed(now, quarters / 4.0);
        // Closed form split before multiplying to stay inside int64_t.
        const int64_t expected = n * (num / den) + n * (num % den) / den;
        const int64_t wake = now + delay * ms;
        const int64_t rounding = wake - clock.deadlineNs();
        if (clock.deadlineNs() != expected || rounding < 0 || rounding >= ms
            || !clock.consume(clock.token())) {
            qCritical() << "CFR mismatch" << fps << quarters << n << expected
                        << clock.deadlineNs() << rounding;
            return false;
        }
        now = wake + 150'000; // simulated tick work
    }
    return true;
}

bool checkRamp()
{
    speedramp::SpeedRamp ramp;
    ramp.keyframes = {{0, 0.25}, {1'001'300, 3.5}, {2'567'800, 0.15},
                      {3'901'200, 9.0}, {5'012'345, 0.5}};
    PlaybackDeadlineScheduler clock;
    clock.setClipBoundaryRate(30000, 1001);
    for (double clip : {0.5, 1.5}) {
        for (double transport : {0.25, 1.37, -2.0}) {
            clock.reset(0);
            const int64_t start = transport > 0 ? 0 : 40'040'000;
            int64_t offset = start;
            const auto anchor = ramp.clampedSourceToTimelineUs(start, clip);
            for (int n = 1; n <= 1200; ++n) {
                if (clock.advanceSource(clock.deadlineNs(), transport, clip, offset, 0, &ramp) < 0
                    || !clock.consume(clock.token()))
                    return false;
                const auto elapsed = std::llround(n * 100100.0 / 3);
                offset = transport > 0 ? elapsed : start - elapsed;
                const auto mapped = ramp.clampedSourceToTimelineUs(offset, clip);
                if (std::abs(clock.deadlineNs() - std::abs((mapped - anchor) * 1000.0 / transport)) > 2000)
                    return false;
            }
        }
    }
    return true;
}

bool checkResumedRamp(int64_t clipInUs, double frameDurationNs = 0)
{
    speedramp::SpeedRamp ramp;
    ramp.keyframes = {{0, 0.25}};
    PlaybackDeadlineScheduler clock;
    clock.setClipBoundaryRate(30000, 1001);
    clock.reset(0);
    int64_t sourceUs = 33'367;
    const auto anchor = ramp.clampedSourceToTimelineUs(sourceUs - clipInUs, 1);
    for (int frame = 2; frame <= 1200; ++frame) {
        const auto before = clock.deadlineNs();
        const auto begin = ramp.clampedSourceToTimelineUs(sourceUs - clipInUs, 1);
        if (clock.advanceSource(before, 1, 1, sourceUs, clipInUs, &ramp, 0, frameDurationNs) < 0
            || !clock.consume(clock.token()))
            return false;
        sourceUs = (frame * 100'100LL + 1) / 3; // frame 2 is 66,733 us
        const auto end = ramp.clampedSourceToTimelineUs(sourceUs - clipInUs, 1);
        if (std::abs(clock.deadlineNs() - before - (end - begin) * 1000) > 2000
            || std::abs(clock.deadlineNs() - (end - anchor) * 1000) > 2000)
            return false;
    }
    return true;
}

bool checkFractionalExplicitRampDuration()
{
    PlaybackDeadlineScheduler clock;
    clock.setClipBoundaryRate(30, 1);
    clock.reset(0);
    speedramp::SpeedRamp ramp;
    ramp.keyframes = {{0, 0.25}};
    constexpr double durationNs = 33'000'250;
    for (int64_t ptsUs : {0, 33'000}) {
        const auto before = clock.deadlineNs();
        if (clock.advanceSource(before, 1, 1, ptsUs, 0, &ramp, 0, durationNs) < 0
            || clock.deadlineNs() - before != 132'001'000
            || !clock.consume(clock.token()))
            return false;
    }
    return true;
}

bool checkContinuousExplicitRampDuration(double durationUs, int64_t expectedNs)
{
    PlaybackDeadlineScheduler clock;
    clock.setClipBoundaryRate(30, 1);
    clock.reset(0);
    speedramp::SpeedRamp ramp;
    ramp.keyframes = {{0, 3.0}};
    for (int frame = 0; frame < 12; ++frame) {
        const int64_t ptsUs = std::llround(frame * durationUs);
        if (clock.advanceSource(clock.deadlineNs(), 1, 1, ptsUs, 0, &ramp,
                                0, durationUs * 1000) < 0
            || !clock.consume(clock.token()))
            return false;
    }
    return clock.deadlineNs() == expectedNs;
}

bool checkDroppedFrameRampDeadline(int64_t durationUs)
{
    PlaybackDeadlineScheduler clock;
    clock.setClipBoundaryRate(25, 1);
    clock.reset(0);
    speedramp::SpeedRamp ramp;
    ramp.keyframes = {{0, 1.0}, {120'000, 0.1}};
    const double durationNs = durationUs * 1000.0;
    constexpr double tickNs = ms;
    if (clock.advanceSource(0, 1, 1, 0, 0, &ramp, 0, durationNs, tickNs) < 0
        || !clock.consume(clock.token()))
        return false;

    const auto before = clock.deadlineNs();
    const auto expectedUs = ramp.clampedSourceToTimelineUs(80'000 + durationUs, 1)
        - ramp.clampedSourceToTimelineUs(80'000, 1);
    return clock.advanceSource(before, 1, 1, 80'000, 0, &ramp, 0, durationNs, tickNs) >= 0
        && clock.deadlineNs() - before == expectedUs * 1000
        && clock.consume(clock.token());
}

bool checkExactSeekRampDeadline()
{
    PlaybackDeadlineScheduler clock;
    clock.setClipBoundaryRate(25, 1);
    speedramp::SpeedRamp ramp;
    ramp.keyframes = {{0, 1.0}, {40'000, 0.1}};
    constexpr int64_t clipInUs = 18'000;
    constexpr int64_t lastDecodedFramePtsUs = 40'000;
    clock.reset(0);
    // The playhead is at clip-in, but the decoded frame starts at 40 ms.
    return clock.advanceSource(0, 1, 1, lastDecodedFramePtsUs, clipInUs, &ramp,
                               0, 40 * ms) == 400
        && clock.deadlineNs() == 400 * ms;
}

bool checkLiveRampEdit()
{
    speedramp::SpeedRamp ramp;
    ramp.keyframes = {{0, 0.5}};
    PlaybackDeadlineScheduler clock;
    clock.setClipBoundaryRate(25, 1);
    clock.reset(0);
    if (clock.advanceSource(0, 1, 1, 40'000, 0, &ramp) != 80
        || !clock.consume(clock.token())
        || clock.advanceSource(80 * ms, 1, 1, 80'000, 0, &ramp) != 80)
        return false;

    const auto staleToken = clock.token();
    const int64_t editedAt = 90 * ms;
    ramp.keyframes = {{0, 2.0}};
    // Match the player's deadline restart with the playhead still at 80 ms.
    clock.reset(editedAt);
    return clock.advanceSource(editedAt, 1, 1, 80'000, 0, &ramp) == 20
        && clock.deadlineNs() == editedAt + 20 * ms
        && !clock.consume(staleToken) && clock.consume(clock.token());
}

bool checkLongVfr()
{
    PlaybackDeadlineScheduler clock;
    clock.setClipBoundaryRate(25, 1);
    clock.reset(0);
    for (int durationMs : {500, 2500}) {
        const int64_t now = clock.deadlineNs();
        const auto period = clock.presentationPeriodNs(40 * ms, durationMs * ms, ms);
        if (period != durationMs * ms
            || clock.advanceSource(now, 1, 1, 0, 0, nullptr, period) != durationMs
            || clock.deadlineNs() != now + durationMs * ms || !clock.consume(clock.token()))
            return false;
    }
    return clock.presentationPeriodNs(6000 * ms, 0, ms) == 0;
}

bool checkVfrLongHold(int firstDurationMs, int firstWaitMs, int secondWaitMs)
{
    PlaybackDeadlineScheduler clock;
    clock.setClipBoundaryRate(25, 1);
    clock.reset(0);
    constexpr int64_t ptsMs[] = {0, 500, 540};
    const double firstPeriodNs = clock.presentationPeriodNs(0, firstDurationMs * ms, ms);
    const double expectedFirstPeriodNs = firstWaitMs == 40 ? 0 : firstWaitMs * ms;
    if (firstPeriodNs != expectedFirstPeriodNs
        || clock.advanceSource(0, 1, 1, ptsMs[0] * 1000, 0, nullptr, firstPeriodNs) != firstWaitMs
        || clock.deadlineNs() != firstWaitMs * ms || !clock.consume(clock.token()))
        return false;

    const double secondPeriodNs = clock.presentationPeriodNs((ptsMs[1] - ptsMs[0]) * ms,
                                                             40 * ms, ms, firstPeriodNs);
    const double expectedSecondPeriodNs = secondWaitMs == 40 ? 0 : secondWaitMs * ms;
    return secondPeriodNs == expectedSecondPeriodNs
        && clock.advanceSource(clock.deadlineNs(), 1, 1, ptsMs[1] * 1000, 0, nullptr,
                               secondPeriodNs) == secondWaitMs
        && clock.deadlineNs() == ptsMs[2] * ms && clock.consume(clock.token());
}

bool checkVfrWithExplicitDurations()
{
    PlaybackDeadlineScheduler clock;
    clock.setClipBoundaryRate(25, 1);
    clock.reset(0);
    const int64_t ptsMs[] = {0, 20, 80, 100};
    double previousPeriodNs = 0;
    for (int i = 0; i < 3; ++i) {
        const auto deltaMs = i > 0 ? ptsMs[i] - ptsMs[i - 1] : 0;
        const auto durationMs = ptsMs[i + 1] - ptsMs[i];
        const double periodNs = clock.presentationPeriodNs(deltaMs * ms, durationMs * ms, ms,
                                                           previousPeriodNs);
        if (clock.advanceSource(clock.deadlineNs(), 1, 1, ptsMs[i] * 1000, 0, nullptr, periodNs) < 0
            || clock.deadlineNs() != ptsMs[i + 1] * ms || !clock.consume(clock.token()))
            return false;
        previousPeriodNs = periodNs;
    }
    return true;
}

bool checkVfrReprojection()
{
    PlaybackDeadlineScheduler clock;
    clock.setClipBoundaryRate(25, 1);
    clock.reset(0);
    const double firstPeriodNs = clock.presentationPeriodNs(0, 500 * ms, ms);
    if (clock.advanceSource(0, 1, 1, 0, 0, nullptr, firstPeriodNs) != 500
        || !clock.consume(clock.token()))
        return false;

    const auto accepts = [&](int64_t deltaUs, double speed, double previousNs, double incomingNs) {
        return clock.acceptsReprojection(deltaUs, speed,
                                         clock.reprojectionSourceStepUs(previousNs, incomingNs));
    };
    int64_t positionUs = 0;
    double previousPeriodNs = firstPeriodNs;
    for (int64_t ptsUs : {500'000, 540'000}) {
        const int64_t deltaUs = ptsUs - positionUs;
        const double incomingPtsDeltaNs = deltaUs * 1000.0;
        const double nextPeriodNs = clock.presentationPeriodNs(incomingPtsDeltaNs, 40 * ms, ms,
                                                               previousPeriodNs);
        if (nextPeriodNs != 0
            || !accepts(deltaUs, 1, previousPeriodNs, incomingPtsDeltaNs))
            return false;
        positionUs = ptsUs;
        previousPeriodNs = nextPeriodNs;
    }

    // Either source of VFR timing can justify a long step on its own.
    return accepts(500'000, 1, 0, 500 * ms)
        && accepts(500'000, 1, firstPeriodNs, 0)
        && accepts(1'500'000, 0.5, 0, 500 * ms)
        && !accepts(60'000'000, 1, firstPeriodNs, 60'000 * ms)
        && !accepts(60'000'000, 1, 60'000 * ms, 40 * ms);
}

bool checkCoarseTimeBaseRamp()
{
    PlaybackDeadlineScheduler clock;
    clock.setClipBoundaryRate(30, 1);
    clock.reset(0);
    speedramp::SpeedRamp ramp;
    ramp.keyframes = {{0, 1.0}, {40'000, 0.1}};

    constexpr double tickNs = ms; // 1/1000 time base
    const double rawDurationNs = clock.validatedFrameDurationNs(33 * tickNs);
    const double ptsPeriodNs = clock.presentationPeriodNs(0, rawDurationNs, tickNs);
    if (ptsPeriodNs != 0
        || clock.advanceSource(0, 1, 1, 0, 0, &ramp, ptsPeriodNs, rawDurationNs) < 0
        || std::abs(clock.deadlineNs() - 150 * ms) > 2'000
        || !clock.consume(clock.token()))
        return false;

    // A VFR interval takes precedence and starts from the supplied source PTS.
    const int64_t before = clock.deadlineNs();
    return clock.advanceSource(before, 1, 1, 34'000, 0, &ramp, 40 * ms, rawDurationNs) >= 0
        && std::abs(clock.deadlineNs() - before - 400 * ms) <= 2'000;
}

bool checkQuantizedRampContinuity()
{
    PlaybackDeadlineScheduler clock;
    clock.setClipBoundaryRate(30, 1);
    clock.reset(0);
    speedramp::SpeedRamp ramp;
    ramp.keyframes = {{0, 0.5}};
    constexpr double tickNs = ms; // 1/1000 time base
    constexpr double durationNs = 33 * tickNs;
    int64_t previousPtsUs = 0;
    for (int64_t ptsUs : {0, 33'000, 67'000}) {
        const double periodNs = clock.presentationPeriodNs((ptsUs - previousPtsUs) * 1000.0,
                                                           durationNs, tickNs);
        if (periodNs != 0
            || clock.advanceSource(clock.deadlineNs(), 1, 1, ptsUs, 0, &ramp,
                                   periodNs, durationNs, tickNs) < 0
            || !clock.consume(clock.token()))
            return false;
        previousPtsUs = ptsUs;
    }
    // The third frame ends at 100,000 us of source time.
    return std::abs(clock.deadlineNs() - 200 * ms) <= 2'000;
}

bool checkDeceleratingRampReprojection()
{
    PlaybackDeadlineScheduler clock;
    clock.setClipBoundaryRate(25, 1);
    speedramp::SpeedRamp ramp;
    ramp.keyframes = {{0, 1.0}, {40'000, 0.1}};
    const double sourceStepUs = clock.reprojectionSourceStepUs(0, 40 * ms);
    constexpr int64_t timelineUs = 0;
    constexpr int64_t staleOffsetUs = 60'000'000;
    const int64_t prevSourceUs = ramp.clampedTimelineToSourceUs(timelineUs, 1.0);
    const auto project = [&](int64_t sourceUs) {
        return ramp.clampedSourceToTimelineUs(sourceUs, 1.0);
    };
    const int64_t projected = project(40'000);
    const int64_t mappedSpanUs =
        project(prevSourceUs + static_cast<int64_t>(std::ceil(sourceStepUs)))
        - project(prevSourceUs);
    const double clipSpeed = ramp.speedAt(timelineUs);
    return sourceStepUs == 40'000 && projected == 220'000 && mappedSpanUs == 220'000
        && clock.acceptsReprojection(projected - timelineUs, clipSpeed, sourceStepUs, mappedSpanUs)
        && clock.acceptsReprojection(440'000, clipSpeed, sourceStepUs, mappedSpanUs)
        && !clock.acceptsReprojection(440'001, clipSpeed, sourceStepUs, mappedSpanUs)
        && !clock.acceptsReprojection(projected + staleOffsetUs - timelineUs, clipSpeed,
                                      sourceStepUs, mappedSpanUs);
}

bool checkVariable()
{
    PlaybackDeadlineScheduler clock;
    clock.setClipBoundaryRate(25, 1);
    clock.reset(0);
    if (clock.presentationPeriodNs(60 * ms, 40 * ms, ms) != 60 * ms
        || clock.presentationPeriodNs(60 * ms, 25 * ms, ms) != 25 * ms
        || clock.presentationPeriodNs(25 * ms, 60 * ms, ms) != 60 * ms
        || clock.presentationPeriodNs(60 * ms, 0, ms) != 60 * ms
        || clock.presentationPeriodNs(25 * ms, -1, ms) != 25 * ms
        || clock.presentationPeriodNs(-1, 25 * ms, ms) != 25 * ms
        || clock.presentationPeriodNs(999 * ms, 40 * ms, ms) != 999 * ms
        || clock.presentationPeriodNs(500 * ms, 6000 * ms, ms) != 500 * ms
        || clock.presentationPeriodNs(41 * ms, 39 * ms, ms) != 0)
        return false;
    if (clock.advanceSource(0, 2, 0.5, 0, 0, nullptr) != 40)
        return false;
    const auto old = clock.token();
    clock.invalidate();
    if (clock.consume(old) || clock.advanceFixed(0, 1) >= 0)
        return false;
    clock.reset(0);
    int64_t sourceNs = 0;
    int64_t timelineUs = 0;
    for (int i = 0; i < 100000; ++i) {
        const int64_t pts = i % 3 == 0 ? 23 * ms : i % 3 == 1 ? 51 * ms : 6000 * ms;
        sourceNs += pts == 6000 * ms ? 40 * ms : pts;
        if (clock.advanceSource(clock.deadlineNs(), 1.37, 1.5, 0, 0, nullptr, pts) < 0
            || !clock.consume(clock.token())
            || std::abs(clock.deadlineNs() - sourceNs / (1.37 * 1.5)) > 2000)
            return false;
    }
    clock.reset(0);
    clock.setClipBoundaryRate(30000, 1001);
    if (clock.presentationPeriodNs(33 * ms, 34 * ms, ms) != 0)
        return false;
    for (int i = 0; i < 100000; ++i) {
        if (clock.advanceFixed(clock.deadlineNs(), 1) < 0 || !clock.consume(clock.token()))
            return false;
        timelineUs += clock.timelineStepUs(2.0);
        if (std::abs(timelineUs * 1000 - clock.deadlineNs() * 2) > 501)
            return false;
    }
    return true;
}

bool checkLifecycle()
{
    PlaybackDeadlineScheduler clock;
    clock.setClipBoundaryRate(25, 1);
    clock.reset(0);
    clock.advanceFixed(0, 1);
    const auto beforePause = clock.token();
    clock.pause();
    int64_t now = 60'000 * ms;
    if (clock.consume(beforePause) || clock.advanceFixed(now, 1) >= 0)
        return false;

    int64_t position = 0;
    auto present = [&](uint64_t token) {
        if (clock.consume(token))
            position += clock.timelineStepUs(1);
    };
    clock.reset(now);
    if (clock.advanceFixed(now, 1) != 40 || clock.deadlineNs() != now + 40 * ms)
        return false;
    present(beforePause);
    if (position != 0)
        return false;
    present(clock.token());
    if (position != 40000)
        return false;

    // Forward seek, backward seek, speed and direction changes.
    for (auto target : {1'000'000, 100'000}) {
        for (double speed : {1.0, 2.0, -2.0}) {
            const auto stale = clock.token();
            position = target;
            now += 5 * ms;
            clock.reset(now);
            const int delay = clock.advanceSource(now, speed, 1, target, 0, nullptr);
            present(stale);
            if (position != target || delay != 40 / std::abs(speed)
                || clock.deadlineNs() != now + delay * ms)
                return false;
        }
    }
    clock.reset(now);
    clock.setClipBoundaryRate(24000, 1001);
    if (clock.advanceSource(now, 1, 1, 0, 0, nullptr) != 42)
        return false;
    const auto fired = clock.token();
    const auto previous = clock.deadlineNs();
    if (!clock.consume(fired) || previous != now + 41'708'333)
        return false;

    constexpr int64_t cut = 1'234'567;
    int presentations = 0;
    auto schedule = [&](int workMs) {
        return clock.advanceSource(previous + workMs * ms, 1, 1, position - cut, 0, nullptr);
    };
    if (!clock.handoffClip(30000, 1001, cut, position, [&] {
            ++presentations;
            return position == cut && clock.deadlineNs() == previous;
        }) || schedule(3) != 31)
        return false;
    const auto next = clock.token();
    if (schedule(4) != -1 || clock.token() != next
        || clock.deadlineNs() != previous + 33'366'666)
        return false;
    present(fired);
    if (presentations != 1 || position != cut)
        return false;
    present(next);
    present(next);
    if (position != cut + 33'367)
        return false;
    return true;
}

bool checkContinuousClipEof()
{
    PlaybackDeadlineScheduler clock;
    clock.setClipBoundaryRate(25, 1);
    clock.reset(960 * ms);
    constexpr int64_t cutUs = 1'000'000;
    int64_t positionUs = 960'000;
    const int64_t nominalSourceUs = clock.finalFrameSourceSpanUs(0.0);
    const int64_t longSourceUs = clock.finalFrameSourceSpanUs(500 * ms);
    const int64_t projectedEndUs = positionUs + nominalSourceUs;
    if (clock.advanceFixed(960 * ms, 1) != 40 || !clock.consume(clock.token())
        || nominalSourceUs != 40'000 || longSourceUs != 500'000
        || clock.finalFrameSourceSpanUs(20 * ms) != nominalSourceUs
        || clock.finalFrameSourceSpanUs(6000 * ms) != nominalSourceUs
        || clock.reachesClipEndAtEof(false, projectedEndUs, cutUs)
        || clock.reachesClipEndAtEof(true, projectedEndUs - 21, cutUs)
        || !clock.reachesClipEndAtEof(true, projectedEndUs, cutUs)
        || !clock.reachesClipEndAtEof(true, 1'920'000 + 2 * nominalSourceUs, 2'000'000)
        || !clock.reachesClipEndAtEof(true, 1'920'999 + 2 * nominalSourceUs, 2'001'000)
        || clock.reachesClipEndAtEof(true, 1'800'000 + 2 * nominalSourceUs, 2'001'000)
        || !clock.reachesClipEndAtEof(true, 500'000 + longSourceUs, cutUs)
        || clock.reachesClipEndAtEof(true, 500'000 + nominalSourceUs, cutUs))
        return false;

    return clock.handoffClip(25, 1, cutUs, positionUs, [&] {
        return positionUs == cutUs && clock.deadlineNs() == 1000 * ms;
    }) && clock.advanceFixed(1000 * ms, 1) == 40
       && clock.deadlineNs() == 1040 * ms;
}

bool checkSlowClipEof()
{
    PlaybackDeadlineScheduler clock;
    clock.setClipBoundaryRate(30, 1);
    constexpr int64_t finalPtsUs = 33'333;
    constexpr int64_t timelineUs = 333'330;
    constexpr int64_t entryEndUs = 666'667;
    const int64_t sourceSpanUs = clock.finalFrameSourceSpanUs(0.0);
    const int64_t projectedEndUs = (finalPtsUs + sourceSpanUs) * 10;
    return sourceSpanUs == 33'334
        && clock.reachesClipEndAtEof(true, projectedEndUs, entryEndUs)
        && clock.reachesClipEndAtEof(true, projectedEndUs - 10, entryEndUs)
        && !clock.reachesClipEndAtEof(true, projectedEndUs, timelineUs + 400'000);
}

bool checkCoarseTimeBaseEof()
{
    PlaybackDeadlineScheduler clock;
    clock.setClipBoundaryRate(30, 1);
    constexpr double tickNs = ms; // 1/1000 time base
    constexpr int64_t finalPtsUs = 33'000;
    constexpr int64_t clipOutUs = 67'000;
    constexpr int64_t entryEndUs = clipOutUs * 10; // 0.1x clip speed
    const double durationNs = 34 * tickNs;
    const double ptsPeriodNs = clock.presentationPeriodNs(33 * tickNs, durationNs, tickNs);
    const double rawDurationNs = clock.validatedFrameDurationNs(durationNs);
    const int64_t sourceSpanUs =
        clock.finalFrameSourceSpanUs(std::max(ptsPeriodNs, rawDurationNs));
    const int64_t projectedEndUs = (finalPtsUs + sourceSpanUs) * 10;
    const int64_t nominalEndUs = (finalPtsUs + clock.finalFrameSourceSpanUs(ptsPeriodNs)) * 10;
    return ptsPeriodNs == 0 && rawDurationNs == durationNs && sourceSpanUs == 34'000
        && clock.validatedFrameDurationNs(0) == 0
        && clock.validatedFrameDurationNs(6000 * ms) == 0
        && !clock.reachesClipEndAtEof(true, nominalEndUs, entryEndUs)
        && clock.reachesClipEndAtEof(true, projectedEndUs, entryEndUs);
}

bool checkExactSeekEof()
{
    PlaybackDeadlineScheduler clock;
    clock.setClipBoundaryRate(30, 1);
    constexpr int64_t clipInUs = 32'000;
    constexpr int64_t currentPositionUs = clipInUs;
    constexpr int64_t lastDecodedFramePtsUs = 33'000;
    constexpr int64_t clipOutUs = 67'000;
    const double rawDurationNs = clock.validatedFrameDurationNs(34 * ms);
    const int64_t endSourceUs = clock.finalFrameEndSourceUs(
        currentPositionUs, lastDecodedFramePtsUs, rawDurationNs);
    const int64_t endWithoutPtsUs = clock.finalFrameEndSourceUs(
        currentPositionUs, -1, rawDurationNs);
    return endSourceUs == clipOutUs
        && clock.reachesClipEndAtEof(true, endSourceUs - clipInUs, clipOutUs - clipInUs)
        && !clock.reachesClipEndAtEof(true, endWithoutPtsUs - clipInUs, clipOutUs - clipInUs);
}

bool checkDeceleratingClipEof()
{
    PlaybackDeadlineScheduler clock;
    clock.setClipBoundaryRate(25, 1);
    speedramp::SpeedRamp ramp;
    // From 40 to 90 ms on the timeline, the ramp consumes 40 ms of source.
    ramp.keyframes = {{0, 1.0}, {40'000, 1.0}, {90'000, 0.6}};
    constexpr int64_t finalPtsUs = 40'000;
    const int64_t timelineUs = ramp.clampedSourceToTimelineUs(finalPtsUs, 1.0);
    const int64_t projectedEndUs = ramp.clampedSourceToTimelineUs(
        finalPtsUs + clock.finalFrameSourceSpanUs(0.0), 1.0);
    return projectedEndUs - timelineUs == 50'000
        && clock.reachesClipEndAtEof(true, projectedEndUs, timelineUs + 50'000)
        && !clock.reachesClipEndAtEof(true, projectedEndUs, timelineUs + 80'000);
}

bool checkStalls()
{
    PlaybackDeadlineScheduler clock;
    clock.setClipBoundaryRate(25, 1);
    clock.reset(0);
    if (clock.advanceFixed(41 * ms, 1) != 30 || clock.deadlineNs() != 40 * ms
        || !clock.consume(clock.token()))
        return false;
    if (clock.advanceFixed(161 * ms, 1) != 30 || clock.deadlineNs() != 161 * ms
        || !clock.consume(clock.token()))
        return false;
    if (clock.advanceFixed(191 * ms, 1) != 10 || clock.deadlineNs() != 201 * ms
        || !clock.consume(clock.token()))
        return false;
    if (clock.advanceVariable(202 * ms, 500'000) != 1)
        return false;
    clock.reset(0);
    clock.setClipBoundaryRate(30000, 1001);
    return clock.advanceFixed(34 * ms, 1) == 26;
}

} // namespace

int runPlaybackDeadlineSelftest()
{
    bool ok = true;
    for (int fps : {30000, 24000})
        for (int quarters : {1, 2, 3, 4, 5, 6, 8, 16, 32, 64})
            ok &= checkDay(fps, quarters);
    auto gate = [&](const char *name, bool passed) {
        qInfo() << "playback-deadline" << name << (passed ? "PASS" : "FAIL");
        ok &= passed;
    };
    gate("24h CFR and timer rounding", ok);
    gate("clamped ramp crossings", checkRamp());
    gate("coarse time base speed ramp deadline", checkCoarseTimeBaseRamp());
    gate("coarse time base ramp continuity", checkQuantizedRampContinuity());
    gate("resumed NTSC quarter-speed ramp", checkResumedRamp(0));
    gate("resumed NTSC ramp with non-zero clip-in", checkResumedRamp(1'000));
    constexpr double ntscDurationNs = 1e9 * 1001.0 / 30000.0;
    gate("resumed NTSC ramp with explicit nominal duration",
         checkResumedRamp(0, ntscDurationNs) && checkResumedRamp(0, ntscDurationNs - 1)
             && checkResumedRamp(0, ntscDurationNs + 1));
    gate("fractional explicit ramp duration", checkFractionalExplicitRampDuration());
    gate("continuous fractional explicit ramp duration",
         checkContinuousExplicitRampDuration(33'001.5, 132'006'000));
    gate("continuous explicit ramp across rounded mapping endpoints",
         checkContinuousExplicitRampDuration(33'000.75, 132'003'000));
    gate("ramp deadline after a dropped frame",
         checkDroppedFrameRampDeadline(40'000) && checkDroppedFrameRampDeadline(39'000));
    gate("exact seek ramp deadline from decoded PTS", checkExactSeekRampDeadline());
    gate("live ramp edit from half to double speed", checkLiveRampEdit());
    gate("long VFR frame durations and timer waits", checkLongVfr());
    gate("VFR long hold with boilerplate nominal durations", checkVfrLongHold(40, 40, 500));
    gate("VFR long hold followed by a nominal duration", checkVfrLongHold(500, 500, 40));
    gate("VFR cadence with explicit durations", checkVfrWithExplicitDurations());
    gate("VFR timeline reprojection and stale jump rejection", checkVfrReprojection());
    gate("steep ramp reprojection and stale jump rejection", checkDeceleratingRampReprojection());
    gate("VFR, custom speed and timeline steps", checkVariable());
    gate("transport and clip boundaries", checkLifecycle());
    gate("continuous clip EOF handoff", checkContinuousClipEof());
    gate("0.1x clip EOF rounding", checkSlowClipEof());
    gate("coarse time base final frame at 0.1x", checkCoarseTimeBaseEof());
    gate("exact seek final frame covers clip end", checkExactSeekEof());
    gate("decelerating ramp clip EOF", checkDeceleratingClipEof());
    gate("overrun and rebase", checkStalls());
    return ok ? 0 : 1;
}
