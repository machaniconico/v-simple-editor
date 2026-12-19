#include "SelftestRegistry.h"
// hdr_export16_selftest.cpp
// Headless selftest for HDR Stage2 export-side RGBA64 matte-free compositing.
// Run via: --selftest=hdr-export16

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <set>

#include <QByteArray>
#include <QColor>
#include <QImage>
#include <QPainter>
#include <QRgba64>
#include <QSize>
#include <QString>
#include <QTemporaryDir>
#include <QtEndian>
#include <QtGlobal>
#include <QVector>

#include "../TimelineFrameRenderer.h"
#include "../libavcore/Encode.h"
#include "../playback/SsotDecodeCache.h"
#include "../playback/TlrCompose16.h"
#include "../playback/hdrexport16_flag.h"

extern "C" {
#include <libavcodec/avcodec.h>
}

namespace {

struct EnvGuard {
    explicit EnvGuard(const char* name)
        : name(name), had(qEnvironmentVariableIsSet(name)), value(qgetenv(name))
    {
    }

    ~EnvGuard()
    {
        if (had)
            qputenv(name, value);
        else
            qunsetenv(name);
    }

    const char* name;
    bool had;
    QByteArray value;
};

QImage makePattern8(QSize size)
{
    QImage img(size, QImage::Format_RGBA8888);
    for (int y = 0; y < size.height(); ++y) {
        for (int x = 0; x < size.width(); ++x) {
            img.setPixelColor(x, y, QColor(20 + x * 17,
                                           40 + y * 19,
                                           90 + (x + y) * 11,
                                           255));
        }
    }
    return img;
}

QImage makeSolid8(QSize size, const QColor& color)
{
    QImage img(size, QImage::Format_RGBA8888);
    img.fill(color);
    return img;
}

QImage compose8Reference(const QVector<QImage>& placedBackToFront,
                         const QVector<double>& opacities,
                         QSize canvas)
{
    QImage out(canvas, QImage::Format_ARGB32_Premultiplied);
    out.fill(Qt::transparent);

    QPainter painter(&out);
    painter.setRenderHint(QPainter::SmoothPixmapTransform, false);
    painter.setCompositionMode(QPainter::CompositionMode_SourceOver);
    for (int i = 0; i < placedBackToFront.size(); ++i) {
        const QImage& img = placedBackToFront[i];
        const double rawOpacity = i < opacities.size() ? opacities[i] : 1.0;
        const double opacity = qBound(0.0, rawOpacity, 1.0);
        if (img.isNull() || opacity <= 0.001)
            continue;
        painter.setOpacity(opacity);
        painter.drawImage(0, 0, img);
    }
    painter.end();

    return out.convertToFormat(QImage::Format_RGBA8888);
}

bool pixelsEqual(const QImage& a, const QImage& b)
{
    if (a.size() != b.size())
        return false;
    const QImage aa = a.convertToFormat(QImage::Format_RGBA8888);
    const QImage bb = b.convertToFormat(QImage::Format_RGBA8888);
    for (int y = 0; y < aa.height(); ++y) {
        for (int x = 0; x < aa.width(); ++x) {
            if (aa.pixelColor(x, y) != bb.pixelColor(x, y))
                return false;
        }
    }
    return true;
}

struct DiffStats {
    double mae = 1e9;
    int maxAbs = 255;
};

DiffStats comparePixels(const QImage& a, const QImage& b)
{
    if (a.size() != b.size())
        return DiffStats{};
    const QImage aa = a.convertToFormat(QImage::Format_RGBA8888);
    const QImage bb = b.convertToFormat(QImage::Format_RGBA8888);
    long long sum = 0;
    int maxAbs = 0;
    int count = 0;
    for (int y = 0; y < aa.height(); ++y) {
        for (int x = 0; x < aa.width(); ++x) {
            const QColor ca = aa.pixelColor(x, y);
            const QColor cb = bb.pixelColor(x, y);
            const int diffs[4] = {
                std::abs(ca.red() - cb.red()),
                std::abs(ca.green() - cb.green()),
                std::abs(ca.blue() - cb.blue()),
                std::abs(ca.alpha() - cb.alpha())
            };
            for (int d : diffs) {
                sum += d;
                if (d > maxAbs)
                    maxAbs = d;
                ++count;
            }
        }
    }
    return DiffStats{count > 0 ? double(sum) / double(count) : 1e9, maxAbs};
}

bool internalRgba64KeepsMoreThan8Bit()
{
    const int width = 600;
    QImage grad(width, 1, QImage::Format_RGBA64_Premultiplied);
    QRgba64* gradLine = reinterpret_cast<QRgba64*>(grad.scanLine(0));
    for (int x = 0; x < width; ++x)
        gradLine[x] = qRgba64(static_cast<quint16>(20000 + x), 0, 0, 65535);

    QImage canvas64(width, 1, QImage::Format_RGBA64_Premultiplied);
    canvas64.fill(QColor(0, 0, 0, 0));
    QPainter painter(&canvas64);
    painter.setCompositionMode(QPainter::CompositionMode_SourceOver);
    painter.drawImage(0, 0, grad);
    painter.end();

    std::set<quint16> distinct;
    const QRgba64* outLine = reinterpret_cast<const QRgba64*>(canvas64.constScanLine(0));
    for (int x = 0; x < width; ++x)
        distinct.insert(outLine[x].red());
    return distinct.size() > 256;
}

bool writeDecodeFixture(const QString& path, int width, bool tenBit)
{
    libavcore::EncodeRequest req;
    req.width = width;
    req.height = 32;
    req.fps = 25;
    req.outputPath = path.toStdString();
    req.videoCodecName = tenBit ? "ffv1" : "mpeg4";
    req.hwVendorHint = "none";
    req.videoBitrateBits = 1200000;
    // Select the encoder's 10-bit input path for the lossless ramp.
    req.isHlg = tenBit;
    if (!avcodec_find_encoder_by_name(req.videoCodecName.c_str()))
        return false;

    libavcore::FrameEncoder encoder;
    if (encoder.open(req))
        return false;

    if (!tenBit) {
        const QImage img = makeSolid8(QSize(width, req.height), QColor(220, 40, 120));
        return encoder.outputPixelFormat() == AV_PIX_FMT_YUV420P
            && encoder.pushFrame(img, 0) && !encoder.finalize();
    }

    if (encoder.outputPixelFormat() != AV_PIX_FMT_YUV420P10LE)
        return false;
    AVFrame* frame = av_frame_alloc();
    if (!frame)
        return false;
    frame->format = AV_PIX_FMT_YUV420P10LE;
    frame->width = width;
    frame->height = req.height;
    bool ok = av_frame_get_buffer(frame, 0) >= 0;
    if (ok) {
        for (int plane = 0; plane < 3; ++plane) {
            const bool luma = plane == 0;
            const int planeW = luma ? width : width / 2;
            const int planeH = luma ? req.height : req.height / 2;
            for (int y = 0; y < planeH; ++y) {
                auto* row = frame->data[plane] + y * frame->linesize[plane];
                for (int x = 0; x < planeW; ++x)
                    qToLittleEndian(static_cast<quint16>(luma ? 128 + x : 512), row + 2 * x);
            }
        }
        ok = encoder.pushFrameNative(frame, 0);
    }
    av_frame_free(&frame);
    return ok && !encoder.finalize();
}

bool hasNativePrecision(const QImage& image)
{
    if (image.format() != QImage::Format_RGBA64)
        return false;
    std::set<quint16> distinct;
    bool hasNon8BitValue = false;
    const auto* row = reinterpret_cast<const QRgba64*>(image.constScanLine(0));
    for (int x = 0; x < image.width(); ++x) {
        const quint16 red = row[x].red();
        distinct.insert(red);
        hasNon8BitValue |= red % 257 != 0;
    }
    return hasNon8BitValue && distinct.size() > 256;
}

bool bytesEqual(const QImage& a, const QImage& b)
{
    return !a.isNull() && a.size() == b.size() && a.format() == b.format()
        && a.bytesPerLine() == b.bytesPerLine()
        && std::memcmp(a.constBits(), b.constBits(), a.sizeInBytes()) == 0;
}

} // namespace

int runHdrExport16Selftest()
{
    int passed = 0;
    int failed = 0;

    auto check = [&](int g, const char* desc, bool ok) {
        std::printf("[hdr-export16] %s G%d %s\n",
                    ok ? "PASS" : "FAIL", g, desc);
        ok ? ++passed : ++failed;
    };

    const EnvGuard exportGuard("VEDITOR_HDR_EXPORT16");

    qunsetenv("VEDITOR_HDR_EXPORT16");
    check(1, "flag OFF when env unset",
          !hdrexport16::enabledFromEnv()
          && !hdrexport16::enabledFromEnvValue(QString()));

    qputenv("VEDITOR_HDR_EXPORT16", QByteArray("1"));
    check(2, "flag ON when env == 1",
          hdrexport16::enabledFromEnv()
          && hdrexport16::enabledFromEnvValue(QStringLiteral("1")));

    qputenv("VEDITOR_HDR_EXPORT16", QByteArray("0"));
    check(3, "flag OFF when env == 0 and rejects non-1 values",
          !hdrexport16::enabledFromEnv()
          && !hdrexport16::enabledFromEnvValue(QStringLiteral("0"))
          && !hdrexport16::enabledFromEnvValue(QStringLiteral("2")));

    const QSize canvas(7, 5);
    const QImage base = makePattern8(canvas);

    {
        QVector<QImage> placed;
        placed.append(base);
        const QImage got = tlrcompose16::composeRgba64ToRgba8888(placed, canvas);
        check(4, "single-layer compose == original (strict match)",
              pixelsEqual(got, base));
    }

    {
        const QImage overlay = makeSolid8(canvas, QColor(220, 40, 120, 255));
        QVector<QImage> placed;
        placed.append(base);
        placed.append(overlay);
        QVector<double> opacities;
        opacities.append(1.0);
        opacities.append(0.5);

        const QImage got = tlrcompose16::composeRgba64ToRgba8888(placed, opacities, canvas);
        const QImage want = compose8Reference(placed, opacities, canvas);
        const DiffStats diff = comparePixels(got, want);
        check(5, "2-layer compose MAE <= 2 and max abs diff <= 3",
              diff.mae <= 2.0 && diff.maxAbs <= 3);
    }

    check(6, "extra-precision distinct RGBA64 values > 256",
          internalRgba64KeepsMoreThan8Bit());

    {
        const QImage skipped = makeSolid8(canvas, QColor(255, 0, 0, 255));
        QVector<QImage> placed;
        placed.append(base);
        placed.append(QImage());
        placed.append(skipped);
        placed.append(skipped);
        QVector<double> opacities;
        opacities.append(1.0);
        opacities.append(1.0);
        opacities.append(0.0);
        opacities.append(0.001);

        const QImage got = tlrcompose16::composeRgba64ToRgba8888(placed, opacities, canvas);
        check(7, "null and zero-opacity layers are skipped",
              pixelsEqual(got, base));
    }

    {
        QVector<QImage> placed;
        placed.append(base);
        const QImage got = tlrcompose16::composeRgba64ToRgba8888(placed, canvas);
        check(8, "output format == QImage::Format_RGBA8888",
              got.format() == QImage::Format_RGBA8888);
    }

    {
        const EnvGuard cacheGuard("VEDITOR_SSOT_DECODE_CACHE");
        const EnvGuard matteGuard("VEDITOR_HDR_MATTE16");
        const EnvGuard overlayGuard("VEDITOR_HDR_OVERLAY");
        qunsetenv("VEDITOR_SSOT_DECODE_CACHE");
        qunsetenv("VEDITOR_HDR_MATTE16");
        qunsetenv("VEDITOR_HDR_OVERLAY");

        QTemporaryDir tmpDir;
        const QString path10 = tmpDir.filePath(QStringLiteral("ramp10.mkv"));
        const QString path10Aligned = tmpDir.filePath(QStringLiteral("ramp10-aligned.mkv"));
        const QString path8 = tmpDir.filePath(QStringLiteral("sdr8.mp4"));
        const bool fixture10 = tmpDir.isValid() && writeDecodeFixture(path10, 514, true);
        const bool fixture10Aligned = tmpDir.isValid() && writeDecodeFixture(path10Aligned, 512, true);
        const bool fixture8 = tmpDir.isValid() && writeDecodeFixture(path8, 512, false);
        if (!fixture10 || !fixture10Aligned || !fixture8)
            std::printf("[hdr-export16] fixture setup failed (10-bit=%d, aligned=%d, 8-bit=%d)\n",
                        fixture10, fixture10Aligned, fixture8);

        playback::SsotDecodeCache cache;
        cache.setEnabled(true);
        const QImage rgba8 = fixture10 ? cache.decodeFrame(path10, 0.0) : QImage();
        const QImage rgba64 = fixture10
            ? cache.decodeFrame(path10, 0.0, false, 0.0, false, true) : QImage();
        const QImage hit8 = fixture10 ? cache.decodeFrame(path10, 0.0) : QImage();
        const QImage hit64 = fixture10
            ? cache.decodeFrame(path10, 0.0, false, 0.0, false, true) : QImage();
        check(9, "10-bit decode preserves native precision and caches both formats independently",
              rgba8.format() == QImage::Format_RGBA8888 && hasNativePrecision(rgba64)
              && bytesEqual(hit8, rgba8) && bytesEqual(hit64, rgba64)
              && cache.stats().cacheHits == 2 && cache.stats().cachedFrames == 2);

        const QImage aligned64 = fixture10Aligned
            ? cache.decodeFrame(path10Aligned, 0.0, false, 0.0, false, true) : QImage();
        const QImage sdr = fixture8
            ? cache.decodeFrame(path8, 0.0, false, 0.0, false, true) : QImage();
        cache.setEnabled(false);
        const QImage oneShot64 = fixture10
            ? cache.decodeFrame(path10, 0.0, false, 0.0, false, true) : QImage();
        const QImage oneShotAligned64 = fixture10Aligned
            ? cache.decodeFrame(path10Aligned, 0.0, false, 0.0, false, true) : QImage();
        const QImage sdrDefault = fixture8 ? cache.decodeFrame(path8, 0.0) : QImage();
        check(10, "pooled and one-shot RGBA64 bytes match and SDR stays at four bytes per pixel",
              rgba64.format() == QImage::Format_RGBA64 && bytesEqual(rgba64, oneShot64)
              && aligned64.format() == QImage::Format_RGBA64
              && bytesEqual(aligned64, oneShotAligned64)
              && sdr.format() == QImage::Format_RGBA8888
              && sdr.bytesPerLine() == sdr.width() * 4 && bytesEqual(sdr, sdrDefault));

        // Keep the temporary fixture out of the singleton's session pool.
        qputenv("VEDITOR_SSOT_DECODE_CACHE", "0");
        qputenv("VEDITOR_HDR_EXPORT16", "1");
        const QImage native64 = fixture10
            ? tlrender::detail::decodeClipFrameNativeForTest(path10, 0.0) : QImage();
        qunsetenv("VEDITOR_HDR_EXPORT16");
        const QImage native8 = fixture10
            ? tlrender::detail::decodeClipFrameNativeForTest(path10, 0.0) : QImage();
        check(11, "renderer decodes native RGBA64 with HDR export enabled and RGBA8888 with HDR flags unset",
              hasNativePrecision(native64) && native8.format() == QImage::Format_RGBA8888);
    }

    std::printf("[hdr-export16] summary: gates=11 passed=%d failed=%d\n",
                passed, failed);
    selftests::reportTally(passed, failed, 0);
    return failed == 0 ? 0 : 1;
}
