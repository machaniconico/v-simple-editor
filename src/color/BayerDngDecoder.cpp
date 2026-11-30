#include "BayerDngDecoder.h"

#include <QDateTime>
#include <QFile>
#include <QFileInfo>
#include <QMutex>
#include <QMutexLocker>
#include <QRgba64>
#include <QVector>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

namespace bayerdng {

namespace {

constexpr int kMaxDngDim = 16384;

inline int colorAt(int x, int y, BayerPattern pat)
{
    // 0 = R, 1 = G, 2 = B
    const int rx = x & 1;
    const int ry = y & 1;
    switch (pat) {
    case BayerPattern::RGGB: return (ry == 0) ? (rx == 0 ? 0 : 1) : (rx == 0 ? 1 : 2);
    case BayerPattern::BGGR: return (ry == 0) ? (rx == 0 ? 2 : 1) : (rx == 0 ? 1 : 0);
    case BayerPattern::GRBG: return (ry == 0) ? (rx == 0 ? 1 : 0) : (rx == 0 ? 2 : 1);
    case BayerPattern::GBRG: return (ry == 0) ? (rx == 0 ? 1 : 2) : (rx == 0 ? 0 : 1);
    }
    return 1;
}

inline uint16_t readU16(const uint8_t *p, bool le)
{
    return le ? static_cast<uint16_t>(p[0] | (static_cast<uint16_t>(p[1]) << 8))
              : static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1]);
}

inline uint32_t readU32(const uint8_t *p, bool le)
{
    if (le) {
        return static_cast<uint32_t>(p[0])
             | (static_cast<uint32_t>(p[1]) << 8)
             | (static_cast<uint32_t>(p[2]) << 16)
             | (static_cast<uint32_t>(p[3]) << 24);
    }
    return (static_cast<uint32_t>(p[0]) << 24)
         | (static_cast<uint32_t>(p[1]) << 16)
         | (static_cast<uint32_t>(p[2]) << 8)
         | static_cast<uint32_t>(p[3]);
}

inline void writeU16LE(QByteArray &buf, uint16_t v)
{
    buf.append(static_cast<char>(v & 0xFFu));
    buf.append(static_cast<char>((v >> 8) & 0xFFu));
}

inline void writeU32LE(QByteArray &buf, uint32_t v)
{
    buf.append(static_cast<char>(v & 0xFFu));
    buf.append(static_cast<char>((v >> 8) & 0xFFu));
    buf.append(static_cast<char>((v >> 16) & 0xFFu));
    buf.append(static_cast<char>((v >> 24) & 0xFFu));
}

inline uint32_t readTagIntValue(const uint8_t *entry, uint16_t type, bool le)
{
    if (type == 3) // SHORT
        return readU16(entry + 8, le);
    if (type == 4) // LONG
        return readU32(entry + 8, le);
    if (type == 1) // BYTE
        return entry[8];
    return readU32(entry + 8, le);
}

BayerPattern patternFromCfaBytes(uint8_t c0, uint8_t c1, uint8_t c2, uint8_t c3, bool &valid)
{
    valid = true;
    // TIFF CFA color codes: 0=Red, 1=Green, 2=Blue
    if (c0 == 0 && c1 == 1 && c2 == 1 && c3 == 2) return BayerPattern::RGGB;
    if (c0 == 2 && c1 == 1 && c2 == 1 && c3 == 0) return BayerPattern::BGGR;
    if (c0 == 1 && c1 == 0 && c2 == 2 && c3 == 1) return BayerPattern::GRBG;
    if (c0 == 1 && c1 == 2 && c2 == 0 && c3 == 1) return BayerPattern::GBRG;
    valid = false;
    return BayerPattern::RGGB;
}

void cfaBytesFromPattern(BayerPattern pat, uint8_t out[4])
{
    switch (pat) {
    case BayerPattern::RGGB: out[0]=0; out[1]=1; out[2]=1; out[3]=2; break;
    case BayerPattern::BGGR: out[0]=2; out[1]=1; out[2]=1; out[3]=0; break;
    case BayerPattern::GRBG: out[0]=1; out[1]=0; out[2]=2; out[3]=1; break;
    case BayerPattern::GBRG: out[0]=1; out[1]=2; out[2]=0; out[3]=1; break;
    }
}

} // namespace

QImage debayerMalvarHeCutler16(const RawBayerImage &raw)
{
    const int w = raw.width;
    const int h = raw.height;
    if (w < 4 || h < 4 || w > kMaxDngDim || h > kMaxDngDim)
        return {};
    if (raw.samples.size() < static_cast<size_t>(w) * static_cast<size_t>(h))
        return {};

    const double blk = static_cast<double>(raw.blackLevel);
    const double denom = std::max(1.0, static_cast<double>(raw.whiteLevel) - blk);
    const double scale = 65535.0 / denom;

    // Normalize sensor samples to [0, 65535] float buffer for fast 5x5 Malvar-He-Cutler convolution
    std::vector<float> norm(static_cast<size_t>(w) * static_cast<size_t>(h));
    for (size_t i = 0; i < norm.size(); ++i) {
        const double v = (static_cast<double>(raw.samples[i]) - blk) * scale;
        norm[i] = static_cast<float>(std::clamp(v, 0.0, 65535.0));
    }

    auto at = [&](int x, int y) -> float {
        const int cx = std::clamp(x, 0, w - 1);
        const int cy = std::clamp(y, 0, h - 1);
        return norm[static_cast<size_t>(cy) * w + cx];
    };

    QImage out(w, h, QImage::Format_RGBA64);
    for (int y = 0; y < h; ++y) {
        auto *dstRow = reinterpret_cast<QRgba64 *>(out.scanLine(y));
        const int rowColor0 = colorAt(0, y, raw.pattern);
        const int rowColor1 = colorAt(1, y, raw.pattern);
        const bool redRow = (rowColor0 == 0 || rowColor1 == 0);

        for (int x = 0; x < w; ++x) {
            const int c = colorAt(x, y, raw.pattern);
            const float p = at(x, y);
            float r = 0.0f, g = 0.0f, b = 0.0f;

            if (c == 0 || c == 2) {
                // At R or B site
                const float gInterp =
                    (4.0f * p
                     + 2.0f * (at(x - 1, y) + at(x + 1, y) + at(x, y - 1) + at(x, y + 1))
                     - (at(x - 2, y) + at(x + 2, y) + at(x, y - 2) + at(x, y + 2))) * 0.125f;

                const float oppInterp =
                    (6.0f * p
                     + 2.0f * (at(x - 1, y - 1) + at(x + 1, y - 1) + at(x - 1, y + 1) + at(x + 1, y + 1))
                     - 1.5f * (at(x - 2, y) + at(x + 2, y) + at(x, y - 2) + at(x, y + 2))) * 0.125f;

                g = gInterp;
                if (c == 0) { r = p; b = oppInterp; }
                else        { b = p; r = oppInterp; }
            } else {
                // At G site: horizontal neighbors are R (if redRow) or B (if !redRow)
                g = p;
                const float horiz =
                    (5.0f * p
                     + 4.0f * (at(x - 1, y) + at(x + 1, y))
                     - (at(x - 2, y) + at(x + 2, y) + at(x - 1, y - 1) + at(x + 1, y - 1)
                        + at(x - 1, y + 1) + at(x + 1, y + 1))
                     + 0.5f * (at(x, y - 2) + at(x, y + 2))) * 0.125f;

                const float vert =
                    (5.0f * p
                     + 4.0f * (at(x, y - 1) + at(x, y + 1))
                     - (at(x, y - 2) + at(x, y + 2) + at(x - 1, y - 1) + at(x + 1, y - 1)
                        + at(x - 1, y + 1) + at(x + 1, y + 1))
                     + 0.5f * (at(x - 2, y) + at(x + 2, y))) * 0.125f;

                if (redRow) { r = horiz; b = vert; }
                else        { b = horiz; r = vert; }
            }

            const uint16_t r16 = static_cast<uint16_t>(std::lround(std::clamp(r, 0.0f, 65535.0f)));
            const uint16_t g16 = static_cast<uint16_t>(std::lround(std::clamp(g, 0.0f, 65535.0f)));
            const uint16_t b16 = static_cast<uint16_t>(std::lround(std::clamp(b, 0.0f, 65535.0f)));
            dstRow[x] = QRgba64::fromRgba64(r16, g16, b16, 65535);
        }
    }
    return out;
}

bool decodeDngFile(const QString &dngPath, RawBayerImage &outRaw, QString *errorOut)
{
    QFile f(dngPath);
    if (!f.open(QIODevice::ReadOnly)) {
        if (errorOut) *errorOut = QStringLiteral("Cannot open DNG file: %1").arg(dngPath);
        return false;
    }
    const QByteArray data = f.readAll();
    if (data.size() < 16) {
        if (errorOut) *errorOut = QStringLiteral("DNG file too small");
        return false;
    }

    const auto *bytes = reinterpret_cast<const uint8_t *>(data.constData());
    const size_t fileSize = static_cast<size_t>(data.size());

    bool le = true;
    if (bytes[0] == 'I' && bytes[1] == 'I') {
        le = true;
    } else if (bytes[0] == 'M' && bytes[1] == 'M') {
        le = false;
    } else {
        if (errorOut) *errorOut = QStringLiteral("Invalid TIFF/DNG byte-order magic");
        return false;
    }

    if (readU16(bytes + 2, le) != 42) {
        if (errorOut) *errorOut = QStringLiteral("Invalid TIFF/DNG magic number (expected 42)");
        return false;
    }

    const uint32_t ifdOffset = readU32(bytes + 4, le);
    if (ifdOffset < 8 || static_cast<size_t>(ifdOffset) + 2 > fileSize) {
        if (errorOut) *errorOut = QStringLiteral("DNG IFD offset out of range");
        return false;
    }

    const uint16_t numEntries = readU16(bytes + ifdOffset, le);
    if (numEntries == 0 || static_cast<size_t>(ifdOffset) + 2 + static_cast<size_t>(numEntries) * 12 > fileSize) {
        if (errorOut) *errorOut = QStringLiteral("DNG IFD entry table truncated");
        return false;
    }

    int width = 0, height = 0, bps = 16, compression = 1, photometric = 32803;
    uint32_t stripOffset = 0, stripByteCount = 0;
    uint32_t blackLevel = 0, whiteLevel = 65535;
    bool hasWhiteLevel = false;
    bool hasAsShotNeutral = false;
    std::array<double, 3> asShotNeutral = {1.0, 1.0, 1.0};
    BayerPattern pattern = BayerPattern::RGGB;
    bool cfaValid = true;

    for (uint16_t i = 0; i < numEntries; ++i) {
        const uint8_t *e = bytes + ifdOffset + 2 + static_cast<size_t>(i) * 12;
        const uint16_t tag   = readU16(e + 0, le);
        const uint16_t type  = readU16(e + 2, le);
        const uint32_t count = readU32(e + 4, le);

        switch (tag) {
        case 256: width = static_cast<int>(readTagIntValue(e, type, le)); break;
        case 257: height = static_cast<int>(readTagIntValue(e, type, le)); break;
        case 258: bps = static_cast<int>(readTagIntValue(e, type, le)); break;
        case 259: compression = static_cast<int>(readTagIntValue(e, type, le)); break;
        case 262: photometric = static_cast<int>(readTagIntValue(e, type, le)); break;
        case 273: stripOffset = readTagIntValue(e, type, le); break;
        case 279: stripByteCount = readTagIntValue(e, type, le); break;
        case 33422: // CFAPattern (4 bytes inline when count==4)
            if (count == 4) {
                pattern = patternFromCfaBytes(e[8], e[9], e[10], e[11], cfaValid);
            } else {
                cfaValid = false;
            }
            break;
        case 50714: blackLevel = readTagIntValue(e, type, le); break;
        case 50717: whiteLevel = readTagIntValue(e, type, le); hasWhiteLevel = true; break;
        case 50728: // AsShotNeutral (3 RATIONAL values)
            if (type == 5 && count == 3) {
                const uint32_t off = readU32(e + 8, le);
                if (static_cast<uint64_t>(off) + 24ULL <= static_cast<uint64_t>(fileSize)) {
                    std::array<double, 3> n = {1.0, 1.0, 1.0};
                    bool ok = true;
                    for (int c = 0; c < 3; ++c) {
                        const uint32_t num = readU32(bytes + off + c * 8, le);
                        const uint32_t den = readU32(bytes + off + c * 8 + 4, le);
                        if (den == 0 || num == 0) { ok = false; break; }
                        const double v = static_cast<double>(num) / static_cast<double>(den);
                        if (!std::isfinite(v)) { ok = false; break; }
                        n[c] = std::clamp(v, 0.05, 20.0);
                    }
                    if (ok) {
                        asShotNeutral = n;
                        hasAsShotNeutral = true;
                    }
                }
            }
            break;
        default: break;
        }
    }

    if (width < 4 || height < 4 || width > kMaxDngDim || height > kMaxDngDim) {
        if (errorOut) *errorOut = QStringLiteral("Invalid DNG dimensions: %1x%2").arg(width).arg(height);
        return false;
    }
    const bool validBps = (bps == 10 || bps == 12 || bps == 14 || bps == 16);
    if (!validBps || compression != 1 || photometric != 32803 || !cfaValid) {
        if (errorOut) *errorOut = QStringLiteral("Unsupported DNG format (expected uncompressed 10/12/14/16-bit Bayer CFA)");
        return false;
    }

    const uint64_t pixelCount = static_cast<uint64_t>(width) * static_cast<uint64_t>(height);
    const uint64_t neededBytes = (bps == 16)
        ? (pixelCount * 2ULL)
        : ((pixelCount * static_cast<uint64_t>(bps) + 7ULL) / 8ULL);
    if (stripByteCount < neededBytes
        || static_cast<uint64_t>(stripOffset) + neededBytes > static_cast<uint64_t>(fileSize)) {
        if (errorOut) *errorOut = QStringLiteral("DNG strip data out of file bounds");
        return false;
    }

    const uint32_t defaultWhite = (bps == 16) ? 65535u : ((1u << bps) - 1u);
    outRaw.width = width;
    outRaw.height = height;
    outRaw.bitsPerSample = bps;
    outRaw.pattern = pattern;
    outRaw.blackLevel = blackLevel;
    outRaw.whiteLevel = (hasWhiteLevel && whiteLevel > blackLevel) ? whiteLevel : defaultWhite;
    outRaw.hasAsShotNeutral = hasAsShotNeutral;
    outRaw.asShotNeutral = asShotNeutral;
    outRaw.samples.resize(static_cast<size_t>(pixelCount));

    const uint8_t *src = bytes + stripOffset;
    if (bps == 16) {
        for (size_t i = 0; i < static_cast<size_t>(pixelCount); ++i)
            outRaw.samples[i] = readU16(src + i * 2, le);
    } else {
        // Unpack MSB-first packed 10/12/14-bit CinemaDNG stream
        uint32_t bitBuf = 0;
        int bitCount = 0;
        size_t bytePos = 0;
        const uint32_t mask = (1u << bps) - 1u;
        for (size_t i = 0; i < static_cast<size_t>(pixelCount); ++i) {
            while (bitCount < bps) {
                bitBuf = (bitBuf << 8) | src[bytePos++];
                bitCount += 8;
            }
            bitCount -= bps;
            outRaw.samples[i] = static_cast<uint16_t>((bitBuf >> bitCount) & mask);
        }
    }

    return true;
}

bool writePackedDng(const QString &dngPath, const RawBayerImage &raw, int bitsPerSample, QString *errorOut)
{
    if (raw.width < 4 || raw.height < 4 || raw.width > kMaxDngDim || raw.height > kMaxDngDim) {
        if (errorOut) *errorOut = QStringLiteral("Invalid DNG dimensions");
        return false;
    }
    if (bitsPerSample != 10 && bitsPerSample != 12 && bitsPerSample != 14 && bitsPerSample != 16) {
        if (errorOut) *errorOut = QStringLiteral("Unsupported BitsPerSample (expected 10, 12, 14, or 16)");
        return false;
    }
    const size_t pixelCount = static_cast<size_t>(raw.width) * static_cast<size_t>(raw.height);
    if (raw.samples.size() < pixelCount) {
        if (errorOut) *errorOut = QStringLiteral("Insufficient Bayer samples");
        return false;
    }

    const uint16_t numTags = raw.hasAsShotNeutral ? 11 : 10;
    constexpr uint32_t kIfdOffset = 8;
    const uint32_t extraOffset = kIfdOffset + 2 + numTags * 12 + 4;
    const uint32_t extraBytes = raw.hasAsShotNeutral ? 24u : 0u;
    const uint32_t dataOffset = extraOffset + extraBytes;
    const uint32_t dataBytes = (bitsPerSample == 16)
        ? static_cast<uint32_t>(pixelCount * 2)
        : static_cast<uint32_t>((pixelCount * static_cast<size_t>(bitsPerSample) + 7) / 8);

    QByteArray buf;
    buf.reserve(static_cast<int>(dataOffset + dataBytes));

    // TIFF Little-Endian Header
    buf.append("II", 2);
    writeU16LE(buf, 42);
    writeU32LE(buf, kIfdOffset);

    // IFD
    writeU16LE(buf, numTags);
    auto writeTag = [&](uint16_t tag, uint16_t type, uint32_t count, uint32_t val) {
        writeU16LE(buf, tag);
        writeU16LE(buf, type);
        writeU32LE(buf, count);
        writeU32LE(buf, val);
    };

    const uint32_t defaultWhite = (bitsPerSample == 16) ? 65535u : ((1u << bitsPerSample) - 1u);
    const uint32_t whiteVal = (raw.whiteLevel > raw.blackLevel && raw.whiteLevel <= defaultWhite)
        ? raw.whiteLevel : defaultWhite;

    writeTag(256, 4, 1, static_cast<uint32_t>(raw.width));      // ImageWidth
    writeTag(257, 4, 1, static_cast<uint32_t>(raw.height));     // ImageLength
    writeTag(258, 3, 1, static_cast<uint32_t>(bitsPerSample));  // BitsPerSample
    writeTag(259, 3, 1, 1);                                     // Compression = Uncompressed
    writeTag(262, 3, 1, 32803);                                 // Photometric = CFA
    writeTag(273, 4, 1, dataOffset);                            // StripOffsets
    writeTag(279, 4, 1, dataBytes);                             // StripByteCounts
    {
        uint8_t cfa[4];
        cfaBytesFromPattern(raw.pattern, cfa);
        const uint32_t packed = static_cast<uint32_t>(cfa[0])
                              | (static_cast<uint32_t>(cfa[1]) << 8)
                              | (static_cast<uint32_t>(cfa[2]) << 16)
                              | (static_cast<uint32_t>(cfa[3]) << 24);
        writeTag(33422, 1, 4, packed);                          // CFAPattern
    }
    writeTag(50714, 4, 1, raw.blackLevel);                      // BlackLevel
    writeTag(50717, 4, 1, whiteVal);                            // WhiteLevel
    if (raw.hasAsShotNeutral)
        writeTag(50728, 5, 3, extraOffset);                     // AsShotNeutral (3 RATIONALs)
    writeU32LE(buf, 0); // Next IFD = 0

    if (raw.hasAsShotNeutral) {
        constexpr uint32_t kDen = 10000;
        for (int c = 0; c < 3; ++c) {
            const double v = std::isfinite(raw.asShotNeutral[c])
                ? std::clamp(raw.asShotNeutral[c], 0.05, 20.0) : 1.0;
            writeU32LE(buf, static_cast<uint32_t>(std::lround(v * kDen)));
            writeU32LE(buf, kDen);
        }
    }

    if (bitsPerSample == 16) {
        for (size_t i = 0; i < pixelCount; ++i)
            writeU16LE(buf, raw.samples[i]);
    } else {
        uint32_t bitBuf = 0;
        int bitCount = 0;
        const uint32_t mask = (1u << bitsPerSample) - 1u;
        for (size_t i = 0; i < pixelCount; ++i) {
            bitBuf = (bitBuf << bitsPerSample) | (static_cast<uint32_t>(raw.samples[i]) & mask);
            bitCount += bitsPerSample;
            while (bitCount >= 8) {
                bitCount -= 8;
                buf.append(static_cast<char>((bitBuf >> bitCount) & 0xFF));
            }
        }
        if (bitCount > 0)
            buf.append(static_cast<char>((bitBuf << (8 - bitCount)) & 0xFF));
    }

    QFile f(dngPath);
    if (!f.open(QIODevice::WriteOnly)) {
        if (errorOut) *errorOut = QStringLiteral("Failed to write DNG file: %1").arg(dngPath);
        return false;
    }
    if (f.write(buf) != buf.size()) {
        if (errorOut) *errorOut = QStringLiteral("Short write on DNG file");
        return false;
    }
    return true;
}

bool writeUncompressedDng(const QString &dngPath, const RawBayerImage &raw, QString *errorOut)
{
    return writePackedDng(dngPath, raw, 16, errorOut);
}

void estimateWhiteBalanceFromAsShotNeutral(const std::array<double, 3> &neutral,
                                           double &outTempK, double &outTint)
{
    const double nR = (std::isfinite(neutral[0]) && neutral[0] > 1e-4) ? std::clamp(neutral[0], 0.05, 20.0) : 1.0;
    const double nG = (std::isfinite(neutral[1]) && neutral[1] > 1e-4) ? std::clamp(neutral[1], 0.05, 20.0) : 1.0;
    const double nB = (std::isfinite(neutral[2]) && neutral[2] > 1e-4) ? std::clamp(neutral[2], 0.05, 20.0) : 1.0;

    // Inverse of CameraRawDevelop::computeWhiteBalanceGains:
    // gainR / gainB = nB / nR = 2^(delta * 0.9), delta = (tempK - 5600) / 4400
    const double rbRatio = nB / nR;
    const double delta = std::log2(rbRatio) / 0.9;
    outTempK = std::clamp(5600.0 + delta * 4400.0, 2000.0, 12000.0);

    const double greenRatio = nG / std::sqrt(nR * nB);
    outTint = std::clamp((std::log2(greenRatio) / 0.35) * 100.0, -100.0, 100.0);
}

cameraraw::CameraRawParams autoCameraRawFromDng(const RawBayerImage &raw)
{
    cameraraw::CameraRawParams p;
    if (raw.hasAsShotNeutral) {
        p.enabled = true;
        estimateWhiteBalanceFromAsShotNeutral(raw.asShotNeutral, p.colorTempK, p.tint);
    }
    return p;
}

QImage developDngFile(const QString &dngPath, const cameraraw::CameraRawParams &params,
                      QString *errorOut)
{
    RawBayerImage raw;
    if (!decodeDngFile(dngPath, raw, errorOut))
        return {};
    const QImage rgba64 = debayerMalvarHeCutler16(raw);
    if (rgba64.isNull()) {
        if (errorOut) *errorOut = QStringLiteral("Debayer failed");
        return {};
    }
    return cameraraw::developFrame(rgba64, params);
}

namespace {

struct DngCacheEntry {
    QString path;
    qint64 mtimeMs = 0;
    qint64 fileSize = 0;
    DngDecodedFrame frame;
};

constexpr int kMaxDngCacheEntries = 8;
QMutex g_dngCacheMutex;
QVector<DngCacheEntry> g_dngCache;

} // namespace

bool isDngExtension(const QString &filePath)
{
    return filePath.endsWith(QLatin1String(".dng"), Qt::CaseInsensitive);
}

DngDecodedFrame decodeDngWithMetaCached(const QString &dngPath)
{
    if (dngPath.isEmpty())
        return {};
    const QFileInfo fi(dngPath);
    if (!fi.exists() || !fi.isFile())
        return {};
    const qint64 mtime = fi.lastModified().toMSecsSinceEpoch();
    const qint64 sz = fi.size();

    {
        QMutexLocker lock(&g_dngCacheMutex);
        for (int i = 0; i < g_dngCache.size(); ++i) {
            if (g_dngCache[i].path == dngPath
                && g_dngCache[i].mtimeMs == mtime
                && g_dngCache[i].fileSize == sz) {
                // Move to MRU end
                DngCacheEntry hit = g_dngCache.takeAt(i);
                g_dngCache.append(hit);
                return hit.frame;
            }
        }
    }

    RawBayerImage raw;
    if (!decodeDngFile(dngPath, raw))
        return {};
    const QImage img16 = debayerMalvarHeCutler16(raw);
    if (img16.isNull())
        return {};

    DngDecodedFrame result;
    result.image16 = img16;
    result.bitsPerSample = raw.bitsPerSample;
    result.hasAsShotNeutral = raw.hasAsShotNeutral;
    result.asShotNeutral = raw.asShotNeutral;

    {
        QMutexLocker lock(&g_dngCacheMutex);
        for (int i = g_dngCache.size() - 1; i >= 0; --i) {
            if (g_dngCache[i].path == dngPath)
                g_dngCache.removeAt(i);
        }
        while (g_dngCache.size() >= kMaxDngCacheEntries)
            g_dngCache.removeFirst();
        g_dngCache.append({dngPath, mtime, sz, result});
    }
    return result;
}

QImage decodeDngCached16(const QString &dngPath)
{
    return decodeDngWithMetaCached(dngPath).image16;
}

void clearDngCache()
{
    QMutexLocker lock(&g_dngCacheMutex);
    g_dngCache.clear();
}

int dngCacheEntryCount()
{
    QMutexLocker lock(&g_dngCacheMutex);
    return g_dngCache.size();
}

} // namespace bayerdng
