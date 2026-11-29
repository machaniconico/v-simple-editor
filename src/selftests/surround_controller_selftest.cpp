// surround_controller_selftest.cpp
// Wave 49 selftest:
//   G1: 5.1ch VBAP constant-power invariant & corner speaker isolation
//   G2: LFE send & divergence uniform distribution
//   G3: ITU-R BS.775 5.1 -> Stereo downmix exact coefficients
//   G4: 5.1ch WAVE_FORMAT_EXTENSIBLE WAV export header & payload validation
//   G5: HardwareControllerRouter Speed Editor & Tangent presets dispatch
//   G6: MIDI Learn dynamic binding & subsequent dispatch
//   G7: ControllerProfile & SurroundPanParams JSON round-trip
//   G8: Unmapped & NaN controller events safely ignored

#include "HardwareController.h"
#include "SurroundPanner.h"

#include <QDataStream>
#include <QFile>
#include <QTemporaryDir>

#include <cmath>
#include <cstdint>
#include <iostream>
#include <limits>
#include <vector>

int runSurroundControllerSelftest()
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

    // ── G1: 5.1 VBAP constant-power invariant & corner isolation ───────────────
    {
        auto mainPower = [](const std::array<double, 6> &g) {
            return g[surround::FL]*g[surround::FL] + g[surround::FR]*g[surround::FR]
                 + g[surround::FC]*g[surround::FC] + g[surround::BL]*g[surround::BL]
                 + g[surround::BR]*g[surround::BR];
        };
        bool powerOk = true;
        const double pts[][2] = {{-1,1},{1,1},{-1,-1},{1,-1},{0,1},{0,-1},{0,0},{0.4,-0.3}};
        for (const auto &pt : pts) {
            surround::SurroundPanParams p;
            p.panX = pt[0];
            p.panY = pt[1];
            p.centerWeight = 0.5;
            const auto g = surround::computeVbapGains(p);
            if (std::abs(mainPower(g) - 1.0) > 1e-5)
                powerOk = false;
        }
        surround::SurroundPanParams flP{-1.0, 1.0, 0.0, 0.0, 0.0};
        surround::SurroundPanParams brP{ 1.0,-1.0, 0.0, 0.0, 0.0};
        surround::SurroundPanParams fcP{ 0.0, 1.0, 1.0, 0.0, 0.0};
        const auto gFL = surround::computeVbapGains(flP);
        const auto gBR = surround::computeVbapGains(brP);
        const auto gFC = surround::computeVbapGains(fcP);
        const bool cornerOk = std::abs(gFL[surround::FL] - 1.0) < 1e-5
                           && std::abs(gBR[surround::BR] - 1.0) < 1e-5
                           && std::abs(gFC[surround::FC] - 1.0) < 1e-5;
        gate("G1", powerOk && cornerOk,
             QStringLiteral("5.1 VBAP constant-power=%1 corners(FL=%2,BR=%3,FC=%4)")
                 .arg(powerOk)
                 .arg(gFL[surround::FL], 0, 'f', 3)
                 .arg(gBR[surround::BR], 0, 'f', 3)
                 .arg(gFC[surround::FC], 0, 'f', 3));
    }

    // ── G2: LFE send & divergence distribution ─────────────────────────────────
    {
        surround::SurroundPanParams p;
        p.panX = -1.0;
        p.panY = 1.0;
        p.lfeSend = 0.75;
        p.divergence = 1.0; // uniform power 0.2 across all 5 main speakers -> sqrt(0.2) ~= 0.4472
        const auto g = surround::computeVbapGains(p);
        const double expMain = std::sqrt(0.2);
        const bool ok = std::abs(g[surround::LFE] - 0.75) < 1e-5
                     && std::abs(g[surround::FL] - expMain) < 1e-5
                     && std::abs(g[surround::FR] - expMain) < 1e-5
                     && std::abs(g[surround::FC] - expMain) < 1e-5
                     && std::abs(g[surround::BL] - expMain) < 1e-5
                     && std::abs(g[surround::BR] - expMain) < 1e-5;
        gate("G2", ok,
             QStringLiteral("LFE=%1 divergence main=(%2,%3,%4,%5,%6)")
                 .arg(g[surround::LFE], 0, 'f', 2)
                 .arg(g[surround::FL], 0, 'f', 3).arg(g[surround::FR], 0, 'f', 3)
                 .arg(g[surround::FC], 0, 'f', 3).arg(g[surround::BL], 0, 'f', 3)
                 .arg(g[surround::BR], 0, 'f', 3));
    }

    // ── G3: ITU-R BS.775 stereo downmix exact coefficients ─────────────────────
    {
        // Frame 0: FC=1.0, Frame 1: BL=1.0, Frame 2: BR=1.0, Frame 3: FL=0.5, FR=0.25
        const float in51[4 * 6] = {
            0, 0, 1, 0, 0, 0,
            0, 0, 0, 0, 1, 0,
            0, 0, 0, 0, 0, 1,
            0.5f, 0.25f, 0, 0, 0, 0
        };
        float st[4 * 2]{};
        surround::downmix51ToStereo(in51, st, 4, false);
        const float k = 0.70710678f;
        const bool ok = std::abs(st[0] - k) < 1e-5f && std::abs(st[1] - k) < 1e-5f
                     && std::abs(st[2] - k) < 1e-5f && std::abs(st[3] - 0.0f) < 1e-5f
                     && std::abs(st[4] - 0.0f) < 1e-5f && std::abs(st[5] - k) < 1e-5f
                     && std::abs(st[6] - 0.5f) < 1e-5f && std::abs(st[7] - 0.25f) < 1e-5f;
        gate("G3", ok, QStringLiteral("ITU-R BS.775 downmix: fc=(%1,%2) bl=(%3,%4) br=(%5,%6)")
                           .arg(st[0], 0, 'f', 4).arg(st[1], 0, 'f', 4)
                           .arg(st[2], 0, 'f', 4).arg(st[3], 0, 'f', 4)
                           .arg(st[4], 0, 'f', 4).arg(st[5], 0, 'f', 4));
    }

    // ── G4: 5.1ch WAVE_FORMAT_EXTENSIBLE WAV export ────────────────────────────
    {
        QTemporaryDir tmp;
        const QString wavPath = tmp.filePath(QStringLiteral("test_51.wav"));
        const int frames = 480;
        std::vector<float> mono(frames, 0.5f);
        std::vector<float> buf51(frames * 6, 0.0f);
        surround::SurroundPanParams p{0.0, 1.0, 1.0, 0.5, 0.0};
        surround::panMonoTo51(mono.data(), buf51.data(), frames, p);

        QString err;
        const bool written = surround::writeWav51(wavPath, buf51.data(), frames, 48000, &err);
        QFile f(wavPath);
        uint16_t fmtTag = 0, ch = 0, bps = 0;
        uint32_t sr = 0, mask = 0;
        bool headerOk = false;
        if (written && f.open(QIODevice::ReadOnly)) {
            QByteArray bytes = f.readAll();
            if (bytes.size() == 68 + frames * 6 * 2) {
                QDataStream ds(bytes);
                ds.setByteOrder(QDataStream::LittleEndian);
                ds.skipRawData(20); // RIFF + size + WAVE + "fmt " + chunkSize
                ds >> fmtTag >> ch >> sr;
                ds.skipRawData(6);  // byteRate + blockAlign
                ds >> bps;
                ds.skipRawData(4);  // cbSize + validBits
                ds >> mask;
                headerOk = (fmtTag == 0xFFFE) && (ch == 6) && (sr == 48000)
                        && (bps == 16) && (mask == 0x3F);
            }
        }
        gate("G4", written && headerOk,
             QStringLiteral("5.1 WAV export: written=%1 fmt=0x%2 ch=%3 sr=%4 mask=0x%5")
                 .arg(written).arg(fmtTag, 0, 16).arg(ch).arg(sr).arg(mask, 0, 16));
    }

    // ── G5: HardwareControllerRouter presets dispatch ──────────────────────────
    {
        hwctrl::HardwareControllerRouter router;
        router.setProfile(hwctrl::builtinProfile(QStringLiteral("speed_editor")));
        double jogAccum = 0.0;
        int splitCount = 0;
        router.registerHandler(QStringLiteral("transport.jog"), [&](const QString &, double v) {
            jogAccum += v;
        });
        router.registerHandler(QStringLiteral("edit.split_at_playhead"), [&](const QString &, double) {
            ++splitCount;
        });
        const bool r1 = router.dispatchEvent({hwctrl::ControllerProtocol::HidJog, 0, 1, 5.0});
        const bool r2 = router.dispatchEvent({hwctrl::ControllerProtocol::HidJog, 0, 1, -2.0});
        const bool r3 = router.dispatchEvent({hwctrl::ControllerProtocol::HidButton, 0, 2, 1.0});

        router.setProfile(hwctrl::builtinProfile(QStringLiteral("tangent_ripple")));
        double liftDelta = 0.0;
        router.registerHandler(QStringLiteral("color.lift_y"), [&](const QString &, double v) {
            liftDelta += v;
        });
        const bool r4 = router.dispatchEvent({hwctrl::ControllerProtocol::HidJog, 0, 10, 10.0});
        const bool ok = r1 && r2 && r3 && r4
                     && std::abs(jogAccum - 3.0) < 1e-6
                     && splitCount == 1
                     && std::abs(liftDelta - 0.1) < 1e-6;
        gate("G5", ok, QStringLiteral("Controller presets: jog=%1 splits=%2 liftDelta=%3")
                           .arg(jogAccum).arg(splitCount).arg(liftDelta));
    }

    // ── G6: MIDI Learn dynamic binding ─────────────────────────────────────────
    {
        hwctrl::HardwareControllerRouter router;
        router.setProfile(hwctrl::builtinProfile(QStringLiteral("generic_midi")));
        double captured = -1.0;
        router.registerHandler(QStringLiteral("custom.exposure"), [&](const QString &, double v) {
            captured = v;
        });
        router.startLearn(QStringLiteral("custom.exposure"), 2.0);
        const bool learned = router.dispatchEvent({hwctrl::ControllerProtocol::MidiCC, 3, 74, 0.5});
        const bool learningStopped = !router.isLearning();
        const bool dispatched = router.dispatchEvent({hwctrl::ControllerProtocol::MidiCC, 3, 74, 0.75});
        const bool ok = learned && learningStopped && dispatched && std::abs(captured - 1.5) < 1e-6;
        gate("G6", ok, QStringLiteral("MIDI Learn: learned=%1 dispatched=%2 val=%3")
                           .arg(learned).arg(dispatched).arg(captured));
    }

    // ── G7: JSON round-trip for ControllerProfile & SurroundPanParams ──────────
    {
        QTemporaryDir tmp;
        const QString profPath = tmp.filePath(QStringLiteral("controller.json"));
        hwctrl::HardwareControllerRouter rSave;
        rSave.setProfile(hwctrl::builtinProfile(QStringLiteral("speed_editor")));
        const bool saved = rSave.saveProfileToFile(profPath);

        hwctrl::HardwareControllerRouter rLoad;
        const bool loaded = rLoad.loadProfileFromFile(profPath);
        const bool profMatch = saved && loaded
            && rLoad.profile().name == rSave.profile().name
            && rLoad.profile().bindings.size() == rSave.profile().bindings.size();

        surround::SurroundPanParams sp{-0.35, 0.6, 0.4, 0.25, 0.15};
        const auto spBack = surround::SurroundPanParams::fromJson(sp.toJson());
        const bool spMatch = (sp == spBack) && surround::SurroundPanParams{}.toJson().isEmpty();
        gate("G7", profMatch && spMatch,
             QStringLiteral("JSON round-trip: profMatch=%1 spMatch=%2").arg(profMatch).arg(spMatch));
    }

    // ── G8: Unmapped & NaN controller events safely ignored ────────────────────
    {
        hwctrl::HardwareControllerRouter router;
        router.setProfile(hwctrl::builtinProfile(QStringLiteral("generic_midi")));
        const bool unmapped = router.dispatchEvent({hwctrl::ControllerProtocol::MidiCC, 9, 99, 0.5});
        const bool nanEv = router.dispatchEvent({hwctrl::ControllerProtocol::MidiCC, 0, 1,
                                                 std::numeric_limits<double>::quiet_NaN()});
        const bool ok = !unmapped && !nanEv && router.history().isEmpty();
        gate("G8", ok, QStringLiteral("Unmapped/NaN guard: unmapped=%1 nan=%2 hist=%3")
                           .arg(unmapped).arg(nanEv).arg(router.history().size()));
    }

    std::cout << "surround-controller summary: " << passed << " PASS, " << failed << " FAIL, 0 SKIP\n";
    return failed == 0 ? 0 : 1;
}
