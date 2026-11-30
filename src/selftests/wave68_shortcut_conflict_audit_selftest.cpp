#include "../ShortcutManager.h"

#include <QAction>
#include <QDebug>
#include <QJsonObject>
#include <QWidget>

namespace {

bool gate1AllBuiltinPresetsConflictFree()
{
    for (const shortcut::Preset p : shortcut::ShortcutManager::availablePresets()) {
        const auto conflicts = shortcut::ShortcutManager::auditPreset(p);
        if (!conflicts.isEmpty()) {
            qWarning() << "[wave68] G1 fail: preset" << shortcut::ShortcutManager::presetDisplayName(p)
                       << "has" << conflicts.size() << "conflict(s), first:"
                       << conflicts.first().sequence.toString() << conflicts.first().actionIds;
            return false;
        }
    }
    qInfo() << "[wave68] G1 PASS: all 4 built-in NLE presets (VEditor/Premiere/FCP/DaVinci) have 0 conflicts";
    return true;
}

bool gate2FindConflictsDetectsDuplicates()
{
    shortcut::ShortcutManager mgr;
    QAction a1(QStringLiteral("Split"));
    a1.setShortcut(QKeySequence(QStringLiteral("Ctrl+K")));
    QAction a2(QStringLiteral("Cut"));
    a2.setShortcut(QKeySequence(QStringLiteral("Ctrl+X")));
    QAction a3(QStringLiteral("Export"));
    a3.setShortcut(QKeySequence(QStringLiteral("Ctrl+E")));

    mgr.registerAction(&a1, QStringLiteral("edit.split"), QStringLiteral("Split"), QStringLiteral("Edit"));
    mgr.registerAction(&a2, QStringLiteral("edit.cut"), QStringLiteral("Cut"), QStringLiteral("Edit"));
    mgr.registerAction(&a3, QStringLiteral("file.export"), QStringLiteral("Export"), QStringLiteral("File"));

    if (!mgr.findConflicts().isEmpty()) {
        qWarning() << "[wave68] G2 fail: unexpected initial conflict";
        return false;
    }

    mgr.setBinding(QStringLiteral("edit.cut"), QKeySequence(QStringLiteral("Ctrl+K")));
    const auto conflicts = mgr.findConflicts();
    if (conflicts.size() != 1 || conflicts[0].actionIds.size() != 2
        || !conflicts[0].actionIds.contains(QStringLiteral("edit.split"))
        || !conflicts[0].actionIds.contains(QStringLiteral("edit.cut"))) {
        qWarning() << "[wave68] G2 fail: conflict detection mismatch";
        return false;
    }

    qInfo() << "[wave68] G2 PASS: findConflicts detects duplicate Ctrl+K across edit.split & edit.cut";
    return true;
}

bool gate3ConflictingActionsLookup()
{
    shortcut::ShortcutManager mgr;
    QAction a1(QStringLiteral("Save"));
    a1.setShortcut(QKeySequence(QStringLiteral("Ctrl+S")));
    mgr.registerAction(&a1, QStringLiteral("file.save"), QStringLiteral("Save"), QStringLiteral("File"));

    const QStringList hits = mgr.conflictingActionsFor(QKeySequence(QStringLiteral("Ctrl+S")),
                                                       QStringLiteral("file.export"));
    const QStringList selfExclude = mgr.conflictingActionsFor(QKeySequence(QStringLiteral("Ctrl+S")),
                                                              QStringLiteral("file.save"));
    const QStringList emptySeq = mgr.conflictingActionsFor(QKeySequence(), QStringLiteral("file.export"));

    if (hits != QStringList{QStringLiteral("file.save")} || !selfExclude.isEmpty() || !emptySeq.isEmpty()) {
        qWarning() << "[wave68] G3 fail: conflictingActionsFor mismatch";
        return false;
    }

    qInfo() << "[wave68] G3 PASS: conflictingActionsFor excludes self & empty sequences";
    return true;
}

bool gate4AtomicConflictResolution()
{
    shortcut::ShortcutManager mgr;
    QAction a1(QStringLiteral("Undo"));
    a1.setShortcut(QKeySequence(QStringLiteral("Ctrl+Z")));
    QAction a2(QStringLiteral("Redo"));
    a2.setShortcut(QKeySequence(QStringLiteral("Ctrl+Y")));

    mgr.registerAction(&a1, QStringLiteral("edit.undo"), QStringLiteral("Undo"), QStringLiteral("Edit"));
    mgr.registerAction(&a2, QStringLiteral("edit.redo"), QStringLiteral("Redo"), QStringLiteral("Edit"));

    QStringList cleared;
    const bool ok = mgr.assignBindingResolvingConflicts(QStringLiteral("edit.redo"),
                                                        QKeySequence(QStringLiteral("Ctrl+Z")),
                                                        &cleared);
    if (!ok || cleared != QStringList{QStringLiteral("edit.undo")}
        || !a1.shortcut().isEmpty()
        || a2.shortcut() != QKeySequence(QStringLiteral("Ctrl+Z"))
        || !mgr.findConflicts().isEmpty()) {
        qWarning() << "[wave68] G4 fail: atomic conflict resolution failed";
        return false;
    }

    // Unknown actionId must return false
    if (mgr.assignBindingResolvingConflicts(QStringLiteral("nonexistent.action"),
                                            QKeySequence(QStringLiteral("Ctrl+Q")))) {
        qWarning() << "[wave68] G4 fail: unknown actionId returned true";
        return false;
    }

    qInfo() << "[wave68] G4 PASS: assignBindingResolvingConflicts atomically clears loser & updates QAction";
    return true;
}

bool gate5WidgetActionTreeAudit()
{
    QWidget root;
    QWidget child(&root);

    QAction a1(QStringLiteral("Play"), &root);
    a1.setObjectName(QStringLiteral("act_play"));
    a1.setShortcut(QKeySequence(QStringLiteral("Space")));
    root.addAction(&a1);

    QAction a2(QStringLiteral("DuplicateSpace"), &child);
    a2.setObjectName(QStringLiteral("act_dup"));
    a2.setShortcut(QKeySequence(QStringLiteral("Space")));
    child.addAction(&a2);

    // Disabled action should not trigger conflict
    QAction a3(QStringLiteral("DisabledSpace"), &child);
    a3.setObjectName(QStringLiteral("act_disabled"));
    a3.setShortcut(QKeySequence(QStringLiteral("Space")));
    a3.setEnabled(false);
    child.addAction(&a3);

    const auto conflicts = shortcut::ShortcutManager::auditWidgetActions(&root);
    if (conflicts.size() != 1 || conflicts[0].actionIds.size() != 2
        || !conflicts[0].actionIds.contains(QStringLiteral("act_play"))
        || !conflicts[0].actionIds.contains(QStringLiteral("act_dup"))) {
        qWarning() << "[wave68] G5 fail: auditWidgetActions count=" << conflicts.size();
        return false;
    }

    // Null widget must return empty cleanly
    if (!shortcut::ShortcutManager::auditWidgetActions(nullptr).isEmpty()) {
        qWarning() << "[wave68] G5 fail: nullptr audit non-empty";
        return false;
    }

    qInfo() << "[wave68] G5 PASS: auditWidgetActions finds active Space collision & ignores disabled";
    return true;
}

bool gate6JsonKeymapRoundTrip()
{
    shortcut::ShortcutManager mgr;
    QAction a1(QStringLiteral("Open"));
    a1.setShortcut(QKeySequence(QStringLiteral("Ctrl+O")));
    QAction a2(QStringLiteral("Save"));
    a2.setShortcut(QKeySequence(QStringLiteral("Ctrl+S")));
    mgr.registerAction(&a1, QStringLiteral("file.open"), QStringLiteral("Open"), QStringLiteral("File"));
    mgr.registerAction(&a2, QStringLiteral("file.save"), QStringLiteral("Save"), QStringLiteral("File"));

    mgr.setBinding(QStringLiteral("file.open"), QKeySequence(QStringLiteral("Ctrl+Alt+O")));
    const QJsonObject exported = mgr.exportKeymapJson();

    mgr.resetAllToDefaults();
    if (mgr.bindingFor(QStringLiteral("file.open")).sequence != QKeySequence(QStringLiteral("Ctrl+O"))) {
        qWarning() << "[wave68] G6 fail: resetAllToDefaults failed";
        return false;
    }

    const int count = mgr.importKeymapJson(exported, /*clearConflicts=*/true);
    if (count != 2
        || mgr.bindingFor(QStringLiteral("file.open")).sequence != QKeySequence(QStringLiteral("Ctrl+Alt+O"))
        || mgr.bindingFor(QStringLiteral("file.save")).sequence != QKeySequence(QStringLiteral("Ctrl+S"))) {
        qWarning() << "[wave68] G6 fail: JSON keymap import mismatch count=" << count;
        return false;
    }

    qInfo() << "[wave68] G6 PASS: JSON keymap export/import round-trip (" << count << "bindings)";
    return true;
}

bool gate7MalformedJsonKeymapImportGuard()
{
    shortcut::ShortcutManager mgr;
    QAction a1(QStringLiteral("Save"));
    a1.setShortcut(QKeySequence(QStringLiteral("Ctrl+S")));
    mgr.registerAction(&a1, QStringLiteral("file.save"), QStringLiteral("Save"), QStringLiteral("File"));

    QJsonObject bad;
    QJsonObject b;
    b[QStringLiteral("unknown.id")] = QStringLiteral("Ctrl+U");
    b[QStringLiteral("file.save")] = 12345; // wrong JSON type (int instead of string)
    bad[QStringLiteral("bindings")] = b;

    const int applied = mgr.importKeymapJson(bad, true);
    if (applied != 0 || a1.shortcut() != QKeySequence(QStringLiteral("Ctrl+S"))) {
        qWarning() << "[wave68] G7 fail: malformed JSON modified bindings applied=" << applied;
        return false;
    }

    qInfo() << "[wave68] G7 PASS: malformed JSON keymap safely ignored";
    return true;
}

bool gate8EmptySequenceClearNoFalseConflict()
{
    shortcut::ShortcutManager mgr;
    QAction a1(QStringLiteral("A1"));
    QAction a2(QStringLiteral("A2"));
    mgr.registerAction(&a1, QStringLiteral("a1"), QStringLiteral("A1"), QStringLiteral("Test"));
    mgr.registerAction(&a2, QStringLiteral("a2"), QStringLiteral("A2"), QStringLiteral("Test"));

    // Multiple unbound (empty) actions must NEVER be reported as conflicting
    if (!mgr.findConflicts().isEmpty()) {
        qWarning() << "[wave68] G8 fail: empty sequences flagged as conflict";
        return false;
    }

    qInfo() << "[wave68] G8 PASS: multiple unbound actions produce 0 false conflicts";
    return true;
}

} // namespace

int runWave68ShortcutConflictAuditSelftest()
{
    qInfo() << "=== Wave 68 Shortcut Conflict Detector, Preset Audit & JSON Keymap Selftest ===";
    const bool g1 = gate1AllBuiltinPresetsConflictFree();
    const bool g2 = gate2FindConflictsDetectsDuplicates();
    const bool g3 = gate3ConflictingActionsLookup();
    const bool g4 = gate4AtomicConflictResolution();
    const bool g5 = gate5WidgetActionTreeAudit();
    const bool g6 = gate6JsonKeymapRoundTrip();
    const bool g7 = gate7MalformedJsonKeymapImportGuard();
    const bool g8 = gate8EmptySequenceClearNoFalseConflict();

    const int passed = (g1 ? 1 : 0) + (g2 ? 1 : 0) + (g3 ? 1 : 0) + (g4 ? 1 : 0)
                     + (g5 ? 1 : 0) + (g6 ? 1 : 0) + (g7 ? 1 : 0) + (g8 ? 1 : 0);
    qInfo() << "=== Wave 68 Summary:" << passed << "/ 8 gates PASS ===";
    return (passed == 8) ? 0 : 1;
}
