// camera_raw_selftest.cpp
// Wave 48 selftest:
//   G1: Default/disabled CameraRawParams strict bit-exact no-op (8-bit & 16-bit)
//   G2: Exposure +1.0 EV and ISO 1600/800 equivalence & monotonic brightness
//   G3: White balance Kelvin shift (3200K cool vs 5600K neutral vs 8500K warm)
//   G4: Highlight recovery smooth shoulder compression preserving midtones
//   G5: 16-bit Format_RGBA64 preservation without 8-bit quantization loss
//   G6: Sparse .veditor JSON round-trip (omits default, preserves non-default)
//   G7: End-to-end SSOT tlrender::renderFrameAt applies clip.cameraRaw
//   G8: applyCameraRawToClip 1-step Undo + isRawExtension detection

#include "color/CameraRawDevelop.h"
#include "ProjectFile.h"
#include "ShapeLayer.h"
#include "Timeline.h"
#include "TimelineFrameRenderer.h"

#include <QFile>
#include <QImage>
#include <QRgba64>
#include <QTemporaryDir>

#include <cmath>
#include <iostream>

namespace {

ClipInfo makeSolidRect(const QColor &color, double durationSec, const QSize &canvas)
{
    Shape s;
    s.type = ShapeType::Rectangle;
    s.position = QPointF(canvas.width() * 0.5, canvas.height() * 0.5);
    s.properties.size = QSizeF(canvas.width(), canvas.height());
    s.fill.enabled = true;
    s.fill.color = color;
    s.stroke.enabled = false;

    ClipInfo c;
    c.inPoint = 0.0;
    c.outPoint = durationSec;
    c.duration = durationSec;
    c.speed = 1.0;
    c.shapes.append(s);
    return c;
}

} // namespace

int runCameraRawSelftest()
{
    int passed = 0;
    int failed = 0;
    auto gate = [&](const char *id, bool ok, const QString &msg) {
        if (ok) {
            ++passed;
            std::cout << "[PASS] " << id << ": " << msg.toStdString() << "\n";
        } else {
            ++failed;
            std::cout << "[FAIL] " << id << ": " << msg.toStdString() << "\n";
        }
    };

    // ── G1: Strict bit-exact no-op when disabled or default ────────────────────
    {
        QImage img8(16, 16, QImage::Format_RGBA8888);
        img8.fill(QColor(120, 140, 160, 200));
        QImage img16(16, 16, QImage::Format_RGBA64);
        img16.fill(QRgba64::fromRgba64(30000, 35000, 40000, 65535));

        cameraraw::CameraRawParams def;
        cameraraw::CameraRawParams disabledWithEdits;
        disabledWithEdits.enabled = false;
        disabledWithEdits.exposureEv = 2.0;

        const QImage out8a = cameraraw::developFrame(img8, def);
        const QImage out8b = cameraraw::developFrame(img8, disabledWithEdits);
        const QImage out16 = cameraraw::developFrame(img16, def);
        const bool ok = (out8a == img8) && (out8b == img8) && (out16 == img16);
        gate("G1", ok, QStringLiteral("CameraRaw default/disabled no-op: 8a=%1 8b=%2 16=%3")
                           .arg(out8a == img8).arg(out8b == img8).arg(out16 == img16));
    }

    // ── G2: Exposure +1.0 EV and ISO 1600/800 equivalence ──────────────────────
    {
        QImage src(8, 8, QImage::Format_RGBA8888);
        src.fill(QColor(100, 100, 100, 255));

        cameraraw::CameraRawParams pEv;
        pEv.enabled = true;
        pEv.exposureEv = 1.0;

        cameraraw::CameraRawParams pIso;
        pIso.enabled = true;
        pIso.baseIso = 800;
        pIso.iso = 1600;

        const QImage outEv = cameraraw::developFrame(src, pEv);
        const QImage outIso = cameraraw::developFrame(src, pIso);
        const int rEv = qRed(outEv.pixel(4, 4));
        const int rIso = qRed(outIso.pixel(4, 4));
        const bool ok = (rEv > 125) && (std::abs(rEv - rIso) <= 1);
        gate("G2", ok, QStringLiteral("Exposure +1EV vs ISO 1600: rEv=%1 rIso=%2 (in=100)")
                           .arg(rEv).arg(rIso));
    }

    // ── G3: White balance Kelvin shift (3200K cool vs 8500K warm) ──────────────
    {
        QImage gray(8, 8, QImage::Format_RGBA8888);
        gray.fill(QColor(140, 140, 140, 255));

        cameraraw::CameraRawParams cool;
        cool.enabled = true;
        cool.colorTempK = 3200.0;

        cameraraw::CameraRawParams warm;
        warm.enabled = true;
        warm.colorTempK = 8500.0;

        const QRgb pxCool = cameraraw::developFrame(gray, cool).pixel(4, 4);
        const QRgb pxWarm = cameraraw::developFrame(gray, warm).pixel(4, 4);
        const bool ok = (qBlue(pxCool) > qRed(pxCool) + 10)
                     && (qRed(pxWarm) > qBlue(pxWarm) + 10);
        gate("G3", ok, QStringLiteral("WB Kelvin: cool=(%1,%2,%3) warm=(%4,%5,%6)")
                           .arg(qRed(pxCool)).arg(qGreen(pxCool)).arg(qBlue(pxCool))
                           .arg(qRed(pxWarm)).arg(qGreen(pxWarm)).arg(qBlue(pxWarm)));
    }

    // ── G4: Highlight recovery compresses bright highlights, keeps midtones ────
    {
        QImage patch(4, 2, QImage::Format_RGBA8888);
        patch.fill(QColor(245, 245, 245, 255));
        patch.setPixelColor(0, 1, QColor(110, 110, 110, 255));

        cameraraw::CameraRawParams p;
        p.enabled = true;
        p.highlightRecovery = 0.85;

        const QImage out = cameraraw::developFrame(patch, p);
        const int hiOut = qRed(out.pixel(0, 0));
        const int midOut = qRed(out.pixel(0, 1));
        const bool ok = (hiOut < 240) && (hiOut > 190) && (std::abs(midOut - 110) <= 1);
        gate("G4", ok, QStringLiteral("Highlight recovery: hi=%1 (in=245) mid=%2 (in=110)")
                           .arg(hiOut).arg(midOut));
    }

    // ── G5: 16-bit Format_RGBA64 preservation without 8-bit quantization ───────
    {
        QImage img16(4, 1, QImage::Format_RGBA64);
        QRgba64 *row = reinterpret_cast<QRgba64 *>(img16.scanLine(0));
        row[0] = QRgba64::fromRgba64(20000, 20000, 20000, 65535);
        row[1] = QRgba64::fromRgba64(20040, 20040, 20040, 65535);
        row[2] = QRgba64::fromRgba64(20080, 20080, 20080, 65535);
        row[3] = QRgba64::fromRgba64(20120, 20120, 20120, 65535);

        cameraraw::CameraRawParams p;
        p.enabled = true;
        p.exposureEv = 0.5;

        const QImage out16 = cameraraw::developFrame(img16, p);
        const QRgba64 *outRow = reinterpret_cast<const QRgba64 *>(out16.constScanLine(0));
        const bool fmtOk = (out16.format() == QImage::Format_RGBA64);
        const bool monoFine = (outRow[0].red() < outRow[1].red())
                           && (outRow[1].red() < outRow[2].red())
                           && (outRow[2].red() < outRow[3].red());
        gate("G5", fmtOk && monoFine,
             QStringLiteral("16-bit RGBA64: fmtOk=%1 reds=(%2,%3,%4,%5)")
                 .arg(fmtOk)
                 .arg(outRow[0].red()).arg(outRow[1].red())
                 .arg(outRow[2].red()).arg(outRow[3].red()));
    }

    // ── G6: Sparse .veditor JSON round-trip ────────────────────────────────────
    {
        QTemporaryDir tmp;
        const QString path = tmp.filePath(QStringLiteral("wave48_raw.veditor"));
        const QSize canvas(64, 64);

        ProjectData saveData;
        ClipInfo c0 = makeSolidRect(QColor(100, 100, 100), 1.0, canvas);
        c0.cameraRaw.enabled = true;
        c0.cameraRaw.exposureEv = 1.25;
        c0.cameraRaw.colorTempK = 6800.0;
        c0.cameraRaw.highlightRecovery = 0.6;
        c0.cameraRaw.decodeGamma = cameraraw::RawGammaSpace::LogC3;

        ClipInfo c1 = makeSolidRect(QColor(100, 100, 100), 1.0, canvas); // default
        saveData.videoTracks.append(QVector<ClipInfo>{c0, c1});

        const bool saved = ProjectFile::save(path, saveData);
        QFile f(path);
        QByteArray raw;
        if (f.open(QIODevice::ReadOnly))
            raw = f.readAll();

        ProjectData loaded;
        const bool loadOk = ProjectFile::load(path, loaded);
        const bool two = loadOk && loaded.videoTracks.size() == 1 && loaded.videoTracks[0].size() == 2;
        const bool match = two && (loaded.videoTracks[0][0].cameraRaw == c0.cameraRaw)
                        && loaded.videoTracks[0][1].cameraRaw.isDefault();
        const int keyCount = raw.count("\"cameraRaw\"");
        gate("G6", saved && match && keyCount == 1,
             QStringLiteral("CameraRaw sparse JSON: saved=%1 match=%2 keyCount=%3")
                 .arg(saved).arg(match).arg(keyCount));
    }

    // ── G7: End-to-end SSOT tlrender::renderFrameAt applies clip.cameraRaw ─────
    {
        const QSize canvas(64, 64);
        Timeline tlBase;
        tlBase.setProjectOutputConfig(canvas.width(), canvas.height(), true, 30.0);
        tlBase.videoTracks()[0]->addClip(makeSolidRect(QColor(90, 90, 90), 2.0, canvas));

        Timeline tlRaw;
        tlRaw.setProjectOutputConfig(canvas.width(), canvas.height(), true, 30.0);
        ClipInfo rawClip = makeSolidRect(QColor(90, 90, 90), 2.0, canvas);
        rawClip.cameraRaw.enabled = true;
        rawClip.cameraRaw.exposureEv = 1.5;
        rawClip.cameraRaw.colorTempK = 8000.0;
        tlRaw.videoTracks()[0]->addClip(rawClip);

        const QRgb pxBase = tlrender::renderFrameAt(&tlBase, 500'000, canvas).pixel(32, 32);
        const QRgb pxRaw  = tlrender::renderFrameAt(&tlRaw, 500'000, canvas).pixel(32, 32);
        const bool ok = (qRed(pxRaw) > qRed(pxBase) + 30) && (qRed(pxRaw) > qBlue(pxRaw) + 10);
        gate("G7", ok, QStringLiteral("SSOT renderFrameAt CameraRaw: base=(%1,%2,%3) raw=(%4,%5,%6)")
                           .arg(qRed(pxBase)).arg(qGreen(pxBase)).arg(qBlue(pxBase))
                           .arg(qRed(pxRaw)).arg(qGreen(pxRaw)).arg(qBlue(pxRaw)));
    }

    // ── G8: applyCameraRawToClip 1-step Undo + isRawExtension ──────────────────
    {
        const QSize canvas(64, 64);
        Timeline tl;
        tl.videoTracks()[0]->addClip(makeSolidRect(QColor(80, 80, 80), 2.0, canvas));
        tl.saveUndoState(QStringLiteral("Initial clip"));

        cameraraw::CameraRawParams p;
        p.enabled = true;
        p.exposureEv = -1.0;
        const bool applied = cameraraw::applyCameraRawToClip(&tl, 0, 0, p);
        const bool hasAfter = applied && (tl.videoTracks()[0]->clips().at(0).cameraRaw == p);
        tl.undo();
        const bool reverted = tl.videoTracks()[0]->clips().at(0).cameraRaw.isDefault();
        const bool extOk = cameraraw::isRawExtension(QStringLiteral("A001_C001.BRAW"))
                        && cameraraw::isRawExtension(QStringLiteral("clip.r3d"))
                        && cameraraw::isRawExtension(QStringLiteral("frame.dng"))
                        && !cameraraw::isRawExtension(QStringLiteral("video.mp4"));
        gate("G8", hasAfter && reverted && extOk,
             QStringLiteral("CameraRaw Undo+ext: hasAfter=%1 reverted=%2 extOk=%3")
                 .arg(hasAfter).arg(reverted).arg(extOk));
    }

    std::cout << "camera-raw summary: " << passed << " PASS, " << failed << " FAIL, 0 SKIP\n";
    return failed == 0 ? 0 : 1;
}
