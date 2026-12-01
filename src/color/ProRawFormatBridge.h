#pragma once

#include "CameraRawDevelop.h"

#include <QImage>
#include <QString>

namespace proraw {

enum class ProRawFormat {
    Unknown = 0,
    CinemaDng = 1,
    BlackmagicRaw = 2,
    RedR3d = 3,
    AppleProResRaw = 4,
    ArriRaw = 5
};

enum class ColorSciencePreset {
    NeutralRec709 = 0,
    BlackmagicFilmGen5 = 1,
    RedIpp2 = 2,
    ArriLogC4 = 3,
    AppleLog = 4
};

struct ProRawProbeInfo {
    ProRawFormat format = ProRawFormat::Unknown;
    QString formatName;
    QString fourcc;
    ColorSciencePreset recommendedScience = ColorSciencePreset::NeutralRec709;
    int bitsPerSample = 0;
    bool vendorSdkAvailable = false;
    QString vendorSdkPath;
    QString decodeRoute; // "native_bayer_dng", "vendor_sdk", "sidecar_or_ffmpeg_fallback"
    QString error;

    bool isProRaw() const { return format != ProRawFormat::Unknown; }
};

QString proRawFormatName(ProRawFormat fmt);
QString colorSciencePresetName(ColorSciencePreset preset);

// Clean-room binary container & FourCC/magic inspector for BRAW, RED R3D,
// Apple ProRes RAW (aprn/aprh), ARRI RAW, and CinemaDNG.
ProRawProbeInfo inspectProRawFile(const QString &filePath);

// Probes optional user-installed vendor RAW SDK DLLs (e.g. BlackmagicRawAPI.dll, REDR3D.dll)
// or env overrides (VEDITOR_BRAW_SDK_DLL / VEDITOR_RED_SDK_DLL) without bundling proprietary SDKs.
QString findInstalledVendorRawSdk(ProRawFormat fmt);

// Maps a cinema camera color science preset onto CameraRawParams (preserving user overrides).
cameraraw::CameraRawParams applyColorSciencePreset(ColorSciencePreset preset,
                                                   const cameraraw::CameraRawParams &base = {});

// Develops a 16-bit RGBA64 or 8-bit frame using the specified cinema color science preset.
QImage developProRawWithColorScience(const QImage &src,
                                     ColorSciencePreset preset,
                                     const cameraraw::CameraRawParams &overrides = {});

} // namespace proraw
