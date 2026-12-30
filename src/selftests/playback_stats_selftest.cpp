#include "playback/PlaybackStatsTracker.h"
#include "playback/AudibleClockTracker.h"
#include <QDebug>
#include <climits>
#include <cmath>

int runPlaybackStatsSelftest()
{
    using Tracker = playback::PlaybackStatsTracker;
    using Path = Tracker::PathKind;
    Tracker t;
    int failures = 0;
    const auto check = [&](bool ok, const char *name) {
        if (!ok) {
            qCritical() << "playback-stats FAIL" << name;
            ++failures;
        }
    };
    constexpr int64_t ms = 1'000'000;
    t.recordAvOffsetUs(100, 1000, 2);
    t.recordAvOffsetUs(99, -1000, 1);
    check(t.snapshot(100).avMs == 1 && t.snapshot(100).hudText(false).contains("+1.0"),
          "late previous generation");
    t.recordAvOffsetUs(101, -1000, 1);
    t.recordAvOffsetUs(99, -1000, 2);
    t.recordAvOffsetUs(99, -1000, 3);
    check(t.snapshot(101).avMs == 1, "reject older generation or timestamp");
    t.recordAvOffsetUs(102, -2000, 3);
    check(t.snapshot(102).avMs == -2, "advance generation on valid timestamp");

    playback::AudibleClockSnapshot invalid;
    invalid.generation = 2;
    t.resetSession();
    t.recordAvOffsetUs(0, 1000, 1);
    check(t.snapshot(0).hasAv, "valid generation before invalidation");
    t.recordAudio(ms, 1000, invalid);
    t.recordAvOffsetUs(2*ms, 1000, 1);
    check(t.snapshot(2*ms).hudText(false).contains("A/V —"),
          "invalid new generation blocks older valid audio");

    t.resetSession();
    t.recordAudio(0, 1000, invalid);
    t.recordAvOffsetUs(ms, 1000, 1);
    check(!t.snapshot(ms).hasAv, "initial invalid generation blocks older valid audio");
    t.recordAvOffsetUs(2*ms, 1000, 2);
    invalid.generation = 1;
    t.recordAudio(3*ms, 1000, invalid);
    check(t.snapshot(3*ms).hasAv, "old invalid generation preserves current audio");

    t.resetSession();
    t.recordTick(0, -1, -1, ms, 0, 0, 1, Path::Direct);
    check(t.snapshot(0).hudText(false).contains("proxy —"), "empty tick before first proxy");
    t.recordTick(ms, 2*ms, 3*ms, 6*ms, 0, 2, 4, Path::CPU, 480, 270);
    t.recordTick(2*ms, -1, -1, ms, 0, 0, 1, Path::Direct);
    auto held = t.snapshot(2*ms);
    check(held.path == Path::CPU && held.decodeDivisor == 2 && held.canvasDivisor == 4
          && held.width == 480 && held.height == 270
          && held.hudText(false).contains("proxy 1/2 CPU 1/4"), "empty tick holds proxy");
    t.recordTick(2100*ms, -1, -1, ms, 0, 0, 1, Path::Direct);
    held = t.snapshot(2100*ms);
    check(held.hudText(false).contains("proxy 1/2 CPU 1/4")
          && held.decodeMs < 0 && held.composeMs < 0 && held.totalMs == 1,
          "gap holds proxy after stage samples expire");

    t.resetSession();
    check(!t.snapshot(0).hasFps && !t.snapshot(0).hasTick, "empty");
    t.recordPresented(0);
    check(!t.snapshot(0).hasFps, "single");
    t.recordPresented(0);
    t.recordPresented(-1);
    check(!t.snapshot(0).hasFps, "duplicate and backwards");
    t.recordPresented(40 * ms);
    t.recordPresented(80 * ms);
    auto s = t.snapshot(80 * ms);
    check(s.hasFps && s.fps == 25, "40 ms");
    t.recordTick(0, 2*ms, 3*ms, 6*ms, 0, 1, 1, Path::CPU);
    t.recordTick(ms, 4*ms, 5*ms, 10*ms, 2, 2, 4, Path::CPU);
    s = t.snapshot(ms);
    check(s.decodeDivisor == 2 && s.canvasDivisor == 4, "proxy");
    t.recordTick(2*ms, -1, -1, 2*ms, 1, 4, 1, Path::Cache, 320, 180);
    s = t.snapshot(2*ms);
    check(s.decodeMs == 3 && s.composeMs == 4 && s.totalMs == 6 && s.skipped == 3,
          "stage means and skips");
    check(s.path == Path::Cache && s.hudText(false).contains("Cache 320x180"), "cache");
    t.recordAvOffsetUs(0, 1000, 1);
    check(t.snapshot(0).avMs == 1 && t.snapshot(0).hudText(false).contains("+1.0"), "lead");
    t.recordAvOffsetUs(ms, -1000, 1);
    check(t.snapshot(ms).hasAv && t.snapshot(ms).avMs == 0, "signed mean");
    t.recordAvOffsetUs(2*ms, -1000, 2);
    s = t.snapshot(80*ms);
    check(s.hasAv && s.avMs == -1 && s.fps == 25 && s.skipped == 3, "generation and lag");
    playback::AudibleClockSnapshot a;
    a.generation = 2;
    a.audibleUs = 2000;
    a.hasAudiblePosition = true;
    t.recordAudio(80*ms, 1000, a);
    s = t.snapshot(80*ms);
    check(!s.hasAv && s.hasFps && s.hasTick, "invalid audio only");
    a.validForSync = true;
    a.confirmedConsumptionCount = 1;
    t.recordAudio(80*ms, 1000, a);
    check(!t.snapshot(80*ms).hasAv, "startup");
    a.confirmedConsumptionCount = 2;
    t.recordAudio(80*ms, 1000, a);
    check(t.snapshot(80*ms).avMs == 1, "audio minus video");
    t.recordAudio(251*ms, 1000, a);
    check(!t.snapshot(251*ms).hasAv, "stale");
    a.observedMonoNs = 260*ms;
    t.recordAudio(260*ms, 1000, a);
    a.hasAudiblePosition = false;
    t.recordAudio(261*ms, 1000, a);
    check(!t.snapshot(261*ms).hasAv, "missing position");
    check(t.snapshot(2040*ms).hasFps && !t.snapshot(2040*ms+1).hasFps, "inclusive window");
    t.recordTick(2200*ms, 0, -1, ms, 0, 1, 1, Path::Direct);
    s = t.snapshot(2200*ms);
    check(!s.hasFps && s.hasTick && s.composeMs < 0 && s.decodeMs == 0 && !s.skipped,
          "stalled presentation and direct");
    check(t.shouldRefreshHud(0) && !t.shouldRefreshHud(-1) && !t.shouldRefreshHud(250*ms-1)
          && t.shouldRefreshHud(250*ms) && !t.shouldRefreshHud(250*ms), "4 Hz");
    t.resetSession();
    check(!t.snapshot(2200*ms).hasTick && t.shouldRefreshHud(0), "reset");
    for (int i = 0; i < 520; ++i) {
        const auto now = i < 8 ? i*ms : (i+100)*ms;
        t.recordPresented(now);
        t.recordTick(now, INT64_MAX, 0, INT64_MAX, INT_MAX, 1, 1, Path::GPU);
        t.recordAvOffsetUs(now, i < 8 ? -1000 : 1000, 1);
    }
    s = t.snapshot(620*ms);
    check(s.fps == 1000 && s.skipped == 512LL*INT_MAX && s.avMs == 1
          && std::isfinite(s.totalMs), "capacity and retained span");
    s = t.snapshot(2620*ms);
    check(!s.hasAv && !s.hasTick && !s.hasFps, "all expired");
    t.resetSession();
    t.recordTick(0, -1, -1, ms, 0, 1, 1, Path::Cache);
    s = t.snapshot(0);
    check(s.decodeMs < 0 && s.composeMs < 0 && s.totalMs == 1, "unexecuted cache stages");
    t.recordPresented(INT64_MIN);
    t.recordPresented(INT64_MAX);
    t.recordAvOffsetUs(INT64_MAX, INT64_MIN, UINT64_MAX);
    t.recordTick(INT64_MAX, INT64_MIN, 0, INT64_MAX, INT_MIN, 0, -1, Path::Cache);
    a.hasAudiblePosition = true;
    a.generation = UINT64_MAX;
    a.observedMonoNs = INT64_MIN;
    t.recordAudio(INT64_MAX, 0, a);
    check(!t.snapshot(INT64_MAX).hasAv, "extreme observation age");
    t.recordAvOffsetUs(INT64_MAX, INT64_MIN, UINT64_MAX);
    s = t.snapshot(INT64_MAX);
    check(!s.hasFps && std::isfinite(s.avMs) && s.decodeMs < 0 && !s.skipped
          && s.hudText(true).contains("dec —") && t.shouldRefreshHud(INT64_MIN)
          && t.shouldRefreshHud(INT64_MAX), "extremes");
    if (!failures)
        qInfo() << "playback-stats PASS";
    return failures ? 1 : 0;
}
