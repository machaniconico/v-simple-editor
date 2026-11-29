// wave47_pro_integration_selftest.cpp
// Wave 47 selftest:
//   G1: NodeGraph SSOT render integration (Source -> ColorGain -> Output)
//   G2: NodeGraph empty strict no-op (bit-exact parity)
//   G3: NodeGraph sparse .veditor JSON save/load round-trip
//   G4: MultiCamSession applySessionToTimeline + 1-step Undo
//   G5: MultiCamProject applyProjectToTimeline + 1-step Undo
//   G6: TextBasedEdit detectFillerIndices (JP/EN + custom fillers)
//   G7: TextBasedEdit buildReorderedEditPlan (reorder + delete + dedup)
//   G8: NodeGraph multi-node Invert + Mix SSOT evaluation

#include "MultiCam.h"
#include "NodeGraph.h"
#include "ProjectFile.h"
#include "ShapeLayer.h"
#include "TextBasedEdit.h"
#include "Timeline.h"
#include "TimelineFrameRenderer.h"

#include <QFile>
#include <QImage>
#include <QJsonDocument>
#include <QTemporaryDir>

#include <cmath>
#include <iostream>

namespace {

ClipInfo makeSolidRectClip(const QColor &color, double durationSec, const QSize &canvas)
{
    Shape s;
    s.type = ShapeType::Rectangle;
    s.position = QPointF(canvas.width() * 0.5, canvas.height() * 0.5);
    s.properties.size = QSizeF(canvas.width(), canvas.height());
    s.fill.enabled = true;
    s.fill.color = color;
    s.stroke.enabled = false;

    ClipInfo c;
    c.inPoint = 0.0;
    c.duration = durationSec;
    c.outPoint = durationSec;
    c.speed = 1.0;
    c.shapes.append(s);
    return c;
}

} // namespace

int runWave47ProIntegrationSelftest()
{
    int passed = 0;
    int failed = 0;
    auto gate = [&](const char *id, bool ok, const QString &msg) {
        if (ok) {
            ++passed;
            std::cout << "[PASS] " << id << ": " << msg.toStdString() << "\n";
        } else {
            ++failed;
            std::cout << "[FAIL] " << id << ": " << msg.toStdString() << "\n";
        }
    };

    const QSize canvas(128, 72);

    // ── G1: NodeGraph SSOT render integration (Source -> ColorGain -> Output) ──
    {
        NodeGraph g;
        const int srcId = g.addNode(QStringLiteral("Source"));
        const int gainId = g.addNode(QStringLiteral("ColorGain"));
        const int outId = g.addNode(QStringLiteral("Output"));
        g.node(gainId)->params[QStringLiteral("gainR")] = 2.0;
        g.node(gainId)->params[QStringLiteral("gainG")] = 0.5;
        g.node(gainId)->params[QStringLiteral("gainB")] = 0.5;
        const bool c1 = g.connect(srcId, 0, gainId, 0);
        const bool c2 = g.connect(gainId, 0, outId, 0);

        Timeline tl;
        tl.setProjectOutputConfig(canvas.width(), canvas.height(), true, 30.0);
        ClipInfo clip = makeSolidRectClip(QColor(80, 120, 160), 2.0, canvas);
        clip.nodeGraphJson = g.toJson();
        tl.videoTracks()[0]->addClip(clip);

        const QImage img = tlrender::renderFrameAt(&tl, 500'000, canvas);
        const QRgb px = img.isNull() ? 0 : img.pixel(canvas.width() / 2, canvas.height() / 2);
        const int r = qRed(px);
        const int gr = qGreen(px);
        const int b = qBlue(px);
        const bool ok = c1 && c2 && !img.isNull()
            && std::abs(r - 160) <= 2
            && std::abs(gr - 60) <= 2
            && std::abs(b - 80) <= 2;
        gate("G1", ok,
             QStringLiteral("NodeGraph ColorGain SSOT: rgb=(%1,%2,%3) exp=(160,60,80)")
                 .arg(r).arg(gr).arg(b));
    }

    // ── G2: NodeGraph empty strict no-op ───────────────────────────────────────
    {
        Timeline tlA;
        tlA.setProjectOutputConfig(canvas.width(), canvas.height(), true, 30.0);
        tlA.videoTracks()[0]->addClip(makeSolidRectClip(QColor(80, 120, 160), 2.0, canvas));

        Timeline tlB;
        tlB.setProjectOutputConfig(canvas.width(), canvas.height(), true, 30.0);
        ClipInfo clipB = makeSolidRectClip(QColor(80, 120, 160), 2.0, canvas);
        clipB.nodeGraphJson = QJsonObject();
        tlB.videoTracks()[0]->addClip(clipB);

        const QImage imgA = tlrender::renderFrameAt(&tlA, 500'000, canvas);
        const QImage imgB = tlrender::renderFrameAt(&tlB, 500'000, canvas);
        const bool ok = !imgA.isNull() && (imgA == imgB);
        gate("G2", ok, QStringLiteral("Empty NodeGraph bit-exact no-op: equal=%1").arg(imgA == imgB));
    }

    // ── G3: NodeGraph sparse .veditor JSON round-trip ──────────────────────────
    {
        QTemporaryDir tmp;
        const QString projPath = tmp.filePath(QStringLiteral("wave47.veditor"));

        NodeGraph g;
        const int srcId = g.addNode(QStringLiteral("Source"));
        const int invId = g.addNode(QStringLiteral("Invert"));
        const int outId = g.addNode(QStringLiteral("Output"));
        g.connect(srcId, 0, invId, 0);
        g.connect(invId, 0, outId, 0);

        ProjectData saveData;
        ClipInfo c0 = makeSolidRectClip(QColor(40, 80, 120), 1.0, canvas);
        c0.nodeGraphJson = g.toJson();
        ClipInfo c1 = makeSolidRectClip(QColor(40, 80, 120), 1.0, canvas); // empty nodeGraphJson
        saveData.videoTracks.append(QVector<ClipInfo>{c0, c1});

        const bool saved = ProjectFile::save(projPath, saveData);
        QFile rawFile(projPath);
        QByteArray rawBytes;
        if (rawFile.open(QIODevice::ReadOnly))
            rawBytes = rawFile.readAll();

        ProjectData loadData;
        const bool loaded = ProjectFile::load(projPath, loadData);
        const bool hasTwo = loaded && loadData.videoTracks.size() >= 1 && loadData.videoTracks[0].size() == 2;
        const bool c0Preserved = hasTwo && !loadData.videoTracks[0][0].nodeGraphJson.isEmpty();
        const bool c1Empty = hasTwo && loadData.videoTracks[0][1].nodeGraphJson.isEmpty();
        const int keyCount = rawBytes.count("\"nodeGraph\"");
        const bool ok = saved && loaded && c0Preserved && c1Empty && (keyCount == 1);
        gate("G3", ok,
             QStringLiteral("NodeGraph sparse JSON: saved=%1 loaded=%2 c0=%3 c1Empty=%4 keyCount=%5")
                 .arg(saved).arg(loaded).arg(c0Preserved).arg(c1Empty).arg(keyCount));
    }

    // ── G4: MultiCamSession applySessionToTimeline + 1-step Undo ───────────────
    {
        Timeline tl;
        ClipInfo orig = makeSolidRectClip(QColor(10, 10, 10), 5.0, canvas);
        orig.filePath = QStringLiteral("orig_clip.mp4");
        tl.videoTracks()[0]->addClip(orig);
        tl.saveUndoState(QStringLiteral("Initial clip"));

        MultiCamSession session;
        session.addSource(QStringLiteral("camA.mp4"), QStringLiteral("Cam A"));
        session.addSource(QStringLiteral("camB.mp4"), QStringLiteral("Cam B"));
        session.setSourceDuration(0, 10.0);
        session.setSourceDuration(1, 10.0);
        session.setSyncOffset(1, 0.5);
        session.switchToCamera(0, 0.0);
        session.switchToCamera(1, 3.0);
        session.switchToCamera(0, 7.0);

        const int inserted = multicam::applySessionToTimeline(&tl, session, 0);
        const auto &afterClips = tl.videoTracks()[0]->clips();
        const bool appliedOk = (inserted == 3)
            && afterClips.size() == 3
            && afterClips[0].filePath == QLatin1String("camA.mp4")
            && afterClips[1].filePath == QLatin1String("camB.mp4")
            && std::abs(afterClips[1].inPoint - 2.5) < 1e-6
            && afterClips[2].filePath == QLatin1String("camA.mp4");

        tl.undo();
        const auto &undoClips = tl.videoTracks()[0]->clips();
        const bool undoOk = undoClips.size() == 1
            && undoClips[0].filePath == QLatin1String("orig_clip.mp4");
        gate("G4", appliedOk && undoOk,
             QStringLiteral("MultiCamSession apply+undo: inserted=%1 appliedOk=%2 undoOk=%3")
                 .arg(inserted).arg(appliedOk).arg(undoOk));
    }

    // ── G5: MultiCamProject applyProjectToTimeline + 1-step Undo ───────────────
    {
        Timeline tl;
        tl.videoTracks()[0]->addClip(makeSolidRectClip(QColor(20, 20, 20), 4.0, canvas));
        tl.saveUndoState(QStringLiteral("Initial clip"));

        MultiCamProject proj;
        proj.angles.append(MultiCamAngle{1, QStringLiteral("angle1.mp4"), 0, QStringLiteral("Cam 1")});
        proj.angles.append(MultiCamAngle{2, QStringLiteral("angle2.mp4"), 1'000'000, QStringLiteral("Cam 2")});
        proj.defaultAngleId = 1;
        proj.switches.append(MultiCamSwitch{2'000'000, 2});
        proj.switches.append(MultiCamSwitch{6'000'000, 1});

        const int inserted = multicam::applyProjectToTimeline(&tl, proj, 8.0, 0);
        const auto &afterClips = tl.videoTracks()[0]->clips();
        const bool appliedOk = (inserted == 3)
            && afterClips.size() == 3
            && afterClips[0].filePath == QLatin1String("angle1.mp4")
            && afterClips[1].filePath == QLatin1String("angle2.mp4")
            && std::abs(afterClips[1].inPoint - 1.0) < 1e-6
            && afterClips[2].filePath == QLatin1String("angle1.mp4");

        tl.undo();
        const bool undoOk = tl.videoTracks()[0]->clipCount() == 1;
        gate("G5", appliedOk && undoOk,
             QStringLiteral("MultiCamProject apply+undo: inserted=%1 appliedOk=%2 undoOk=%3")
                 .arg(inserted).arg(appliedOk).arg(undoOk));
    }

    // ── G6: TextBasedEdit detectFillerIndices ──────────────────────────────────
    {
        QList<caption::Clip> tr;
        auto addClip = [&](qint64 s, qint64 e, const QString &t) {
            caption::Clip c;
            c.startMs = s;
            c.endMs = e;
            c.text = t;
            tr.append(c);
        };
        addClip(0, 500, QStringLiteral("えーと、"));
        addClip(500, 1500, QStringLiteral("今日は天気がいいですね"));
        addClip(1500, 2000, QStringLiteral("Um..."));
        addClip(2000, 2600, QStringLiteral("あのー"));
        addClip(2600, 3200, QStringLiteral("customfiller!"));

        const QSet<int> detected = textedit::detectFillerIndices(
            tr, {QStringLiteral("customfiller")});
        const bool ok = (detected == QSet<int>{0, 2, 3, 4});
        gate("G6", ok,
             QStringLiteral("Filler detection: count=%1 expected=4").arg(detected.size()));
    }

    // ── G7: TextBasedEdit buildReorderedEditPlan ───────────────────────────────
    {
        QList<caption::Clip> tr;
        auto addClip = [&](qint64 s, qint64 e, const QString &t) {
            caption::Clip c;
            c.startMs = s;
            c.endMs = e;
            c.text = t;
            tr.append(c);
        };
        addClip(0, 1000, QStringLiteral("A"));
        addClip(1000, 2500, QStringLiteral("B"));
        addClip(2500, 3000, QStringLiteral("C"));

        // Reorder [2, 0, 1, 2, 99] with index 1 deleted -> should yield [2 (500ms), 0 (1000ms)]
        const auto plan = textedit::buildReorderedEditPlan(tr, {2, 0, 1, 2, 99}, {1});
        const bool ok = (plan.size() == 2)
            && plan[0].originalIndex == 2 && plan[0].newStartMs == 0 && plan[0].newEndMs == 500
            && plan[1].originalIndex == 0 && plan[1].newStartMs == 500 && plan[1].newEndMs == 1500;
        gate("G7", ok,
             QStringLiteral("Reordered edit plan: segments=%1 totalMs=%2")
                 .arg(plan.size()).arg(plan.isEmpty() ? 0 : plan.last().newEndMs));
    }

    // ── G8: NodeGraph multi-node Invert + Mix SSOT evaluation ──────────────────
    {
        NodeGraph g;
        const int srcId = g.addNode(QStringLiteral("Source"));
        const int invId = g.addNode(QStringLiteral("Invert"));
        const int mixId = g.addNode(QStringLiteral("Mix"));
        const int outId = g.addNode(QStringLiteral("Output"));
        g.node(mixId)->params[QStringLiteral("mix")] = 0.5;
        g.connect(srcId, 0, invId, 0);
        g.connect(srcId, 0, mixId, 0);
        g.connect(invId, 0, mixId, 1);
        g.connect(mixId, 0, outId, 0);

        Timeline tl;
        tl.setProjectOutputConfig(canvas.width(), canvas.height(), true, 30.0);
        ClipInfo clip = makeSolidRectClip(QColor(20, 40, 60), 2.0, canvas);
        clip.nodeGraphJson = g.toJson();
        tl.videoTracks()[0]->addClip(clip);

        const QImage img = tlrender::renderFrameAt(&tl, 500'000, canvas);
        const QRgb px = img.isNull() ? 0 : img.pixel(canvas.width() / 2, canvas.height() / 2);
        // 50% blend of (20,40,60) and inverted (235,215,195) -> (~128, ~128, ~128)
        const bool ok = !img.isNull()
            && std::abs(qRed(px) - 128) <= 3
            && std::abs(qGreen(px) - 128) <= 3
            && std::abs(qBlue(px) - 128) <= 3;
        gate("G8", ok,
             QStringLiteral("NodeGraph Invert+Mix SSOT: rgb=(%1,%2,%3) exp=(128,128,128)")
                 .arg(qRed(px)).arg(qGreen(px)).arg(qBlue(px)));
    }

    std::cout << "wave47-pro-integration summary: " << passed << " PASS, " << failed << " FAIL, 0 SKIP\n";
    return failed == 0 ? 0 : 1;
}
