#pragma once

#include <QDialog>
#include "ExternalPluginHost.h"

namespace vst3com {
class Vst3ComPluginHost;
}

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

    // Wave 54: Production OFX/VST3 chain management
    bool assignOfxToClip(const QString &clipKey, const QString &pluginName,
                         const QVector<double> &params = {});
    bool assignVst3ToTrack(int trackIdx, const QString &pluginId, const QString &pluginName,
                           const QVector<double> &params = {});
    int activeChainCount() const;

    // Wave 62: Full OpenFX 1.4 Suite & VST3 COM + HWND GUI integration
    int scanSystemVst3();
    int systemVst3RowCount() const;
    int loadOfxFullBundle(const QString &binaryPath, QString *errorOut = nullptr);
    bool openVst3EditorDialog(vst3com::Vst3ComPluginHost *comHost, bool modal = false,
                              QString *errorOut = nullptr);

    void refreshUi();

private slots:
    void onBrowseDir();
    void onScanClicked();
    void onClearBlacklist();
    void onSaveBlacklist();
    void onLoadBlacklist();
    void onAssignSelectedPlugin();
    void onClearAllChains();
    void onScanSystemVst3();
    void onOpenSelectedVst3Gui();
    void onLoadOfxFullBundleClicked();

private:
    extplugin::ExternalPluginHost *m_host = nullptr;
    QLineEdit *m_dirEdit = nullptr;
    QLabel *m_summaryLabel = nullptr;
    QLabel *m_chainStatusLabel = nullptr;
    QTableWidget *m_pluginsTable = nullptr;
    QListWidget *m_systemVst3List = nullptr;
    QListWidget *m_blacklistList = nullptr;
};
