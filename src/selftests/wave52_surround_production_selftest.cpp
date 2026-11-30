// Wave 52: 5.1ch Surround Production Pipeline Selftest (8 gates):
//   G1: SurroundProjectState per-track sparse JSON round-trip
//   G2: ProjectFile .veditor persistence (sparse omit on default, full round-trip on non-default)
//   G3: computeStereoDownmixGains default no-op (1.0, 1.0) & ITU-R BS.775 accuracy
//   G4: AudioMixer setSurroundState / setTrackSurroundPan thread-safe state sync
//   G5: renderMultiTrack51Wav multi-track 6ch WAV mix & channel separation
//   G6: SurroundPannerDialog per-track switching (A1/A2 independent params + export51 flag)
//   G7: MainWindow setSurroundProjectState -> AudioMixer sync & legacy accessor compatibility
//   G8: audioexport::buildMixPlan snapshots AudioMixer surroundState

#include "../AudioExportMix.h"
#include "../AudioMixer.h"
#include "../MainWindow.h"
#include "../ProjectFile.h"
#include "../SurroundPanner.h"
#include "../SurroundPannerDialog.h"
#include "../Timeline.h"

#include <QFile>
#include <QTemporaryDir>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <vector>

namespace {
bool nearEq(double a, double b, double eps = 1e-4)
{
    return std::abs(a - b) <= eps;
}
} // namespace

int runWave52SurroundProductionSelftest()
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

    // ── G1: SurroundProjectState per-track sparse JSON ───────────────────────
    {
        surround::SurroundProjectState def;
        const bool defEmpty = def.isDefault() && def.toJson().isEmpty();

        surround::SurroundProjectState st;
        st.includeLfeInDownmix = true;
        st.exportSurround51 = true;
        surround::SurroundPanParams p0;
        p0.panX = -1.0; p0.panY = 1.0; p0.lfeSend = 0.4;
        surround::SurroundPanParams p2;
        p2.panX = 1.0; p2.panY = -1.0; p2.divergence = 0.25;
        st.setTrackParams(0, p0);
        st.setTrackParams(1, surround::SurroundPanParams{}); // default -> sparse omit
        st.setTrackParams(2, p2);

        const auto restored = surround::SurroundProjectState::fromJson(st.toJson());
        const bool ok = defEmpty && (restored == st)
                     && !restored.trackParams.contains(1)
                     && (restored.paramsForTrack(0) == p0)
                     && (restored.paramsForTrack(2) == p2);
        gate("G1_SurroundProjectStateJson", ok,
             QStringLiteral("defEmpty=%1 eq=%2 tracks=%3")
                 .arg(defEmpty).arg(restored == st).arg(restored.trackParams.size()));
    }

    // ── G2: ProjectFile .veditor persistence (sparse) ────────────────────────
    {
        ProjectData defProj;
        const QString defJson = ProjectFile::toJsonString(defProj);
        const bool omitDefault = !defJson.contains(QStringLiteral("\"surround\""));

        ProjectData proj;
        surround::SurroundPanParams p1;
        p1.panX = 0.75; p1.panY = -0.5; p1.centerWeight = 0.2; p1.lfeSend = 0.6;
        proj.surroundState.setTrackParams(1, p1);
        proj.surroundState.includeLfeInDownmix = true;
        proj.surroundState.exportSurround51 = true;

        const QString json = ProjectFile::toJsonString(proj);
        ProjectData loaded;
        const bool parsed = ProjectFile::fromJsonString(json, loaded);
        const bool ok = omitDefault && parsed && json.contains(QStringLiteral("\"surround\""))
                     && (loaded.surroundState == proj.surroundState);
        gate("G2_ProjectFilePersistence", ok,
             QStringLiteral("omitDefault=%1 parsed=%2 eq=%3")
                 .arg(omitDefault).arg(parsed).arg(loaded.surroundState == proj.surroundState));
    }

    // ── G3: computeStereoDownmixGains no-op & BS.775 accuracy ────────────────
    {
        const auto gDef = surround::computeStereoDownmixGains(surround::SurroundPanParams{}, true);
        const bool defOk = nearEq(gDef.first, 1.0) && nearEq(gDef.second, 1.0);

        surround::SurroundPanParams pFl;
        pFl.panX = -1.0; pFl.panY = 1.0;
        const auto gFl = surround::computeStereoDownmixGains(pFl, false);
        const bool flOk = nearEq(gFl.first, 1.0) && nearEq(gFl.second, 0.0);

        surround::SurroundPanParams pBr;
        pBr.panX = 1.0; pBr.panY = -1.0; pBr.lfeSend = 0.5;
        const auto gBrNoLfe = surround::computeStereoDownmixGains(pBr, false);
        const auto gBrLfe = surround::computeStereoDownmixGains(pBr, true);
        const double invSqrt2 = 0.7071067811865475;
        const bool brOk = nearEq(gBrNoLfe.first, 0.0) && nearEq(gBrNoLfe.second, invSqrt2)
                       && nearEq(gBrLfe.first, 0.25) && nearEq(gBrLfe.second, invSqrt2 + 0.25);

        gate("G3_StereoDownmixGains", defOk && flOk && brOk,
             QStringLiteral("def=%1 fl=%2 br=%3").arg(defOk).arg(flOk).arg(brOk));
    }

    // ── G4: AudioMixer surround state sync ───────────────────────────────────
    {
        AudioMixer mixer;
        surround::SurroundProjectState st;
        surround::SurroundPanParams p0;
        p0.panX = -0.8; p0.panY = 0.2; p0.lfeSend = 0.3;
        st.setTrackParams(0, p0);
        st.includeLfeInDownmix = true;
        mixer.setSurroundState(st);

        const bool eqState = (mixer.surroundState() == st);
        const bool eqTrack0 = (mixer.trackSurroundPan(0) == p0);
        const bool defTrack1 = mixer.trackSurroundPan(1).isDefault();

        surround::SurroundPanParams p1;
        p1.panX = 0.9; p1.panY = -0.9;
        mixer.setTrackSurroundPan(1, p1);
        const bool updated = (mixer.trackSurroundPan(1) == p1)
                          && (mixer.surroundState().paramsForTrack(1) == p1);

        gate("G4_AudioMixerSurroundSync", eqState && eqTrack0 && defTrack1 && updated,
             QStringLiteral("eqState=%1 t0=%2 t1def=%3 updated=%4")
                 .arg(eqState).arg(eqTrack0).arg(defTrack1).arg(updated));
    }

    // ── G5: renderMultiTrack51Wav multi-track 6ch WAV export ─────────────────
    {
        QTemporaryDir tmp;
        const QString wavPath = tmp.filePath(QStringLiteral("multitrack_51.wav"));

        constexpr int kFrames = 240;
        std::vector<float> track0(kFrames * 2, 0.5f); // stereo constant 0.5
        std::vector<float> track1(kFrames * 2, 0.4f);

        surround::SurroundProjectState st;
        surround::SurroundPanParams p0;
        p0.panX = -1.0; p0.panY = 1.0; // hard FL
        surround::SurroundPanParams p1;
        p1.panX = 1.0; p1.panY = -1.0; p1.lfeSend = 0.8; // hard BR + LFE
        st.setTrackParams(0, p0);
        st.setTrackParams(1, p1);

        QVector<std::pair<int, std::vector<float>>> buffers;
        buffers.append({0, track0});
        buffers.append({1, track1});

        QString err;
        const bool okWrite = surround::renderMultiTrack51Wav(wavPath, buffers, st, 48000, &err);
        QFile f(wavPath);
        bool chOk = false;
        if (okWrite && f.open(QIODevice::ReadOnly)) {
            const QByteArray all = f.readAll();
            // Header is 68 bytes (RIFF + fmt(40) + data(8)), followed by interleaved int16 6ch
            if (all.size() >= 68 + 12) {
                const auto *pcm = reinterpret_cast<const int16_t *>(all.constData() + 68);
                const int16_t fl  = pcm[surround::FL];
                const int16_t lfe = pcm[surround::LFE];
                const int16_t br  = pcm[surround::BR];
                chOk = (fl > 5000) && (lfe > 5000) && (br > 5000);
            }
        }
        gate("G5_MultiTrack51WavMix", okWrite && chOk,
             QStringLiteral("okWrite=%1 chOk=%2 err=%3").arg(okWrite).arg(chOk).arg(err));
    }

    // ── G6: SurroundPannerDialog per-track switching ─────────────────────────
    {
        MainWindow mw;
        SurroundPannerDialog dlg(&mw);
        dlg.setTrackCount(3);

        surround::SurroundPanParams pA1;
        pA1.panX = -0.7; pA1.panY = 0.8; pA1.lfeSend = 0.2;
        surround::SurroundPanParams pA2;
        pA2.panX = 0.6; pA2.panY = -0.4; pA2.divergence = 0.5;

        dlg.selectTrack(0);
        dlg.setParams(pA1);
        dlg.selectTrack(1);
        dlg.setParams(pA2);
        dlg.selectTrack(0);
        const bool a1Preserved = (dlg.params() == pA1);
        const auto st = dlg.projectState();
        const bool bothInState = (st.paramsForTrack(0) == pA1) && (st.paramsForTrack(1) == pA2);

        gate("G6_DialogPerTrackSwitch", a1Preserved && bothInState,
             QStringLiteral("a1Preserved=%1 both=%2").arg(a1Preserved).arg(bothInState));

        // ── G7: MainWindow -> AudioMixer sync & legacy accessor ──────────────
        mw.setSurroundProjectState(st);
        const bool mwMatch = (mw.surroundProjectState() == st)
                          && (mw.surroundPanParams() == pA1);
        Timeline *tl = mw.findChild<Timeline *>();
        const bool mixerSynced = tl && tl->audioMixer() && (tl->audioMixer()->surroundState() == st);
        gate("G7_MainWindowToMixerSync", mwMatch && mixerSynced,
             QStringLiteral("mwMatch=%1 mixerSynced=%2").arg(mwMatch).arg(mixerSynced));

        // ── G8: audioexport::buildMixPlan snapshots surroundState ────────────
        audioexport::MixOptions opts;
        const audioexport::MixPlan plan = audioexport::buildMixPlan(tl, tl ? tl->audioMixer() : nullptr, opts);
        const bool planMatch = (plan.surroundState == st);
        gate("G8_BuildMixPlanSurroundSnapshot", planMatch,
             QStringLiteral("planTracks=%1").arg(plan.surroundState.trackParams.size()));
    }

    std::cout << "wave52-surround-production summary: " << passed << " PASS, " << failed << " FAIL, 0 SKIP\n";
    return failed == 0 ? 0 : 1;
}
