#include "ExternalPluginHostDialog.h"
#include "ExternalPluginChain.h"
#include "plugins/OfxFullHost.h"
#include "plugins/Vst3ComHost.h"

#include <QDialogButtonBox>
#include <QFileDialog>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPushButton>
#include <QTableWidget>
#include <QVBoxLayout>
#include <algorithm>

ExternalPluginHostDialog::ExternalPluginHostDialog(extplugin::ExternalPluginHost *host,
                                                   QWidget *parent)
    : QDialog(parent)
    , m_host(host)
{
    setWindowTitle(QStringLiteral("外部プラグイン管理 (OpenFX 1.4 / VST3)"));
    setObjectName(QStringLiteral("ExternalPluginHostDialog"));
    resize(700, 520);

    auto *root = new QVBoxLayout(this);

    // Scan bar
    auto *scanRow = new QHBoxLayout();
    m_dirEdit = new QLineEdit(this);
    m_dirEdit->setObjectName(QStringLiteral("extplugin_dir_edit"));
    m_dirEdit->setPlaceholderText(QStringLiteral("OpenFX (.ofx.bundle) / VST3 (.vst3) フォルダパス..."));
    auto *browseBtn = new QPushButton(QStringLiteral("参照..."), this);
    auto *scanBtn = new QPushButton(QStringLiteral("スキャン実行"), this);
    scanBtn->setObjectName(QStringLiteral("extplugin_scan_btn"));
    scanRow->addWidget(new QLabel(QStringLiteral("スキャン先:"), this));
    scanRow->addWidget(m_dirEdit, 1);
    scanRow->addWidget(browseBtn);
    scanRow->addWidget(scanBtn);
    root->addLayout(scanRow);

    m_summaryLabel = new QLabel(this);
    m_summaryLabel->setObjectName(QStringLiteral("extplugin_summary_label"));
    root->addWidget(m_summaryLabel);

    // Wave 54: Active production chain bar (OFX clips & VST3 tracks)
    auto *chainRow = new QHBoxLayout();
    m_chainStatusLabel = new QLabel(this);
    m_chainStatusLabel->setObjectName(QStringLiteral("extplugin_chain_status"));
    auto *assignBtn = new QPushButton(QStringLiteral("選択プラグインを本番チェーンへ追加"), this);
    assignBtn->setObjectName(QStringLiteral("extplugin_assign_chain_btn"));
    auto *clearChainBtn = new QPushButton(QStringLiteral("チェーンをクリア"), this);
    clearChainBtn->setObjectName(QStringLiteral("extplugin_clear_chain_btn"));
    chainRow->addWidget(m_chainStatusLabel, 1);
    chainRow->addWidget(assignBtn);
    chainRow->addWidget(clearChainBtn);
    root->addLayout(chainRow);

    // Wave 62: Full OpenFX 1.4 Suite & System VST3 COM / HWND Editor bar
    auto *proBox = new QGroupBox(QStringLiteral("商用 ABI ホスト (OpenFX 1.4 フル Suite / VST3 COM + HWND GUI)"), this);
    auto *proLayout = new QVBoxLayout(proBox);
    auto *proBtnRow = new QHBoxLayout();
    auto *scanSysVst3Btn = new QPushButton(QStringLiteral("システム VST3 自動検出"), this);
    scanSysVst3Btn->setObjectName(QStringLiteral("extplugin_scan_sys_vst3_btn"));
    auto *openVst3GuiBtn = new QPushButton(QStringLiteral("選択 VST3 エディタを開く (HWND)"), this);
    openVst3GuiBtn->setObjectName(QStringLiteral("extplugin_open_vst3_gui_btn"));
    auto *loadOfxFullBtn = new QPushButton(QStringLiteral("OFX 1.4 フル Suite 読込..."), this);
    loadOfxFullBtn->setObjectName(QStringLiteral("extplugin_load_ofx_full_btn"));
    proBtnRow->addWidget(scanSysVst3Btn);
    proBtnRow->addWidget(openVst3GuiBtn);
    proBtnRow->addWidget(loadOfxFullBtn);
    proLayout->addLayout(proBtnRow);
    m_systemVst3List = new QListWidget(this);
    m_systemVst3List->setObjectName(QStringLiteral("extplugin_system_vst3_list"));
    m_systemVst3List->setMaximumHeight(90);
    proLayout->addWidget(m_systemVst3List);
    root->addWidget(proBox);

    // Discovered plugins table
    auto *pluginsBox = new QGroupBox(QStringLiteral("検出済みプラグイン"), this);
    auto *pluginsLayout = new QVBoxLayout(pluginsBox);
    m_pluginsTable = new QTableWidget(0, 5, this);
    m_pluginsTable->setObjectName(QStringLiteral("extplugin_table"));
    m_pluginsTable->setHorizontalHeaderLabels({
        QStringLiteral("Format"),
        QStringLiteral("Name"),
        QStringLiteral("ID"),
        QStringLiteral("Status"),
        QStringLiteral("Binary Path")
    });
    m_pluginsTable->horizontalHeader()->setStretchLastSection(true);
    m_pluginsTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_pluginsTable->setSelectionBehavior(QAbstractItemView::SelectRows);
    pluginsLayout->addWidget(m_pluginsTable);
    root->addWidget(pluginsBox, 2);

    // Blacklist section
    auto *blBox = new QGroupBox(QStringLiteral("破損・隔離ブラックリスト"), this);
    auto *blLayout = new QVBoxLayout(blBox);
    m_blacklistList = new QListWidget(this);
    m_blacklistList->setObjectName(QStringLiteral("extplugin_blacklist_list"));
    m_blacklistList->setMaximumHeight(110);
    blLayout->addWidget(m_blacklistList);

    auto *blRow = new QHBoxLayout();
    auto *clearBlBtn = new QPushButton(QStringLiteral("ブラックリストをクリア"), this);
    clearBlBtn->setObjectName(QStringLiteral("extplugin_clear_bl_btn"));
    auto *saveBlBtn = new QPushButton(QStringLiteral("ブラックリスト保存..."), this);
    auto *loadBlBtn = new QPushButton(QStringLiteral("ブラックリスト読込..."), this);
    blRow->addWidget(clearBlBtn);
    blRow->addStretch();
    blRow->addWidget(saveBlBtn);
    blRow->addWidget(loadBlBtn);
    blLayout->addLayout(blRow);
    root->addWidget(blBox, 1);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
    root->addWidget(buttons);

    connect(browseBtn, &QPushButton::clicked, this, &ExternalPluginHostDialog::onBrowseDir);
    connect(scanBtn, &QPushButton::clicked, this, &ExternalPluginHostDialog::onScanClicked);
    connect(assignBtn, &QPushButton::clicked, this, &ExternalPluginHostDialog::onAssignSelectedPlugin);
    connect(clearChainBtn, &QPushButton::clicked, this, &ExternalPluginHostDialog::onClearAllChains);
    connect(scanSysVst3Btn, &QPushButton::clicked, this, &ExternalPluginHostDialog::onScanSystemVst3);
    connect(openVst3GuiBtn, &QPushButton::clicked, this, &ExternalPluginHostDialog::onOpenSelectedVst3Gui);
    connect(loadOfxFullBtn, &QPushButton::clicked, this, &ExternalPluginHostDialog::onLoadOfxFullBundleClicked);
    connect(clearBlBtn, &QPushButton::clicked, this, &ExternalPluginHostDialog::onClearBlacklist);
    connect(saveBlBtn, &QPushButton::clicked, this, &ExternalPluginHostDialog::onSaveBlacklist);
    connect(loadBlBtn, &QPushButton::clicked, this, &ExternalPluginHostDialog::onLoadBlacklist);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::accept);

    refreshUi();
}

int ExternalPluginHostDialog::scanDirectoryPath(const QString &dirPath, bool registerInRegistry)
{
    if (!m_host || dirPath.trimmed().isEmpty())
        return 0;
    m_dirEdit->setText(dirPath.trimmed());
    const auto found = m_host->scanDirectory(dirPath.trimmed(), registerInRegistry);
    refreshUi();
    return found.size();
}

void ExternalPluginHostDialog::clearBlacklist()
{
    if (!m_host)
        return;
    m_host->clearBlacklist();
    refreshUi();
}

bool ExternalPluginHostDialog::saveBlacklistFile(const QString &jsonPath) const
{
    if (!m_host || jsonPath.isEmpty())
        return false;
    return m_host->saveBlacklist(jsonPath);
}

bool ExternalPluginHostDialog::loadBlacklistFile(const QString &jsonPath)
{
    if (!m_host || jsonPath.isEmpty())
        return false;
    const bool ok = m_host->loadBlacklist(jsonPath);
    refreshUi();
    return ok;
}

int ExternalPluginHostDialog::discoveredRowCount() const
{
    return m_pluginsTable ? m_pluginsTable->rowCount() : 0;
}

int ExternalPluginHostDialog::blacklistRowCount() const
{
    return m_blacklistList ? m_blacklistList->count() : 0;
}

void ExternalPluginHostDialog::refreshUi()
{
    if (!m_host)
        return;

    const auto &plugins = m_host->discoveredPlugins();
    int loadedCount = 0;
    m_pluginsTable->setRowCount(plugins.size());
    for (int i = 0; i < plugins.size(); ++i) {
        const auto &p = plugins.at(i);
        if (p.loaded)
            ++loadedCount;
        const QString fmt = (p.format == extplugin::PluginFormat::OpenFX)
            ? QStringLiteral("OpenFX") : QStringLiteral("VST3");
        const QString status = p.loaded
            ? QStringLiteral("Loaded")
            : (p.errorMessage.isEmpty() ? QStringLiteral("Failed") : p.errorMessage);
        m_pluginsTable->setItem(i, 0, new QTableWidgetItem(fmt));
        m_pluginsTable->setItem(i, 1, new QTableWidgetItem(p.name));
        m_pluginsTable->setItem(i, 2, new QTableWidgetItem(p.id));
        m_pluginsTable->setItem(i, 3, new QTableWidgetItem(status));
        m_pluginsTable->setItem(i, 4, new QTableWidgetItem(p.binaryPath));
    }
    m_pluginsTable->resizeColumnsToContents();

    QStringList bl = m_host->blacklist().values();
    std::sort(bl.begin(), bl.end());
    m_blacklistList->clear();
    m_blacklistList->addItems(bl);

    m_summaryLabel->setText(
        QStringLiteral("検出: %1 件 (ロード成功: %2 件)  |  ブラックリスト: %3 件")
            .arg(plugins.size())
            .arg(loadedCount)
            .arg(bl.size()));

    if (m_chainStatusLabel) {
        const auto st = extplugin::ExternalPluginChainManager::instance().state();
        int ofxCount = 0;
        for (const auto &v : st.ofxClipChains) ofxCount += v.size();
        int vstCount = 0;
        for (const auto &v : st.vst3TrackChains) vstCount += v.size();
        m_chainStatusLabel->setText(
            QStringLiteral("本番チェーン: OpenFX %1 スロット / VST3 %2 スロット")
                .arg(ofxCount).arg(vstCount));
    }
}

bool ExternalPluginHostDialog::assignOfxToClip(const QString &clipKey, const QString &pluginName,
                                               const QVector<double> &params)
{
    if (clipKey.isEmpty() || pluginName.isEmpty())
        return false;
    extplugin::OfxClipPluginSlot slot;
    slot.pluginName = pluginName;
    slot.params = params;
    slot.enabled = true;
    extplugin::ExternalPluginChainManager::instance().addOfxSlot(clipKey, slot);
    refreshUi();
    return true;
}

bool ExternalPluginHostDialog::assignVst3ToTrack(int trackIdx, const QString &pluginId,
                                                 const QString &pluginName,
                                                 const QVector<double> &params)
{
    if (trackIdx < 0 || pluginId.isEmpty())
        return false;
    extplugin::Vst3TrackPluginSlot slot;
    slot.pluginId = pluginId;
    slot.pluginName = pluginName;
    slot.params = params;
    slot.enabled = true;
    extplugin::ExternalPluginChainManager::instance().addVst3Slot(trackIdx, slot);
    refreshUi();
    return true;
}

int ExternalPluginHostDialog::activeChainCount() const
{
    const auto st = extplugin::ExternalPluginChainManager::instance().state();
    int total = 0;
    for (const auto &v : st.ofxClipChains) total += v.size();
    for (const auto &v : st.vst3TrackChains) total += v.size();
    return total;
}

void ExternalPluginHostDialog::onAssignSelectedPlugin()
{
    if (!m_pluginsTable || m_pluginsTable->currentRow() < 0)
        return;
    const int row = m_pluginsTable->currentRow();
    const QString fmt = m_pluginsTable->item(row, 0) ? m_pluginsTable->item(row, 0)->text() : QString();
    const QString name = m_pluginsTable->item(row, 1) ? m_pluginsTable->item(row, 1)->text() : QString();
    const QString id = m_pluginsTable->item(row, 2) ? m_pluginsTable->item(row, 2)->text() : QString();
    if (fmt == QLatin1String("OpenFX")) {
        assignOfxToClip(QStringLiteral("default_clip"), name);
    } else if (fmt == QLatin1String("VST3")) {
        assignVst3ToTrack(0, id, name);
    }
}

void ExternalPluginHostDialog::onClearAllChains()
{
    extplugin::ExternalPluginChainManager::instance().setState(extplugin::ExternalPluginProjectState{});
    refreshUi();
}

int ExternalPluginHostDialog::scanSystemVst3()
{
    const QStringList bundles = vst3com::discoverSystemVst3Bundles();
    if (m_systemVst3List) {
        m_systemVst3List->clear();
        m_systemVst3List->addItems(bundles);
    }
    return bundles.size();
}

int ExternalPluginHostDialog::systemVst3RowCount() const
{
    return m_systemVst3List ? m_systemVst3List->count() : 0;
}

int ExternalPluginHostDialog::loadOfxFullBundle(const QString &binaryPath, QString *errorOut)
{
    if (binaryPath.trimmed().isEmpty())
        return 0;
    const auto loaded = ofxfull::loadOfxFullBundleBinary(binaryPath.trimmed(), true, errorOut);
    refreshUi();
    return loaded.size();
}

bool ExternalPluginHostDialog::openVst3EditorDialog(vst3com::Vst3ComPluginHost *comHost,
                                                    bool modal, QString *errorOut)
{
    if (!comHost || !comHost->isLoaded()) {
        if (errorOut) *errorOut = QStringLiteral("VST3 COM host is not loaded");
        return false;
    }
    vst3com::Vst3EditorDialog dlg(comHost, this);
    if (!dlg.attachView(errorOut))
        return false;
    if (modal) {
        dlg.exec();
    } else {
        dlg.detachView();
    }
    return true;
}

void ExternalPluginHostDialog::onScanSystemVst3()
{
    scanSystemVst3();
}

void ExternalPluginHostDialog::onOpenSelectedVst3Gui()
{
    if (!m_systemVst3List || !m_systemVst3List->currentItem())
        return;
    const QString path = m_systemVst3List->currentItem()->text();
    vst3com::Vst3ComPluginHost comHost;
    QString err;
    if (!comHost.loadModule(path, 0, &err)) {
        QMessageBox::warning(this, QStringLiteral("VST3 ロード失敗"), err);
        return;
    }
    comHost.setupAndActivate(48000.0, 512);
    if (!openVst3EditorDialog(&comHost, true, &err)) {
        QMessageBox::warning(this, QStringLiteral("VST3 エディタ表示失敗"), err);
    }
}

void ExternalPluginHostDialog::onLoadOfxFullBundleClicked()
{
    const QString path = QFileDialog::getOpenFileName(
        this,
        QStringLiteral("OpenFX 1.4 プラグインを選択"),
        QString(),
        QStringLiteral("OpenFX (*.ofx *.dll);;All Files (*)"));
    if (path.isEmpty())
        return;
    QString err;
    const int n = loadOfxFullBundle(path, &err);
    if (n <= 0) {
        QMessageBox::warning(this, QStringLiteral("OpenFX 1.4 読込失敗"),
                             err.isEmpty() ? QStringLiteral("プラグインが見つかりませんでした。") : err);
    }
}

void ExternalPluginHostDialog::onBrowseDir()
{
    const QString dir = QFileDialog::getExistingDirectory(
        this, QStringLiteral("プラグインフォルダを選択"), m_dirEdit->text());
    if (!dir.isEmpty())
        m_dirEdit->setText(dir);
}

void ExternalPluginHostDialog::onScanClicked()
{
    const QString dir = m_dirEdit->text().trimmed();
    if (dir.isEmpty()) {
        QMessageBox::information(this, QStringLiteral("外部プラグインスキャン"),
                                 QStringLiteral("スキャン対象のフォルダを指定してください。"));
        return;
    }
    scanDirectoryPath(dir, true);
}

void ExternalPluginHostDialog::onClearBlacklist()
{
    clearBlacklist();
}

void ExternalPluginHostDialog::onSaveBlacklist()
{
    const QString path = QFileDialog::getSaveFileName(
        this,
        QStringLiteral("ブラックリストを保存"),
        QStringLiteral("plugin_blacklist.json"),
        QStringLiteral("JSON (*.json)"));
    if (path.isEmpty())
        return;
    if (!saveBlacklistFile(path)) {
        QMessageBox::warning(this, QStringLiteral("保存失敗"),
                             QStringLiteral("ブラックリストの保存に失敗しました。"));
    }
}

void ExternalPluginHostDialog::onLoadBlacklist()
{
    const QString path = QFileDialog::getOpenFileName(
        this,
        QStringLiteral("ブラックリストを読込"),
        QString(),
        QStringLiteral("JSON (*.json)"));
    if (path.isEmpty())
        return;
    if (!loadBlacklistFile(path)) {
        QMessageBox::warning(this, QStringLiteral("読込失敗"),
                             QStringLiteral("ブラックリストの読込に失敗しました。"));
    }
}
