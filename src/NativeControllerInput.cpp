#include "NativeControllerInput.h"

#include <QAbstractNativeEventFilter>
#include <QCoreApplication>
#include <QMetaObject>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <mmsystem.h>
#endif

namespace hwctrl {

#ifdef Q_OS_WIN
namespace {

void CALLBACK winmmMidiInProc(HMIDIIN /*hMidiIn*/, UINT wMsg, DWORD_PTR dwInstance,
                              DWORD_PTR dwParam1, DWORD_PTR /*dwParam2*/)
{
    if (wMsg != MIM_DATA)
        return;
    auto *bridge = reinterpret_cast<NativeControllerBridge *>(dwInstance);
    if (!bridge)
        return;
    const uint32_t msg = static_cast<uint32_t>(dwParam1);
    QMetaObject::invokeMethod(bridge, [bridge, msg]() {
        bridge->feedRawMidiMessage(msg);
    }, Qt::QueuedConnection);
}

} // namespace
#endif

QVector<MidiDeviceInfo> enumerateMidiDevices()
{
    QVector<MidiDeviceInfo> result;
#ifdef Q_OS_WIN
    const UINT count = midiInGetNumDevs();
    result.reserve(static_cast<int>(count));
    for (UINT i = 0; i < count; ++i) {
        MIDIINCAPSW caps{};
        if (midiInGetDevCapsW(i, &caps, sizeof(caps)) == MMSYSERR_NOERROR) {
            MidiDeviceInfo info;
            info.id = static_cast<int>(i);
            info.name = QString::fromWCharArray(caps.szPname);
            result.append(info);
        }
    }
#endif
    return result;
}

QVector<HidDeviceInfo> enumerateHidDevices()
{
    QVector<HidDeviceInfo> result;
#ifdef Q_OS_WIN
    UINT numDevices = 0;
    if (GetRawInputDeviceList(nullptr, &numDevices, sizeof(RAWINPUTDEVICELIST)) != 0 || numDevices == 0)
        return result;

    QVector<RAWINPUTDEVICELIST> list(static_cast<int>(numDevices));
    if (GetRawInputDeviceList(list.data(), &numDevices, sizeof(RAWINPUTDEVICELIST)) == static_cast<UINT>(-1))
        return result;

    int hidIdx = 0;
    for (UINT i = 0; i < numDevices; ++i) {
        if (list[static_cast<int>(i)].dwType != RIM_TYPEHID)
            continue;
        HANDLE hDev = list[static_cast<int>(i)].hDevice;
        RID_DEVICE_INFO devInfo{};
        devInfo.cbSize = sizeof(devInfo);
        UINT infoSize = sizeof(devInfo);
        if (GetRawInputDeviceInfoW(hDev, RIDI_DEVICEINFO, &devInfo, &infoSize) == static_cast<UINT>(-1))
            continue;

        UINT nameLen = 0;
        GetRawInputDeviceInfoW(hDev, RIDI_DEVICENAME, nullptr, &nameLen);
        QString devPath;
        if (nameLen > 0) {
            QVector<wchar_t> buf(static_cast<int>(nameLen) + 1, 0);
            if (GetRawInputDeviceInfoW(hDev, RIDI_DEVICENAME, buf.data(), &nameLen) != static_cast<UINT>(-1))
                devPath = QString::fromWCharArray(buf.data());
        }

        HidDeviceInfo info;
        info.index = hidIdx++;
        info.vendorId = static_cast<uint16_t>(devInfo.hid.dwVendorId);
        info.productId = static_cast<uint16_t>(devInfo.hid.dwProductId);
        info.usagePage = static_cast<uint16_t>(devInfo.hid.usUsagePage);
        info.usage = static_cast<uint16_t>(devInfo.hid.usUsage);
        info.devicePath = devPath;
        result.append(info);
    }
#endif
    return result;
}

bool parseShortMidiMessage(uint32_t dwMsg, ControllerEvent &outEvent)
{
    const uint8_t status = static_cast<uint8_t>(dwMsg & 0xFFu);
    const uint8_t data1  = static_cast<uint8_t>((dwMsg >> 8) & 0x7Fu);
    const uint8_t data2  = static_cast<uint8_t>((dwMsg >> 16) & 0x7Fu);

    const uint8_t type = status & 0xF0u;
    const int channel  = static_cast<int>(status & 0x0Fu);

    if (type == 0xB0u) {
        // Control Change
        outEvent.protocol = ControllerProtocol::MidiCC;
        outEvent.channel = channel;
        outEvent.code = static_cast<int>(data1);
        outEvent.value = static_cast<double>(data2) / 127.0;
        return true;
    }
    if (type == 0x90u) {
        // Note On (velocity 0 = Note Off)
        outEvent.protocol = ControllerProtocol::MidiNote;
        outEvent.channel = channel;
        outEvent.code = static_cast<int>(data1);
        outEvent.value = static_cast<double>(data2) / 127.0;
        return true;
    }
    if (type == 0x80u) {
        // Note Off
        outEvent.protocol = ControllerProtocol::MidiNote;
        outEvent.channel = channel;
        outEvent.code = static_cast<int>(data1);
        outEvent.value = 0.0;
        return true;
    }
    return false;
}

bool parseHidReport(int deviceIndex, const QByteArray &report, QVector<ControllerEvent> &outEvents)
{
    if (deviceIndex < 0 || report.size() < 4)
        return false;

    const int initialCount = outEvents.size();
    const uint8_t flags = static_cast<uint8_t>(report[0]);
    const int8_t jogDelta = static_cast<int8_t>(report[1]);
    const uint16_t btnMask = static_cast<uint16_t>(static_cast<uint8_t>(report[2]))
                           | static_cast<uint16_t>(static_cast<uint16_t>(static_cast<uint8_t>(report[3])) << 8);

    if ((flags & 0x01u) && jogDelta != 0) {
        ControllerEvent ev;
        ev.protocol = ControllerProtocol::HidJog;
        ev.channel = deviceIndex;
        ev.code = 1;
        ev.value = static_cast<double>(jogDelta);
        outEvents.append(ev);
    }

    for (int bit = 0; bit < 16; ++bit) {
        if (btnMask & (1u << bit)) {
            ControllerEvent ev;
            ev.protocol = ControllerProtocol::HidButton;
            ev.channel = deviceIndex;
            ev.code = bit + 1;
            ev.value = 1.0;
            outEvents.append(ev);
        }
    }

    return outEvents.size() > initialCount;
}

class NativeControllerBridge::HidNativeEventFilter : public QAbstractNativeEventFilter
{
public:
    explicit HidNativeEventFilter(NativeControllerBridge *owner)
        : m_owner(owner)
    {
    }

    bool nativeEventFilter(const QByteArray &eventType, void *message, qintptr * /*result*/) override
    {
#ifdef Q_OS_WIN
        if (!m_owner || eventType != "windows_generic_MSG" || !message)
            return false;
        const auto *msg = static_cast<const MSG *>(message);
        if (msg->message != WM_INPUT)
            return false;

        UINT dwSize = 0;
        if (GetRawInputData(reinterpret_cast<HRAWINPUT>(msg->lParam), RID_INPUT,
                            nullptr, &dwSize, sizeof(RAWINPUTHEADER)) != 0 || dwSize == 0) {
            return false;
        }
        QByteArray buf(static_cast<int>(dwSize), '\0');
        if (GetRawInputData(reinterpret_cast<HRAWINPUT>(msg->lParam), RID_INPUT,
                            buf.data(), &dwSize, sizeof(RAWINPUTHEADER)) != dwSize) {
            return false;
        }
        const auto *raw = reinterpret_cast<const RAWINPUT *>(buf.constData());
        if (raw->header.dwType == RIM_TYPEHID && raw->data.hid.dwSizeHid > 0 && raw->data.hid.dwCount > 0) {
            const int bytes = static_cast<int>(raw->data.hid.dwSizeHid);
            const QByteArray payload(reinterpret_cast<const char *>(raw->data.hid.bRawData), bytes);
            m_owner->feedRawHidReport(0, payload);
        }
#else
        Q_UNUSED(eventType);
        Q_UNUSED(message);
#endif
        return false;
    }

private:
    NativeControllerBridge *m_owner = nullptr;
};

NativeControllerBridge::NativeControllerBridge(HardwareControllerRouter *router, QObject *parent)
    : QObject(parent)
    , m_router(router)
{
}

NativeControllerBridge::~NativeControllerBridge()
{
    stopHidListening();
    closeMidiDevice();
}

bool NativeControllerBridge::startHidListening(quintptr windowId, QString *errorOut)
{
    stopHidListening();
    if (!QCoreApplication::instance()) {
        if (errorOut)
            *errorOut = QStringLiteral("QCoreApplication is required for HID native event filter");
        return false;
    }
#ifdef Q_OS_WIN
    RAWINPUTDEVICE rid[2]{};
    // Generic Desktop Controls: Multi-axis Controller (0x08) & Consumer Control (0x0C / 0x01)
    rid[0].usUsagePage = 0x01;
    rid[0].usUsage = 0x08;
    rid[0].dwFlags = (windowId != 0) ? RIDEV_INPUTSINK : 0;
    rid[0].hwndTarget = reinterpret_cast<HWND>(windowId);

    rid[1].usUsagePage = 0x0C;
    rid[1].usUsage = 0x01;
    rid[1].dwFlags = (windowId != 0) ? RIDEV_INPUTSINK : 0;
    rid[1].hwndTarget = reinterpret_cast<HWND>(windowId);

    if (!RegisterRawInputDevices(rid, 2, sizeof(RAWINPUTDEVICE))) {
        if (errorOut)
            *errorOut = QStringLiteral("RegisterRawInputDevices failed (err=%1)").arg(GetLastError());
        return false;
    }
#else
    Q_UNUSED(windowId);
    Q_UNUSED(errorOut);
#endif
    m_hidFilter = std::make_unique<HidNativeEventFilter>(this);
    QCoreApplication::instance()->installNativeEventFilter(m_hidFilter.get());
    m_hidListening = true;
    emit hidListeningChanged(true);
    return true;
}

void NativeControllerBridge::stopHidListening()
{
    if (m_hidFilter) {
        if (auto *app = QCoreApplication::instance())
            app->removeNativeEventFilter(m_hidFilter.get());
        m_hidFilter.reset();
    }
    if (m_hidListening) {
        m_hidListening = false;
        emit hidListeningChanged(false);
    }
}

bool NativeControllerBridge::openMidiDevice(int deviceId, QString *errorOut)
{
    closeMidiDevice();
    if (deviceId < 0) {
        if (errorOut)
            *errorOut = QStringLiteral("Invalid MIDI device ID");
        return false;
    }
#ifdef Q_OS_WIN
    const UINT count = midiInGetNumDevs();
    if (static_cast<UINT>(deviceId) >= count) {
        if (errorOut)
            *errorOut = QStringLiteral("MIDI device ID %1 out of range (count=%2)").arg(deviceId).arg(count);
        return false;
    }

    HMIDIIN hMidi = nullptr;
    const MMRESULT openRes = midiInOpen(
        &hMidi,
        static_cast<UINT>(deviceId),
        reinterpret_cast<DWORD_PTR>(winmmMidiInProc),
        reinterpret_cast<DWORD_PTR>(this),
        CALLBACK_FUNCTION);
    if (openRes != MMSYSERR_NOERROR || !hMidi) {
        if (errorOut)
            *errorOut = QStringLiteral("midiInOpen failed (MMRESULT=%1)").arg(static_cast<int>(openRes));
        return false;
    }

    const MMRESULT startRes = midiInStart(hMidi);
    if (startRes != MMSYSERR_NOERROR) {
        midiInClose(hMidi);
        if (errorOut)
            *errorOut = QStringLiteral("midiInStart failed (MMRESULT=%1)").arg(static_cast<int>(startRes));
        return false;
    }

    MIDIINCAPSW caps{};
    QString devName = QStringLiteral("MIDI Device #%1").arg(deviceId);
    if (midiInGetDevCapsW(static_cast<UINT>(deviceId), &caps, sizeof(caps)) == MMSYSERR_NOERROR)
        devName = QString::fromWCharArray(caps.szPname);

    m_midiHandle = reinterpret_cast<void *>(hMidi);
    m_midiOpen = true;
    m_openMidiDeviceId = deviceId;
    m_openMidiDeviceName = devName;
    emit connectionChanged(true, m_openMidiDeviceName);
    return true;
#else
    if (errorOut)
        *errorOut = QStringLiteral("Native WinMM MIDI is only available on Windows");
    return false;
#endif
}

void NativeControllerBridge::closeMidiDevice()
{
#ifdef Q_OS_WIN
    if (m_midiHandle) {
        auto hMidi = reinterpret_cast<HMIDIIN>(m_midiHandle);
        midiInStop(hMidi);
        midiInReset(hMidi);
        midiInClose(hMidi);
        m_midiHandle = nullptr;
    }
#endif
    const bool wasOpen = m_midiOpen;
    m_midiOpen = false;
    m_openMidiDeviceId = -1;
    m_openMidiDeviceName.clear();
    if (wasOpen)
        emit connectionChanged(false, QString());
}

bool NativeControllerBridge::feedRawMidiMessage(uint32_t dwMsg)
{
    ControllerEvent ev;
    if (!parseShortMidiMessage(dwMsg, ev))
        return false;
    dispatchOnMainThread(ev);
    return true;
}

int NativeControllerBridge::feedRawHidReport(int deviceIndex, const QByteArray &report)
{
    QVector<ControllerEvent> events;
    if (!parseHidReport(deviceIndex, report, events))
        return 0;
    for (const auto &ev : events)
        dispatchOnMainThread(ev);
    return events.size();
}

void NativeControllerBridge::dispatchOnMainThread(const ControllerEvent &ev)
{
    if (m_router)
        m_router->dispatchEvent(ev);
    emit eventReceived(ev);
}

} // namespace hwctrl
