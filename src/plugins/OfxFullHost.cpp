#include "OfxFullHost.h"

#include <QByteArray>
#include <QHash>
#include <QMutex>
#include <QMutexLocker>
#include <QString>
#include <QVector>
#include <atomic>
#include <cstdarg>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace extplugin {
struct OfxPropertySetStruct {
    QHash<QString, QVector<void *>> ptrs;
    QHash<QString, QVector<QByteArray>> strs;
    QHash<QString, QVector<double>> dbls;
    QHash<QString, QVector<int>> ints;
};
} // namespace extplugin

namespace ofxfull {

struct OfxParamStruct {
    QString name;
    QString type;
    extplugin::OfxPropertySetStruct props;
    double dvals[4] = {0.0, 0.0, 0.0, 1.0};
    int ival = 0;
    QByteArray sval;
};

struct OfxParamSetStruct {
    extplugin::OfxPropertySetStruct props;
    std::vector<std::unique_ptr<OfxParamStruct>> params;
    QHash<QString, OfxParamStruct *> byName;
};

struct OfxImageClipStruct {
    QString name;
    extplugin::OfxPropertySetStruct props;
    QImage *boundImage = nullptr;
};

struct OfxImageEffectStruct {
    extplugin::OfxPropertySetStruct props;
    OfxParamSetStruct paramSet;
    std::vector<std::unique_ptr<OfxImageClipStruct>> clips;
    QHash<QString, OfxImageClipStruct *> clipsByName;
};

struct OfxMutexStruct {
    std::recursive_mutex mtx;
};

namespace {

thread_local unsigned int tls_threadIndex = 0;
thread_local bool tls_isSpawned = false;
std::atomic<int> g_liveOfxAllocs{0};

// ── 1. OfxPropertySuiteV1 ────────────────────────────────────────────────────

OfxStatus propSetPointer(OfxPropertySetHandle p, const char *prop, int idx, void *val)
{
    if (!p || !prop || idx < 0) return kOfxStatErrBadHandle;
    auto &vec = p->ptrs[QString::fromUtf8(prop)];
    if (vec.size() <= idx) vec.resize(idx + 1, nullptr);
    vec[idx] = val;
    return kOfxStatOK;
}

OfxStatus propSetString(OfxPropertySetHandle p, const char *prop, int idx, const char *val)
{
    if (!p || !prop || idx < 0) return kOfxStatErrBadHandle;
    auto &vec = p->strs[QString::fromUtf8(prop)];
    if (vec.size() <= idx) vec.resize(idx + 1);
    vec[idx] = val ? QByteArray(val) : QByteArray();
    return kOfxStatOK;
}

OfxStatus propSetDouble(OfxPropertySetHandle p, const char *prop, int idx, double val)
{
    if (!p || !prop || idx < 0) return kOfxStatErrBadHandle;
    auto &vec = p->dbls[QString::fromUtf8(prop)];
    if (vec.size() <= idx) vec.resize(idx + 1, 0.0);
    vec[idx] = val;
    return kOfxStatOK;
}

OfxStatus propSetInt(OfxPropertySetHandle p, const char *prop, int idx, int val)
{
    if (!p || !prop || idx < 0) return kOfxStatErrBadHandle;
    auto &vec = p->ints[QString::fromUtf8(prop)];
    if (vec.size() <= idx) vec.resize(idx + 1, 0);
    vec[idx] = val;
    return kOfxStatOK;
}

OfxStatus propSetPointerN(OfxPropertySetHandle p, const char *prop, int count, void *const *val)
{
    if (!p || !prop || count < 0 || (count > 0 && !val)) return kOfxStatErrBadHandle;
    for (int i = 0; i < count; ++i) propSetPointer(p, prop, i, val[i]);
    return kOfxStatOK;
}

OfxStatus propSetStringN(OfxPropertySetHandle p, const char *prop, int count, const char *const *val)
{
    if (!p || !prop || count < 0 || (count > 0 && !val)) return kOfxStatErrBadHandle;
    for (int i = 0; i < count; ++i) propSetString(p, prop, i, val[i]);
    return kOfxStatOK;
}

OfxStatus propSetDoubleN(OfxPropertySetHandle p, const char *prop, int count, const double *val)
{
    if (!p || !prop || count < 0 || (count > 0 && !val)) return kOfxStatErrBadHandle;
    for (int i = 0; i < count; ++i) propSetDouble(p, prop, i, val[i]);
    return kOfxStatOK;
}

OfxStatus propSetIntN(OfxPropertySetHandle p, const char *prop, int count, const int *val)
{
    if (!p || !prop || count < 0 || (count > 0 && !val)) return kOfxStatErrBadHandle;
    for (int i = 0; i < count; ++i) propSetInt(p, prop, i, val[i]);
    return kOfxStatOK;
}

OfxStatus propGetPointer(OfxPropertySetHandle p, const char *prop, int idx, void **val)
{
    if (!p || !prop || !val || idx < 0) return kOfxStatErrBadHandle;
    const auto it = p->ptrs.constFind(QString::fromUtf8(prop));
    if (it == p->ptrs.constEnd() || idx >= it.value().size()) return kOfxStatErrBadIndex;
    *val = it.value().at(idx);
    return kOfxStatOK;
}

OfxStatus propGetString(OfxPropertySetHandle p, const char *prop, int idx, char **val)
{
    if (!p || !prop || !val || idx < 0) return kOfxStatErrBadHandle;
    auto it = p->strs.find(QString::fromUtf8(prop));
    if (it == p->strs.end() || idx >= it.value().size()) return kOfxStatErrBadIndex;
    *val = it.value()[idx].data();
    return kOfxStatOK;
}

OfxStatus propGetDouble(OfxPropertySetHandle p, const char *prop, int idx, double *val)
{
    if (!p || !prop || !val || idx < 0) return kOfxStatErrBadHandle;
    const auto it = p->dbls.constFind(QString::fromUtf8(prop));
    if (it == p->dbls.constEnd() || idx >= it.value().size()) return kOfxStatErrBadIndex;
    *val = it.value().at(idx);
    return kOfxStatOK;
}

OfxStatus propGetInt(OfxPropertySetHandle p, const char *prop, int idx, int *val)
{
    if (!p || !prop || !val || idx < 0) return kOfxStatErrBadHandle;
    const auto it = p->ints.constFind(QString::fromUtf8(prop));
    if (it == p->ints.constEnd() || idx >= it.value().size()) return kOfxStatErrBadIndex;
    *val = it.value().at(idx);
    return kOfxStatOK;
}

OfxStatus propGetPointerN(OfxPropertySetHandle p, const char *prop, int count, void **val)
{
    if (!p || !prop || !val || count < 0) return kOfxStatErrBadHandle;
    for (int i = 0; i < count; ++i) {
        const OfxStatus st = propGetPointer(p, prop, i, &val[i]);
        if (st != kOfxStatOK) return st;
    }
    return kOfxStatOK;
}

OfxStatus propGetStringN(OfxPropertySetHandle p, const char *prop, int count, char **val)
{
    if (!p || !prop || !val || count < 0) return kOfxStatErrBadHandle;
    for (int i = 0; i < count; ++i) {
        const OfxStatus st = propGetString(p, prop, i, &val[i]);
        if (st != kOfxStatOK) return st;
    }
    return kOfxStatOK;
}

OfxStatus propGetDoubleN(OfxPropertySetHandle p, const char *prop, int count, double *val)
{
    if (!p || !prop || !val || count < 0) return kOfxStatErrBadHandle;
    for (int i = 0; i < count; ++i) {
        const OfxStatus st = propGetDouble(p, prop, i, &val[i]);
        if (st != kOfxStatOK) return st;
    }
    return kOfxStatOK;
}

OfxStatus propGetIntN(OfxPropertySetHandle p, const char *prop, int count, int *val)
{
    if (!p || !prop || !val || count < 0) return kOfxStatErrBadHandle;
    for (int i = 0; i < count; ++i) {
        const OfxStatus st = propGetInt(p, prop, i, &val[i]);
        if (st != kOfxStatOK) return st;
    }
    return kOfxStatOK;
}

OfxStatus propReset(OfxPropertySetHandle p, const char *prop)
{
    if (!p || !prop) return kOfxStatErrBadHandle;
    const QString k = QString::fromUtf8(prop);
    p->ptrs.remove(k);
    p->strs.remove(k);
    p->dbls.remove(k);
    p->ints.remove(k);
    return kOfxStatOK;
}

OfxStatus propGetDimension(OfxPropertySetHandle p, const char *prop, int *count)
{
    if (!p || !prop || !count) return kOfxStatErrBadHandle;
    const QString k = QString::fromUtf8(prop);
    if (p->ints.contains(k)) { *count = p->ints[k].size(); return kOfxStatOK; }
    if (p->dbls.contains(k)) { *count = p->dbls[k].size(); return kOfxStatOK; }
    if (p->strs.contains(k)) { *count = p->strs[k].size(); return kOfxStatOK; }
    if (p->ptrs.contains(k)) { *count = p->ptrs[k].size(); return kOfxStatOK; }
    *count = 0;
    return kOfxStatOK;
}

const OfxPropertySuiteV1 g_propertySuite = {
    propSetPointer, propSetString, propSetDouble, propSetInt,
    propSetPointerN, propSetStringN, propSetDoubleN, propSetIntN,
    propGetPointer, propGetString, propGetDouble, propGetInt,
    propGetPointerN, propGetStringN, propGetDoubleN, propGetIntN,
    propReset, propGetDimension
};

// ── 2. OfxParameterSuiteV1 ───────────────────────────────────────────────────

OfxStatus paramDefine(OfxParamSetHandle set, const char *paramType, const char *name,
                      OfxPropertySetHandle *propertySet)
{
    if (!set || !paramType || !name) return kOfxStatErrBadHandle;
    const QString key = QString::fromUtf8(name);
    if (set->byName.contains(key)) {
        if (propertySet) *propertySet = &set->byName[key]->props;
        return kOfxStatErrExists;
    }
    auto p = std::make_unique<OfxParamStruct>();
    p->name = key;
    p->type = QString::fromUtf8(paramType);
    propSetString(&p->props, kOfxPropName, 0, name);
    propSetString(&p->props, kOfxPropLabel, 0, name);
    propSetString(&p->props, kOfxPropType, 0, paramType);
    OfxParamStruct *raw = p.get();
    set->params.push_back(std::move(p));
    set->byName.insert(key, raw);
    if (propertySet) *propertySet = &raw->props;
    return kOfxStatOK;
}

OfxStatus paramGetHandle(OfxParamSetHandle set, const char *name,
                         OfxParamHandle *param, OfxPropertySetHandle *propertySet)
{
    if (!set || !name || !param) return kOfxStatErrBadHandle;
    auto *found = set->byName.value(QString::fromUtf8(name), nullptr);
    if (!found) return kOfxStatErrUnknown;
    *param = found;
    if (propertySet) *propertySet = &found->props;
    return kOfxStatOK;
}

OfxStatus paramSetGetPropertySet(OfxParamSetHandle set, OfxPropertySetHandle *propHandle)
{
    if (!set || !propHandle) return kOfxStatErrBadHandle;
    *propHandle = &set->props;
    return kOfxStatOK;
}

OfxStatus paramGetPropertySet(OfxParamHandle param, OfxPropertySetHandle *propHandle)
{
    if (!param || !propHandle) return kOfxStatErrBadHandle;
    *propHandle = &param->props;
    return kOfxStatOK;
}

OfxStatus paramGetValueVa(OfxParamHandle p, va_list args)
{
    if (!p) return kOfxStatErrBadHandle;
    if (p->type == QLatin1String(kOfxParamTypeDouble)) {
        double *out = va_arg(args, double *);
        if (out) *out = p->dvals[0];
        return kOfxStatOK;
    }
    if (p->type == QLatin1String(kOfxParamTypeInteger) || p->type == QLatin1String(kOfxParamTypeBoolean)) {
        int *out = va_arg(args, int *);
        if (out) *out = p->ival;
        return kOfxStatOK;
    }
    if (p->type == QLatin1String(kOfxParamTypeRGB)) {
        for (int i = 0; i < 3; ++i) {
            double *out = va_arg(args, double *);
            if (out) *out = p->dvals[i];
        }
        return kOfxStatOK;
    }
    if (p->type == QLatin1String(kOfxParamTypeRGBA)) {
        for (int i = 0; i < 4; ++i) {
            double *out = va_arg(args, double *);
            if (out) *out = p->dvals[i];
        }
        return kOfxStatOK;
    }
    if (p->type == QLatin1String(kOfxParamTypeString)) {
        char **out = va_arg(args, char **);
        if (out) *out = p->sval.data();
        return kOfxStatOK;
    }
    return kOfxStatErrUnsupported;
}

OfxStatus paramSetValueVa(OfxParamHandle p, va_list args)
{
    if (!p) return kOfxStatErrBadHandle;
    if (p->type == QLatin1String(kOfxParamTypeDouble)) {
        p->dvals[0] = va_arg(args, double);
        return kOfxStatOK;
    }
    if (p->type == QLatin1String(kOfxParamTypeInteger) || p->type == QLatin1String(kOfxParamTypeBoolean)) {
        p->ival = va_arg(args, int);
        return kOfxStatOK;
    }
    if (p->type == QLatin1String(kOfxParamTypeRGB)) {
        for (int i = 0; i < 3; ++i) p->dvals[i] = va_arg(args, double);
        return kOfxStatOK;
    }
    if (p->type == QLatin1String(kOfxParamTypeRGBA)) {
        for (int i = 0; i < 4; ++i) p->dvals[i] = va_arg(args, double);
        return kOfxStatOK;
    }
    if (p->type == QLatin1String(kOfxParamTypeString)) {
        const char *s = va_arg(args, const char *);
        p->sval = s ? QByteArray(s) : QByteArray();
        return kOfxStatOK;
    }
    return kOfxStatErrUnsupported;
}

OfxStatus paramGetValue(OfxParamHandle p, ...)
{
    va_list args;
    va_start(args, p);
    const OfxStatus st = paramGetValueVa(p, args);
    va_end(args);
    return st;
}

OfxStatus paramGetValueAtTime(OfxParamHandle p, OfxTime /*time*/, ...)
{
    va_list args;
    va_start(args, p);
    const OfxStatus st = paramGetValueVa(p, args);
    va_end(args);
    return st;
}

OfxStatus paramSetValue(OfxParamHandle p, ...)
{
    va_list args;
    va_start(args, p);
    const OfxStatus st = paramSetValueVa(p, args);
    va_end(args);
    return st;
}

OfxStatus paramSetValueAtTime(OfxParamHandle p, OfxTime /*time*/, ...)
{
    va_list args;
    va_start(args, p);
    const OfxStatus st = paramSetValueVa(p, args);
    va_end(args);
    return st;
}

const OfxParameterSuiteV1 g_parameterSuite = {
    paramDefine, paramGetHandle, paramSetGetPropertySet, paramGetPropertySet,
    paramGetValue, paramGetValueAtTime, paramSetValue, paramSetValueAtTime
};

// ── 3. OfxImageEffectSuiteV1 ─────────────────────────────────────────────────

OfxStatus ieGetPropertySet(OfxImageEffectHandle ie, OfxPropertySetHandle *propHandle)
{
    if (!ie || !propHandle) return kOfxStatErrBadHandle;
    *propHandle = &ie->props;
    return kOfxStatOK;
}

OfxStatus ieGetParamSet(OfxImageEffectHandle ie, OfxParamSetHandle *paramSet)
{
    if (!ie || !paramSet) return kOfxStatErrBadHandle;
    *paramSet = &ie->paramSet;
    return kOfxStatOK;
}

OfxStatus ieClipDefine(OfxImageEffectHandle ie, const char *name, OfxPropertySetHandle *propertySet)
{
    if (!ie || !name) return kOfxStatErrBadHandle;
    const QString key = QString::fromUtf8(name);
    if (ie->clipsByName.contains(key)) {
        if (propertySet) *propertySet = &ie->clipsByName[key]->props;
        return kOfxStatOK;
    }
    auto c = std::make_unique<OfxImageClipStruct>();
    c->name = key;
    propSetString(&c->props, kOfxPropName, 0, name);
    OfxImageClipStruct *raw = c.get();
    ie->clips.push_back(std::move(c));
    ie->clipsByName.insert(key, raw);
    if (propertySet) *propertySet = &raw->props;
    return kOfxStatOK;
}

OfxStatus ieClipGetHandle(OfxImageEffectHandle ie, const char *name,
                          OfxImageClipHandle *clip, OfxPropertySetHandle *propertySet)
{
    if (!ie || !name || !clip) return kOfxStatErrBadHandle;
    auto *found = ie->clipsByName.value(QString::fromUtf8(name), nullptr);
    if (!found) return kOfxStatErrUnknown;
    *clip = found;
    if (propertySet) *propertySet = &found->props;
    return kOfxStatOK;
}

OfxStatus ieClipGetPropertySet(OfxImageClipHandle clip, OfxPropertySetHandle *propHandle)
{
    if (!clip || !propHandle) return kOfxStatErrBadHandle;
    *propHandle = &clip->props;
    return kOfxStatOK;
}

OfxStatus ieClipGetImage(OfxImageClipHandle clip, OfxTime /*time*/, const OfxRectD * /*region*/,
                         OfxPropertySetHandle *imageHandle)
{
    if (!clip || !imageHandle || !clip->boundImage || clip->boundImage->isNull())
        return kOfxStatFailed;

    auto *imgProp = new extplugin::OfxPropertySetStruct();
    QImage *img = clip->boundImage;
    propSetPointer(imgProp, kOfxImagePropData, 0, img->bits());
    propSetInt(imgProp, kOfxImagePropRowBytes, 0, static_cast<int>(img->bytesPerLine()));
    const int bounds[4] = {0, 0, img->width(), img->height()};
    propSetIntN(imgProp, kOfxImagePropBounds, 4, bounds);
    propSetString(imgProp, kOfxImagePropPixelDepth, 0, kOfxBitDepthByte);
    propSetString(imgProp, kOfxImagePropComponents, 0, kOfxImageComponentRGBA);
    *imageHandle = imgProp;
    return kOfxStatOK;
}

OfxStatus ieClipReleaseImage(OfxPropertySetHandle imageHandle)
{
    delete imageHandle;
    return kOfxStatOK;
}

int ieAbort(OfxImageEffectHandle /*ie*/)
{
    return 0;
}

const OfxImageEffectSuiteV1 g_imageEffectSuite = {
    ieGetPropertySet, ieGetParamSet, ieClipDefine, ieClipGetHandle,
    ieClipGetPropertySet, ieClipGetImage, ieClipReleaseImage, ieAbort
};

// ── 4. OfxMemorySuiteV1 ──────────────────────────────────────────────────────

OfxStatus memoryAlloc(void * /*handle*/, size_t nBytes, void **allocatedData)
{
    if (!allocatedData || nBytes == 0) return kOfxStatErrValue;
    void *ptr = std::malloc(nBytes);
    if (!ptr) return kOfxStatErrMemory;
    std::memset(ptr, 0, nBytes);
    g_liveOfxAllocs.fetch_add(1, std::memory_order_relaxed);
    *allocatedData = ptr;
    return kOfxStatOK;
}

OfxStatus memoryFree(void *allocatedData)
{
    if (!allocatedData) return kOfxStatErrBadHandle;
    std::free(allocatedData);
    g_liveOfxAllocs.fetch_sub(1, std::memory_order_relaxed);
    return kOfxStatOK;
}

const OfxMemorySuiteV1 g_memorySuite = {
    memoryAlloc, memoryFree
};

// ── 5. OfxMultiThreadSuiteV1 ─────────────────────────────────────────────────

OfxStatus mtMultiThread(OfxThreadFunctionV1 func, unsigned int nThreads, void *customArg)
{
    if (!func) return kOfxStatErrValue;
    const unsigned int hw = std::max(1u, std::thread::hardware_concurrency());
    const unsigned int count = (nThreads == 0) ? hw : std::min(nThreads, 64u);
    if (count <= 1) {
        tls_threadIndex = 0;
        tls_isSpawned = true;
        func(0, 1, customArg);
        tls_isSpawned = false;
        return kOfxStatOK;
    }
    std::vector<std::thread> workers;
    workers.reserve(count);
    for (unsigned int i = 0; i < count; ++i) {
        workers.emplace_back([func, i, count, customArg]() {
            tls_threadIndex = i;
            tls_isSpawned = true;
            func(i, count, customArg);
            tls_isSpawned = false;
        });
    }
    for (auto &t : workers)
        t.join();
    return kOfxStatOK;
}

OfxStatus mtNumCPUs(unsigned int *nCPUs)
{
    if (!nCPUs) return kOfxStatErrValue;
    *nCPUs = std::max(1u, std::thread::hardware_concurrency());
    return kOfxStatOK;
}

OfxStatus mtIndex(unsigned int *threadIndex)
{
    if (!threadIndex) return kOfxStatErrValue;
    *threadIndex = tls_threadIndex;
    return kOfxStatOK;
}

int mtIsSpawnedThread(void)
{
    return tls_isSpawned ? 1 : 0;
}

OfxStatus mtMutexCreate(OfxMutexHandle *mutex, int lockCount)
{
    if (!mutex) return kOfxStatErrValue;
    auto *m = new OfxMutexStruct();
    for (int i = 0; i < lockCount; ++i)
        m->mtx.lock();
    *mutex = m;
    return kOfxStatOK;
}

OfxStatus mtMutexDestroy(const OfxMutexHandle mutex)
{
    if (!mutex) return kOfxStatErrBadHandle;
    delete mutex;
    return kOfxStatOK;
}

OfxStatus mtMutexLock(const OfxMutexHandle mutex)
{
    if (!mutex) return kOfxStatErrBadHandle;
    mutex->mtx.lock();
    return kOfxStatOK;
}

OfxStatus mtMutexUnLock(const OfxMutexHandle mutex)
{
    if (!mutex) return kOfxStatErrBadHandle;
    mutex->mtx.unlock();
    return kOfxStatOK;
}

OfxStatus mtMutexTryLock(const OfxMutexHandle mutex)
{
    if (!mutex) return kOfxStatErrBadHandle;
    return mutex->mtx.try_lock() ? kOfxStatOK : kOfxStatFailed;
}

const OfxMultiThreadSuiteV1 g_multiThreadSuite = {
    mtMultiThread, mtNumCPUs, mtIndex, mtIsSpawnedThread,
    mtMutexCreate, mtMutexDestroy, mtMutexLock, mtMutexUnLock, mtMutexTryLock
};

} // namespace

const void *fetchOfxFullSuite(OfxPropertySetHandle /*host*/, const char *suiteName, int suiteVersion)
{
    if (!suiteName || suiteVersion != 1)
        return nullptr;
    if (std::strcmp(suiteName, kOfxPropertySuite) == 0)    return &g_propertySuite;
    if (std::strcmp(suiteName, kOfxParameterSuite) == 0)   return &g_parameterSuite;
    if (std::strcmp(suiteName, kOfxImageEffectSuite) == 0) return &g_imageEffectSuite;
    if (std::strcmp(suiteName, kOfxMemorySuite) == 0)      return &g_memorySuite;
    if (std::strcmp(suiteName, kOfxMultiThreadSuite) == 0) return &g_multiThreadSuite;
    return nullptr;
}

OfxHost *globalOfxFullHost()
{
    static extplugin::OfxPropertySetStruct hostProps;
    static OfxHost host = []() {
        propSetString(&hostProps, kOfxPropName, 0, "v-simple-editor");
        propSetString(&hostProps, kOfxPropLabel, 0, "V Simple Editor OpenFX 1.4 Host");
        OfxHost h{};
        h.host = &hostProps;
        h.fetchSuite = fetchOfxFullSuite;
        return h;
    }();
    return &host;
}

OfxPropertySetHandle createPropertySet()
{
    return new extplugin::OfxPropertySetStruct();
}

void destroyPropertySet(OfxPropertySetHandle propSet)
{
    delete propSet;
}

int activeOfxMemoryAllocations()
{
    return g_liveOfxAllocs.load(std::memory_order_relaxed);
}

// ============================================================================
// OfxFullEffectPluginAdapter
// ============================================================================

struct OfxFullEffectPluginAdapter::InstanceImpl {
    OfxImageEffectStruct effect;
    QMutex renderMutex;
};

OfxFullEffectPluginAdapter::OfxFullEffectPluginAdapter(
    const OfxPlugin *plugin,
    const QString &displayName,
    std::shared_ptr<QLibrary> libraryOwner)
    : m_plugin(plugin)
    , m_displayName(displayName)
    , m_libraryOwner(std::move(libraryOwner))
    , m_inst(std::make_unique<InstanceImpl>())
{
    if (!m_plugin || !m_plugin->mainEntry)
        return;

    if (m_plugin->setHost)
        m_plugin->setHost(globalOfxFullHost());

    const OfxStatus loadSt = m_plugin->mainEntry(kOfxActionLoad, nullptr, nullptr, nullptr);
    if (loadSt != kOfxStatOK && loadSt != kOfxStatReplyDefault)
        return;

    m_plugin->mainEntry(kOfxActionDescribe, &m_inst->effect, nullptr, nullptr);

    extplugin::OfxPropertySetStruct ctxArgs;
    propSetString(&ctxArgs, kOfxImageEffectPropContext, 0, kOfxImageEffectContextFilter);
    m_plugin->mainEntry(kOfxImageEffectActionDescribeInContext, &m_inst->effect, &ctxArgs, nullptr);

    // Ensure Source and Output clips exist even if plugin did not explicitly define them
    ieClipDefine(&m_inst->effect, "Source", nullptr);
    ieClipDefine(&m_inst->effect, "Output", nullptr);

    const OfxStatus createSt = m_plugin->mainEntry(kOfxActionCreateInstance, &m_inst->effect, nullptr, nullptr);
    if (createSt != kOfxStatOK && createSt != kOfxStatReplyDefault) {
        m_plugin->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);
        return;
    }

    // Export defined double/int params into EffectPlugin::ParamDef
    for (const auto &up : m_inst->effect.paramSet.params) {
        ParamDef def;
        def.name = up->name;
        double defVal = 0.0, minVal = -1000.0, maxVal = 1000.0;
        if (propGetDouble(&up->props, kOfxParamPropDefault, 0, &defVal) == kOfxStatOK)
            up->dvals[0] = defVal;
        propGetDouble(&up->props, kOfxParamPropMin, 0, &minVal);
        propGetDouble(&up->props, kOfxParamPropMax, 0, &maxVal);
        def.defaultValue = up->dvals[0];
        def.min = minVal;
        def.max = maxVal;
        m_paramDefs.append(def);
    }

    m_loaded = true;
}

OfxFullEffectPluginAdapter::~OfxFullEffectPluginAdapter()
{
    if (m_loaded && m_plugin && m_plugin->mainEntry) {
        m_plugin->mainEntry(kOfxActionDestroyInstance, &m_inst->effect, nullptr, nullptr);
        m_plugin->mainEntry(kOfxActionUnload, nullptr, nullptr, nullptr);
    }
}

QString OfxFullEffectPluginAdapter::description() const
{
    const QString id = (m_plugin && m_plugin->pluginIdentifier)
        ? QString::fromUtf8(m_plugin->pluginIdentifier) : m_displayName;
    return QStringLiteral("OpenFX 1.4 Full-Suite Plugin (%1)").arg(id);
}

QImage OfxFullEffectPluginAdapter::process(const QImage &input, const QVector<double> &params) const
{
    if (!m_loaded || !m_plugin || !m_plugin->mainEntry || input.isNull())
        return input;

    QMutexLocker lock(&m_inst->renderMutex);

    // Sync positional params into OfxParamSetStruct
    for (int i = 0; i < params.size() && i < static_cast<int>(m_inst->effect.paramSet.params.size()); ++i) {
        auto *p = m_inst->effect.paramSet.params[i].get();
        if (p->type == QLatin1String(kOfxParamTypeDouble)) {
            p->dvals[0] = params[i];
        } else if (p->type == QLatin1String(kOfxParamTypeInteger) || p->type == QLatin1String(kOfxParamTypeBoolean)) {
            p->ival = static_cast<int>(params[i]);
        }
    }

    QImage srcRgba = (input.format() == QImage::Format_RGBA8888)
        ? input.copy() : input.convertToFormat(QImage::Format_RGBA8888);
    QImage dstRgba(srcRgba.size(), QImage::Format_RGBA8888);
    dstRgba.fill(Qt::transparent);

    if (auto *srcClip = m_inst->effect.clipsByName.value(QStringLiteral("Source"), nullptr))
        srcClip->boundImage = &srcRgba;
    if (auto *dstClip = m_inst->effect.clipsByName.value(QStringLiteral("Output"), nullptr))
        dstClip->boundImage = &dstRgba;

    extplugin::OfxPropertySetStruct renderArgs;
    propSetDouble(&renderArgs, kOfxPropTime, 0, 0.0);
    const int win[4] = {0, 0, srcRgba.width(), srcRgba.height()};
    propSetIntN(&renderArgs, kOfxImageEffectPropRenderWindow, 4, win);

    const OfxStatus st = m_plugin->mainEntry(
        kOfxImageEffectActionRender, &m_inst->effect, &renderArgs, nullptr);

    if (auto *srcClip = m_inst->effect.clipsByName.value(QStringLiteral("Source"), nullptr))
        srcClip->boundImage = nullptr;
    if (auto *dstClip = m_inst->effect.clipsByName.value(QStringLiteral("Output"), nullptr))
        dstClip->boundImage = nullptr;

    return (st == kOfxStatOK) ? dstRgba : input;
}

QVector<std::shared_ptr<OfxFullEffectPluginAdapter>> loadOfxFullBundleBinary(
    const QString &binaryPath, bool registerInRegistry, QString *errorOut)
{
    QVector<std::shared_ptr<OfxFullEffectPluginAdapter>> result;
    auto lib = std::make_shared<QLibrary>(binaryPath);
    if (!lib->load()) {
        if (errorOut) *errorOut = lib->errorString();
        return result;
    }
    auto getNum = reinterpret_cast<extplugin::OfxGetNumberOfPluginsFn>(lib->resolve("OfxGetNumberOfPlugins"));
    auto getPlug = reinterpret_cast<extplugin::OfxGetPluginFn>(lib->resolve("OfxGetPlugin"));
    if (!getNum || !getPlug) {
        if (errorOut) *errorOut = QStringLiteral("Missing OfxGetNumberOfPlugins/OfxGetPlugin exports");
        return result;
    }
    const int count = getNum();
    for (int i = 0; i < count; ++i) {
        OfxPlugin *p = getPlug(i);
        if (!p || !p->mainEntry) continue;
        const QString name = p->pluginIdentifier
            ? QString::fromUtf8(p->pluginIdentifier)
            : QStringLiteral("OpenFX_%1").arg(i);
        auto adapter = std::make_shared<OfxFullEffectPluginAdapter>(p, name, lib);
        if (adapter->isLoaded()) {
            if (registerInRegistry)
                PluginRegistry::instance().registerPlugin(adapter);
            result.append(adapter);
        }
    }
    return result;
}

} // namespace ofxfull
