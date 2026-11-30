#pragma once

#include <QDialog>
#include "ExternalPluginHost.h"

class QLabel;
class QLineEdit;
class QListWidget;
class QTableWidget;

class ExternalPluginHostDialog : public QDialog
{
    Q_OBJECT

public:
    explicit ExternalPluginHostDialog(extplugin::ExternalPluginHost *host,
                                      QWidget *parent = nullptr);

    int scanDirectoryPath(const QString &dirPath, bool registerInRegistry = true);
    void clearBlacklist();
    bool saveBlacklistFile(const QString &jsonPath) const;
    bool loadBlacklistFile(const QString &jsonPath);

    int discoveredRowCount() const;
    int blacklistRowCount() const;

    void refreshUi();

private slots:
    void onBrowseDir();
    void onScanClicked();
    void onClearBlacklist();
    void onSaveBlacklist();
    void onLoadBlacklist();

private:
    extplugin::ExternalPluginHost *m_host = nullptr;
    QLineEdit *m_dirEdit = nullptr;
    QLabel *m_summaryLabel = nullptr;
    QTableWidget *m_pluginsTable = nullptr;
    QListWidget *m_blacklistList = nullptr;
};
