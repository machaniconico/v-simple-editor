#include "../ShortcutCustomizeDialog.h"
#include "../ShortcutManager.h"

#include <QAction>
#include <QDebug>
#include <QFile>
#include <QLabel>
#include <QPushButton>
#include <QTableWidget>
#include <QTemporaryDir>

namespace {

bool gate1DialogControlsPresent()
{
    shortcut::ShortcutManager mgr;
    QAction a1(QStringLiteral("Save"));
    a1.setShortcut(QKeySequence(QStringLiteral("Ctrl+S")));
    mgr.registerAction(&a1, QStringLiteral("file.save"), QStringLiteral("Save"), QStringLiteral("File"));

    ShortcutCustomizeDialog dlg(&mgr);
    auto* banner = dlg.findChild<QLabel*>(QStringLiteral("shortcut_conflict_banner"));
    auto* expBtn = dlg.findChild<QPushButton*>(QStringLiteral("shortcut_export_json_btn"));
    auto* impBtn = dlg.findChild<QPushButton*>(QStringLiteral("shortcut_import_json_btn"));
    if (!banner || !expBtn || !impBtn) {
        qWarning() << "[wave69] G1 fail: missing Wave 69 dialog controls";
        return false;
    }
    if (!banner->text().contains(QStringLiteral("0")) || dlg.conflictCount() != 0) {
        qWarning() << "[wave69] G1 fail: initial banner text=" << banner->text();
        return false;
    }
    qInfo() << "[wave69] G1 PASS: ShortcutCustomizeDialog Wave 69 controls & zero-conflict banner";
    return true;
}

bool gate2LiveConflictBannerUpdate()
{
    shortcut::ShortcutManager mgr;
    QAction a1(QStringLiteral("Save"));
    a1.setShortcut(QKeySequence(QStringLiteral("Ctrl+S")));
    QAction a2(QStringLiteral("Split"));
    a2.setShortcut(QKeySequence(QStringLiteral("Ctrl+K")));
    mgr.registerAction(&a1, QStringLiteral("file.save"), QStringLiteral("Save"), QStringLiteral("File"));
    mgr.registerAction(&a2, QStringLiteral("edit.split"), QStringLiteral("Split"), QStringLiteral("Edit"));

    ShortcutCustomizeDialog dlg(&mgr);
    auto* banner = dlg.findChild<QLabel*>(QStringLiteral("shortcut_conflict_banner"));

    // Introduce raw conflict -> dialog rebuilds via bindingsChanged signal
    mgr.setBinding(QStringLiteral("edit.split"), QKeySequence(QStringLiteral("Ctrl+S")));
    if (dlg.conflictCount() != 1 || !banner->text().contains(QStringLiteral("1"))) {
        qWarning() << "[wave69] G2 fail: conflict banner not updated:" << banner->text();
        return false;
    }
    qInfo() << "[wave69] G2 PASS: live conflict banner updates automatically on bindingsChanged";
    return true;
}

bool gate3ConflictingRowHighlight()
{
    shortcut::ShortcutManager mgr;
    QAction a1(QStringLiteral("Save"));
    a1.setShortcut(QKeySequence(QStringLiteral("Ctrl+S")));
    QAction a2(QStringLiteral("Split"));
    a2.setShortcut(QKeySequence(QStringLiteral("Ctrl+S")));
    mgr.registerAction(&a1, QStringLiteral("file.save"), QStringLiteral("Save"), QStringLiteral("File"));
    mgr.registerAction(&a2, QStringLiteral("edit.split"), QStringLiteral("Split"), QStringLiteral("Edit"));

    ShortcutCustomizeDialog dlg(&mgr);
    auto* table = dlg.findChild<QTableWidget*>();
    if (!table || table->rowCount() != 2) {
        qWarning() << "[wave69] G3 fail: table missing or rowCount != 2";
        return false;
    }
    int highlighted = 0;
    for (int r = 0; r < table->rowCount(); ++r) {
        if (table->item(r, 2) && !table->item(r, 2)->toolTip().isEmpty())
            ++highlighted;
    }
    if (highlighted != 2) {
        qWarning() << "[wave69] G3 fail: expected 2 highlighted conflict cells, got" << highlighted;
        return false;
    }
    qInfo() << "[wave69] G3 PASS: conflicting shortcut table cells highlighted with tooltip";
    return true;
}

bool gate4ResolveClearsBanner()
{
    shortcut::ShortcutManager mgr;
    QAction a1(QStringLiteral("Save"));
    a1.setShortcut(QKeySequence(QStringLiteral("Ctrl+S")));
    QAction a2(QStringLiteral("Split"));
    a2.setShortcut(QKeySequence(QStringLiteral("Ctrl+S")));
    mgr.registerAction(&a1, QStringLiteral("file.save"), QStringLiteral("Save"), QStringLiteral("File"));
    mgr.registerAction(&a2, QStringLiteral("edit.split"), QStringLiteral("Split"), QStringLiteral("Edit"));

    ShortcutCustomizeDialog dlg(&mgr);
    auto* banner = dlg.findChild<QLabel*>(QStringLiteral("shortcut_conflict_banner"));

    mgr.assignBindingResolvingConflicts(QStringLiteral("edit.split"), QKeySequence(QStringLiteral("Ctrl+S")));
    if (dlg.conflictCount() != 0 || !banner->text().contains(QStringLiteral("0"))) {
        qWarning() << "[wave69] G4 fail: banner did not clear after resolution:" << banner->text();
        return false;
    }
    qInfo() << "[wave69] G4 PASS: atomic conflict resolution clears conflict banner to 0";
    return true;
}

bool gate5JsonFileExportImportRoundTrip(const QString& tmpDir)
{
    shortcut::ShortcutManager mgr;
    QAction a1(QStringLiteral("Open"));
    a1.setShortcut(QKeySequence(QStringLiteral("Ctrl+O")));
    QAction a2(QStringLiteral("Export"));
    a2.setShortcut(QKeySequence(QStringLiteral("Ctrl+E")));
    mgr.registerAction(&a1, QStringLiteral("file.open"), QStringLiteral("Open"), QStringLiteral("File"));
    mgr.registerAction(&a2, QStringLiteral("file.export"), QStringLiteral("Export"), QStringLiteral("File"));

    mgr.setBinding(QStringLiteral("file.export"), QKeySequence(QStringLiteral("Ctrl+Shift+M")));

    ShortcutCustomizeDialog dlg(&mgr);
    const QString path = tmpDir + QStringLiteral("/keymap.json");
    QString err;
    if (!dlg.exportKeymapToFile(path, &err)) {
        qWarning() << "[wave69] G5 fail: exportKeymapToFile:" << err;
        return false;
    }

    mgr.resetAllToDefaults();
    if (mgr.bindingFor(QStringLiteral("file.export")).sequence != QKeySequence(QStringLiteral("Ctrl+E"))) {
        qWarning() << "[wave69] G5 fail: resetAllToDefaults failed";
        return false;
    }

    const int n = dlg.importKeymapFromFile(path, true, &err);
    if (n != 2
        || mgr.bindingFor(QStringLiteral("file.export")).sequence != QKeySequence(QStringLiteral("Ctrl+Shift+M"))) {
        qWarning() << "[wave69] G5 fail: importKeymapFromFile n=" << n << "err=" << err;
        return false;
    }
    qInfo() << "[wave69] G5 PASS: dialog JSON keymap file export/import round-trip (" << n << "bindings)";
    return true;
}

bool gate6CorruptJsonFileRejected(const QString& tmpDir)
{
    shortcut::ShortcutManager mgr;
    QAction a1(QStringLiteral("Save"));
    a1.setShortcut(QKeySequence(QStringLiteral("Ctrl+S")));
    mgr.registerAction(&a1, QStringLiteral("file.save"), QStringLiteral("Save"), QStringLiteral("File"));

    const QString badPath = tmpDir + QStringLiteral("/bad_keymap.json");
    {
        QFile f(badPath);
        if (!f.open(QIODevice::WriteOnly))
            return false;
        f.write("{ not valid json");
    }

    ShortcutCustomizeDialog dlg(&mgr);
    QString err;
    const int n = dlg.importKeymapFromFile(badPath, true, &err);
    if (n >= 0 || err.isEmpty()) {
        qWarning() << "[wave69] G6 fail: corrupt JSON not rejected n=" << n;
        return false;
    }
    qInfo() << "[wave69] G6 PASS: corrupt JSON keymap file rejected cleanly";
    return true;
}

bool gate7MissingFileRejected(const QString& tmpDir)
{
    shortcut::ShortcutManager mgr;
    ShortcutCustomizeDialog dlg(&mgr);
    QString err;
    if (dlg.importKeymapFromFile(tmpDir + QStringLiteral("/does_not_exist.json"), true, &err) >= 0) {
        qWarning() << "[wave69] G7 fail: missing file returned >= 0";
        return false;
    }
    if (dlg.exportKeymapToFile(QString(), &err)) {
        qWarning() << "[wave69] G7 fail: empty export path returned true";
        return false;
    }
    qInfo() << "[wave69] G7 PASS: missing import file & empty export path safely rejected";
    return true;
}

bool gate8ImportAutoResolvesConflicts(const QString& tmpDir)
{
    shortcut::ShortcutManager mgr;
    QAction a1(QStringLiteral("Save"));
    a1.setShortcut(QKeySequence(QStringLiteral("Ctrl+S")));
    QAction a2(QStringLiteral("Split"));
    a2.setShortcut(QKeySequence(QStringLiteral("Ctrl+K")));
    mgr.registerAction(&a1, QStringLiteral("file.save"), QStringLiteral("Save"), QStringLiteral("File"));
    mgr.registerAction(&a2, QStringLiteral("edit.split"), QStringLiteral("Split"), QStringLiteral("Edit"));

    // Craft a JSON keymap that assigns Ctrl+S to edit.split (colliding with file.save)
    const QString path = tmpDir + QStringLiteral("/collide.json");
    {
        QFile f(path);
        if (!f.open(QIODevice::WriteOnly))
            return false;
        f.write("{\"bindings\":{\"edit.split\":\"Ctrl+S\"}}");
    }

    ShortcutCustomizeDialog dlg(&mgr);
    QString err;
    const int n = dlg.importKeymapFromFile(path, /*clearConflicts=*/true, &err);
    if (n != 1 || dlg.conflictCount() != 0
        || mgr.bindingFor(QStringLiteral("edit.split")).sequence != QKeySequence(QStringLiteral("Ctrl+S"))
        || !mgr.bindingFor(QStringLiteral("file.save")).sequence.isEmpty()) {
        qWarning() << "[wave69] G8 fail: import auto-conflict resolution failed";
        return false;
    }
    qInfo() << "[wave69] G8 PASS: JSON keymap import auto-resolves collisions cleanly";
    return true;
}

} // namespace

int runWave69ShortcutDialogUiSelftest()
{
    qInfo() << "=== Wave 69 ShortcutCustomizeDialog Conflict & JSON Keymap UI Selftest ===";
    QTemporaryDir tmpDir;
    if (!tmpDir.isValid()) {
        qWarning() << "[wave69] Failed to create QTemporaryDir";
        return 1;
    }

    const bool g1 = gate1DialogControlsPresent();
    const bool g2 = gate2LiveConflictBannerUpdate();
    const bool g3 = gate3ConflictingRowHighlight();
    const bool g4 = gate4ResolveClearsBanner();
    const bool g5 = gate5JsonFileExportImportRoundTrip(tmpDir.path());
    const bool g6 = gate6CorruptJsonFileRejected(tmpDir.path());
    const bool g7 = gate7MissingFileRejected(tmpDir.path());
    const bool g8 = gate8ImportAutoResolvesConflicts(tmpDir.path());

    const int passed = (g1 ? 1 : 0) + (g2 ? 1 : 0) + (g3 ? 1 : 0) + (g4 ? 1 : 0)
                     + (g5 ? 1 : 0) + (g6 ? 1 : 0) + (g7 ? 1 : 0) + (g8 ? 1 : 0);
    qInfo() << "=== Wave 69 Summary:" << passed << "/ 8 gates PASS ===";
    return (passed == 8) ? 0 : 1;
}
