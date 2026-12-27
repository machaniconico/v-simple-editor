#include "playback/AvSyncController.h"
#include "playback/PlaybackDeadlineScheduler.h"

#include <QDebug>
#include <QScopeGuard>
#include <algorithm>
#include <cmath>

#ifdef QT_WIDGETS_LIB
#include "../VideoPlayer.h"
#include "../AudioMixer.h"
#include "../libavcore/Encode.h"
#include <QScopedValueRollback>
#include <QTemporaryDir>
#include <QTimer>
#endif

namespace {
using namespace playback;
using Scheduler = PlaybackDeadlineScheduler;
using Clock = AudibleClockTracker;
constexpr int64_t ms = 1'000'000;

#define CHECK_SYNC(expr) do { if (!(expr)) { \
    qCritical() << "av-sync-playback failed at" << __LINE__ << #expr; return 1; \
} } while (false)

int checkModes()
{
    const auto mode = qgetenv("VEDITOR_AV_SYNC");
    const auto force = qgetenv("VEDITOR_FORCE_FRAME_INTERVAL");
    const auto restore = qScopeGuard([&] {
        if (mode.isNull()) qunsetenv("VEDITOR_AV_SYNC");
        else qputenv("VEDITOR_AV_SYNC", mode);
        if (force.isNull()) qunsetenv("VEDITOR_FORCE_FRAME_INTERVAL");
        else qputenv("VEDITOR_FORCE_FRAME_INTERVAL", force);
    });
    qunsetenv("VEDITOR_AV_SYNC");
    qunsetenv("VEDITOR_FORCE_FRAME_INTERVAL");
    CHECK_SYNC(AvSyncController().mode() == AvSyncMode::Soft);
    for (const auto *name : {"OFF", "sOfT", "Full"}) {
        qputenv("VEDITOR_AV_SYNC", name);
        for (const auto *flag : {"0", "1", "-1"}) {
            qputenv("VEDITOR_FORCE_FRAME_INTERVAL", flag);
            AvSyncController sync;
            const bool off = *flag != '0' || *name == 'O';
            CHECK_SYNC(sync.mode() == (off ? AvSyncMode::Off :
                *name == 'F' ? AvSyncMode::Full : AvSyncMode::Soft));
            sync.resetGuard(0);
            AudibleClockSnapshot audio;
            audio.validForSync = true;
            audio.confirmedConsumptionCount = 2;
            audio.audibleUs = 170'000;
            for (int tick = 0; tick < 30; ++tick) {
                const auto adjustment = sync.computeAdjustment(audio, tick * 40 * ms, 0,
                    40 * ms, false, 1, true, true, false);
                CHECK_SYNC(off || tick < 5 ? adjustment == 0 : adjustment < 0);
            }
        }
    }
    return 0;
}

// Initial fill followed by independent 10 ms consumption observations.
void fill(Clock &clock, int64_t now, int count)
{
    clock.pull(38400, 38400, 19200, now, Clock::Output::Mapped);
    for (int i = 1; i <= count; ++i)
        clock.pull(38400, 21120, 1920, now + i * 10 * ms, Clock::Output::Mapped);
}

int checkGuards()
{
    AvSyncController sync;
    Clock clock;
    for (auto mode : {AvSyncMode::Soft, AvSyncMode::Full}) {
        sync.setModeForTesting(mode);
        for (int lead : {50'000, 83'000, 170'000}) {
            sync.resetGuard(0);
            clock.reset(lead - 20'000);
            fill(clock, 0, 2);
            auto adjust = [&](int64_t now, double speed = 1, bool active = true,
                              bool playing = true, bool walking = false) {
                return sync.computeAdjustment(clock.snapshot(now), now, 0, 40 * ms,
                                              false, speed, active, playing, walking);
            };
            CHECK_SYNC(clock.snapshot(20 * ms).audibleUs == lead);
            CHECK_SYNC(adjust(20 * ms) == 0);
            clock.reset(lead - 20'000);
            fill(clock, 179 * ms, 2);
            CHECK_SYNC(clock.snapshot(200 * ms - 1).validForSync);
            CHECK_SYNC(adjust(200 * ms - 1) == 0);
            CHECK_SYNC(adjust(200 * ms) < 0);
            CHECK_SYNC(adjust(200 * ms, 0.5) == 0 && adjust(200 * ms, 2) == 0);
            CHECK_SYNC(adjust(200 * ms, -1) == 0 && adjust(200 * ms, 1, false) == 0);
            CHECK_SYNC(adjust(200 * ms, 1, true, false) == 0);
            CHECK_SYNC(adjust(200 * ms, 1, true, true, true) == 0);
            const auto generation = clock.snapshot(200 * ms).generation;
            clock.seek(0, Clock::Seek::ContinuousBoundary, true, false);
            CHECK_SYNC(clock.snapshot(200 * ms).generation == generation && adjust(200 * ms) < 0);
            clock.reset(lead);
            CHECK_SYNC(clock.snapshot(500 * ms).generation != generation && adjust(500 * ms) == 0);
            fill(clock, 500 * ms, 1);
            CHECK_SYNC(clock.snapshot(510 * ms).validForSync && adjust(510 * ms) == 0);
            clock.pull(38400, 21120, 1920, 520 * ms, Clock::Output::Mapped);
            CHECK_SYNC(adjust(520 * ms) < 0);
        }
    }
    return 0;
}

int checkTiming(int fps)
{
    Scheduler timer;
    timer.setClipBoundaryRate(fps, 1001);
    const double period = timer.sourcePeriodNs();
    const auto band = std::max<int64_t>(10000, static_cast<int64_t>(period / 2000));
    const auto cap = std::min<int64_t>(2 * ms, static_cast<int64_t>(period * 0.05));
    AvSyncController sync;
    sync.setModeForTesting(AvSyncMode::Soft);
    sync.resetGuard(0);
    AudibleClockSnapshot audio;
    audio.validForSync = true;
    audio.confirmedConsumptionCount = 2;
    constexpr int64_t start = 1000 * ms;
    for (int sign : {-1, 1}) {
        timer.reset(start);
        int64_t total = 0;
        for (int i = 0; i < 60; ++i) {
            const auto now = timer.deadlineNs();
            const auto video = 1'000'000 + i * 1'001'000'000LL / fps;
            audio.audibleUs = 1'000'000 + (now - start) / 1000 + sign * 25'000;
            const auto error = audio.audibleUs - video;
            const auto adjust = [&](double ns, bool overrun) {
                return sync.computeAdjustment(audio, now, video, ns, overrun, 1, true, true, false);
            };
            CHECK_SYNC(timer.advanceFixed(now, 1, adjust) >= 0);
            const auto delta = timer.lastSyncAdjustNs();
            CHECK_SYNC(std::abs(delta) <= cap);
            CHECK_SYNC(std::abs(error) <= band ? delta == 0 : delta * sign < 0);
            CHECK_SYNC(now - start < 1000 * ms || std::abs(error) <= band);
            total += delta;
            CHECK_SYNC(timer.deadlineNs() == start + (i + 1) * 1'001'000'000'000LL / fps + total);
            CHECK_SYNC(timer.consume(timer.token()));
        }
        audio.audibleUs = 1'000'000 + sign * band;
        CHECK_SYNC(sync.computeAdjustment(audio, start, 1'000'000, period, false,
                                          1, true, true, false) == 0);
    }
    // A 2x clip still runs under global 1x transport. The mapped period
    // sets both the half-frame band and the correction cap.
    timer.reset(start);
    audio.audibleUs = 25'000;
    const auto mapped = [&](double ns, bool overrun) {
        return sync.computeAdjustment(audio, start, 0, ns, overrun, 1, true, true, false);
    };
    CHECK_SYNC(timer.advanceSource(start, 1, 2, 0, 0, nullptr, 0, 0, 0, mapped) >= 0);
    CHECK_SYNC(timer.lastSyncAdjustNs() == -static_cast<int64_t>(period * 0.025));
    audio.audibleUs = 10'000;
    CHECK_SYNC(mapped(15 * ms, false) == 0);
    audio.audibleUs++;
    CHECK_SYNC(mapped(15 * ms, false) == -1000);

    for (int spike : {80, 120}) {
        timer.reset(start);
        int64_t timelineUs = 0;
        CHECK_SYNC(timer.handoffClip(fps, 1001, 1'000'000, timelineUs, [] { return true; }));
        audio.audibleUs = timelineUs + 170'000;
        int64_t requested = -1;
        const int delay = timer.advanceSource(start + spike * ms, 1, 1, 0, 0, nullptr, 0, 0, 0,
            [&](double ns, bool overrun) {
                requested = sync.computeAdjustment(audio, start + spike * ms, timelineUs,
                                                    ns, overrun, 1, true, true, false);
                return requested;
            });
        CHECK_SYNC(requested == 0 && timer.lastSyncAdjustNs() == 0);
        CHECK_SYNC(delay == std::ceil(period * 0.75 / ms));
    }
    return 0;
}
} // namespace

int runAvSyncPlaybackSelftest()
{
    CHECK_SYNC(checkModes() == 0 && checkGuards() == 0);
    CHECK_SYNC(checkTiming(30000) == 0 && checkTiming(24000) == 0);
    qInfo() << "av-sync-playback core PASS";
#ifdef QT_WIDGETS_LIB
    QTemporaryDir dir;
    CHECK_SYNC(dir.isValid());
    const auto path = dir.filePath(QStringLiteral("sync.mkv"));
    libavcore::EncodeRequest request;
    request.outputPath = path.toStdString();
    request.videoCodecName = "ffv1";
    request.width = request.height = 64;
    request.fps = 25;
    libavcore::FrameEncoder encoder;
    CHECK_SYNC(!encoder.open(request));
    QImage image(64, 64, QImage::Format_RGBA8888);
    for (int i = 0; i < 25; ++i) {
        image.fill(QColor(i * 10, 0, 0));
        CHECK_SYNC(encoder.pushFrame(image, i));
    }
    CHECK_SYNC(!encoder.finalize());

    // Drive actual single-shot reservations synchronously. The mixer has
    // no device schedule, so its tracker can be fed synthetic PCM pulls.
    for (int cutTick : {0, 2, 5}) {
        PlaybackEntry first;
        first.filePath = path;
        first.clipOut = first.timelineEnd = cutTick ? cutTick / 25.0 : 1.0;
        QVector<PlaybackEntry> entries{first};
        if (cutTick) {
            PlaybackEntry second = first;
            second.sourceTrack = 1;
            second.timelineStart = first.timelineEnd;
            second.timelineEnd = 1.0;
            second.clipOut = 1.0 - first.timelineEnd;
            entries.append(second);
        }
        for (auto mode : {AvSyncMode::Off, AvSyncMode::Soft, AvSyncMode::Full}) {
            VideoPlayer player;
            player.m_avSync.setModeForTesting(mode);
            player.setSequence(entries);
            auto &mixer = *player.m_mixer;
            auto &timer = player.m_deadline;
            enum class Start { Cold, Resume, Seek, RestoreSpeed };
            for (auto pass : {Start::Cold, Start::Resume, Start::Seek, Start::RestoreSpeed}) {
                // Pre-age before each action so a missing guard reset fails.
                if (pass == Start::Resume || pass == Start::RestoreSpeed) {
                    if (pass == Start::Resume) player.pause();
                    CHECK_SYNC(player.seekToTimelineUs(0, true));
                    if (pass == Start::Resume) player.m_lastPlayCallTimer.invalidate();
                }
                player.m_avSync.resetGuard(Scheduler::nowNs() - 300 * ms);
                if (pass == Start::RestoreSpeed) {
                    QScopedValueRollback<AudioMixer *> noDevice(player.m_mixer, nullptr);
                    player.setPlaybackSpeed(2.0);
                    player.setPlaybackSpeed(1.0);
                } else if (pass == Start::Seek) {
                    CHECK_SYNC(player.seekToTimelineUs(0, true));
                    player.restartPlaybackDeadline();
                } else {
                    // Keep the OS sink stopped while feeding the real mixer tracker.
                    QScopedValueRollback<AudioMixer *> noDevice(player.m_mixer, nullptr);
                    player.play();
                }
                CHECK_SYNC(player.m_playing && timer.lastSyncAdjustNs() == 0);
                constexpr int leads[] = {50'000, 83'000, 170'000};
                for (int tick = 1; tick <= 9; ++tick) {
                    player.m_playbackTimer->stop();
                    CHECK_SYNC(timer.consume(player.m_timerToken));
                    const auto now = Scheduler::nowNs();
                    if (tick == 4)
                        player.m_avSync.resetGuard(now - 300 * ms);
                    const int64_t expected = tick * 40'000;
                    // Simulate a dry queue past the guard, then refill.
                    const int count = (tick == 4 || tick == 5) ? 0 : tick == 6 ? 1 : 2;
                    {
                        QMutexLocker lock(&mixer.m_controlMutex);
                        auto &clock = mixer.m_audibleClock;
                        clock.reset(expected + leads[(tick - 1) % 3] - count * 10'000);
                        if (count)
                            fill(clock, now - count * 10 * ms, count);
                    }
                    const auto generation = mixer.audibleClockSnapshot(now).generation;
                    const auto before = timer.deadlineNs();
                    const auto decoderSyncs = player.decoderSyncsForTest();
                    player.handlePlaybackTick();
                    CHECK_SYNC(player.m_playing && player.m_playbackTimer->isActive());
                    CHECK_SYNC(player.decoderSyncsForTest() == decoderSyncs);
                    CHECK_SYNC(player.m_lastPresentedMonoNs >= now);
                    CHECK_SYNC(player.m_lastPresentedTimelineUs == expected);
                    CHECK_SYNC(player.m_timelinePositionUs == expected);
                    CHECK_SYNC(player.m_activeEntry == (cutTick && tick >= cutTick ? 1 : 0));
                    // Only the actual cut can issue a mixer seek. With an
                    // inactive sink even a boundary seek starts a generation.
                    if (tick != cutTick)
                        CHECK_SYNC(mixer.audibleClockSnapshot().generation == generation);
                    const auto delta = timer.lastSyncAdjustNs();
                    CHECK_SYNC(tick <= 6 || mode == AvSyncMode::Off ? delta == 0 : delta < 0);
                    CHECK_SYNC(timer.deadlineNs() == before + 40 * ms + delta);
                }
            }
            player.pause();
        }
    }
    qInfo() << "av-sync-playback VideoPlayer PASS";
#endif
    return 0;
}
