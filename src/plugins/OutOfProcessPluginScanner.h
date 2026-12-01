#pragma once

#include <QHash>
#include <QString>
#include <QVector>
#include <optional>

namespace vst3com {

enum class PluginScanStatus {
    Ok = 0,
    Pe64SafeOnly = 1,
    Timeout = 2,
    Crashed = 3,
    Invalid = 4
};

QString pluginScanStatusToString(PluginScanStatus st);
PluginScanStatus pluginScanStatusFromString(const QString &s);

struct PluginScanRecord {
    QString path;
    QString format; // "VST3" or "OFX"
    PluginScanStatus status = PluginScanStatus::Invalid;
    QString pluginName;
    QString vendor;
    int classCount = 0;
    qint64 fileSize = 0;
    qint64 mtimeMs = 0;
    int elapsedMs = 0;
    QString error;

    bool isUsable() const { return status == PluginScanStatus::Ok || status == PluginScanStatus::Pe64SafeOnly; }
    bool isQuarantined() const { return status == PluginScanStatus::Timeout || status == PluginScanStatus::Crashed; }
};

// Out-of-process sandboxed VST3/OFX scanner with hard timeout kill, crash quarantine,
// and mtime/size-validated JSON blacklist cache (prevents DRM/iLok hangs from freezing the host).
class OutOfProcessPluginScanner
{
public:
    explicit OutOfProcessPluginScanner(const QString &cacheFilePath = QString(),
                                       const QString &workerExePath = QString());

    bool loadCache();
    bool saveCache() const;
    void clearCache();

    PluginScanRecord scanPlugin(const QString &pluginPath,
                                int timeoutMs = 4000,
                                bool forceRescan = false,
                                bool deepLoadInWorker = false);

    QVector<PluginScanRecord> scanSystemVst3(int timeoutMs = 4000,
                                             bool forceRescan = false,
                                             bool deepLoadInWorker = false);

    QVector<PluginScanRecord> allRecords() const;
    QVector<PluginScanRecord> quarantinedPlugins() const;
    bool hasCachedRecord(const QString &pluginPath) const;

private:
    QString m_cacheFilePath;
    QString m_workerExePath;
    QHash<QString, PluginScanRecord> m_cache;
};

// Pre-QApplication CLI dispatcher for `--probe-plugin=<path>` worker mode.
std::optional<int> dispatchPluginProbePreQApplication(int argc, char *argv[]);

} // namespace vst3com
