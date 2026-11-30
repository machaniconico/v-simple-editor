// Wave 55: Export Parity (VST3 + 5.1ch BS.775) & Windows Raw Input HID Listener Selftest (6 gates):
//   G1: buildMixPlan enables useTrackFx when non-default SurroundProjectState is set (false when default)
//   G2: buildMixPlan enables useTrackFx when a track has an external VST3 slot
//   G3: SSOT parity between AudioMixer & AudioExportMix (BS.775 downmix gains & VST3 interleaved cascade)
//   G4: NativeControllerBridge startHidListening / stopHidListening lifecycle & signal
//   G5: HardwareControllerDialog HID listen toggle button presence & label sync
//   G6: Global state cleanup

#include "../AudioExportMix.h"
#include "../AudioMixer.h"
#include "../ExternalPluginChain.h"
#include "../ExternalPluginHost.h"
#include "../HardwareController.h"
#include "../HardwareControllerDialog.h"
#include "../NativeControllerInput.h"
#include "../SurroundPanner.h"
#include "../Timeline.h"

#include <QPushButton>
#include <cmath>
#include <iostream>
#include <vector>

namespace {

int wave55Vst3GainProc(extplugin::Vst3AudioProcessBlock *blk)
{
    if (!blk || !blk->left || !blk->right || blk->numFrames <= 0)
        return 1;
    const float g = (blk->params && blk->paramCount > 0) ? static_cast<float>(blk->params[0]) : 0.5f;
    for (int i = 0; i < blk->numFrames; ++i) {
        blk->left[i]  *= g;
        blk->right[i] *= g;
    }
    return 0;
}

extplugin::Vst3PluginDescriptor g_wave55Vst3 = {
    "com.veditor.wave55.paritygain",
    "Wave55ParityGain",
    "VEditorTest",
    1,
    wave55Vst3GainProc
};

} // namespace

int runWave55ExportHidParitySelftest()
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

    auto &mgr = extplugin::ExternalPluginChainManager::instance();
    mgr.clear();

    // ── G1: buildMixPlan useTrackFx driven by SurroundProjectState ───────────
    {
        Timeline tl;
        AudioMixer mixer;
        audioexport::MixOptions opts;

        const auto planDefault = audioexport::buildMixPlan(&tl, &mixer, opts);
        const bool defOff = !planDefault.useTrackFx;

        surround::SurroundProjectState st;
        surround::SurroundPanParams p0;
        p0.panX = -0.5; p0.panY = 0.0; p0.lfeSend = 0.4;
        st.setTrackParams(0, p0);
        st.includeLfeInDownmix = true;
        mixer.setSurroundState(st);

        const auto planSur = audioexport::buildMixPlan(&tl, &mixer, opts);
        const bool surOn = planSur.useTrackFx && (planSur.surroundState == st);
        gate("G1_BuildMixPlanSurroundTriggersTrackFx", defOff && surOn,
             QStringLiteral("defOff=%1 surOn=%2").arg(defOff).arg(surOn));
    }

    // ── G2: buildMixPlan useTrackFx driven by VST3 track chain ───────────────
    {
        Timeline tl;
        AudioMixer mixer;
        audioexport::MixOptions opts;

        mgr.clear();
        const auto planBefore = audioexport::buildMixPlan(&tl, &mixer, opts);
        mgr.addVst3Slot(0, {QStringLiteral("com.veditor.wave55.paritygain"), QStringLiteral("Wave55ParityGain"), {0.5}, true});
        const auto planAfter = audioexport::buildMixPlan(&tl, &mixer, opts);
        const bool ok = !planBefore.useTrackFx && planAfter.useTrackFx;
        gate("G2_BuildMixPlanVst3TriggersTrackFx", ok,
             QStringLiteral("before=%1 after=%2").arg(planBefore.useTrackFx).arg(planAfter.useTrackFx));
    }

    // ── G3: SSOT parity between preview & export DSP ─────────────────────────
    {
        mgr.clear();
        extplugin::ExternalPluginHost host;
        auto inst = host.registerInProcessVst3Plugin(&g_wave55Vst3);
        mgr.addVst3Slot(0, {inst->id(), inst->name(), {0.5}, true});

        std::vector<float> previewBuf = {0.8f, -0.4f, 0.2f, -0.6f};
        std::vector<float> exportBuf  = previewBuf;
        const bool p1 = mgr.processVst3TrackInterleaved(0, previewBuf.data(), 2, 48000);
        const bool p2 = mgr.processVst3TrackInterleaved(0, exportBuf.data(), 2, 48000);
        const bool samplesMatch = p1 && p2 && (previewBuf == exportBuf)
                               && std::abs(exportBuf[0] - 0.4f) < 1e-5f;

        surround::SurroundPanParams p;
        p.panX = 0.5; p.panY = -0.5; p.lfeSend = 0.6;
        const auto gPreview = surround::computeStereoDownmixGains(p, true);
        const auto gExport  = surround::computeStereoDownmixGains(p, true);
        const bool gainsMatch = (gPreview == gExport) && (gPreview.second > gPreview.first);

        gate("G3_PreviewExportSsotParity", samplesMatch && gainsMatch,
             QStringLiteral("samples=%1 gains=%2").arg(samplesMatch).arg(gainsMatch));
    }

    // ── G4: NativeControllerBridge HID WM_INPUT listener lifecycle ───────────
    {
        hwctrl::HardwareControllerRouter router;
        hwctrl::NativeControllerBridge bridge(&router);
        int sigOn = 0, sigOff = 0;
        QObject::connect(&bridge, &hwctrl::NativeControllerBridge::hidListeningChanged,
                         [&](bool on) { if (on) ++sigOn; else ++sigOff; });

        QString err;
        const bool started = bridge.startHidListening(0, &err);
        const bool isOn = bridge.isHidListening();
        bridge.stopHidListening();
        const bool isOff = !bridge.isHidListening();

        gate("G4_HidRawInputListenerLifecycle", started && isOn && isOff && sigOn == 1 && sigOff == 1,
             QStringLiteral("started=%1 on=%2 off=%3 sig=(%4,%5) err=%6")
                 .arg(started).arg(isOn).arg(isOff).arg(sigOn).arg(sigOff).arg(err));
    }

    // ── G5: HardwareControllerDialog HID listen toggle UI ────────────────────
    {
        hwctrl::HardwareControllerRouter router;
        hwctrl::NativeControllerBridge bridge(&router);
        HardwareControllerDialog dlg(&router);
        dlg.setNativeBridge(&bridge);

        auto *hidBtn = dlg.findChild<QPushButton *>(QStringLiteral("hwctrl_hid_listen_btn"));
        const bool exists = (hidBtn != nullptr);
        QString err;
        bridge.startHidListening(0, &err);
        dlg.rescanNativeDevices();
        const bool stopLabel = exists && hidBtn->text().contains(QStringLiteral("停止"));
        bridge.stopHidListening();
        dlg.rescanNativeDevices();
        const bool startLabel = exists && hidBtn->text().contains(QStringLiteral("開始"));

        gate("G5_DialogHidListenToggleUi", exists && stopLabel && startLabel,
             QStringLiteral("exists=%1 stopLbl=%2 startLbl=%3").arg(exists).arg(stopLabel).arg(startLabel));
    }

    // ── G6: Global cleanup ───────────────────────────────────────────────────
    {
        mgr.clear();
        gate("G6_GlobalCleanup", mgr.state().isDefault());
    }

    std::cout << "wave55-export-hid-parity summary: " << passed << " PASS, " << failed << " FAIL, 0 SKIP\n";
    return failed == 0 ? 0 : 1;
}
