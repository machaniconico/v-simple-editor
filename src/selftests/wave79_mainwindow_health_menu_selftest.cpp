#include "../MainWindow.h"
#include "../ProjectHealthDialog.h"
#include "../ShortcutManager.h"
#include "../mcp/McpEditorTools.h"
#include "../mcp/McpToolRegistry.h"

#include <QAction>
#include <QDebug>
#include <QJsonObject>
#include <QTemporaryDir>

int runWave79MainWindowHealthMenuSelftest()
{
    qInfo() << "=== Wave 79 MainWindow Project Health Menu & Zero-Conflict Selftest ===";
    QTemporaryDir tmpDir;
    if (!tmpDir.isValid()) {
        qWarning() << "[wave79] Failed to create QTemporaryDir";
        return 1;
    }

    MainWindow win;
    int passed = 0;

    // G1: action_project_health exists in MainWindow action tree
    QAction *healthAct = win.findChild<QAction *>(QStringLiteral("action_project_health"));
    if (healthAct && healthAct->isEnabled()) {
        qInfo() << "[wave79] G1 PASS: action_project_health present & enabled";
        ++passed;
    } else {
        qWarning() << "[wave79] G1 fail: action_project_health missing";
    }

    // G2: Shortcut is Ctrl+Shift+H
    if (healthAct && healthAct->shortcut() == QKeySequence(QStringLiteral("Ctrl+Shift+H"))) {
        qInfo() << "[wave79] G2 PASS: shortcut Ctrl+Shift+H bound";
        ++passed;
    } else {
        qWarning() << "[wave79] G2 fail: shortcut=" << (healthAct ? healthAct->shortcut().toString() : QStringLiteral("null"));
    }

    // G3: Adding Ctrl+Shift+H keeps MainWindow at 0 live shortcut conflicts
    const auto liveConflicts = shortcut::ShortcutManager::auditWidgetActions(&win);
    if (liveConflicts.isEmpty()) {
        qInfo() << "[wave79] G3 PASS: MainWindow remains at 0 live shortcut conflicts";
        ++passed;
    } else {
        for (const auto &c : liveConflicts)
            qWarning() << "[wave79] G3 fail conflict:" << c.sequence.toString() << c.actionIds;
    }

    // G4: MCP audit_shortcuts still reports 0 live & 0 preset conflicts
    mcp::McpToolRegistry registry;
    mcp::McpEditorTools tools(&win, &registry);
    tools.registerReadTools();
    tools.registerWriteTools();
    {
        bool found = false; QString err;
        const QJsonObject res = registry.callTool(QStringLiteral("audit_shortcuts"), {}, &found, &err);
        if (found && err.isEmpty()
            && res.value(QStringLiteral("liveConflictCount")).toInt(-1) == 0
            && res.value(QStringLiteral("presetConflictTotal")).toInt(-1) == 0) {
            qInfo() << "[wave79] G4 PASS: MCP audit_shortcuts 0 live / 0 preset conflicts";
            ++passed;
        } else {
            qWarning() << "[wave79] G4 fail:" << res;
        }
    }

    // G5: ProjectHealthDialog runAudit on live MainWindow reports exportReady=true
    {
        ProjectHealthDialog dlg(&win);
        dlg.runAudit(nullptr, win.surroundProjectState(),
                     extplugin::ExternalPluginChainManager::instance().state(), &win);
        if (dlg.report().isExportReady() && dlg.report().errorCount == 0 && dlg.report().warningCount == 0) {
            qInfo() << "[wave79] G5 PASS: ProjectHealthDialog live MainWindow audit clean";
            ++passed;
        } else {
            qWarning() << "[wave79] G5 fail: err=" << dlg.report().errorCount << "warn=" << dlg.report().warningCount;
        }
    }

    // G6: Exporting live audit JSON from ProjectHealthDialog succeeds
    {
        ProjectHealthDialog dlg(&win);
        dlg.runAudit(nullptr, win.surroundProjectState(), {}, &win);
        const QString path = tmpDir.path() + QStringLiteral("/mw_health.json");
        QString err;
        if (dlg.exportReportJson(path, &err)) {
            qInfo() << "[wave79] G6 PASS: live MainWindow health JSON exported";
            ++passed;
        } else {
            qWarning() << "[wave79] G6 fail:" << err;
        }
    }

    // G7: MCP audit_project_health matches live MainWindow clean state
    {
        bool found = false; QString err;
        const QJsonObject res = registry.callTool(QStringLiteral("audit_project_health"), {}, &found, &err);
        if (found && err.isEmpty() && res.value(QStringLiteral("exportReady")).toBool()
            && res.value(QStringLiteral("errorCount")).toInt(-1) == 0) {
            qInfo() << "[wave79] G7 PASS: MCP audit_project_health matches live MainWindow";
            ++passed;
        } else {
            qWarning() << "[wave79] G7 fail:" << res;
        }
    }

    // G8: Action text is non-empty Japanese menu label
    if (healthAct && healthAct->text().contains(QStringLiteral("ヘルスチェック"))) {
        qInfo() << "[wave79] G8 PASS: menu label verified (" << healthAct->text() << ")";
        ++passed;
    } else {
        qWarning() << "[wave79] G8 fail";
    }

    qInfo() << "=== Wave 79 Summary:" << passed << "/ 8 gates PASS ===";
    return (passed == 8) ? 0 : 1;
}
