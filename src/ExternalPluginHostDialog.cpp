#include "ExternalPluginHostDialog.h"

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
