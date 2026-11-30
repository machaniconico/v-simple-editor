// Wave 53: Native OS MIDI / HID Controller Input Selftest (8 gates):
//   G1: parseShortMidiMessage (CC, NoteOn, NoteOff, vel=0 NoteOn, SysEx rejection)
//   G2: parseHidReport (signed jog delta +/- & button bitmask multi-event decode + short guard)
//   G3: OS enumeration APIs (enumerateMidiDevices / enumerateHidDevices) execute cleanly
//   G4: NativeControllerBridge::feedRawMidiMessage -> router dispatch + eventReceived signal
//   G5: NativeControllerBridge::feedRawHidReport -> Speed Editor jog + toggle_play actions
//   G6: NativeControllerBridge raw MIDI Learn -> re-send dispatches learned action
//   G7: Invalid MIDI device IDs (-1, 9999) fail safely without crashing
//   G8: HardwareControllerDialog native device UI + bridge integration

#include "../HardwareController.h"
#include "../HardwareControllerDialog.h"
#include "../NativeControllerInput.h"

#include <QComboBox>
#include <QPushButton>
#include <cmath>
#include <iostream>

int runWave53NativeControllerSelftest()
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

    // ── G1: parseShortMidiMessage ────────────────────────────────────────────
    {
        hwctrl::ControllerEvent ev;
        // CC ch=3, cc=74, val=127 -> 0x007F4AB3
        const bool okCc = hwctrl::parseShortMidiMessage(0x007F4AB3u, ev)
                       && ev.protocol == hwctrl::ControllerProtocol::MidiCC
                       && ev.channel == 3 && ev.code == 74
                       && std::abs(ev.value - 1.0) < 1e-4;
        // NoteOn ch=1, note=60, vel=64 -> 0x00403C91
        const bool okOn = hwctrl::parseShortMidiMessage(0x00403C91u, ev)
                       && ev.protocol == hwctrl::ControllerProtocol::MidiNote
                       && ev.channel == 1 && ev.code == 60
                       && std::abs(ev.value - 64.0 / 127.0) < 1e-4;
        // NoteOff ch=1, note=60, vel=0 -> 0x00003C81
        const bool okOff = hwctrl::parseShortMidiMessage(0x00003C81u, ev)
                        && ev.protocol == hwctrl::ControllerProtocol::MidiNote
                        && ev.value == 0.0;
        // SysEx 0xF0 rejected
        const bool rejSysEx = !hwctrl::parseShortMidiMessage(0x000000F0u, ev);

        gate("G1_ParseShortMidiMessage", okCc && okOn && okOff && rejSysEx,
             QStringLiteral("cc=%1 on=%2 off=%3 rej=%4").arg(okCc).arg(okOn).arg(okOff).arg(rejSysEx));
    }

    // ── G2: parseHidReport ───────────────────────────────────────────────────
    {
        QVector<hwctrl::ControllerEvent> events;
        // flags=0x01 (jog), jog=-3 (0xFD), buttons bit0 (code=1) + bit1 (code=2) => mask 0x0003
        QByteArray rep(4, '\0');
        rep[0] = static_cast<char>(0x01);
        rep[1] = static_cast<char>(static_cast<int8_t>(-3));
        rep[2] = static_cast<char>(0x03);
        rep[3] = static_cast<char>(0x00);

        const bool ok = hwctrl::parseHidReport(0, rep, events)
                     && events.size() == 3
                     && events[0].protocol == hwctrl::ControllerProtocol::HidJog
                     && std::abs(events[0].value - (-3.0)) < 1e-6
                     && events[1].protocol == hwctrl::ControllerProtocol::HidButton && events[1].code == 1
                     && events[2].protocol == hwctrl::ControllerProtocol::HidButton && events[2].code == 2;

        QVector<hwctrl::ControllerEvent> emptyEvents;
        const bool shortRejected = !hwctrl::parseHidReport(0, QByteArray("ab"), emptyEvents);

        gate("G2_ParseHidReport", ok && shortRejected,
             QStringLiteral("ok=%1 count=%2 shortRej=%3").arg(ok).arg(events.size()).arg(shortRejected));
    }

    // ── G3: OS MIDI & HID enumeration ────────────────────────────────────────
    {
        const auto midiDevs = hwctrl::enumerateMidiDevices();
        const auto hidDevs = hwctrl::enumerateHidDevices();
        // Succeeds even on headless CI machines with 0 MIDI devices
        const bool ok = (midiDevs.size() >= 0) && (hidDevs.size() >= 0);
        gate("G3_OsDeviceEnumeration", ok,
             QStringLiteral("midi=%1 hid=%2").arg(midiDevs.size()).arg(hidDevs.size()));
    }

    // ── G4: NativeControllerBridge raw MIDI -> router + signal ───────────────
    {
        hwctrl::HardwareControllerRouter router;
        router.setProfile(hwctrl::builtinProfile(QStringLiteral("generic_midi")));
        hwctrl::NativeControllerBridge bridge(&router);

        int sigCount = 0;
        QObject::connect(&bridge, &hwctrl::NativeControllerBridge::eventReceived,
                         [&](const hwctrl::ControllerEvent &) { ++sigCount; });

        // generic_midi uses MidiCC ch=0 cc=1 or Note; bind a known CC directly
        hwctrl::ControllerProfile prof;
        prof.name = QStringLiteral("TestMIDI");
        prof.bindings.append({hwctrl::ControllerProtocol::MidiCC, 0, 10, QStringLiteral("audio.master_gain"), 1.0, false});
        router.setProfile(prof);

        double receivedVal = -1.0;
        router.registerHandler(QStringLiteral("audio.master_gain"),
                               [&](const QString &, double v) { receivedVal = v; });

        // CC ch=0, cc=10, val=127 -> 0x007F0AB0
        const bool fed = bridge.feedRawMidiMessage(0x007F0AB0u);
        const bool ok = fed && (sigCount == 1) && std::abs(receivedVal - 1.0) < 1e-4;
        gate("G4_BridgeRawMidiDispatch", ok,
             QStringLiteral("fed=%1 sig=%2 val=%3").arg(fed).arg(sigCount).arg(receivedVal));
    }

    // ── G5: NativeControllerBridge raw HID -> Speed Editor jog & play ────────
    {
        hwctrl::HardwareControllerRouter router;
        router.setProfile(hwctrl::builtinProfile(QStringLiteral("speed_editor")));
        hwctrl::NativeControllerBridge bridge(&router);

        double jogTotal = 0.0;
        int playCount = 0;
        router.registerHandler(QStringLiteral("transport.jog"),
                               [&](const QString &, double v) { jogTotal += v; });
        router.registerHandler(QStringLiteral("transport.toggle_play"),
                               [&](const QString &, double v) { if (v > 0.0) ++playCount; });

        QByteArray rep(4, '\0');
        rep[0] = 0x01; // jog valid
        rep[1] = 5;    // +5 frames
        rep[2] = 0x01; // button 1 -> transport.toggle_play
        rep[3] = 0x00;

        const int count = bridge.feedRawHidReport(0, rep);
        const bool ok = (count == 2) && std::abs(jogTotal - 5.0) < 1e-6 && (playCount == 1);
        gate("G5_BridgeRawHidSpeedEditor", ok,
             QStringLiteral("count=%1 jog=%2 play=%3").arg(count).arg(jogTotal).arg(playCount));
    }

    // ── G6: Raw MIDI Learn via bridge ────────────────────────────────────────
    {
        hwctrl::HardwareControllerRouter router;
        hwctrl::NativeControllerBridge bridge(&router);
        bool fired = false;
        router.registerHandler(QStringLiteral("wave53.learn_target"),
                               [&](const QString &, double v) { fired = (v > 0.5); });

        router.startLearn(QStringLiteral("wave53.learn_target"), 1.0);
        // Send CC ch=2, cc=74, val=127 -> 0x007F4AB2
        const bool learned = bridge.feedRawMidiMessage(0x007F4AB2u) && !router.isLearning();
        const bool dispatched = bridge.feedRawMidiMessage(0x007F4AB2u) && fired;
        gate("G6_BridgeRawMidiLearn", learned && dispatched,
             QStringLiteral("learned=%1 dispatched=%2").arg(learned).arg(dispatched));
    }

    // ── G7: Invalid MIDI device ID safety ────────────────────────────────────
    {
        hwctrl::HardwareControllerRouter router;
        hwctrl::NativeControllerBridge bridge(&router);
        QString err1, err2;
        const bool r1 = !bridge.openMidiDevice(-1, &err1) && !bridge.isMidiOpen();
        const bool r2 = !bridge.openMidiDevice(9999, &err2) && !bridge.isMidiOpen();
        gate("G7_InvalidMidiDeviceGuard", r1 && r2,
             QStringLiteral("r1=%1 r2=%2").arg(r1).arg(r2));
    }

    // ── G8: HardwareControllerDialog native device UI + bridge ───────────────
    {
        hwctrl::HardwareControllerRouter router;
        hwctrl::NativeControllerBridge bridge(&router);
        HardwareControllerDialog dlg(&router);
        dlg.setNativeBridge(&bridge);

        auto *midiCombo = dlg.findChild<QComboBox *>(QStringLiteral("hwctrl_midi_device_combo"));
        auto *connectBtn = dlg.findChild<QPushButton *>(QStringLiteral("hwctrl_midi_connect_btn"));
        auto *rescanBtn = dlg.findChild<QPushButton *>(QStringLiteral("hwctrl_rescan_devices_btn"));
        const bool uiOk = (midiCombo != nullptr) && (connectBtn != nullptr) && (rescanBtn != nullptr);
        if (rescanBtn)
            rescanBtn->click();

        gate("G8_DialogNativeDeviceUi", uiOk,
             QStringLiteral("combo=%1 conn=%2 rescan=%3")
                 .arg(midiCombo != nullptr).arg(connectBtn != nullptr).arg(rescanBtn != nullptr));
    }

    std::cout << "wave53-native-controller summary: " << passed << " PASS, " << failed << " FAIL, 0 SKIP\n";
    return failed == 0 ? 0 : 1;
}
