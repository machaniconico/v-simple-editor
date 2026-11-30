#include "ExternalPluginHost.h"
#include "ExternalPluginChain.h"

#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>

#include <cstring>

namespace extplugin {

namespace {

const void *defaultFetchSuite(OfxPropertySetHandle, const char *, int)
{
    return nullptr;
}

} // namespace

// ============================================================================
// OfxEffectPluginAdapter
// ============================================================================

OfxEffectPluginAdapter::OfxEffectPluginAdapter(const OfxPlugin *plugin,
                                               const QString &displayName,
                                               const QVector<ParamDef> &params,
                                               std::shared_ptr<QLibrary> libraryOwner)
    : m_plugin(plugin)
    , m_displayName(displayName)
    , m_paramDefs(params)
    , m_libraryOwner(std::move(libraryOwner))
{
    m_host.host = nullptr;
    m_host.fetchSuite = &defaultFetchSuite;

    if (m_plugin && m_plugin->mainEntry) {
        if (m_plugin->setHost)
            m_plugin->setHost(&m_host);
        const OfxStatus loadSt = m_plugin->mainEntry(kOfxActionLoad, nullptr, nullptr, nullptr);
        if (loadSt == kOfxStatOK || loadSt == kOfxStatReplyDefault) {
            const OfxStatus descSt = m_plugin->mainEntry(kOfxActionDescribe, nullptr, nullptr, nullptr);
            if (descSt == kOfxStatOK || descSt == kOfxStatReplyDefault)
                m_loaded = true;
        }
    }
}

OfxEffectPluginAdapter::~OfxEffectPluginAdapter()
{
    if (m_loaded && m_plugin && m_plugin->mainEntry) {
        m_plugin->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);
    }
}

QString OfxEffectPluginAdapter::description() const
{
    if (!m_plugin || !m_plugin->pluginIdentifier)
        return QStringLiteral("External OpenFX plugin");
    return QStringLiteral("OpenFX 1.4 (%1 v%2.%3)")
        .arg(QString::fromUtf8(m_plugin->pluginIdentifier))
        .arg(m_plugin->pluginVersionMajor)
        .arg(m_plugin->pluginVersionMinor);
}

QImage OfxEffectPluginAdapter::process(const QImage &input, const QVector<double> &params) const
{
    if (!m_loaded || !m_plugin || !m_plugin->mainEntry || input.isNull())
        return input;

    const QImage::Format origFmt = input.format();
    const QImage src = (origFmt == QImage::Format_RGBA8888)
                           ? input
                           : input.convertToFormat(QImage::Format_RGBA8888);
    QImage dst(src.size(), QImage::Format_RGBA8888);
    std::memcpy(dst.bits(), src.constBits(), static_cast<size_t>(src.sizeInBytes()));

    OfxRenderFrame frame;
    frame.width = src.width();
    frame.height = src.height();
    frame.rowBytes = static_cast<int>(src.bytesPerLine());
    frame.srcRgba8 = src.constBits();
    frame.dstRgba8 = dst.bits();
    frame.params = params.isEmpty() ? nullptr : params.constData();
    frame.paramCount = params.size();

    const OfxStatus st = m_plugin->mainEntry(
        kOfxImageEffectActionRender,
        nullptr,
        reinterpret_cast<OfxPropertySetHandle>(&frame),
        nullptr);
    if (st != kOfxStatOK)
        return input;

    return (origFmt == QImage::Format_RGBA8888) ? dst : dst.convertToFormat(origFmt);
}

// ============================================================================
// ExternalAudioPluginInstance
// ============================================================================

ExternalAudioPluginInstance::ExternalAudioPluginInstance(const Vst3PluginDescriptor *desc,
                                                         std::shared_ptr<QLibrary> libraryOwner)
    : m_desc(desc)
    , m_libraryOwner(std::move(libraryOwner))
{
}

QString ExternalAudioPluginInstance::id() const
{
    return (m_desc && m_desc->uid) ? QString::fromUtf8(m_desc->uid) : QString();
}

QString ExternalAudioPluginInstance::name() const
{
    return (m_desc && m_desc->name) ? QString::fromUtf8(m_desc->name) : QString();
}

bool ExternalAudioPluginInstance::processStereo(float *left, float *right, int numFrames,
                                                int sampleRate,
                                                const QVector<double> &params) const
{
    if (!m_enabled || !isValid() || !left || !right || numFrames <= 0)
        return false;
    Vst3AudioProcessBlock blk;
    blk.sampleRate = sampleRate;
    blk.numFrames = numFrames;
    blk.left = left;
    blk.right = right;
    blk.params = params.isEmpty() ? nullptr : params.constData();
    blk.paramCount = params.size();
    return m_desc->processStereo(&blk) == 0;
}

// ============================================================================
// ExternalPluginHost
// ============================================================================

QStringList ExternalPluginHost::findCandidateBinaries(const QString &dirPath)
{
    QStringList out;
    if (dirPath.isEmpty() || !QDir(dirPath).exists())
        return out;

    QDirIterator it(dirPath, QDir::Files | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString path = it.next();
        const QString lower = path.toLower();
        if (lower.endsWith(QLatin1String(".ofx")) || lower.endsWith(QLatin1String(".vst3"))) {
            out.append(QFileInfo(path).canonicalFilePath().isEmpty()
                           ? path
                           : QFileInfo(path).canonicalFilePath());
        }
    }
    out.sort();
    return out;
}

std::shared_ptr<OfxEffectPluginAdapter> ExternalPluginHost::loadOfxBinary(
    const QString &binaryPath, QString *errorOut)
{
    const QString canon = QFileInfo(binaryPath).canonicalFilePath().isEmpty()
                              ? binaryPath
                              : QFileInfo(binaryPath).canonicalFilePath();
    if (m_blacklist.contains(canon)) {
        if (errorOut) *errorOut = QStringLiteral("Blacklisted plugin: %1").arg(canon);
        return nullptr;
    }

    auto lib = std::make_shared<QLibrary>(canon);
    if (!lib->load()) {
        addToBlacklist(canon);
        if (errorOut) *errorOut = lib->errorString();
        return nullptr;
    }

    auto getCount = reinterpret_cast<OfxGetNumberOfPluginsFn>(lib->resolve("OfxGetNumberOfPlugins"));
    auto getPlugin = reinterpret_cast<OfxGetPluginFn>(lib->resolve("OfxGetPlugin"));
    if (!getCount || !getPlugin || getCount() <= 0) {
        lib->unload();
        addToBlacklist(canon);
        if (errorOut) *errorOut = QStringLiteral("Missing OpenFX entry points");
        return nullptr;
    }

    const OfxPlugin *plug = getPlugin(0);
    if (!plug || !plug->mainEntry || !plug->pluginIdentifier) {
        lib->unload();
        addToBlacklist(canon);
        if (errorOut) *errorOut = QStringLiteral("Invalid OfxPlugin descriptor");
        return nullptr;
    }

    auto adapter = std::make_shared<OfxEffectPluginAdapter>(
        plug, QString::fromUtf8(plug->pluginIdentifier), QVector<EffectPlugin::ParamDef>{}, lib);
    if (!adapter->isLoaded()) {
        addToBlacklist(canon);
        if (errorOut) *errorOut = QStringLiteral("OpenFX load/describe failed");
        return nullptr;
    }
    return adapter;
}

std::shared_ptr<ExternalAudioPluginInstance> ExternalPluginHost::loadVst3Binary(
    const QString &binaryPath, QString *errorOut)
{
    const QString canon = QFileInfo(binaryPath).canonicalFilePath().isEmpty()
                              ? binaryPath
                              : QFileInfo(binaryPath).canonicalFilePath();
    if (m_blacklist.contains(canon)) {
        if (errorOut) *errorOut = QStringLiteral("Blacklisted plugin: %1").arg(canon);
        return nullptr;
    }

    auto lib = std::make_shared<QLibrary>(canon);
    if (!lib->load()) {
        addToBlacklist(canon);
        if (errorOut) *errorOut = lib->errorString();
        return nullptr;
    }

    auto getDesc = reinterpret_cast<Vst3GetPluginDescriptorFn>(lib->resolve("Vst3GetPluginDescriptor"));
    auto getFactory = lib->resolve("GetPluginFactory");
    if (!getDesc && !getFactory) {
        lib->unload();
        addToBlacklist(canon);
        if (errorOut) *errorOut = QStringLiteral("Missing VST3 entry points");
        return nullptr;
    }
    if (!getDesc) {
        lib->unload();
        addToBlacklist(canon);
        if (errorOut) *errorOut = QStringLiteral("VST3 bridge descriptor not exported");
        return nullptr;
    }

    const Vst3PluginDescriptor *desc = getDesc();
    if (!desc || !desc->processStereo) {
        lib->unload();
        addToBlacklist(canon);
        if (errorOut) *errorOut = QStringLiteral("Invalid VST3 descriptor");
        return nullptr;
    }

    return std::make_shared<ExternalAudioPluginInstance>(desc, lib);
}

QVector<DiscoveredPlugin> ExternalPluginHost::scanDirectory(const QString &dirPath,
                                                            bool registerInRegistry)
{
    QVector<DiscoveredPlugin> batch;
    const QStringList candidates = findCandidateBinaries(dirPath);
    for (const QString &bin : candidates) {
        DiscoveredPlugin info;
        info.binaryPath = bin;
        info.format = bin.toLower().endsWith(QLatin1String(".ofx"))
                          ? PluginFormat::OpenFX
                          : PluginFormat::VST3;
        if (m_blacklist.contains(bin)) {
            info.loaded = false;
            info.errorMessage = QStringLiteral("Skipped (blacklisted)");
            batch.append(info);
            continue;
        }
        QString err;
        if (info.format == PluginFormat::OpenFX) {
            auto adapter = loadOfxBinary(bin, &err);
            if (adapter) {
                info.loaded = true;
                info.id = adapter->name();
                info.name = adapter->name();
                if (registerInRegistry)
                    PluginRegistry::instance().registerPlugin(adapter);
            } else {
                info.loaded = false;
                info.errorMessage = err;
            }
        } else {
            auto inst = loadVst3Binary(bin, &err);
            if (inst && inst->isValid()) {
                info.loaded = true;
                info.id = inst->id();
                info.name = inst->name();
                ExternalPluginChainManager::instance().registerVst3Instance(inst);
            } else {
                info.loaded = false;
                info.errorMessage = err;
            }
        }
        batch.append(info);
        m_discovered.append(info);
    }
    return batch;
}

std::shared_ptr<OfxEffectPluginAdapter> ExternalPluginHost::registerInProcessOfxPlugin(
    const OfxPlugin *plugin,
    const QString &displayName,
    const QVector<EffectPlugin::ParamDef> &params,
    bool registerInGlobalRegistry)
{
    auto adapter = std::make_shared<OfxEffectPluginAdapter>(plugin, displayName, params, nullptr);
    if (!adapter->isLoaded())
        return nullptr;
    if (registerInGlobalRegistry)
        PluginRegistry::instance().registerPlugin(adapter);
    DiscoveredPlugin info;
    info.format = PluginFormat::OpenFX;
    info.id = plugin && plugin->pluginIdentifier ? QString::fromUtf8(plugin->pluginIdentifier) : displayName;
    info.name = displayName;
    info.loaded = true;
    m_discovered.append(info);
    return adapter;
}

std::shared_ptr<ExternalAudioPluginInstance> ExternalPluginHost::registerInProcessVst3Plugin(
    const Vst3PluginDescriptor *desc)
{
    auto inst = std::make_shared<ExternalAudioPluginInstance>(desc, nullptr);
    if (!inst->isValid())
        return nullptr;
    ExternalPluginChainManager::instance().registerVst3Instance(inst);
    DiscoveredPlugin info;
    info.format = PluginFormat::VST3;
    info.id = inst->id();
    info.name = inst->name();
    info.loaded = true;
    m_discovered.append(info);
    return inst;
}

void ExternalPluginHost::unregisterOfxPlugin(const QString &displayName)
{
    PluginRegistry::instance().unregisterPlugin(displayName);
}

void ExternalPluginHost::addToBlacklist(const QString &path)
{
    if (!path.isEmpty())
        m_blacklist.insert(path);
}

bool ExternalPluginHost::saveBlacklist(const QString &jsonPath) const
{
    QJsonArray arr;
    QStringList sorted = m_blacklist.values();
    sorted.sort();
    for (const QString &p : sorted)
        arr.append(p);
    QJsonObject root;
    root[QStringLiteral("blacklist")] = arr;

    QFile f(jsonPath);
    if (!f.open(QIODevice::WriteOnly))
        return false;
    f.write(QJsonDocument(root).toJson(QJsonDocument::Indented));
    return true;
}

bool ExternalPluginHost::loadBlacklist(const QString &jsonPath)
{
    QFile f(jsonPath);
    if (!f.open(QIODevice::ReadOnly))
        return false;
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll());
    if (!doc.isObject())
        return false;
    m_blacklist.clear();
    for (const QJsonValue &v : doc.object().value(QStringLiteral("blacklist")).toArray()) {
        if (v.isString() && !v.toString().isEmpty())
            m_blacklist.insert(v.toString());
    }
    return true;
}

} // namespace extplugin
