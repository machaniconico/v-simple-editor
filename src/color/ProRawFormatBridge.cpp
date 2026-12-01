#include "ProRawFormatBridge.h"
#include "BayerDngDecoder.h"

#include <QFile>
#include <QFileInfo>
#include <cmath>

namespace proraw {

QString proRawFormatName(ProRawFormat fmt)
{
    switch (fmt) {
    case ProRawFormat::CinemaDng:      return QStringLiteral("CinemaDNG");
    case ProRawFormat::BlackmagicRaw:  return QStringLiteral("Blackmagic RAW (BRAW)");
    case ProRawFormat::RedR3d:         return QStringLiteral("RED RAW (R3D)");
    case ProRawFormat::AppleProResRaw: return QStringLiteral("Apple ProRes RAW");
    case ProRawFormat::ArriRaw:        return QStringLiteral("ARRI RAW");
    case ProRawFormat::Unknown:        break;
    }
    return QStringLiteral("Unknown");
}

QString colorSciencePresetName(ColorSciencePreset preset)
{
    switch (preset) {
    case ColorSciencePreset::NeutralRec709:      return QStringLiteral("Neutral Rec.709");
    case ColorSciencePreset::BlackmagicFilmGen5: return QStringLiteral("Blackmagic Film Gen 5");
    case ColorSciencePreset::RedIpp2:            return QStringLiteral("RED IPP2 (REDWideGamutRGB)");
    case ColorSciencePreset::ArriLogC4:          return QStringLiteral("ARRI Reveal / LogC4");
    case ColorSciencePreset::AppleLog:           return QStringLiteral("Apple Log (ProRes RAW)");
    }
    return QStringLiteral("Neutral Rec.709");
}

QString findInstalledVendorRawSdk(ProRawFormat fmt)
{
    QStringList candidates;
    if (fmt == ProRawFormat::BlackmagicRaw) {
        const QString envPath = qEnvironmentVariable("VEDITOR_BRAW_SDK_DLL").trimmed();
        if (!envPath.isEmpty())
            candidates << envPath;
        candidates << QStringLiteral("C:/Program Files/Blackmagic Design/Blackmagic RAW/Blackmagic RAW SDK/Win/Libraries/BlackmagicRawAPI.dll")
                   << QStringLiteral("C:/Program Files/Blackmagic Design/Blackmagic RAW/Blackmagic RAW Player/BlackmagicRawAPI.dll");
    } else if (fmt == ProRawFormat::RedR3d) {
        const QString envPath = qEnvironmentVariable("VEDITOR_RED_SDK_DLL").trimmed();
        if (!envPath.isEmpty())
            candidates << envPath;
        candidates << QStringLiteral("C:/Program Files/RED/R3DSDK/Lib/win64/REDR3D-x64.dll")
                   << QStringLiteral("C:/Program Files/RED/R3DSDK/REDR3D.dll");
    }
    for (const QString &p : candidates) {
        if (QFileInfo(p).isFile())
            return p;
    }
    return {};
}

ProRawProbeInfo inspectProRawFile(const QString &filePath)
{
    ProRawProbeInfo info;
    if (filePath.isEmpty() || !QFileInfo(filePath).isFile()) {
        info.error = QStringLiteral("File does not exist: %1").arg(filePath);
        return info;
    }

    QFile f(filePath);
    if (!f.open(QIODevice::ReadOnly)) {
        info.error = QStringLiteral("Cannot open file: %1").arg(f.errorString());
        return info;
    }

    const QByteArray head = f.read(65536); // First 64 KiB covers ftyp/moov/R3D/ARRI/TIFF headers
    const QString ext = QFileInfo(filePath).suffix().toLower();

    // 1. CinemaDNG (TIFF II*\0 or MM\0* + .dng)
    if (head.size() >= 4
        && ((head[0] == 'I' && head[1] == 'I' && head[2] == 42 && head[3] == 0)
            || (head[0] == 'M' && head[1] == 'M' && head[2] == 0 && head[3] == 42))
        && ext == QStringLiteral("dng")) {
        info.format = ProRawFormat::CinemaDng;
        info.formatName = proRawFormatName(info.format);
        info.fourcc = QStringLiteral("DNG");
        info.recommendedScience = ColorSciencePreset::NeutralRec709;
        info.bitsPerSample = 12;
        info.decodeRoute = QStringLiteral("native_bayer_dng");
        bayerdng::RawBayerImage raw;
        if (bayerdng::decodeDngFile(filePath, raw) && raw.bitsPerSample > 0)
            info.bitsPerSample = raw.bitsPerSample;
        return info;
    }

    // 2. Blackmagic RAW (.braw: ISO BMFF ftyp + "braw" / "brav")
    if (head.size() >= 12 && head.mid(4, 4) == "ftyp"
        && (head.indexOf("braw") >= 0 || head.indexOf("brav") >= 0 || ext == QStringLiteral("braw"))) {
        info.format = ProRawFormat::BlackmagicRaw;
        info.formatName = proRawFormatName(info.format);
        info.fourcc = QStringLiteral("braw");
        info.recommendedScience = ColorSciencePreset::BlackmagicFilmGen5;
        info.bitsPerSample = 12;
        info.vendorSdkPath = findInstalledVendorRawSdk(info.format);
        info.vendorSdkAvailable = !info.vendorSdkPath.isEmpty();
        info.decodeRoute = info.vendorSdkAvailable ? QStringLiteral("vendor_sdk")
                                                   : QStringLiteral("sidecar_or_ffmpeg_fallback");
        return info;
    }

    // 3. RED RAW (.r3d: 4-byte box size + "RED1" or "RED2")
    if (head.size() >= 8 && (head.mid(4, 4) == "RED1" || head.mid(4, 4) == "RED2")) {
        info.format = ProRawFormat::RedR3d;
        info.formatName = proRawFormatName(info.format);
        info.fourcc = QString::fromLatin1(head.mid(4, 4));
        info.recommendedScience = ColorSciencePreset::RedIpp2;
        info.bitsPerSample = 16;
        info.vendorSdkPath = findInstalledVendorRawSdk(info.format);
        info.vendorSdkAvailable = !info.vendorSdkPath.isEmpty();
        info.decodeRoute = info.vendorSdkAvailable ? QStringLiteral("vendor_sdk")
                                                   : QStringLiteral("sidecar_or_ffmpeg_fallback");
        return info;
    }

    // 4. Apple ProRes RAW (.mov containing "aprn" or "aprh" codec FourCC)
    if (head.indexOf("aprn") >= 0 || head.indexOf("aprh") >= 0) {
        info.format = ProRawFormat::AppleProResRaw;
        info.formatName = proRawFormatName(info.format);
        info.fourcc = (head.indexOf("aprh") >= 0) ? QStringLiteral("aprh") : QStringLiteral("aprn");
        info.recommendedScience = ColorSciencePreset::AppleLog;
        info.bitsPerSample = 12;
        info.decodeRoute = QStringLiteral("sidecar_or_ffmpeg_fallback");
        return info;
    }

    // 5. ARRI RAW (.ari "ARRI" header)
    if (head.size() >= 4 && head.mid(0, 4) == "ARRI") {
        info.format = ProRawFormat::ArriRaw;
        info.formatName = proRawFormatName(info.format);
        info.fourcc = QStringLiteral("ARRI");
        info.recommendedScience = ColorSciencePreset::ArriLogC4;
        info.bitsPerSample = 12;
        info.decodeRoute = QStringLiteral("sidecar_or_ffmpeg_fallback");
        return info;
    }

    info.error = QStringLiteral("Not a recognized Pro RAW container");
    return info;
}

cameraraw::CameraRawParams applyColorSciencePreset(ColorSciencePreset preset,
                                                   const cameraraw::CameraRawParams &base)
{
    cameraraw::CameraRawParams p = base;
    p.enabled = true;
    switch (preset) {
    case ColorSciencePreset::NeutralRec709:
        p.decodeGamma = cameraraw::RawGammaSpace::Rec709;
        p.colorSpace = cameraraw::RawColorSpace::Rec709;
        break;
    case ColorSciencePreset::BlackmagicFilmGen5:
        p.decodeGamma = cameraraw::RawGammaSpace::LogC3;
        p.colorSpace = cameraraw::RawColorSpace::Rec2020;
        p.highlightRecovery = qMax(p.highlightRecovery, 0.25);
        p.contrast = (std::abs(p.contrast) < 1e-6) ? 0.12 : p.contrast;
        p.saturation = (std::abs(p.saturation - 1.0) < 1e-6) ? 1.08 : p.saturation;
        break;
    case ColorSciencePreset::RedIpp2:
        p.decodeGamma = cameraraw::RawGammaSpace::RedLog3G10;
        p.colorSpace = cameraraw::RawColorSpace::Rec2020;
        p.highlightRecovery = qMax(p.highlightRecovery, 0.35);
        p.contrast = (std::abs(p.contrast) < 1e-6) ? 0.15 : p.contrast;
        p.saturation = (std::abs(p.saturation - 1.0) < 1e-6) ? 1.10 : p.saturation;
        break;
    case ColorSciencePreset::ArriLogC4:
        p.decodeGamma = cameraraw::RawGammaSpace::LogC3;
        p.colorSpace = cameraraw::RawColorSpace::ACEScg;
        p.highlightRecovery = qMax(p.highlightRecovery, 0.30);
        p.shadowLift = (std::abs(p.shadowLift) < 1e-6) ? 0.05 : p.shadowLift;
        p.contrast = (std::abs(p.contrast) < 1e-6) ? 0.10 : p.contrast;
        break;
    case ColorSciencePreset::AppleLog:
        p.decodeGamma = cameraraw::RawGammaSpace::SLog3;
        p.colorSpace = cameraraw::RawColorSpace::DisplayP3;
        p.highlightRecovery = qMax(p.highlightRecovery, 0.20);
        p.contrast = (std::abs(p.contrast) < 1e-6) ? 0.14 : p.contrast;
        break;
    }
    return p;
}

QImage developProRawWithColorScience(const QImage &src,
                                     ColorSciencePreset preset,
                                     const cameraraw::CameraRawParams &overrides)
{
    if (src.isNull())
        return {};
    const cameraraw::CameraRawParams params = applyColorSciencePreset(preset, overrides);
    return cameraraw::developFrame(src, params);
}

} // namespace proraw
