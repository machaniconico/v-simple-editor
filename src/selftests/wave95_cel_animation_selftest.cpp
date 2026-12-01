#include "../BlenderVfxRoundtrip.h"
#include "../MainWindow.h"
#include "../ShortcutManager.h"
#include "../Timeline.h"
#include "../ai/TranscriptTextEditor.h"
#include "../animation/CelAnimationDialog.h"
#include "../animation/CelAnimationEngine.h"
#include "../mcp/McpEditorTools.h"
#include "../mcp/McpToolRegistry.h"

#include <QAction>
#include <QDebug>
#include <QFileInfo>
#include <QJsonArray>
#include <QTemporaryDir>

int runWave95CelAnimationSelftest()
{
    qInfo() << "=== Wave 95 Frame-by-Frame 2D Cel Animation Studio (Onion Skin) & MCP #86 Selftest ===";
    QTemporaryDir tmpDir;
    if (!tmpDir.isValid()) {
        qWarning() << "[wave95] Failed to create QTemporaryDir";
        return 1;
    }

    int passed = 0;

    // G1: Frame CRUD (add, duplicate, delete) & stroke undo
    celanim::CelAnimationDocument doc(160, 90, 12.0);
    {
        celanim::CelStroke s;
        s.points = {QPointF(20, 45), QPointF(60, 45)};
        s.pressures = {0.8, 1.0};
        s.color = QColor(15, 15, 20);
        s.width = 8.0;
        doc.addStroke(0, s);
        const int dupIdx = doc.duplicateFrame(0);
        const int newIdx = doc.addFrame(dupIdx);
        const bool undid = doc.undoLastStroke(dupIdx);
        const bool delOk = doc.deleteFrame(newIdx);
        if (dupIdx == 1 && undid && delOk && doc.frameCount() == 2
            && doc.frames[0].strokes.size() == 1 && doc.frames[1].strokes.isEmpty()) {
            qInfo() << "[wave95] G1 PASS: frame CRUD & stroke undo verified";
            ++passed;
        } else {
            qWarning() << "[wave95] G1 fail";
        }
    }

    // G2: Transparent eraser (CompositionMode_Clear) removes drawn pixels cleanly
    {
        celanim::CelAnimationDocument erDoc(80, 80, 12.0);
        celanim::CelStroke draw;
        draw.points = {QPointF(10, 40), QPointF(70, 40)};
        draw.width = 12.0;
        draw.color = Qt::black;
        erDoc.addStroke(0, draw);
        const int alphaBefore = erDoc.renderFrame(0, true).pixelColor(40, 40).alpha();

        celanim::CelStroke erase;
        erase.points = {QPointF(30, 40), QPointF(50, 40)};
        erase.width = 16.0;
        erase.isEraser = true;
        erDoc.addStroke(0, erase);
        const int alphaAfter = erDoc.renderFrame(0, true).pixelColor(40, 40).alpha();
        if (alphaBefore > 200 && alphaAfter == 0) {
            qInfo() << "[wave95] G2 PASS: eraser cleared alpha (" << alphaBefore << "->" << alphaAfter << ")";
            ++passed;
        } else {
            qWarning() << "[wave95] G2 fail: before=" << alphaBefore << "after=" << alphaAfter;
        }
    }

    // G3: Onion skin composites red-tinted previous frame & blue-tinted next frame onto empty middle frame
    {
        celanim::CelAnimationDocument onionDoc(120, 80, 12.0);
        onionDoc.addFrame(); // frame 1 (empty middle)
        onionDoc.addFrame(); // frame 2 (next)
        celanim::CelStroke prevSt;
        prevSt.points = {QPointF(20, 40), QPointF(40, 40)};
        prevSt.width = 10.0;
        onionDoc.addStroke(0, prevSt);
        celanim::CelStroke nextSt;
        nextSt.points = {QPointF(80, 40), QPointF(100, 40)};
        nextSt.width = 10.0;
        onionDoc.addStroke(2, nextSt);

        const QImage comp = onionDoc.renderFrameWithOnionSkin(1, 1, 1, 0.5, true);
        const QColor leftPx = comp.pixelColor(30, 40);
        const QColor rightPx = comp.pixelColor(90, 40);
        // Previous frame should be reddish (R > B), next frame should be bluish (B > R)
        if (leftPx.red() > leftPx.blue() + 20 && rightPx.blue() > rightPx.red() + 20) {
            qInfo() << "[wave95] G3 PASS: onion skin tinted prev=red" << leftPx << "next=blue" << rightPx;
            ++passed;
        } else {
            qWarning() << "[wave95] G3 fail: left=" << leftPx << "right=" << rightPx;
        }
    }

    // G4: PNG sequence export -> Timeline V1 import round-trip
    {
        const QString outDir = tmpDir.path() + QStringLiteral("/cel_seq");
        const QStringList files = doc.exportPngSequence(outDir, QStringLiteral("cel_"));
        Timeline tl;
        const bool imported = blender::vfx::importRenderedFramesToTimeline(&tl, files, 0.0, doc.fps, 0);
        if (files.size() == 2 && QFileInfo(files[0]).size() > 100
            && imported && tl.videoTracks().first()->clips().size() == 2
            && std::abs(tl.videoTracks().first()->clips().first().inPoint) < 1e-9
            && std::abs(tl.videoTracks().first()->clips().at(1).leadInSec) < 1e-9) {
            qInfo() << "[wave95] G4 PASS: exported 2-frame PNG sequence & imported onto Timeline V1";
            ++passed;
        } else {
            qWarning() << "[wave95] G4 fail: files=" << files.size();
        }
    }

    // G5: JSON serialization round-trip preserves frames, strokes, pressures & fps
    {
        const auto rt = celanim::CelAnimationDocument::fromJson(doc.toJson());
        if (rt.frameCount() == doc.frameCount()
            && rt.frames[0].strokes.size() == 1
            && rt.frames[0].strokes[0].pressures.size() == 2
            && std::abs(rt.fps - 12.0) < 1e-6) {
            qInfo() << "[wave95] G5 PASS: CelAnimationDocument JSON round-trip exact";
            ++passed;
        } else {
            qWarning() << "[wave95] G5 fail";
        }
    }

    // G6: CelAnimationDialog initializes with onion-skin ON, frame nav & sequence export
    {
        CelAnimationDialog dlg;
        dlg.document().addFrame();
        dlg.setCurrentFrameIndex(1);
        const QString dlgOut = tmpDir.path() + QStringLiteral("/dlg_seq");
        const QStringList exported = dlg.exportSequenceToDir(dlgOut);
        if (dlg.onionSkinEnabled() && dlg.currentFrameIndex() == 1 && exported.size() == 2) {
            qInfo() << "[wave95] G6 PASS: CelAnimationDialog onion-skin, frame nav & PNG export verified";
            ++passed;
        } else {
            qWarning() << "[wave95] G6 fail";
        }
    }

    // G7: MainWindow Tools menu wires action_cel_animation with 0 live shortcut conflicts,
    //     and the dialog -> timeline bridges import / ripple-cut on the live timeline
    MainWindow win;
    auto *act = win.findChild<QAction *>(QStringLiteral("action_cel_animation"));
    // Dialog -> timeline bridges wired to sequenceExported / cutsReady: an exported
    // sequence lands on the timeline and a transcript cut ripple-deletes from it.
    const QStringList bridgeFrames = doc.exportPngSequence(tmpDir.path() + QStringLiteral("/bridge_seq"),
                                                           QStringLiteral("cel_"));
    const bool bridgeImported = win.importFrameSequenceAtPlayhead(bridgeFrames, doc.fps, QStringLiteral("selftest"));
    transcript::CutInterval cut;
    cut.startSec = 0.0;
    cut.endSec = 1.0 / doc.fps;
    const int cutsApplied = win.applyTranscriptCuts({cut});
    if (act && shortcut::ShortcutManager::auditWidgetActions(&win).isEmpty()
        && bridgeFrames.size() == 2 && bridgeImported && cutsApplied == 1) {
        qInfo() << "[wave95] G7 PASS: action_cel_animation (0 shortcut conflicts) + sequence import & transcript cut bridges";
        ++passed;
    } else {
        qWarning() << "[wave95] G7 fail: act=" << (act != nullptr) << "frames=" << bridgeFrames.size()
                   << "imported=" << bridgeImported << "cuts=" << cutsApplied;
    }

    // G8: MCP tool render_cel_animation registered (>= 86 tools) & exports real PNG sequence
    {
        mcp::McpToolRegistry reg;
        mcp::McpEditorTools tools(&win, &reg);
        tools.registerReadTools();
        tools.registerWriteTools();
        bool found = false; QString err;
        const QJsonObject res = reg.callTool(
            QStringLiteral("render_cel_animation"),
            QJsonObject{
                {QStringLiteral("document"), doc.toJson()},
                {QStringLiteral("outputDir"), tmpDir.path() + QStringLiteral("/mcp_cel")}
            },
            &found, &err);
        // Oversized canvas and path-escaping prefixes are rejected / neutralised.
        bool foundBig = false; QString errBig;
        QJsonObject bigDoc = doc.toJson();
        bigDoc.insert(QStringLiteral("width"), 100000);
        reg.callTool(QStringLiteral("render_cel_animation"),
                     QJsonObject{{QStringLiteral("document"), bigDoc},
                                 {QStringLiteral("outputDir"), tmpDir.path() + QStringLiteral("/mcp_cel_big")}},
                     &foundBig, &errBig);
        bool foundPfx = false; QString errPfx;
        const QJsonObject pfxRes = reg.callTool(
            QStringLiteral("render_cel_animation"),
            QJsonObject{{QStringLiteral("document"), doc.toJson()},
                        {QStringLiteral("outputDir"), tmpDir.path() + QStringLiteral("/mcp_cel_pfx")},
                        {QStringLiteral("prefix"), QStringLiteral("../escape_")}},
            &foundPfx, &errPfx);
        const QJsonArray pfxFiles = pfxRes.value(QStringLiteral("files")).toArray();
        const bool prefixContained = errPfx.isEmpty() && pfxFiles.size() == 2
            && QFileInfo(pfxFiles.first().toString()).absolutePath()
                   == QFileInfo(tmpDir.path() + QStringLiteral("/mcp_cel_pfx/x")).absolutePath();
        if (reg.toolNames().size() >= 86 && found && err.isEmpty()
            && res.value(QStringLiteral("ok")).toBool()
            && res.value(QStringLiteral("frameCount")).toInt() == 2
            && foundBig && !errBig.isEmpty() && foundPfx && prefixContained) {
            qInfo() << "[wave95] G8 PASS: MCP render_cel_animation verified (86 tools total)";
            ++passed;
        } else {
            qWarning() << "[wave95] G8 fail: tools=" << reg.toolNames().size() << "err=" << err
                       << "big=" << errBig << "prefix=" << errPfx << pfxFiles;
        }
    }

    qInfo() << "=== Wave 95 Summary:" << passed << "/ 8 gates PASS ===";
    return (passed == 8) ? 0 : 1;
}
