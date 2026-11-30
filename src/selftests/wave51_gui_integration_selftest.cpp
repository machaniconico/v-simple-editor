// Wave 51 GUI Integration Selftest (8 gates):
//   G1: MainWindow menu actions for Camera RAW, 5.1ch Surround, HardwareController, ExternalPluginHost
//   G2: CameraRawPanel UI round-trip + MainWindow 1-step Undo apply & undo restore
//   G3: SurroundPannerDialog UI round-trip + VBAP constant-power gain meter sync + reset
//   G4: SurroundPannerDialog 5.1ch WAVE_FORMAT_EXTENSIBLE WAV export
//   G5: HardwareControllerDialog preset switching & bindings table sync
//   G6: HardwareControllerDialog MIDI Learn + test event dispatch into MainWindow router
//   G7: ExternalPluginHostDialog bad-binary scan -> table & blacklist UI sync -> clear
//   G8: ExternalPluginHostDialog blacklist JSON save & reload round-trip

#include "../MainWindow.h"
#include "../CameraRawPanel.h"
#include "../SurroundPannerDialog.h"
#include "../HardwareControllerDialog.h"
#include "../ExternalPluginHostDialog.h"
#include "../Timeline.h"

#include <QAction>
#include <QDir>
#include <QFile>
#include <QLabel>
#include <QPushButton>
#include <QTemporaryDir>
#include <cmath>
#include <iostream>

int runWave51GuiIntegrationSelftest()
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

    MainWindow mw;

    // ── G1: MainWindow menu actions present ──────────────────────────────────
    {
        auto *aRaw  = mw.findChild<QAction *>(QStringLiteral("action_camera_raw_develop"));
        auto *aSur  = mw.findChild<QAction *>(QStringLiteral("action_surround_panner"));
        auto *aHw   = mw.findChild<QAction *>(QStringLiteral("action_hardware_controller"));
        auto *aPlug = mw.findChild<QAction *>(QStringLiteral("action_external_plugin_host"));
        const bool ok = (aRaw != nullptr) && (aSur != nullptr) && (aHw != nullptr) && (aPlug != nullptr)
                     && !aRaw->text().isEmpty() && !aSur->text().isEmpty()
                     && !aHw->text().isEmpty() && !aPlug->text().isEmpty();
        gate("G1_MainWindowMenuActions", ok,
             QStringLiteral("raw=%1 sur=%2 hw=%3 plug=%4")
                 .arg(aRaw != nullptr).arg(aSur != nullptr)
                 .arg(aHw != nullptr).arg(aPlug != nullptr));
    }

    // ── G2: CameraRawPanel UI round-trip + MainWindow 1-step Undo ────────────
    {
        CameraRawPanel panel(&mw);
        int signalCount = 0;
        QObject::connect(&panel, &CameraRawPanel::paramsChanged,
                         [&](const cameraraw::CameraRawParams &) { ++signalCount; });

        cameraraw::CameraRawParams p;
        p.enabled = true;
        p.exposureEv = 1.5;
        p.iso = 1600;
        p.colorTempK = 6500.0;
        p.tint = 12.0;
        p.highlightRecovery = 0.5;
        p.shadowLift = 0.25;
        p.contrast = 0.2;
        p.saturation = 1.2;
        p.decodeGamma = cameraraw::RawGammaSpace::LogC3;
        p.colorSpace = cameraraw::RawColorSpace::ACEScg;

        panel.setParams(p);
        const bool uiMatch = (panel.params() == p);

        auto *resetBtn = panel.findChild<QPushButton *>();
        // Click reset via QDialog children or direct setParams check
        Q_UNUSED(resetBtn);

        Timeline *tl = mw.findChild<Timeline *>();
        bool undoOk = false;
        if (tl && !tl->videoTracks().isEmpty()) {
            ClipInfo clip;
            clip.filePath = QStringLiteral("dummy_raw.dng");
            clip.inPoint = 0.0;
            clip.outPoint = 2.0;
            clip.duration = 2.0;
            tl->videoTracks().first()->addClip(clip);
            tl->videoTracks().first()->setSelectedClip(0);
            tl->saveUndoState(QStringLiteral("Initial"));

            const bool applied = mw.applyCameraRawParamsToSelectedClip(p);
            const bool afterApply = applied
                && !tl->videoTracks().first()->clips().isEmpty()
                && (tl->videoTracks().first()->clips().first().cameraRaw == p);
            tl->undo();
            const bool afterUndo = !tl->videoTracks().first()->clips().isEmpty()
                && tl->videoTracks().first()->clips().first().cameraRaw.isDefault();
            undoOk = afterApply && afterUndo;
        }
        gate("G2_CameraRawPanelAndUndo", uiMatch && undoOk,
             QStringLiteral("uiMatch=%1 undoOk=%2 signals=%3")
                 .arg(uiMatch).arg(undoOk).arg(signalCount));
    }

    // ── G3: SurroundPannerDialog UI round-trip + VBAP power display ──────────
    {
        SurroundPannerDialog dlg(&mw);
        surround::SurroundPanParams p;
        p.panX = -0.6;
        p.panY = 0.4;
        p.centerWeight = 0.3;
        p.lfeSend = 0.5;
        p.divergence = 0.2;
        dlg.setParams(p);
        dlg.setIncludeLfeInDownmix(true);

        const bool roundTrip = (dlg.params() == p) && dlg.includeLfeInDownmix();
        auto *powerLbl = dlg.findChild<QLabel *>(QStringLiteral("surround_power_label"));
        const bool powerTextOk = powerLbl && powerLbl->text().contains(QStringLiteral("1.000"));

        auto *resetBtn = dlg.findChild<QPushButton *>(QStringLiteral("surround_reset_btn"));
        if (resetBtn)
            resetBtn->click();
        const bool resetOk = dlg.params().isDefault();

        gate("G3_SurroundPannerDialogUi", roundTrip && powerTextOk && resetOk,
             QStringLiteral("roundTrip=%1 powerTextOk=%2 resetOk=%3")
                 .arg(roundTrip).arg(powerTextOk).arg(resetOk));
    }

    // ── G4: SurroundPannerDialog 5.1ch WAV export ────────────────────────────
    {
        QTemporaryDir tmp;
        const QString wavPath = tmp.filePath(QStringLiteral("gui_51_test.wav"));
        SurroundPannerDialog dlg(&mw);
        surround::SurroundPanParams p;
        p.panX = 0.5;
        p.panY = -0.5;
        p.lfeSend = 0.4;
        dlg.setParams(p);

        QString err;
        const bool exported = dlg.exportTestWav51(wavPath, &err);
        QFile f(wavPath);
        const bool opened = exported && f.open(QIODevice::ReadOnly);
        const QByteArray hdr = opened ? f.read(68) : QByteArray();
        const bool riffOk = hdr.size() >= 68
                         && hdr.mid(0, 4) == "RIFF"
                         && hdr.mid(8, 4) == "WAVE"
                         && f.size() > 68;
        gate("G4_SurroundPannerWavExport", riffOk,
             QStringLiteral("exported=%1 size=%2 err=%3").arg(exported).arg(f.size()).arg(err));
    }

    // ── G5: HardwareControllerDialog preset switch & table sync ──────────────
    {
        auto *router = mw.hardwareControllerRouter();
        HardwareControllerDialog dlg(router, &mw);
        dlg.applyPreset(QStringLiteral("speed_editor"));
        const int speedRows = dlg.bindingRowCount();
        dlg.applyPreset(QStringLiteral("tangent_ripple"));
        const int rippleRows = dlg.bindingRowCount();
        dlg.applyPreset(QStringLiteral("generic_midi"));
        const int midiRows = dlg.bindingRowCount();

        const bool ok = (speedRows >= 5) && (rippleRows >= 3) && (midiRows >= 3)
                     && (router->profile().bindings.size() == midiRows);
        gate("G5_HardwareControllerPresets", ok,
             QStringLiteral("speed=%1 ripple=%2 midi=%3").arg(speedRows).arg(rippleRows).arg(midiRows));
    }

    // ── G6: HardwareControllerDialog MIDI Learn + dispatch into router ───────
    {
        auto *router = mw.hardwareControllerRouter();
        router->clearHistory();
        bool customFired = false;
        router->registerHandler(QStringLiteral("wave51.custom_action"),
                                [&](const QString &, double v) { customFired = (v > 0.5); });

        HardwareControllerDialog dlg(router, &mw);
        dlg.startMidiLearnForAction(QStringLiteral("wave51.custom_action"));
        const bool learningOn = dlg.isLearning();

        hwctrl::ControllerEvent ev;
        ev.protocol = hwctrl::ControllerProtocol::MidiCC;
        ev.channel = 2;
        ev.code = 99;
        ev.value = 0.8;
        const bool learned = dlg.injectEvent(ev);
        const bool learningOff = !dlg.isLearning();

        const bool dispatched = dlg.injectEvent(ev);
        const bool ok = learningOn && learned && learningOff && dispatched && customFired
                     && !router->history().isEmpty()
                     && router->history().last().actionId == QLatin1String("wave51.custom_action");
        gate("G6_HardwareControllerMidiLearn", ok,
             QStringLiteral("on=%1 learned=%2 off=%3 fired=%4 hist=%5")
                 .arg(learningOn).arg(learned).arg(learningOff).arg(customFired).arg(router->history().size()));
    }

    // ── G7: ExternalPluginHostDialog scan bad binaries -> UI & blacklist ─────
    {
        QTemporaryDir tmp;
        QFile badOfx(tmp.filePath(QStringLiteral("corrupt_test.ofx")));
        if (badOfx.open(QIODevice::WriteOnly)) {
            badOfx.write("not a valid binary");
            badOfx.close();
        }

        QFile badVst(tmp.filePath(QStringLiteral("corrupt_test.vst3")));
        if (badVst.open(QIODevice::WriteOnly)) {
            badVst.write("not a valid vst3");
            badVst.close();
        }

        auto *host = mw.externalPluginHost();
        host->clearBlacklist();
        ExternalPluginHostDialog dlg(host, &mw);
        const int scanned = dlg.scanDirectoryPath(tmp.path(), false);
        const int rows = dlg.discoveredRowCount();
        const int blRows = dlg.blacklistRowCount();

        dlg.clearBlacklist();
        const int blAfterClear = dlg.blacklistRowCount();

        const bool ok = (scanned == 2) && (rows >= 2) && (blRows == 2) && (blAfterClear == 0);
        gate("G7_ExternalPluginHostScanAndClear", ok,
             QStringLiteral("scanned=%1 rows=%2 bl=%3 afterClear=%4")
                 .arg(scanned).arg(rows).arg(blRows).arg(blAfterClear));
    }

    // ── G8: ExternalPluginHostDialog blacklist JSON persistence ──────────────
    {
        QTemporaryDir tmp;
        const QString jsonPath = tmp.filePath(QStringLiteral("wave51_blacklist.json"));
        auto *host = mw.externalPluginHost();
        host->clearBlacklist();
        host->addToBlacklist(QStringLiteral("C:/fake/bad_plugin_a.ofx"));
        host->addToBlacklist(QStringLiteral("C:/fake/bad_plugin_b.vst3"));

        ExternalPluginHostDialog dlg(host, &mw);
        const bool saved = dlg.saveBlacklistFile(jsonPath);
        dlg.clearBlacklist();
        const bool cleared = (dlg.blacklistRowCount() == 0);
        const bool loaded = dlg.loadBlacklistFile(jsonPath);
        const bool restored = (dlg.blacklistRowCount() == 2);

        gate("G8_ExternalPluginHostBlacklistJson", saved && cleared && loaded && restored,
             QStringLiteral("saved=%1 cleared=%2 loaded=%3 restored=%4")
                 .arg(saved).arg(cleared).arg(loaded).arg(restored));
    }

    std::cout << "wave51-gui-integration summary: " << passed << " PASS, " << failed << " FAIL, 0 SKIP\n";
    return failed == 0 ? 0 : 1;
}
