#pragma once

#include "../EffectPlugin.h"
#include "../ExternalPluginHost.h"

#include <QImage>
#include <QLibrary>
#include <QString>
#include <QVector>
#include <cstddef>
#include <cstdint>
#include <memory>

namespace ofxfull {

// ============================================================================
// Standard OpenFX 1.4 C ABI Suite Definitions (BSD-3-Clause open specification)
// ============================================================================

using OfxStatus = extplugin::OfxStatus;
using OfxPropertySetHandle = extplugin::OfxPropertySetHandle;
using OfxHost = extplugin::OfxHost;
using OfxPlugin = extplugin::OfxPlugin;
using OfxTime = double;

constexpr OfxStatus kOfxStatOK = 0;
constexpr OfxStatus kOfxStatFailed = 1;
constexpr OfxStatus kOfxStatErrFatal = 2;
constexpr OfxStatus kOfxStatErrUnknown = 3;
constexpr OfxStatus kOfxStatErrMissingHostFeature = 4;
constexpr OfxStatus kOfxStatErrUnsupported = 5;
constexpr OfxStatus kOfxStatErrExists = 6;
constexpr OfxStatus kOfxStatErrFormat = 7;
constexpr OfxStatus kOfxStatErrMemory = 8;
constexpr OfxStatus kOfxStatErrBadHandle = 9;
constexpr OfxStatus kOfxStatErrBadIndex = 10;
constexpr OfxStatus kOfxStatErrValue = 11;
constexpr OfxStatus kOfxStatReplyDefault = 14;

// Suite names
constexpr const char *kOfxPropertySuite = "OfxPropertySuite";
constexpr const char *kOfxParameterSuite = "OfxParameterSuite";
constexpr const char *kOfxImageEffectSuite = "OfxImageEffectSuite";
constexpr const char *kOfxMemorySuite = "OfxMemorySuite";
constexpr const char *kOfxMultiThreadSuite = "OfxMultiThreadSuite";

// Standard Actions
constexpr const char *kOfxActionLoad = "OfxActionLoad";
constexpr const char *kOfxActionUnload = "OfxActionUnload";
constexpr const char *kOfxActionDescribe = "OfxActionDescribe";
constexpr const char *kOfxActionCreateInstance = "OfxActionCreateInstance";
constexpr const char *kOfxActionDestroyInstance = "OfxActionDestroyInstance";
constexpr const char *kOfxImageEffectActionDescribeInContext = "OfxImageEffectActionDescribeInContext";
constexpr const char *kOfxImageEffectActionRender = "OfxImageEffectActionRender";
constexpr const char *kOfxImageEffectContextFilter = "OfxImageEffectContextFilter";

// Standard Property Names
constexpr const char *kOfxPropName = "OfxPropName";
constexpr const char *kOfxPropLabel = "OfxPropLabel";
constexpr const char *kOfxPropType = "OfxPropType";
constexpr const char *kOfxPropTime = "OfxPropTime";
constexpr const char *kOfxImageEffectPropContext = "OfxImageEffectPropContext";
constexpr const char *kOfxImageEffectPropRenderWindow = "OfxImageEffectPropRenderWindow";
constexpr const char *kOfxImagePropData = "OfxImagePropData";
constexpr const char *kOfxImagePropRowBytes = "OfxImagePropRowBytes";
constexpr const char *kOfxImagePropBounds = "OfxImagePropBounds";
constexpr const char *kOfxImagePropPixelDepth = "OfxImagePropPixelDepth";
constexpr const char *kOfxImagePropComponents = "OfxImagePropComponents";
constexpr const char *kOfxBitDepthByte = "OfxBitDepthByte";
constexpr const char *kOfxImageComponentRGBA = "OfxImageComponentRGBA";
constexpr const char *kOfxParamPropDefault = "OfxParamPropDefault";
constexpr const char *kOfxParamPropMin = "OfxParamPropMin";
constexpr const char *kOfxParamPropMax = "OfxParamPropMax";

// Standard Param Types
constexpr const char *kOfxParamTypeDouble = "OfxParamTypeDouble";
constexpr const char *kOfxParamTypeInteger = "OfxParamTypeInteger";
constexpr const char *kOfxParamTypeBoolean = "OfxParamTypeBoolean";
constexpr const char *kOfxParamTypeRGB = "OfxParamTypeRGB";
constexpr const char *kOfxParamTypeRGBA = "OfxParamTypeRGBA";
constexpr const char *kOfxParamTypeString = "OfxParamTypeString";

struct OfxParamSetStruct;
using OfxParamSetHandle = OfxParamSetStruct *;
struct OfxParamStruct;
using OfxParamHandle = OfxParamStruct *;
struct OfxImageEffectStruct;
using OfxImageEffectHandle = OfxImageEffectStruct *;
struct OfxImageClipStruct;
using OfxImageClipHandle = OfxImageClipStruct *;
struct OfxMutexStruct;
using OfxMutexHandle = OfxMutexStruct *;

struct OfxRectD { double x1, y1, x2, y2; };
struct OfxRectI { int x1, y1, x2, y2; };

// 1. OfxPropertySuiteV1
struct OfxPropertySuiteV1 {
    OfxStatus (*propSetPointer)(OfxPropertySetHandle properties, const char *property, int index, void *value);
    OfxStatus (*propSetString)(OfxPropertySetHandle properties, const char *property, int index, const char *value);
    OfxStatus (*propSetDouble)(OfxPropertySetHandle properties, const char *property, int index, double value);
    OfxStatus (*propSetInt)(OfxPropertySetHandle properties, const char *property, int index, int value);
    OfxStatus (*propSetPointerN)(OfxPropertySetHandle properties, const char *property, int count, void *const *value);
    OfxStatus (*propSetStringN)(OfxPropertySetHandle properties, const char *property, int count, const char *const *value);
    OfxStatus (*propSetDoubleN)(OfxPropertySetHandle properties, const char *property, int count, const double *value);
    OfxStatus (*propSetIntN)(OfxPropertySetHandle properties, const char *property, int count, const int *value);
    OfxStatus (*propGetPointer)(OfxPropertySetHandle properties, const char *property, int index, void **value);
    OfxStatus (*propGetString)(OfxPropertySetHandle properties, const char *property, int index, char **value);
    OfxStatus (*propGetDouble)(OfxPropertySetHandle properties, const char *property, int index, double *value);
    OfxStatus (*propGetInt)(OfxPropertySetHandle properties, const char *property, int index, int *value);
    OfxStatus (*propGetPointerN)(OfxPropertySetHandle properties, const char *property, int count, void **value);
    OfxStatus (*propGetStringN)(OfxPropertySetHandle properties, const char *property, int count, char **value);
    OfxStatus (*propGetDoubleN)(OfxPropertySetHandle properties, const char *property, int count, double *value);
    OfxStatus (*propGetIntN)(OfxPropertySetHandle properties, const char *property, int count, int *value);
    OfxStatus (*propReset)(OfxPropertySetHandle properties, const char *property);
    OfxStatus (*propGetDimension)(OfxPropertySetHandle properties, const char *property, int *count);
};

// 2. OfxParameterSuiteV1
struct OfxParameterSuiteV1 {
    OfxStatus (*paramDefine)(OfxParamSetHandle paramSet, const char *paramType, const char *name, OfxPropertySetHandle *propertySet);
    OfxStatus (*paramGetHandle)(OfxParamSetHandle paramSet, const char *name, OfxParamHandle *param, OfxPropertySetHandle *propertySet);
    OfxStatus (*paramSetGetPropertySet)(OfxParamSetHandle paramSet, OfxPropertySetHandle *propHandle);
    OfxStatus (*paramGetPropertySet)(OfxParamHandle param, OfxPropertySetHandle *propHandle);
    OfxStatus (*paramGetValue)(OfxParamHandle paramHandle, ...);
    OfxStatus (*paramGetValueAtTime)(OfxParamHandle paramHandle, OfxTime time, ...);
    OfxStatus (*paramSetValue)(OfxParamHandle paramHandle, ...);
    OfxStatus (*paramSetValueAtTime)(OfxParamHandle paramHandle, OfxTime time, ...);
};

// 3. OfxImageEffectSuiteV1
struct OfxImageEffectSuiteV1 {
    OfxStatus (*getPropertySet)(OfxImageEffectHandle imageEffect, OfxPropertySetHandle *propHandle);
    OfxStatus (*getParamSet)(OfxImageEffectHandle imageEffect, OfxParamSetHandle *paramSet);
    OfxStatus (*clipDefine)(OfxImageEffectHandle imageEffect, const char *name, OfxPropertySetHandle *propertySet);
    OfxStatus (*clipGetHandle)(OfxImageEffectHandle imageEffect, const char *name, OfxImageClipHandle *clip, OfxPropertySetHandle *propertySet);
    OfxStatus (*clipGetPropertySet)(OfxImageClipHandle clip, OfxPropertySetHandle *propHandle);
    OfxStatus (*clipGetImage)(OfxImageClipHandle clip, OfxTime time, const OfxRectD *region, OfxPropertySetHandle *imageHandle);
    OfxStatus (*clipReleaseImage)(OfxPropertySetHandle imageHandle);
    int (*abort)(OfxImageEffectHandle imageEffect);
};

// 4. OfxMemorySuiteV1
struct OfxMemorySuiteV1 {
    OfxStatus (*memoryAlloc)(void *handle, size_t nBytes, void **allocatedData);
    OfxStatus (*memoryFree)(void *allocatedData);
};

// 5. OfxMultiThreadSuiteV1
using OfxThreadFunctionV1 = void (*)(unsigned int threadIndex, unsigned int threadMax, void *customArg);
struct OfxMultiThreadSuiteV1 {
    OfxStatus (*multiThread)(OfxThreadFunctionV1 func, unsigned int nThreads, void *customArg);
    OfxStatus (*multiThreadNumCPUs)(unsigned int *nCPUs);
    OfxStatus (*multiThreadIndex)(unsigned int *threadIndex);
    int (*multiThreadIsSpawnedThread)(void);
    OfxStatus (*mutexCreate)(OfxMutexHandle *mutex, int lockCount);
    OfxStatus (*mutexDestroy)(const OfxMutexHandle mutex);
    OfxStatus (*mutexLock)(const OfxMutexHandle mutex);
    OfxStatus (*mutexUnLock)(const OfxMutexHandle mutex);
    OfxStatus (*mutexTryLock)(const OfxMutexHandle mutex);
};

// ============================================================================
// Full OpenFX 1.4 Host & EffectPlugin Adapter
// ============================================================================

// Returns the global OpenFX 1.4 host descriptor (`fetchSuite` serves all 5 suites).
OfxHost *globalOfxFullHost();
const void *fetchOfxFullSuite(OfxPropertySetHandle host, const char *suiteName, int suiteVersion);

// Creates / destroys standalone property sets (useful for tests & descriptors).
OfxPropertySetHandle createPropertySet();
void destroyPropertySet(OfxPropertySetHandle propSet);

// Returns live count of allocations made via OfxMemorySuiteV1 (0 = no leaks).
int activeOfxMemoryAllocations();

// Full OpenFX 1.4 C ABI plugin adapter bridged to EffectPlugin / PluginRegistry.
class OfxFullEffectPluginAdapter : public EffectPlugin
{
public:
    OfxFullEffectPluginAdapter(const OfxPlugin *plugin,
                               const QString &displayName,
                               std::shared_ptr<QLibrary> libraryOwner = nullptr);
    ~OfxFullEffectPluginAdapter() override;

    QString name() const override { return m_displayName; }
    QString category() const override { return QStringLiteral("OpenFX 1.4"); }
    QString description() const override;
    QVector<ParamDef> parameterDefs() const override { return m_paramDefs; }
    QImage process(const QImage &input, const QVector<double> &params) const override;

    bool isLoaded() const { return m_loaded; }

private:
    struct InstanceImpl;
    const OfxPlugin *m_plugin = nullptr;
    QString m_displayName;
    QVector<ParamDef> m_paramDefs;
    std::shared_ptr<QLibrary> m_libraryOwner;
    std::unique_ptr<InstanceImpl> m_inst;
    bool m_loaded = false;
};

// Loads all plugins from a real `.ofx` binary via QLibrary using the full OpenFX 1.4 host.
QVector<std::shared_ptr<OfxFullEffectPluginAdapter>> loadOfxFullBundleBinary(
    const QString &binaryPath, bool registerInRegistry = true, QString *errorOut = nullptr);

} // namespace ofxfull
