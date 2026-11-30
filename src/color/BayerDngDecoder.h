#pragma once

#include "CameraRawDevelop.h"

#include <QImage>
#include <QString>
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

// End-to-end native DNG pipeline: decodeDngFile -> debayerMalvarHeCutler16 -> cameraraw::developFrame.
QImage developDngFile(const QString &dngPath, const cameraraw::CameraRawParams &params,
                      QString *errorOut = nullptr);

// Wave 61: TimelineFrameRenderer SSOT integration helpers (thread-safe LRU cache).
bool isDngExtension(const QString &filePath);
QImage decodeDngCached16(const QString &dngPath);
void clearDngCache();
int dngCacheEntryCount();

} // namespace bayerdng
