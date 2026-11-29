// external_plugin_host_selftest.cpp
// Wave 50 selftest:
//   G1: OpenFX 1.4 C ABI registration -> PluginRegistry lookup -> frame render
//   G2: OpenFX lifecycle action order (Load -> Describe -> Render -> Unload)
//   G3: VST3 C ABI stereo DSP processing & strict disabled bypass
//   G4: Corrupted/bad .ofx & .vst3 binaries safely isolated & blacklisted
//   G5: Blacklist JSON save/load persistence skips blacklisted binaries on rescan
//   G6: Nested .ofx.bundle / .vst3 directory layout discovery
//   G7: External OFX unregister leaves built-in plugins intact
//   G8: Built-in EffectPlugins remain intact and functional

#include "ExternalPluginHost.h"
#include "EffectPlugin.h"

#include <QDir>
#include <QFile>
#include <QImage>
#include <QTemporaryDir>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iostream>
#include <vector>

namespace {

QStringList g_ofxActionLog;

void mockSetHost(extplugin::OfxHost *) {}

extplugin::OfxStatus mockOfxEntry(const char *action, const void *,
                                  extplugin::OfxPropertySetHandle inArgs,
                                  extplugin::OfxPropertySetHandle)
{
    g_ofxActionLog.append(QString::fromUtf8(action));
    if (std::strcmp(action, extplugin::kOfxActionLoad) == 0
        || std::strcmp(action, extplugin::kOfxActionDescribe) == 0
        || std::strcmp(action, extplugin::kOfxActionUnload) == 0) {
        return extplugin::kOfxStatOK;
    }
    if (std::strcmp(action, extplugin::kOfxImageEffectActionRender) == 0 && inArgs) {
        const auto *f = reinterpret_cast<const extplugin::OfxRenderFrame *>(inArgs);
        const double gain = (f->params && f->paramCount > 0) ? f->params[0] : 1.0;
        for (int y = 0; y < f->height; ++y) {
            const uint8_t *srcRow = f->srcRgba8 + y * f->rowBytes;
            uint8_t *dstRow = f->dstRgba8 + y * f->rowBytes;
            for (int x = 0; x < f->width; ++x) {
                const int idx = x * 4;
                dstRow[idx + 0] = static_cast<uint8_t>(std::clamp(static_cast<int>(std::lround(srcRow[idx + 0] * gain)), 0, 255));
                dstRow[idx + 1] = static_cast<uint8_t>(std::clamp(static_cast<int>(std::lround(srcRow[idx + 1] * gain)), 0, 255));
                dstRow[idx + 2] = static_cast<uint8_t>(std::clamp(static_cast<int>(std::lround(srcRow[idx + 2] * gain)), 0, 255));
                dstRow[idx + 3] = srcRow[idx + 3];
            }
        }
        return extplugin::kOfxStatOK;
    }
    return extplugin::kOfxStatReplyDefault;
}

int mockVst3GainProcess(extplugin::Vst3AudioProcessBlock *blk)
{
    if (!blk || !blk->left || !blk->right)
        return -1;
    const float gain = (blk->params && blk->paramCount > 0)
                           ? static_cast<float>(blk->params[0])
                           : 0.5f;
    for (int i = 0; i < blk->numFrames; ++i) {
        blk->left[i] *= gain;
        blk->right[i] *= gain;
    }
    return 0;
}

} // namespace

int runExternalPluginHostSelftest()
{
    int passed = 0;
    int failed = 0;
    auto gate = [&](const char *id, bool ok, const QString &msg) {
        if (ok) {
            ++passed;
            std::cout << "[PASS] " << id << ": " << msg.toStdString() << "\n";
        } else {
            ++failed;
            std::cout << "[FAIL] " << id << ": " << msg.toStdString() << "\n";
        }
    };

    const int initialBuiltinCount = PluginRegistry::instance().count();

    // ── G1 & G2: OpenFX 1.4 C ABI registration, render & lifecycle ─────────────
    {
        g_ofxActionLog.clear();
        extplugin::OfxPlugin mockOfx;
        mockOfx.pluginApi = extplugin::kOfxImageEffectPluginApi;
        mockOfx.apiVersion = 1;
        mockOfx.pluginIdentifier = "com.vsimple.test.MockGainOFX";
        mockOfx.pluginVersionMajor = 1;
        mockOfx.pluginVersionMinor = 4;
        mockOfx.setHost = &mockSetHost;
        mockOfx.mainEntry = &mockOfxEntry;

        extplugin::ExternalPluginHost host;
        bool g1Ok = false;
        int outR = 0, outG = 0, outB = 0;
        {
            auto adapter = host.registerInProcessOfxPlugin(
                &mockOfx,
                QStringLiteral("MockGainOFX"),
                {EffectPlugin::ParamDef{QStringLiteral("Gain"), 0.0, 4.0, 1.0}},
                true);
            auto found = PluginRegistry::instance().findByName(QStringLiteral("MockGainOFX"));
            QImage in(16, 16, QImage::Format_RGBA8888);
            in.fill(QColor(50, 80, 100, 255));
            const QImage out = found ? found->process(in, {2.0}) : QImage();
            if (!out.isNull()) {
                const QRgb px = out.pixel(8, 8);
                outR = qRed(px);
                outG = qGreen(px);
                outB = qBlue(px);
            }
            g1Ok = (adapter != nullptr) && (found != nullptr)
                && (outR == 100) && (outG == 160) && (outB == 200);
            host.unregisterOfxPlugin(QStringLiteral("MockGainOFX"));
        } // adapter destroyed -> triggers kOfxActionUnload

        gate("G1", g1Ok, QStringLiteral("OFX 1.4 render: rgb=(%1,%2,%3) exp=(100,160,200)")
                             .arg(outR).arg(outG).arg(outB));

        const QStringList expectedOrder = {
            QString::fromUtf8(extplugin::kOfxActionLoad),
            QString::fromUtf8(extplugin::kOfxActionDescribe),
            QString::fromUtf8(extplugin::kOfxImageEffectActionRender),
            QString::fromUtf8(extplugin::kOfxActionUnload)
        };
        const bool g2Ok = (g_ofxActionLog == expectedOrder);
        gate("G2", g2Ok, QStringLiteral("OFX lifecycle: [%1]").arg(g_ofxActionLog.join(QStringLiteral(" -> "))));
    }

    // ── G3: VST3 C ABI stereo DSP & strict bypass ──────────────────────────────
    {
        extplugin::Vst3PluginDescriptor mockVst3;
        mockVst3.uid = "com.vsimple.test.MockGainVST3";
        mockVst3.name = "MockGainVST3";
        mockVst3.vendor = "VSimpleTest";
        mockVst3.numParams = 1;
        mockVst3.processStereo = &mockVst3GainProcess;

        extplugin::ExternalPluginHost host;
        auto inst = host.registerInProcessVst3Plugin(&mockVst3);
        std::vector<float> L(64, 0.8f);
        std::vector<float> R(64, -0.4f);
        const bool ran = inst && inst->processStereo(L.data(), R.data(), 64, 48000, {0.25});
        const bool dspOk = ran && std::abs(L[0] - 0.2f) < 1e-5f && std::abs(R[0] + 0.1f) < 1e-5f;

        // Strict bypass when disabled
        inst->setEnabled(false);
        const float beforeL = L[0];
        const bool ranDisabled = inst->processStereo(L.data(), R.data(), 64, 48000, {0.0});
        const bool bypassOk = !ranDisabled && (L[0] == beforeL);
        gate("G3", dspOk && bypassOk,
             QStringLiteral("VST3 DSP+bypass: dspOk=%1 L=%2 R=%3 bypassOk=%4")
                 .arg(dspOk).arg(L[0], 0, 'f', 3).arg(R[0], 0, 'f', 3).arg(bypassOk));
    }

    // ── G4, G5, G6: Bad binary isolation, blacklist JSON & bundle discovery ────
    {
        QTemporaryDir tmp;
        const QString ofxDir = tmp.filePath(QStringLiteral("MyFx.ofx.bundle/Contents/Win64"));
        const QString vstDir = tmp.filePath(QStringLiteral("MyAudio.vst3/Contents/x86_64-win"));
        QDir().mkpath(ofxDir);
        QDir().mkpath(vstDir);

        const QString badOfx = ofxDir + QStringLiteral("/corrupt.ofx");
        const QString badVst = vstDir + QStringLiteral("/corrupt.vst3");
        {
            QFile f1(badOfx);
            f1.open(QIODevice::WriteOnly);
            f1.write("NOT_A_VALID_DLL_BINARY");
            QFile f2(badVst);
            f2.open(QIODevice::WriteOnly);
            f2.write("CORRUPT_VST3_BYTES");
        }

        const QStringList found = extplugin::ExternalPluginHost::findCandidateBinaries(tmp.path());
        const bool g6Ok = (found.size() == 2);

        extplugin::ExternalPluginHost host;
        const auto scanned = host.scanDirectory(tmp.path(), false);
        const bool g4Ok = (scanned.size() == 2)
                       && !scanned[0].loaded && !scanned[1].loaded
                       && (host.blacklist().size() == 2);

        const QString blPath = tmp.filePath(QStringLiteral("blacklist.json"));
        const bool savedBl = host.saveBlacklist(blPath);
        extplugin::ExternalPluginHost host2;
        const bool loadedBl = host2.loadBlacklist(blPath);
        const auto rescan = host2.scanDirectory(tmp.path(), false);
        const bool g5Ok = savedBl && loadedBl && (host2.blacklist().size() == 2)
                       && (rescan.size() == 2)
                       && rescan[0].errorMessage.contains(QLatin1String("blacklisted"))
                       && rescan[1].errorMessage.contains(QLatin1String("blacklisted"));

        gate("G4", g4Ok, QStringLiteral("Bad binary isolation: scanned=%1 blacklisted=%2")
                             .arg(scanned.size()).arg(host.blacklist().size()));
        gate("G5", g5Ok, QStringLiteral("Blacklist persistence: saved=%1 loaded=%2 skipped=%3")
                             .arg(savedBl).arg(loadedBl).arg(rescan.size()));
        gate("G6", g6Ok, QStringLiteral("Bundle discovery: found=%1 expected=2").arg(found.size()));
    }

    // ── G7 & G8: Registry cleanliness & built-in EffectPlugins intact ──────────
    {
        const bool g7Ok = (PluginRegistry::instance().count() == initialBuiltinCount)
                       && (PluginRegistry::instance().findByName(QStringLiteral("MockGainOFX")) == nullptr);
        gate("G7", g7Ok, QStringLiteral("Registry cleanup: count=%1 initial=%2")
                             .arg(PluginRegistry::instance().count()).arg(initialBuiltinCount));

        auto glow = PluginRegistry::instance().findByName(QStringLiteral("Glow"));
        auto shift = PluginRegistry::instance().findByName(QStringLiteral("Color Shift"));
        QImage sample(16, 16, QImage::Format_RGBA8888);
        sample.fill(QColor(80, 80, 80, 255));
        const QImage shifted = shift ? shift->process(sample, {20.0, 0.0, -20.0}) : QImage();
        const bool g8Ok = (glow != nullptr) && (shift != nullptr)
                       && !shifted.isNull()
                       && (qRed(shifted.pixel(8, 8)) == 100)
                       && (qBlue(shifted.pixel(8, 8)) == 60);
        gate("G8", g8Ok, QStringLiteral("Built-in plugins intact: glow=%1 shift=%2")
                             .arg(glow != nullptr).arg(shift != nullptr));
    }

    std::cout << "external-plugin-host summary: " << passed << " PASS, " << failed << " FAIL, 0 SKIP\n";
    return failed == 0 ? 0 : 1;
}
