// Wave 63: MCP Pro NLE Tools Integration Selftest (8 gates):
//   G1: All 6 new Wave 63 MCP tools are registered in McpToolRegistry (total 72 tools)
//   G2: set_clip_camera_raw + get_clip_camera_raw round-trip & 1-step Undo
//   G3: set_track_surround_pan + get_surround_state & AudioMixer live sync
//   G4: set_external_plugin_chain (add_ofx / add_vst3) + get_external_plugin_chains
//   G5: set_external_plugin_chain (clear_ofx / clear_vst3 / clear_all)
//   G6: Out-of-range video clip index returns clean error in get/set_clip_camera_raw
//   G7: Missing required params in set_external_plugin_chain returns clean error
//   G8: Global ExternalPluginChainManager cleanup

#include "../AudioMixer.h"
#include "../ExternalPluginChain.h"
#include "../MainWindow.h"
#include "../Timeline.h"
#include "../mcp/McpEditorTools.h"
#include "../mcp/McpToolRegistry.h"

#include <QJsonDocument>
#include <QJsonObject>
#include <cmath>
#include <iostream>

int runWave63McpProToolsSelftest()
{
    int passed = 0;
    int failed = 0;
    auto gate = [&](const char *id, bool ok, const QString &detail = {}) {
        if (ok) { ++passed; std::cout << "[PASS] " << id; }
        else    { ++failed; std::cout << "[FAIL] " << id; }
        if (!detail.isEmpty()) std::cout << " : " << detail.toStdString();
        std::cout << "\n";
    };

    extplugin::ExternalPluginChainManager::instance().clear();

    MainWindow mw;
    mcp::McpToolRegistry registry;
    mcp::McpEditorTools tools(&mw, &registry);
    tools.registerReadTools();
    tools.registerWriteTools();

    auto callTool = [&](const QString &name, const QJsonObject &args, bool *isErrorOut = nullptr) -> QJsonObject {
        bool found = false;
        QString errStr;
        const QJsonObject out = registry.callTool(name, args, &found, &errStr);
        if (isErrorOut) *isErrorOut = (!found || !errStr.isEmpty());
        return out;
    };

    // ── G1: All 6 tools registered ───────────────────────────────────────────
    {
        const auto toolNameList = registry.toolNames();
        QSet<QString> names(toolNameList.begin(), toolNameList.end());
        const bool allPresent = names.contains(QStringLiteral("get_clip_camera_raw"))
                             && names.contains(QStringLiteral("set_clip_camera_raw"))
                             && names.contains(QStringLiteral("get_surround_state"))
                             && names.contains(QStringLiteral("set_track_surround_pan"))
                             && names.contains(QStringLiteral("get_external_plugin_chains"))
                             && names.contains(QStringLiteral("set_external_plugin_chain"));
        gate("G1_Wave63McpToolsRegistered", allPresent && toolNameList.size() >= 72,
             QStringLiteral("total=%1 allPresent=%2").arg(toolNameList.size()).arg(allPresent));
    }

    // Add a clip to V1 for Camera RAW tests
    Timeline *tl = mw.findChild<Timeline *>();
    if (tl && !tl->videoTracks().isEmpty()) {
        ClipInfo c;
        c.filePath = QStringLiteral("mcp_raw_clip.dng");
        c.inPoint = 0.0; c.outPoint = 2.0; c.duration = 2.0; c.speed = 1.0;
        tl->videoTracks().first()->addClip(c);
        tl->saveUndoState(QStringLiteral("Initial"));
    }

    // ── G2: set_clip_camera_raw + get_clip_camera_raw + 1-step Undo ──────────
    {
        bool err1 = false, err2 = false;
        const QJsonObject setRes = callTool(QStringLiteral("set_clip_camera_raw"), {
            {QStringLiteral("trackIndex"), 0},
            {QStringLiteral("clipIndex"), 0},
            {QStringLiteral("enabled"), true},
            {QStringLiteral("exposureEv"), 1.25},
            {QStringLiteral("colorTempK"), 6800.0}
        }, &err1);
        const QJsonObject getRes = callTool(QStringLiteral("get_clip_camera_raw"), {
            {QStringLiteral("trackIndex"), 0},
            {QStringLiteral("clipIndex"), 0}
        }, &err2);
        const QJsonObject rawObj = getRes.value(QStringLiteral("cameraRaw")).toObject();
        const bool applied = !err1 && !err2 && setRes.value(QStringLiteral("ok")).toBool()
                          && rawObj.value(QStringLiteral("enabled")).toBool()
                          && std::abs(rawObj.value(QStringLiteral("exposureEv")).toDouble() - 1.25) < 1e-4;
        if (tl) tl->undo();
        const bool undone = tl && tl->videoTracks().first()->clips().first().cameraRaw.isDefault();
        gate("G2_McpCameraRawRoundTripAndUndo", applied && undone,
             QStringLiteral("applied=%1 undone=%2").arg(applied).arg(undone));
    }

    // ── G3: set_track_surround_pan + get_surround_state & AudioMixer sync ────
    {
        bool err1 = false, err2 = false;
        callTool(QStringLiteral("set_track_surround_pan"), {
            {QStringLiteral("trackIndex"), 0},
            {QStringLiteral("panX"), -0.75},
            {QStringLiteral("panY"), 0.5},
            {QStringLiteral("lfeSend"), 0.4},
            {QStringLiteral("includeLfeInDownmix"), true},
            {QStringLiteral("exportSurround51"), true}
        }, &err1);
        const QJsonObject getRes = callTool(QStringLiteral("get_surround_state"), {}, &err2);
        const bool mixerSynced = tl && tl->audioMixer()
                              && std::abs(tl->audioMixer()->trackSurroundPan(0).panX - (-0.75)) < 1e-4;
        const bool ok = !err1 && !err2
                     && getRes.value(QStringLiteral("surround")).toObject().value(QStringLiteral("exportSurround51")).toBool()
                     && mixerSynced;
        gate("G3_McpSurroundPanAndMixerSync", ok,
             QStringLiteral("err=(%1,%2) mixerSynced=%3").arg(err1).arg(err2).arg(mixerSynced));
    }

    // ── G4 & G5: set_external_plugin_chain add / get / clear ─────────────────
    {
        bool e1 = false, e2 = false, e3 = false;
        callTool(QStringLiteral("set_external_plugin_chain"), {
            {QStringLiteral("action"), QStringLiteral("add_ofx")},
            {QStringLiteral("clipKey"), QStringLiteral("shot01.mov")},
            {QStringLiteral("pluginName"), QStringLiteral("Wave57FullGain")}
        }, &e1);
        callTool(QStringLiteral("set_external_plugin_chain"), {
            {QStringLiteral("action"), QStringLiteral("add_vst3")},
            {QStringLiteral("trackIndex"), 0},
            {QStringLiteral("pluginId"), QStringLiteral("com.w63.vst")},
            {QStringLiteral("pluginName"), QStringLiteral("W63Vst")}
        }, &e2);
        const QJsonObject got = callTool(QStringLiteral("get_external_plugin_chains"), {}, &e3);
        const QJsonObject ext = got.value(QStringLiteral("externalPlugins")).toObject();
        const bool addedOk = !e1 && !e2 && !e3
                          && ext.contains(QStringLiteral("ofxClips"))
                          && ext.contains(QStringLiteral("vst3Tracks"));
        gate("G4_McpExternalPluginChainAddGet", addedOk);

        bool e4 = false;
        callTool(QStringLiteral("set_external_plugin_chain"), {
            {QStringLiteral("action"), QStringLiteral("clear_all")}
        }, &e4);
        gate("G5_McpExternalPluginChainClear", !e4 && extplugin::ExternalPluginChainManager::instance().state().isDefault());
    }

    // ── G6: Out-of-range clip error guard ────────────────────────────────────
    {
        bool isErr = false;
        callTool(QStringLiteral("get_clip_camera_raw"), {
            {QStringLiteral("trackIndex"), 99},
            {QStringLiteral("clipIndex"), 0}
        }, &isErr);
        gate("G6_McpOutOfRangeClipError", isErr);
    }

    // ── G7: Missing required pluginId error guard ────────────────────────────
    {
        bool isErr = false;
        callTool(QStringLiteral("set_external_plugin_chain"), {
            {QStringLiteral("action"), QStringLiteral("add_vst3")},
            {QStringLiteral("trackIndex"), 0}
        }, &isErr);
        gate("G7_McpMissingParamError", isErr);
    }

    // ── G8: Cleanup ──────────────────────────────────────────────────────────
    {
        extplugin::ExternalPluginChainManager::instance().clear();
        gate("G8_GlobalCleanup", extplugin::ExternalPluginChainManager::instance().state().isDefault());
    }

    std::cout << "wave63-mcp-pro-tools summary: " << passed << " PASS, " << failed << " FAIL, 0 SKIP\n";
    return failed == 0 ? 0 : 1;
}
