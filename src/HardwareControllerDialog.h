#pragma once

#include <QDialog>
#include "HardwareController.h"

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

private:
    hwctrl::HardwareControllerRouter *m_router = nullptr;
    QComboBox *m_presetCombo = nullptr;
    QLabel *m_profileInfoLabel = nullptr;
    QTableWidget *m_bindingsTable = nullptr;
    QComboBox *m_learnActionCombo = nullptr;
    QPushButton *m_learnButton = nullptr;
    QLabel *m_learnStatusLabel = nullptr;
    QListWidget *m_historyList = nullptr;
};
