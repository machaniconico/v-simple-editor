#pragma once

#include <QObject>

#include <QFont>
#include <QImage>
#include <QJsonObject>
#include <QMutex>
#include <QPainterPath>
#include <QPointF>
#include <QSize>
#include <QString>
#include <QVector>

#include <atomic>
#include <list>

enum BrushAnimationMode {
    PerCharacter,
    PerStroke
};

class BrushAnimation : public QObject
{
    Q_OBJECT

public:
    explicit BrushAnimation(QObject *parent = nullptr);

    void setText(const QString &text, const QFont &font, const QPointF &basePosition);
    void setBrushWidth(double width);
    void setMode(BrushAnimationMode mode);
    void setProgress(double progress);

    const QString &text() const { return m_text; }
    const QFont &font() const { return m_font; }
    const QPointF &basePosition() const { return m_basePosition; }
    double brushWidth() const { return m_brushWidth; }
    BrushAnimationMode mode() const { return m_mode; }
    double progress() const { return m_progress; }

    double totalLength() const;
    QImage renderFrame(QSize canvasSize, double progress) const;
    // Wave 46 (BRUSH-DURING-PLAYBACK): downsampled fast render for live playback
    // (downsampleDivisor=1 matches renderFrame; >=2 scales canvas & brush width).
    QImage renderFrameFast(QSize canvasSize, double progress, int downsampleDivisor = 2) const;

    quint64 cacheHits() const { return m_cacheHits.load(std::memory_order_relaxed); }
    quint64 cacheMisses() const { return m_cacheMisses.load(std::memory_order_relaxed); }
    void clearRenderCache() const;

    QJsonObject toJson() const;
    void fromJson(const QJsonObject &obj);

private:
    struct RenderCacheEntry {
        QSize canvasSize;
        int quantizedProgress = 0; // 0..10000
        QImage image;
    };

    void rebuildGeometry();
    QImage renderFrameUncached(QSize canvasSize, double clampedProgress) const;

    QString m_text;
    QFont m_font;
    QPointF m_basePosition;
    double m_brushWidth = 8.0;
    BrushAnimationMode m_mode = PerStroke;
    double m_progress = 0.0;

    QPainterPath m_fullPath;
    QVector<QPainterPath> m_characterPaths;
    QVector<double> m_characterLengths;
    double m_totalLength = 0.0;

    mutable QMutex m_cacheMutex;
    mutable std::list<RenderCacheEntry> m_renderCache;
    mutable std::atomic<quint64> m_cacheHits{0};
    mutable std::atomic<quint64> m_cacheMisses{0};
};
