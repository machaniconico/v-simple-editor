#include "SelftestRegistry.h"
#include "../AudioExportMix.h"
#include "../MainWindow.h"
#include "../SpeedRampData.h"
#include "../Timeline.h"
#include "../VideoPlayer.h"
#include "../libavcore/Encode.h"

double veditorComputeClipSourceTimeAtPlayhead(double playheadSec, double clipStartSec,
                                              double clipOutSec, const ClipInfo &clip);
int veditorApplySpeedRampToLinkedAudioTracks(Timeline *timeline, int videoClipIdx,
                                             const speedramp::SpeedRamp &ramp,
                                             bool atempoEnabled);

#include <QColor>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QImage>
#include <QPainter>
#include <QTemporaryDir>

#include <cmath>
#include <iostream>

namespace {

bool writeRampTestVideo(const QString &path, int width, int height, int fps, int frameCount)
{
    libavcore::EncodeRequest req;
    req.width = width;
    req.height = height;
    req.fps = fps;
    req.fpsNum = fps;
    req.fpsDen = 1;
    req.videoBitrateBits = 1000000;
    req.outputPath = path.toStdString();
    req.videoCodecName = "mpeg4";
    req.hwVendorHint = "none";
    req.useHardwareAccel = false;

    libavcore::FrameEncoder enc;
    if (enc.open(req))
        return false;

    QImage img(width, height, QImage::Format_RGB888);
    for (int i = 0; i < frameCount; ++i) {
        img.fill(QColor((i * 7) % 256, (255 - i * 3) % 256, (50 + i * 5) % 256));
        QPainter p(&img);
        p.fillRect((i * 4) % std::max(1, width - 12), 10, 12, height - 20, Qt::white);
        p.end();
        if (!enc.pushFrame(img, i))
            return false;
    }
    return !enc.finalize().has_value();
}

void pumpForMs(int ms)
{
    QElapsedTimer t;
    t.start();
    while (t.elapsed() < ms) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
    }
}

} // namespace

int runRampPlaybackSyncSelftest()
{
    int passed = 0;
    int failed = 0;
    auto gate = [&](const char *id, bool ok, const QString &detail) {
        if (ok) {
            ++passed;
            std::cout << "[PASS] " << id << ": " << detail.toStdString() << "\n";
        } else {
            ++failed;
            std::cout << "[FAIL] " << id << ": " << detail.toStdString() << "\n";
        }
    };

    // ── G1: SpeedRamp clampedEffectiveRamp / clampedTimelineToSourceUs / inverse ──
    {
        // (a) In-range ramp (1.5x) matches legacy timelineToSourceUs exactly.
        speedramp::SpeedRamp r15;
        r15.keyframes = {{0, 1.5}};
        const qint64 inRangeGot = r15.clampedTimelineToSourceUs(2'000'000, 1.0);
        const qint64 inRangeRef = r15.timelineToSourceUs(2'000'000);

        // (b) High overflow: entrySpeed=4.0 * ramp=5.0 = 20.0 -> clamped to 10.0.
        speedramp::SpeedRamp r5;
        r5.keyframes = {{0, 5.0}};
        const qint64 hiSrc = r5.clampedTimelineToSourceUs(1'000'000, 4.0);
        const qint64 hiInv = r5.clampedSourceToTimelineUs(hiSrc, 4.0);

        // (c) Low underflow: entrySpeed=0.2 * ramp=0.2 = 0.04 -> clamped to 0.1.
        speedramp::SpeedRamp r02;
        r02.keyframes = {{0, 0.2}};
        const qint64 loSrc = r02.clampedTimelineToSourceUs(2'000'000, 0.2);
        const qint64 loInv = r02.clampedSourceToTimelineUs(loSrc, 0.2);

        // (d) Variable ramp crossing kMaxSpeed=10.0:
        //     entrySpeed=2.0, ramp: t_scaled=0 -> 2.0 (eff 4.0), t_scaled=4s -> 8.0 (eff 16.0).
        //     In timeline space: t=0..2s, eff goes 4.0..16.0, crosses 10.0 at t=1.0s.
        //     Integral over [0,1s] = (4+10)/2 * 1 = 7.0s; over [1,2s] = 10.0 * 1 = 10.0s -> total 17.0s.
        speedramp::SpeedRamp rVar;
        rVar.keyframes = {{0, 2.0}, {4'000'000, 8.0}};
        const qint64 varSrc = rVar.clampedTimelineToSourceUs(2'000'000, 2.0);
        const qint64 varInv = rVar.clampedSourceToTimelineUs(varSrc, 2.0);

        const bool ok = (inRangeGot == inRangeRef)
            && (std::abs(hiSrc - 10'000'000) <= 10)
            && (std::abs(hiInv - 1'000'000) <= 10)
            && (std::abs(loSrc - 200'000) <= 10)
            && (std::abs(loInv - 2'000'000) <= 10)
            && (std::abs(varSrc - 17'000'000) <= 50)
            && (std::abs(varInv - 2'000'000) <= 50);
        gate("G1", ok,
             QStringLiteral("clamped SSOT: inRange=%1/%2 hi=%3us(inv %4us) lo=%5us(inv %6us) var=%7us(inv %8us)")
                 .arg(inRangeGot).arg(inRangeRef)
                 .arg(hiSrc).arg(hiInv)
                 .arg(loSrc).arg(loInv)
                 .arg(varSrc).arg(varInv));
    }

    // ── G2: Video ClipInfo + AudioExportMix + VideoPlayer A/V clamp parity ──
    {
        ClipInfo clip;
        clip.inPoint = 0.0;
        clip.outPoint = 30.0;
        clip.duration = 30.0;
        clip.speed = 4.0;
        clip.speedRamp.keyframes = {{0, 5.0}}; // 4.0 * 5.0 = 20.0 -> clamped 10.0

        const double videoSrc = clip.sourceSecondAtLocalTime(1.5);
        const double audioSrc = audioexport::variableRampSourceTimeSec(1.5, clip.speed, clip.speedRamp);
        const double videoInv = clip.localSecondAtSourceTime(videoSrc);

        ClipInfo lowClip;
        lowClip.inPoint = 0.0;
        lowClip.outPoint = 30.0;
        lowClip.duration = 30.0;
        lowClip.speed = 0.2;
        lowClip.speedRamp.keyframes = {{0, 0.2}}; // 0.04 -> clamped 0.1
        const double lowVideoSrc = lowClip.sourceSecondAtLocalTime(2.0);
        const double lowAudioSrc = audioexport::variableRampSourceTimeSec(2.0, lowClip.speed, lowClip.speedRamp);

        const bool ok = (std::abs(videoSrc - 15.0) < 1e-4)
            && (std::abs(audioSrc - 15.0) < 1e-4)
            && (std::abs(videoSrc - audioSrc) < 1e-5)
            && (std::abs(videoInv - 1.5) < 1e-4)
            && (std::abs(lowVideoSrc - 0.2) < 1e-4)
            && (std::abs(lowVideoSrc - lowAudioSrc) < 1e-5);
        gate("G2", ok,
             QStringLiteral("A/V clamp parity: hi video=%1s audio=%2s inv=%3s | lo video=%4s audio=%5s")
                 .arg(videoSrc, 0, 'f', 4).arg(audioSrc, 0, 'f', 4).arg(videoInv, 0, 'f', 4)
                 .arg(lowVideoSrc, 0, 'f', 4).arg(lowAudioSrc, 0, 'f', 4));
    }

    QTemporaryDir tmpDir;
    if (!tmpDir.isValid()) {
        gate("SETUP", false, QStringLiteral("failed to create temp dir"));
        return 1;
    }
    const QString videoPath = tmpDir.filePath(QStringLiteral("ramp_180f.mp4"));
    constexpr int kFps = 30;
    constexpr int kFrames = 180; // 6.0 seconds
    if (!writeRampTestVideo(videoPath, 96, 64, kFps, kFrames)) {
        gate("SETUP", false, QStringLiteral("failed to encode test video"));
        return 1;
    }

    // ── G3: VideoPlayer::effectiveClipSourceSpeedAt accuracy ────────────────
    {
        VideoPlayer player;
        PlaybackEntry e;
        e.filePath = videoPath;
        e.timelineStart = 0.0;
        e.timelineEnd = 4.0;
        e.clipIn = 0.0;
        e.clipOut = 6.0;
        e.speed = 1.0;
        player.setSequence({e});

        speedramp::SpeedRamp r15;
        r15.keyframes = {{0, 1.5}};
        player.setSpeedRamps({r15});
        const double s15 = player.effectiveClipSourceSpeedAt(0, 1'000'000);

        speedramp::SpeedRamp r05;
        r05.keyframes = {{0, 0.5}};
        player.setSpeedRamps({r05});
        const double s05 = player.effectiveClipSourceSpeedAt(0, 1'000'000);

        speedramp::SpeedRamp rVar;
        rVar.keyframes = {{0, 0.5}, {2'000'000, 2.0}};
        player.setSpeedRamps({rVar});
        const double sMid = player.effectiveClipSourceSpeedAt(0, 1'000'000); // midpoint = 1.25

        PlaybackEntry eHi = e;
        eHi.speed = 4.0;
        player.setSequence({eHi});
        speedramp::SpeedRamp r5;
        r5.keyframes = {{0, 5.0}};
        player.setSpeedRamps({r5});
        const double sClamp = player.effectiveClipSourceSpeedAt(0, 500'000); // clamped to 10.0

        const bool ok = (std::abs(s15 - 1.5) < 1e-6)
            && (std::abs(s05 - 0.5) < 1e-6)
            && (std::abs(sMid - 1.25) < 1e-6)
            && (std::abs(sClamp - 10.0) < 1e-6);
        gate("G3", ok,
             QStringLiteral("effectiveClipSourceSpeedAt: 1.5x=%1 0.5x=%2 varMid=%3 clamp=%4")
                 .arg(s15, 0, 'f', 3).arg(s05, 0, 'f', 3)
                 .arg(sMid, 0, 'f', 3).arg(sClamp, 0, 'f', 3));
    }

    // ── G4: Real-time 1.5x ramped playback advances timeline at ~1.0x wall time ──
    {
        VideoPlayer player;
        PlaybackEntry e;
        e.filePath = videoPath;
        e.timelineStart = 0.0;
        e.timelineEnd = 3.5;
        e.clipIn = 0.0;
        e.clipOut = 6.0;
        e.speed = 1.0;
        player.setSequence({e});
        speedramp::SpeedRamp r15;
        r15.keyframes = {{0, 1.5}};
        player.setSpeedRamps({r15});
        player.seek(0);
        pumpForMs(40);

        const double startPos = static_cast<double>(player.timelinePositionUs()) / 1e6;
        QElapsedTimer wall;
        wall.start();
        player.play();
        pumpForMs(900);
        player.pause();
        const double wallSec = wall.elapsed() / 1000.0;
        const double endPos = static_cast<double>(player.timelinePositionUs()) / 1e6;
        const double tlRatio = (endPos - startPos) / std::max(0.1, wallSec);

        // Historically S0-2 (b) measured 0.661-0.668 timeline-s per wall-s on 1.5x.
        // With Wave 40 clipSpeed pacing, timeline advances near 1.0x wall-time.
        const bool ok = (tlRatio >= 0.78 && tlRatio <= 1.35);
        gate("G4", ok,
             QStringLiteral("1.5x real-time pacing: start=%1s end=%2s wall=%3s ratio=%4 (was ~0.66)")
                 .arg(startPos, 0, 'f', 3).arg(endPos, 0, 'f', 3)
                 .arg(wallSec, 0, 'f', 3).arg(tlRatio, 0, 'f', 3));
    }

    // ── G5: Real-time 0.5x slow-ramp playback advances timeline at ~1.0x wall time ──
    {
        VideoPlayer player;
        PlaybackEntry e;
        e.filePath = videoPath;
        e.timelineStart = 0.0;
        e.timelineEnd = 4.0;
        e.clipIn = 0.0;
        e.clipOut = 6.0;
        e.speed = 1.0;
        player.setSequence({e});
        speedramp::SpeedRamp r05;
        r05.keyframes = {{0, 0.5}};
        player.setSpeedRamps({r05});
        player.seek(0);
        pumpForMs(40);

        const double startPos = static_cast<double>(player.timelinePositionUs()) / 1e6;
        QElapsedTimer wall;
        wall.start();
        player.play();
        pumpForMs(900);
        player.pause();
        const double wallSec = wall.elapsed() / 1000.0;
        const double endPos = static_cast<double>(player.timelinePositionUs()) / 1e6;
        const double tlRatio = (endPos - startPos) / std::max(0.1, wallSec);

        const bool ok = (tlRatio >= 0.75 && tlRatio <= 1.35);
        gate("G5", ok,
             QStringLiteral("0.5x slow-ramp pacing: start=%1s end=%2s wall=%3s ratio=%4")
                 .arg(startPos, 0, 'f', 3).arg(endPos, 0, 'f', 3)
                 .arg(wallSec, 0, 'f', 3).arg(tlRatio, 0, 'f', 3));
    }

    // ── G6: Identity 1.0x clip remains unchanged ────────────────────────────
    {
        VideoPlayer player;
        PlaybackEntry e;
        e.filePath = videoPath;
        e.timelineStart = 0.0;
        e.timelineEnd = 4.0;
        e.clipIn = 0.0;
        e.clipOut = 6.0;
        e.speed = 1.0;
        player.setSequence({e});
        player.setSpeedRamps({speedramp::SpeedRamp::identity()});
        const double s10 = player.effectiveClipSourceSpeedAt(0, 1'000'000);
        const bool ok = (std::abs(s10 - 1.0) < 1e-9);
        gate("G6", ok, QStringLiteral("identity 1.0x effectiveClipSourceSpeedAt=%1").arg(s10, 0, 'f', 3));
    }

    // ── G7: Wave 42 (F35 (iii)) Editing tools source-frame mapping with speed ramp / remap / reverse ──
    {
        ClipInfo ramped;
        ramped.filePath = videoPath;
        ramped.inPoint = 0.5;
        ramped.outPoint = 5.5;
        ramped.duration = 6.0;
        ramped.speed = 1.0;
        ramped.speedRamp.keyframes = {{0, 1.5}}; // 1.5x constant ramp

        const double got15 = veditorComputeClipSourceTimeAtPlayhead(1.0, 0.0, 5.5, ramped);
        const double exp15 = ramped.sourceSecondAtLocalTime(1.0); // 0.5 + 1.5 = 2.0

        // Variable ramp 0.5x -> 2.0x over 2s: at t=1.0s, integral = (0.5 + 1.25)/2 * 1.0 = 0.875s -> 1.375s
        ClipInfo varClip = ramped;
        varClip.speedRamp.keyframes = {{0, 0.5}, {2'000'000, 2.0}};
        const double gotVar = veditorComputeClipSourceTimeAtPlayhead(1.0, 0.0, 5.5, varClip);
        const double expVar = varClip.sourceSecondAtLocalTime(1.0);

        // Reversed clip: at t=1.0s on [0.5, 5.5] (1.0x), source = 5.5 - 1.0 = 4.5s
        ClipInfo revClip = ramped;
        revClip.speedRamp = speedramp::SpeedRamp::identity();
        revClip.reversed = true;
        const double gotRev = veditorComputeClipSourceTimeAtPlayhead(1.0, 0.0, 5.5, revClip);
        const double expRev = revClip.sourceSecondAtLocalTime(1.0);

        // Plain 1.0x clip stays unchanged: 0.5 + 1.0 = 1.5s
        ClipInfo plainClip = ramped;
        plainClip.speedRamp = speedramp::SpeedRamp::identity();
        const double gotPlain = veditorComputeClipSourceTimeAtPlayhead(1.0, 0.0, 5.5, plainClip);

        const bool ok = (std::abs(got15 - exp15) < 1e-6 && std::abs(got15 - 2.0) < 1e-6)
            && (std::abs(gotVar - expVar) < 1e-6 && std::abs(gotVar - 1.375) < 1e-3)
            && (std::abs(gotRev - expRev) < 1e-6 && std::abs(gotRev - 4.5) < 1e-6)
            && (std::abs(gotPlain - 1.5) < 1e-6);
        gate("G7", ok,
             QStringLiteral("edit-tool F35(iii): 1.5x=%1(exp %2) var=%3(exp %4) rev=%5(exp %6) plain=%7")
                 .arg(got15, 0, 'f', 3).arg(exp15, 0, 'f', 3)
                 .arg(gotVar, 0, 'f', 3).arg(expVar, 0, 'f', 3)
                 .arg(gotRev, 0, 'f', 3).arg(expRev, 0, 'f', 3)
                 .arg(gotPlain, 0, 'f', 3));
    }

    // ── G8: Wave 44 (F14) Linked audio ramp propagation without polluting unrelated A1 clip ──
    {
        Timeline tl;
        ClipInfo v0;
        v0.filePath = videoPath;
        v0.duration = 2.0;
        v0.outPoint = 2.0;
        v0.linkGroup = 42;
        if (!tl.videoTracks().isEmpty() && tl.videoTracks().first())
            tl.videoTracks().first()->addClip(v0);

        // A1[0] is unrelated BGM (different linkGroup=0, different file), A1[1] is linked audio (linkGroup=42)
        ClipInfo bgm;
        bgm.filePath = QStringLiteral("bgm_unrelated.wav");
        bgm.duration = 1.0;
        bgm.outPoint = 1.0;
        bgm.linkGroup = 0;

        ClipInfo linkedAudio;
        linkedAudio.filePath = videoPath;
        linkedAudio.duration = 2.0;
        linkedAudio.outPoint = 2.0;
        linkedAudio.linkGroup = 42;

        if (!tl.audioTracks().isEmpty() && tl.audioTracks().first()) {
            tl.audioTracks().first()->addClip(bgm);
            tl.audioTracks().first()->addClip(linkedAudio);
        }

        speedramp::SpeedRamp r15;
        r15.keyframes = {{0, 1.5}};
        const int updated = veditorApplySpeedRampToLinkedAudioTracks(&tl, 0, r15, true);
        const auto aClips = (!tl.audioTracks().isEmpty() && tl.audioTracks().first())
            ? tl.audioTracks().first()->clips() : QVector<ClipInfo>{};
        const bool ok = (updated == 1)
            && (aClips.size() == 2)
            && aClips[0].speedRamp.isIdentity() && !aClips[0].atempoEnabled
            && !aClips[1].speedRamp.isIdentity() && aClips[1].atempoEnabled
            && std::abs(aClips[1].speedRamp.speedAt(0) - 1.5) < 1e-9;
        gate("G8", ok,
             QStringLiteral("F14 linked audio ramp: updated=%1 bgmIdentity=%2 linkedSpeed=%3")
                 .arg(updated)
                 .arg(aClips.size() >= 1 ? aClips[0].speedRamp.isIdentity() : false)
                 .arg(aClips.size() >= 2 ? aClips[1].speedRamp.speedAt(0) : -1.0, 0, 'f', 2));
    }

    std::cout << "ramp-playback-sync summary: " << passed << " PASS, " << failed << " FAIL, 0 SKIP\n";
    return failed == 0 ? 0 : 1;
}
