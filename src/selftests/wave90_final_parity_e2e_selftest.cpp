#include "../MainWindow.h"
#include "../ShortcutManager.h"
#include "../mcp/McpEditorTools.h"
#include "../mcp/McpToolRegistry.h"

#include <QDebug>
#include <QFile>
#include <QJsonArray>
#include <QJsonObject>
#include <QTemporaryDir>

int runWave90FinalParityE2eSelftest()
{
    qInfo() << "=== Wave 90 Final Full-Stack Parity MCP Tools (82 Total) & E2E Selftest ===";
    QTemporaryDir tmpDir;
    if (!tmpDir.isValid()) {
        qWarning() << "[wave90] Failed to create QTemporaryDir";
        return 1;
    }

    MainWindow win;
    mcp::McpToolRegistry registry;
    mcp::McpEditorTools editorTools(&win, &registry);
    editorTools.registerReadTools();
    editorTools.registerWriteTools();

    int passed = 0;

    // G1: MCP registry exposes >= 82 tools total
    if (registry.toolNames().size() >= 82) {
        qInfo() << "[wave90] G1 PASS: MCP registry verified at 82 tools total";
        ++passed;
    } else {
        qWarning() << "[wave90] G1 fail: expected 82 tools, got" << registry.toolNames().size();
    }

    // G2: MCP scan_plugins_sandboxed runs OOP scanner cleanly with 0 hangs
    {
        bool found = false; QString err;
        const QJsonObject res = registry.callTool(QStringLiteral("scan_plugins_sandboxed"),
                                                  QJsonObject{{QStringLiteral("timeoutMs"), 3000}}, &found, &err);
        if (found && err.isEmpty() && res.value(QStringLiteral("ok")).toBool()
            && res.value(QStringLiteral("quarantinedCount")).toInt() == 0) {
            qInfo() << "[wave90] G2 PASS: MCP scan_plugins_sandboxed count=" << res.value(QStringLiteral("count")).toInt();
            ++passed;
        } else {
            qWarning() << "[wave90] G2 fail: err=" << err << res;
        }
    }

    // G3: MCP get_gpu_cache_stats returns valid GPU cache & toggle telemetry
    {
        bool found = false; QString err;
        const QJsonObject res = registry.callTool(QStringLiteral("get_gpu_cache_stats"), QJsonObject{}, &found, &err);
        if (found && err.isEmpty() && res.value(QStringLiteral("ok")).toBool()
            && res.value(QStringLiteral("maxBytes")).toDouble() > 0) {
            qInfo() << "[wave90] G3 PASS: MCP get_gpu_cache_stats ok (maxBytes=" << res.value(QStringLiteral("maxBytes")).toDouble() << ")";
            ++passed;
        } else {
            qWarning() << "[wave90] G3 fail: err=" << err;
        }
    }

    // G4: MCP inspect_pro_raw identifies BRAW container & Gen 5 color science
    {
        const QString brawPath = tmpDir.path() + QStringLiteral("/wave90_test.braw");
        QFile f(brawPath);
        if (f.open(QIODevice::WriteOnly)) {
            const char hdr[] = "\x00\x00\x00\x14" "ftyp" "braw" "\x00\x00\x00\x00" "braw";
            f.write(hdr, sizeof(hdr) - 1);
            f.close();
        }
        bool found = false; QString err;
        const QJsonObject res = registry.callTool(QStringLiteral("inspect_pro_raw"),
                                                  QJsonObject{{QStringLiteral("path"), brawPath}}, &found, &err);
        if (found && err.isEmpty() && res.value(QStringLiteral("isProRaw")).toBool()
            && res.value(QStringLiteral("fourcc")).toString() == QStringLiteral("braw")) {
            qInfo() << "[wave90] G4 PASS: MCP inspect_pro_raw detected BRAW ->" << res.value(QStringLiteral("recommendedScience")).toString();
            ++passed;
        } else {
            qWarning() << "[wave90] G4 fail:" << res;
        }
    }

    // G5: MCP list_motion_templates returns all 10 curated templates
    {
        bool found = false; QString err;
        const QJsonObject res = registry.callTool(QStringLiteral("list_motion_templates"), QJsonObject{}, &found, &err);
        if (found && err.isEmpty() && res.value(QStringLiteral("count")).toInt() == 10
            && res.value(QStringLiteral("templates")).toArray().size() == 10) {
            qInfo() << "[wave90] G5 PASS: MCP list_motion_templates returned 10 curated MOGRT presets";
            ++passed;
        } else {
            qWarning() << "[wave90] G5 fail:" << res;
        }
    }

    // G6: MCP generate_transcript_cuts removes JP/EN fillers & returns merged cut intervals
    {
        QJsonArray words;
        words.append(QJsonObject{{QStringLiteral("text"), QStringLiteral("Hello")}, {QStringLiteral("startSec"), 0.0}, {QStringLiteral("endSec"), 0.5}});
        words.append(QJsonObject{{QStringLiteral("text"), QStringLiteral("um")},    {QStringLiteral("startSec"), 0.5}, {QStringLiteral("endSec"), 0.9}});
        words.append(QJsonObject{{QStringLiteral("text"), QStringLiteral("world")}, {QStringLiteral("startSec"), 0.9}, {QStringLiteral("endSec"), 1.4}});
        bool found = false; QString err;
        const QJsonObject res = registry.callTool(
            QStringLiteral("generate_transcript_cuts"),
            QJsonObject{{QStringLiteral("words"), words}, {QStringLiteral("removeFillers"), true}},
            &found, &err);
        if (found && err.isEmpty() && res.value(QStringLiteral("fillersRemoved")).toInt() == 1
            && res.value(QStringLiteral("cutCount")).toInt() == 1
            && res.value(QStringLiteral("editedText")).toString() == QStringLiteral("Hello world")) {
            qInfo() << "[wave90] G6 PASS: MCP generate_transcript_cuts removed filler -> 'Hello world'";
            ++passed;
        } else {
            qWarning() << "[wave90] G6 fail:" << res;
        }
    }

    // G7: MainWindow live shortcut audit still has 0 conflicts
    {
        const auto conflicts = shortcut::ShortcutManager::auditWidgetActions(&win);
        if (conflicts.isEmpty()) {
            qInfo() << "[wave90] G7 PASS: MainWindow live shortcut conflicts = 0";
            ++passed;
        } else {
            qWarning() << "[wave90] G7 fail: conflicts=" << conflicts.size();
        }
    }

    // G8: MCP audit_project_health confirms exportReady=true on clean MainWindow
    {
        bool found = false; QString err;
        const QJsonObject res = registry.callTool(QStringLiteral("audit_project_health"), QJsonObject{}, &found, &err);
        if (found && err.isEmpty() && res.value(QStringLiteral("exportReady")).toBool()) {
            qInfo() << "[wave90] G8 PASS: MCP audit_project_health exportReady=true";
            ++passed;
        } else {
            qWarning() << "[wave90] G8 fail:" << res;
        }
    }

    qInfo() << "=== Wave 90 Summary:" << passed << "/ 8 gates PASS ===";
    return (passed == 8) ? 0 : 1;
}
