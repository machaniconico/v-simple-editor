#include "AudioMixer.h"
#include "libavcore/AudioExtract.h"

#include <algorithm>
#include <QDebug>
#include <QEventLoop>
#include <QTemporaryDir>
#include <QTimer>

int runAudioPrerollSelftest()
{
    using Result = AudioMixer::PrerollResult;
    constexpr int frames = playback::preroll::targetFrames;
    constexpr int bytes = frames * AudioMixer::kBytesPerFrame;
    QTemporaryDir dir;
    QByteArray pcm(48'000 * AudioMixer::kBytesPerFrame, Qt::Uninitialized);
    auto *samples = reinterpret_cast<qint16 *>(pcm.data());
    for (int i = 0; i < 48'000; ++i) {
        const int value = i < 24'000 ? 4096 : 1024 + i - 24'000;
        samples[i * 2] = value;
        samples[i * 2 + 1] = -value;
    }
    PlaybackEntry clip;
    clip.filePath = dir.filePath(QStringLiteral("preroll.wav"));
    clip.timelineEnd = clip.clipOut = 1.0;
    QString error;
    if (!dir.isValid() || !libavcore::writePcm16AsWav(clip.filePath, pcm, 48000, 2, &error)) {
        qCritical() << "audio-preroll fixture" << error;
        return 1;
    }

    int starts = 0, resets = 0;
    bool resetSilent = true;
    QByteArray block;
    QIODevice *deferredPull = nullptr;
    bool deferResume = false;
    AudioMixer mixer;
    // Suppress only speculative refills so each seek starts with cold rings.
    mixer.m_manualRefillForTest = true;
    mixer.m_mockPull = [&](QIODevice *io, bool reset) {
        if (deferResume && !reset) {
            deferredPull = io;
            return;
        }
        const auto data = io->read(bytes);
        if (reset) {
            ++resets;
            resetSilent &= data == QByteArray(bytes, '\0');
        } else {
            ++starts;
            block = data;
        }
    };
    mixer.setSequence({clip});
    mixer.setTrackMute(0, true);
    bool skipped = false;
    mixer.prerollBounded([&](Result result) { skipped = result == Result::NotNeeded; });
    if (!skipped || starts || mixer.prerollPending()) return 1;
    mixer.setTrackMute(0, false);
    for (const int us : {0, 500'000}) {
        mixer.seekTo(us);
        // The ramp at 500 ms makes a missing block detectable. Hold the
        // resume pull until the old callback has returned to QIODevice.
        if (us == 500'000) {
            mixer.m_afterQueueObservationForTest = [&] {
                mixer.pause();
                deferResume = true;
                mixer.play();
                deferResume = false;
            };
        }
        const auto before = mixer.audibleClockSnapshot();
        bool prepared = false;
        QEventLoop loop;
        mixer.prerollBounded([&](Result result) {
            const auto after = mixer.audibleClockSnapshot();
            prepared = result == Result::Ready && mixer.masterClockUs() == us
                && before.generation == after.generation
                && before.confirmedConsumptionCount == after.confirmedConsumptionCount;
            mixer.play();
            loop.quit();
        });
        if (mixer.prerollPending()) {
            QTimer::singleShot(2000, &loop, &QEventLoop::quit);
            loop.exec();
        }
        if (us == 500'000) {
            mixer.m_afterQueueObservationForTest = {};
            if (!deferredPull || block != QByteArray(bytes, '\0') || mixer.masterClockUs() != us) {
                qCritical() << "audio-preroll stale pull advanced after pause/resume";
                return 1;
            }
            block = deferredPull->read(bytes);
        }
        if (!prepared || block != pcm.mid(us ? 24'000 * 4 : 0, bytes)) {
            qCritical() << "audio-preroll wrong first pull" << us << prepared << block.size();
            return 1;
        }
        mixer.pause();
    }
    if (!resetSilent || resets != 2 || starts != 2) return 1;

    const auto paused = mixer.audibleClockSnapshot();
    mixer.prerollBounded([&](Result result) {
        if (result == Result::Ready) mixer.play();
    });
    if (starts != 3 || block != pcm.mid(24'000 * 4 + bytes, bytes)
        || mixer.audibleClockSnapshot().generation != paused.generation) return 1;
    mixer.pause();

    mixer.m_passDelayForTest = 50;
    QVector<qint64> waits;
    for (int i = 0; i < 20; ++i) {
        mixer.seekTo(0);
        const int previous = starts;
        QElapsedTimer timer;
        QEventLoop loop;
        bool eventHandled = false, resumed = false;
        timer.start();
        mixer.prerollBounded([&](Result result) {
            resumed = result == Result::PartialTimeout && eventHandled;
            mixer.play();
            loop.quit();
        });
        waits.append(timer.nsecsElapsed());
        if (!mixer.prerollPending() || starts != previous) return 1;
        QTimer::singleShot(0, &loop, [&] { eventHandled = true; });
        if (i % 2) {
            mixer.stop();
            QTimer::singleShot(70, &loop, &QEventLoop::quit);
        } else {
            QTimer::singleShot(2000, &loop, &QEventLoop::quit);
        }
        loop.exec();
        if (i % 2) {
            if (mixer.isPlaying() || starts != previous) return 1;
        } else {
            if (!resumed || starts != previous + 1 || block != pcm.left(bytes)) return 1;
            qInfo() << "audio-preroll wait ns" << waits.last() << "start ns" << timer.nsecsElapsed();
            mixer.pause();
        }
    }
    std::sort(waits.begin(), waits.end());
    qInfo() << "audio-preroll wait p95 ns" << waits[18] << "late starts" << starts - 13;
    return waits[18] <= 25'000'000 && starts == 13 ? 0 : 1;
}
