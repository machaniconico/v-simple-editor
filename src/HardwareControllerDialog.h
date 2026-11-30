#pragma once

#include <QDialog>
#include "HardwareController.h"

namespace hwctrl {
class NativeControllerBridge;
}

class QComboBox;
class QLabel;
class QListWidget;
class QPushButton;
class QTableWidget;

class HardwareControllerDialog : public QDialog
{
    Q_OBJECT

public:
    explicit HardwareControllerDialog(hwctrl::HardwareControllerRouter *router,
                                      QWidget *parent = nullptr);

    void setNativeBridge(hwctrl::NativeControllerBridge *bridge);
    void rescanNativeDevices();

    void applyPreset(const QString &profileId);
    void startMidiLearnForAction(const QString &actionId);
    void cancelMidiLearn();
    bool injectEvent(const hwctrl::ControllerEvent &ev);

    int bindingRowCount() const;
    bool isLearning() const;

    void refreshUi();

private slots:
    void onApplyPreset();
    void onToggleLearn();
    void onSendTestEvent();
    void onSaveProfile();
    void onLoadProfile();
    void onRescanDevices();
    void onToggleMidiConnect();
    void onToggleHidListen();

private:
    hwctrl::HardwareControllerRouter *m_router = nullptr;
    hwctrl::NativeControllerBridge *m_bridge = nullptr;
    QComboBox *m_midiDeviceCombo = nullptr;
    QPushButton *m_midiConnectBtn = nullptr;
    QPushButton *m_hidListenBtn = nullptr;
    QLabel *m_nativeStatusLabel = nullptr;
    QComboBox *m_presetCombo = nullptr;
    QLabel *m_profileInfoLabel = nullptr;
    QTableWidget *m_bindingsTable = nullptr;
    QComboBox *m_learnActionCombo = nullptr;
    QPushButton *m_learnButton = nullptr;
    QLabel *m_learnStatusLabel = nullptr;
    QListWidget *m_historyList = nullptr;
};
