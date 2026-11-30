#include "../MainWindow.h"
#include "../ShortcutCustomizeDialog.h"
#include "../ShortcutManager.h"
#include "../color/BayerDngDecoder.h"
#include "../mcp/McpEditorTools.h"
#include "../mcp/McpToolRegistry.h"

#include <QAction>
#include <QDebug>
#include <QJsonObject>

namespace {

int countActionsWithShortcut(const QWidget *root, const QKeySequence &seq)
{
    int count = 0;
    const QString target = seq.toString(QKeySequence::PortableText);
    QSet<const QAction *> seen;
    auto scan = [&](const QWidget *w) {
        for (const QAction *a : w->actions()) {
            if (!a || seen.contains(a) || !a->isEnabled())
                continue;
            seen.insert(a);
            for (const QKeySequence &s : a->shortcuts()) {
                if (s.toString(QKeySequence::PortableText) == target)
                    ++count;
            }
        }
    };
    scan(root);
    for (const QWidget *c : root->findChildren<QWidget *>())
        scan(c);
    return count;
}

} // namespace

int runWave72MainWindowShortcutZeroConflictSelftest()
{
    qInfo() << "=== Wave 72 MainWindow Live Zero-Conflict Shortcut Regression Gate ===";
    MainWindow win;
    int passed = 0;

    // G1: Live MainWindow QAction tree has 0 shortcut collisions
    const auto liveConflicts = shortcut::ShortcutManager::auditWidgetActions(&win);
    if (liveConflicts.isEmpty()) {
        qInfo() << "[wave72] G1 PASS: MainWindow has 0 live QAction shortcut conflicts";
        ++passed;
    } else {
        for (const auto &c : liveConflicts)
            qWarning() << "[wave72] G1 fail conflict:" << c.sequence.toString() << c.actionIds;
    }

    // G2: MCP audit_shortcuts reports liveConflictCount == 0 and presetConflictTotal == 0
    mcp::McpToolRegistry registry;
    mcp::McpEditorTools tools(&win, &registry);
    tools.registerReadTools();
    tools.registerWriteTools();
    bool found = false;
    QString err;
    const QJsonObject audit = registry.callTool(QStringLiteral("audit_shortcuts"), {}, &found, &err);
    if (found && err.isEmpty()
        && audit.value(QStringLiteral("liveConflictCount")).toInt(-1) == 0
        && audit.value(QStringLiteral("presetConflictTotal")).toInt(-1) == 0) {
        qInfo() << "[wave72] G2 PASS: MCP audit_shortcuts liveConflictCount=0 presetConflictTotal=0";
        ++passed;
    } else {
        qWarning() << "[wave72] G2 fail:" << err << audit;
    }

    // G3: Ctrl+D and Ctrl+Shift+D are each uniquely bound (count == 1)
    const int nCtrlD = countActionsWithShortcut(&win, QKeySequence(QStringLiteral("Ctrl+D")));
    const int nCtrlShiftD = countActionsWithShortcut(&win, QKeySequence(QStringLiteral("Ctrl+Shift+D")));
    if (nCtrlD == 1 && nCtrlShiftD == 1) {
        qInfo() << "[wave72] G3 PASS: Ctrl+D (duplicate) & Ctrl+Shift+D (default transition) uniquely bound";
        ++passed;
    } else {
        qWarning() << "[wave72] G3 fail: Ctrl+D=" << nCtrlD << "Ctrl+Shift+D=" << nCtrlShiftD;
    }

    // G4: M (quick marker) and Alt+M (mute) are each uniquely bound (count == 1)
    const int nM = countActionsWithShortcut(&win, QKeySequence(QStringLiteral("M")));
    const int nAltM = countActionsWithShortcut(&win, QKeySequence(QStringLiteral("Alt+M")));
    if (nM == 1 && nAltM == 1) {
        qInfo() << "[wave72] G4 PASS: M (quick marker) & Alt+M (mute toggle) uniquely bound";
        ++passed;
    } else {
        qWarning() << "[wave72] G4 fail: M=" << nM << "Alt+M=" << nAltM;
    }

    // G5: ShortcutCustomizeDialog starts with 0 conflicts on unique actions
    {
        shortcut::ShortcutManager mgr;
        QAction a1(QStringLiteral("Duplicate")); a1.setShortcut(QKeySequence(QStringLiteral("Ctrl+D")));
        QAction a2(QStringLiteral("Transition")); a2.setShortcut(QKeySequence(QStringLiteral("Ctrl+Shift+D")));
        QAction a3(QStringLiteral("Marker")); a3.setShortcut(QKeySequence(QStringLiteral("M")));
        QAction a4(QStringLiteral("Mute")); a4.setShortcut(QKeySequence(QStringLiteral("Alt+M")));
        mgr.registerAction(&a1, QStringLiteral("timeline.duplicate"), a1.text(), QStringLiteral("Timeline"));
        mgr.registerAction(&a2, QStringLiteral("edit.default_transition"), a2.text(), QStringLiteral("Edit"));
        mgr.registerAction(&a3, QStringLiteral("marker.quick"), a3.text(), QStringLiteral("Markers"));
        mgr.registerAction(&a4, QStringLiteral("audio.mute"), a4.text(), QStringLiteral("Audio"));
        ShortcutCustomizeDialog dlg(&mgr);
        if (dlg.conflictCount() == 0) {
            qInfo() << "[wave72] G5 PASS: ShortcutCustomizeDialog conflictCount=0";
            ++passed;
        } else {
            qWarning() << "[wave72] G5 fail: conflictCount=" << dlg.conflictCount();
        }
    }

    // G6: DNG AsShotNeutral auto-WB -> applyCameraRawToClip + 1-step Undo
    {
        Timeline tl;
        tl.addVideoTrack();
        ClipInfo c;
        c.filePath = QStringLiteral("auto_wb.dng");
        c.duration = 4.0; c.outPoint = 4.0;
        tl.videoTracks()[0]->setClips({c});
        tl.saveUndoState(QStringLiteral("Init"));

        bayerdng::RawBayerImage raw;
        raw.hasAsShotNeutral = true;
        raw.asShotNeutral = {0.6, 1.0, 0.9};
        const auto autoRaw = bayerdng::autoCameraRawFromDng(raw);
        const bool applied = cameraraw::applyCameraRawToClip(&tl, 0, 0, autoRaw);
        tl.undo();
        const bool undone = tl.videoTracks()[0]->clips()[0].cameraRaw.isDefault();
        if (applied && autoRaw.enabled && autoRaw.colorTempK > 5600.0 && undone) {
            qInfo() << "[wave72] G6 PASS: DNG AsShotNeutral autoCameraRawFromDng + 1-step Undo";
            ++passed;
        } else {
            qWarning() << "[wave72] G6 fail: applied=" << applied << "undone=" << undone;
        }
    }

    // G7: All 4 built-in presets remain 0-conflict
    {
        int total = 0;
        for (auto p : shortcut::ShortcutManager::availablePresets())
            total += shortcut::ShortcutManager::auditPreset(p).size();
        if (total == 0) {
            qInfo() << "[wave72] G7 PASS: all 4 built-in NLE presets 0-conflict";
            ++passed;
        } else {
            qWarning() << "[wave72] G7 fail: preset conflicts=" << total;
        }
    }

    // G8: Clean MCP tool count remains >= 76
    if (registry.toolNames().size() >= 76) {
        qInfo() << "[wave72] G8 PASS: MCP registry tool count verified at" << registry.toolNames().size();
        ++passed;
    } else {
        qWarning() << "[wave72] G8 fail: tool count=" << registry.toolNames().size();
    }

    qInfo() << "=== Wave 72 Summary:" << passed << "/ 8 gates PASS ===";
    return (passed == 8) ? 0 : 1;
}
