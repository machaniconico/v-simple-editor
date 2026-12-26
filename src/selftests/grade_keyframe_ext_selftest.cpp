#include "../clipanim/ClipAnim.h"
#include "../Timeline.h"
#include "../MainWindow.h"
#include "../VideoPlayer.h"
#include "../GLPreview.h"
#include "../ProjectFile.h"
#include "../TimelineFrameRenderer.h"
#include "../libavcore/Encode.h"
#include "SelftestGate.h"
#include <QColor>
#include <QImage>
#include <QLabel>
#include <QPushButton>
#include <QSet>
#include <QTemporaryDir>
#include <cmath>
#include <cstdio>

namespace {
QString projectJson(const ClipInfo &clip)
{
    ProjectData data;
    data.videoTracks = {{clip}};
    return ProjectFile::toJsonString(data);
}
void animate(ClipInfo &clip, const QString &name, double from, double to)
{
    KeyframeTrack track(name, from);
    track.addKeyframe(0.0, from);
    track.addKeyframe(2.0, to);
    clip.keyframes.addTrack(track);
}
bool near(double a, double b) { return std::abs(a - b) < 0.01; }
bool writeFrameClip(const QString &path, int fps = 10)
{
    libavcore::EncodeRequest request;
    request.outputPath = path.toStdString();
    request.width = request.height = 64;
    request.fps = request.fpsNum = fps;
    request.fpsDen = 1;
    request.videoCodecName = "mpeg4";
    request.videoBitrateBits = 300000;
    request.hwVendorHint = "none";
    request.useHardwareAccel = false;
    libavcore::FrameEncoder encoder;
    if (encoder.open(request)) return false;
    QImage frame(64, 64, QImage::Format_RGB888);
    // The decoded hue must fall inside the 60-degree qualifier at t=1s.
    frame.fill(QColor::fromHsv(60, 190, 210));
    for (int i = 0; i < 2 * fps; ++i)
        if (!encoder.pushFrame(frame, i)) return false;
    return !encoder.finalize().has_value();
}
}

int runGradeKeyframeExtSelftest()
{
    selftest::GateTally tally;
    const auto check = [&](int gate, bool ok) { tally.gate(gate, ok); };
    ClipInfo clip;
    clip.duration = clip.outPoint = 2.0;
    clip.colorCorrection.brightness = 7.0;
    clip.colorCorrection.logMidG = 0.2;
    clip.colorCorrection.hueSatWarp.hueShiftDeg[2][11] = 11.0f;
    clip.hslSecondary.enabled = true;
    clip.hslSecondary.liftR = 0.1;
    const QString before = projectJson(clip);
    clipanim::resetExtendedGradeCallCountForTest();
    clipanim::setExtendedGradeDisabledForTest(true);
    ClipInfo bypass = clip;
    bypass.hslSecondary = clipanim::effectiveHslSecondaryAt(clip, 1.0);
    bypass.colorCorrection = clipanim::effectiveColorCorrectionAt(clip, 1.0);
    clipanim::setExtendedGradeDisabledForTest(false);
    ClipInfo evaluated = clip;
    evaluated.hslSecondary = clipanim::effectiveHslSecondaryAt(clip, 1.0);
    evaluated.colorCorrection = clipanim::effectiveColorCorrectionAt(clip, 1.0);
    check(1, projectJson(evaluated) == before && projectJson(bypass) == before
        && projectJson(clip) == before && clip.keyframes.tracks().isEmpty()
        && clipanim::extendedGradeCallCountForTest() == 0);

    animate(clip, QStringLiteral("grade.hsl.hueCenter"), 0.0, 120.0);
    // Compare the actual timeline renderer at the same timestamp with the
    // animated value and static references. The former source-text check did
    // not verify that the evaluated grade reached rendered pixels.
    QTemporaryDir renderTemp;
    const QString source = renderTemp.filePath("grade-source.mp4");
    const bool sourceReady = renderTemp.isValid() && writeFrameClip(source);
    ClipInfo renderClip;
    renderClip.filePath = source;
    renderClip.duration = renderClip.outPoint = 2.0;
    renderClip.hslSecondary.enabled = true;
    renderClip.hslSecondary.hueCenter = 0.0;
    renderClip.hslSecondary.hueRange = 20.0;
    renderClip.hslSecondary.softness = 0.0;
    renderClip.hslSecondary.satMin = 0.0;
    renderClip.hslSecondary.satMax = 1.0;
    renderClip.hslSecondary.lumaMin = 0.0;
    renderClip.hslSecondary.lumaMax = 1.0;
    renderClip.hslSecondary.liftG = 0.3;
    animate(renderClip, QStringLiteral("grade.hsl.hueCenter"), 0.0, 120.0);
    Timeline renderTimeline;
    renderTimeline.setProjectOutputConfig(64, 64, true);
    const auto renderAtOneSecond = [&](const ClipInfo &candidate) {
        renderTimeline.restoreFromProject(QVector<QVector<ClipInfo>>{{candidate}},
            QVector<QVector<ClipInfo>>{}, 0.0, -1.0, -1.0, 100);
        renderTimeline.refreshPlaybackSequence();
        return tlrender::renderFrameAt(&renderTimeline, 1000000, QSize(64, 64), 100000.0);
    };
    const QImage animatedFrame = sourceReady ? renderAtOneSecond(renderClip) : QImage();
    renderClip.keyframes = KeyframeManager{};
    renderClip.hslSecondary.hueCenter = 60.0;
    const QImage static60 = sourceReady ? renderAtOneSecond(renderClip) : QImage();
    renderClip.hslSecondary.hueCenter = 0.0;
    const QImage static0 = sourceReady ? renderAtOneSecond(renderClip) : QImage();
    renderClip.hslSecondary.enabled = false;
    const QImage unaffected = sourceReady ? renderAtOneSecond(renderClip) : QImage();
    const bool renderMatch = !animatedFrame.isNull() && animatedFrame == static60
        && static60 != unaffected && static0 == unaffected;
    const double h0 = clipanim::effectiveHslSecondaryAt(clip, 0.0).hueCenter;
    const double h1 = clipanim::effectiveHslSecondaryAt(clip, 1.0).hueCenter;
    const double h2 = clipanim::effectiveHslSecondaryAt(clip, 2.0).hueCenter;
    std::fprintf(stderr, "grade-keyframe-ext G2 sourceReady=%d framePresent=%d "
        "matchStatic60=%d static60DiffersUnaffected=%d static0EqualsUnaffected=%d "
        "h0=%g h1=%g h2=%g\n",
        sourceReady, !animatedFrame.isNull(), animatedFrame == static60,
        static60 != unaffected, static0 == unaffected, h0, h1, h2);
    check(2, near(h0, 0.0) && near(h1, 60.0) && near(h2, 120.0) && renderMatch);

    clip.colorCorrection.hueSatWarp = HueSatWarp{};
    animate(clip, QStringLiteral("grade.hueSatWarp.shift.0.0"), 0.0, 30.0);
    const auto warp = clipanim::effectiveColorCorrectionAt(clip, 1.0).hueSatWarp;
    bool otherDefault = true;
    for (int r = 0; r < HueSatWarp::kSatRings; ++r)
        for (int h = 0; h < HueSatWarp::kHueNodes; ++h) {
            if (r != 0 || h != 0) otherDefault &= warp.hueShiftDeg[r][h] == 0.0f;
            otherDefault &= warp.satScale[r][h] == 1.0f;
        }
    check(3, near(warp.hueShiftDeg[0][0], 15.0) && otherDefault);

    QSet<QString> names;
    bool valid = clipanim::warpGradeTracks().size() == 72
        && clipanim::hslGradeTracks().size() == 16;
    for (const auto &field : clipanim::hslGradeTracks()) {
        valid &= !names.contains(field.name);
        names.insert(field.name);
        animate(clip, field.name, 0.0, 2.0);
    }
    for (const auto &field : clipanim::warpGradeTracks()) {
        valid &= !names.contains(field.name) && field.ring >= 0
            && field.ring < HueSatWarp::kSatRings && field.hue >= 0
            && field.hue < HueSatWarp::kHueNodes;
        valid &= field.name == QStringLiteral("grade.hueSatWarp.%1.%2.%3")
            .arg(field.shift ? QStringLiteral("shift") : QStringLiteral("scale"))
            .arg(field.ring).arg(field.hue);
        names.insert(field.name);
        animate(clip, field.name, 0.0, 2.0);
    }
    for (bool log : {false, true})
        for (const auto &field : clipanim::sectionGradeTracks(log)) {
            valid &= !names.contains(field.name);
            names.insert(field.name);
            animate(clip, field.name, 0.0, 2.0);
        }
    const auto hsl = clipanim::effectiveHslSecondaryAt(clip, 1.0);
    const auto cc = clipanim::effectiveColorCorrectionAt(clip, 1.0);
    for (const auto &field : clipanim::hslGradeTracks())
        valid &= near(hsl.*(field.member), 1.0);
    for (const auto &field : clipanim::warpGradeTracks())
        valid &= near(field.shift ? cc.hueSatWarp.hueShiftDeg[field.ring][field.hue]
                                  : cc.hueSatWarp.satScale[field.ring][field.hue], 1.0);
    for (bool log : {false, true})
        for (const auto &field : clipanim::sectionGradeTracks(log))
            valid &= near(cc.*(field.member), 1.0);
    check(4, valid && names.size() == 72 + 16 + 18);

    ProjectData loaded;
    const bool restored = ProjectFile::fromJsonString(projectJson(clip), loaded);
    bool roundtrip = restored && !loaded.videoTracks.isEmpty()
        && !loaded.videoTracks.first().isEmpty();
    if (roundtrip) {
        const auto &copy = loaded.videoTracks.first().first();
        roundtrip &= projectJson(copy) == projectJson(clip);
        for (const auto &name : names) {
            const auto *track = copy.keyframes.track(name);
            roundtrip &= track && track->count() == 2
                && near(copy.keyframes.valueAt(name, 1.0, -1.0), 1.0);
        }
        roundtrip &= near(clipanim::effectiveHslSecondaryAt(copy, 1.0).hueCenter, 1.0)
            && near(clipanim::effectiveColorCorrectionAt(copy, 1.0).hueSatWarp.hueShiftDeg[0][0], 1.0);
    }
    check(5, roundtrip);
    // Drive the actual display path without waiting for the sequence debounce.
    MainWindow::HslPreviewCounts counts;
    MainWindow window;
    auto *timeline = window.m_timeline;
    auto *player = window.m_player;
    auto *gl = player->glPreview();
    player->setGLAcceleration(true);
    player->setSpecialCompositeProvider({});
    ClipInfo first;
    first.filePath = source;
    first.duration = first.outPoint = 2.0;
    first.leadInSec = 1.0;
    first.hslSecondary.enabled = true;
    first.hslSecondary.hueCenter = 85.0;
    first.hslSecondary.liftR = 0.2;
    ClipInfo second = first;
    second.leadInSec = 0.0;
    second.hslSecondary.hueCenter = 215.0;
    auto *track = timeline->videoTracks().first();
    track->setClips({first, second});
    timeline->saveUndoState(QStringLiteral("Static HSL"));
    timeline->sequenceChanged(timeline->computePlaybackSequence());
    player->pause();
    gl->setCompositeBakedMode(false);
    gl->setEffectsEnabled(true);
    QImage frame(64, 64, QImage::Format_ARGB32_Premultiplied);
    frame.fill(Qt::black);
    const auto present = [&](qint64 us) {
        player->displayFrame(frame, true, us, false);
    };
    const auto matches = [&](const HslSecondaryGrade &grade) {
        return gl->m_hslqEnabled == grade.enabled
            && near(gl->m_hslqHueCenter, grade.hueCenter)
            && near(gl->m_hslqLift[0], grade.liftR);
    };
    window.m_hslPreviewCountsForTest = &counts;
    clipanim::resetExtendedGradeCallCountForTest();
    for (int i = 0; i < 300; ++i) {
        const qint64 us = 1000000 + i * 5000;
        present(us);
        player->positionChanged(us / 1000000.0);
    }
    check(6, clipanim::extendedGradeCallCountForTest() == 0
        && !window.m_animatedHslCacheDirty && !window.m_hasAnyAnimatedHsl
        && counts.rebuilds == 0 && counts.scans == 0
        && counts.evaluations == 0 && counts.writes == 0);

    // setClips advances the generation before sequenceChanged. The display
    // timestamp differs from the player's position and includes a leading gap.
    ClipInfo keyed = first;
    animate(keyed, QStringLiteral("grade.hsl.hueCenter"), 0.0, 120.0);
    track->setClips({keyed, second});
    timeline->saveUndoState(QStringLiteral("Animated HSL"));
    counts = {};
    clipanim::resetExtendedGradeCallCountForTest();
    bool oneWritePerFrame = true;
    for (int i = 0; i < 10; ++i) {
        const qint64 us = 1100000 + i * 100000;
        present(us);
        oneWritePerFrame &= counts.writes == i + 1;
        player->positionChanged(us / 1000000.0);
        oneWritePerFrame &= counts.writes == i + 1;
    }
    check(7, oneWritePerFrame && counts.rebuilds == 1 && counts.scans == 20
        && counts.evaluations == 20 && clipanim::extendedGradeCallCountForTest() == 20
        && window.m_animatedHslPreview
        && near(gl->m_hslqHueCenter, 60.0));

    counts = {};
    present(3000000);
    const bool cut = matches(second.hslSecondary) && !window.m_animatedHslPreview;
    present(3100000);
    const bool restoredAtCut = cut && counts.writes == 1 && counts.evaluations == 1
        && counts.rebuilds == 0;

    present(2000000);
    counts = {};
    // The last clip's end is outside its half-open interval.
    present(5000000);
    check(8, restoredAtCut && !window.m_animatedHslPreview && matches(HslSecondaryGrade{})
        && counts.writes == 1 && counts.evaluations == 0 && counts.rebuilds == 0);

    present(2000000);
    counts = {};
    player->displaySpecialComposite(frame);
    const bool pending = gl->compositeBakedMode() && window.m_animatedHslPreview
        && counts.writes == 0;
    // A real gap seek uploads black directly, bypassing presentDisplay.
    const bool gap = player->seekToTimelineUs(500000, true)
        && player->timelinePositionUs() == 500000 && !gl->compositeBakedMode()
        && gl->effectsEnabled() && matches(HslSecondaryGrade{})
        && !window.m_animatedHslPreview && counts.writes == 1;
    check(9, pending && gap && player->seekToTimelineUs(600000, true)
        && !window.m_animatedHslPreview && matches(HslSecondaryGrade{})
        && counts.writes == 1 && counts.evaluations == 0);

    present(2000000);
    gl->setEffectsEnabled(false);
    timeline->undo();
    counts = {};
    present(2000000);
    const bool deferred = window.m_animatedHslPreview && counts.writes == 0;
    gl->setEffectsEnabled(true);
    present(2000000);
    present(2100000);
    const bool restoredAfterUndo = deferred && !window.m_hasAnyAnimatedHsl
        && !window.m_animatedHslPreview && matches(first.hslSecondary)
        && counts.writes == 1 && counts.rebuilds == 1;

    track = timeline->videoTracks().first();
    // Delete the sole HSL keyframe track before presenting a gap late in a
    // long sequence. The clips still have enabled static qualifiers.
    constexpr int clipsBeforeGap = 64;
    constexpr qint64 gapStartUs = 1000000 + clipsBeforeGap * 2000000LL;
    QVector<ClipInfo> clips(clipsBeforeGap + 1, second);
    clips.first() = keyed;
    clips.last().leadInSec = 1.0;
    track->setClips(clips);
    present(2000000);
    const bool animatedBeforeRemoval = window.m_animatedHslPreview
        && matches(clipanim::effectiveHslSecondaryAt(keyed, 1.0));

    clips.first().keyframes = KeyframeManager{};
    track->setClips(clips);
    counts = {};
    present(gapStartUs);
    const bool resetAfterRemoval = !window.m_hasAnyAnimatedHsl && !window.m_animatedHslPreview
        && matches(HslSecondaryGrade{}) && counts.rebuilds == 1 && counts.scans == 1
        && counts.evaluations == 0 && counts.writes == 1;
    counts = {};
    for (int i = 1; i <= 30; ++i)
        present(gapStartUs + i * 30000);
    check(10, restoredAfterUndo && animatedBeforeRemoval && resetAfterRemoval
        && !window.m_animatedHslPreview && matches(HslSecondaryGrade{})
        && counts.rebuilds == 0 && counts.scans == 0
        && counts.evaluations == 0 && counts.writes == 0);

    track->setClips({keyed, second});
    timeline->setProjectOutputConfig(96, 64, true);
    timeline->projectOutputConfigRestored(96, 64, true);
    timeline->sequenceChanged(timeline->computePlaybackSequence());
    player->pause();
    player->displaySpecialComposite(frame);
    counts = {};
    const bool sought = player->seekToTimelineUs(2500000, true);
    check(11, sought && !player->isPlaying() && window.m_projectConfig.explicitOutputResolution
        && player->m_projectOutputSize == QSize(96, 64) && !gl->compositeBakedMode()
        && gl->effectsEnabled() && window.m_animatedHslPreview
        && matches(clipanim::effectiveHslSecondaryAt(keyed, 1.5))
        && counts.writes == 1 && counts.evaluations == 3);

    // Click and display synchronously, without pumping the 50 ms debounce.
    QPushButton *hide = nullptr;
    for (auto *label : timeline->findChildren<QLabel *>(QStringLiteral("timelineTrackName"))) {
        if (label->property("defaultName").toString() == QStringLiteral("V1")) {
            hide = label->parentWidget()->findChild<QPushButton *>(
                QStringLiteral("timelineTrackHideButton"));
            break;
        }
    }
    int notifications = 0;
    const auto connection = QObject::connect(timeline, &Timeline::sequenceChanged,
        &window, [&]() { ++notifications; });
    const auto audioGen = timeline->audioClipGeneration();
    counts = {};
    if (hide) hide->click();
    present(2500000);
    const bool hidden = track->isHidden() && !window.m_hasAnyAnimatedHsl
        && !window.m_animatedHslPreview && matches(HslSecondaryGrade{})
        && counts.rebuilds == 1 && counts.writes == 1 && counts.evaluations == 0;
    if (hide) hide->click();
    present(2000000);
    QObject::disconnect(connection);
    check(12, hide && hidden && !track->isHidden() && notifications == 0
        && timeline->audioClipGeneration() == audioGen && window.m_animatedHslPreview
        && matches(clipanim::effectiveHslSecondaryAt(keyed, 1.0))
        && counts.rebuilds == 2 && counts.writes == 2 && counts.evaluations == 1);

    // At 30 fps the cut falls between microseconds. Stepping from 1.010 s
    // must present B once, with B's first keyed value already applied.
    constexpr int boundaryFps = 30;
    constexpr qint64 beforeCutUs = 1'010'000;
    constexpr qint64 entryStartUs = 1'033'334;
    const QString boundarySource = renderTemp.filePath("grade-boundary.mp4");
    const bool boundarySourceReady = renderTemp.isValid()
        && writeFrameClip(boundarySource, boundaryFps);
    ClipInfo cutA = first;
    cutA.filePath = boundarySource;
    cutA.leadInSec = 0.0;
    cutA.outPoint = 31.0 / boundaryFps;
    ClipInfo cutB = second;
    cutB.filePath = boundarySource;
    animate(cutB, QStringLiteral("grade.hsl.hueCenter"), 35.0, 120.0);
    const auto gradeAtBStart = clipanim::effectiveHslSecondaryAt(cutB, 0.0);
    timeline->setProjectOutputConfig(64, 64, false, boundaryFps);
    timeline->projectOutputConfigRestored(64, 64, false);
    track->setClips({cutA, cutB});
    timeline->sequenceChanged(timeline->computePlaybackSequence());
    const bool readyToStep = boundarySourceReady && !player->m_projectOutputSize.isValid()
        && player->seekToTimelineUs(beforeCutUs, true)
        && player->timelinePositionUs() == beforeCutUs && player->m_frameDurationUs == 33'333
        && !window.m_animatedHslPreview;
    int presentations = 0;
    qint64 displayUs = -1;
    bool gradeApplied = false;
    const auto displayConnection = QObject::connect(player, &VideoPlayer::aboutToDisplayGlFrame,
        &window, [&](qint64 us) {
            ++presentations;
            displayUs = us;
            gradeApplied = matches(gradeAtBStart) && counts.writes == 1;
        });
    counts = {};
    if (readyToStep) player->stepForward();
    QObject::disconnect(displayConnection);
    const bool landedAtCut = readyToStep && player->timelinePositionUs() == entryStartUs
        && presentations == 1 && displayUs == entryStartUs && gradeApplied
        && window.m_animatedHslPreview && matches(gradeAtBStart);

    // A 2x step can present at the decoded timeline time and then advance
    // the playhead to the full frame step. Deliver those two signals in order.
    ClipInfo fast = cutB;
    fast.speed = 2.0;
    track->setClips({fast});
    constexpr qint64 fastDisplayUs = 16'666;
    constexpr double fastLandingSec = 0.033333;
    const auto gradeAtDisplay = clipanim::effectiveHslSecondaryAt(fast, fastDisplayUs / 1000000.0);
    const auto gradeAtLanding = clipanim::effectiveHslSecondaryAt(fast, fastLandingSec);
    counts = {};
    player->aboutToDisplayGlFrame(fastDisplayUs);
    const bool appliedAtDisplay = matches(gradeAtDisplay) && counts.writes == 1
        && gl->m_hslqHueCenter == static_cast<float>(gradeAtDisplay.hueCenter);
    player->positionChanged(fastLandingSec);
    const bool appliedAtLanding = matches(gradeAtLanding) && counts.writes == 2
        && gl->m_hslqHueCenter == static_cast<float>(gradeAtLanding.hueCenter);
    player->aboutToDisplayGlFrame(33'333);
    player->positionChanged(fastLandingSec);
    check(13, landedAtCut && appliedAtDisplay && appliedAtLanding
        && window.m_animatedHslPreview && matches(gradeAtLanding)
        && counts.rebuilds == 1 && counts.evaluations == 4 && counts.writes == 2);

    window.m_hslPreviewCountsForTest = nullptr;
    return tally.finish("grade-keyframe-ext");
}
