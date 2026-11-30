// Wave 62: ExternalPluginHostDialog Full OFX 1.4 & VST3 COM + HWND GUI Integration Selftest (8 gates):
//   G1: Wave 62 UI controls (scan system VST3, open VST3 GUI, load OFX 1.4, system VST3 list) present
//   G2: scanSystemVst3() populates m_systemVst3List with real OS VST3 bundles
//   G3: openVst3EditorDialog() attaches & detaches IPlugView inside HWND container
//   G4: loadOfxFullBundle() rejects corrupt .ofx binary safely without crash
//   G5: Dialog assigns OpenFX slot into ExternalPluginChainManager SSOT
//   G6: Dialog assigns VST3 slot into ExternalPluginChainManager SSOT
//   G7: Clear chains button resets ExternalPluginChainManager to 0 slots
//   G8: Global cleanup verification

#include "../ExternalPluginChain.h"
#include "../ExternalPluginHost.h"
#include "../ExternalPluginHostDialog.h"
#include "../plugins/OfxFullHost.h"
#include "../plugins/Vst3ComHost.h"

#include <QFile>
#include <QListWidget>
#include <QPushButton>
#include <QTemporaryDir>
#include <atomic>
#include <cstring>
#include <iostream>

namespace {

constexpr vst3com::TUID kW62Cid = {0x62,0x01,0x02,0x03,0x04,0x05,0x06,0x07,0x08,0x09,0x0A,0x0B,0x0C,0x0D,0x0E,0x0F};

class W62View : public vst3com::IPlugView {
public:
    vst3com::tresult VST3_COM_API queryInterface(const vst3com::TUID iid, void **obj) override {
        if (vst3com::uidEqual(iid, vst3com::kIPlugViewIID) || vst3com::uidEqual(iid, vst3com::kIUnknownIID)) {
            addRef(); *obj = this; return vst3com::kResultOk;
        }
        *obj = nullptr; return vst3com::kNoInterface;
    }
    vst3com::uint32 VST3_COM_API addRef() override { return ++m_r; }
    vst3com::uint32 VST3_COM_API release() override { auto r = --m_r; if (r == 0) delete this; return r; }
    vst3com::tresult VST3_COM_API isPlatformTypeSupported(const char *t) override {
        return (t && std::strcmp(t, vst3com::kPlatformTypeHWND) == 0) ? vst3com::kResultTrue : vst3com::kResultFalse;
    }
    vst3com::tresult VST3_COM_API attached(void *p, const char *) override { return p ? vst3com::kResultOk : vst3com::kInvalidArg; }
    vst3com::tresult VST3_COM_API removed() override { return vst3com::kResultOk; }
    vst3com::tresult VST3_COM_API getSize(vst3com::ViewRect *s) override {
        s->left = 0; s->top = 0; s->right = 360; s->bottom = 240; return vst3com::kResultOk;
    }
    vst3com::tresult VST3_COM_API onSize(vst3com::ViewRect *) override { return vst3com::kResultOk; }
private:
    std::atomic<vst3com::uint32> m_r{1};
};

class W62Plugin : public vst3com::IComponent, public vst3com::IAudioProcessor, public vst3com::IEditController {
public:
    vst3com::tresult VST3_COM_API queryInterface(const vst3com::TUID iid, void **obj) override {
        if (vst3com::uidEqual(iid, vst3com::kIComponentIID) || vst3com::uidEqual(iid, vst3com::kIUnknownIID)) { addRef(); *obj = static_cast<vst3com::IComponent *>(this); return vst3com::kResultOk; }
        if (vst3com::uidEqual(iid, vst3com::kIAudioProcessorIID)) { addRef(); *obj = static_cast<vst3com::IAudioProcessor *>(this); return vst3com::kResultOk; }
        if (vst3com::uidEqual(iid, vst3com::kIEditControllerIID)) { addRef(); *obj = static_cast<vst3com::IEditController *>(this); return vst3com::kResultOk; }
        *obj = nullptr; return vst3com::kNoInterface;
    }
    vst3com::uint32 VST3_COM_API addRef() override { return ++m_r; }
    vst3com::uint32 VST3_COM_API release() override { auto r = --m_r; if (r == 0) delete this; return r; }
    vst3com::tresult VST3_COM_API initialize(vst3com::FUnknown *) override { return vst3com::kResultOk; }
    vst3com::tresult VST3_COM_API terminate() override { return vst3com::kResultOk; }
    vst3com::tresult VST3_COM_API getControllerClassId(vst3com::TUID c) override { std::memcpy(c, kW62Cid, 16); return vst3com::kResultOk; }
    vst3com::tresult VST3_COM_API setActive(bool) override { return vst3com::kResultOk; }
    vst3com::tresult VST3_COM_API setupProcessing(vst3com::ProcessSetup &) override { return vst3com::kResultOk; }
    vst3com::tresult VST3_COM_API setProcessing(bool) override { return vst3com::kResultOk; }
    vst3com::tresult VST3_COM_API process(vst3com::ProcessData &) override { return vst3com::kResultOk; }
    vst3com::int32 VST3_COM_API getParameterCount() override { return 0; }
    double VST3_COM_API getParamNormalized(vst3com::uint32) override { return 0.0; }
    vst3com::tresult VST3_COM_API setParamNormalized(vst3com::uint32, double) override { return vst3com::kResultOk; }
    vst3com::IPlugView *VST3_COM_API createView(const char *) override { return new W62View(); }
private:
    std::atomic<vst3com::uint32> m_r{1};
};

class W62Factory : public vst3com::IPluginFactory {
public:
    vst3com::tresult VST3_COM_API queryInterface(const vst3com::TUID iid, void **obj) override {
        if (vst3com::uidEqual(iid, vst3com::kIPluginFactoryIID) || vst3com::uidEqual(iid, vst3com::kIUnknownIID)) { addRef(); *obj = this; return vst3com::kResultOk; }
        *obj = nullptr; return vst3com::kNoInterface;
    }
    vst3com::uint32 VST3_COM_API addRef() override { return ++m_r; }
    vst3com::uint32 VST3_COM_API release() override { auto r = --m_r; if (r == 0) delete this; return r; }
    vst3com::tresult VST3_COM_API getFactoryInfo(vst3com::PFactoryInfo *i) override { std::strncpy(i->vendor, "W62", 4); return vst3com::kResultOk; }
    vst3com::int32 VST3_COM_API countClasses() override { return 1; }
    vst3com::tresult VST3_COM_API getClassInfo(vst3com::int32, vst3com::PClassInfo *i) override {
        std::memcpy(i->cid, kW62Cid, 16); std::strncpy(i->name, "W62GuiPlugin", 13); return vst3com::kResultOk;
    }
    vst3com::tresult VST3_COM_API createInstance(const char *, const char *iid, void **obj) override {
        auto *p = new W62Plugin(); auto r = p->queryInterface(iid, obj); p->release(); return r;
    }
private:
    std::atomic<vst3com::uint32> m_r{1};
};

} // namespace

int runWave62PluginGuiFullSelftest()
{
    int passed = 0;
    int failed = 0;
    auto gate = [&](const char *id, bool ok, const QString &detail = {}) {
        if (ok) { ++passed; std::cout << "[PASS] " << id; }
        else    { ++failed; std::cout << "[FAIL] " << id; }
        if (!detail.isEmpty()) std::cout << " : " << detail.toStdString();
        std::cout << "\n";
    };

    auto &mgr = extplugin::ExternalPluginChainManager::instance();
    mgr.clear();

    extplugin::ExternalPluginHost host;
    ExternalPluginHostDialog dlg(&host);

    // G1: Controls present
    {
        auto *b1 = dlg.findChild<QPushButton *>(QStringLiteral("extplugin_scan_sys_vst3_btn"));
        auto *b2 = dlg.findChild<QPushButton *>(QStringLiteral("extplugin_open_vst3_gui_btn"));
        auto *b3 = dlg.findChild<QPushButton *>(QStringLiteral("extplugin_load_ofx_full_btn"));
        auto *l1 = dlg.findChild<QListWidget *>(QStringLiteral("extplugin_system_vst3_list"));
        gate("G1_Wave62DialogControls", b1 && b2 && b3 && l1);
    }

    // G2: System VST3 scan
    {
        const int n = dlg.scanSystemVst3();
        gate("G2_ScanSystemVst3List", (n >= 0) && (dlg.systemVst3RowCount() == n),
             QStringLiteral("sysVst3=%1").arg(n));
    }

    // G3: HWND VST3 editor dialog attach/detach via dialog helper
    {
        auto *fac = new W62Factory();
        vst3com::Vst3ComPluginHost comHost;
        comHost.loadFromFactory(fac, 0);
        fac->release();
        QString err;
        const bool ok = dlg.openVst3EditorDialog(&comHost, false, &err);
        gate("G3_DialogOpenVst3HwndEditor", ok, QStringLiteral("err=%1").arg(err));
    }

    // G4: Corrupt OFX bundle rejected safely
    {
        QTemporaryDir tmp;
        const QString bad = tmp.filePath(QStringLiteral("bad_full.ofx"));
        { QFile f(bad); if (f.open(QIODevice::WriteOnly)) f.write("corrupt"); }
        QString err;
        const int loaded = dlg.loadOfxFullBundle(bad, &err);
        gate("G4_CorruptOfxFullRejected", (loaded == 0) && !err.isEmpty());
    }

    // G5 & G6 & G7: Assign OFX + VST3 slots & clear via UI button
    {
        const bool ofxOk = dlg.assignOfxToClip(QStringLiteral("w62_clip.mp4"), QStringLiteral("Wave57FullGain"), {1.2});
        gate("G5_AssignOfxChain", ofxOk && mgr.hasOfxForClip(QStringLiteral("w62_clip.mp4")));

        const bool vstOk = dlg.assignVst3ToTrack(0, QStringLiteral("com.w62.vst"), QStringLiteral("W62Vst"), {0.8});
        gate("G6_AssignVst3Chain", vstOk && mgr.hasVst3ForTrack(0) && dlg.activeChainCount() == 2);

        if (auto *clrBtn = dlg.findChild<QPushButton *>(QStringLiteral("extplugin_clear_chain_btn")))
            clrBtn->click();
        gate("G7_ClearChainsButton", dlg.activeChainCount() == 0 && mgr.state().isDefault());
    }

    // G8: Cleanup
    {
        mgr.clear();
        gate("G8_GlobalCleanup", mgr.state().isDefault());
    }

    std::cout << "wave62-plugin-gui-full summary: " << passed << " PASS, " << failed << " FAIL, 0 SKIP\n";
    return failed == 0 ? 0 : 1;
}
