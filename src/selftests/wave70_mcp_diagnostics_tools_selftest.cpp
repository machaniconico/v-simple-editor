#include "../MainWindow.h"
#include "../color/BayerDngDecoder.h"
#include "../mcp/McpEditorTools.h"
#include "../mcp/McpToolRegistry.h"

#include <QDebug>
#include <QJsonArray>
#include <QJsonObject>
#include <QTemporaryDir>

#include <cmath>
#include <cstdint>

namespace {

QJsonObject invokeTool(mcp::McpToolRegistry &reg, const QString &name,
                       const QJsonObject &args, QString *errOut)
{
    bool found = false;
    QString errStr;
    const QJsonObject out = invokeTool(reg, name, args, &found, &errStr);
    if (!found && errStr.isEmpty())
        errStr = QStringLiteral("tool not found");
    if (errOut)
        *errOut = errStr;
    return out;
}

bool gate1AllWave70ToolsRegistered(mcp::McpToolRegistry &reg)
{
    const QStringList names = reg.toolNames();
    const QStringList expected = {
        QStringLiteral("get_gpu_pipeline_info"),
        QStringLiteral("get_dng_cache_status"),
        QStringLiteral("audit_shortcuts"),
        QStringLiteral("measure_surround_preview")
    };
    for (const QString &n : expected) {
        if (!names.contains(n)) {
            qWarning() << "[wave70] G1 fail: missing tool" << n;
            return false;
        }
    }
    if (names.size() != 76) {
        qWarning() << "[wave70] G1 fail: expected 76 MCP tools, got" << names.size();
        return false;
    }
    qInfo() << "[wave70] G1 PASS: all 4 Wave 70 MCP tools registered (total=" << names.size() << ")";
    return true;
}

bool gate2GetGpuPipelineInfo(mcp::McpToolRegistry &reg)
{
    QString err;
    const QJsonObject res = invokeTool(reg, QStringLiteral("get_gpu_pipeline_info"), {}, &err);
    if (!err.isEmpty() || !res.value(QStringLiteral("ok")).toBool()
        || !res.value(QStringLiteral("initialized")).toBool()
        || res.value(QStringLiteral("adapterName")).toString().isEmpty()) {
        qWarning() << "[wave70] G2 fail: get_gpu_pipeline_info err=" << err << res;
        return false;
    }
    qInfo() << "[wave70] G2 PASS: get_gpu_pipeline_info adapter="
            << res.value(QStringLiteral("adapterName")).toString();
    return true;
}

bool gate3DngCacheStatusAndClear(mcp::McpToolRegistry &reg, const QString &tmpDir)
{
    bayerdng::clearDngCache();
    bayerdng::RawBayerImage raw;
    raw.width = 16; raw.height = 16; raw.bitsPerSample = 16;
    raw.samples.assign(16 * 16, 20000);
    const QString dngPath = tmpDir + QStringLiteral("/w70.dng");
    if (!bayerdng::writeUncompressedDng(dngPath, raw))
        return false;
    if (bayerdng::decodeDngCached16(dngPath).isNull())
        return false;

    QString err;
    const QJsonObject st1 = invokeTool(reg, QStringLiteral("get_dng_cache_status"), {}, &err);
    if (!err.isEmpty() || st1.value(QStringLiteral("entries")).toInt() != 1) {
        qWarning() << "[wave70] G3 fail: expected 1 cache entry, got" << st1;
        return false;
    }

    const QJsonObject st2 = invokeTool(reg, QStringLiteral("get_dng_cache_status"),
                                         QJsonObject{{QStringLiteral("clear"), true}}, &err);
    if (!err.isEmpty() || !st2.value(QStringLiteral("cleared")).toBool()
        || st2.value(QStringLiteral("entries")).toInt() != 0) {
        qWarning() << "[wave70] G3 fail: clear=true did not empty cache" << st2;
        return false;
    }
    qInfo() << "[wave70] G3 PASS: get_dng_cache_status reports & clears LRU cache (1 -> 0)";
    return true;
}

bool gate4AuditShortcutsPresetsClean(mcp::McpToolRegistry &reg)
{
    QString err;
    const QJsonObject res = invokeTool(reg, QStringLiteral("audit_shortcuts"), {}, &err);
    if (!err.isEmpty() || !res.value(QStringLiteral("ok")).toBool()
        || res.value(QStringLiteral("presetConflictTotal")).toInt(-1) != 0) {
        qWarning() << "[wave70] G4 fail: audit_shortcuts err=" << err << res;
        return false;
    }
    qInfo() << "[wave70] G4 PASS: audit_shortcuts reports 0 preset conflicts (liveConflicts="
            << res.value(QStringLiteral("liveConflictCount")).toInt() << ")";
    return true;
}

bool gate5MeasureSurroundPreviewDefault(mcp::McpToolRegistry &reg)
{
    QString err;
    const QJsonObject res = invokeTool(reg, QStringLiteral("measure_surround_preview"),
                                         QJsonObject{{QStringLiteral("trackIndex"), 0},
                                                     {QStringLiteral("amplitude"), 0.5}}, &err);
    const QJsonArray peaks = res.value(QStringLiteral("peakLinear")).toArray();
    const QJsonArray rms = res.value(QStringLiteral("rmsDb")).toArray();
    if (!err.isEmpty() || !res.value(QStringLiteral("ok")).toBool()
        || peaks.size() != 6 || rms.size() != 6
        || res.value(QStringLiteral("clipping")).toBool()) {
        qWarning() << "[wave70] G5 fail: measure_surround_preview err=" << err << res;
        return false;
    }
    qInfo() << "[wave70] G5 PASS: measure_surround_preview 6ch peaks/RMS (maxPeakDb="
            << res.value(QStringLiteral("maxPeakDb")).toDouble() << ")";
    return true;
}

bool gate6MeasureSurroundPreviewClipFlag(mcp::McpToolRegistry &reg)
{
    QString err;
    const QJsonObject res = invokeTool(reg, QStringLiteral("measure_surround_preview"),
                                         QJsonObject{{QStringLiteral("trackIndex"), 0},
                                                     {QStringLiteral("amplitude"), 1.8}}, &err);
    if (!err.isEmpty() || !res.value(QStringLiteral("clipping")).toBool()) {
        qWarning() << "[wave70] G6 fail: expected clipping=true for amp=1.8" << res;
        return false;
    }
    qInfo() << "[wave70] G6 PASS: measure_surround_preview flags clipping=true at amplitude=1.8";
    return true;
}

bool gate7SurroundPanReflectedInPreview(mcp::McpToolRegistry &reg)
{
    QString err;
    // Pan track 0 hard rear-left + LFE via Wave 63 tool
    invokeTool(reg, QStringLiteral("set_track_surround_pan"),
                 QJsonObject{{QStringLiteral("trackIndex"), 0},
                             {QStringLiteral("panX"), -1.0},
                             {QStringLiteral("panY"), -1.0},
                             {QStringLiteral("lfeSend"), 0.6}}, &err);
    if (!err.isEmpty()) {
        qWarning() << "[wave70] G7 fail: set_track_surround_pan err=" << err;
        return false;
    }

    const QJsonObject res = invokeTool(reg, QStringLiteral("measure_surround_preview"),
                                         QJsonObject{{QStringLiteral("trackIndex"), 0},
                                                     {QStringLiteral("amplitude"), 0.5}}, &err);
    const QJsonArray peaks = res.value(QStringLiteral("peakLinear")).toArray();
    // BL is index 4, LFE is index 3, FR is index 1
    if (peaks.size() != 6 || peaks[4].toDouble() < 0.4 || peaks[3].toDouble() < 0.2
        || peaks[1].toDouble() > 0.05) {
        qWarning() << "[wave70] G7 fail: spatial pan not reflected in preview" << peaks;
        return false;
    }
    qInfo() << "[wave70] G7 PASS: set_track_surround_pan -> measure_surround_preview cross-tool sync";
    return true;
}

bool gate8CleanReset(mcp::McpToolRegistry &reg)
{
    QString err;
    invokeTool(reg, QStringLiteral("set_track_surround_pan"),
                 QJsonObject{{QStringLiteral("trackIndex"), 0},
                             {QStringLiteral("panX"), 0.0},
                             {QStringLiteral("panY"), 1.0},
                             {QStringLiteral("lfeSend"), 0.0}}, &err);
    bayerdng::clearDngCache();
    if (!err.isEmpty() || bayerdng::dngCacheEntryCount() != 0) {
        qWarning() << "[wave70] G8 fail: clean reset";
        return false;
    }
    qInfo() << "[wave70] G8 PASS: clean teardown";
    return true;
}

} // namespace

int runWave70McpDiagnosticsToolsSelftest()
{
    qInfo() << "=== Wave 70 MCP Diagnostics & Pro Automation Tools (76 total) Selftest ===";
    QTemporaryDir tmpDir;
    if (!tmpDir.isValid()) {
        qWarning() << "[wave70] Failed to create QTemporaryDir";
        return 1;
    }

    MainWindow win;
    mcp::McpToolRegistry registry;
    mcp::McpEditorTools tools(&win, &registry);
    tools.registerReadTools();
    tools.registerWriteTools();

    const bool g1 = gate1AllWave70ToolsRegistered(registry);
    const bool g2 = gate2GetGpuPipelineInfo(registry);
    const bool g3 = gate3DngCacheStatusAndClear(registry, tmpDir.path());
    const bool g4 = gate4AuditShortcutsPresetsClean(registry);
    const bool g5 = gate5MeasureSurroundPreviewDefault(registry);
    const bool g6 = gate6MeasureSurroundPreviewClipFlag(registry);
    const bool g7 = gate7SurroundPanReflectedInPreview(registry);
    const bool g8 = gate8CleanReset(registry);

    const int passed = (g1 ? 1 : 0) + (g2 ? 1 : 0) + (g3 ? 1 : 0) + (g4 ? 1 : 0)
                     + (g5 ? 1 : 0) + (g6 ? 1 : 0) + (g7 ? 1 : 0) + (g8 ? 1 : 0);
    qInfo() << "=== Wave 70 Summary:" << passed << "/ 8 gates PASS ===";
    return (passed == 8) ? 0 : 1;
}
