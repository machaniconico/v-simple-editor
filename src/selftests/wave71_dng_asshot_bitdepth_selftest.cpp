#include "../color/BayerDngDecoder.h"

#include <QDebug>
#include <QFileInfo>
#include <QRgba64>
#include <QTemporaryDir>

#include <cmath>
#include <cstdint>
#include <limits>

namespace {

bool roundTripBitDepth(const QString &tmpDir, int bps)
{
    bayerdng::RawBayerImage src;
    src.width = 16;
    src.height = 16;
    src.bitsPerSample = bps;
    src.pattern = bayerdng::BayerPattern::RGGB;
    src.blackLevel = 0;
    const uint32_t maxVal = (bps == 16) ? 65535u : ((1u << bps) - 1u);
    src.whiteLevel = maxVal;
    src.samples.resize(16 * 16);
    for (int i = 0; i < 16 * 16; ++i)
        src.samples[i] = static_cast<uint16_t>((i * 73) % (maxVal + 1));

    const QString path = tmpDir + QStringLiteral("/packed_%1bit.dng").arg(bps);
    QString err;
    if (!bayerdng::writePackedDng(path, src, bps, &err)) {
        qWarning() << "[wave71] writePackedDng" << bps << "failed:" << err;
        return false;
    }

    bayerdng::RawBayerImage dst;
    if (!bayerdng::decodeDngFile(path, dst, &err)) {
        qWarning() << "[wave71] decodeDngFile" << bps << "failed:" << err;
        return false;
    }
    if (dst.bitsPerSample != bps || dst.samples != src.samples) {
        qWarning() << "[wave71] bit-exact sample mismatch for" << bps << "bit";
        return false;
    }

    // Verify 16-bit debayer succeeds on unpacked samples
    const QImage rgba64 = bayerdng::debayerMalvarHeCutler16(dst);
    if (rgba64.isNull() || rgba64.format() != QImage::Format_RGBA64) {
        qWarning() << "[wave71] debayer failed for" << bps << "bit";
        return false;
    }
    return true;
}

bool gate1Packed10BitRoundTrip(const QString &tmpDir)
{
    if (!roundTripBitDepth(tmpDir, 10))
        return false;
    qInfo() << "[wave71] G1 PASS: packed 10-bit CinemaDNG bit-exact round-trip & 16-bit debayer";
    return true;
}

bool gate2Packed12BitRoundTrip(const QString &tmpDir)
{
    if (!roundTripBitDepth(tmpDir, 12))
        return false;
    qInfo() << "[wave71] G2 PASS: packed 12-bit CinemaDNG bit-exact round-trip & 16-bit debayer";
    return true;
}

bool gate3Packed14BitRoundTrip(const QString &tmpDir)
{
    if (!roundTripBitDepth(tmpDir, 14))
        return false;
    qInfo() << "[wave71] G3 PASS: packed 14-bit CinemaDNG bit-exact round-trip & 16-bit debayer";
    return true;
}

bool gate4AsShotNeutralTagRoundTrip(const QString &tmpDir)
{
    bayerdng::RawBayerImage src;
    src.width = 16;
    src.height = 16;
    src.bitsPerSample = 12;
    src.whiteLevel = 4095;
    src.hasAsShotNeutral = true;
    src.asShotNeutral = {0.52, 1.0, 0.78};
    src.samples.assign(16 * 16, 2048);

    const QString path = tmpDir + QStringLiteral("/asshot_12bit.dng");
    QString err;
    if (!bayerdng::writePackedDng(path, src, 12, &err)) {
        qWarning() << "[wave71] G4 fail: writePackedDng:" << err;
        return false;
    }

    bayerdng::RawBayerImage dst;
    if (!bayerdng::decodeDngFile(path, dst, &err)) {
        qWarning() << "[wave71] G4 fail: decodeDngFile:" << err;
        return false;
    }
    if (!dst.hasAsShotNeutral
        || std::abs(dst.asShotNeutral[0] - 0.52) > 1e-3
        || std::abs(dst.asShotNeutral[1] - 1.00) > 1e-3
        || std::abs(dst.asShotNeutral[2] - 0.78) > 1e-3) {
        qWarning() << "[wave71] G4 fail: AsShotNeutral mismatch"
                   << dst.hasAsShotNeutral << dst.asShotNeutral[0] << dst.asShotNeutral[1] << dst.asShotNeutral[2];
        return false;
    }
    qInfo() << "[wave71] G4 PASS: TIFF tag 50728 AsShotNeutral RATIONAL round-trip";
    return true;
}

bool gate5EstimateWhiteBalanceNeutralAndWarmCool()
{
    double tempK = 0.0, tint = 0.0;
    // Neutral (1, 1, 1) -> 5600K, tint 0
    bayerdng::estimateWhiteBalanceFromAsShotNeutral({1.0, 1.0, 1.0}, tempK, tint);
    if (std::abs(tempK - 5600.0) > 1.0 || std::abs(tint) > 0.1) {
        qWarning() << "[wave71] G5 fail: neutral WB tempK=" << tempK << "tint=" << tint;
        return false;
    }

    // Warm shift (nB > nR -> higher R/B gain -> higher Kelvin slider)
    double warmK = 0.0, warmTint = 0.0;
    bayerdng::estimateWhiteBalanceFromAsShotNeutral({0.6, 1.0, 1.1}, warmK, warmTint);
    // Cool shift (nR > nB -> lower Kelvin slider)
    double coolK = 0.0, coolTint = 0.0;
    bayerdng::estimateWhiteBalanceFromAsShotNeutral({1.1, 1.0, 0.6}, coolK, coolTint);

    if (!(warmK > 6500.0 && coolK < 4500.0)) {
        qWarning() << "[wave71] G5 fail: warm/cool WB direction warmK=" << warmK << "coolK=" << coolK;
        return false;
    }
    qInfo() << "[wave71] G5 PASS: AsShotNeutral -> Kelvin/Tint calibration (neutral=5600K, warm="
            << QString::number(warmK, 'f', 0) << "K, cool=" << QString::number(coolK, 'f', 0) << "K)";
    return true;
}

bool gate6AutoCameraRawFromDng(const QString &tmpDir)
{
    bayerdng::RawBayerImage raw;
    raw.width = 16; raw.height = 16; raw.bitsPerSample = 14; raw.whiteLevel = 16383;
    raw.hasAsShotNeutral = true;
    raw.asShotNeutral = {0.65, 1.0, 0.95};
    raw.samples.assign(16 * 16, 8192);

    const QString path = tmpDir + QStringLiteral("/auto_wb.dng");
    if (!bayerdng::writePackedDng(path, raw, 14))
        return false;

    bayerdng::RawBayerImage decoded;
    if (!bayerdng::decodeDngFile(path, decoded))
        return false;

    const cameraraw::CameraRawParams p = bayerdng::autoCameraRawFromDng(decoded);
    if (!p.enabled || p.colorTempK <= 5600.0) {
        qWarning() << "[wave71] G6 fail: autoCameraRawFromDng enabled=" << p.enabled << "tempK=" << p.colorTempK;
        return false;
    }
    const QImage dev = bayerdng::developDngFile(path, p);
    if (dev.isNull() || dev.format() != QImage::Format_RGBA64) {
        qWarning() << "[wave71] G6 fail: developDngFile 14-bit RGBA64 failed";
        return false;
    }
    qInfo() << "[wave71] G6 PASS: autoCameraRawFromDng -> 14-bit RGBA64 E2E develop (tempK="
            << QString::number(p.colorTempK, 'f', 0) << "K)";
    return true;
}

bool gate7PackedFileSizeEfficiency(const QString &tmpDir)
{
    const qint64 sz10 = QFileInfo(tmpDir + QStringLiteral("/packed_10bit.dng")).size();
    const qint64 sz12 = QFileInfo(tmpDir + QStringLiteral("/packed_12bit.dng")).size();
    const qint64 sz14 = QFileInfo(tmpDir + QStringLiteral("/packed_14bit.dng")).size();
    if (!(sz10 > 0 && sz10 < sz12 && sz12 < sz14)) {
        qWarning() << "[wave71] G7 fail: packed sizes not strictly ordered" << sz10 << sz12 << sz14;
        return false;
    }
    qInfo() << "[wave71] G7 PASS: packed CinemaDNG byte sizes strictly ordered (10b=" << sz10
            << " < 12b=" << sz12 << " < 14b=" << sz14 << ")";
    return true;
}

bool gate8InvalidBitDepthAndNanNeutralGuard(const QString &tmpDir)
{
    bayerdng::RawBayerImage raw;
    raw.width = 8; raw.height = 8;
    raw.samples.assign(64, 100);
    QString err;
    if (bayerdng::writePackedDng(tmpDir + QStringLiteral("/bad_bps.dng"), raw, 9, &err)) {
        qWarning() << "[wave71] G8 fail: unsupported 9-bit accepted";
        return false;
    }

    double k = 0.0, t = 0.0;
    const double qnan = std::numeric_limits<double>::quiet_NaN();
    bayerdng::estimateWhiteBalanceFromAsShotNeutral({qnan, 0.0, -5.0}, k, t);
    if (!std::isfinite(k) || !std::isfinite(t) || k < 2000.0 || k > 12000.0) {
        qWarning() << "[wave71] G8 fail: non-finite WB estimate k=" << k << "t=" << t;
        return false;
    }
    qInfo() << "[wave71] G8 PASS: unsupported bit-depth & NaN AsShotNeutral guard";
    return true;
}

} // namespace

int runWave71DngAsShotBitdepthSelftest()
{
    qInfo() << "=== Wave 71 CinemaDNG 10/12/14-bit Packed & AsShotNeutral WB Selftest ===";
    QTemporaryDir tmpDir;
    if (!tmpDir.isValid()) {
        qWarning() << "[wave71] Failed to create QTemporaryDir";
        return 1;
    }

    const bool g1 = gate1Packed10BitRoundTrip(tmpDir.path());
    const bool g2 = gate2Packed12BitRoundTrip(tmpDir.path());
    const bool g3 = gate3Packed14BitRoundTrip(tmpDir.path());
    const bool g4 = gate4AsShotNeutralTagRoundTrip(tmpDir.path());
    const bool g5 = gate5EstimateWhiteBalanceNeutralAndWarmCool();
    const bool g6 = gate6AutoCameraRawFromDng(tmpDir.path());
    const bool g7 = gate7PackedFileSizeEfficiency(tmpDir.path());
    const bool g8 = gate8InvalidBitDepthAndNanNeutralGuard(tmpDir.path());

    const int passed = (g1 ? 1 : 0) + (g2 ? 1 : 0) + (g3 ? 1 : 0) + (g4 ? 1 : 0)
                     + (g5 ? 1 : 0) + (g6 ? 1 : 0) + (g7 ? 1 : 0) + (g8 ? 1 : 0);
    qInfo() << "=== Wave 71 Summary:" << passed << "/ 8 gates PASS ===";
    return (passed == 8) ? 0 : 1;
}
