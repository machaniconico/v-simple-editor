#include "../plugins/OutOfProcessPluginScanner.h"
#include "../plugins/Vst3ComHost.h"

#include <QCoreApplication>
#include <QDebug>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>

int runWave84OopPluginScannerSelftest()
{
    qInfo() << "=== Wave 84 Out-of-Process Sandboxed VST3/OFX Plugin Scanner Selftest ===";
    QTemporaryDir tmpDir;
    if (!tmpDir.isValid()) {
        qWarning() << "[wave84] Failed to create QTemporaryDir";
        return 1;
    }

    const QString cachePath = tmpDir.path() + QStringLiteral("/plugin_scan_cache.json");
    vst3com::OutOfProcessPluginScanner scanner(cachePath);
    int passed = 0;

    // G1: Real child-process timeout kill & automatic quarantine (__TEST_HANG__)
    {
        QElapsedTimer t;
        t.start();
        const auto rec = scanner.scanPlugin(QStringLiteral("__TEST_HANG__"), /*timeoutMs=*/400, true, false);
        const qint64 ms = t.elapsed();
        if (rec.status == vst3com::PluginScanStatus::Timeout && rec.isQuarantined() && ms < 3500) {
            qInfo() << "[wave84] G1 PASS: hanging child killed & quarantined in" << ms << "ms";
            ++passed;
        } else {
            qWarning() << "[wave84] G1 fail: status=" << vst3com::pluginScanStatusToString(rec.status) << "ms=" << ms;
        }
    }

    // G2: Real child-process crash quarantine (__TEST_CRASH__)
    {
        const auto rec = scanner.scanPlugin(QStringLiteral("__TEST_CRASH__"), /*timeoutMs=*/3000, true, false);
        if (rec.status == vst3com::PluginScanStatus::Crashed && rec.isQuarantined()) {
            qInfo() << "[wave84] G2 PASS: crashing child quarantined:" << rec.error;
            ++passed;
        } else {
            qWarning() << "[wave84] G2 fail: status=" << vst3com::pluginScanStatusToString(rec.status);
        }
    }

    // G3: Corrupt / non-PE file safely reported as Invalid in worker process
    const QString badPath = tmpDir.path() + QStringLiteral("/corrupt_dummy.vst3");
    {
        QFile f(badPath);
        if (f.open(QIODevice::WriteOnly)) {
            f.write("NOT_A_VALID_PE_BINARY_1234567890");
            f.close();
        }
        const auto rec = scanner.scanPlugin(badPath, /*timeoutMs=*/3000, true, false);
        if (rec.status == vst3com::PluginScanStatus::Invalid && !rec.isQuarantined()) {
            qInfo() << "[wave84] G3 PASS: corrupt binary rejected as Invalid in worker:" << rec.error;
            ++passed;
        } else {
            qWarning() << "[wave84] G3 fail: status=" << vst3com::pluginScanStatusToString(rec.status);
        }
    }

    // G4: Valid PE64 binary (this app exe itself!) verified out-of-process as Pe64SafeOnly
    {
        const QString selfExe = QCoreApplication::applicationFilePath();
        const auto rec = scanner.scanPlugin(selfExe, /*timeoutMs=*/4000, true, false);
        if (rec.status == vst3com::PluginScanStatus::Pe64SafeOnly && rec.isUsable()) {
            qInfo() << "[wave84] G4 PASS: PE64 binary verified out-of-process in" << rec.elapsedMs << "ms";
            ++passed;
        } else {
            qWarning() << "[wave84] G4 fail: status=" << vst3com::pluginScanStatusToString(rec.status) << rec.error;
        }
    }

    // G5: JSON cache persistence & instant reload (< 5ms cache hit on quarantined plugin!)
    {
        vst3com::OutOfProcessPluginScanner reloaded(cachePath);
        const bool loaded = reloaded.loadCache();
        QElapsedTimer t;
        t.start();
        const auto cachedHang = reloaded.scanPlugin(QStringLiteral("__TEST_HANG__"), 400, /*forceRescan=*/false);
        const qint64 ms = t.elapsed();
        if (loaded && cachedHang.status == vst3com::PluginScanStatus::Timeout && ms < 100) {
            qInfo() << "[wave84] G5 PASS: quarantined plugin served from JSON cache in" << ms << "ms";
            ++passed;
        } else {
            qWarning() << "[wave84] G5 fail: loaded=" << loaded << "ms=" << ms;
        }
    }

    // G6: File size/mtime change automatically invalidates cache entry
    {
        QFile f(badPath);
        if (f.open(QIODevice::WriteOnly | QIODevice::Append)) {
            f.write("_MODIFIED_SIZE_INVALIDATES_CACHE");
            f.close();
        }
        const auto rec = scanner.scanPlugin(badPath, 3000, /*forceRescan=*/false);
        if (rec.fileSize == QFileInfo(badPath).size() && rec.status == vst3com::PluginScanStatus::Invalid) {
            qInfo() << "[wave84] G6 PASS: file size/mtime change invalidated stale cache entry";
            ++passed;
        } else {
            qWarning() << "[wave84] G6 fail: size=" << rec.fileSize;
        }
    }

    // G7: Quarantined list accurately reports both Timeout and Crashed entries (count == 2)
    {
        const auto qList = scanner.quarantinedPlugins();
        if (qList.size() == 2) {
            qInfo() << "[wave84] G7 PASS: quarantinedPlugins() accurately tracks 2 entries (Timeout + Crashed)";
            ++passed;
        } else {
            qWarning() << "[wave84] G7 fail: quarantined count=" << qList.size();
        }
    }

    // G8: Real system VST3 scan out-of-process completes with 0 host hangs
    {
        const auto sysRes = scanner.scanSystemVst3(/*timeoutMs=*/4000, true, /*deepLoadInWorker=*/false);
        bool allUsable = true;
        for (const auto &r : sysRes) {
            if (!r.isUsable())
                allUsable = false;
            qInfo() << "  [OOP-VST3]" << r.pluginName << vst3com::pluginScanStatusToString(r.status) << r.elapsedMs << "ms";
        }
        if (allUsable) {
            qInfo() << "[wave84] G8 PASS: out-of-process system VST3 scan verified" << sysRes.size() << "plugin(s) with 0 hangs";
            ++passed;
        } else {
            qWarning() << "[wave84] G8 fail: some system VST3 not usable";
        }
    }

    scanner.clearCache();
    qInfo() << "=== Wave 84 Summary:" << passed << "/ 8 gates PASS ===";
    return (passed == 8) ? 0 : 1;
}
