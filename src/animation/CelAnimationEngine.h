#pragma once

#include <QColor>
#include <QImage>
#include <QJsonObject>
#include <QPointF>
#include <QString>
#include <QStringList>
#include <QVector>

namespace celanim {

// Resource limits shared by the GUI, JSON loader and the MCP render tool.
inline constexpr int kMinCanvasDimension = 32;
inline constexpr int kMaxCanvasDimension = 8192;
inline constexpr int kMaxFrameCount = 10000;
inline constexpr double kMinFps = 1.0;
inline constexpr double kMaxFps = 120.0;

// Strips directory components / reserved characters from a file-name prefix so it
// can never escape the export folder (e.g. "../x" -> "x"). Empty -> "cel_".
QString sanitizeFilePrefix(const QString &prefix);

struct CelStroke {
    QVector<QPointF> points;
    QVector<double> pressures; // 0.1 .. 1.0 per point (optional, defaults to 1.0)
    QColor color = Qt::black;
    double width = 4.0;
    bool isEraser = false;
};

struct CelFrame {
    QVector<CelStroke> strokes;
};

// Frame-by-frame 2D cel animation document with onion-skin compositing,
// pressure-weighted strokes, transparent eraser, JSON persistence & PNG sequence export.
class CelAnimationDocument
{
public:
    CelAnimationDocument(int w = 1280, int h = 720, double frameRate = 12.0);

    int width = 1280;
    int height = 720;
    double fps = 12.0;
    QVector<CelFrame> frames;

    int frameCount() const { return frames.size(); }
    bool canAddFrame() const { return frames.size() < kMaxFrameCount; }
    // Both return the new frame index, or -1 when kMaxFrameCount is reached.
    int addFrame(int insertAfter = -1);
    int duplicateFrame(int frameIndex);
    bool deleteFrame(int frameIndex);

    void addStroke(int frameIndex, const CelStroke &stroke);
    bool undoLastStroke(int frameIndex);

    QImage renderFrame(int frameIndex, bool transparentBg = true) const;

    // Composites previous frames tinted red and next frames tinted blue underneath frameIndex.
    QImage renderFrameWithOnionSkin(int frameIndex,
                                    int prevCount = 2,
                                    int nextCount = 1,
                                    double baseOpacity = 0.35,
                                    bool whitePaperBg = true) const;

    // Writes <prefix>0001.png ... into outputDir. The prefix is passed through
    // sanitizeFilePrefix(). Returns the written paths (empty on failure).
    QStringList exportPngSequence(const QString &outputDir,
                                  const QString &prefix = QStringLiteral("cel_"),
                                  QString *errorOut = nullptr) const;

    QJsonObject toJson() const;
    // Untrusted input: dimensions / fps are clamped, frames are capped at
    // kMaxFrameCount and non-finite points / widths are dropped.
    static CelAnimationDocument fromJson(const QJsonObject &obj);
};

} // namespace celanim
