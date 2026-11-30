// Wave 58: VST3 COM ABI Host & HWND Plugin GUI Embedding Selftest (8 gates):
//   G1: COM FUnknown ref-counting & queryInterface (IComponent / IAudioProcessor / IEditController / unknown IID)
//   G2: IPluginFactory class enumeration & createInstance
//   G3: Lifecycle initialize -> setupProcessing -> setActive(true) -> setProcessing(true)
//   G4: IAudioProcessor::process stereo float32 DSP & strict bypass
//   G5: IEditController setParamNormalized / getParamNormalized drives DSP gain in real time
//   G6: IPlugView + Vst3EditorDialog HWND native embedding (isPlatformTypeSupported -> getSize -> attached -> removed)
//   G7: Invalid module safe failure & discoverSystemVst3Bundles smoke
//   G8: Full shutdown (setProcessing(false) -> setActive(false) -> terminate -> release) with zero leaked COM objects

#include "../plugins/Vst3ComHost.h"

#include <QTemporaryDir>
#include <QFile>
#include <atomic>
#include <cmath>
#include <cstring>
#include <iostream>
#include <vector>

namespace {

std::atomic<int> g_liveComObjects{0};
constexpr vst3com::TUID kMockGainCid = {0x11,0x22,0x33,0x44,0x55,0x66,0x77,0x88,0x99,0xAA,0xBB,0xCC,0xDD,0xEE,0xFF,0x01};

class MockPlugView : public vst3com::IPlugView
{
public:
    bool attachedCalled = false;
    bool removedCalled = false;
    void *lastParent = nullptr;

    MockPlugView() { g_liveComObjects.fetch_add(1); }
    ~MockPlugView() override { g_liveComObjects.fetch_sub(1); }

    vst3com::tresult VST3_COM_API queryInterface(const vst3com::TUID iid, void **obj) override
    {
        if (vst3com::uidEqual(iid, vst3com::kIPlugViewIID) || vst3com::uidEqual(iid, vst3com::kIUnknownIID)) {
            addRef();
            *obj = static_cast<vst3com::IPlugView *>(this);
            return vst3com::kResultOk;
        }
        *obj = nullptr;
        return vst3com::kNoInterface;
    }
    vst3com::uint32 VST3_COM_API addRef() override { return ++m_refs; }
    vst3com::uint32 VST3_COM_API release() override
    {
        const auto r = --m_refs;
        if (r == 0) delete this;
        return r;
    }

    vst3com::tresult VST3_COM_API isPlatformTypeSupported(const char *type) override
    {
        return (type && std::strcmp(type, vst3com::kPlatformTypeHWND) == 0)
            ? vst3com::kResultTrue : vst3com::kResultFalse;
    }
    vst3com::tresult VST3_COM_API attached(void *parent, const char *type) override
    {
        if (!parent || !type || std::strcmp(type, vst3com::kPlatformTypeHWND) != 0)
            return vst3com::kInvalidArg;
        attachedCalled = true;
        lastParent = parent;
        return vst3com::kResultOk;
    }
    vst3com::tresult VST3_COM_API removed() override
    {
        removedCalled = true;
        lastParent = nullptr;
        return vst3com::kResultOk;
    }
    vst3com::tresult VST3_COM_API getSize(vst3com::ViewRect *size) override
    {
        if (!size) return vst3com::kInvalidArg;
        size->left = 0; size->top = 0; size->right = 480; size->bottom = 320;
        return vst3com::kResultOk;
    }
    vst3com::tresult VST3_COM_API onSize(vst3com::ViewRect *) override { return vst3com::kResultOk; }

private:
    std::atomic<vst3com::uint32> m_refs{1};
};

// Single-component VST3 COM plugin implementing IComponent + IAudioProcessor + IEditController
class MockVst3GainPlugin : public vst3com::IComponent,
                           public vst3com::IAudioProcessor,
                           public vst3com::IEditController
{
public:
    bool initialized = false;
    bool terminated = false;
    bool active = false;
    bool processing = false;
    double gainParam = 0.5;
    MockPlugView *lastViewRaw = nullptr;

    MockVst3GainPlugin() { g_liveComObjects.fetch_add(1); }
    ~MockVst3GainPlugin() override { g_liveComObjects.fetch_sub(1); }

    vst3com::tresult VST3_COM_API queryInterface(const vst3com::TUID iid, void **obj) override
    {
        if (vst3com::uidEqual(iid, vst3com::kIComponentIID) || vst3com::uidEqual(iid, vst3com::kIUnknownIID)) {
            addRef(); *obj = static_cast<vst3com::IComponent *>(this); return vst3com::kResultOk;
        }
        if (vst3com::uidEqual(iid, vst3com::kIAudioProcessorIID)) {
            addRef(); *obj = static_cast<vst3com::IAudioProcessor *>(this); return vst3com::kResultOk;
        }
        if (vst3com::uidEqual(iid, vst3com::kIEditControllerIID)) {
            addRef(); *obj = static_cast<vst3com::IEditController *>(this); return vst3com::kResultOk;
        }
        *obj = nullptr;
        return vst3com::kNoInterface;
    }
    vst3com::uint32 VST3_COM_API addRef() override { return ++m_refs; }
    vst3com::uint32 VST3_COM_API release() override
    {
        const auto r = --m_refs;
        if (r == 0) delete this;
        return r;
    }

    // IPluginBase (shared)
    vst3com::tresult VST3_COM_API initialize(vst3com::FUnknown *) override { initialized = true; return vst3com::kResultOk; }
    vst3com::tresult VST3_COM_API terminate() override { terminated = true; return vst3com::kResultOk; }

    // IComponent
    vst3com::tresult VST3_COM_API getControllerClassId(vst3com::TUID cid) override
    {
        std::memcpy(cid, kMockGainCid, 16);
        return vst3com::kResultOk;
    }
    vst3com::tresult VST3_COM_API setActive(bool state) override { active = state; return vst3com::kResultOk; }

    // IAudioProcessor
    vst3com::tresult VST3_COM_API setupProcessing(vst3com::ProcessSetup &setup) override
    {
        return (setup.sampleRate > 0.0 && setup.maxSamplesPerBlock > 0) ? vst3com::kResultOk : vst3com::kInvalidArg;
    }
    vst3com::tresult VST3_COM_API setProcessing(bool state) override { processing = state; return vst3com::kResultOk; }
    vst3com::tresult VST3_COM_API process(vst3com::ProcessData &data) override
    {
        if (!data.inputs || !data.outputs || data.numSamples <= 0) return vst3com::kInvalidArg;
        float *inL  = data.inputs[0].channelBuffers32[0];
        float *inR  = data.inputs[0].channelBuffers32[1];
        float *outL = data.outputs[0].channelBuffers32[0];
        float *outR = data.outputs[0].channelBuffers32[1];
        const float g = static_cast<float>(gainParam);
        for (int i = 0; i < data.numSamples; ++i) {
            outL[i] = inL[i] * g;
            outR[i] = inR[i] * g;
        }
        return vst3com::kResultOk;
    }

    // IEditController
    vst3com::int32 VST3_COM_API getParameterCount() override { return 1; }
    double VST3_COM_API getParamNormalized(vst3com::uint32 id) override { return (id == 0) ? gainParam : 0.0; }
    vst3com::tresult VST3_COM_API setParamNormalized(vst3com::uint32 id, double value) override
    {
        if (id != 0) return vst3com::kInvalidArg;
        gainParam = value;
        return vst3com::kResultOk;
    }
    vst3com::IPlugView *VST3_COM_API createView(const char *name) override
    {
        if (!name || std::strcmp(name, vst3com::kViewTypeEditor) != 0) return nullptr;
        auto *v = new MockPlugView();
        lastViewRaw = v;
        return v;
    }

private:
    std::atomic<vst3com::uint32> m_refs{1};
};

class MockPluginFactory : public vst3com::IPluginFactory
{
public:
    MockPluginFactory() { g_liveComObjects.fetch_add(1); }
    ~MockPluginFactory() override { g_liveComObjects.fetch_sub(1); }

    vst3com::tresult VST3_COM_API queryInterface(const vst3com::TUID iid, void **obj) override
    {
        if (vst3com::uidEqual(iid, vst3com::kIPluginFactoryIID) || vst3com::uidEqual(iid, vst3com::kIUnknownIID)) {
            addRef(); *obj = static_cast<vst3com::IPluginFactory *>(this); return vst3com::kResultOk;
        }
        *obj = nullptr;
        return vst3com::kNoInterface;
    }
    vst3com::uint32 VST3_COM_API addRef() override { return ++m_refs; }
    vst3com::uint32 VST3_COM_API release() override
    {
        const auto r = --m_refs;
        if (r == 0) delete this;
        return r;
    }

    vst3com::tresult VST3_COM_API getFactoryInfo(vst3com::PFactoryInfo *info) override
    {
        if (!info) return vst3com::kInvalidArg;
        std::strncpy(info->vendor, "VEditorAudioLab", sizeof(info->vendor) - 1);
        return vst3com::kResultOk;
    }
    vst3com::int32 VST3_COM_API countClasses() override { return 1; }
    vst3com::tresult VST3_COM_API getClassInfo(vst3com::int32 index, vst3com::PClassInfo *info) override
    {
        if (index != 0 || !info) return vst3com::kInvalidArg;
        std::memcpy(info->cid, kMockGainCid, 16);
        info->cardinality = 1;
        std::strncpy(info->category, "Audio Module Class", sizeof(info->category) - 1);
        std::strncpy(info->name, "Wave58ComGain", sizeof(info->name) - 1);
        return vst3com::kResultOk;
    }
    vst3com::tresult VST3_COM_API createInstance(const char *cid, const char *iid, void **obj) override
    {
        if (!cid || !iid || !obj) return vst3com::kInvalidArg;
        if (!vst3com::uidEqual(cid, kMockGainCid)) return vst3com::kNoInterface;
        auto *plug = new MockVst3GainPlugin();
        const auto res = plug->queryInterface(iid, obj);
        plug->release();
        return res;
    }

private:
    std::atomic<vst3com::uint32> m_refs{1};
};

} // namespace

int runWave58Vst3ComHostSelftest()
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

    g_liveComObjects.store(0);

    // ── G1: COM queryInterface & ref counting ────────────────────────────────
    {
        auto *plug = new MockVst3GainPlugin();
        void *pComp = nullptr, *pProc = nullptr, *pCtrl = nullptr, *pBad = nullptr;
        constexpr vst3com::TUID kBadIid = {1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16};
        const bool ok = (plug->queryInterface(vst3com::kIComponentIID, &pComp) == vst3com::kResultOk)
                     && (plug->queryInterface(vst3com::kIAudioProcessorIID, &pProc) == vst3com::kResultOk)
                     && (plug->queryInterface(vst3com::kIEditControllerIID, &pCtrl) == vst3com::kResultOk)
                     && (plug->queryInterface(kBadIid, &pBad) == vst3com::kNoInterface && pBad == nullptr);
        if (pComp) static_cast<vst3com::FUnknown *>(pComp)->release();
        if (pProc) static_cast<vst3com::FUnknown *>(pProc)->release();
        if (pCtrl) static_cast<vst3com::FUnknown *>(pCtrl)->release();
        plug->release();
        gate("G1_ComQueryInterfaceAndRefCount", ok && g_liveComObjects.load() == 0,
             QStringLiteral("ok=%1 live=%2").arg(ok).arg(g_liveComObjects.load()));
    }

    // ── G2..G6 & G8: Full host lifecycle, DSP, params, HWND editor, cleanup ──
    {
        auto *factory = new MockPluginFactory();
        vst3com::Vst3ComPluginHost host;
        QString err;
        const bool loaded = host.loadFromFactory(factory, 0, &err);
        factory->release();

        gate("G2_FactoryEnumAndCreateInstance",
             loaded && host.pluginName() == QLatin1String("Wave58ComGain")
             && host.vendorName() == QLatin1String("VEditorAudioLab")
             && host.classes().size() == 1,
             QStringLiteral("name=%1 vendor=%2 err=%3").arg(host.pluginName(), host.vendorName(), err));

        const bool activated = host.setupAndActivate(48000.0, 512) && host.isActive();
        gate("G3_SetupActivateLifecycle", activated);

        // G4: Stereo float32 DSP (default gain=0.5) & strict bypass
        std::vector<float> L = {0.8f, -0.4f}, R = {-0.6f, 0.2f};
        const bool procOk = host.processStereo(L.data(), R.data(), 2)
                         && std::abs(L[0] - 0.4f) < 1e-5f
                         && std::abs(R[0] - (-0.3f)) < 1e-5f;
        host.setBypassed(true);
        std::vector<float> bL = {0.8f, -0.4f}, bR = {-0.6f, 0.2f};
        const bool bypOk = host.processStereo(bL.data(), bR.data(), 2)
                        && (bL[0] == 0.8f) && (bR[0] == -0.6f);
        host.setBypassed(false);
        gate("G4_AudioProcessorDspAndBypass", procOk && bypOk,
             QStringLiteral("proc=%1 byp=%2").arg(procOk).arg(bypOk));

        // G5: IEditController parameter change drives DSP gain
        const bool setOk = host.setParamNormalized(0, 0.25)
                        && std::abs(host.getParamNormalized(0) - 0.25) < 1e-6;
        std::vector<float> pL = {0.8f, 0.4f}, pR = {0.8f, 0.4f};
        const bool gainApplied = host.processStereo(pL.data(), pR.data(), 2)
                              && std::abs(pL[0] - 0.2f) < 1e-5f;
        gate("G5_EditControllerParamToDsp", setOk && gainApplied && host.parameterCount() == 1,
             QStringLiteral("set=%1 L0=%2").arg(setOk).arg(pL[0]));

        // G6: IPlugView + Vst3EditorDialog HWND native embedding
        {
            vst3com::Vst3EditorDialog dlg(&host);
            QString attachErr;
            const bool attached = dlg.attachView(&attachErr) && dlg.isViewAttached()
                               && dlg.embeddedViewSize() == QSize(480, 320);
            dlg.detachView();
            const bool detached = !dlg.isViewAttached();
            gate("G6_PlugViewHwndEmbedding", attached && detached,
                 QStringLiteral("attached=%1 size=%2x%3 detached=%4 err=%5")
                     .arg(attached).arg(dlg.embeddedViewSize().width())
                     .arg(dlg.embeddedViewSize().height()).arg(detached).arg(attachErr));
        }

        // G8: Shutdown & zero COM leaks
        host.unload();
        gate("G8_ShutdownZeroComLeaks", !host.isLoaded() && g_liveComObjects.load() == 0,
             QStringLiteral("live=%1").arg(g_liveComObjects.load()));
    }

    // ── G7: Invalid module guard & system VST3 discovery ─────────────────────
    {
        QTemporaryDir tmp;
        const QString badPath = tmp.filePath(QStringLiteral("corrupt.vst3"));
        { QFile f(badPath); if (f.open(QIODevice::WriteOnly)) f.write("invalid"); }

        vst3com::Vst3ComPluginHost host;
        QString err;
        const bool badRejected = !host.loadModule(badPath, 0, &err) && !host.isLoaded();
        const QStringList sysBundles = vst3com::discoverSystemVst3Bundles();
        gate("G7_BadModuleGuardAndSystemScan", badRejected && (sysBundles.size() >= 0),
             QStringLiteral("rejected=%1 sysVst3=%2").arg(badRejected).arg(sysBundles.size()));
    }

    std::cout << "wave58-vst3-com-host summary: " << passed << " PASS, " << failed << " FAIL, 0 SKIP\n";
    return failed == 0 ? 0 : 1;
}
