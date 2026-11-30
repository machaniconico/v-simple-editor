#include "../MainWindow.h"
#include "../ProjectHealthAuditor.h"
#include "../mcp/McpEditorTools.h"
#include "../mcp/McpToolRegistry.h"

#include <QDebug>
#include <QFile>
#include <QJsonArray>
#include <QJsonObject>
#include <QTemporaryDir>

namespace {

bool hasIssueCode(const health::HealthReport &rep, const QString &code)
{
    for (const auto &iss : rep.issues) {
        if (iss.code == code)
            return true;
    }
    return false;
}

} // namespace

int runWave74ProjectHealthAuditSelftest()
{
    qInfo() << "=== Wave 74 Pre-Export Project Health Auditor & MCP Tool (77 total) Selftest ===";
    QTemporaryDir tmpDir;
    if (!tmpDir.isValid()) {
        qWarning() << "[wave74] Failed to create QTemporaryDir";
        return 1;
    }

    int passed = 0;

    // G1: Clean empty/virtual project reports exportReady=true and 0 issues
    {
        Timeline tl;
        tl.addVideoTrack();
        ClipInfo c;
        c.filePath = QStringLiteral("solid://clean");
        c.duration = 5.0; c.inPoint = 0.0; c.outPoint = 5.0;
        tl.videoTracks()[0]->setClips({c});

        const auto rep = health::auditProjectHealth(&tl, {}, {}, nullptr);
        if (rep.isExportReady() && rep.errorCount == 0 && rep.warningCount == 0 && rep.videoClipCount == 1) {
            qInfo() << "[wave74] G1 PASS: clean virtual timeline exportReady=true (0 issues)";
            ++passed;
        } else {
            qWarning() << "[wave74] G1 fail: errors=" << rep.errorCount << "warnings=" << rep.warningCount;
        }
    }

    // G2: Offline media & invalid clip timing flagged as Error (exportReady=false)
    {
        Timeline tl;
        tl.addVideoTrack();
        ClipInfo c1;
        c1.filePath = tmpDir.path() + QStringLiteral("/missing_video.mp4");
        c1.duration = 5.0; c1.inPoint = 0.0; c1.outPoint = 5.0;
        ClipInfo c2;
        c2.filePath = QStringLiteral("solid://bad_timing");
        c2.duration = 0.0; c2.inPoint = 3.0; c2.outPoint = 1.0;
        tl.videoTracks()[0]->setClips({c1, c2});

        const auto rep = health::auditProjectHealth(&tl, {}, {}, nullptr);
        if (!rep.isExportReady() && rep.errorCount == 2
            && hasIssueCode(rep, QStringLiteral("OFFLINE_MEDIA"))
            && hasIssueCode(rep, QStringLiteral("INVALID_CLIP_TIMING"))) {
            qInfo() << "[wave74] G2 PASS: OFFLINE_MEDIA & INVALID_CLIP_TIMING flagged as Error";
            ++passed;
        } else {
            qWarning() << "[wave74] G2 fail: errorCount=" << rep.errorCount;
        }
    }

    // G3: Missing 3D LUT flagged as Warning (still exportReady=true)
    {
        Timeline tl;
        tl.addVideoTrack();
        ClipInfo c;
        c.filePath = QStringLiteral("solid://lut_clip");
        c.duration = 3.0; c.inPoint = 0.0; c.outPoint = 3.0;
        c.lutFilePath = tmpDir.path() + QStringLiteral("/nonexistent.cube");
        c.lutIntensity = 1.0;
        tl.videoTracks()[0]->setClips({c});

        const auto rep = health::auditProjectHealth(&tl, {}, {}, nullptr);
        if (rep.isExportReady() && rep.warningCount == 1 && hasIssueCode(rep, QStringLiteral("MISSING_LUT"))) {
            qInfo() << "[wave74] G3 PASS: MISSING_LUT flagged as Warning";
            ++passed;
        } else {
            qWarning() << "[wave74] G3 fail: warnings=" << rep.warningCount;
        }
    }

    // G4: Unresolved OFX & VST3 plugins flagged as Warning
    {
        extplugin::ExternalPluginProjectState ext;
        ext.ofxClipChains.insert(QStringLiteral("clip1"), {{QStringLiteral("MissingOFXPlugin"), {}, true}});
        ext.vst3TrackChains.insert(0, {{QStringLiteral("vst3.missing.id"), QStringLiteral("MissingVST"), {}, true}});
        // Disabled slot should NOT warn
        ext.ofxClipChains.insert(QStringLiteral("clip2"), {{QStringLiteral("DisabledMissingOFX"), {}, false}});

        const auto rep = health::auditProjectHealth(nullptr, {}, ext, nullptr);
        if (rep.warningCount == 2
            && hasIssueCode(rep, QStringLiteral("UNRESOLVED_OFX_PLUGIN"))
            && hasIssueCode(rep, QStringLiteral("UNRESOLVED_VST3_PLUGIN"))) {
            qInfo() << "[wave74] G4 PASS: UNRESOLVED_OFX_PLUGIN & UNRESOLVED_VST3_PLUGIN detected (disabled ignored)";
            ++passed;
        } else {
            qWarning() << "[wave74] G4 fail: warnings=" << rep.warningCount;
        }
    }

    // G5: 5.1ch surround hot LFE with downmix enabled flagged as Warning
    {
        surround::SurroundProjectState sp;
        sp.includeLfeInDownmix = true;
        surround::SurroundPanParams hot;
        hot.lfeSend = 0.95;
        sp.setTrackParams(0, hot);

        const auto rep = health::auditProjectHealth(nullptr, sp, {}, nullptr);
        if (rep.warningCount == 1 && hasIssueCode(rep, QStringLiteral("SURROUND_LFE_HOT"))) {
            qInfo() << "[wave74] G5 PASS: SURROUND_LFE_HOT warning detected";
            ++passed;
        } else {
            qWarning() << "[wave74] G5 fail: warnings=" << rep.warningCount;
        }
    }

    // G6: CinemaDNG clip with default Camera RAW flagged as Info recommendation
    {
        const QString dngFile = tmpDir.path() + QStringLiteral("/raw_clip.dng");
        { QFile f(dngFile); if (f.open(QIODevice::WriteOnly)) f.write("stub"); }

        Timeline tl;
        tl.addVideoTrack();
        ClipInfo c;
        c.filePath = dngFile;
        c.duration = 4.0; c.inPoint = 0.0; c.outPoint = 4.0;
        tl.videoTracks()[0]->setClips({c});

        const auto rep = health::auditProjectHealth(&tl, {}, {}, nullptr);
        if (rep.isExportReady() && rep.infoCount == 1 && hasIssueCode(rep, QStringLiteral("DNG_RAW_DEFAULT"))) {
            qInfo() << "[wave74] G6 PASS: DNG_RAW_DEFAULT info advisory emitted";
            ++passed;
        } else {
            qWarning() << "[wave74] G6 fail: infoCount=" << rep.infoCount << "errorCount=" << rep.errorCount;
        }
    }

    // G7: MCP tool audit_project_health registered (77 total) & returns valid JSON on live MainWindow
    {
        MainWindow win;
        mcp::McpToolRegistry registry;
        mcp::McpEditorTools tools(&win, &registry);
        tools.registerReadTools();
        tools.registerWriteTools();

        bool found = false;
        QString err;
        const QJsonObject res = registry.callTool(QStringLiteral("audit_project_health"), {}, &found, &err);
        if (registry.toolNames().size() == 77
            && found && err.isEmpty()
            && res.value(QStringLiteral("ok")).toBool()
            && res.value(QStringLiteral("exportReady")).toBool()
            && res.value(QStringLiteral("errorCount")).toInt(-1) == 0) {
            qInfo() << "[wave74] G7 PASS: MCP audit_project_health (77 tools, exportReady=true, 0 errors)";
            ++passed;
        } else {
            qWarning() << "[wave74] G7 fail: tools=" << registry.toolNames().size() << "err=" << err << res;
        }
    }

    // G8: HealthReport::toJson schema completeness
    {
        health::HealthReport rep;
        rep.videoClipCount = 3;
        rep.audioClipCount = 2;
        const QJsonObject j = rep.toJson();
        if (j.contains(QStringLiteral("exportReady"))
            && j.value(QStringLiteral("videoClipCount")).toInt() == 3
            && j.value(QStringLiteral("audioClipCount")).toInt() == 2
            && j.value(QStringLiteral("issues")).isArray()) {
            qInfo() << "[wave74] G8 PASS: HealthReport::toJson schema verified";
            ++passed;
        } else {
            qWarning() << "[wave74] G8 fail:" << j;
        }
    }

    qInfo() << "=== Wave 74 Summary:" << passed << "/ 8 gates PASS ===";
    return (passed == 8) ? 0 : 1;
}
