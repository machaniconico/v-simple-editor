// Wave 54: External OpenFX / VST3 Production Chain Integration Selftest (8 gates):
//   G1: ExternalPluginProjectState sparse JSON round-trip (OFX clips + VST3 tracks)
//   G2: ProjectFile .veditor persistence (omit when empty, full round-trip when populated)
//   G3: OpenFX clip chain -> SSOT tlrender::renderFrameAt (enabled vs disabled bypass)
//   G4: VST3 track chain -> processVst3TrackInterleaved DSP + cascade + bypass
//   G5: ExternalPluginHost::registerInProcessVst3Plugin auto-registers into ChainManager
//   G6: ExternalPluginHostDialog production chain assignment & clear UI
//   G7: Legacy .veditor load without "externalPlugins" key resets manager cleanly
//   G8: Global cleanup restores PluginRegistry & ExternalPluginChainManager to clean state

#include "../ExternalPluginChain.h"
#include "../ExternalPluginHost.h"
#include "../ExternalPluginHostDialog.h"
#include "../ProjectFile.h"
#include "../Timeline.h"
#include "../TimelineFrameRenderer.h"

#include <QColor>
#include <QImage>
#include <QLabel>
#include <QTemporaryDir>
#include <algorithm>
#include <cmath>
#include <iostream>
#include <vector>

namespace {

// Deterministic in-process OpenFX 1.4 plugin: adds params[0] (default 60) to R channel
extplugin::OfxStatus mockAddRedOfxEntry(const char *action, const void *,
                                        extplugin::OfxPropertySetHandle inArgs,
                                        extplugin::OfxPropertySetHandle)
{
    if (!action)
        return extplugin::kOfxStatFailed;
    if (std::string(action) == extplugin::kOfxImageEffectActionRender) {
        auto *rf = reinterpret_cast<extplugin::OfxRenderFrame *>(inArgs);
        if (!rf || !rf->srcRgba8 || !rf->dstRgba8)
            return extplugin::kOfxStatFailed;
        const int delta = (rf->params && rf->paramCount > 0) ? static_cast<int>(std::lround(rf->params[0])) : 60;
        for (int y = 0; y < rf->height; ++y) {
            const uint8_t *s = rf->srcRgba8 + y * rf->rowBytes;
            uint8_t *d = rf->dstRgba8 + y * rf->rowBytes;
            for (int x = 0; x < rf->width; ++x) {
                d[x * 4 + 0] = static_cast<uint8_t>(std::clamp(static_cast<int>(s[x * 4 + 0]) + delta, 0, 255));
                d[x * 4 + 1] = s[x * 4 + 1];
                d[x * 4 + 2] = s[x * 4 + 2];
                d[x * 4 + 3] = s[x * 4 + 3];
            }
        }
        return extplugin::kOfxStatOK;
    }
    return extplugin::kOfxStatOK;
}

extplugin::OfxPlugin g_wave54OfxPlugin = {
    extplugin::kOfxImageEffectPluginApi,
    1,
    "com.veditor.wave54.addred",
    1, 0,
    nullptr,
    mockAddRedOfxEntry
};

// Deterministic in-process VST3 plugin: multiplies stereo samples by params[0] (default 0.5)
int mockGainVst3Process(extplugin::Vst3AudioProcessBlock *blk)
{
    if (!blk || !blk->left || !blk->right || blk->numFrames <= 0)
        return 1;
    const float gain = (blk->params && blk->paramCount > 0) ? static_cast<float>(blk->params[0]) : 0.5f;
    for (int i = 0; i < blk->numFrames; ++i) {
        blk->left[i]  *= gain;
        blk->right[i] *= gain;
    }
    return 0;
}

extplugin::Vst3PluginDescriptor g_wave54Vst3Desc = {
    "com.veditor.wave54.vst3gain",
    "Wave54Vst3Gain",
    "VEditorTest",
    1,
    mockGainVst3Process
};

} // namespace

int runWave54ExternalPluginChainsSelftest()
{
    int passed = 0;
    int failed = 0;
    auto gate = [&](const char *id, bool ok, const QString &detail = {}) {
        if (ok) {
            ++passed;
            std::cout << "[PASS] " << id;
        } else {
            ++failed;
            std::cout << "[FAIL] " << id;
        }
        if (!detail.isEmpty())
            std::cout << " : " << detail.toStdString();
        std::cout << "\n";
    };

    const int initialRegistryCount = PluginRegistry::instance().count();
    auto &mgr = extplugin::ExternalPluginChainManager::instance();
    mgr.clear();

    // ── G1: ExternalPluginProjectState sparse JSON round-trip ────────────────
    {
        extplugin::ExternalPluginProjectState def;
        const bool defEmpty = def.isDefault() && def.toJson().isEmpty();

        extplugin::ExternalPluginProjectState st;
        st.ofxClipChains[QStringLiteral("clip_a.mp4")].append({QStringLiteral("Wave54AddRed"), {45.0}, true});
        st.vst3TrackChains[0].append({QStringLiteral("com.veditor.wave54.vst3gain"), QStringLiteral("Wave54Vst3Gain"), {0.5}, true});
        st.vst3TrackChains[2].append({QStringLiteral("com.veditor.wave54.vst3gain"), QStringLiteral("Wave54Vst3Gain"), {0.25}, false});

        const auto restored = extplugin::ExternalPluginProjectState::fromJson(st.toJson());
        gate("G1_ExternalPluginStateJson", defEmpty && (restored == st),
             QStringLiteral("defEmpty=%1 eq=%2").arg(defEmpty).arg(restored == st));
    }

    // ── G2: ProjectFile .veditor persistence (sparse & isolated) ─────────────
    {
        mgr.clear();
        ProjectData defProj;
        const QString defJson = ProjectFile::toJsonString(defProj);
        const bool omitDefault = !defJson.contains(QStringLiteral("\"externalPlugins\""));

        extplugin::ExternalPluginProjectState savedState;
        savedState.ofxClipChains[QStringLiteral("clip_b.mp4")].append({QStringLiteral("Wave54AddRed"), {50.0}, true});
        savedState.vst3TrackChains[1].append({QStringLiteral("com.veditor.wave54.vst3gain"), QStringLiteral("Wave54Vst3Gain"), {0.75}, true});

        ProjectData withPlugins;
        withPlugins.externalPlugins = savedState;
        withPlugins.hasExternalPlugins = true;
        const QString json = ProjectFile::toJsonString(withPlugins);

        // Seed a distinct live singleton state to prove fromJsonString does NOT clobber it
        mgr.addOfxSlot(QStringLiteral("live_only.mp4"), {QStringLiteral("Wave54AddRed"), {12.0}, true});
        const auto liveSentinel = mgr.state();

        ProjectData loaded;
        const bool parsed = ProjectFile::fromJsonString(json, loaded);
        const bool ok = omitDefault && parsed && json.contains(QStringLiteral("\"externalPlugins\""))
                     && loaded.hasExternalPlugins
                     && (loaded.externalPlugins == savedState)
                     && (mgr.state() == liveSentinel);
        mgr.clear();
        gate("G2_ProjectFileExternalPluginsJson", ok,
             QStringLiteral("omit=%1 parsed=%2 eq=%3 unclobbered=%4")
                 .arg(omitDefault).arg(parsed)
                 .arg(loaded.externalPlugins == savedState)
                 .arg(mgr.state() == liveSentinel));
    }

    // ── G3: OpenFX clip chain -> SSOT tlrender::renderFrameAt ────────────────
    {
        mgr.clear();
        extplugin::ExternalPluginHost host;
        auto ofx = host.registerInProcessOfxPlugin(&g_wave54OfxPlugin, QStringLiteral("Wave54AddRed"), {}, true);

        const QSize canvas(32, 32);
        const QString clipKey = QStringLiteral("wave54_ofx_solid_clip");
        Shape s;
        s.type = ShapeType::Rectangle;
        s.position = QPointF(canvas.width() * 0.5, canvas.height() * 0.5);
        s.properties.size = QSizeF(canvas.width(), canvas.height());
        s.fill.enabled = true;
        s.fill.color = QColor(80, 100, 120, 255);
        s.stroke.enabled = false;

        Timeline tl;
        tl.setProjectOutputConfig(canvas.width(), canvas.height(), true, 30.0);
        ClipInfo clip;
        clip.filePath = clipKey;
        clip.inPoint = 0.0;
        clip.outPoint = 2.0;
        clip.duration = 2.0;
        clip.speed = 1.0;
        clip.shapes.append(s);
        tl.videoTracks().first()->addClip(clip);

        // Baseline (no OFX slot)
        const QImage base = tlrender::renderFrameAt(&tl, 500000, canvas);
        const QColor basePx = base.isNull() ? QColor() : base.pixelColor(16, 16);

        // Active OFX slot (+60 red)
        mgr.addOfxSlot(clipKey, {QStringLiteral("Wave54AddRed"), {60.0}, true});
        const QImage fx = tlrender::renderFrameAt(&tl, 500000, canvas);
        const QColor fxPx = fx.isNull() ? QColor() : fx.pixelColor(16, 16);

        // Disabled OFX slot -> strict bypass
        mgr.clearOfxSlots(clipKey);
        mgr.addOfxSlot(clipKey, {QStringLiteral("Wave54AddRed"), {60.0}, false});
        const QImage bypass = tlrender::renderFrameAt(&tl, 500000, canvas);
        const QColor bypassPx = bypass.isNull() ? QColor() : bypass.pixelColor(16, 16);

        const bool ok = (ofx != nullptr)
                     && !base.isNull() && !fx.isNull() && !bypass.isNull()
                     && (basePx.red() == 80)
                     && (fxPx.red() == 140) && (fxPx.green() == 100) && (fxPx.blue() == 120)
                     && (bypassPx == basePx);
        gate("G3_OfxSsotRenderAndBypass", ok,
             QStringLiteral("baseR=%1 fxR=%2 bypassR=%3").arg(basePx.red()).arg(fxPx.red()).arg(bypassPx.red()));
    }

    // ── G4 & G5: VST3 auto-registration + interleaved DSP cascade & bypass ───
    {
        mgr.clear();
        extplugin::ExternalPluginHost host;
        auto vst = host.registerInProcessVst3Plugin(&g_wave54Vst3Desc);
        const bool autoReg = (vst != nullptr)
                          && (mgr.findVst3ById(QStringLiteral("com.veditor.wave54.vst3gain")) != nullptr);
        gate("G5_Vst3AutoRegisterInChainManager", autoReg,
             QStringLiteral("valid=%1 found=%2").arg(vst != nullptr).arg(autoReg));

        // Cascade two VST3 slots on track 0: 0.5 * 0.5 = 0.25
        mgr.addVst3Slot(0, {vst->id(), vst->name(), {0.5}, true});
        mgr.addVst3Slot(0, {vst->id(), vst->name(), {0.5}, true});
        std::vector<float> buf = {0.8f, -0.4f, 0.4f, -0.8f};
        const bool procOk = mgr.processVst3TrackInterleaved(0, buf.data(), 2, 48000);
        const bool dspMatch = procOk
                           && std::abs(buf[0] - 0.2f) < 1e-5f
                           && std::abs(buf[1] - (-0.1f)) < 1e-5f;

        // Track 1 has no slots -> strict no-op
        std::vector<float> bufBypass = {0.6f, -0.6f};
        const bool noOp = !mgr.processVst3TrackInterleaved(1, bufBypass.data(), 1, 48000)
                       && (bufBypass[0] == 0.6f) && (bufBypass[1] == -0.6f);

        gate("G4_Vst3TrackCascadeAndBypass", dspMatch && noOp,
             QStringLiteral("dsp=%1 L=%2 R=%3 noOp=%4").arg(dspMatch).arg(buf[0]).arg(buf[1]).arg(noOp));
    }

    // ── G6: ExternalPluginHostDialog chain assignment & clear UI ─────────────
    {
        mgr.clear();
        extplugin::ExternalPluginHost host;
        ExternalPluginHostDialog dlg(&host);
        const bool a1 = dlg.assignOfxToClip(QStringLiteral("scene01.mov"), QStringLiteral("Wave54AddRed"), {25.0});
        const bool a2 = dlg.assignVst3ToTrack(0, QStringLiteral("com.veditor.wave54.vst3gain"), QStringLiteral("Wave54Vst3Gain"), {0.5});
        const int countBefore = dlg.activeChainCount();
        auto *lbl = dlg.findChild<QLabel *>(QStringLiteral("extplugin_chain_status"));
        const bool lblOk = lbl && lbl->text().contains(QStringLiteral("1")) ;

        mgr.setState(extplugin::ExternalPluginProjectState{});
        dlg.refreshUi();
        const int countAfter = dlg.activeChainCount();

        gate("G6_DialogChainAssignAndClear", a1 && a2 && countBefore == 2 && lblOk && countAfter == 0,
             QStringLiteral("before=%1 after=%2 lblOk=%3").arg(countBefore).arg(countAfter).arg(lblOk));
    }

    // ── G7: Legacy .veditor load without externalPlugins resets ProjectData cleanly without clobbering singleton ──
    {
        mgr.clear();
        mgr.addVst3Slot(0, {QStringLiteral("com.veditor.wave54.vst3gain"), QStringLiteral("Wave54Vst3Gain"), {0.5}, true});
        const auto liveBefore = mgr.state();
        ProjectData legacy;
        legacy.externalPlugins = liveBefore;
        const QString legacyJson = QStringLiteral("{\"version\":1,\"config\":{\"width\":1920,\"height\":1080,\"fps\":30}}");
        const bool parsed = ProjectFile::fromJsonString(legacyJson, legacy);
        const bool ok = parsed
                     && legacy.hasExternalPlugins
                     && legacy.externalPlugins.isDefault()
                     && (mgr.state() == liveBefore);
        mgr.clear();
        gate("G7_LegacyProjectResetClean", ok,
             QStringLiteral("hasExt=%1 isDefault=%2 unclobbered=%3")
                 .arg(legacy.hasExternalPlugins)
                 .arg(legacy.externalPlugins.isDefault())
                 .arg(mgr.state() == liveBefore));
    }

    // ── G8: Global cleanup ───────────────────────────────────────────────────
    {
        extplugin::ExternalPluginHost host;
        host.unregisterOfxPlugin(QStringLiteral("Wave54AddRed"));
        mgr.clear();
        const bool clean = (PluginRegistry::instance().count() == initialRegistryCount)
                        && mgr.state().isDefault();
        gate("G8_GlobalCleanup", clean,
             QStringLiteral("reg=%1/%2").arg(PluginRegistry::instance().count()).arg(initialRegistryCount));
    }

    std::cout << "wave54-external-plugin-chains summary: " << passed << " PASS, " << failed << " FAIL, 0 SKIP\n";
    return failed == 0 ? 0 : 1;
}
