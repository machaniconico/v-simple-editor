#pragma once

#include "HardwareController.h"

#include <QByteArray>
#include <QObject>
#include <QString>
#include <QVector>
#include <cstdint>
#include <memory>

namespace hwctrl {

struct MidiDeviceInfo {
    int id = -1;
    QString name;
};

struct HidDeviceInfo {
    int index = -1;
    uint16_t vendorId = 0;
    uint16_t productId = 0;
    uint16_t usagePage = 0;
    uint16_t usage = 0;
    QString devicePath;
};

// Enumerates OS MIDI input ports (WinMM midiInGetNumDevs on Windows).
QVector<MidiDeviceInfo> enumerateMidiDevices();

// Enumerates OS HID input devices (Raw Input GetRawInputDeviceList on Windows).
QVector<HidDeviceInfo> enumerateHidDevices();

// Parses a 3-byte Windows WinMM short MIDI message (status | data1<<8 | data2<<16)
// into a ControllerEvent. Returns false for unsupported/SysEx/realtime messages.
bool parseShortMidiMessage(uint32_t dwMsg, ControllerEvent &outEvent);

// Parses a compact HID controller report:
//   byte 0: report type / flags (bit 0 = jog present)
//   byte 1: signed int8 jog delta (-127..+127)
//   byte 2..3: little-endian uint16 button bitmask (bit k -> HidButton code k+1)
// Appends decoded events to `outEvents`. Returns true if at least one event was decoded.
bool parseHidReport(int deviceIndex, const QByteArray &report, QVector<ControllerEvent> &outEvents);

// Thread-safe OS MIDI / HID bridge that marshals incoming hardware events onto
// the Qt main thread and dispatches them into HardwareControllerRouter.
class NativeControllerBridge : public QObject
{
    Q_OBJECT

public:
    explicit NativeControllerBridge(HardwareControllerRouter *router, QObject *parent = nullptr);
    ~NativeControllerBridge() override;

    HardwareControllerRouter *router() const { return m_router; }

    bool openMidiDevice(int deviceId, QString *errorOut = nullptr);
    void closeMidiDevice();
    bool isMidiOpen() const { return m_midiOpen; }
    int openMidiDeviceId() const { return m_openMidiDeviceId; }
    QString openMidiDeviceName() const { return m_openMidiDeviceName; }

    // Wave 55: Windows Raw Input WM_INPUT real-time HID listener via QAbstractNativeEventFilter.
    bool startHidListening(quintptr windowId = 0, QString *errorOut = nullptr);
    void stopHidListening();
    bool isHidListening() const { return m_hidListening; }

    // Feeds raw OS MIDI / HID payloads (used both by OS callbacks and deterministic tests).
    bool feedRawMidiMessage(uint32_t dwMsg);
    int feedRawHidReport(int deviceIndex, const QByteArray &report);

signals:
    void eventReceived(const hwctrl::ControllerEvent &ev);
    void connectionChanged(bool connected, const QString &deviceName);
    void hidListeningChanged(bool listening);

private:
    class HidNativeEventFilter;
    void dispatchOnMainThread(const ControllerEvent &ev);

    HardwareControllerRouter *m_router = nullptr;
    void *m_midiHandle = nullptr;
    bool m_midiOpen = false;
    int m_openMidiDeviceId = -1;
    QString m_openMidiDeviceName;
    bool m_hidListening = false;
    std::unique_ptr<HidNativeEventFilter> m_hidFilter;
};

} // namespace hwctrl
