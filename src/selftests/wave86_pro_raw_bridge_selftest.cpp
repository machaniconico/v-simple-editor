#include "../color/BayerDngDecoder.h"
#include "../color/ProRawFormatBridge.h"

#include <QDebug>
#include <QFile>
#include <QTemporaryDir>

int runWave86ProRawBridgeSelftest()
{
    qInfo() << "=== Wave 86 Pro Camera RAW Format Bridge & Color Science Presets Selftest ===";
    QTemporaryDir tmpDir;
    if (!tmpDir.isValid()) {
        qWarning() << "[wave86] Failed to create QTemporaryDir";
        return 1;
    }

    int passed = 0;

    // G1: Blackmagic RAW (.braw) container detection & Gen 5 color science mapping
    {
        const QString p = tmpDir.path() + QStringLiteral("/clip.braw");
        QFile f(p);
        if (f.open(QIODevice::WriteOnly)) {
            const char hdr[] = "\x00\x00\x00\x14" "ftyp" "braw" "\x00\x00\x00\x00" "braw";
            f.write(hdr, sizeof(hdr) - 1);
            f.close();
        }
        const auto info = proraw::inspectProRawFile(p);
        if (info.format == proraw::ProRawFormat::BlackmagicRaw
            && info.fourcc == QStringLiteral("braw")
            && info.recommendedScience == proraw::ColorSciencePreset::BlackmagicFilmGen5) {
            qInfo() << "[wave86] G1 PASS: BRAW container detected (" << info.decodeRoute << ")";
            ++passed;
        } else {
            qWarning() << "[wave86] G1 fail:" << info.error;
        }
    }

    // G2: RED RAW (.r3d) RED2 container detection & IPP2 mapping
    {
        const QString p = tmpDir.path() + QStringLiteral("/clip.r3d");
        QFile f(p);
        if (f.open(QIODevice::WriteOnly)) {
            const char hdr[] = "\x00\x00\x01\x00" "RED2" "\x00\x04\x00\x01";
            f.write(hdr, sizeof(hdr) - 1);
            f.close();
        }
        const auto info = proraw::inspectProRawFile(p);
        if (info.format == proraw::ProRawFormat::RedR3d
            && info.fourcc == QStringLiteral("RED2")
            && info.bitsPerSample == 16
            && info.recommendedScience == proraw::ColorSciencePreset::RedIpp2) {
            qInfo() << "[wave86] G2 PASS: RED R3D (RED2 16-bit) detected";
            ++passed;
        } else {
            qWarning() << "[wave86] G2 fail:" << info.error;
        }
    }

    // G3: Apple ProRes RAW (.mov aprh HQ) detection & Apple Log mapping
    {
        const QString p = tmpDir.path() + QStringLiteral("/clip_prores_raw.mov");
        QFile f(p);
        if (f.open(QIODevice::WriteOnly)) {
            const char hdr[] = "\x00\x00\x00\x14" "ftypqt  \x00\x00\x00\x00" "qt  stsd\x00\x00\x00\x00" "aprh";
            f.write(hdr, sizeof(hdr) - 1);
            f.close();
        }
        const auto info = proraw::inspectProRawFile(p);
        if (info.format == proraw::ProRawFormat::AppleProResRaw
            && info.fourcc == QStringLiteral("aprh")
            && info.recommendedScience == proraw::ColorSciencePreset::AppleLog) {
            qInfo() << "[wave86] G3 PASS: Apple ProRes RAW HQ (aprh) detected";
            ++passed;
        } else {
            qWarning() << "[wave86] G3 fail:" << info.error;
        }
    }

    // G4: ARRI RAW (.ari) detection & LogC4 mapping
    {
        const QString p = tmpDir.path() + QStringLiteral("/frame0001.ari");
        QFile f(p);
        if (f.open(QIODevice::WriteOnly)) {
            f.write("ARRI\x78\x56\x34\x12\x00\x00\x10\x00", 12);
            f.close();
        }
        const auto info = proraw::inspectProRawFile(p);
        if (info.format == proraw::ProRawFormat::ArriRaw
            && info.fourcc == QStringLiteral("ARRI")
            && info.recommendedScience == proraw::ColorSciencePreset::ArriLogC4) {
            qInfo() << "[wave86] G4 PASS: ARRI RAW (.ari) detected";
            ++passed;
        } else {
            qWarning() << "[wave86] G4 fail:" << info.error;
        }
    }

    // G5: Real 12-bit CinemaDNG routed to native_bayer_dng with exact bit depth
    {
        bayerdng::RawBayerImage raw;
        raw.width = 16; raw.height = 16; raw.bitsPerSample = 12; raw.whiteLevel = 4095;
        raw.samples.assign(16 * 16, 2048);
        const QString dngPath = tmpDir.path() + QStringLiteral("/native_12bit.dng");
        bayerdng::writePackedDng(dngPath, raw, 12);
        const auto info = proraw::inspectProRawFile(dngPath);
        if (info.format == proraw::ProRawFormat::CinemaDng
            && info.decodeRoute == QStringLiteral("native_bayer_dng")
            && info.bitsPerSample == 12) {
            qInfo() << "[wave86] G5 PASS: 12-bit CinemaDNG routed to native_bayer_dng";
            ++passed;
        } else {
            qWarning() << "[wave86] G5 fail: route=" << info.decodeRoute << "bits=" << info.bitsPerSample;
        }
    }

    // G6: Dynamic vendor SDK override env (VEDITOR_BRAW_SDK_DLL) detected cleanly
    {
        const QString dummyDll = tmpDir.path() + QStringLiteral("/BlackmagicRawAPI.dll");
        QFile df(dummyDll);
        if (df.open(QIODevice::WriteOnly)) { df.write("MZ"); df.close(); }
        qputenv("VEDITOR_BRAW_SDK_DLL", dummyDll.toUtf8());
        const QString found = proraw::findInstalledVendorRawSdk(proraw::ProRawFormat::BlackmagicRaw);
        qunsetenv("VEDITOR_BRAW_SDK_DLL");
        if (found == dummyDll) {
            qInfo() << "[wave86] G6 PASS: dynamic vendor SDK bridge resolved VEDITOR_BRAW_SDK_DLL";
            ++passed;
        } else {
            qWarning() << "[wave86] G6 fail: found=" << found;
        }
    }

    // G7: 16-bit RGBA64 precision preserved across all 4 cinema color science presets
    {
        QImage src16(32, 32, QImage::Format_RGBA64);
        src16.fill(QColor::fromRgba64(28000, 24000, 20000, 65535));
        const QImage outBm   = proraw::developProRawWithColorScience(src16, proraw::ColorSciencePreset::BlackmagicFilmGen5);
        const QImage outRed  = proraw::developProRawWithColorScience(src16, proraw::ColorSciencePreset::RedIpp2);
        const QImage outArri = proraw::developProRawWithColorScience(src16, proraw::ColorSciencePreset::ArriLogC4);
        const QImage outApp  = proraw::developProRawWithColorScience(src16, proraw::ColorSciencePreset::AppleLog);
        if (outBm.format() == QImage::Format_RGBA64
            && outRed.format() == QImage::Format_RGBA64
            && outArri.format() == QImage::Format_RGBA64
            && outApp.format() == QImage::Format_RGBA64) {
            qInfo() << "[wave86] G7 PASS: 16-bit RGBA64 preserved across Gen5/IPP2/LogC4/AppleLog";
            ++passed;
        } else {
            qWarning() << "[wave86] G7 fail: 16-bit format lost";
        }
    }

    // G8: Unknown / non-RAW file rejected cleanly without crashing
    {
        const QString txtPath = tmpDir.path() + QStringLiteral("/notes.txt");
        QFile tf(txtPath);
        if (tf.open(QIODevice::WriteOnly)) { tf.write("hello world"); tf.close(); }
        const auto info = proraw::inspectProRawFile(txtPath);
        if (!info.isProRaw() && !info.error.isEmpty()) {
            qInfo() << "[wave86] G8 PASS: non-RAW file safely rejected:" << info.error;
            ++passed;
        } else {
            qWarning() << "[wave86] G8 fail";
        }
    }

    qInfo() << "=== Wave 86 Summary:" << passed << "/ 8 gates PASS ===";
    return (passed == 8) ? 0 : 1;
}
