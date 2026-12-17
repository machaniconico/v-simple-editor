#include "ProxyManager.h"
#include "ProxyTranscoder.h"

#include "libavcore/Probe.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <optional>
#include <utility>

#include <QCoreApplication>
#include <QWaitCondition>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QStandardPaths>
#include <QCryptographicHash>
#include <QDirIterator>
#include <QRegularExpression>
#include <QTextStream>
#include <QSettings>
#include <QMutex>
#include <QMutexLocker>
#include <QMetaObject>

namespace ProxyTranscoder {
QString automaticEncoderForFingerprint();
ProxyTranscodeResult transcodeWithEncoder(const ProxyTranscodeJob &job,
                                          const ProxyTranscodeOptions &options,
                                          const QString &encoderOverride);
}

namespace {
// proxyDir() used to QSettings + QFileInfo + isDir() on every call, which
// landed in hot paths (proxyFilePath → getProxyPath at preview time). The
// revision counter is bumped by setProxyStorageDir(); proxyDir() can then
// short-circuit to the cached value while the revision is unchanged.
// std::atomic so a future worker thread that touches paths can't see a
// torn revision read.
std::atomic<int> g_proxyDirRevision{0};
QString g_cachedProxyDir;
int g_cachedProxyDirRevision = -1;
// Guards both g_cachedProxyDir and g_cachedProxyDirRevision. The QString
// itself is implicitly-shared so a concurrent read while another thread
// reassigns it would touch its refcount unsafely (Gemini review,
// 2026-04-25). proxyDir() is static so we can't rely on instance-level
// scheduling — defend at the data instead.
QMutex g_proxyDirMutex;

// A custom storage directory may also contain original footage. Only sweep
// SHA-1 proxy names (legacy or fingerprinted) and their temporary outputs.
QStringList proxyFiles(bool partsOnly)
{
    static const QRegularExpression name(
        QStringLiteral(R"(^[0-9a-f]{40}(-[0-9a-f]{8})?\.mp4(\.part-.+)?$)"));
    QStringList files;
    QDirIterator it(ProxyManager::proxyDir(), QDir::Files | QDir::NoSymLinks);
    while (it.hasNext()) {
        const QString path = it.next();
        const auto match = name.match(it.fileName());
        if (match.hasMatch() && (!partsOnly || match.capturedStart(2) >= 0))
            files.append(path);
    }
    return files;
}

bool writeProxyIndex(const QString &path, const QByteArray &data)
{
    QFile tmp(path + QStringLiteral(".tmp-") + QString::number(QCoreApplication::applicationPid()));
    if (!tmp.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    const bool written = tmp.write(data) == data.size() && tmp.flush();
    tmp.close();
    if (written && ProxyTranscoder::atomicReplace(tmp.fileName(), path)) return true;
    tmp.remove();
    return false;
}

}

// Already running decoders keep their state when playback starts. Excess
// jobs sleep at the next cancellation checkpoint without queuing more frames.
struct ProxyManager::PlaybackGate {
    QMutex mutex;
    QWaitCondition resumed;
    bool paused = false;

    void setPaused(bool pause)
    {
        QMutexLocker lock(&mutex);
        paused = pause;
        if (!paused) resumed.wakeAll();
    }

    bool waitUntilRunnable(const std::atomic_bool &cancelled)
    {
        QMutexLocker lock(&mutex);
        while (paused && !cancelled.load()) resumed.wait(&mutex);
        return cancelled.load();
    }
};

void ProxyManager::ActiveJob::cancel() const
{
    cancelToken->store(true);
    gate->setPaused(false);
}

ProxyManager &ProxyManager::instance()
{
    static ProxyManager mgr;
    return mgr;
}

ProxyManager::ProxyManager()
{
    QDir().mkpath(proxyDir());
    QSettings prefs("VSimpleEditor", "Preferences");
    m_encoderOverride = prefs.value("proxyEncoderOverride").toString();
    int presetInt = prefs.value("proxyQualityPreset",
                                static_cast<int>(QualityPreset::Medium)).toInt();
    if (presetInt < 0 || presetInt > 2)
        presetInt = static_cast<int>(QualityPreset::Medium);
    m_qualityPreset = static_cast<QualityPreset>(presetInt);
    loadIndex();
}

void ProxyManager::setEncoderOverride(const QString &name)
{
    m_encoderOverride = name;
    QSettings prefs("VSimpleEditor", "Preferences");
    prefs.setValue("proxyEncoderOverride", name);
}

void ProxyManager::setQualityPreset(QualityPreset preset)
{
    m_qualityPreset = preset;
    QSettings prefs("VSimpleEditor", "Preferences");
    prefs.setValue("proxyQualityPreset", static_cast<int>(preset));
}

QString ProxyManager::computeConfigFingerprint(const ProxyConfig &cfg,
                                               const QString &encoder,
                                               QualityPreset preset)
{
    const char *presetTag = (preset == QualityPreset::High) ? "H"
                          : (preset == QualityPreset::Low)  ? "L" : "M";
    return QString("v2|%1|%2|%3x%4").arg(encoder, QString(presetTag),
                                       QString::number(cfg.proxyWidth),
                                       QString::number(cfg.proxyHeight));
}

ProxyManager::~ProxyManager()
{
    for (const auto &job : std::as_const(m_activeJobs))
        job.cancel();
    for (const auto &job : std::as_const(m_activeJobs)) {
        job.thread->wait();
        delete job.thread;
    }
}

void ProxyManager::setConfig(const ProxyConfig &config)
{
    m_config = config;
}

bool ProxyManager::enqueueProxy(const QString &path)
{
    if (!QFile::exists(path))
        return false;

    const QString key = normalizePath(path);
    if (key.isEmpty() || m_queue.contains(key))
        return false;
    auto active = m_activeJobs.find(key);
    if (active != m_activeJobs.end()) {
        if (active->cancelToken->load()) active->pendingRequeue = true;
        return false;
    }

    const auto it = m_entries.constFind(key);
    if (it != m_entries.constEnd()
        && (it->status == ProxyStatus::Generating
            || (it->status == ProxyStatus::Ready && !isEntryStale(it.value()))))
        return false;

    if (it != m_entries.constEnd() && it->status == ProxyStatus::Ready)
        m_previousEntries.insert(key, it.value());
    ProxyEntry entry;
    entry.originalPath = key;
    entry.proxyPath = proxyFilePath(key);
    entry.proxySize = QSize(m_config.proxyWidth, m_config.proxyHeight);
    entry.status = ProxyStatus::Generating;
    m_entries[key] = entry;

    m_queue.append(key);
    ++m_totalQueued;
    return true;
}

void ProxyManager::generateProxy(const QString &originalFilePath)
{
    if (!enqueueProxy(originalFilePath))
        return;

    processNextInQueue();
}

void ProxyManager::generateAllProxies(const QStringList &filePaths)
{
    for (const auto &path : filePaths)
        enqueueProxy(path);
    processNextInQueue();
}

QString ProxyManager::getProxyPath(const QString &originalPath) const
{
    return getProxyPath(originalPath, false);
}

QString ProxyManager::getProxyPath(const QString &originalPath, bool forceProxy) const
{
    const QString key = normalizePath(originalPath);
    if ((m_proxyMode || forceProxy) && !key.isEmpty() && m_entries.contains(key)) {
        const auto &entry = m_entries[key];
        if (entry.status == ProxyStatus::Ready && !isEntryStale(entry))
            return entry.proxyPath;
    }
    return originalPath;
}

bool ProxyManager::hasProxy(const QString &originalPath) const
{
    const QString key = normalizePath(originalPath);
    if (key.isEmpty() || !m_entries.contains(key))
        return false;
    const auto &entry = m_entries[key];
    return entry.status == ProxyStatus::Ready && !isEntryStale(entry);
}

bool ProxyManager::isGenerating(const QString &originalPath) const
{
    const QString key = normalizePath(originalPath);
    if (key.isEmpty() || !m_entries.contains(key))
        return false;
    return m_entries[key].status == ProxyStatus::Generating;
}

QString ProxyManager::currentEffectiveEncoder() const
{
    if (!m_encoderOverride.isEmpty() && ffmpegHasEncoder(m_encoderOverride))
        return m_encoderOverride;
    return ProxyTranscoder::automaticEncoderForFingerprint();
}

bool ProxyManager::isEntryStale(const ProxyEntry &entry) const
{
    const QFileInfo proxy(entry.proxyPath);
    if (!proxy.isFile() || proxy.size() < 1024)
        return true;
    if (entry.configFingerprint.isEmpty())
        return entry.status == ProxyStatus::Ready;

    const QString currentFp = computeConfigFingerprint(
        m_config, currentEffectiveEncoder(), m_qualityPreset);
    if (entry.configFingerprint != currentFp)
        return true;

    const qint64 srcMtime =
        QFileInfo(entry.originalPath).lastModified().toMSecsSinceEpoch();
    if (entry.sourceMtimeMs > 0 && srcMtime > entry.sourceMtimeMs)
        return true;

    return false;
}

QString ProxyManager::staleReason(const QString &originalPath) const
{
    const QString key = normalizePath(originalPath);
    if (key.isEmpty() || !m_entries.contains(key))
        return QString();
    const ProxyEntry &entry = m_entries[key];
    if (entry.configFingerprint.isEmpty() && entry.status != ProxyStatus::Ready)
        return QString();

    QStringList reasons;
    if (QFileInfo(entry.proxyPath).size() < 1024)
        reasons << QStringLiteral("プロキシが見つからないか破損しています");
    const QString currentFp = computeConfigFingerprint(
        m_config, currentEffectiveEncoder(), m_qualityPreset);
    if (entry.configFingerprint != currentFp)
        reasons << QStringLiteral("設定が変更されました");

    const qint64 srcMtime =
        QFileInfo(entry.originalPath).lastModified().toMSecsSinceEpoch();
    if (entry.sourceMtimeMs > 0 && srcMtime > entry.sourceMtimeMs)
        reasons << QStringLiteral("ソース動画が更新されました");

    return reasons.join(QStringLiteral(" / "));
}

void ProxyManager::setProxyMode(bool enabled)
{
    m_proxyMode = enabled;
}

void ProxyManager::deleteProxy(const QString &originalPath)
{
    const QString key = normalizePath(originalPath);
    if (key.isEmpty() || !m_entries.contains(key))
        return;

    cancelJob(key);
    if (m_activeJobs.contains(key)) {
        const auto job = m_activeJobs.value(key);
        job.thread->wait();
        finishJob(key, job.cancelToken);
    }
    QFile::remove(m_entries.value(key).proxyPath);
    m_entries.remove(key);
    saveIndex();
}

void ProxyManager::deleteAllProxies()
{
    cancelGeneration();
    for (auto it = m_entries.constBegin(); it != m_entries.constEnd(); ++it)
        QFile::remove(it.value().proxyPath);

    m_entries.clear();
    for (const auto &path : proxyFiles(false))
        QFile::remove(path);
    saveIndex();
}

QString ProxyManager::proxyDir()
{
    // User-overridable storage path (US-3). Cache invalidated by
    // setProxyStorageDir() bumping g_proxyDirRevision. Without the cache,
    // every preview frame would pay QSettings + QFileInfo + isDir(), which
    // turned into UI stutter on network-mounted storage (Gemini review,
    // 2026-04-25). proxy_index.json is NOT stored here (see
    // proxyIndexPath()), so swapping storageDir doesn't strand entries.
    const int rev = g_proxyDirRevision.load(std::memory_order_acquire);
    {
        QMutexLocker lock(&g_proxyDirMutex);
        if (rev == g_cachedProxyDirRevision && !g_cachedProxyDir.isEmpty())
            return g_cachedProxyDir;
    }

    QSettings prefs("VSimpleEditor", "Preferences");
    const QString custom = prefs.value("proxyStorageDir").toString();
    QString resolved;
    bool customResolvedOk = false;
    if (!custom.isEmpty()) {
        QFileInfo info(custom);
        if (info.exists() && info.isDir()) {
            resolved = custom;
            customResolvedOk = true;
        }
    }
    if (resolved.isEmpty())
        resolved = QDir::homePath() + "/.veditor/proxies";

    // Don't cache the homePath fallback when the user actually has a
    // custom path configured but it transiently doesn't exist (mid-mkpath,
    // detached drive, etc.) — otherwise we'd pin the fallback for the
    // entire revision and the user's storage would silently stop being
    // honoured even after the directory becomes available again
    // (Gemini v2 review, 2026-04-25).
    const bool safeToCache = custom.isEmpty() || customResolvedOk;
    if (safeToCache) {
        QMutexLocker lock(&g_proxyDirMutex);
        g_cachedProxyDir = resolved;
        g_cachedProxyDirRevision = rev;
    }
    return resolved;
}

void ProxyManager::setProxyStorageDir(const QString &dir)
{
    // Create the target directory BEFORE persisting the setting so that
    // a concurrent proxyDir() can't observe `custom != "" && !exists()`,
    // fall back to the default homePath, and pin that fallback into the
    // cache for the new revision (Gemini v2 review, 2026-04-25). Without
    // this, the user would have to restart or re-open settings before
    // the new path took effect.
    if (!dir.isEmpty())
        QDir().mkpath(dir);

    QSettings prefs("VSimpleEditor", "Preferences");
    prefs.setValue("proxyStorageDir", dir);
    // Release-side bump pairs with the acquire-load in proxyDir(). This
    // only orders the revision counter; the cached QString is separately
    // protected by g_proxyDirMutex.
    g_proxyDirRevision.fetch_add(1, std::memory_order_release);
}

qint64 ProxyManager::diskUsage() const
{
    qint64 total = 0;
    for (const auto &path : proxyFiles(false))
        total += QFileInfo(path).size();
    return total;
}

// --- private ---

QString ProxyManager::normalizePath(const QString &path)
{
    if (path.isEmpty())
        return QString();

    // Deterministic, I/O-free normalisation. Earlier drafts called
    // QFileInfo::canonicalFilePath() but that has two failure modes the
    // multi-LLM review (Gemini, 2026-04-25) flagged as blockers:
    //   1. canonicalFilePath() does a stat() — getting hit on every
    //      preview frame turned proxyDir()'s I/O cache (US-1) into a
    //      no-op for network drives and spun-down disks.
    //   2. canonicalFilePath() returns empty when the file is gone, so
    //      a temporarily-detached external drive would silently rewrite
    //      the m_entries key from canonical to fallback form, losing
    //      the existing entry.
    // Cleaning the path and lowercasing on Windows is enough to collapse
    // `C:\foo.mp4` and `c:/foo.mp4` onto the same key, which is the
    // duplicate-entry case the original Codex review flagged. Symlink
    // resolution is intentionally dropped — it's rare in editing
    // workflows and not worth the I/O regression.
    QString clean = QDir::cleanPath(path);
#ifdef Q_OS_WIN
    clean = clean.toLower();
#endif
    return clean;
}

QString ProxyManager::hashPath(const QString &path) const
{
    QByteArray data = path.toUtf8();
    QByteArray hash = QCryptographicHash::hash(data, QCryptographicHash::Sha1);
    return QString::fromLatin1(hash.toHex());
}

QString ProxyManager::proxyFilePath(const QString &originalPath) const
{
    // Hash the canonicalised key — callers already canonicalise before
    // passing in, but doing it here too keeps the hash stable for any
    // private-only call site that forgets.
    QString hash = hashPath(normalizePath(originalPath));
    const QString fingerprint = computeConfigFingerprint(m_config, currentEffectiveEncoder(),
                                                         m_qualityPreset);
    return proxyDir() + "/" + hash + "-" + hashPath(fingerprint).left(8) + ".mp4";
}

// Returns the canonical path for proxy_index.json, intentionally stored
// OUTSIDE proxyDir(). Rationale (Codex review, 2026-04-25): proxyDir() is
// now user-configurable via QSettings (US-3). If we kept the index inside
// the storage directory, switching the storage path would make the old
// index invisible and every Ready entry would be reported as None. By
// pinning the index to AppLocalDataLocation we keep the registry stable
// across storageDir changes and let proxyPath itself remain absolute.
static QString proxyIndexPath()
{
    QString base = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    if (base.isEmpty())
        base = QDir::homePath() + "/.veditor";
    QDir().mkpath(base);
    return base + "/proxy_index.json";
}

void ProxyManager::loadIndex()
{
    // Startup precedes worker launch, even when the index is absent or corrupt.
    if (m_activeJobs.isEmpty()) {
        for (const auto &path : proxyFiles(true))
            QFile::remove(path);
    }
    const QString indexPath = proxyIndexPath();
    // One-shot migration: if the new path doesn't exist but the legacy
    // proxyDir()/index.json does, copy it over and remove the old one.
    if (!QFile::exists(indexPath)) {
        const QString legacyPath = proxyDir() + "/index.json";
        if (QFile::exists(legacyPath)) {
            QFile legacy(legacyPath);
            if (legacy.open(QIODevice::ReadOnly)) {
                const QByteArray content = legacy.readAll();
                if (legacy.error() == QFile::NoError && writeProxyIndex(indexPath, content)) {
                    legacy.close();
                    QFile::remove(legacyPath);
                }
            }
        }
    }

    QFile file(indexPath);
    if (!file.open(QIODevice::ReadOnly))
        return;

    const QByteArray data = file.readAll();
    if (file.error() != QFile::NoError) return;
    QJsonParseError error;
    const QJsonDocument doc = QJsonDocument::fromJson(data, &error);
    file.close();

    if (error.error != QJsonParseError::NoError || !doc.isObject()) {
        m_entries.clear();
        const QString backup = indexPath + QStringLiteral(".bak");
        if (!ProxyTranscoder::atomicReplace(indexPath, backup))
            qWarning() << "Failed to back up corrupt proxy index" << indexPath;
        return;
    }

    QJsonObject root = doc.object();
    const int version = root.value("version").toInt(1);
    if (version != 1 && version != 2) return;
    QJsonArray entries = root["entries"].toArray();

    // Migration (2026-04-25): pre-existing indices keyed entries on the
    // raw user-typed path, so the same source could appear twice under
    // case- or slash-variants. We canonicalise on load and, when two
    // legacy entries collapse onto the same key, keep the one with the
    // newer sourceMtimeMs and drop the loser's proxy file from disk.
    bool migrated = false;
    for (const auto &val : entries) {
        QJsonObject obj = val.toObject();
        ProxyEntry entry;
        const QString rawPath = obj["originalPath"].toString();
        entry.originalPath = normalizePath(rawPath);
        if (entry.originalPath.isEmpty())
            entry.originalPath = rawPath; // best-effort: keep raw if normalize fails
        entry.proxyPath = obj["proxyPath"].toString();
        entry.originalSize = QSize(obj["originalWidth"].toInt(), obj["originalHeight"].toInt());
        entry.proxySize = QSize(obj["proxyWidth"].toInt(), obj["proxyHeight"].toInt());
        // New fields (post-2026-04-25). Old indices missing them → defaults
        // preserve backward compatibility (empty fingerprint / 0 mtime).
        entry.configFingerprint = obj.value("configFingerprint").toString();
        entry.sourceMtimeMs =
            static_cast<qint64>(obj.value("sourceMtimeMs").toDouble(0.0));

        if (QFile::exists(entry.proxyPath))
            entry.status = ProxyStatus::Ready;
        else
            entry.status = ProxyStatus::None;

        if (entry.originalPath != rawPath)
            migrated = true;

        if (m_entries.contains(entry.originalPath)) {
            // Duplicate after canonicalisation. Tie-break order (Codex
            // review, 2026-04-25):
            //   1. Prefer the entry whose proxy file actually exists on
            //      disk and is in Ready state — losing a usable proxy to
            //      a stale Failed/None twin would force pointless
            //      regeneration.
            //   2. If both (or neither) are usable, prefer the newer
            //      source mtime — it tracks which version of the source
            //      the user most recently re-encoded for.
            // Drop the loser's proxy file so we don't strand orphan
            // bytes in the storage dir.
            const ProxyEntry &existing = m_entries[entry.originalPath];
            auto isUsable = [](const ProxyEntry &e) {
                return e.status == ProxyStatus::Ready && QFile::exists(e.proxyPath);
            };
            const bool incomingUsable = isUsable(entry);
            const bool existingUsable = isUsable(existing);
            bool incomingWins;
            if (incomingUsable && !existingUsable)
                incomingWins = true;
            else if (!incomingUsable && existingUsable)
                incomingWins = false;
            else
                incomingWins = entry.sourceMtimeMs > existing.sourceMtimeMs;

            if (incomingWins) {
                if (existing.proxyPath != entry.proxyPath)
                    QFile::remove(existing.proxyPath);
                m_entries[entry.originalPath] = entry;
            } else if (existing.proxyPath != entry.proxyPath) {
                QFile::remove(entry.proxyPath);
            }
            migrated = true;
        } else {
            m_entries[entry.originalPath] = entry;
        }
    }

    // If any keys were rewritten or duplicates merged, persist the
    // canonical form so a future load pass doesn't re-do this work.
    if (migrated)
        saveIndex();
}

void ProxyManager::saveIndex()
{
    const QString indexPath = proxyIndexPath();
    QJsonArray entries;

    for (auto it = m_entries.constBegin(); it != m_entries.constEnd(); ++it) {
        const auto previous = m_previousEntries.constFind(it.key());
        const auto &entry = previous == m_previousEntries.cend() ? it.value() : previous.value();
        if (entry.status != ProxyStatus::Ready)
            continue;

        QJsonObject obj;
        obj["originalPath"] = entry.originalPath;
        obj["proxyPath"] = entry.proxyPath;
        obj["originalWidth"] = entry.originalSize.width();
        obj["originalHeight"] = entry.originalSize.height();
        obj["proxyWidth"] = entry.proxySize.width();
        obj["proxyHeight"] = entry.proxySize.height();
        obj["configFingerprint"] = entry.configFingerprint;
        obj["sourceMtimeMs"] = static_cast<double>(entry.sourceMtimeMs);
        entries.append(obj);
    }

    QJsonObject root;
    root["version"] = 2;
    root["entries"] = entries;
    if (!writeProxyIndex(indexPath, QJsonDocument(root).toJson()))
        qWarning() << "Failed to commit proxy index" << indexPath;
}

int ProxyManager::effectiveThreadBudget() const
{
    return std::max(1, QThread::idealThreadCount() - 2);
}

void ProxyManager::setPlaybackActive(bool active)
{
    if (m_playbackActive == active) return;
    m_playbackActive = active;
    updatePlaybackGates();
    processNextInQueue();
}

void ProxyManager::updatePlaybackGates()
{
    bool running = false;
    for (const auto &job : std::as_const(m_activeJobs)) {
        job.gate->setPaused(m_playbackActive && running);
        running = true;
        if (job.thread->isRunning())
            job.thread->setPriority(m_playbackActive ? QThread::LowPriority : QThread::NormalPriority);
    }
}

void ProxyManager::setMaxConcurrentJobsForTest(int maxJobs)
{
    m_maxConcurrentJobsForTest = std::max(0, maxJobs);
    processNextInQueue();
}

void ProxyManager::resetMetricsForTest()
{
    m_peakConcurrentJobs = static_cast<int>(m_activeJobs.size());
}

void ProxyManager::restoreEntry(const QString &key, ProxyStatus fallback)
{
    if (m_previousEntries.contains(key))
        m_entries[key] = m_previousEntries.take(key);
    else if (m_entries.contains(key))
        m_entries[key].status = fallback;
}

void ProxyManager::cancelJob(const QString &originalPath)
{
    const QString key = normalizePath(originalPath);
    auto active = m_activeJobs.find(key);
    if (active != m_activeJobs.end()) {
        active->pendingRequeue = false;
        active->cancel();
    } else if (m_queue.removeOne(key)) {
        restoreEntry(key, ProxyStatus::None);
        --m_totalQueued;
        emit proxyCancelled(QFileInfo(key).fileName());
        processNextInQueue();
    }
}

void ProxyManager::cancelGeneration()
{
    // Signal every worker before joining any of them. Queued finished signals
    // are harmless after a synchronous join because finishJob checks identity.
    for (auto &job : m_activeJobs)
        job.pendingRequeue = false;
    const auto jobs = m_activeJobs;
    for (const auto &job : jobs)
        job.cancel();
    for (const QString &key : std::as_const(m_queue))
        restoreEntry(key, ProxyStatus::None);
    m_totalQueued -= static_cast<int>(m_queue.size());
    m_queue.clear();
    for (const auto &job : jobs)
        job.thread->wait();
    for (auto it = jobs.cbegin(); it != jobs.cend(); ++it)
        finishJob(it.key(), it->cancelToken);
}

void ProxyManager::processNextInQueue()
{
    while (!m_queue.isEmpty()) {
        const int budget = effectiveThreadBudget();
        // Aim for four decode threads per job before sharing the full budget.
        const int automatic = std::clamp(budget / 4, 1, 3);
        const int limit = m_playbackActive ? 1
            : m_maxConcurrentJobsForTest > 0 ? m_maxConcurrentJobsForTest : automatic;
        if (m_activeJobs.size() >= limit) return;

        // Existing jobs retain their allocations when the limit changes.
        int remaining = budget;
        for (const auto &job : std::as_const(m_activeJobs))
            remaining -= job.decodeThreads;
        if (remaining <= 0) return;
        const int decodeThreads = std::min(remaining, std::max(1, budget / limit));
        const QString key = m_queue.takeFirst();
        launchJob(key, decodeThreads);
    }
    if (m_activeJobs.isEmpty() && m_totalQueued > 0) {
        m_completed = m_totalQueued = 0;
        emit allProxiesReady();
    }
}

void ProxyManager::launchJob(const QString &key, int decodeThreads)
{
    const QString clipName = QFileInfo(key).fileName();
    ProxyTranscodeOptions options;
    options.decodeThreads = decodeThreads;
    const auto token = std::make_shared<std::atomic_bool>(false);
    options.cancelToken = token;
    const auto gate = std::make_shared<PlaybackGate>();
    ProxyTranscodeJob job;
    job.shouldCancel = [gate, token] { return gate->waitUntilRunnable(*token); };
    job.originalPath = key;
    job.proxyPath = proxyFilePath(key);
    job.config = m_config;
    job.preset = m_qualityPreset;
    job.progressCallback = [this, key, clipName, token](int percent) {
        QMetaObject::invokeMethod(this, [this, key, clipName, token, percent] {
            const auto it = m_activeJobs.constFind(key);
            if (it != m_activeJobs.cend() && it->cancelToken == token && !token->load())
                emit proxyProgress(clipName, percent);
        }, Qt::QueuedConnection);
    };
    auto &entry = m_entries[key];
    entry.proxyPath = job.proxyPath;
    entry.proxySize = QSize(job.config.proxyWidth, job.config.proxyHeight);

    const auto result = std::make_shared<ProxyTranscodeResult>();
    // Cache identity follows the launch settings even when a registered
    // encoder fails to open. The completion log records the actual encoder.
    const QString encoder = currentEffectiveEncoder();
    entry.configFingerprint = computeConfigFingerprint(job.config, encoder, job.preset);
    const QString encoderOverride = encoder == m_encoderOverride ? encoder : QString();
    QThread *thread = QThread::create([job, options, result, encoderOverride] {
        *result = ProxyTranscoder::transcodeWithEncoder(job, options, encoderOverride);
    });
    connect(thread, &QThread::finished, this, [this, key, token] {
        finishJob(key, token);
    }, Qt::QueuedConnection);
    m_activeJobs.insert(key, ActiveJob{thread, token, job, decodeThreads,
                                      QFileInfo(key).lastModified().toMSecsSinceEpoch(), result, gate});
    m_peakConcurrentJobs = std::max(m_peakConcurrentJobs, static_cast<int>(m_activeJobs.size()));
    thread->start(m_playbackActive ? QThread::LowPriority : QThread::NormalPriority);
    emit proxyStarted(clipName);
}

void ProxyManager::finishJob(const QString &key, const std::shared_ptr<std::atomic_bool> &token)
{
    auto it = m_activeJobs.find(key);
    if (it == m_activeJobs.end() || it->cancelToken != token) return;
    const ActiveJob active = it.value();
    m_activeJobs.erase(it);
    active.thread->wait();
    active.thread->deleteLater();
    if (m_playbackActive) updatePlaybackGates();

    const auto &job = active.snapshot;
    const auto &result = *active.result;
    const QString clipName = QFileInfo(key).fileName();
    const QString fingerprint = computeConfigFingerprint(job.config, result.activeEncoderName,
                                                         job.preset);
    appendEncoderLog(QStringLiteral("[%1] job source=%2 config=%3 decoder=%4 bitrate=%5")
        .arg(QDateTime::currentDateTimeUtc().toString(Qt::ISODate),
             clipName, fingerprint, result.sourceCodec, QString::number(result.videoBitrateBits)));

    // A cancellation arriving after the atomic rename cannot undo the commit.
    const bool cancelled = result.cancelled || (!result.success && token->load());
    auto current = m_entries.find(key);
    const bool success = result.success && current != m_entries.end() && QFile::exists(job.proxyPath);
    ++m_completed;
    if (success) {
        const auto previous = m_previousEntries.constFind(key);
        if (previous != m_previousEntries.cend()
            && normalizePath(previous->proxyPath) != normalizePath(current->proxyPath))
            QFile::remove(previous->proxyPath);
        m_previousEntries.remove(key);
        current->status = ProxyStatus::Ready;
        current->sourceMtimeMs = active.sourceMtimeMs;
        saveIndex();
        emit proxyGenerated(key, job.proxyPath);
    } else {
        restoreEntry(key, cancelled ? ProxyStatus::None : ProxyStatus::Error);
    }

    if (active.pendingRequeue) enqueueProxy(key);
    if (m_totalQueued > 0)
        emit progressChanged(m_completed * 100 / m_totalQueued);
    if (cancelled) {
        emit proxyCancelled(clipName);
    } else {
        if (!success && !result.error.isEmpty())
            appendEncoderLog(QStringLiteral("[%1] failed source=%2 error=%3")
                .arg(QDateTime::currentDateTimeUtc().toString(Qt::ISODate), clipName, result.error));
        emit proxyFinished(clipName, success);
    }
    processNextInQueue();
}

bool ProxyManager::ffmpegHasEncoder(const QString &encoderName)
{
    static QHash<QString, bool> cache;
    static QMutex mutex;

    {
        QMutexLocker lock(&mutex);
        auto it = cache.constFind(encoderName);
        if (it != cache.constEnd())
            return it.value();
    }

    const bool has =
        libavcore::encoderAvailable(encoderName.toStdString());
    {
        QMutexLocker lock(&mutex);
        cache.insert(encoderName, has);
    }
    return has;
}

bool ProxyManager::ffmpegHasDecoder(const QString &decoderName)
{
    static QHash<QString, bool> cache;
    static QMutex mutex;

    {
        QMutexLocker lock(&mutex);
        auto it = cache.constFind(decoderName);
        if (it != cache.constEnd())
            return it.value();
    }

    const bool has =
        libavcore::decoderAvailable(decoderName.toStdString());
    {
        QMutexLocker lock(&mutex);
        cache.insert(decoderName, has);
    }
    return has;
}

QString ProxyManager::probeSourceCodec(const QString &path)
{
    static QHash<QString, QString> cache;
    static QMutex mutex;

    {
        QMutexLocker lock(&mutex);
        auto it = cache.constFind(path);
        if (it != cache.constEnd())
            return it.value();
    }

    const std::string pathUtf8 = path.toUtf8().constData();
    const std::optional<std::string> probed =
        libavcore::probeVideoCodecName(pathUtf8);
    const QString codec = probed
        ? QString::fromStdString(*probed).toLower()
        : QString();
    {
        QMutexLocker lock(&mutex);
        cache.insert(path, codec);
    }
    return codec;
}

void ProxyManager::appendEncoderLog(const QString &line)
{
    // Pin the encoder log next to proxy_index.json (AppLocalDataLocation),
    // not under proxyDir(). Otherwise switching the user-configurable
    // storageDir would fragment diagnostic history across folders and
    // hide older entries from anyone tailing the same file.
    const QString logPath =
        QFileInfo(proxyIndexPath()).absolutePath() + "/encoder_log.txt";
    QFile f(logPath);
    if (!f.open(QIODevice::Append | QIODevice::Text))
        return;
    QTextStream out(&f);
    out << line << '\n';
}
