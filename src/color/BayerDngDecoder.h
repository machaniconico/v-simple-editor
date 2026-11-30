#pragma once

#include "CameraRawDevelop.h"

#include <QImage>
#include <QString>
#include <array>
#include <cstdint>
#include <vector>

namespace bayerdng {

enum class BayerPattern : int {
    RGGB = 0,
    BGGR = 1,
    GRBG = 2,
    GBRG = 3
};

struct RawBayerImage {
    int width = 0;
    int height = 0;
    int bitsPerSample = 16;
    BayerPattern pattern = BayerPattern::RGGB;
    uint32_t blackLevel = 0;
    uint32_t whiteLevel = 65535;
    bool hasAsShotNeutral = false;
    std::array<double, 3> asShotNeutral = {1.0, 1.0, 1.0};
    std::vector<uint16_t> samples; // width * height single-channel CFA sensor values
};

// High-quality 5x5 Malvar-He-Cutler (2004) gradient-corrected Bayer demosaicing.
// Preserves full 16-bit sensor precision in QImage::Format_RGBA64 without 8-bit truncation.
QImage debayerMalvarHeCutler16(const RawBayerImage &raw);

// Parses an uncompressed 16-bit Bayer CFA TIFF/DNG file (little- or big-endian) with
// strict bounds checking against malformed/truncated/overflow headers.
bool decodeDngFile(const QString &dngPath, RawBayerImage &outRaw, QString *errorOut = nullptr);

// Writes a standards-compliant uncompressed 16-bit Bayer CFA DNG file (little-endian TIFF).
bool writeUncompressedDng(const QString &dngPath, const RawBayerImage &raw, QString *errorOut = nullptr);

// Wave 71: Writes a packed 10/12/14/16-bit CinemaDNG file (including optional AsShotNeutral tag 50728).
bool writePackedDng(const QString &dngPath, const RawBayerImage &raw, int bitsPerSample,
                    QString *errorOut = nullptr);

// Wave 71: Converts DNG AsShotNeutral [nR, nG, nB] into calibrated CameraRaw Kelvin & Tint.
void estimateWhiteBalanceFromAsShotNeutral(const std::array<double, 3> &neutral,
                                           double &outTempK, double &outTint);
cameraraw::CameraRawParams autoCameraRawFromDng(const RawBayerImage &raw);

// End-to-end native DNG pipeline: decodeDngFile -> debayerMalvarHeCutler16 -> cameraraw::developFrame.
QImage developDngFile(const QString &dngPath, const cameraraw::CameraRawParams &params,
                      QString *errorOut = nullptr);

// Wave 61/78: TimelineFrameRenderer SSOT integration helpers (thread-safe LRU cache with metadata).
struct DngDecodedFrame {
    QImage image16;
    int bitsPerSample = 0;
    bool hasAsShotNeutral = false;
    std::array<double, 3> asShotNeutral = {1.0, 1.0, 1.0};
    bool isValid() const { return !image16.isNull(); }
};

bool isDngExtension(const QString &filePath);
DngDecodedFrame decodeDngWithMetaCached(const QString &dngPath);
QImage decodeDngCached16(const QString &dngPath);
void clearDngCache();
int dngCacheEntryCount();

} // namespace bayerdng
