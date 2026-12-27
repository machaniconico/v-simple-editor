#include "../VideoPlayer.h"
#include "../GLPreview.h"
#include "../libavcore/Encode.h"
#include <QApplication>
#include <QDebug>
#include <QEventLoop>
#include <QScopeGuard>
#include <QTemporaryDir>

#define CHECK_HUD(expr) do { if (!(expr)) { \
    qCritical() << "playback-perf-hud failed at" << __LINE__ << #expr; return 1; \
} } while (false)

int runPlaybackPerfHudSelftest()
{
    const auto old = qgetenv("VEDITOR_PERF_HUD");
    const auto restore = qScopeGuard([&] {
        if (old.isNull())
            qunsetenv("VEDITOR_PERF_HUD");
        else
            qputenv("VEDITOR_PERF_HUD", old);
    });
    QImage frame(320, 180, QImage::Format_RGB888);
    frame.fill(Qt::green);
    QImage baseline;
    qunsetenv("VEDITOR_PERF_HUD");
    for (const char *value : {"", "0", "01", "1 ", "on"}) {
        if (*value)
            qputenv("VEDITOR_PERF_HUD", value);
        VideoPlayer p;
        auto *gl = p.glPreview();
        CHECK_HUD(!p.m_stats && !gl->m_perfHudEnabled);
        if (!*value) {
            p.resize(960, 600);
            p.show();
            QApplication::processEvents();
        }
        p.m_playing = true;
        p.m_audioSequenceHadEntries = true;
        p.displayFrame(frame, true, 40000, false);
        if (baseline.isNull())
            baseline = p.m_currentFrameImage;
        CHECK_HUD(!baseline.isNull() && p.m_currentFrameImage == baseline);
        p.recordPerfPresentation(40000);
        p.handlePlaybackTick(); // no decoder, early exit
        gl->setPerfHudText("disabled");
        gl->displayFrame(frame, 40000);
        if (gl->isValid()) {
            CHECK_HUD(!gl->grabFramebuffer().isNull() && !gl->m_needsUpload);
        } else {
            // Same paint entry and successful draw handoff without a GL context.
            gl->beginVideoDraw();
            gl->finishVideoDraw(false);
        }
        gl->frameSwapped();
        gl->resetPerfHud();
        CHECK_HUD(!p.m_perfClockReads && !p.m_perfAudioReads && !p.m_perfRefreshes
                  && !p.m_submitHud && !gl->m_hudUpdateCount
                  && !gl->m_hudPaintCount && gl->m_hudImage.isNull() && !gl->m_submissionSerial);
    }

    qputenv("VEDITOR_PERF_HUD", "1");
    VideoPlayer p;
    auto *gl = p.glPreview();
    CHECK_HUD(p.m_stats && gl->m_perfHudEnabled);
    int presented = 0;
    qint64 lastUs = -1;
    QObject::connect(gl, &GLPreview::playbackPresented, &p, [&](qint64 us) {
        ++presented;
        lastUs = us;
    });
    gl->frameSwapped();
    CHECK_HUD(!presented && gl->m_currentFrame.isNull());
    gl->displayFrame(frame, 10000);
    CHECK_HUD(!gl->m_submittedFrame.serial); // hidden
    p.resize(960, 600);
    p.show();
    QApplication::processEvents();
    CHECK_HUD(gl->isVisible());
    p.m_playing = true;
    p.m_audioSequenceHadEntries = true;
    QImage payload;
    QObject::connect(&p, &VideoPlayer::frameComposited, &p, [&](const QImage &f) { payload = f; });
    p.displayFrame(frame, true, 40000, false);
    CHECK_HUD(payload == baseline && p.m_currentFrameImage == baseline);

    // Exercise the same handoff as a successful draw without depending on driver timing.
    gl->displayFrame(frame, 40000);
    const auto a = gl->m_submittedFrame.serial;
    gl->displayFrame(frame, 80000);
    const auto b = gl->m_submittedFrame.serial;
    CHECK_HUD(a && b > a && gl->lastUploadFormatForTest() == QImage::Format_RGB888);
    const auto paintVideo = [&] {
        gl->beginVideoDraw();
        if (gl->m_needsUpload)
            gl->finishVideoUpload(true);
        gl->finishVideoDraw(false);
    };
    paintVideo();
    CHECK_HUD(!presented && gl->m_drawnSubmission.serial == b);
    gl->setProjectCamera(Camera3D{});
    CHECK_HUD(gl->m_needsUpload && gl->m_submittedFrame.serial == b);
    paintVideo();
    gl->frameSwapped();
    CHECK_HUD(presented == 1 && lastUs == 80000 && gl->m_presentedFrameSeq == b);
    paintVideo();
    gl->frameSwapped();
    gl->setProjectCamera(Camera3D{});
    paintVideo();
    gl->frameSwapped();
    CHECK_HUD(presented == 1 && lastUs == 80000 && p.m_perfAudioReads == 1);
    const auto audioSampleNs = p.perfNowNs();
    const auto audioGeneration = p.m_mixer->audibleClockSnapshot(audioSampleNs).generation;
    p.m_stats->recordAvOffsetUs(audioSampleNs, 1000, audioGeneration);
    CHECK_HUD(p.m_stats->snapshot(audioSampleNs).hasAv);
    p.setPlaybackSpeed(2.0);
    const auto statsAtNewSpeed = p.m_stats->snapshot(audioSampleNs);
    CHECK_HUD(presented == 1 && p.m_perfAudioReads == 1
              && !statsAtNewSpeed.hasAv && statsAtNewSpeed.hudText(false).contains("A/V —"));
    p.setPlaybackSpeed(1.0);
    p.m_playbackTimer->stop();

    QImage next(frame.size(), frame.format());
    next.fill(Qt::red);
    gl->displayFrame(next, 120000);
    CHECK_HUD(gl->m_submittedFrame.serial > b && gl->m_needsUpload);
    gl->beginVideoDraw();
    gl->finishVideoUpload(false);
    gl->frameSwapped(); // no successful draw
    CHECK_HUD(presented == 1);
    gl->beginVideoDraw(); // Exposure repaint draws the old texture.
    gl->finishVideoDraw(false);
    CHECK_HUD(gl->m_drawnSubmission.serial == b);
    gl->frameSwapped();
    CHECK_HUD(presented == 1 && lastUs == 80000 && gl->m_presentedFrameSeq == b);
    gl->displayFrame(next, 120000);
    paintVideo();
    p.stop();
    gl->frameSwapped();
    CHECK_HUD(presented == 1 && !gl->m_drawnSubmission.serial);
    p.m_sequence.append(PlaybackEntry{});
    gl->displayFrame(frame, 160000);
    p.seek(50);
    CHECK_HUD(!gl->m_submittedFrame.serial && gl->m_hudImage.isNull());
    p.m_seekTimer->stop();
    p.m_pendingSeekMs = -1;
    p.m_sequence.clear();

    using Stats = playback::PlaybackStatsTracker;
    Stats stats;
    CHECK_HUD(stats.snapshot(0).hudText(false).contains("FPS —"));
    stats.recordPresented(0);
    stats.recordPresented(40000000);
    stats.recordAvOffsetUs(40000000, 1000, 1);
    stats.recordTick(40000000, 1000000, 2000000, 4000000, 3, 2, 4, Stats::PathKind::CPU);
    const auto s = stats.snapshot(40000000);
    const auto text = s.hudText(false);
    CHECK_HUD(text.contains("FPS 25.0") && text.contains("skip 3") && text.contains("A/V +1.0 ms")
              && text.contains("proxy 1/2 CPU 1/4") && text.contains("dec 1.0  comp 2.0  total 4.0 ms")
              && s.hudText(true).startsWith("submit FPS"));
    const QRectF video(10, 20, 900, 500);
    QRectF first;
    for (int dpr : {1, 2}) {
        gl->m_hudImage = GLPreview::makeHudImage(text, dpr);
        const QRectF r = gl->hudRect(video);
        CHECK_HUD(!r.isEmpty() && video.contains(r) && r.right() == video.right() - 6);
        CHECK_HUD(gl->hudRect(QRectF(0, 0, 2, 2)).isEmpty());
        if (dpr == 1)
            first = r;
        else
            CHECK_HUD(first == r);
        gl->m_textToolActive = gl->m_textToolHasRect = true;
        gl->m_textToolRect = r.toAlignedRect();
        CHECK_HUD(gl->hudRect(video).left() == video.left() + 6);
        TimecodeBurnInSettings tc;
        tc.enabled = true;
        tc.position = TimecodeBurnInSettings::TopRight;
        gl->setTimecodeBurnIn(tc, 25);
        const auto bottom = gl->hudRect(video);
        CHECK_HUD(bottom.bottom() == video.bottom() - 6 && video.contains(bottom));
        gl->m_textToolRect = bottom.toAlignedRect();
        CHECK_HUD(gl->hudRect(video).left() == video.left() + 6);
        gl->m_textToolActive = gl->m_textToolHasRect = false;
        gl->setTimecodeBurnIn({}, 25);
    }
    QImage hdr(frame.size(), QImage::Format_RGBA64);
    hdr.fill(Qt::blue);
    gl->displayFrame(hdr);
    CHECK_HUD(gl->lastUploadFormatForTest() == hdr.format() && gl->m_currentFrame == hdr);
    gl->displayFrame(frame);
    CHECK_HUD(gl->lastUploadFormatForTest() == frame.format() && gl->m_currentFrame == frame);
    if (gl->isValid()) {
        // Exercise actual paintGL and frameSwapped as well when a context exists.
        p.m_playing = true;
        const auto updates = gl->m_hudUpdateCount;
        gl->setPerfHudText(text);
        CHECK_HUD(gl->m_hudUpdateCount == updates + 1);
        gl->displayFrame(frame, 200000);
        gl->displayFrame(frame, 240000);
        QEventLoop loop;
        QObject::connect(gl, &GLPreview::playbackPresented, &loop, &QEventLoop::quit);
        QTimer::singleShot(3000, &loop, &QEventLoop::quit);
        loop.exec();
        CHECK_HUD(presented == 2 && lastUs == 240000 && gl->m_hudPaintCount);
        gl->repaint();
        QApplication::processEvents();
        CHECK_HUD(presented == 2 && gl->m_currentFrame == frame);
    } else {
        qWarning() << "playback-perf-hud SKIP live GL: no valid context";
    }
    p.pause();
    CHECK_HUD(gl->m_hudImage.isNull());

    playback::AudibleClockSnapshot audio;
    audio.validForSync = audio.hasAudiblePosition = true;
    audio.audibleUs = 2000;
    audio.confirmedConsumptionCount = 2;
    p.m_avSync.resetGuard(0);
    CHECK_HUD(p.m_avSync.inStartupGuard(80'000'000, audio));
    CHECK_HUD(p.m_avSync.inStartupGuard(199'999'999, audio));
    CHECK_HUD(!p.m_avSync.inStartupGuard(200'000'000, audio));
    audio.confirmedConsumptionCount = 1;
    CHECK_HUD(p.m_avSync.inStartupGuard(200'000'000, audio));

    p.setPreviewMaxLongSide(960);
    QImage composite(1920, 1080, QImage::Format_RGB888);
    composite.fill(Qt::blue);
    p.m_perfTick.active = true;
    for (const auto path : {Stats::PathKind::GPU, Stats::PathKind::Cache}) {
        p.m_perfTick.path = path;
        p.displayFrame(composite, true, 280000, false);
        CHECK_HUD(p.m_perfTick.size == composite.size());
        CHECK_HUD(gl->m_currentFrame.size() == QSize(960, 540));
    }

    QTemporaryDir mediaDir;
    CHECK_HUD(mediaDir.isValid());
    const auto mediaPath = mediaDir.filePath(QStringLiteral("seek.mkv"));
    libavcore::EncodeRequest request;
    request.outputPath = mediaPath.toStdString();
    request.videoCodecName = "ffv1";
    request.width = request.height = 64;
    request.fps = 25;
    libavcore::FrameEncoder encoder;
    CHECK_HUD(!encoder.open(request));
    QImage seekFrame(64, 64, QImage::Format_RGBA8888);
    seekFrame.fill(Qt::green);
    CHECK_HUD(encoder.pushFrame(seekFrame, 0));
    CHECK_HUD(!encoder.finalize());

    VideoPlayer seekPlayer;
    seekPlayer.loadFile(mediaPath);
    using Stage = VideoPlayer::PerfStage;
    seekPlayer.m_perfTick.active = true;
    seekPlayer.m_perfTick.mark = seekPlayer.perfNowNs();
    // The non-display seek is also used on entry to a timeline gap.
    CHECK_HUD(seekPlayer.seekInternal(0, false, true));
    CHECK_HUD(seekPlayer.m_perfTick.stage == Stage::Other);
    CHECK_HUD(seekPlayer.seekInternal(0, true, true));
    CHECK_HUD(seekPlayer.m_perfTick.stage == Stage::Other);
    // Forward resync seeks within the decode stage before decoding more frames.
    seekPlayer.changePerfStage(Stage::Decode);
    CHECK_HUD(seekPlayer.seekInternal(0, false, true));
    CHECK_HUD(seekPlayer.m_perfTick.stage == Stage::Decode);
    seekPlayer.changePerfStage(Stage::Other);

    qInfo() << "playback-perf-hud PASS (D3D11 interop requires separate hardware verification)";
    return 0;
}
