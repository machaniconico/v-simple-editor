#include "OutOfProcessPluginScanner.h"
#include "Vst3ComHost.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QThread>

#include <cstdlib>
#include <iostream>

namespace vst3com {

namespace {

constexpr const char *kProbePrefix = "PLUGIN_PROBE_JSON:";

QJsonObject recordToJson(const PluginScanRecord &r)
{
    return QJsonObject{
        {QStringLiteral("path"), r.path},
        {QStringLiteral("format"), r.format},
        {QStringLiteral("status"), pluginScanStatusToString(r.status)},
        {QStringLiteral("pluginName"), r.pluginName},
        {QStringLiteral("vendor"), r.vendor},
        {QStringLiteral("classCount"), r.classCount},
        {QStringLiteral("fileSize"), r.fileSize},
        {QStringLiteral("mtimeMs"), r.mtimeMs},
        {QStringLiteral("elapsedMs"), r.elapsedMs},
        {QStringLiteral("error"), r.error}
    };
}

PluginScanRecord recordFromJson(const QJsonObject &o)
{
    PluginScanRecord r;
    r.path = o.value(QStringLiteral("path")).toString();
    r.format = o.value(QStringLiteral("format")).toString();
    r.status = pluginScanStatusFromString(o.value(QStringLiteral("status")).toString());
    r.pluginName = o.value(QStringLiteral("pluginName")).toString();
    r.vendor = o.value(QStringLiteral("vendor")).toString();
    r.classCount = o.value(QStringLiteral("classCount")).toInt();
    r.fileSize = static_cast<qint64>(o.value(QStringLiteral("fileSize")).toDouble());
    r.mtimeMs = static_cast<qint64>(o.value(QStringLiteral("mtimeMs")).toDouble());
    r.elapsedMs = o.value(QStringLiteral("elapsedMs")).toInt();
    r.error = o.value(QStringLiteral("error")).toString();
    return r;
}

QString normalizeCacheKey(const QString &path)
{
    if (path.startsWith(QStringLiteral("__TEST_")))
        return path;
    return QDir::cleanPath(path).toLower();
}

} // namespace

QString pluginScanStatusToString(PluginScanStatus st)
{
    switch (st) {
    case PluginScanStatus::Ok:           return QStringLiteral("ok");
    case PluginScanStatus::Pe64SafeOnly: return QStringLiteral("pe64_safe");
    case PluginScanStatus::Timeout:      return QStringLiteral("timeout");
    case PluginScanStatus::Crashed:      return QStringLiteral("crashed");
    case PluginScanStatus::Invalid:      return QStringLiteral("invalid");
    }
    return QStringLiteral("invalid");
}

PluginScanStatus pluginScanStatusFromString(const QString &s)
{
    const QString k = s.trimmed().toLower();
    if (k == QStringLiteral("ok"))        return PluginScanStatus::Ok;
    if (k == QStringLiteral("pe64_safe")) return PluginScanStatus::Pe64SafeOnly;
    if (k == QStringLiteral("timeout"))   return PluginScanStatus::Timeout;
    if (k == QStringLiteral("crashed"))   return PluginScanStatus::Crashed;
    return PluginScanStatus::Invalid;
}

OutOfProcessPluginScanner::OutOfProcessPluginScanner(const QString &cacheFilePath,
                                                     const QString &workerExePath)
    : m_cacheFilePath(cacheFilePath)
    , m_workerExePath(workerExePath)
{
}

bool OutOfProcessPluginScanner::loadCache()
{
    m_cache.clear();
    if (m_cacheFilePath.isEmpty())
        return false;
    QFile f(m_cacheFilePath);
    if (!f.open(QIODevice::ReadOnly))
        return false;
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll());
    if (!doc.isObject())
        return false;
    const QJsonArray arr = doc.object().value(QStringLiteral("plugins")).toArray();
    for (const QJsonValue &v : arr) {
        if (!v.isObject())
            continue;
        const PluginScanRecord r = recordFromJson(v.toObject());
        if (!r.path.isEmpty())
            m_cache.insert(normalizeCacheKey(r.path), r);
    }
    return true;
}

bool OutOfProcessPluginScanner::saveCache() const
{
    if (m_cacheFilePath.isEmpty())
        return false;
    QDir().mkpath(QFileInfo(m_cacheFilePath).absolutePath());
    QJsonArray arr;
    for (auto it = m_cache.cbegin(); it != m_cache.cend(); ++it)
        arr.append(recordToJson(it.value()));
    QJsonObject root{
        {QStringLiteral("version"), 1},
        {QStringLiteral("updatedUtc"), QDateTime::currentDateTimeUtc().toString(Qt::ISODate)},
        {QStringLiteral("plugins"), arr}
    };
    QFile f(m_cacheFilePath);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return false;
    f.write(QJsonDocument(root).toJson(QJsonDocument::Indented));
    return true;
}

void OutOfProcessPluginScanner::clearCache()
{
    m_cache.clear();
    if (!m_cacheFilePath.isEmpty())
        QFile::remove(m_cacheFilePath);
}

bool OutOfProcessPluginScanner::hasCachedRecord(const QString &pluginPath) const
{
    return m_cache.contains(normalizeCacheKey(pluginPath));
}

QVector<PluginScanRecord> OutOfProcessPluginScanner::allRecords() const
{
    QVector<PluginScanRecord> out;
    out.reserve(m_cache.size());
    for (auto it = m_cache.cbegin(); it != m_cache.cend(); ++it)
        out.append(it.value());
    return out;
}

QVector<PluginScanRecord> OutOfProcessPluginScanner::quarantinedPlugins() const
{
    QVector<PluginScanRecord> out;
    for (auto it = m_cache.cbegin(); it != m_cache.cend(); ++it) {
        if (it.value().isQuarantined())
            out.append(it.value());
    }
    return out;
}

PluginScanRecord OutOfProcessPluginScanner::scanPlugin(const QString &pluginPath,
                                                       int timeoutMs,
                                                       bool forceRescan,
                                                       bool deepLoadInWorker)
{
    const QString key = normalizeCacheKey(pluginPath);
    const bool isSyntheticTest = pluginPath.startsWith(QStringLiteral("__TEST_"));
    const QString resolved = isSyntheticTest ? pluginPath : resolveVst3BinaryPath(pluginPath);
    QFileInfo fi(resolved);
    const qint64 curSize = (!isSyntheticTest && fi.exists()) ? fi.size() : 0;
    const qint64 curMtime = (!isSyntheticTest && fi.exists()) ? fi.lastModified().toMSecsSinceEpoch() : 0;

    if (!forceRescan && m_cache.contains(key)) {
        const PluginScanRecord cached = m_cache.value(key);
        if (isSyntheticTest || (cached.fileSize == curSize && cached.mtimeMs == curMtime))
            return cached;
    }

    PluginScanRecord rec;
    rec.path = pluginPath;
    rec.format = pluginPath.endsWith(QStringLiteral(".ofx"), Qt::CaseInsensitive)
        ? QStringLiteral("OFX") : QStringLiteral("VST3");
    rec.fileSize = curSize;
    rec.mtimeMs = curMtime;

    const QString workerExe = m_workerExePath.isEmpty()
        ? QCoreApplication::applicationFilePath()
        : m_workerExePath;

    if (workerExe.isEmpty() || !QFileInfo::exists(workerExe)) {
        rec.status = PluginScanStatus::Invalid;
        rec.error = QStringLiteral("Worker executable not found: %1").arg(workerExe);
        m_cache.insert(key, rec);
        saveCache();
        return rec;
    }

    QElapsedTimer timer;
    timer.start();

    QProcess proc;
    proc.setProgram(workerExe);
    proc.setArguments({
        QStringLiteral("--probe-plugin=") + pluginPath,
        deepLoadInWorker ? QStringLiteral("--probe-deep=1") : QStringLiteral("--probe-deep=0")
    });
    proc.start();

    if (!proc.waitForStarted(3000)) {
        rec.status = PluginScanStatus::Invalid;
        rec.elapsedMs = static_cast<int>(timer.elapsed());
        rec.error = QStringLiteral("Failed to start plugin probe worker: %1").arg(proc.errorString());
        m_cache.insert(key, rec);
        saveCache();
        return rec;
    }

    const bool finished = proc.waitForFinished(qMax(100, timeoutMs));
    rec.elapsedMs = static_cast<int>(timer.elapsed());

    if (!finished) {
        proc.kill();
        proc.waitForFinished(1500);
        rec.status = PluginScanStatus::Timeout;
        rec.error = QStringLiteral("Plugin probe timed out after %1 ms (quarantined)").arg(timeoutMs);
        m_cache.insert(key, rec);
        saveCache();
        return rec;
    }

    if (proc.exitStatus() == QProcess::CrashExit || proc.exitCode() == 139 || proc.exitCode() == -1073741819) {
        rec.status = PluginScanStatus::Crashed;
        rec.error = QStringLiteral("Plugin probe worker crashed (exit=%1, quarantined)").arg(proc.exitCode());
        m_cache.insert(key, rec);
        saveCache();
        return rec;
    }

    const QByteArray stdoutData = proc.readAllStandardOutput();
    const QList<QByteArray> lines = stdoutData.split('\n');
    bool parsed = false;
    for (const QByteArray &rawLine : lines) {
        const QByteArray line = rawLine.trimmed();
        if (line.startsWith(kProbePrefix)) {
            const QByteArray jsonBytes = line.mid(static_cast<int>(std::strlen(kProbePrefix)));
            const QJsonDocument doc = QJsonDocument::fromJson(jsonBytes);
            if (doc.isObject()) {
                PluginScanRecord wRec = recordFromJson(doc.object());
                wRec.path = pluginPath;
                wRec.fileSize = curSize;
                wRec.mtimeMs = curMtime;
                wRec.elapsedMs = rec.elapsedMs;
                rec = wRec;
                parsed = true;
                break;
            }
        }
    }

    if (!parsed) {
        rec.status = PluginScanStatus::Crashed;
        rec.error = QStringLiteral("Worker exited (code=%1) without probe payload (quarantined)").arg(proc.exitCode());
    }

    m_cache.insert(key, rec);
    saveCache();
    return rec;
}

QVector<PluginScanRecord> OutOfProcessPluginScanner::scanSystemVst3(int timeoutMs,
                                                                    bool forceRescan,
                                                                    bool deepLoadInWorker)
{
    QVector<PluginScanRecord> results;
    const QStringList bundles = discoverSystemVst3Bundles();
    results.reserve(bundles.size());
    for (const QString &b : bundles)
        results.append(scanPlugin(b, timeoutMs, forceRescan, deepLoadInWorker));
    return results;
}

std::optional<int> dispatchPluginProbePreQApplication(int argc, char *argv[])
{
    QString targetPath;
    bool deepLoad = false;
    for (int i = 1; i < argc; ++i) {
        const QString arg = QString::fromLocal8Bit(argv[i]);
        if (arg.startsWith(QStringLiteral("--probe-plugin=")))
            targetPath = arg.mid(QStringLiteral("--probe-plugin=").size());
        else if (arg == QStringLiteral("--probe-deep=1"))
            deepLoad = true;
    }
    if (targetPath.isEmpty())
        return std::nullopt;

    // Deterministic fault-injection hooks for selftesting timeout kill & crash quarantine
    if (targetPath == QStringLiteral("__TEST_HANG__")) {
        QThread::msleep(60000);
        return 0;
    }
    if (targetPath == QStringLiteral("__TEST_CRASH__")) {
        std::_Exit(139);
    }

    PluginScanRecord rec;
    rec.path = targetPath;
    rec.format = targetPath.endsWith(QStringLiteral(".ofx"), Qt::CaseInsensitive)
        ? QStringLiteral("OFX") : QStringLiteral("VST3");

    const auto safeRes = probeVst3BinarySafe(targetPath);
    if (!safeRes.validBinary || !safeRes.isPe64) {
        rec.status = PluginScanStatus::Invalid;
        rec.error = safeRes.error.isEmpty() ? QStringLiteral("Not a valid 64-bit PE plugin binary") : safeRes.error;
    } else {
        rec.pluginName = safeRes.moduleName;
        rec.vendor = safeRes.vendor;
        rec.classCount = safeRes.declaredClassCount;
        rec.status = PluginScanStatus::Pe64SafeOnly;

        if (deepLoad) {
            Vst3ComPluginHost host;
            QString err;
            if (host.loadModule(safeRes.resolvedBinaryPath, 0, &err)) {
                rec.status = PluginScanStatus::Ok;
                rec.pluginName = host.pluginName();
                rec.vendor = host.vendorName();
                rec.classCount = host.classes().size();
                host.unload();
            } else {
                rec.error = err;
            }
        }
    }

    const QByteArray payload = QJsonDocument(recordToJson(rec)).toJson(QJsonDocument::Compact);
    std::cout << kProbePrefix << payload.constData() << std::endl;
    return 0;
}

} // namespace vst3com
