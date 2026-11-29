#pragma once

#include "EffectPlugin.h"

#include <QImage>
#include <QJsonObject>
#include <QLibrary>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QVector>

#include <cstdint>
#include <memory>

namespace extplugin {

// ============================================================================
// Minimal self-contained OpenFX 1.4 C ABI (no external SDK dependency)
// ============================================================================

using OfxStatus = int;
constexpr OfxStatus kOfxStatOK = 0;
constexpr OfxStatus kOfxStatFailed = 1;
constexpr OfxStatus kOfxStatReplyDefault = 14;

constexpr const char *kOfxActionLoad = "OfxActionLoad";
constexpr const char *kOfxActionUnload = "OfxActionUnload";
constexpr const char *kOfxActionDescribe = "OfxActionDescribe";
constexpr const char *kOfxImageEffectActionRender = "OfxImageEffectActionRender";
constexpr const char *kOfxImageEffectPluginApi = "OfxImageEffectPluginAPI";

struct OfxPropertySetStruct;
using OfxPropertySetHandle = OfxPropertySetStruct *;

struct OfxHost {
    OfxPropertySetHandle host = nullptr;
    const void *(*fetchSuite)(OfxPropertySetHandle host, const char *suiteName, int suiteVersion) = nullptr;
};

// Render context passed in `inArgs` during kOfxImageEffectActionRender.
struct OfxRenderFrame {
    int width = 0;
    int height = 0;
    int rowBytes = 0;
    const uint8_t *srcRgba8 = nullptr;
    uint8_t *dstRgba8 = nullptr;
    const double *params = nullptr;
    int paramCount = 0;
};

using OfxPluginEntryPoint = OfxStatus (*)(const char *action, const void *handle,
                                          OfxPropertySetHandle inArgs,
                                          OfxPropertySetHandle outArgs);

struct OfxPlugin {
    const char *pluginApi = nullptr;
    int apiVersion = 1;
    const char *pluginIdentifier = nullptr;
    unsigned int pluginVersionMajor = 1;
    unsigned int pluginVersionMinor = 0;
    void (*setHost)(OfxHost *host) = nullptr;
    OfxPluginEntryPoint mainEntry = nullptr;
};

using OfxGetNumberOfPluginsFn = int (*)();
using OfxGetPluginFn = OfxPlugin *(*)(int nth);

// ============================================================================
// Minimal self-contained VST3 C ABI bridge (no external SDK dependency)
// ============================================================================

struct Vst3AudioProcessBlock {
    int sampleRate = 48000;
    int numFrames = 0;
    float *left = nullptr;
    float *right = nullptr;
    const double *params = nullptr;
    int paramCount = 0;
};

using Vst3ProcessFn = int (*)(Vst3AudioProcessBlock *block);

struct Vst3PluginDescriptor {
    const char *uid = nullptr;
    const char *name = nullptr;
    const char *vendor = nullptr;
    int numParams = 0;
    Vst3ProcessFn processStereo = nullptr;
};

using Vst3GetPluginDescriptorFn = const Vst3PluginDescriptor *(*)();

// ============================================================================
// Host Models & Adapters
// ============================================================================

enum class PluginFormat {
    OpenFX,
    VST3
};

struct DiscoveredPlugin {
    PluginFormat format = PluginFormat::OpenFX;
    QString id;
    QString name;
    QString binaryPath;
    bool loaded = false;
    QString errorMessage;
};

// Wraps an OpenFX 1.4 C ABI plugin as a first-class EffectPlugin for PluginRegistry.
class OfxEffectPluginAdapter : public EffectPlugin
{
public:
    OfxEffectPluginAdapter(const OfxPlugin *plugin,
                           const QString &displayName,
                           const QVector<ParamDef> &params = {},
                           std::shared_ptr<QLibrary> libraryOwner = nullptr);
    ~OfxEffectPluginAdapter() override;

    QString name() const override { return m_displayName; }
    QString category() const override { return QStringLiteral("OpenFX"); }
    QString description() const override;
    QVector<ParamDef> parameterDefs() const override { return m_paramDefs; }
    QImage process(const QImage &input, const QVector<double> &params) const override;

    bool isLoaded() const { return m_loaded; }

private:
    const OfxPlugin *m_plugin = nullptr;
    QString m_displayName;
    QVector<ParamDef> m_paramDefs;
    std::shared_ptr<QLibrary> m_libraryOwner;
    OfxHost m_host{};
    bool m_loaded = false;
};

// Wraps an external VST3 stereo audio processor with strict bypass when disabled.
class ExternalAudioPluginInstance
{
public:
    ExternalAudioPluginInstance(const Vst3PluginDescriptor *desc,
                                std::shared_ptr<QLibrary> libraryOwner = nullptr);

    QString id() const;
    QString name() const;
    bool isValid() const { return m_desc != nullptr && m_desc->processStereo != nullptr; }
    void setEnabled(bool enabled) { m_enabled = enabled; }
    bool isEnabled() const { return m_enabled; }

    // Processes stereo float buffers in-place. Strict no-op when !enabled or !isValid().
    bool processStereo(float *left, float *right, int numFrames,
                       int sampleRate = 48000, const QVector<double> &params = {}) const;

private:
    const Vst3PluginDescriptor *m_desc = nullptr;
    std::shared_ptr<QLibrary> m_libraryOwner;
    bool m_enabled = true;
};

// Central host for discovering, loading, blacklisting, and registering external OFX/VST3 plugins.
class ExternalPluginHost
{
public:
    // Recursively scans `dirPath` for `.ofx` and `.vst3` binaries/bundles.
    // Skips blacklisted paths; blacklists binaries that fail to load or lack entry symbols.
    QVector<DiscoveredPlugin> scanDirectory(const QString &dirPath, bool registerInRegistry = false);

    // Discovers candidate binary file paths (including `.ofx.bundle` and `.vst3` bundle layouts).
    static QStringList findCandidateBinaries(const QString &dirPath);

    // Loads a single OFX binary via QLibrary. Returns nullptr and blacklists on failure.
    std::shared_ptr<OfxEffectPluginAdapter> loadOfxBinary(const QString &binaryPath,
                                                          QString *errorOut = nullptr);

    // Loads a single VST3 binary via QLibrary. Returns nullptr and blacklists on failure.
    std::shared_ptr<ExternalAudioPluginInstance> loadVst3Binary(const QString &binaryPath,
                                                                QString *errorOut = nullptr);

    // In-process C ABI registration (useful for built-in bridges and deterministic selftests).
    std::shared_ptr<OfxEffectPluginAdapter> registerInProcessOfxPlugin(
        const OfxPlugin *plugin,
        const QString &displayName,
        const QVector<EffectPlugin::ParamDef> &params = {},
        bool registerInGlobalRegistry = true);

    std::shared_ptr<ExternalAudioPluginInstance> registerInProcessVst3Plugin(
        const Vst3PluginDescriptor *desc);

    void unregisterOfxPlugin(const QString &displayName);

    const QSet<QString> &blacklist() const { return m_blacklist; }
    void addToBlacklist(const QString &path);
    void clearBlacklist() { m_blacklist.clear(); }

    bool saveBlacklist(const QString &jsonPath) const;
    bool loadBlacklist(const QString &jsonPath);

    const QVector<DiscoveredPlugin> &discoveredPlugins() const { return m_discovered; }

private:
    QSet<QString> m_blacklist;
    QVector<DiscoveredPlugin> m_discovered;
};

} // namespace extplugin
