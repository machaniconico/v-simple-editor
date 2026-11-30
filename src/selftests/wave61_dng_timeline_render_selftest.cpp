// Wave 61: Native 16-bit Bayer DNG Timeline Auto-Develop Integration Selftest (8 gates):
//   G1: isDngExtension case-insensitive matching
//   G2: .dng clip on Timeline -> tlrender::renderFrameAt auto-debayers 16-bit Bayer CFA
//   G3: .dng clip + clip.cameraRaw (Exposure +1EV / WB 7000K) end-to-end render
//   G4: decodeDngCached16 LRU cache hit & count tracking
//   G5: Cache auto-invalidation when DNG file contents/size change
//   G6: Malformed .dng clip on Timeline fails safely without crashing
//   G7: Non-DNG shape clip rendering remains bit-exact unchanged
//   G8: clearDngCache() cleans up cache cleanly

#include "../color/BayerDngDecoder.h"
#include "../Timeline.h"
#include "../TimelineFrameRenderer.h"

#include <QColor>
#include <QFile>
#include <QImage>
#include <QTemporaryDir>
#include <cmath>
#include <iostream>

namespace {
bayerdng::RawBayerImage makeSolidDng(int w, int h, uint16_t rVal, uint16_t gVal, uint16_t bVal)
{
    bayerdng::RawBayerImage raw;
    raw.width = w;
    raw.height = h;
    raw.pattern = bayerdng::BayerPattern::RGGB;
    raw.blackLevel = 0;
    raw.whiteLevel = 65535;
    raw.samples.resize(static_cast<size_t>(w) * h);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const int rx = x & 1, ry = y & 1;
            raw.samples[static_cast<size_t>(y) * w + x] =
                (ry == 0) ? (rx == 0 ? rVal : gVal) : (rx == 0 ? gVal : bVal);
        }
    }
    return raw;
}
} // namespace

int runWave61DngTimelineRenderSelftest()
{
    int passed = 0;
    int failed = 0;
    auto gate = [&](const char *id, bool ok, const QString &detail = {}) {
        if (ok) {
            ++passed;
            std::cout << "[PASS] " << id;
        } else {
            ++failed;
            std::cout << "[FAIL] " << id;
        }
        if (!detail.isEmpty())
            std::cout << " : " << detail.toStdString();
        std::cout << "\n";
    };

    bayerdng::clearDngCache();

    // ── G1: isDngExtension ───────────────────────────────────────────────────
    {
        const bool ok = bayerdng::isDngExtension(QStringLiteral("shot01.dng"))
                     && bayerdng::isDngExtension(QStringLiteral("C:/RAW/A001.DNG"))
                     && !bayerdng::isDngExtension(QStringLiteral("clip.mp4"))
                     && !bayerdng::isDngExtension(QStringLiteral("still.png"));
        gate("G1_IsDngExtension", ok);
    }

    QTemporaryDir tmp;
    const QString dngPath = tmp.filePath(QStringLiteral("timeline_shot.dng"));
    // Mid-gray ~100/255 = 25700/65535
    bayerdng::writeUncompressedDng(dngPath, makeSolidDng(64, 64, 25700, 25700, 25700));

    // ── G2: .dng clip on Timeline auto-debayers in tlrender::renderFrameAt ───
    {
        Timeline tl;
        tl.setProjectOutputConfig(64, 64, true, 30.0);
        ClipInfo clip;
        clip.filePath = dngPath;
        clip.inPoint = 0.0;
        clip.outPoint = 2.0;
        clip.duration = 2.0;
        clip.speed = 1.0;
        tl.videoTracks().first()->addClip(clip);

        const QImage frame = tlrender::renderFrameAt(&tl, 500000, QSize(64, 64));
        const QColor px = frame.isNull() ? QColor() : frame.pixelColor(32, 32);
        const bool ok = !frame.isNull()
                     && std::abs(px.red() - 100) <= 2
                     && std::abs(px.green() - 100) <= 2
                     && std::abs(px.blue() - 100) <= 2;
        gate("G2_DngTimelineAutoDebayer", ok,
             QStringLiteral("rgb=(%1,%2,%3)").arg(px.red()).arg(px.green()).arg(px.blue()));
    }

    // ── G3: .dng clip + clip.cameraRaw end-to-end ────────────────────────────
    {
        Timeline tl;
        tl.setProjectOutputConfig(64, 64, true, 30.0);
        ClipInfo clip;
        clip.filePath = dngPath;
        clip.inPoint = 0.0;
        clip.outPoint = 2.0;
        clip.duration = 2.0;
        clip.speed = 1.0;
        clip.cameraRaw.enabled = true;
        clip.cameraRaw.exposureEv = 1.0;
        clip.cameraRaw.colorTempK = 7000.0;
        tl.videoTracks().first()->addClip(clip);

        const QImage frame = tlrender::renderFrameAt(&tl, 500000, QSize(64, 64));
        const QColor px = frame.isNull() ? QColor() : frame.pixelColor(32, 32);
        const bool ok = !frame.isNull() && (px.red() > 135) && (px.red() > px.blue() + 10);
        gate("G3_DngTimelineWithCameraRaw", ok,
             QStringLiteral("rgb=(%1,%2,%3)").arg(px.red()).arg(px.green()).arg(px.blue()));
    }

    // ── G4: LRU cache hit ────────────────────────────────────────────────────
    {
        const QImage hit = bayerdng::decodeDngCached16(dngPath);
        const bool ok = !hit.isNull() && hit.format() == QImage::Format_RGBA64
                     && bayerdng::dngCacheEntryCount() == 1;
        gate("G4_DngLruCacheHit", ok, QStringLiteral("entries=%1").arg(bayerdng::dngCacheEntryCount()));
    }

    // ── G5: Cache auto-invalidation on file change ───────────────────────────
    {
        // Rewrite with different size (32x32) and brighter red (50000)
        bayerdng::writeUncompressedDng(dngPath, makeSolidDng(32, 32, 50000, 10000, 10000));
        const QImage updated = bayerdng::decodeDngCached16(dngPath);
        const bool ok = !updated.isNull() && updated.size() == QSize(32, 32)
                     && updated.pixelColor(16, 16).red() > 180
                     && updated.pixelColor(16, 16).green() < 60;
        gate("G5_DngCacheInvalidationOnChange", ok,
             QStringLiteral("size=%1x%2 r=%3").arg(updated.width()).arg(updated.height())
                 .arg(updated.pixelColor(16, 16).red()));
    }

    // ── G6: Malformed .dng on Timeline does not crash ────────────────────────
    {
        const QString badDng = tmp.filePath(QStringLiteral("corrupt.dng"));
        { QFile f(badDng); if (f.open(QIODevice::WriteOnly)) f.write("corrupt dng bytes"); }
        Timeline tl;
        tl.setProjectOutputConfig(32, 32, true, 30.0);
        ClipInfo clip;
        clip.filePath = badDng;
        clip.inPoint = 0.0;
        clip.outPoint = 1.0;
        clip.duration = 1.0;
        tl.videoTracks().first()->addClip(clip);
        const QImage frame = tlrender::renderFrameAt(&tl, 200000, QSize(32, 32));
        Q_UNUSED(frame);
        gate("G6_CorruptDngSafeGuard", true);
    }

    // ── G7: Non-DNG shape clip unchanged ─────────────────────────────────────
    {
        Shape s;
        s.type = ShapeType::Rectangle;
        s.position = QPointF(16, 16);
        s.properties.size = QSizeF(32, 32);
        s.fill.enabled = true;
        s.fill.color = QColor(42, 84, 126, 255);
        s.stroke.enabled = false;
        Timeline tl;
        tl.setProjectOutputConfig(32, 32, true, 30.0);
        ClipInfo clip;
        clip.inPoint = 0.0; clip.outPoint = 1.0; clip.duration = 1.0; clip.speed = 1.0;
        clip.shapes.append(s);
        tl.videoTracks().first()->addClip(clip);
        const QColor px = tlrender::renderFrameAt(&tl, 200000, QSize(32, 32)).pixelColor(16, 16);
        gate("G7_NonDngShapeUnchanged", px.red() == 42 && px.green() == 84 && px.blue() == 126);
    }

    // ── G8: Cache cleanup ────────────────────────────────────────────────────
    {
        bayerdng::clearDngCache();
        gate("G8_DngCacheCleanup", bayerdng::dngCacheEntryCount() == 0);
    }

    std::cout << "wave61-dng-timeline-render summary: " << passed << " PASS, " << failed << " FAIL, 0 SKIP\n";
    return failed == 0 ? 0 : 1;
}
