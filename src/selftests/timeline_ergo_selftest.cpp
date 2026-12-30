#include "SelftestRegistry.h"
#include "../Timeline.h"
#include "../UndoManager.h"
#include "../Timecode.h"
#include <QApplication>
#include <QMouseEvent>
#include <QPaintEvent>
#include <QRegion>
#include <QScrollBar>

#include <QSignalBlocker>

#include <cmath>
#include <cstdio>

namespace {
ClipInfo clip(double duration, double gap = 0.0, int group = 0)
{
    ClipInfo result;
    result.filePath = QStringLiteral("/selftests/timeline-ergo.mov");
    result.displayName = QStringLiteral("操作テスト");
    result.duration = duration;
    result.outPoint = duration;
    result.leadInSec = gap;
    result.linkGroup = group;
    return result;
}

void baseline(Timeline &timeline)
{
    timeline.undoManager()->clear();
    timeline.undoManager()->saveState(timeline.currentState(), QStringLiteral("Baseline"));
}

bool near(double a, double b)
{
    return std::fabs(a - b) < 1e-6;
}

bool sameClipPayload(const ClipInfo &a, const ClipInfo &b)
{
    // Duplication changes placement and link identity, so omit leadInSec/linkGroup.
    return a.filePath == b.filePath && a.displayName == b.displayName
        && near(a.duration, b.duration) && near(a.inPoint, b.inPoint)
        && near(a.outPoint, b.outPoint) && near(a.speed, b.speed)
        && near(a.volume, b.volume) && near(a.pan, b.pan)
        && a.reversed == b.reversed && a.audioChannelMode == b.audioChannelMode
        && near(a.opacity, b.opacity) && near(a.videoScale, b.videoScale)
        && near(a.videoDx, b.videoDx) && near(a.videoDy, b.videoDy)
        && near(a.rotation2DDegrees, b.rotation2DDegrees)
        && a.visible == b.visible && a.effects.size() == b.effects.size();
}

bool sameTracks(const QVector<QVector<ClipInfo>> &a, const QVector<QVector<ClipInfo>> &b)
{
    if (a.size() != b.size()) return false;
    for (int t = 0; t < a.size(); ++t) {
        if (a[t].size() != b[t].size()) return false;
        for (int c = 0; c < a[t].size(); ++c) {
            const auto &x = a[t][c];
            const auto &y = b[t][c];
            if (x.filePath != y.filePath || !near(x.duration, y.duration)
                || !near(x.inPoint, y.inPoint) || !near(x.outPoint, y.outPoint)
                || !near(x.leadInSec, y.leadInSec) || x.linkGroup != y.linkGroup)
                return false;
        }
    }
    return true;
}
} // namespace

int runTimelineErgoSelftest()
{
    int passed = 0;
    int failed = 0;
    auto gate = [&](int number, bool ok) {
        std::fprintf(stderr, "[timeline-ergo] %s G%d\n", ok ? "PASS" : "FAIL", number);
        ok ? ++passed : ++failed;
    };

    {
        Timeline timeline;
        const QVector<ClipInfo> clips{clip(2.0, 0.0, 7), clip(2.0), clip(2.0, 1.0)};
        timeline.restoreFromProject(QVector<QVector<ClipInfo>>{clips, clips, clips},
                                    QVector<QVector<ClipInfo>>{clips, clips, clips},
                                    2.0, -1.0, -1.0, 100);
        timeline.videoTracks()[1]->setLocked(true);
        timeline.audioTracks()[1]->setLocked(true);
        timeline.videoTracks()[2]->setHidden(true);
        timeline.audioTracks()[2]->setHidden(true);
        // Existing linked selection must not leak into excluded tracks.
        timeline.videoTracks()[1]->setSelectedClip(0);
        baseline(timeline);
        timeline.selectAllClips();
        const auto excludedEmpty = [&]() {
            return timeline.videoTracks()[1]->selectedClips().isEmpty()
                && timeline.audioTracks()[1]->selectedClips().isEmpty()
                && timeline.videoTracks()[2]->selectedClips().isEmpty()
                && timeline.audioTracks()[2]->selectedClips().isEmpty();
        };
        gate(1, timeline.videoTracks()[0]->selectedClips() == QList<int>({0, 1, 2})
                && timeline.audioTracks()[0]->selectedClips() == QList<int>({0, 1, 2})
                && excludedEmpty() && !timeline.canUndo());

        timeline.selectClipsFromPlayhead(true);
        bool ok = timeline.videoTracks()[0]->selectedClips() == QList<int>({1, 2})
            && timeline.audioTracks()[0]->selectedClips() == QList<int>({1, 2})
            && excludedEmpty();
        timeline.selectClipsFromPlayhead(false);
        ok = ok && timeline.videoTracks()[0]->selectedClips() == QList<int>({0})
            && timeline.audioTracks()[0]->selectedClips() == QList<int>({0})
            && excludedEmpty();
        timeline.setPlayheadPosition(3.0); // The straddling clip belongs to neither side.
        timeline.selectClipsFromPlayhead(true);
        ok = ok && timeline.videoTracks()[0]->selectedClips() == QList<int>({2});
        timeline.selectClipsFromPlayhead(false);
        ok = ok && timeline.videoTracks()[0]->selectedClips() == QList<int>({0});
        timeline.setPlayheadPosition(4.5); // Gap between the second and third clips.
        timeline.selectClipsFromPlayhead(true);
        ok = ok && timeline.videoTracks()[0]->selectedClips() == QList<int>({2});
        timeline.selectClipsFromPlayhead(false);
        ok = ok && timeline.videoTracks()[0]->selectedClips() == QList<int>({0, 1});
        gate(2, ok && !timeline.canUndo());
    }

    bool bladeOk = false;
    {
        Timeline timeline;
        const QVector<ClipInfo> clips{clip(4.0, 1.0, 1), clip(2.0, 1.0)};
        timeline.restoreFromProject(QVector<QVector<ClipInfo>>{clips, clips, clips},
                                    QVector<QVector<ClipInfo>>{clips, clips},
                                    3.0, -1.0, -1.0, 100);
        timeline.videoTracks()[1]->setLocked(true);
        timeline.audioTracks()[1]->setLocked(true);
        timeline.videoTracks()[2]->setHidden(true); // Hidden, unlocked tracks are bladed.
        timeline.clearSelection();
        baseline(timeline);
        const TimelineState before = timeline.currentState();
        const int undoIndex = timeline.undoManager()->currentIndex();
        bool ok = !timeline.hasAnySelection();
        timeline.bladeAllTracksAtPlayhead();
        const auto v = timeline.videoTracks()[0]->clips();
        const auto a = timeline.audioTracks()[0]->clips();
        ok = ok && v.size() == 3 && a.size() == 3
            && timeline.videoTracks()[1]->clipCount() == 2
            && timeline.audioTracks()[1]->clipCount() == 2
            && timeline.videoTracks()[2]->clipCount() == 3
            && timeline.undoManager()->currentIndex() == undoIndex + 1;
        if (v.size() == 3 && a.size() == 3) {
            ok = ok && near(v[0].effectiveDuration(), 2.0) && near(v[1].effectiveDuration(), 2.0)
                && near(a[0].effectiveDuration(), 2.0) && near(a[1].effectiveDuration(), 2.0)
                && near(v[0].leadInSec, 1.0) && near(v[1].leadInSec, 0.0)
                && near(v[2].leadInSec, 1.0) && v[0].linkGroup == 1
                && v[1].linkGroup > 0 && v[1].linkGroup != 1
                && v[1].linkGroup == a[1].linkGroup;
        }
        timeline.bladeAllTracksAtPlayhead(); // New cut boundary is a no-op.
        ok = ok && timeline.undoManager()->currentIndex() == undoIndex + 1;
        timeline.undo();
        const TimelineState restored = timeline.currentState();
        ok = ok && sameTracks(before.videoTracks, restored.videoTracks)
            && sameTracks(before.audioTracks, restored.audioTracks) && !timeline.canUndo();
        int noOpMessages = 0;
        QObject::connect(&timeline, &Timeline::statusMessageRequested, &timeline,
                         [&](const QString &message, int) { if (!message.isEmpty()) ++noOpMessages; });
        for (double position : {1.0, 5.0, 5.5, 6.0, 8.0}) {
            timeline.setPlayheadPosition(position);
            timeline.bladeAllTracksAtPlayhead();
        }
        ok = ok && noOpMessages == 5 && !timeline.canUndo()
            && sameTracks(before.videoTracks, timeline.currentState().videoTracks)
            && sameTracks(before.audioTracks, timeline.currentState().audioTracks);
        bladeOk = ok;
    }
    {
        Timeline timeline;
        const QVector<ClipInfo> clips{clip(4.0), clip(2.0)};
        timeline.restoreFromProject(QVector<QVector<ClipInfo>>{clips},
                                    QVector<QVector<ClipInfo>>{},
                                    2.0, -1.0, -1.0, 100);
        timeline.videoTracks()[0]->setSelectedClip(1);
        baseline(timeline);
        const TimelineState before = timeline.currentState();
        const int undoIndex = timeline.undoManager()->currentIndex();
        int primaryNotifications = 0;
        int trackNotifications = 0;
        QObject::connect(&timeline, &Timeline::clipSelected, &timeline,
                         [&](int primary) { if (primary == 2) ++primaryNotifications; });
        QObject::connect(&timeline, &Timeline::clipSelectedOnTrack, &timeline,
                         [&](int trackIndex, int primary) {
                             if (trackIndex == 0 && primary == 2) ++trackNotifications;
                         });
        timeline.bladeAllTracksAtPlayhead();
        bool ok = primaryNotifications >= 1 && trackNotifications >= 1
            && timeline.videoTracks()[0]->selectedClips() == QList<int>({2})
            && timeline.videoTracks()[0]->clipCount() == 3
            && timeline.undoManager()->currentIndex() == undoIndex + 1;
        timeline.undo();
        const TimelineState restored = timeline.currentState();
        ok = ok && sameTracks(before.videoTracks, restored.videoTracks)
            && sameTracks(before.audioTracks, restored.audioTracks)
            && timeline.videoTracks()[0]->selectedClips() == QList<int>({1})
            && timeline.undoManager()->currentIndex() == undoIndex && !timeline.canUndo();
        gate(3, bladeOk && ok);
    }
    {
        Timeline timeline;
        // Common gaps [2,4), [6,8); only V2 is empty at [0.5,1).
        const QVector<ClipInfo> full{clip(2.0), clip(2.0, 2.0), clip(2.0, 2.0)};
        const QVector<ClipInfo> partial{clip(0.5), clip(1.0, 0.5), clip(2.0, 2.0), clip(2.0, 2.0)};
        timeline.restoreFromProject(QVector<QVector<ClipInfo>>{full, partial},
                                    QVector<QVector<ClipInfo>>{full, full},
                                    0.0, -1.0, -1.0, 100);
        timeline.audioTracks()[1]->setLocked(true);
        baseline(timeline);
        const auto before = timeline.currentState();
        const auto serial = timeline.undoManager()->saveSerial();
        timeline.closeAllGaps();
        bool ok = timeline.undoManager()->saveSerial() == serial + 1;
        for (auto *track : {timeline.videoTracks()[0], timeline.audioTracks()[0]}) {
            const auto &c = track->clips();
            ok = ok && c.size() == 3 && near(c[1].leadInSec, 0.0) && near(c[2].leadInSec, 0.0);
        }
        const auto &v2 = timeline.videoTracks()[1]->clips();
        ok = ok && v2.size() == 4 && near(v2[1].leadInSec, 0.5)
            && near(v2[2].leadInSec, 0.0) && near(v2[3].leadInSec, 0.0)
            && sameTracks({full}, {timeline.audioTracks()[1]->clips()});
        timeline.closeAllGaps();
        ok = ok && timeline.undoManager()->saveSerial() == serial + 1;
        timeline.undo();
        ok = ok && sameTracks(before.videoTracks, timeline.currentState().videoTracks)
            && sameTracks(before.audioTracks, timeline.currentState().audioTracks) && !timeline.canUndo();
        gate(4, ok);
    }
    {
        Timeline timeline;
        ClipInfo source = clip(2.0, 1.0, 7);
        source.opacity = 0.65;
        source.videoScale = 1.3;
        const QVector<ClipInfo> linked{source, clip(1.0, 4.0)};
        const QVector<ClipInfo> crowded{clip(2.0), clip(3.0)};
        timeline.restoreFromProject(QVector<QVector<ClipInfo>>{linked, crowded},
                                    QVector<QVector<ClipInfo>>{linked},
                                    0.0, -1.0, -1.0, 100);
        timeline.clearSelection();
        timeline.videoTracks()[0]->setSelectedClip(0);
        // Block cross-track selection clearing to explicitly exercise multi-selection.
        {
            const QSignalBlocker blocker(timeline.videoTracks()[1]);
            timeline.videoTracks()[1]->setSelectedClip(0);
        }
        baseline(timeline);
        const auto before = timeline.currentState();
        const auto serial = timeline.undoManager()->saveSerial();
        timeline.duplicateSelectedClips();
        const auto &v = timeline.videoTracks()[0]->clips();
        const auto &a = timeline.audioTracks()[0]->clips();
        const auto &v2 = timeline.videoTracks()[1]->clips();
        bool ok = v.size() == 3 && a.size() == 3 && v2.size() == 3
            && timeline.undoManager()->saveSerial() == serial + 1;
        if (v.size() == 3 && a.size() == 3 && v2.size() == 3) {
            ok = ok && near(v[1].leadInSec, 0.0) && near(v[2].leadInSec, 2.0)
                && v[1].linkGroup > 0 && v[1].linkGroup != 7 && v[1].linkGroup == a[1].linkGroup
                && sameClipPayload(source, v[1]) && sameClipPayload(source, a[1])
                && sameClipPayload(crowded[0], v2[2]) && near(v2[2].leadInSec, 0.0);
        }
        timeline.undo();
        ok = ok && sameTracks(before.videoTracks, timeline.currentState().videoTracks)
            && sameTracks(before.audioTracks, timeline.currentState().audioTracks) && !timeline.canUndo();
        gate(5, ok);
    }
    {
        bool ok = true;
        for (double fps : {24.0, 30.0, 60.0}) {
            for (int frames : {1, -1, 10}) {
                Timeline timeline;
                const QVector<ClipInfo> clips{clip(2.0, 1.0, 9), clip(2.0, 5.0)};
                timeline.restoreFromProject(QVector<QVector<ClipInfo>>{clips},
                                            QVector<QVector<ClipInfo>>{clips},
                                            0.0, -1.0, -1.0, 100);
                timeline.setNudgeFrameRate(fps);
                timeline.selectAllClips();
                baseline(timeline);
                const auto before = timeline.currentState();
                const auto serial = timeline.undoManager()->saveSerial();
                timeline.nudgeSelectedClips(frames);
                const auto &v = timeline.videoTracks()[0]->clips();
                const auto &a = timeline.audioTracks()[0]->clips();
                ok = ok && near(v[0].leadInSec, 1.0 + double(frames) / fps)
                    && near(v[1].leadInSec, 5.0) && near(a[0].leadInSec, v[0].leadInSec)
                    && near(a[1].leadInSec, 5.0)
                    && timeline.videoTracks()[0]->selectedClips().size() == 2
                    && timeline.undoManager()->saveSerial() == serial + 1;
                timeline.undo();
                ok = ok && sameTracks(before.videoTracks, timeline.currentState().videoTracks)
                    && sameTracks(before.audioTracks, timeline.currentState().audioTracks) && !timeline.canUndo();
            }
        }
        Timeline timeline;
        timeline.restoreFromProject(QVector<QVector<ClipInfo>>{{clip(2.0, 0.01), clip(2.0, 0.01)}},
                                    QVector<QVector<ClipInfo>>{},
                                    0.0, -1.0, -1.0, 100);
        timeline.videoTracks()[0]->setSelectedClip(0);
        timeline.setNudgeFrameRate(30.0);
        baseline(timeline);
        const auto before = timeline.currentState();
        int messages = 0;
        QObject::connect(&timeline, &Timeline::statusMessageRequested, &timeline,
                         [&](const QString &, int) { ++messages; });
        timeline.nudgeSelectedClips(1); // Collision: rejected, candidate reported, no undo.
        ok = ok && messages == 1 && !timeline.canUndo()
            && sameTracks(before.videoTracks, timeline.currentState().videoTracks);
        timeline.nudgeSelectedClips(-1); // Clamp the requested negative start to zero.
        ok = ok && messages == 2 && near(timeline.videoTracks()[0]->clips()[0].leadInSec, 0.0)
            && timeline.canUndo();
        timeline.undo();
        ok = ok && !timeline.canUndo() && sameTracks(before.videoTracks, timeline.currentState().videoTracks);
        gate(6, ok);
    }
    {
        Timeline timeline;
        const QVector<ClipInfo> video{clip(0.5), clip(2.5, 0.25, 17), clip(1.0, 2.0)};
        const QVector<ClipInfo> audio{clip(0.5), clip(1.0, 1.5), clip(1.0, 3.0, 17)};
        timeline.restoreFromProject(QVector<QVector<ClipInfo>>{video, video, video},
                                    QVector<QVector<ClipInfo>>{audio}, 0.0, -1.0, -1.0, 100);
        timeline.videoTracks()[1]->setLocked(true);
        timeline.videoTracks()[2]->setHidden(true);
        baseline(timeline);
        const auto serial = timeline.undoManager()->saveSerial();
        timeline.selectClipsInRange(1.0, 3.0, 0, 3, false);
        bool ok = timeline.videoTracks()[0]->selectedClips() == QList<int>({1})
            && timeline.videoTracks()[1]->selectedClips().isEmpty()
            && timeline.videoTracks()[2]->selectedClips().isEmpty()
            && timeline.audioTracks()[0]->selectedClips() == QList<int>({1, 2});
        timeline.selectClipsInRange(5.0, 6.0, 0, 0, true);
        ok = ok && timeline.videoTracks()[0]->selectedClips() == QList<int>({1, 2})
            && timeline.audioTracks()[0]->selectedClips() == QList<int>({1, 2});
        timeline.selectClipsInRange(0.0, 0.5, 0, 0, false);
        ok = ok && timeline.videoTracks()[0]->selectedClips() == QList<int>({0})
            && timeline.audioTracks()[0]->selectedClips().isEmpty();
        ok = ok && timeline.undoManager()->saveSerial() == serial && !timeline.canUndo();

        Timeline zoomedOut;
        zoomedOut.restoreFromProject(
            QVector<QVector<ClipInfo>>{{clip(0.5), clip(0.5), clip(0.5)}},
            QVector<QVector<ClipInfo>>{}, 0.0, -1.0, -1.0, 1);
        baseline(zoomedOut);
        const auto zoomedSerial = zoomedOut.undoManager()->saveSerial();
        auto *track = zoomedOut.videoTracks()[0];
        // The second clip is painted at [20, 40), despite its time range [0.5, 1).
        const int left = track->clipStartX(1);
        const int right = track->clipStartX(2);
        zoomedOut.selectClipsInRange(track->xToSeconds(left), track->xToSeconds(right),
                                     0, 0, false);
        gate(7, ok && near(track->pixelsPerSecond(), 1.0) && left == 20 && right == 40
                && track->selectedClips() == QList<int>({1})
                && zoomedOut.undoManager()->saveSerial() == zoomedSerial && !zoomedOut.canUndo());
    }
    {
        Timeline timeline;
        timeline.restoreFromProject(QVector<QVector<ClipInfo>>{{clip(10.0), clip(20.0, 40.0), clip(50.0)}},
                                    QVector<QVector<ClipInfo>>{}, 0.0, -1.0, -1.0, 100);
        timeline.resize(1200, 400);
        timeline.show();
        QApplication::processEvents();
        auto *scroll = timeline.findChild<QScrollArea *>(QStringLiteral("timelineScrollArea"));
        auto *headerScroll = timeline.findChild<QScrollArea *>(QStringLiteral("timelineHeaderScrollArea"));
        auto *track = timeline.videoTracks()[0];
        // The found widget must be the production track scroll area: it hosts the
        // track widgets (widget() is their ancestor) and is not the header scroll area.
        const auto scrollAreas = timeline.findChildren<QScrollArea *>();
        const QString typeOnlyFirst = scrollAreas.isEmpty() ? QString() : scrollAreas.first()->objectName();
        const bool widgetHostsTrack = scroll && scroll->widget() && scroll->widget()->isAncestorOf(track);
        const bool headerDistinct = headerScroll && headerScroll != scroll;
        const bool headerNotHostingTrack =
            !(headerScroll && headerScroll->widget() && headerScroll->widget()->isAncestorOf(track));
        const bool scrollIsTrackArea = widgetHostsTrack && headerDistinct && headerNotHostingTrack;
        std::fprintf(stderr, "[timeline-ergo] zoom-scroll found=%s header=%s typeOnlyFirst=%s areas=%lld trackArea=%d widgetHostsTrack=%d headerDistinct=%d headerNotHostingTrack=%d\n",
                     scroll ? qPrintable(scroll->objectName()) : "(null)",
                     headerScroll ? qPrintable(headerScroll->objectName()) : "(null)",
                     qPrintable(typeOnlyFirst), static_cast<long long>(scrollAreas.size()),
                     int(scrollIsTrackArea), int(widgetHostsTrack), int(headerDistinct),
                     int(headerNotHostingTrack));
        timeline.setZoomLevel(1.0);
        timeline.zoomToFitSequence();
        bool ok = scrollIsTrackArea && track->pixelsPerSecond() > 1.0
            && timeline.totalDuration() * track->pixelsPerSecond() <= scroll->viewport()->width()
            && scroll->horizontalScrollBar()->value() == 0;
        track->setSelectedClip(1);
        ok = timeline.zoomToSelection() && ok;
        QApplication::processEvents();
        if (scroll) {
            const int left = scroll->horizontalScrollBar()->value();
            ok = ok && 50.0 * track->pixelsPerSecond() >= left
                && 70.0 * track->pixelsPerSecond() <= left + scroll->viewport()->width()
                && left > 0;
        }
        timeline.clearSelection();
        ok = ok && !timeline.zoomToSelection();

        QVector<ClipInfo> shortClips;
        for (int i = 0; i < 100; ++i) shortClips.append(clip(0.1));
        shortClips.append(clip(10.0));
        timeline.restoreFromProject(QVector<QVector<ClipInfo>>{shortClips},
                                    QVector<QVector<ClipInfo>>{}, 0.0, -1.0, -1.0, 100);
        track = timeline.videoTracks()[0];
        track->setSelectedClip(100);
        ok = timeline.zoomToSelection() && ok;
        const auto drawnSelectionFits = [&](int firstIndex, int lastIndex) {
            if (!scroll) return false;
            const int leftPx = scroll->horizontalScrollBar()->value();
            const int rightPx = track->clipStartX(lastIndex)
                + qMax(20, static_cast<int>(track->clips()[lastIndex].effectiveDuration()
                                          * track->pixelsPerSecond()));
            return track->clipStartX(firstIndex) >= leftPx
                && rightPx <= leftPx + scroll->viewport()->width();
        };
        ok = drawnSelectionFits(100, 100) && ok;
        // Also exercise zoom reduction when the selected span contains clamps.
        {
            const QSignalBlocker blocker(track);
            for (int i = 80; i < 100; ++i) track->toggleClipSelection(i);
        }
        ok = timeline.zoomToSelection() && ok;
        ok = drawnSelectionFits(80, 100) && ok;

        QVector<ClipInfo> fitClips;
        for (int i = 0; i < 20; ++i) fitClips.append(clip(2.0));
        timeline.restoreFromProject(QVector<QVector<ClipInfo>>{fitClips},
                                    QVector<QVector<ClipInfo>>{}, 0.0, -1.0, -1.0, 100);
        track = timeline.videoTracks()[0];
        timeline.zoomToFitSequence();
        ok = drawnSelectionFits(0, 19) && ok;
        ok = ok && scroll && scroll->horizontalScrollBar()->value() == 0;

        // A mixture of clamped and long clips requires correcting the initial
        // duration-based fit. Audio has the same duration but a wider drawing.
        fitClips.clear();
        for (int i = 0; i < 20; ++i) fitClips.append(clip(0.1));
        fitClips.append(clip(40.0));
        timeline.restoreFromProject(QVector<QVector<ClipInfo>>{{clip(42.0)}},
                                    QVector<QVector<ClipInfo>>{fitClips}, 0.0, -1.0, -1.0, 100);
        timeline.zoomToFitSequence();
        for (auto *fitTrack : {timeline.videoTracks()[0], timeline.audioTracks()[0]}) {
            track = fitTrack;
            ok = drawnSelectionFits(0, track->clipCount() - 1) && ok;
        }
        ok = ok && scroll && scroll->horizontalScrollBar()->value() == 0;

        // Across tracks the drawn span can shrink as pps increases, because
        // V1's 100 short clips clamp while V2's long leading clip scales.
        timeline.resize(700, 400);
        QApplication::processEvents();
        shortClips.clear();
        for (int i = 0; i < 100; ++i) shortClips.append(clip(0.1));
        shortClips.append(clip(1.0));
        timeline.restoreFromProject(
            QVector<QVector<ClipInfo>>{shortClips, {clip(100.0), clip(1.0)}},
            QVector<QVector<ClipInfo>>{}, 0.0, -1.0, -1.0, 100);
        for (int row = 0; row < 2; ++row) {
            track = timeline.videoTracks()[row];
            const QSignalBlocker blocker(track);
            track->toggleClipSelection(row == 0 ? 100 : 1);
        }
        ok = timeline.zoomToSelection() && ok;
        QApplication::processEvents();
        for (int row = 0; row < 2; ++row) {
            track = timeline.videoTracks()[row];
            const int index = row == 0 ? 100 : 1;
            ok = drawnSelectionFits(index, index) && ok;
        }

        // Seventy minimum-width clips cannot fit: retain a useful time scale
        // and scroll to the first selection instead of collapsing to 0.02 pps.
        shortClips.clear();
        for (int i = 0; i < 70; ++i) shortClips.append(clip(0.5));
        timeline.restoreFromProject(QVector<QVector<ClipInfo>>{shortClips},
                                    QVector<QVector<ClipInfo>>{}, 0.0, -1.0, -1.0, 100);
        track = timeline.videoTracks()[0];
        timeline.selectAllClips();
        ok = timeline.zoomToSelection() && ok;
        QApplication::processEvents();
        ok = ok && track->pixelsPerSecond() > 1.0 && scroll
            && scroll->horizontalScrollBar()->value() == 0
            && track->clipStartX(0) >= scroll->horizontalScrollBar()->value();
        gate(8, ok && scroll && scroll->horizontalScrollBar()->value() == 0);
    }
    {
        double result = 0.0;
        const auto parses = [&](const QString &text, double fps, double current, double expected) {
            return parseTimecodeInput(text, fps, current, &result) && near(result, expected);
        };
        bool ok = parses(QStringLiteral("00:01:30:15"), 30.0, 0.0, 90.5)
            && parses(QStringLiteral("1:30"), 30.0, 0.0, 90.0)
            && parses(QStringLiteral("12.5"), 30.0, 0.0, 12.5)
            && parses(QStringLiteral("+1:00"), 30.0, 12.0, 72.0)
            && parses(QStringLiteral("-10"), 30.0, 12.0, 2.0)
            && parses(QStringLiteral("00:01:30:15"), 29.97, 0.0, 90.0 + 15.0 / 29.97)
            && parses(QStringLiteral("01:30:15"), 30.0, 0.0, 90.5)
            && !parseTimecodeInput(QStringLiteral("abc"), 30.0, 0.0, &result);
        for (const QString &invalid : {QString(), QStringLiteral("1:60"), QStringLiteral("0:00:30"),
                                      QStringLiteral("1::2"), QStringLiteral("nan"), QStringLiteral("--10")})
            ok = ok && !parseTimecodeInput(invalid, 30.0, 0.0, &result);
        gate(9, ok && !parseTimecodeInput(QStringLiteral("1"), 0.0, 0.0, &result));
    }
    {
        bool ok = true;
        // Exercise the menu's shared entry point, including effective duration,
        // zero clamping, linked movement while linked selection is disabled.
        for (bool tail : {false, true}) {
            for (double playhead : {0.5, 8.0}) {
                Timeline timeline;
                ClipInfo source = clip(4.0, 1.0, 51);
                source.speed = 2.0;
                timeline.restoreFromProject(QVector<QVector<ClipInfo>>{{source}},
                                            QVector<QVector<ClipInfo>>{{source}},
                                            playhead, -1.0, -1.0, 100);
                timeline.setLinkedSelectionEnabled(false);
                timeline.videoTracks()[0]->setSelectedClip(0);
                baseline(timeline);
                const auto before = timeline.currentState();
                const auto serial = timeline.undoManager()->saveSerial();
                timeline.moveSelectedClipToPlayhead(tail);
                const double expected = qMax(0.0, playhead - (tail ? source.effectiveDuration() : 0.0));
                ok = ok && near(timeline.videoTracks()[0]->clips()[0].leadInSec, expected)
                    && near(timeline.audioTracks()[0]->clips()[0].leadInSec, expected)
                    && timeline.undoManager()->saveSerial() == serial + 1;
                timeline.undo();
                ok = ok && sameTracks(before.videoTracks, timeline.currentState().videoTracks)
                    && sameTracks(before.audioTracks, timeline.currentState().audioTracks)
                    && !timeline.canUndo();
            }
        }
        for (bool audio : {false, true}) {
            Timeline active;
            const QVector<ClipInfo> clips{clip(2.0, 1.0)};
            active.restoreFromProject(QVector<QVector<ClipInfo>>{clips, clips},
                                      QVector<QVector<ClipInfo>>{clips, clips},
                                      7.0, -1.0, -1.0, 100);
            auto *target = audio ? active.audioTracks()[1] : active.videoTracks()[1];
            target->setSelectedClip(0);
            baseline(active);
            const auto before = active.currentState();
            active.moveSelectedClipToPlayhead(false);
            ok = ok && near(target->clips()[0].leadInSec, 7.0)
                && near(active.videoTracks()[0]->clips()[0].leadInSec, 1.0)
                && near(active.audioTracks()[0]->clips()[0].leadInSec, 1.0);
            active.undo();
            ok = ok && sameTracks(before.videoTracks, active.currentState().videoTracks)
                && sameTracks(before.audioTracks, active.currentState().audioTracks) && !active.canUndo();
            target = audio ? active.audioTracks()[1] : active.videoTracks()[1];
            target->setSelectedClip(0);
            target->setLocked(true);
            const auto serial = active.undoManager()->saveSerial();
            active.moveSelectedClipToPlayhead(false);
            ok = ok && active.undoManager()->saveSerial() == serial;
        }
        Timeline timeline;
        ClipInfo source = clip(2.0, 1.0);
        source.displayName = QStringLiteral("移動対象");
        timeline.restoreFromProject(QVector<QVector<ClipInfo>>{{source, clip(4.0)}},
                                    QVector<QVector<ClipInfo>>{}, 3.0, -1.0, -1.0, 100);
        timeline.videoTracks()[0]->setSelectedClip(0);
        baseline(timeline);
        const auto before = timeline.currentState();
        const auto serial = timeline.undoManager()->saveSerial();
        QString message;
        QObject::connect(&timeline, &Timeline::statusMessageRequested, &timeline,
                         [&](const QString &text, int) { message = text; });
        timeline.moveSelectedClipToPlayhead(false); // Collision candidate is 4 s.
        const auto &moved = timeline.videoTracks()[0]->clips();
        ok = ok && moved.size() == 2 && moved[1].displayName == source.displayName
            && near(moved[1].leadInSec, 0.0) && near(moved[0].effectiveDuration(), 4.0)
            && message == QStringLiteral("移動先を 4.000 秒に調整しました。")
            && timeline.undoManager()->saveSerial() == serial + 1;
        timeline.undo();
        gate(10, ok && sameTracks(before.videoTracks, timeline.currentState().videoTracks)
                 && !timeline.canUndo());
    }
    {
        Timeline timeline;
        ClipInfo red = clip(2.0, 0.0, 61);
        red.label = ClipLabel::Red;
        ClipInfo blue = clip(2.0, 0.0, 61); // A linked non-matching clip must stay unselected.
        blue.label = ClipLabel::Blue;
        const QVector<ClipInfo> clips{red, blue, clip(2.0)};
        timeline.restoreFromProject(QVector<QVector<ClipInfo>>{clips, clips, clips, clips},
                                    QVector<QVector<ClipInfo>>{clips}, 0.0, -1.0, -1.0, 100);
        timeline.videoTracks()[2]->setLocked(true);
        timeline.videoTracks()[3]->setHidden(true);
        timeline.videoTracks()[0]->setSelectedClip(0);
        baseline(timeline);
        const auto serial = timeline.undoManager()->saveSerial();
        timeline.selectClipsWithSameLabel();
        bool ok = timeline.videoTracks()[0]->selectedClips() == QList<int>({0})
            && timeline.videoTracks()[1]->selectedClips() == QList<int>({0})
            && timeline.audioTracks()[0]->selectedClips() == QList<int>({0})
            && timeline.videoTracks()[2]->selectedClips().isEmpty()
            && timeline.videoTracks()[3]->selectedClips().isEmpty()
            && timeline.undoManager()->saveSerial() == serial;
        timeline.videoTracks()[0]->setSelectedClip(2);
        QString message;
        QObject::connect(&timeline, &Timeline::statusMessageRequested, &timeline,
                         [&](const QString &text, int) { message = text; });
        timeline.selectClipsWithSameLabel();
        ok = ok && message == QStringLiteral("ラベルの無いクリップは対象外です。")
            && timeline.videoTracks()[0]->selectedClips() == QList<int>({2})
            && timeline.videoTracks()[1]->selectedClips().isEmpty()
            && timeline.audioTracks()[0]->selectedClips().isEmpty();
        gate(11, ok && timeline.undoManager()->saveSerial() == serial && !timeline.canUndo());
    }
    {
        Timeline timeline;
        const QVector<ClipInfo> clips{clip(2.0, 0.0, 71)};
        timeline.restoreFromProject(QVector<QVector<ClipInfo>>{clips},
                                    QVector<QVector<ClipInfo>>{clips}, 0.0, -1.0, -1.0, 100);
        baseline(timeline);
        const auto serial = timeline.undoManager()->saveSerial();
        bool ok = timeline.linkedSelectionEnabled();
        timeline.videoTracks()[0]->setSelectedClip(0);
        ok = ok && timeline.audioTracks()[0]->selectedClip() == 0;
        timeline.clearSelection();
        timeline.setLinkedSelectionEnabled(false);
        timeline.videoTracks()[0]->setSelectedClip(0);
        ok = ok && !timeline.linkedSelectionEnabled()
            && timeline.videoTracks()[0]->selectedClip() == 0
            && timeline.audioTracks()[0]->selectedClips().isEmpty();
        timeline.clearSelection();
        timeline.setLinkedSelectionEnabled(true);
        timeline.videoTracks()[0]->setSelectedClip(0);
        gate(12, ok && timeline.linkedSelectionEnabled()
                 && timeline.audioTracks()[0]->selectedClip() == 0
                 && timeline.undoManager()->saveSerial() == serial && !timeline.canUndo());
    }
    {
        class PaintProbe : public PlayheadOverlay {
        public:
            using PlayheadOverlay::PlayheadOverlay;
            int paints = 0;
            QRegion painted;

            void paintEvent(QPaintEvent *event) override
            {
                ++paints;
                painted |= event->region();
                PlayheadOverlay::paintEvent(event);
            }
        };
        QWidget host;
        host.resize(480, 40);
        PaintProbe overlay(&host);
        overlay.setGeometry(0, 0, 480, 15);
        overlay.setPlayheadX(40);
        host.show();
        QApplication::processEvents();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::UpdateRequest);
        overlay.paints = 0;
        overlay.painted = QRegion();

        overlay.setPlayheadX(40);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::UpdateRequest);
        const bool idle = overlay.paints == 0;
        overlay.setPlayheadX(420);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::UpdateRequest);
        const QRegion bands = QRegion(30, 0, 21, overlay.height())
                            | QRect(410, 0, 21, overlay.height());
        const bool separated = overlay.paints > 0 && overlay.painted == bands;

        // Reapplying the expected X should cause no additional paint.
        const auto follows = [&](QEvent::Type type, int x, int expected) {
            const QPoint pos(x, 5);
            QMouseEvent event(type, pos, overlay.mapToGlobal(pos),
                              type == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton,
                              type == QEvent::MouseButtonRelease ? Qt::NoButton : Qt::LeftButton,
                              Qt::NoModifier);
            QApplication::sendEvent(&overlay, &event);
            QCoreApplication::sendPostedEvents(nullptr, QEvent::UpdateRequest);
            const int count = overlay.paints;
            overlay.setPlayheadX(expected);
            QCoreApplication::sendPostedEvents(nullptr, QEvent::UpdateRequest);
            return event.isAccepted() && overlay.paints == count;
        };
        const bool pressed = follows(QEvent::MouseButtonPress, 100, 100);
        const bool dragged = follows(QEvent::MouseMove, -20, 0);
        const bool released = follows(QEvent::MouseButtonRelease, 500, overlay.width());

        // Observers record the signals without taking over position updates.
        QVector<int> moves;
        QVector<int> releases;
        QObject::connect(&overlay, &PlayheadOverlay::playheadMoved, &overlay,
                         [&](int x) { moves.append(x); });
        QObject::connect(&overlay, &PlayheadOverlay::playheadReleased, &overlay,
                         [&](int x) { releases.append(x); });
        const bool observedPress = follows(QEvent::MouseButtonPress, 40, 40);
        const bool observedMove = follows(QEvent::MouseMove, 100, 100);
        const bool observedRelease = follows(QEvent::MouseButtonRelease, 200, 200);
        const bool observed = observedPress && observedMove && observedRelease
                           && moves == QVector<int>{40, 100} && releases == QVector<int>{200};

        // The release clamps to the same X as the move and skips repainting.
        const auto clampPosition = [&](int x) { overlay.setPlayheadX(qBound(60, x, 80)); };
        QObject::connect(&overlay, &PlayheadOverlay::playheadMoved, &overlay, clampPosition);
        QObject::connect(&overlay, &PlayheadOverlay::playheadReleased, &overlay, clampPosition);
        const bool clampedPress = follows(QEvent::MouseButtonPress, 40, 60);
        const bool clampedMove = follows(QEvent::MouseMove, 100, 80);
        const bool clampedRelease = follows(QEvent::MouseButtonRelease, 200, 80);
        gate(13, idle && separated && pressed && dragged && released && observed
                 && clampedPress && clampedMove && clampedRelease);
    }
    std::fprintf(stderr, "[timeline-ergo] summary: %d PASS, %d FAIL\n", passed, failed);
    selftests::reportTally(passed, failed, 0);
    return failed;
}
