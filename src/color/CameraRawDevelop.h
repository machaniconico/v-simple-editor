#pragma once

#include <QImage>
#include <QJsonObject>
#include <QString>

class Timeline;

namespace cameraraw {

enum class RawGammaSpace {
    Rec709 = 0,
    Linear = 1,
    LogC3 = 2,
    SLog3 = 3,
    RedLog3G10 = 4
};

enum class RawColorSpace {
    Rec709 = 0,
    Rec2020 = 1,
    DisplayP3 = 2,
    ACEScg = 3
};

struct CameraRawParams {
    bool enabled = false;
    double exposureEv = 0.0;        // -5.0 .. +5.0 EV
    int iso = 800;                  // effective ISO (100 .. 12800)
    int baseIso = 800;              // native/base ISO (100 .. 12800)
    double colorTempK = 5600.0;     // 2000K .. 12000K (5600K neutral)
    double tint = 0.0;              // -100 .. +100 (green <-> magenta)
    double highlightRecovery = 0.0; // 0.0 .. 1.0
    double shadowLift = 0.0;        // -1.0 .. +1.0
    double contrast = 0.0;          // -1.0 .. +1.0
    double saturation = 1.0;        // 0.0 .. 2.0
    RawGammaSpace decodeGamma = RawGammaSpace::Rec709;
    RawColorSpace colorSpace = RawColorSpace::Rec709;

    bool isDefault() const;
    bool operator==(const CameraRawParams &o) const;
    bool operator!=(const CameraRawParams &o) const { return !(*this == o); }

    QJsonObject toJson() const;
    static CameraRawParams fromJson(const QJsonObject &obj);
};

// Non-destructive Camera RAW linear develop pass.
// Strict no-op (returns `src` unmodified) when `params.isDefault()` or `src.isNull()`.
// Preserves 16-bit Format_RGBA64 / Format_RGBA64_Premultiplied without 8-bit truncation.
QImage developFrame(const QImage &src, const CameraRawParams &params);

// True if `filePath` has a known RAW / CinemaDNG / EXR extension (case-insensitive).
bool isRawExtension(const QString &filePath);

// Sets `cameraRaw` on the specified video clip and records a single Undo step.
bool applyCameraRawToClip(Timeline *timeline, int videoTrackIndex, int clipIndex,
                          const CameraRawParams &params);

} // namespace cameraraw
