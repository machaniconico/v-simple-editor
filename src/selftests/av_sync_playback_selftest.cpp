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
#include "../libavcore/AudioExtract.h"
#include <QEventLoop>
#include <QFile>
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

int checkCatchupLimits()
{
    AvSyncController sync;
    sync.setModeForTesting(AvSyncMode::Full);
    sync.resetGuard(0);
    AudibleClockSnapshot audio;
    audio.validForSync = true;
    audio.confirmedConsumptionCount = 2;
    CatchupCandidate frame{0, 40'000, 400'000, 40 * ms};
    const auto skip = [&](int count = 0, int64_t elapsed = 0, int64_t now = 200 * ms) {
        return sync.shouldSkipNextFrame(audio, now, frame, count, elapsed, 1, true, true, false);
    };
    for (int error : {-40'000, 0, 40'000, 60'000, 60'001, 120'000}) {
        audio.audibleUs = frame.timelineUs + error;
        CHECK_SYNC(skip() == (error > 60'000));
        CHECK_SYNC(skip(1) == (error > 40'000));
    }
    CHECK_SYNC(!skip(2) && skip(1, 20 * ms - 1) && !skip(1, 20 * ms));
    CHECK_SYNC(!skip(0, 0, 200 * ms - 1));
    for (double speed : {-1.0, 0.5, 2.0})
        CHECK_SYNC(!sync.shouldSkipNextFrame(audio, 200 * ms, frame, 0, 0, speed, true, true, false));
    for (int disabled = 0; disabled < 3; ++disabled)
        CHECK_SYNC(!sync.shouldSkipNextFrame(audio, 200 * ms, frame, 0, 0, 1,
                                              disabled != 0, disabled != 1, disabled == 2));
    audio.validForSync = false;
    CHECK_SYNC(!skip());
    audio.validForSync = true;
    audio.confirmedConsumptionCount = 1;
    CHECK_SYNC(!skip());
    audio.confirmedConsumptionCount = 2;
    CatchupPath path;
    CHECK_SYNC(!path.allowsSkip());
    path.monotonicPresentation = true;
    CHECK_SYNC(path.allowsSkip());
    for (auto excluded : {&CatchupPath::composite, &CatchupPath::timelineDriven,
                          &CatchupPath::nested, &CatchupPath::resyncing}) {
        path.*excluded = true;
        CHECK_SYNC(!path.allowsSkip());
        path.*excluded = false;
    }
    for (int prev : {-1, 40'000, 80'000}) {
        frame.previousUs = prev;
        CHECK_SYNC(!skip());
    }
    frame.previousUs = 0;
    frame.entryEndUs = 120'000;
    CHECK_SYNC(!skip());
    ++frame.entryEndUs;
    CHECK_SYNC(skip());
    for (int next : {-1, 39'999, 40'000, 120'001, 140'000})
        CHECK_SYNC(!sync.canReplace(frame, next, audio.audibleUs));
    CHECK_SYNC(!sync.canReplace(frame, 80'000, 80'000));
    CHECK_SYNC(sync.canReplace(frame, 80'000, 80'001));
    sync.finishTick(1, true);
    CHECK_SYNC(!skip());
    sync.finishTick(0, false);
    CHECK_SYNC(!skip());
    sync.finishTick(0, true);
    CHECK_SYNC(skip());
    CHECK_SYNC(sync.computeAdjustment(audio, 200 * ms, frame.timelineUs, frame.periodNs,
                                      false, 1, true, true, false, 1) == 0);
    return 0;
}

int checkSpike(int fps, AvSyncMode mode, int delayMs, bool cut)
{
    Scheduler timer;
    timer.setClipBoundaryRate(fps, 1001);
    timer.reset(0);
    const auto period = timer.sourcePeriodNs();
    const auto pts = [fps](int n) -> int64_t { return n * 1'001'000'000LL / fps; };
    AvSyncController sync;
    sync.setModeForTesting(mode);
    sync.resetGuard(0);
    Clock clock;
    clock.reset(0);
    fill(clock, 0, 0);
    int64_t observed = 0;
    const auto snapshot = [&](int64_t now) {
        while (observed + 10 * ms <= now) {
            observed += 10 * ms;
            clock.pull(38400, 21120, 1920, observed, Clock::Output::Mapped);
        }
        return clock.snapshot(now);
    };
    const auto generation = snapshot(0).generation;
    constexpr int spike = 18;
    int64_t now = 0, video = 0, recoveryStart = 0;
    int index = -1, peak = 0, previousSkips = 0;
    bool recovered = false;
    for (int tick = 0; tick < 70; ++tick) {
        if (tick == spike) {
            now += delayMs * ms;
            recoveryStart = now;
        }
        if (cut && tick == spike) {
            CHECK_SYNC(timer.handoffClip(fps, 1001, pts(spike), video, [] { return true; }));
            CHECK_SYNC(clock.seek(video, Clock::Seek::ContinuousBoundary, true, false)
                       == Clock::Action::Preserve);
        }
        const auto audio = snapshot(now);
        CHECK_SYNC(audio.generation == generation && (tick == 0 || audio.validForSync));
        const int64_t end = cut && tick < spike ? pts(spike) : pts(100);
        CatchupPath path;
        path.monotonicPresentation = tick > 1 && !(cut && (tick == spike || tick == spike + 1));
        int skipped = 0;
        ++index;
        while (path.allowsSkip()) {
            CatchupCandidate candidate{video, pts(index), end, period};
            if (!sync.shouldSkipNextFrame(audio, now, candidate, skipped, skipped * ms,
                                          1, true, true, false))
                break;
            CHECK_SYNC(skipped < 2 && !previousSkips && mode == AvSyncMode::Full);
            CHECK_SYNC(tick >= spike && pts(index + 1) < end);
            CHECK_SYNC(sync.canReplace(candidate, pts(index + 1), audio.audibleUs));
            video = pts(index++);
            ++skipped;
        }
        peak = std::max(peak, skipped);
        previousSkips = skipped;
        video = pts(index);
        if (skipped)
            timer.rebaseAfterCatchup(now);
        now += (1 + skipped) * ms;
        const auto shown = snapshot(now);
        const auto error = std::abs(shown.audibleUs - video);
        if (tick >= spike && mode == AvSyncMode::Full) {
            if (!recovered)
                CHECK_SYNC(now - recoveryStart <= 1000 * ms);
            recovered = recovered || error <= period / 1000;
            if (recovered)
                CHECK_SYNC(error <= period / 1000);
        }
        const auto adjust = [&](double ns, bool overrun) {
            return sync.computeAdjustment(shown, now, video, ns, overrun, 1, true, true, false, skipped);
        };
        const int wait = timer.advanceSource(now, 1, 1, video, 0, nullptr, 0, 0, 0, adjust);
        CHECK_SYNC(wait >= 0 && timer.consume(timer.token()));
        CHECK_SYNC(!skipped || timer.lastSyncAdjustNs() >= 0);
        if (skipped)
            CHECK_SYNC(std::abs(timer.deadlineNs() - (now - (1 + skipped) * ms) - period) <= 1);
        CHECK_SYNC(mode != AvSyncMode::Off || timer.lastSyncAdjustNs() == 0);
        sync.finishTick(skipped, true);
        now += wait * ms;
    }
    CHECK_SYNC(mode == AvSyncMode::Full ? recovered && peak > 0 : peak == 0);
    if (mode == AvSyncMode::Full && !cut && delayMs == 120)
        CHECK_SYNC(peak == 2);
    return 0;
}
} // namespace

int runAvSyncPlaybackSelftest()
{
    CHECK_SYNC(checkModes() == 0 && checkGuards() == 0);
    CHECK_SYNC(checkTiming(30000) == 0 && checkTiming(24000) == 0);
    CHECK_SYNC(checkCatchupLimits() == 0);
    for (int fps : {30000, 24000})
        for (auto mode : {AvSyncMode::Off, AvSyncMode::Soft, AvSyncMode::Full})
            for (int delay : {80, 120})
                for (bool cut : {false, true})
                    CHECK_SYNC(checkSpike(fps, mode, delay, cut) == 0);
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
    QImage image(64, 64, QImage::Format_RGB888);
    for (int i = 0; i < 25; ++i) {
        image.fill(QColor(i * 10, 0, 0));
        CHECK_SYNC(encoder.pushFrameRgb24(image.constBits(), image.bytesPerLine(), i));
    }
    CHECK_SYNC(!encoder.finalize());

    // The 15 ms seek timer must not cancel a later asynchronous play().
    {
        PlaybackEntry video;
        video.filePath = path;
        video.clipOut = video.timelineEnd = 1.0;
        PlaybackEntry audio = video;
        audio.filePath = dir.filePath(QStringLiteral("seek.wav"));
        const QByteArray pcm(48'000 * AudioMixer::kBytesPerFrame, '\1');
        QString error;
        CHECK_SYNC(libavcore::writePcm16AsWav(audio.filePath, pcm, 48000, 2, &error));

        PlaybackEntry proxy = video;
        proxy.filePath = dir.filePath(QStringLiteral("proxy.mkv"));
        CHECK_SYNC(QFile::copy(video.filePath, proxy.filePath));
        PlaybackEntry shortened = video;
        shortened.clipOut = shortened.timelineEnd = 0.5;
        PlaybackEntry replacementAudio = audio;
        replacementAudio.filePath = dir.filePath(QStringLiteral("replacement.wav"));
        CHECK_SYNC(QFile::copy(audio.filePath, replacementAudio.filePath));

        enum class Update { None, Video, Audio, Both, ProxySwitch, ShortenVideo, NoAudio,
                            Empty, Pause, Stop, Seek, TimelineSeek, Reverse };
        for (auto update : {Update::None, Update::Video, Update::Audio, Update::Both,
                            Update::ProxySwitch, Update::ShortenVideo, Update::NoAudio, Update::Empty,
                            Update::Pause, Update::Stop, Update::Seek,
                            Update::TimelineSeek, Update::Reverse}) {
            VideoPlayer player;
            auto &mixer = *player.m_mixer;
            mixer.m_manualRefillForTest = true;
            mixer.m_passDelayForTest = 100;
            mixer.m_mockPull = [](QIODevice *, bool) {};
            player.setSequence({video});
            player.setAudioSequence({audio});
            const int seekMs = update == Update::ShortenVideo ? 800 : 500;
            player.seek(seekMs);
            CHECK_SYNC(player.m_seekTimer->isActive());
            player.play();
            CHECK_SYNC(!player.m_seekTimer->isActive() && player.m_pendingSeekMs < 0);
            CHECK_SYNC(mixer.prerollPending() && !player.m_playing);
            CHECK_SYNC(player.m_seekBar->value() == seekMs);

            const bool shouldPlay = update <= Update::NoAudio;
            bool updatedWhilePending = false;
            double reportedPosition = -1.0;
            int starts = 0;
            QEventLoop loop;
            QObject::connect(&player, &VideoPlayer::positionChanged, &loop,
                             [&](double position) { reportedPosition = position; });
            QObject::connect(&player, &VideoPlayer::stateChanged, &loop, [&](bool playing) {
                if (playing) {
                    ++starts;
                    if (shouldPlay)
                        loop.quit();
                }
            });
            QTimer::singleShot(50, Qt::PreciseTimer, &loop, [&] {
                updatedWhilePending = mixer.prerollPending() && !player.m_playing;
                switch (update) {
                case Update::None: break;
                case Update::Video: player.setSequence({proxy}); break;
                case Update::Audio: player.setAudioSequence({replacementAudio}); break;
                case Update::Both:
                    player.setSequence({proxy});
                    player.setAudioSequence({replacementAudio});
                    mixer.setSpeedRamps({});
                    mixer.setAtempoFlags({});
                    break;
                case Update::ProxySwitch: {
                    const bool wasPlaying = player.isPlaying() || player.hasPendingPlayStart();
                    if (wasPlaying)
                        player.pause();
                    player.setSequence({proxy});
                    player.seek(seekMs);
                    if (wasPlaying)
                        player.play();
                    break;
                }
                case Update::ShortenVideo: player.setSequence({shortened}); break;
                case Update::NoAudio: player.setAudioSequence({}); break;
                case Update::Empty:
                    player.setSequence({});
                    player.setAudioSequence({replacementAudio});
                    break;
                case Update::Pause:
                    QObject::connect(&player, &VideoPlayer::durationChanged,
                                     &player, &VideoPlayer::pause, Qt::SingleShotConnection);
                    player.setSequence({proxy});
                    break;
                case Update::Stop:
                    player.setSequence({proxy});
                    player.stop();
                    break;
                case Update::Seek: player.seek(600); break;
                case Update::TimelineSeek: player.seekToTimelineUs(600'000, true); break;
                case Update::Reverse: player.setPlaybackSpeed(-1.0); break;
                }
            });
            QTimer::singleShot(shouldPlay ? 2000 : 300, &loop, &QEventLoop::quit);
            loop.exec();
            CHECK_SYNC(updatedWhilePending);
            CHECK_SYNC(starts == (shouldPlay ? 1 : 0) && player.m_playing == shouldPlay);
            CHECK_SYNC(!mixer.prerollPending());
            CHECK_SYNC(mixer.isPlaying() == (shouldPlay && update != Update::NoAudio));
            if (update == Update::ShortenVideo) {
                CHECK_SYNC(player.m_seekBar->maximum() == 500);
                CHECK_SYNC(player.m_seekBar->value() == 500);
                CHECK_SYNC(reportedPosition == 0.5);
                CHECK_SYNC(player.m_currentPositionUs == 500'000);
                CHECK_SYNC(mixer.masterClockUs() == 500'000);
                CHECK_SYNC(!player.m_seekTimer->isActive() && player.m_pendingSeekMs < 0);
            } else if (shouldPlay && update != Update::NoAudio) {
                CHECK_SYNC(mixer.masterClockUs() == 500'000);
            }
            player.pause();
        }

        enum class PendingAction { Toggle, SpeedDown, SetSpeed, SpeedUp };
        for (auto action : {PendingAction::Toggle, PendingAction::SpeedDown,
                            PendingAction::SetSpeed, PendingAction::SpeedUp}) {
            VideoPlayer player;
            auto &mixer = *player.m_mixer;
            mixer.m_manualRefillForTest = true;
            mixer.m_passDelayForTest = 100;
            mixer.m_mockPull = [](QIODevice *, bool) {};
            player.setSequence({video});
            player.setAudioSequence({audio});
            if (action == PendingAction::Toggle || action == PendingAction::SpeedDown)
                player.togglePlay();
            else
                player.play();
            CHECK_SYNC(player.hasPendingPlayStart() && !player.m_playing);

            QEventLoop loop;
            if (action == PendingAction::Toggle) {
                player.togglePlay();
                CHECK_SYNC(!player.hasPendingPlayStart());
                QTimer::singleShot(300, &loop, &QEventLoop::quit);
                loop.exec();
                CHECK_SYNC(!player.m_playing && !mixer.isPlaying() && !mixer.prerollPending());
            } else if (action == PendingAction::SpeedDown) {
                player.speedDown();
                CHECK_SYNC(player.m_playing && player.m_playbackSpeed < 0.0);
                CHECK_SYNC(!mixer.isPlaying() && !mixer.prerollPending());
            } else {
                player.setPlaybackSpeed(2.0);
                CHECK_SYNC(player.hasPendingPlayStart() && !player.m_playing);
                if (action == PendingAction::SpeedUp) {
                    player.speedUp();
                    CHECK_SYNC(player.hasPendingPlayStart() && !player.m_playing);
                }
                QObject::connect(&player, &VideoPlayer::stateChanged, &loop, [&](bool playing) {
                    if (playing)
                        loop.quit();
                });
                QTimer::singleShot(2000, &loop, &QEventLoop::quit);
                loop.exec();
                const double expectedSpeed = action == PendingAction::SetSpeed ? 2.0 : 1.0;
                CHECK_SYNC(player.m_playing && std::abs(player.m_playbackSpeed - expectedSpeed) < 1e-6);
                CHECK_SYNC(mixer.isPlaying() && !mixer.prerollPending());
            }
            player.pause();
        }
    }

    // Drive actual single-shot reservations synchronously. The mixer has
    // no device schedule, so its tracker can be fed synthetic PCM pulls.
    // Tick 8 places a same-track cut directly on the first large valid lead.
    for (int cutTick : {0, 2, 5, 8}) {
        PlaybackEntry first;
        first.filePath = path;
        first.clipOut = first.timelineEnd = cutTick ? cutTick / 25.0 : 1.0;
        QVector<PlaybackEntry> entries{first};
        if (cutTick) {
            PlaybackEntry second = first;
            second.sourceTrack = cutTick == 8 ? 0 : 1;
            second.timelineStart = first.timelineEnd;
            second.timelineEnd = 1.0;
            second.clipOut = 1.0 - first.timelineEnd;
            entries.append(second);
        }
        for (auto mode : {AvSyncMode::Off, AvSyncMode::Soft, AvSyncMode::Full}) {
            int positionUpdates = 0;
            VideoPlayer player;
            QObject::connect(&player, &VideoPlayer::positionChanged, &player,
                             [&](double) { ++positionUpdates; });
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
                int totalSkipped = 0;
                for (int tick = 1; tick <= 9; ++tick) {
                    player.m_playbackTimer->stop();
                    CHECK_SYNC(timer.consume(player.m_timerToken));
                    const auto now = Scheduler::nowNs();
                    if (tick == 4)
                        player.m_avSync.resetGuard(now - 300 * ms);
                    const int64_t expected = (tick + totalSkipped) * 40'000;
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
                    const auto rejects = player.staleReprojectionRejectsForTest();
                    positionUpdates = 0;
                    player.handlePlaybackTick();
                    const int skipped = player.m_skippedThisTick;
                    totalSkipped += skipped;
                    // Tick 7 is below threshold. Tick 8 can catch up only on
                    // uninterrupted V1. Tick 9 must honor cooldown or the cut.
                    const bool catchup = mode == AvSyncMode::Full && !cutTick && tick == 8;
                    CHECK_SYNC(catchup ? skipped >= 1 && skipped <= 2 : skipped == 0);
                    CHECK_SYNC(player.staleReprojectionRejectsForTest() == rejects);
                    CHECK_SYNC(player.m_playing && player.m_playbackTimer->isActive());
                    CHECK_SYNC(player.decoderSyncsForTest() == decoderSyncs);
                    CHECK_SYNC(player.m_lastPresentedMonoNs >= now);
                    CHECK_SYNC(player.m_lastPresentedTimelineUs == expected + skipped * 40'000);
                    CHECK_SYNC(player.m_timelinePositionUs == expected + skipped * 40'000);
                    CHECK_SYNC(player.m_activeEntry == (cutTick && tick >= cutTick ? 1 : 0));
                    // Only the actual cut can issue a mixer seek. With an
                    // inactive sink even a boundary seek starts a generation.
                    if (tick != cutTick)
                        CHECK_SYNC(mixer.audibleClockSnapshot().generation == generation);
                    const auto delta = timer.lastSyncAdjustNs();
                    if (tick <= 6 || mode == AvSyncMode::Off || skipped)
                        CHECK_SYNC(delta == 0);
                    else if (tick == cutTick)
                        // Only an active, continuous sink can retain the valid lead.
                        CHECK_SYNC(delta <= 0);
                    else
                        CHECK_SYNC(delta < 0);
                    const auto afterTick = Scheduler::nowNs();
                    if (skipped) {
                        CHECK_SYNC(positionUpdates == 1);
                        CHECK_SYNC(timer.deadlineNs() >= now + 40 * ms);
                        CHECK_SYNC(timer.deadlineNs() <= player.m_lastPresentedMonoNs + 40 * ms);
                    } else if (delta == 0 && afterTick > before + 3 * 40 * ms) {
                        // Synchronous boundary preroll / disk open on Windows can exceed
                        // arm()'s 2 * period overrun threshold and rebase deadline to now.
                        const auto dl = timer.deadlineNs();
                        CHECK_SYNC(dl == before + 40 * ms
                                   || (dl >= before + 3 * 40 * ms && dl <= afterTick));
                    } else {
                        CHECK_SYNC(timer.deadlineNs() == before + 40 * ms + delta);
                    }
                }
            }
            player.pause();
        }
    }
    qInfo() << "av-sync-playback VideoPlayer PASS";
#endif
    return 0;
}
