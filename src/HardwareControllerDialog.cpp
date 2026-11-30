#include "HardwareControllerDialog.h"
#include "NativeControllerInput.h"

#include <QComboBox>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QListWidget>
#include <QMessageBox>
#include <QPushButton>
#include <QTableWidget>
#include <QVBoxLayout>

namespace {

QString protocolDisplayName(hwctrl::ControllerProtocol p)
{
    switch (p) {
    case hwctrl::ControllerProtocol::MidiCC:    return QStringLiteral("MIDI CC");
    case hwctrl::ControllerProtocol::MidiNote:  return QStringLiteral("MIDI Note");
    case hwctrl::ControllerProtocol::HidJog:    return QStringLiteral("HID Jog");
    case hwctrl::ControllerProtocol::HidButton: return QStringLiteral("HID Button");
    }
    return QStringLiteral("MIDI CC");
}

} // namespace

HardwareControllerDialog::HardwareControllerDialog(hwctrl::HardwareControllerRouter *router,
                                                   QWidget *parent)
    : QDialog(parent)
    , m_router(router)
{
    setWindowTitle(QStringLiteral("物理コントローラー設定 (MIDI / HID)"));
    setObjectName(QStringLiteral("HardwareControllerDialog"));
    resize(640, 520);

    auto *root = new QVBoxLayout(this);

    // Wave 53: OS Native MIDI / HID Device connection bar
    auto *devBox = new QGroupBox(QStringLiteral("OS 物理デバイス接続 (Windows WinMM MIDI / HID)"), this);
    auto *devLayout = new QVBoxLayout(devBox);
    auto *devRow = new QHBoxLayout();
    m_midiDeviceCombo = new QComboBox(this);
    m_midiDeviceCombo->setObjectName(QStringLiteral("hwctrl_midi_device_combo"));
    auto *rescanBtn = new QPushButton(QStringLiteral("再スキャン"), this);
    rescanBtn->setObjectName(QStringLiteral("hwctrl_rescan_devices_btn"));
    m_midiConnectBtn = new QPushButton(QStringLiteral("MIDI 接続"), this);
    m_midiConnectBtn->setObjectName(QStringLiteral("hwctrl_midi_connect_btn"));
    m_hidListenBtn = new QPushButton(QStringLiteral("HID 受信開始"), this);
    m_hidListenBtn->setObjectName(QStringLiteral("hwctrl_hid_listen_btn"));
    devRow->addWidget(new QLabel(QStringLiteral("MIDI 入力:"), this));
    devRow->addWidget(m_midiDeviceCombo, 1);
    devRow->addWidget(rescanBtn);
    devRow->addWidget(m_midiConnectBtn);
    devRow->addWidget(m_hidListenBtn);
    devLayout->addLayout(devRow);
    m_nativeStatusLabel = new QLabel(QStringLiteral("未接続"), this);
    m_nativeStatusLabel->setObjectName(QStringLiteral("hwctrl_native_status"));
    devLayout->addWidget(m_nativeStatusLabel);
    root->addWidget(devBox);

    // Preset bar
    auto *presetRow = new QHBoxLayout();
    presetRow->addWidget(new QLabel(QStringLiteral("組み込みプリセット:"), this));
    m_presetCombo = new QComboBox(this);
    m_presetCombo->setObjectName(QStringLiteral("hwctrl_preset_combo"));
    for (const QString &id : hwctrl::builtinProfileIds())
        m_presetCombo->addItem(id, id);
    auto *applyPresetBtn = new QPushButton(QStringLiteral("プリセット適用"), this);
    applyPresetBtn->setObjectName(QStringLiteral("hwctrl_apply_preset_btn"));
    auto *saveBtn = new QPushButton(QStringLiteral("JSON 保存..."), this);
    auto *loadBtn = new QPushButton(QStringLiteral("JSON 読込..."), this);
    presetRow->addWidget(m_presetCombo, 1);
    presetRow->addWidget(applyPresetBtn);
    presetRow->addWidget(saveBtn);
    presetRow->addWidget(loadBtn);
    root->addLayout(presetRow);

    m_profileInfoLabel = new QLabel(this);
    m_profileInfoLabel->setObjectName(QStringLiteral("hwctrl_profile_info"));
    root->addWidget(m_profileInfoLabel);

    // Bindings table
    m_bindingsTable = new QTableWidget(0, 6, this);
    m_bindingsTable->setObjectName(QStringLiteral("hwctrl_bindings_table"));
    m_bindingsTable->setHorizontalHeaderLabels({
        QStringLiteral("Protocol"),
        QStringLiteral("Ch"),
        QStringLiteral("Code"),
        QStringLiteral("Action ID"),
        QStringLiteral("Sensitivity"),
        QStringLiteral("Relative")
    });
    m_bindingsTable->horizontalHeader()->setStretchLastSection(true);
    m_bindingsTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_bindingsTable->setSelectionBehavior(QAbstractItemView::SelectRows);
    root->addWidget(m_bindingsTable, 2);

    // MIDI Learn box
    auto *learnBox = new QGroupBox(QStringLiteral("MIDI Learn / テスト送信"), this);
    auto *learnLayout = new QVBoxLayout(learnBox);
    auto *learnRow = new QHBoxLayout();
    m_learnActionCombo = new QComboBox(this);
    m_learnActionCombo->setObjectName(QStringLiteral("hwctrl_learn_action_combo"));
    m_learnActionCombo->setEditable(true);
    m_learnActionCombo->addItems({
        QStringLiteral("transport.toggle_play"),
        QStringLiteral("transport.jog"),
        QStringLiteral("edit.split_at_playhead"),
        QStringLiteral("mark.in"),
        QStringLiteral("mark.out"),
        QStringLiteral("edit.undo"),
        QStringLiteral("edit.redo"),
        QStringLiteral("color.lift_y"),
        QStringLiteral("color.gamma_y"),
        QStringLiteral("color.gain_y")
    });
    m_learnButton = new QPushButton(QStringLiteral("MIDI Learn 開始"), this);
    m_learnButton->setObjectName(QStringLiteral("hwctrl_learn_btn"));
    auto *testBtn = new QPushButton(QStringLiteral("テストイベント送信"), this);
    testBtn->setObjectName(QStringLiteral("hwctrl_test_event_btn"));
    learnRow->addWidget(new QLabel(QStringLiteral("割当先 Action:"), this));
    learnRow->addWidget(m_learnActionCombo, 1);
    learnRow->addWidget(m_learnButton);
    learnRow->addWidget(testBtn);
    learnLayout->addLayout(learnRow);

    m_learnStatusLabel = new QLabel(QStringLiteral("待機中"), this);
    m_learnStatusLabel->setObjectName(QStringLiteral("hwctrl_learn_status"));
    learnLayout->addWidget(m_learnStatusLabel);
    root->addWidget(learnBox);

    // Dispatch history
    auto *histBox = new QGroupBox(QStringLiteral("ディスパッチ履歴"), this);
    auto *histLayout = new QVBoxLayout(histBox);
    m_historyList = new QListWidget(this);
    m_historyList->setObjectName(QStringLiteral("hwctrl_history_list"));
    m_historyList->setMaximumHeight(110);
    histLayout->addWidget(m_historyList);
    root->addWidget(histBox);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
    root->addWidget(buttons);

    connect(rescanBtn, &QPushButton::clicked, this, &HardwareControllerDialog::onRescanDevices);
    connect(m_midiConnectBtn, &QPushButton::clicked, this, &HardwareControllerDialog::onToggleMidiConnect);
    connect(m_hidListenBtn, &QPushButton::clicked, this, &HardwareControllerDialog::onToggleHidListen);
    connect(applyPresetBtn, &QPushButton::clicked, this, &HardwareControllerDialog::onApplyPreset);
    connect(m_learnButton, &QPushButton::clicked, this, &HardwareControllerDialog::onToggleLearn);
    connect(testBtn, &QPushButton::clicked, this, &HardwareControllerDialog::onSendTestEvent);
    connect(saveBtn, &QPushButton::clicked, this, &HardwareControllerDialog::onSaveProfile);
    connect(loadBtn, &QPushButton::clicked, this, &HardwareControllerDialog::onLoadProfile);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::accept);

    refreshUi();
    rescanNativeDevices();
}

void HardwareControllerDialog::setNativeBridge(hwctrl::NativeControllerBridge *bridge)
{
    m_bridge = bridge;
    if (m_bridge) {
        connect(m_bridge, &hwctrl::NativeControllerBridge::eventReceived,
                this, [this](const hwctrl::ControllerEvent &) { refreshUi(); });
        connect(m_bridge, &hwctrl::NativeControllerBridge::connectionChanged,
                this, [this](bool, const QString &) { refreshUi(); });
    }
    rescanNativeDevices();
    refreshUi();
}

void HardwareControllerDialog::rescanNativeDevices()
{
    if (!m_midiDeviceCombo)
        return;
    m_midiDeviceCombo->clear();
    const auto midiDevs = hwctrl::enumerateMidiDevices();
    for (const auto &d : midiDevs)
        m_midiDeviceCombo->addItem(QStringLiteral("[%1] %2").arg(d.id).arg(d.name), d.id);
    if (midiDevs.isEmpty())
        m_midiDeviceCombo->addItem(QStringLiteral("(MIDI 入力デバイスなし)"), -1);

    const auto hidDevs = hwctrl::enumerateHidDevices();
    if (m_nativeStatusLabel) {
        const QString connStr = (m_bridge && m_bridge->isMidiOpen())
            ? QStringLiteral("接続中: %1").arg(m_bridge->openMidiDeviceName())
            : QStringLiteral("未接続");
        m_nativeStatusLabel->setText(
            QStringLiteral("%1  |  MIDI ポート: %2 件  |  HID デバイス: %3 件")
                .arg(connStr).arg(midiDevs.size()).arg(hidDevs.size()));
    }
    if (m_midiConnectBtn) {
        m_midiConnectBtn->setText(
            (m_bridge && m_bridge->isMidiOpen()) ? QStringLiteral("MIDI 切断") : QStringLiteral("MIDI 接続"));
    }
    if (m_hidListenBtn) {
        m_hidListenBtn->setText(
            (m_bridge && m_bridge->isHidListening()) ? QStringLiteral("HID 受信停止") : QStringLiteral("HID 受信開始"));
    }
}

void HardwareControllerDialog::onToggleHidListen()
{
    if (!m_bridge)
        return;
    if (m_bridge->isHidListening()) {
        m_bridge->stopHidListening();
    } else {
        QString err;
        if (!m_bridge->startHidListening(static_cast<quintptr>(winId()), &err)) {
            QMessageBox::warning(this, QStringLiteral("HID 受信開始失敗"), err);
        }
    }
    rescanNativeDevices();
}

void HardwareControllerDialog::onRescanDevices()
{
    rescanNativeDevices();
}

void HardwareControllerDialog::onToggleMidiConnect()
{
    if (!m_bridge)
        return;
    if (m_bridge->isMidiOpen()) {
        m_bridge->closeMidiDevice();
        rescanNativeDevices();
        return;
    }
    const int devId = m_midiDeviceCombo ? m_midiDeviceCombo->currentData().toInt() : -1;
    QString err;
    if (!m_bridge->openMidiDevice(devId, &err)) {
        QMessageBox::warning(this, QStringLiteral("MIDI 接続失敗"), err);
    }
    rescanNativeDevices();
}

void HardwareControllerDialog::applyPreset(const QString &profileId)
{
    if (!m_router)
        return;
    m_router->setProfile(hwctrl::builtinProfile(profileId));
    refreshUi();
}

void HardwareControllerDialog::startMidiLearnForAction(const QString &actionId)
{
    if (!m_router || actionId.isEmpty())
        return;
    m_router->startLearn(actionId, 1.0);
    refreshUi();
}

void HardwareControllerDialog::cancelMidiLearn()
{
    if (!m_router)
        return;
    m_router->cancelLearn();
    refreshUi();
}

bool HardwareControllerDialog::injectEvent(const hwctrl::ControllerEvent &ev)
{
    if (!m_router)
        return false;
    const bool ok = m_router->dispatchEvent(ev);
    refreshUi();
    return ok;
}

int HardwareControllerDialog::bindingRowCount() const
{
    return m_bindingsTable ? m_bindingsTable->rowCount() : 0;
}

bool HardwareControllerDialog::isLearning() const
{
    return m_router && m_router->isLearning();
}

void HardwareControllerDialog::refreshUi()
{
    if (!m_router)
        return;

    const auto &prof = m_router->profile();
    m_profileInfoLabel->setText(
        QStringLiteral("プロファイル: %1  |  デバイス: %2  |  バインディング数: %3")
            .arg(prof.name.isEmpty() ? QStringLiteral("(未設定)") : prof.name,
                 prof.deviceHint.isEmpty() ? QStringLiteral("-") : prof.deviceHint)
            .arg(prof.bindings.size()));

    m_bindingsTable->setRowCount(prof.bindings.size());
    for (int i = 0; i < prof.bindings.size(); ++i) {
        const auto &b = prof.bindings.at(i);
        m_bindingsTable->setItem(i, 0, new QTableWidgetItem(protocolDisplayName(b.protocol)));
        m_bindingsTable->setItem(i, 1, new QTableWidgetItem(QString::number(b.channel)));
        m_bindingsTable->setItem(i, 2, new QTableWidgetItem(QString::number(b.code)));
        m_bindingsTable->setItem(i, 3, new QTableWidgetItem(b.actionId));
        m_bindingsTable->setItem(i, 4, new QTableWidgetItem(QString::number(b.sensitivity, 'f', 2)));
        m_bindingsTable->setItem(i, 5, new QTableWidgetItem(b.relative ? QStringLiteral("Yes") : QStringLiteral("No")));
    }
    m_bindingsTable->resizeColumnsToContents();

    if (m_router->isLearning()) {
        m_learnButton->setText(QStringLiteral("MIDI Learn キャンセル"));
        m_learnStatusLabel->setText(QStringLiteral("学習待機中: コントローラー操作またはテストイベントを待機しています..."));
    } else {
        m_learnButton->setText(QStringLiteral("MIDI Learn 開始"));
        m_learnStatusLabel->setText(QStringLiteral("待機中"));
    }

    m_historyList->clear();
    const auto &hist = m_router->history();
    const int start = qMax(0, hist.size() - 20);
    for (int i = hist.size() - 1; i >= start; --i) {
        m_historyList->addItem(
            QStringLiteral("%1  (value=%2)")
                .arg(hist.at(i).actionId, QString::number(hist.at(i).value, 'f', 3)));
    }
}

void HardwareControllerDialog::onApplyPreset()
{
    applyPreset(m_presetCombo->currentData().toString());
}

void HardwareControllerDialog::onToggleLearn()
{
    if (!m_router)
        return;
    if (m_router->isLearning()) {
        cancelMidiLearn();
    } else {
        startMidiLearnForAction(m_learnActionCombo->currentText().trimmed());
    }
}

void HardwareControllerDialog::onSendTestEvent()
{
    hwctrl::ControllerEvent ev;
    ev.protocol = hwctrl::ControllerProtocol::MidiCC;
    ev.channel = 0;
    ev.code = 74;
    ev.value = 1.0;
    injectEvent(ev);
}

void HardwareControllerDialog::onSaveProfile()
{
    if (!m_router)
        return;
    const QString path = QFileDialog::getSaveFileName(
        this,
        QStringLiteral("コントローラープロファイルを保存"),
        QStringLiteral("controller_profile.json"),
        QStringLiteral("JSON (*.json)"));
    if (path.isEmpty())
        return;
    if (!m_router->saveProfileToFile(path)) {
        QMessageBox::warning(this, QStringLiteral("保存失敗"),
                             QStringLiteral("プロファイルの保存に失敗しました。"));
    }
}

void HardwareControllerDialog::onLoadProfile()
{
    if (!m_router)
        return;
    const QString path = QFileDialog::getOpenFileName(
        this,
        QStringLiteral("コントローラープロファイルを読込"),
        QString(),
        QStringLiteral("JSON (*.json)"));
    if (path.isEmpty())
        return;
    if (!m_router->loadProfileFromFile(path)) {
        QMessageBox::warning(this, QStringLiteral("読込失敗"),
                             QStringLiteral("プロファイルの読込に失敗しました。"));
        return;
    }
    refreshUi();
}
