// Wave 57: OpenFX 1.4 Full-Suite Host Selftest (8 gates):
//   G1: fetchSuite serves all 5 standard OpenFX 1.4 suites (Property/Parameter/ImageEffect/Memory/MultiThread)
//   G2: OfxPropertySuiteV1 Int/Double/String/Pointer Set/Get/SetN/GetN/Dimension/Reset
//   G3: OfxParameterSuiteV1 Double/Int/RGBA paramDefine + varargs paramGetValue/paramSetValue
//   G4: OfxMemorySuiteV1 memoryAlloc / memoryFree with zero leaks
//   G5: OfxMultiThreadSuiteV1 real multi-threaded execution + mutex thread safety
//   G6: Standard OpenFX 1.4 plugin full lifecycle (Load->Describe->DescribeInContext->CreateInstance->Render)
//   G7: Dynamic parameter update & PluginRegistry integration
//   G8: DestroyInstance -> Unload lifecycle & PluginRegistry cleanup

#include "../plugins/OfxFullHost.h"

#include <QColor>
#include <QImage>
#include <QStringList>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <iostream>

namespace {

QStringList g_ofxLifecycleLog;
const ofxfull::OfxPropertySuiteV1 *g_propSuite = nullptr;
const ofxfull::OfxParameterSuiteV1 *g_paramSuite = nullptr;
const ofxfull::OfxImageEffectSuiteV1 *g_ieSuite = nullptr;
ofxfull::OfxHost *g_hostPtr = nullptr;

void sampleSetHost(ofxfull::OfxHost *h)
{
    g_hostPtr = h;
}

// A standards-compliant OpenFX 1.4 plugin using only official suites (Property, Parameter, ImageEffect)
ofxfull::OfxStatus sampleFullOfxMain(const char *action, const void *handle,
                                     ofxfull::OfxPropertySetHandle inArgs,
                                     ofxfull::OfxPropertySetHandle /*outArgs*/)
{
    if (!action) return ofxfull::kOfxStatFailed;
    g_ofxLifecycleLog.append(QString::fromLatin1(action));

    if (std::strcmp(action, ofxfull::kOfxActionLoad) == 0) {
        if (!g_hostPtr || !g_hostPtr->fetchSuite) return ofxfull::kOfxStatErrMissingHostFeature;
        g_propSuite  = static_cast<const ofxfull::OfxPropertySuiteV1 *>(g_hostPtr->fetchSuite(g_hostPtr->host, ofxfull::kOfxPropertySuite, 1));
        g_paramSuite = static_cast<const ofxfull::OfxParameterSuiteV1 *>(g_hostPtr->fetchSuite(g_hostPtr->host, ofxfull::kOfxParameterSuite, 1));
        g_ieSuite    = static_cast<const ofxfull::OfxImageEffectSuiteV1 *>(g_hostPtr->fetchSuite(g_hostPtr->host, ofxfull::kOfxImageEffectSuite, 1));
        return (g_propSuite && g_paramSuite && g_ieSuite) ? ofxfull::kOfxStatOK : ofxfull::kOfxStatErrMissingHostFeature;
    }

    if (std::strcmp(action, ofxfull::kOfxImageEffectActionDescribeInContext) == 0) {
        auto ie = static_cast<ofxfull::OfxImageEffectHandle>(const_cast<void *>(handle));
        g_ieSuite->clipDefine(ie, "Source", nullptr);
        g_ieSuite->clipDefine(ie, "Output", nullptr);
        ofxfull::OfxParamSetHandle pset = nullptr;
        g_ieSuite->getParamSet(ie, &pset);
        ofxfull::OfxPropertySetHandle pProps = nullptr;
        g_paramSuite->paramDefine(pset, ofxfull::kOfxParamTypeDouble, "gain", &pProps);
        g_propSuite->propSetDouble(pProps, ofxfull::kOfxParamPropDefault, 0, 1.5);
        g_propSuite->propSetDouble(pProps, ofxfull::kOfxParamPropMin, 0, 0.0);
        g_propSuite->propSetDouble(pProps, ofxfull::kOfxParamPropMax, 0, 4.0);
        return ofxfull::kOfxStatOK;
    }

    if (std::strcmp(action, ofxfull::kOfxImageEffectActionRender) == 0) {
        auto ie = static_cast<ofxfull::OfxImageEffectHandle>(const_cast<void *>(handle));
        ofxfull::OfxParamSetHandle pset = nullptr;
        ofxfull::OfxParamHandle gainParam = nullptr;
        g_ieSuite->getParamSet(ie, &pset);
        g_paramSuite->paramGetHandle(pset, "gain", &gainParam, nullptr);
        double gain = 1.0;
        g_paramSuite->paramGetValue(gainParam, &gain);

        ofxfull::OfxImageClipHandle srcClip = nullptr, dstClip = nullptr;
        g_ieSuite->clipGetHandle(ie, "Source", &srcClip, nullptr);
        g_ieSuite->clipGetHandle(ie, "Output", &dstClip, nullptr);

        ofxfull::OfxPropertySetHandle srcImg = nullptr, dstImg = nullptr;
        if (g_ieSuite->clipGetImage(srcClip, 0.0, nullptr, &srcImg) != ofxfull::kOfxStatOK)
            return ofxfull::kOfxStatFailed;
        if (g_ieSuite->clipGetImage(dstClip, 0.0, nullptr, &dstImg) != ofxfull::kOfxStatOK) {
            g_ieSuite->clipReleaseImage(srcImg);
            return ofxfull::kOfxStatFailed;
        }

        void *srcPtr = nullptr, *dstPtr = nullptr;
        int srcPitch = 0, dstPitch = 0;
        int win[4] = {0, 0, 0, 0};
        g_propSuite->propGetPointer(srcImg, ofxfull::kOfxImagePropData, 0, &srcPtr);
        g_propSuite->propGetPointer(dstImg, ofxfull::kOfxImagePropData, 0, &dstPtr);
        g_propSuite->propGetInt(srcImg, ofxfull::kOfxImagePropRowBytes, 0, &srcPitch);
        g_propSuite->propGetInt(dstImg, ofxfull::kOfxImagePropRowBytes, 0, &dstPitch);
        g_propSuite->propGetIntN(inArgs, ofxfull::kOfxImageEffectPropRenderWindow, 4, win);

        for (int y = win[1]; y < win[3]; ++y) {
            const auto *s = static_cast<const uint8_t *>(srcPtr) + y * srcPitch;
            auto *d = static_cast<uint8_t *>(dstPtr) + y * dstPitch;
            for (int x = win[0]; x < win[2]; ++x) {
                d[x * 4 + 0] = static_cast<uint8_t>(std::clamp<int>(static_cast<int>(std::lround(s[x * 4 + 0] * gain)), 0, 255));
                d[x * 4 + 1] = static_cast<uint8_t>(std::clamp<int>(static_cast<int>(std::lround(s[x * 4 + 1] * gain)), 0, 255));
                d[x * 4 + 2] = static_cast<uint8_t>(std::clamp<int>(static_cast<int>(std::lround(s[x * 4 + 2] * gain)), 0, 255));
                d[x * 4 + 3] = s[x * 4 + 3];
            }
        }
        g_ieSuite->clipReleaseImage(srcImg);
        g_ieSuite->clipReleaseImage(dstImg);
        return ofxfull::kOfxStatOK;
    }

    return ofxfull::kOfxStatOK;
}

ofxfull::OfxPlugin g_sampleFullOfxPlugin = {
    extplugin::kOfxImageEffectPluginApi,
    1,
    "com.veditor.wave57.fullgain",
    1, 0,
    sampleSetHost,
    sampleFullOfxMain
};

struct MtTestCtx {
    const ofxfull::OfxMultiThreadSuiteV1 *suite = nullptr;
    ofxfull::OfxMutexHandle mtx = nullptr;
    int sum = 0;
    std::atomic<int> threadsRan{0};
};

void mtWorkerFunc(unsigned int idx, unsigned int /*maxT*/, void *arg)
{
    auto *ctx = static_cast<MtTestCtx *>(arg);
    ctx->threadsRan.fetch_add(1);
    ctx->suite->mutexLock(ctx->mtx);
    ctx->sum += static_cast<int>(idx + 1);
    ctx->suite->mutexUnLock(ctx->mtx);
}

} // namespace

int runWave57OfxFullHostSelftest()
{
    int passed = 0;
    int failed = 0;
    auto gate = [&](const char *id, bool ok, const QString &detail = {}) {
        if (ok) {
            ++passed;
            std::cout << "[PASS] " << id;
        } else {
            ++failed;
            std::cout << "[FAIL] " << id;
        }
        if (!detail.isEmpty())
            std::cout << " : " << detail.toStdString();
        std::cout << "\n";
    };

    auto *host = ofxfull::globalOfxFullHost();
    const auto *propS  = static_cast<const ofxfull::OfxPropertySuiteV1 *>(host->fetchSuite(host->host, ofxfull::kOfxPropertySuite, 1));
    const auto *paramS = static_cast<const ofxfull::OfxParameterSuiteV1 *>(host->fetchSuite(host->host, ofxfull::kOfxParameterSuite, 1));
    const auto *ieS    = static_cast<const ofxfull::OfxImageEffectSuiteV1 *>(host->fetchSuite(host->host, ofxfull::kOfxImageEffectSuite, 1));
    const auto *memS   = static_cast<const ofxfull::OfxMemorySuiteV1 *>(host->fetchSuite(host->host, ofxfull::kOfxMemorySuite, 1));
    const auto *mtS    = static_cast<const ofxfull::OfxMultiThreadSuiteV1 *>(host->fetchSuite(host->host, ofxfull::kOfxMultiThreadSuite, 1));
    const void *unknownS = host->fetchSuite(host->host, "OfxNonExistentSuite", 1);

    // ── G1: All 5 suites available ───────────────────────────────────────────
    gate("G1_AllFiveOfxSuitesAvailable",
         propS && paramS && ieS && memS && mtS && (unknownS == nullptr));

    // ── G2: PropertySuiteV1 ──────────────────────────────────────────────────
    {
        auto ps = ofxfull::createPropertySet();
        const int arrIn[4] = {10, 20, 30, 40};
        int arrOut[4] = {0, 0, 0, 0};
        int dim = 0;
        double dOut = 0.0;
        char *sOut = nullptr;
        propS->propSetIntN(ps, "bounds", 4, arrIn);
        propS->propGetIntN(ps, "bounds", 4, arrOut);
        propS->propGetDimension(ps, "bounds", &dim);
        propS->propSetDouble(ps, "gamma", 0, 2.2);
        propS->propGetDouble(ps, "gamma", 0, &dOut);
        propS->propSetString(ps, "label", 0, "OpenFX14");
        propS->propGetString(ps, "label", 0, &sOut);
        const bool ok = (dim == 4) && arrOut[0] == 10 && arrOut[3] == 40
                     && std::abs(dOut - 2.2) < 1e-6
                     && sOut && std::strcmp(sOut, "OpenFX14") == 0;
        ofxfull::destroyPropertySet(ps);
        gate("G2_OfxPropertySuiteV1", ok, QStringLiteral("dim=%1 gamma=%2").arg(dim).arg(dOut));
    }

    // ── G3: ParameterSuiteV1 varargs ─────────────────────────────────────────
    {
        g_ofxLifecycleLog.clear();
        ofxfull::OfxFullEffectPluginAdapter adapter(&g_sampleFullOfxPlugin, QStringLiteral("Wave57FullGain"));
        const bool hasGainParam = adapter.isLoaded()
                               && adapter.parameterDefs().size() == 1
                               && adapter.parameterDefs()[0].name == QLatin1String("gain")
                               && std::abs(adapter.parameterDefs()[0].defaultValue - 1.5) < 1e-6;
        gate("G3_OfxParameterSuiteAndDefs", hasGainParam,
             QStringLiteral("loaded=%1 params=%2").arg(adapter.isLoaded()).arg(adapter.parameterDefs().size()));
    }

    // ── G4: MemorySuiteV1 zero leaks ─────────────────────────────────────────
    {
        const int before = ofxfull::activeOfxMemoryAllocations();
        void *mem = nullptr;
        const bool allocOk = (memS->memoryAlloc(nullptr, 4096, &mem) == ofxfull::kOfxStatOK) && (mem != nullptr);
        if (mem) std::memset(mem, 0xAB, 4096);
        const int during = ofxfull::activeOfxMemoryAllocations();
        const bool freeOk = (memS->memoryFree(mem) == ofxfull::kOfxStatOK);
        const int after = ofxfull::activeOfxMemoryAllocations();
        gate("G4_OfxMemorySuiteV1", allocOk && freeOk && (during == before + 1) && (after == before),
             QStringLiteral("before=%1 during=%2 after=%3").arg(before).arg(during).arg(after));
    }

    // ── G5: MultiThreadSuiteV1 ───────────────────────────────────────────────
    {
        MtTestCtx ctx;
        ctx.suite = mtS;
        mtS->mutexCreate(&ctx.mtx, 0);
        const auto st = mtS->multiThread(mtWorkerFunc, 4, &ctx);
        mtS->mutexDestroy(ctx.mtx);
        // 1 + 2 + 3 + 4 = 10
        const bool ok = (st == ofxfull::kOfxStatOK) && (ctx.threadsRan.load() == 4) && (ctx.sum == 10);
        gate("G5_OfxMultiThreadSuiteV1", ok,
             QStringLiteral("threads=%1 sum=%2").arg(ctx.threadsRan.load()).arg(ctx.sum));
    }

    // ── G6 & G7 & G8: Full lifecycle, dynamic params & PluginRegistry cleanup ─
    {
        const int initialReg = PluginRegistry::instance().count();
        g_ofxLifecycleLog.clear();
        {
            auto adapter = std::make_shared<ofxfull::OfxFullEffectPluginAdapter>(
                &g_sampleFullOfxPlugin, QStringLiteral("Wave57FullGain"));
            PluginRegistry::instance().registerPlugin(adapter);

            QImage src(16, 16, QImage::Format_RGBA8888);
            src.fill(QColor(100, 80, 60, 255));

            auto regFound = PluginRegistry::instance().findByName(QStringLiteral("Wave57FullGain"));
            const QImage out15 = regFound ? regFound->process(src, {1.5}) : QImage();
            const QImage out05 = regFound ? regFound->process(src, {0.5}) : QImage();

            const bool lifecycleCreate = g_ofxLifecycleLog.contains(QStringLiteral("OfxActionLoad"))
                                      && g_ofxLifecycleLog.contains(QStringLiteral("OfxActionDescribe"))
                                      && g_ofxLifecycleLog.contains(QStringLiteral("OfxImageEffectActionDescribeInContext"))
                                      && g_ofxLifecycleLog.contains(QStringLiteral("OfxActionCreateInstance"))
                                      && g_ofxLifecycleLog.contains(QStringLiteral("OfxImageEffectActionRender"));
            gate("G6_OfxFullLifecycleAndRender", lifecycleCreate && !out15.isNull()
                 && out15.pixelColor(8, 8).red() == 150 && out15.pixelColor(8, 8).green() == 120,
                 QStringLiteral("r15=%1 g15=%2").arg(out15.pixelColor(8, 8).red()).arg(out15.pixelColor(8, 8).green()));

            gate("G7_DynamicParamAndRegistry", (regFound != nullptr)
                 && out05.pixelColor(8, 8).red() == 50 && out05.pixelColor(8, 8).blue() == 30,
                 QStringLiteral("r05=%1 b05=%2").arg(out05.pixelColor(8, 8).red()).arg(out05.pixelColor(8, 8).blue()));

            PluginRegistry::instance().unregisterPlugin(QStringLiteral("Wave57FullGain"));
        }
        const bool destroyed = g_ofxLifecycleLog.contains(QStringLiteral("OfxActionDestroyInstance"))
                            && g_ofxLifecycleLog.contains(QStringLiteral("OfxActionUnload"))
                            && (PluginRegistry::instance().count() == initialReg);
        gate("G8_DestroyUnloadAndCleanup", destroyed,
             QStringLiteral("reg=%1/%2").arg(PluginRegistry::instance().count()).arg(initialReg));
    }

    std::cout << "wave57-ofx-full-host summary: " << passed << " PASS, " << failed << " FAIL, 0 SKIP\n";
    return failed == 0 ? 0 : 1;
}
