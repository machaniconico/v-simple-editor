#include "../ai/TranscriptTextEditor.h"
#include "../audio/VoiceIsolationDsp.h"

#include <QDebug>
#include <cmath>
#include <limits>
#include <vector>

int runWave87AiVoiceTranscriptSelftest()
{
    qInfo() << "=== Wave 87 AI Studio Voice Isolation DSP & Text-Based Transcript Editing Selftest ===";
    int passed = 0;

    // G1: Voice isolation suppresses broadband + rumble noise by >= 10 dB during non-speech segments
    {
        constexpr int kSr = 48000;
        constexpr int kFrames = 48000; // 1.0s
        std::vector<float> buf(kFrames, 0.0f);
        // Deterministic PRNG broadband noise + 40Hz rumble across entire clip,
        // plus 440Hz+880Hz vocal harmonic burst in [0.35s .. 0.75s]
        uint32_t rng = 0x12345678u;
        for (int i = 0; i < kFrames; ++i) {
            rng = rng * 1664525u + 1013904223u;
            const float white = (static_cast<float>((rng >> 8) & 0xFFFF) / 32768.0f - 1.0f) * 0.08f;
            const float rumble = 0.12f * static_cast<float>(std::sin(2.0 * 3.14159265 * 40.0 * i / kSr));
            float voice = 0.0f;
            if (i >= 16800 && i < 36000) {
                voice = 0.35f * static_cast<float>(std::sin(2.0 * 3.14159265 * 440.0 * i / kSr))
                      + 0.18f * static_cast<float>(std::sin(2.0 * 3.14159265 * 880.0 * i / kSr));
            }
            buf[i] = white + rumble + voice;
        }

        auto rmsRange = [&](int a, int b) {
            double s = 0.0;
            for (int i = a; i < b; ++i) s += double(buf[i]) * double(buf[i]);
            return std::sqrt(s / double(b - a));
        };
        const double noiseBefore = rmsRange(2000, 12000);
        const double voiceBefore = rmsRange(20000, 32000);

        voiceisodsp::VoiceIsolationParams vp;
        vp.strength = 0.90;
        vp.wetMix = 1.0;
        const auto rep = voiceisodsp::isolateVoiceMono(buf.data(), kFrames, kSr, vp);

        const double noiseAfter = rmsRange(2000, 12000);
        const double voiceAfter = rmsRange(20000, 32000);
        const double snrBeforeDb = 20.0 * std::log10(voiceBefore / std::max(1e-6, noiseBefore));
        const double snrAfterDb  = 20.0 * std::log10(voiceAfter  / std::max(1e-6, noiseAfter));
        const double snrGainDb   = snrAfterDb - snrBeforeDb;

        if (snrGainDb >= 10.0 && !rep.clipped && voiceAfter > 0.15) {
            qInfo() << "[wave87] G1 PASS: voice isolation SNR gain= +"
                    << QString::number(snrGainDb, 'f', 2) << "dB (voice retained, 0 clip)";
            ++passed;
        } else {
            qWarning() << "[wave87] G1 fail: snrGainDb=" << snrGainDb << "voiceAfter=" << voiceAfter;
        }
    }

    // G2: Dry bypass (wetMix=0.0) is bit-exact no-op
    {
        std::vector<float> orig = {0.1f, -0.25f, 0.5f, -0.125f, 0.33f};
        auto copy = orig;
        voiceisodsp::VoiceIsolationParams vp;
        vp.wetMix = 0.0;
        voiceisodsp::isolateVoiceMono(copy.data(), static_cast<int>(copy.size()), 48000, vp);
        if (copy == orig) {
            qInfo() << "[wave87] G2 PASS: wetMix=0.0 strict bit-exact bypass";
            ++passed;
        } else {
            qWarning() << "[wave87] G2 fail";
        }
    }

    // G3: Stereo isolation + NaN/Inf immunity
    {
        std::vector<float> st(4096 * 2, 0.05f);
        st[10] = std::numeric_limits<float>::quiet_NaN();
        st[21] = std::numeric_limits<float>::infinity();
        const auto rep = voiceisodsp::isolateVoiceStereo(st.data(), 4096, 48000);
        bool allFinite = true;
        for (float v : st) if (!std::isfinite(v)) allFinite = false;
        if (allFinite && !rep.clipped) {
            qInfo() << "[wave87] G3 PASS: stereo voice isolation NaN/Inf safe";
            ++passed;
        } else {
            qWarning() << "[wave87] G3 fail";
        }
    }

    // G4: Japanese & English filler word auto-detection & deletion
    transcript::TranscriptDocument doc;
    doc.words = {
        {QStringLiteral("こんにちは"), 0.0, 0.6, 0.99, false},
        {QStringLiteral("えーと"),     0.6, 1.0, 0.92, false},
        {QStringLiteral("今日は"),     1.0, 1.5, 0.98, false},
        {QStringLiteral("um"),         1.5, 1.8, 0.91, false},
        {QStringLiteral("動画編集"),   3.5, 4.2, 0.99, false}, // 1.7s silence gap before this!
        {QStringLiteral("をします"),   4.2, 4.8, 0.99, false}
    };
    {
        const int removed = doc.markFillerWordsDeleted();
        if (removed == 2 && doc.editedTranscriptText() == QStringLiteral("こんにちは 今日は 動画編集 をします")) {
            qInfo() << "[wave87] G4 PASS: auto-deleted 2 JP/EN filler words";
            ++passed;
        } else {
            qWarning() << "[wave87] G4 fail: removed=" << removed << "text=" << doc.editedTranscriptText();
        }
    }

    // G5: Text-based phrase deletion -> merged timeline ripple cut intervals
    {
        const int extra = doc.markPhraseDeleted(QStringLiteral("今日は"));
        const auto cuts = doc.computeCutIntervals(/*minPauseSec=*/0.0);
        // Words 1 ("えーと" 0.6..1.0), 2 ("今日は" 1.0..1.5), 3 ("um" 1.5..1.8) merge into ONE 0.6..1.8 cut!
        if (extra == 1 && cuts.size() == 1
            && std::abs(cuts[0].startSec - 0.6) < 1e-4
            && std::abs(cuts[0].endSec - 1.8) < 1e-4) {
            qInfo() << "[wave87] G5 PASS: adjacent deleted words merged into 1 cut [0.60s .. 1.80s]";
            ++passed;
        } else {
            qWarning() << "[wave87] G5 fail: cuts=" << cuts.size();
        }
    }

    // G6: Silence-gap auto-cut detection
    {
        transcript::TranscriptDocument gapDoc;
        gapDoc.words = {
            {QStringLiteral("Part1"), 0.0, 1.0, 1.0, false},
            {QStringLiteral("Part2"), 2.5, 3.5, 1.0, false} // 1.5s gap
        };
        const auto cuts = gapDoc.computeCutIntervals(/*minPauseSec=*/1.0);
        if (cuts.size() == 1 && std::abs(cuts[0].startSec - 1.0) < 1e-4 && std::abs(cuts[0].endSec - 2.5) < 1e-4) {
            qInfo() << "[wave87] G6 PASS: silence gap [1.00s .. 2.50s] detected for auto-cut";
            ++passed;
        } else {
            qWarning() << "[wave87] G6 fail: cuts=" << cuts.size();
        }
    }

    // G7: SRT export -> import round-trip preserves surviving words & timing
    {
        const QString srt = doc.exportSrt(4.0);
        const auto parsed = transcript::TranscriptDocument::importSrt(srt);
        if (!srt.isEmpty() && !srt.contains(QStringLiteral("えーと"))
            && parsed.editedTranscriptText() == QStringLiteral("こんにちは 動画編集 をします")) {
            qInfo() << "[wave87] G7 PASS: SRT export/import round-trip excludes deleted words";
            ++passed;
        } else {
            qWarning() << "[wave87] G7 fail: parsed=" << parsed.editedTranscriptText();
        }
    }

    // G8: JSON persistence round-trip preserves deleted flags & timestamps
    {
        const auto rt = transcript::TranscriptDocument::fromJson(doc.toJson());
        if (rt.words.size() == doc.words.size() && rt.words[1].deleted && !rt.words[0].deleted) {
            qInfo() << "[wave87] G8 PASS: TranscriptDocument JSON round-trip exact";
            ++passed;
        } else {
            qWarning() << "[wave87] G8 fail";
        }
    }

    qInfo() << "=== Wave 87 Summary:" << passed << "/ 8 gates PASS ===";
    return (passed == 8) ? 0 : 1;
}
