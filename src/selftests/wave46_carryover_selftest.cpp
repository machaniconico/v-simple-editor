#include "SelftestRegistry.h"
#include "../BrushAnimation.h"
#include "../Camera3D.h"
#include "../ClipGeometry.h"
#include "../ShapeLayer.h"
#include "../Timeline.h"
#include "../TimelineFrameRenderer.h"
#include "../TrackMatteKey.h"

#include <QColor>
#include <QElapsedTimer>
#include <QFont>
#include <QImage>
#include <QPointF>
#include <QVector3D>

#include <cmath>
#include <iostream>

namespace {

QPointF centroidOfRedPixels(const QImage &img)
{
    double sumX = 0.0, sumY = 0.0;
    int count = 0;
    for (int y = 0; y < img.height(); ++y) {
        for (int x = 0; x < img.width(); ++x) {
            const QRgb px = img.pixel(x, y);
            if (qRed(px) > 180 && qGreen(px) < 80 && qBlue(px) < 80) {
                sumX += x;
                sumY += y;
                ++count;
            }
        }
    }
    if (count == 0)
        return QPointF(-1.0, -1.0);
    return QPointF(sumX / count, sumY / count);
}

ClipInfo makeSolidShape(const QColor &color, double duration, QSize canvas,
                        double scale = 1.0, double opacity = 1.0)
{
    ClipInfo c;
    c.inPoint = 0.0;
    c.outPoint = duration;
    c.duration = duration;
    c.speed = 1.0;
    c.videoScale = scale;
    c.opacity = opacity;
    Shape sh;
    sh.type = ShapeType::Rectangle;
    sh.position = QPointF(canvas.width() * 0.5, canvas.height() * 0.5);
    sh.properties.size = QSizeF(canvas.width(), canvas.height());
    sh.fill.enabled = true;
    sh.fill.color = color;
    sh.stroke.enabled = false;
    c.shapes.append(sh);
    return c;
}

} // namespace

int runWave46CarryoverSelftest()
{
    int passed = 0;
    int failed = 0;
    auto gate = [&](const char *id, bool ok, const QString &detail) {
        if (ok) {
            ++passed;
            std::cout << "[PASS] " << id << ": " << detail.toStdString() << "\n";
        } else {
            ++failed;
            std::cout << "[FAIL] " << id << ": " << detail.toStdString() << "\n";
        }
    };

    // ── G1: CHILD-3D-FOLLOW — child follows 3D null projected position under Camera3D ──
    {
        const QSize canvas(160, 90);
        Timeline tl;
        tl.setProjectOutputConfig(canvas.width(), canvas.height(), true, 30.0);

        Camera3DState cam;
        cam.trueProjection = true;
        cam.position = QVector3D(20.0f, -10.0f, 0.0f);
        cam.target = QVector3D(20.0f, -10.0f, -100.0f);
        tl.setProjectCamera(cam);

        // V1: transparent base (V1-wins stacking: keep V1 transparent so V3 child is visible)
        tl.videoTracks()[0]->addClip(makeSolidShape(QColor(10, 20, 60), 2.0, canvas, 1.0, 0.0));
        // V2: 3D Null object at world (30, 15, 0)
        tl.addVideoTrack();
        ClipInfo null3d;
        null3d.filePath = clipgeom::nullObjectFilePath();
        null3d.inPoint = 0.0;
        null3d.outPoint = 2.0;
        null3d.duration = 2.0;
        null3d.is3DLayer = true;
        null3d.layer3D.worldX = 30.0;
        null3d.layer3D.worldY = 15.0;
        null3d.layer3D.positionZ = 0.0;
        tl.videoTracks()[1]->addClip(null3d);

        // V3: small red square child parented to V2's 3D null
        tl.addVideoTrack();
        ClipInfo child = makeSolidShape(QColor(240, 20, 20), 2.0, canvas, 0.25, 1.0);
        tl.videoTracks()[2]->addClip(child);

        QHash<QString, QString> parents;
        parents.insert(trackMatteClipKey(2, 0), trackMatteClipKey(1, 0));
        tl.setClipParentEntries(parents);

        const QImage img = tlrender::renderFrameAt(&tl, 500'000, canvas);
        const QPointF gotCenter = centroidOfRedPixels(img);
        const auto expectedProj = camera3d::projectWorldPoint(
            QVector3D(30.0f, 15.0f, 0.0f), cam, canvas);
        const bool ok = !img.isNull()
            && expectedProj.has_value()
            && gotCenter.x() >= 0.0
            && std::abs(gotCenter.x() - expectedProj->x()) <= 3.0
            && std::abs(gotCenter.y() - expectedProj->y()) <= 3.0;
        gate("G1", ok,
             QStringLiteral("CHILD-3D-FOLLOW: got=(%1,%2) expected=(%3,%4)")
                 .arg(gotCenter.x(), 0, 'f', 1).arg(gotCenter.y(), 0, 'f', 1)
                 .arg(expectedProj ? expectedProj->x() : -1.0, 0, 'f', 1)
                 .arg(expectedProj ? expectedProj->y() : -1.0, 0, 'f', 1));
    }

    // ── G2: 2D parent unchanged (strict no-op when !is3DLayer) ──────────────
    {
        const QSize canvas(160, 90);
        Timeline tl;
        tl.setProjectOutputConfig(canvas.width(), canvas.height(), true, 30.0);

        tl.videoTracks()[0]->addClip(makeSolidShape(QColor(10, 20, 60), 2.0, canvas, 1.0, 0.0));
        tl.addVideoTrack();
        ClipInfo null2d;
        null2d.filePath = clipgeom::nullObjectFilePath();
        null2d.duration = 2.0;
        null2d.outPoint = 2.0;
        null2d.is3DLayer = false;
        null2d.videoDx = 0.2;
        null2d.videoDy = -0.1;
        tl.videoTracks()[1]->addClip(null2d);

        tl.addVideoTrack();
        tl.videoTracks()[2]->addClip(makeSolidShape(QColor(240, 20, 20), 2.0, canvas, 0.25, 1.0));

        QHash<QString, QString> parents;
        parents.insert(trackMatteClipKey(2, 0), trackMatteClipKey(1, 0));
        tl.setClipParentEntries(parents);

        const QImage img = tlrender::renderFrameAt(&tl, 500'000, canvas);
        const QPointF gotCenter = centroidOfRedPixels(img);
        const double expX = canvas.width() * (0.5 + 0.2);
        const double expY = canvas.height() * (0.5 - 0.1);
        const bool ok = !img.isNull()
            && std::abs(gotCenter.x() - expX) <= 3.0
            && std::abs(gotCenter.y() - expY) <= 3.0;
        gate("G2", ok,
             QStringLiteral("2D parent preserved: got=(%1,%2) exp=(%3,%4)")
                 .arg(gotCenter.x(), 0, 'f', 1).arg(gotCenter.y(), 0, 'f', 1)
                 .arg(expX, 0, 'f', 1).arg(expY, 0, 'f', 1));
    }

    // ── G3: BrushAnimation LRU cache hit & bit-exactness ────────────────────
    {
        BrushAnimation anim;
        QFont font(QStringLiteral("Sans"), 36);
        anim.setText(QStringLiteral("WAVE46"), font, QPointF(20.0, 80.0));
        anim.setBrushWidth(6.0);
        const QSize sz(320, 180);

        const QImage first = anim.renderFrame(sz, 0.75);
        const QImage second = anim.renderFrame(sz, 0.75);
        const bool ok = !first.isNull()
            && (first == second)
            && (anim.cacheMisses() == 1)
            && (anim.cacheHits() == 1);
        gate("G3", ok,
             QStringLiteral("BrushAnimation cache: identical=%1 misses=%2 hits=%3")
                 .arg(first == second).arg(anim.cacheMisses()).arg(anim.cacheHits()));
    }

    // ── G4: BrushAnimation cache invalidation on brushWidth / mode / text change ──
    {
        BrushAnimation anim;
        QFont font(QStringLiteral("Sans"), 36);
        anim.setText(QStringLiteral("TEST"), font, QPointF(20.0, 80.0));
        const QSize sz(240, 120);
        const QImage thin = anim.renderFrame(sz, 0.8);
        anim.setBrushWidth(18.0);
        const QImage thick = anim.renderFrame(sz, 0.8);
        const bool ok = (thin != thick) && (anim.cacheMisses() == 2);
        gate("G4", ok,
             QStringLiteral("Brush cache invalidation: changed=%1 misses=%2")
                 .arg(thin != thick).arg(anim.cacheMisses()));
    }

    // ── G5: BrushAnimation cached repeat speedup & renderFrameFast coverage ─
    {
        BrushAnimation anim;
        QFont font(QStringLiteral("Sans"), 48);
        anim.setText(QStringLiteral("BRUSH"), font, QPointF(20.0, 120.0));
        anim.setBrushWidth(8.0);
        const QSize sz(640, 360);

        // Cold render
        QElapsedTimer coldTimer;
        coldTimer.start();
        const QImage cold = anim.renderFrame(sz, 0.85);
        const qint64 coldUs = std::max<qint64>(1, coldTimer.nsecsElapsed() / 1000);

        // Cached repeat
        QElapsedTimer hotTimer;
        hotTimer.start();
        const QImage hot = anim.renderFrame(sz, 0.85);
        const qint64 hotUs = std::max<qint64>(1, hotTimer.nsecsElapsed() / 1000);

        // Fast downsampled playback render
        const QImage fast = anim.renderFrameFast(sz, 0.85, 2);
        int fastNonZero = 0;
        for (int y = 0; y < fast.height(); y += 4) {
            for (int x = 0; x < fast.width(); x += 4) {
                if (qAlpha(fast.pixel(x, y)) > 0)
                    ++fastNonZero;
            }
        }
        const bool ok = (cold == hot) && (hotUs <= coldUs) && (fast.size() == sz) && (fastNonZero > 0);
        gate("G5", ok,
             QStringLiteral("Brush speed: cold=%1us hot=%2us fastNonZero=%3")
                 .arg(coldUs).arg(hotUs).arg(fastNonZero));
    }

    // ── G6: CHILD-3D-FOLLOW with Z-depth camera shift ───────────────────────
    {
        const QSize canvas(160, 90);
        Timeline tl;
        tl.setProjectOutputConfig(canvas.width(), canvas.height(), true, 30.0);

        Camera3DState cam;
        cam.trueProjection = true;
        cam.position = QVector3D(-15.0f, 12.0f, 40.0f);
        cam.target = QVector3D(-15.0f, 12.0f, -100.0f);
        tl.setProjectCamera(cam);

        tl.videoTracks()[0]->addClip(makeSolidShape(QColor(10, 20, 60), 2.0, canvas, 1.0, 0.0));
        tl.addVideoTrack();
        ClipInfo null3d;
        null3d.filePath = clipgeom::nullObjectFilePath();
        null3d.duration = 2.0;
        null3d.outPoint = 2.0;
        null3d.is3DLayer = true;
        null3d.layer3D.worldX = -25.0;
        null3d.layer3D.worldY = 20.0;
        null3d.layer3D.positionZ = -50.0;
        tl.videoTracks()[1]->addClip(null3d);

        tl.addVideoTrack();
        tl.videoTracks()[2]->addClip(makeSolidShape(QColor(240, 20, 20), 2.0, canvas, 0.25, 1.0));

        QHash<QString, QString> parents;
        parents.insert(trackMatteClipKey(2, 0), trackMatteClipKey(1, 0));
        tl.setClipParentEntries(parents);

        const QImage img = tlrender::renderFrameAt(&tl, 500'000, canvas);
        const QPointF gotCenter = centroidOfRedPixels(img);
        const auto expectedProj = camera3d::projectWorldPoint(
            QVector3D(-25.0f, 20.0f, -50.0f), cam, canvas);
        const bool ok = !img.isNull()
            && expectedProj.has_value()
            && gotCenter.x() >= 0.0
            && std::abs(gotCenter.x() - expectedProj->x()) <= 3.0
            && std::abs(gotCenter.y() - expectedProj->y()) <= 3.0;
        gate("G6", ok,
             QStringLiteral("CHILD-3D-FOLLOW Z-depth: got=(%1,%2) exp=(%3,%4)")
                 .arg(gotCenter.x(), 0, 'f', 1).arg(gotCenter.y(), 0, 'f', 1)
                 .arg(expectedProj ? expectedProj->x() : -1.0, 0, 'f', 1)
                 .arg(expectedProj ? expectedProj->y() : -1.0, 0, 'f', 1));
    }

    std::cout << "wave46-carryover summary: " << passed << " PASS, " << failed << " FAIL, 0 SKIP\n";
    return failed == 0 ? 0 : 1;
}
