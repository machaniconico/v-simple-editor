#include "BrushAnimation.h"

#include <QFontMetricsF>
#include <QLineF>
#include <QPainter>
#include <QPainterPathStroker>
#include <QPolygonF>

#include <algorithm>
#include <cmath>
#include <numeric>

namespace {

constexpr double kMinBrushWidth = 0.1;
constexpr double kLengthEpsilon = 1.0e-6;

double clampUnit(double value)
{
    return std::clamp(value, 0.0, 1.0);
}

double easeInOut(double value)
{
    const double t = clampUnit(value);
    return t * t * (3.0 - 2.0 * t);
}

QPointF lerpPoint(const QPointF &a, const QPointF &b, double t)
{
    return QPointF(a.x() + (b.x() - a.x()) * t,
                   a.y() + (b.y() - a.y()) * t);
}

double polygonLength(const QPolygonF &polygon)
{
    if (polygon.size() < 2) {
        return 0.0;
    }

    double length = 0.0;
    for (int i = 1; i < polygon.size(); ++i) {
        length += QLineF(polygon.at(i - 1), polygon.at(i)).length();
    }
    return length;
}

QPainterPath polygonToPath(const QPolygonF &polygon)
{
    QPainterPath path;
    if (polygon.isEmpty()) {
        return path;
    }

    path.moveTo(polygon.first());
    for (int i = 1; i < polygon.size(); ++i) {
        path.lineTo(polygon.at(i));
    }
    return path;
}

QPainterPath trimPolygon(const QPolygonF &polygon, double targetLength)
{
    QPainterPath path;
    if (polygon.size() < 2 || targetLength <= kLengthEpsilon) {
        return path;
    }

    path.moveTo(polygon.first());
    double remaining = targetLength;

    for (int i = 1; i < polygon.size(); ++i) {
        const QPointF start = polygon.at(i - 1);
        const QPointF end = polygon.at(i);
        const double segmentLength = QLineF(start, end).length();
        if (segmentLength <= kLengthEpsilon) {
            continue;
        }

        if (remaining >= segmentLength - kLengthEpsilon) {
            path.lineTo(end);
            remaining -= segmentLength;
            continue;
        }

        const double t = std::clamp(remaining / segmentLength, 0.0, 1.0);
        path.lineTo(lerpPoint(start, end, t));
        break;
    }

    return path;
}

double pathLength(const QPainterPath &path)
{
    double length = 0.0;
    const QList<QPolygonF> polygons = path.toSubpathPolygons();
    for (const QPolygonF &polygon : polygons) {
        length += polygonLength(polygon);
    }
    return length;
}

QPainterPath trimPath(const QPainterPath &path, double targetLength)
{
    QPainterPath trimmed;
    if (path.isEmpty() || targetLength <= kLengthEpsilon) {
        return trimmed;
    }

    double remaining = targetLength;
    const QList<QPolygonF> polygons = path.toSubpathPolygons();
    for (const QPolygonF &polygon : polygons) {
        const double subpathLength = polygonLength(polygon);
        if (subpathLength <= kLengthEpsilon) {
            continue;
        }

        if (remaining >= subpathLength - kLengthEpsilon) {
            trimmed.addPath(polygonToPath(polygon));
            remaining -= subpathLength;
            continue;
        }

        trimmed.addPath(trimPolygon(polygon, remaining));
        break;
    }

    return trimmed;
}

QPainterPath buildPerCharacterPath(const QVector<QPainterPath> &characterPaths,
                                   const QVector<double> &characterLengths,
                                   double progress)
{
    QPainterPath result;
    if (characterPaths.isEmpty()) {
        return result;
    }

    const double clampedProgress = clampUnit(progress);
    if (clampedProgress <= 0.0) {
        return result;
    }

    if (clampedProgress >= 1.0) {
        for (const QPainterPath &path : characterPaths) {
            result.addPath(path);
        }
        return result;
    }

    const double slotPosition = clampedProgress * static_cast<double>(characterPaths.size());
    const int activeIndex = std::min<int>(static_cast<int>(std::floor(slotPosition)),
                                          static_cast<int>(characterPaths.size()) - 1);
    const double localProgress = easeInOut(slotPosition - std::floor(slotPosition));

    for (int i = 0; i < activeIndex; ++i) {
        result.addPath(characterPaths.at(i));
    }

    if (activeIndex >= 0 && activeIndex < characterPaths.size()) {
        const double targetLength = characterLengths.value(activeIndex) * localProgress;
        result.addPath(trimPath(characterPaths.at(activeIndex), targetLength));
    }

    return result;
}

QPainterPath buildPerStrokePath(const QPainterPath &fullPath,
                                double totalLength,
                                double progress)
{
    if (fullPath.isEmpty() || totalLength <= kLengthEpsilon) {
        return QPainterPath();
    }

    const double clampedProgress = clampUnit(progress);
    if (clampedProgress <= 0.0) {
        return QPainterPath();
    }
    if (clampedProgress >= 1.0) {
        return fullPath;
    }
    return trimPath(fullPath, totalLength * clampedProgress);
}

QString modeToString(BrushAnimationMode mode)
{
    return mode == PerCharacter
        ? QStringLiteral("PerCharacter")
        : QStringLiteral("PerStroke");
}

BrushAnimationMode modeFromString(const QString &mode)
{
    if (mode == QLatin1String("PerCharacter")) {
        return PerCharacter;
    }
    return PerStroke;
}

} // namespace

BrushAnimation::BrushAnimation(QObject *parent)
    : QObject(parent)
{
}

void BrushAnimation::setText(const QString &text, const QFont &font, const QPointF &basePosition)
{
    m_text = text;
    m_font = font;
    m_basePosition = basePosition;
    rebuildGeometry();
}

void BrushAnimation::setBrushWidth(double width)
{
    const double next = std::max(width, kMinBrushWidth);
    if (std::abs(next - m_brushWidth) > 1e-9) {
        m_brushWidth = next;
        clearRenderCache();
    }
}

void BrushAnimation::setMode(BrushAnimationMode mode)
{
    if (m_mode != mode) {
        m_mode = mode;
        clearRenderCache();
    }
}

void BrushAnimation::clearRenderCache() const
{
    QMutexLocker lock(&m_cacheMutex);
    m_renderCache.clear();
}

void BrushAnimation::setProgress(double progress)
{
    m_progress = clampUnit(progress);
}

double BrushAnimation::totalLength() const
{
    return m_totalLength;
}

QImage BrushAnimation::renderFrameUncached(QSize canvasSize, double clampedProgress) const
{
    QImage image(canvasSize, QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);

    if (!canvasSize.isValid() || m_totalLength <= kLengthEpsilon || m_text.isEmpty()) {
        return image;
    }

    if (clampedProgress <= 0.0) {
        return image;
    }

    QPainterPath sourcePath;
    if (m_mode == PerCharacter) {
        sourcePath = buildPerCharacterPath(m_characterPaths, m_characterLengths, clampedProgress);
    } else {
        sourcePath = buildPerStrokePath(m_fullPath, m_totalLength, clampedProgress);
    }

    if (sourcePath.isEmpty()) {
        return image;
    }

    QPainterPathStroker stroker;
    stroker.setWidth(std::max(m_brushWidth, kMinBrushWidth));
    stroker.setCapStyle(Qt::RoundCap);
    stroker.setJoinStyle(Qt::RoundJoin);
    stroker.setMiterLimit(4.0);

    const QPainterPath stroked = stroker.createStroke(sourcePath);
    if (stroked.isEmpty()) {
        return image;
    }

    QPainter painter(&image);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setPen(Qt::NoPen);
    painter.setBrush(Qt::white);
    painter.drawPath(stroked);
    return image;
}

QImage BrushAnimation::renderFrame(QSize canvasSize, double progress) const
{
    const double clampedProgress = clampUnit(progress);
    if (!canvasSize.isValid() || m_totalLength <= kLengthEpsilon || m_text.isEmpty()
        || clampedProgress <= 0.0) {
        return renderFrameUncached(canvasSize, clampedProgress);
    }

    constexpr int kMaxCachedBrushFrames = 16;
    const int qProg = qRound(clampedProgress * 10000.0);
    {
        QMutexLocker lock(&m_cacheMutex);
        for (auto it = m_renderCache.end(); it != m_renderCache.begin(); ) {
            --it;
            if (it->canvasSize == canvasSize && it->quantizedProgress == qProg) {
                QImage hit = it->image;
                auto nextIt = std::next(it);
                if (nextIt != m_renderCache.end())
                    m_renderCache.splice(m_renderCache.end(), m_renderCache, it);
                m_cacheHits.fetch_add(1, std::memory_order_relaxed);
                return hit;
            }
        }
    }

    m_cacheMisses.fetch_add(1, std::memory_order_relaxed);
    QImage rendered = renderFrameUncached(canvasSize, clampedProgress);
    {
        QMutexLocker lock(&m_cacheMutex);
        if (static_cast<int>(m_renderCache.size()) >= kMaxCachedBrushFrames)
            m_renderCache.pop_front();
        m_renderCache.push_back({canvasSize, qProg, rendered});
    }
    return rendered;
}

QImage BrushAnimation::renderFrameFast(QSize canvasSize, double progress, int downsampleDivisor) const
{
    const int div = qBound(1, downsampleDivisor, 4);
    if (div == 1 || !canvasSize.isValid())
        return renderFrame(canvasSize, progress);

    const QSize smallSize(qMax(1, canvasSize.width() / div), qMax(1, canvasSize.height() / div));
    QImage small(smallSize, QImage::Format_ARGB32_Premultiplied);
    small.fill(Qt::transparent);

    const double clampedProgress = clampUnit(progress);
    if (m_totalLength <= kLengthEpsilon || m_text.isEmpty() || clampedProgress <= 0.0)
        return QImage(canvasSize, QImage::Format_ARGB32_Premultiplied);

    QPainterPath sourcePath = (m_mode == PerCharacter)
        ? buildPerCharacterPath(m_characterPaths, m_characterLengths, clampedProgress)
        : buildPerStrokePath(m_fullPath, m_totalLength, clampedProgress);
    if (sourcePath.isEmpty())
        return small.scaled(canvasSize, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);

    QPainterPathStroker stroker;
    stroker.setWidth(std::max(m_brushWidth, kMinBrushWidth));
    stroker.setCapStyle(Qt::RoundCap);
    stroker.setJoinStyle(Qt::RoundJoin);
    stroker.setMiterLimit(4.0);
    const QPainterPath stroked = stroker.createStroke(sourcePath);
    if (!stroked.isEmpty()) {
        QPainter p(&small);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.scale(1.0 / div, 1.0 / div);
        p.setPen(Qt::NoPen);
        p.setBrush(Qt::white);
        p.drawPath(stroked);
    }
    return small.scaled(canvasSize, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
}

QJsonObject BrushAnimation::toJson() const
{
    QJsonObject obj;
    obj[QStringLiteral("text")] = m_text;
    obj[QStringLiteral("fontFamily")] = m_font.family();
    obj[QStringLiteral("fontSize")] = m_font.pointSize();
    obj[QStringLiteral("fontPointSizeF")] = m_font.pointSizeF();
    obj[QStringLiteral("fontWeight")] = m_font.weight();
    obj[QStringLiteral("fontItalic")] = m_font.italic();
    obj[QStringLiteral("fontUnderline")] = m_font.underline();
    obj[QStringLiteral("basePositionX")] = m_basePosition.x();
    obj[QStringLiteral("basePositionY")] = m_basePosition.y();
    obj[QStringLiteral("brushWidth")] = m_brushWidth;
    obj[QStringLiteral("mode")] = modeToString(m_mode);
    obj[QStringLiteral("progress")] = m_progress;
    return obj;
}

void BrushAnimation::fromJson(const QJsonObject &obj)
{
    QFont font(obj.value(QStringLiteral("fontFamily")).toString(QStringLiteral("Arial")));

    const double pointSizeF = obj.value(QStringLiteral("fontPointSizeF")).toDouble(-1.0);
    const int pointSize = obj.value(QStringLiteral("fontSize")).toInt(32);
    if (pointSizeF > 0.0) {
        font.setPointSizeF(pointSizeF);
    } else if (pointSize > 0) {
        font.setPointSize(pointSize);
    }

    font.setWeight(static_cast<QFont::Weight>(
        obj.value(QStringLiteral("fontWeight")).toInt(font.weight())));
    font.setItalic(obj.value(QStringLiteral("fontItalic")).toBool(font.italic()));
    font.setUnderline(obj.value(QStringLiteral("fontUnderline")).toBool(font.underline()));

    setBrushWidth(obj.value(QStringLiteral("brushWidth")).toDouble(m_brushWidth));
    setMode(modeFromString(obj.value(QStringLiteral("mode")).toString()));
    setProgress(obj.value(QStringLiteral("progress")).toDouble(0.0));

    const QPointF position(
        obj.value(QStringLiteral("basePositionX")).toDouble(0.0),
        obj.value(QStringLiteral("basePositionY")).toDouble(0.0));

    setText(obj.value(QStringLiteral("text")).toString(), font, position);
}

void BrushAnimation::rebuildGeometry()
{
    clearRenderCache();
    m_fullPath = QPainterPath();
    m_characterPaths.clear();
    m_characterLengths.clear();
    m_totalLength = 0.0;

    if (m_text.isEmpty()) {
        return;
    }

    m_fullPath.addText(m_basePosition, m_font, m_text);
    const double fullPathLength = pathLength(m_fullPath);

    QFontMetricsF metrics(m_font);
    for (int i = 0; i < m_text.size(); ++i) {
        const double xOffset = metrics.horizontalAdvance(m_text.left(i));
        QPainterPath charPath;
        charPath.addText(QPointF(m_basePosition.x() + xOffset, m_basePosition.y()),
                         m_font,
                         m_text.mid(i, 1));

        const double charLength = pathLength(charPath);
        if (charLength <= kLengthEpsilon) {
            continue;
        }

        m_characterPaths.append(charPath);
        m_characterLengths.append(charLength);
    }

    m_totalLength = fullPathLength;
    if (m_totalLength <= kLengthEpsilon) {
        m_totalLength = std::accumulate(m_characterLengths.begin(),
                                        m_characterLengths.end(),
                                        0.0);
    }
}
