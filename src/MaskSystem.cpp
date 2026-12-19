#include "MaskSystem.h"
#include "VideoEffect.h"    // videoeffect::parallelRows

#include <QPainter>
#include <QPainterPath>
#include <QPolygonF>
#include <algorithm>
#include <atomic>
#include <cfenv>
#include <cmath>
#include <cstdint>
#include <limits>
#include <new>

// ============================================================
//  Row-parallel helpers (file-local)
// ============================================================

namespace {

// Gives the current thread the given rounding mode for one scope and puts its
// own back afterwards. A negative mode leaves the thread untouched.
class ScopedRoundingMode
{
public:
    explicit ScopedRoundingMode(int mode)
    {
        if (mode < 0)
            return;
        const int current = std::fegetround();
        if (current != mode) {
            m_previous = current;
            std::fesetround(mode);
        }
    }
    ~ScopedRoundingMode()
    {
        if (m_previous >= 0)
            std::fesetround(m_previous);
    }
    ScopedRoundingMode(const ScopedRoundingMode &) = delete;
    ScopedRoundingMode &operator=(const ScopedRoundingMode &) = delete;

private:
    int m_previous = -1;
};

// Runs fn(start, end) over [0, count). Pool workers do not take over the
// caller's rounding mode, so for floating-point work each chunk adopts it. If
// it cannot be read, such work stays on the calling thread.
template <typename Fn>
void runRowsSafe(int count, int grain, bool usesFloat, const Fn &fn)
{
    if (count <= 0)
        return;
    const int callerRound = usesFloat ? std::fegetround() : -1;
    if (usesFloat && callerRound < 0) {
        fn(0, count);
        return;
    }

    // parallelRows hands out contiguous chunks in order and, if handing one out
    // fails, waits for those already started before rethrowing. So everything
    // below doneEnd has run; only the remainder may be run again, because
    // several of the passes work in place and must not be applied twice.
    std::atomic<int> doneEnd{0};
    try {
        videoeffect::parallelRows(count, grain, [&fn, &doneEnd, callerRound](int start, int end) {
            const ScopedRoundingMode rounding(callerRound);
            fn(start, end);
            int seen = doneEnd.load();
            while (seen < end && !doneEnd.compare_exchange_weak(seen, end)) {
            }
        });
    } catch (const std::bad_alloc &) {
        const int done = doneEnd.load();
        if (done < count)
            fn(done, count);
    }
}

// In-place per-byte pass over a Grayscale8 image.
template <typename Op>
void mapMaskBytes(QImage &img, bool usesFloat, Op op)
{
    const int w = img.width();
    const int h = img.height();
    if (w <= 0 || h <= 0)
        return;
    uchar *bits = img.bits();
    if (!bits)
        return;
    const qsizetype stride = img.bytesPerLine();

    runRowsSafe(h, 16, usesFloat, [=](int yStart, int yEnd) {
        for (int y = yStart; y < yEnd; ++y) {
            uchar *row = bits + static_cast<qsizetype>(y) * stride;
            for (int x = 0; x < w; ++x)
                row[x] = op(row[x]);
        }
    });
}

// One horizontal + vertical box pass on a Grayscale8 image. tmp must be a
// Grayscale8 image of the same size; its contents are overwritten.
void boxBlurWithTmp(QImage &img, QImage &tmp, int radius)
{
    const int w = img.width();
    const int h = img.height();
    if (img.isNull() || tmp.isNull() || w <= 0 || h <= 0 || radius <= 0)
        return;

    // Beyond the image size the window already covers everything, so clamping
    // changes no sum or count.
    const int r = std::min(radius, std::max(w, h));

    uchar *imgBits = img.bits();
    uchar *tmpBits = tmp.bits();
    if (!imgBits || !tmpBits)
        return;
    const qsizetype imgStride = img.bytesPerLine();
    const qsizetype tmpStride = tmp.bytesPerLine();

    // Horizontal pass
    runRowsSafe(h, 16, false, [=](int yStart, int yEnd) {
        for (int y = yStart; y < yEnd; ++y) {
            const uchar *srcRow = imgBits + static_cast<qsizetype>(y) * imgStride;
            uchar *dstRow = tmpBits + static_cast<qsizetype>(y) * tmpStride;

            // Running sum for the first pixel
            std::int64_t sum = 0;
            std::int64_t count = 0;
            for (int kx = 0; kx <= r && kx < w; ++kx) {
                sum += srcRow[kx];
                ++count;
            }
            dstRow[0] = static_cast<uchar>(sum / count);

            // Slide the window across the row
            for (int x = 1; x < w; ++x) {
                const std::int64_t addIdx = static_cast<std::int64_t>(x) + r;
                const std::int64_t remIdx = static_cast<std::int64_t>(x) - r - 1;
                if (addIdx < w) { sum += srcRow[addIdx]; ++count; }
                if (remIdx >= 0) { sum -= srcRow[remIdx]; --count; }
                dstRow[x] = static_cast<uchar>(count > 0 ? sum / count : 0);
            }
        }
    });

    // Vertical pass, a block of adjacent columns at a time so that memory is
    // walked row by row. The window size depends only on y, so one count
    // serves the whole block.
    runRowsSafe(w, 32, false, [=](int xStart, int xEnd) {
        constexpr int kBlock = 16;
        for (int x0 = xStart; x0 < xEnd; x0 += kBlock) {
            const int n = std::min(kBlock, xEnd - x0);
            std::int64_t sum[kBlock] = {};
            std::int64_t count = 0;
            for (int ky = 0; ky <= r && ky < h; ++ky) {
                const uchar *row = tmpBits + static_cast<qsizetype>(ky) * tmpStride + x0;
                for (int i = 0; i < n; ++i)
                    sum[i] += row[i];
                ++count;
            }
            for (int i = 0; i < n; ++i)
                imgBits[x0 + i] = static_cast<uchar>(sum[i] / count);

            for (int y = 1; y < h; ++y) {
                const std::int64_t addIdx = static_cast<std::int64_t>(y) + r;
                const std::int64_t remIdx = static_cast<std::int64_t>(y) - r - 1;
                if (addIdx < h) {
                    const uchar *row = tmpBits + static_cast<qsizetype>(addIdx) * tmpStride + x0;
                    for (int i = 0; i < n; ++i)
                        sum[i] += row[i];
                    ++count;
                }
                if (remIdx >= 0) {
                    const uchar *row = tmpBits + static_cast<qsizetype>(remIdx) * tmpStride + x0;
                    for (int i = 0; i < n; ++i)
                        sum[i] -= row[i];
                    --count;
                }
                uchar *dst = imgBits + static_cast<qsizetype>(y) * imgStride + x0;
                for (int i = 0; i < n; ++i)
                    dst[i] = static_cast<uchar>(count > 0 ? sum[i] / count : 0);
            }
        }
    });
}

// Scales every channel of a premultiplied pixel by value / 255.
inline QRgb scalePremultiplied(QRgb pixel, int value)
{
    const int a = qAlpha(pixel) * value / 255;
    const int r = qRed(pixel)   * value / 255;
    const int g = qGreen(pixel) * value / 255;
    const int b = qBlue(pixel)  * value / 255;
    return qRgba(r, g, b, a);
}

} // namespace

// ============================================================
//  Enum <-> String helpers (file-local)
// ============================================================

static QString maskShapeToString(MaskShape s)
{
    switch (s) {
    case MaskShape::Rectangle: return QStringLiteral("rectangle");
    case MaskShape::Ellipse:   return QStringLiteral("ellipse");
    case MaskShape::Polygon:   return QStringLiteral("polygon");
    case MaskShape::Path:      return QStringLiteral("path");
    }
    return QStringLiteral("rectangle");
}

static MaskShape maskShapeFromString(const QString &s)
{
    if (s == QLatin1String("ellipse"))  return MaskShape::Ellipse;
    if (s == QLatin1String("polygon"))  return MaskShape::Polygon;
    if (s == QLatin1String("path"))     return MaskShape::Path;
    return MaskShape::Rectangle;
}

static QString maskModeToString(MaskMode m)
{
    switch (m) {
    case MaskMode::Add:        return QStringLiteral("add");
    case MaskMode::Subtract:   return QStringLiteral("subtract");
    case MaskMode::Intersect:  return QStringLiteral("intersect");
    case MaskMode::Difference: return QStringLiteral("difference");
    }
    return QStringLiteral("add");
}

static MaskMode maskModeFromString(const QString &s)
{
    if (s == QLatin1String("subtract"))   return MaskMode::Subtract;
    if (s == QLatin1String("intersect"))  return MaskMode::Intersect;
    if (s == QLatin1String("difference")) return MaskMode::Difference;
    return MaskMode::Add;
}

static QString featherDirToString(FeatherDirection d)
{
    switch (d) {
    case FeatherDirection::Both:    return QStringLiteral("both");
    case FeatherDirection::InOnly:  return QStringLiteral("in");
    case FeatherDirection::OutOnly: return QStringLiteral("out");
    }
    return QStringLiteral("both");
}

static FeatherDirection featherDirFromString(const QString &s)
{
    if (s == QLatin1String("in"))  return FeatherDirection::InOnly;
    if (s == QLatin1String("out")) return FeatherDirection::OutOnly;
    return FeatherDirection::Both;
}

static QString trackMatteTypeToString(TrackMatteType t)
{
    switch (t) {
    case TrackMatteType::None:               return QStringLiteral("none");
    case TrackMatteType::AlphaMatte:         return QStringLiteral("alpha");
    case TrackMatteType::AlphaInvertedMatte: return QStringLiteral("alpha_inverted");
    case TrackMatteType::LumaMatte:          return QStringLiteral("luma");
    case TrackMatteType::LumaInvertedMatte:  return QStringLiteral("luma_inverted");
    }
    return QStringLiteral("none");
}

static TrackMatteType trackMatteTypeFromString(const QString &s)
{
    if (s == QLatin1String("alpha"))          return TrackMatteType::AlphaMatte;
    if (s == QLatin1String("alpha_inverted")) return TrackMatteType::AlphaInvertedMatte;
    if (s == QLatin1String("luma"))           return TrackMatteType::LumaMatte;
    if (s == QLatin1String("luma_inverted"))  return TrackMatteType::LumaInvertedMatte;
    return TrackMatteType::None;
}

// ============================================================
//  Mask serialisation
// ============================================================

QJsonObject Mask::toJson() const
{
    QJsonObject obj;
    obj["shape"]    = maskShapeToString(shape);
    obj["mode"]     = maskModeToString(mode);
    obj["inverted"] = inverted;
    obj["opacity"]  = opacity;
    obj["expansion"] = expansion;
    obj["name"]     = name;

    // Feather
    QJsonObject fObj;
    fObj["amount"]    = feather.amount;
    fObj["direction"] = featherDirToString(feather.direction);
    obj["feather"]    = fObj;

    // Rect
    QJsonObject rObj;
    rObj["x"] = rect.x();
    rObj["y"] = rect.y();
    rObj["w"] = rect.width();
    rObj["h"] = rect.height();
    obj["rect"] = rObj;

    // Points
    QJsonArray pts;
    for (const auto &p : points) {
        QJsonObject pt;
        pt["x"] = p.x();
        pt["y"] = p.y();
        pts.append(pt);
    }
    obj["points"] = pts;

    return obj;
}

Mask Mask::fromJson(const QJsonObject &obj)
{
    Mask m;
    m.shape     = maskShapeFromString(obj["shape"].toString());
    m.mode      = maskModeFromString(obj["mode"].toString());
    m.inverted  = obj["inverted"].toBool(false);
    m.opacity   = obj["opacity"].toDouble(1.0);
    m.expansion = obj["expansion"].toDouble(0.0);
    m.name      = obj["name"].toString();

    // Feather
    QJsonObject fObj = obj["feather"].toObject();
    m.feather.amount    = fObj["amount"].toDouble(0.0);
    m.feather.direction = featherDirFromString(fObj["direction"].toString());

    // Rect
    QJsonObject rObj = obj["rect"].toObject();
    m.rect = QRectF(rObj["x"].toDouble(), rObj["y"].toDouble(),
                    rObj["w"].toDouble(), rObj["h"].toDouble());

    // Points
    QJsonArray pts = obj["points"].toArray();
    m.points.reserve(pts.size());
    for (const auto &val : pts) {
        QJsonObject pt = val.toObject();
        m.points.append(QPointF(pt["x"].toDouble(), pt["y"].toDouble()));
    }

    return m;
}

// ============================================================
//  TrackMatte serialisation
// ============================================================

QJsonObject TrackMatte::toJson() const
{
    QJsonObject obj;
    obj["type"]             = trackMatteTypeToString(type);
    obj["sourceLayerIndex"] = sourceLayerIndex;
    return obj;
}

TrackMatte TrackMatte::fromJson(const QJsonObject &obj)
{
    TrackMatte tm;
    tm.type             = trackMatteTypeFromString(obj["type"].toString());
    tm.sourceLayerIndex = obj["sourceLayerIndex"].toInt(-1);
    return tm;
}

// ============================================================
//  MaskSystem — mask management
// ============================================================

void MaskSystem::addMask(const Mask &mask)
{
    m_masks.append(mask);
}

void MaskSystem::removeMask(int index)
{
    if (index >= 0 && index < m_masks.size())
        m_masks.removeAt(index);
}

// ============================================================
//  MaskSystem — individual shape renderers
// ============================================================

QImage MaskSystem::renderRectMask(const QRectF &rect, const QSize &canvasSize,
                                  const MaskFeather &feather)
{
    QImage img(canvasSize, QImage::Format_Grayscale8);
    img.fill(0);

    QPainter painter(&img);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setPen(Qt::NoPen);
    painter.setBrush(QColor(255, 255, 255));
    painter.drawRect(rect);
    painter.end();

    if (feather.amount > 0.0)
        img = featherMask(img, feather.amount);

    return img;
}

QImage MaskSystem::renderEllipseMask(const QRectF &rect, const QSize &canvasSize,
                                     const MaskFeather &feather)
{
    QImage img(canvasSize, QImage::Format_Grayscale8);
    img.fill(0);

    QPainter painter(&img);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setPen(Qt::NoPen);
    painter.setBrush(QColor(255, 255, 255));
    painter.drawEllipse(rect);
    painter.end();

    if (feather.amount > 0.0)
        img = featherMask(img, feather.amount);

    return img;
}

QImage MaskSystem::renderPolygonMask(const QVector<QPointF> &points, const QSize &canvasSize,
                                     const MaskFeather &feather)
{
    QImage img(canvasSize, QImage::Format_Grayscale8);
    img.fill(0);

    if (points.size() < 3)
        return img;

    QPainter painter(&img);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setPen(Qt::NoPen);
    painter.setBrush(QColor(255, 255, 255));

    QPainterPath path;
    path.addPolygon(QPolygonF(points));
    path.closeSubpath();
    painter.drawPath(path);
    painter.end();

    if (feather.amount > 0.0)
        img = featherMask(img, feather.amount);

    return img;
}

// ============================================================
//  MaskSystem — feathering (iterative box blur)
// ============================================================

void MaskSystem::boxBlur(QImage &img, int radius)
{
    if (img.isNull() || img.width() <= 0 || img.height() <= 0 || radius <= 0)
        return;

    // Temporary buffer for the intermediate pass
    QImage tmp(img.width(), img.height(), QImage::Format_Grayscale8);
    if (tmp.isNull())
        return;

    boxBlurWithTmp(img, tmp, radius);
}

QImage MaskSystem::featherMask(const QImage &mask, double amount)
{
    // Written this way round so that NaN is rejected too.
    if (std::isnan(amount) || !(amount > 0.0))
        return mask;

    QImage result = mask;
    if (result.format() != QImage::Format_Grayscale8)
        result = result.convertToFormat(QImage::Format_Grayscale8);
    if (result.isNull() || result.width() <= 0 || result.height() <= 0)
        return result;

    constexpr int kMaxRadius = std::numeric_limits<int>::max();
    const double ceiled = std::ceil(amount);
    const int radius = ceiled >= static_cast<double>(kMaxRadius)
        ? kMaxRadius : static_cast<int>(ceiled);

    QImage tmp(result.width(), result.height(), QImage::Format_Grayscale8);
    if (tmp.isNull())
        return result;

    // Three iterations of box blur approximate a Gaussian blur
    boxBlurWithTmp(result, tmp, radius);
    boxBlurWithTmp(result, tmp, radius);
    boxBlurWithTmp(result, tmp, radius);

    return result;
}

// ============================================================
//  MaskSystem — mask combination
// ============================================================

void MaskSystem::combineMasks(QImage &base, const QImage &layer, MaskMode mode)
{
    if (base.isNull() || layer.isNull())
        return;

    const int w = std::min(base.width(), layer.width());
    const int h = std::min(base.height(), layer.height());
    if (w <= 0 || h <= 0)
        return;

    uchar *baseBits = base.bits();
    const uchar *layerBits = layer.constBits();
    if (!baseBits || !layerBits)
        return;
    const qsizetype baseStride = base.bytesPerLine();
    const qsizetype layerStride = layer.bytesPerLine();

    const auto combine = [=](auto op) {
        runRowsSafe(h, 16, false, [=](int yStart, int yEnd) {
            for (int y = yStart; y < yEnd; ++y) {
                uchar *baseRow = baseBits + static_cast<qsizetype>(y) * baseStride;
                const uchar *layerRow = layerBits + static_cast<qsizetype>(y) * layerStride;
                for (int x = 0; x < w; ++x)
                    baseRow[x] = static_cast<uchar>(op(baseRow[x], layerRow[x]));
            }
        });
    };

    switch (mode) {
    case MaskMode::Add:
        combine([](int b, int l) { return std::min(255, std::max(b, l)); });
        break;
    case MaskMode::Subtract:
        combine([](int b, int l) { return std::max(0, b - l); });
        break;
    case MaskMode::Intersect:
        combine([](int b, int l) { return std::min(b, l); });
        break;
    case MaskMode::Difference:
        combine([](int b, int l) { return std::abs(b - l); });
        break;
    }
}

// ============================================================
//  MaskSystem — generate composite mask from all masks
// ============================================================

QImage MaskSystem::generateMaskImage(const QVector<Mask> &masks, const QSize &canvasSize)
{
    if (masks.isEmpty() || canvasSize.isEmpty())
        return QImage();

    // Start with fully visible (white) canvas
    QImage result(canvasSize, QImage::Format_Grayscale8);
    result.fill(255);

    bool firstMask = true;

    for (const auto &mask : masks) {
        // Render the individual shape
        QImage layer;
        switch (mask.shape) {
        case MaskShape::Rectangle:
            layer = renderRectMask(mask.rect, canvasSize, mask.feather);
            break;
        case MaskShape::Ellipse:
            layer = renderEllipseMask(mask.rect, canvasSize, mask.feather);
            break;
        case MaskShape::Polygon:
        case MaskShape::Path:
            layer = renderPolygonMask(mask.points, canvasSize, mask.feather);
            break;
        }

        if (layer.isNull())
            continue;

        // Apply expansion (dilate / erode the mask)
        if (std::abs(mask.expansion) > 0.01) {
            // Positive expansion = grow mask (blur then threshold higher)
            // Negative expansion = shrink mask (blur then threshold lower)
            double blurAmt = std::abs(mask.expansion);
            QImage expanded = featherMask(layer, blurAmt);
            if (expanded.isNull())
                continue;

            const int threshold = mask.expansion > 0.0 ? 64 : 192;
            mapMaskBytes(expanded, false, [threshold](uchar v) {
                return static_cast<uchar>(v >= threshold ? 255 : 0);
            });

            // Re-apply feathering after expansion for smooth edges
            if (mask.feather.amount > 0.0)
                expanded = featherMask(expanded, mask.feather.amount);

            layer = expanded;
        }

        // Apply opacity
        if (mask.opacity < 1.0) {
            const double op = qBound(0.0, mask.opacity, 1.0);
            mapMaskBytes(layer, true, [op](uchar v) {
                return static_cast<uchar>(v * op);
            });
        }

        // Invert if requested
        if (mask.inverted) {
            mapMaskBytes(layer, false, [](uchar v) {
                return static_cast<uchar>(255 - v);
            });
        }

        // Combine with result
        if (firstMask) {
            // First mask replaces the canvas entirely
            result = layer;
            firstMask = false;
        } else {
            combineMasks(result, layer, mask.mode);
        }
    }

    return result;
}

// ============================================================
//  MaskSystem — apply mask to source image
// ============================================================

QImage MaskSystem::applyMask(const QImage &sourceImage, const QImage &maskImage)
{
    if (sourceImage.isNull() || maskImage.isNull())
        return sourceImage;

    QImage src = sourceImage;
    if (src.format() != QImage::Format_ARGB32_Premultiplied)
        src = src.convertToFormat(QImage::Format_ARGB32_Premultiplied);

    QImage mask = maskImage;
    if (mask.format() != QImage::Format_Grayscale8)
        mask = mask.convertToFormat(QImage::Format_Grayscale8);

    // Scale mask to match source if dimensions differ
    if (mask.size() != src.size())
        mask = mask.scaled(src.size(), Qt::IgnoreAspectRatio, Qt::SmoothTransformation);

    if (src.isNull() || mask.isNull())
        return QImage();

    const int w = src.width();
    const int h = src.height();

    QImage result(w, h, QImage::Format_ARGB32_Premultiplied);
    if (result.isNull())
        return result;

    const uchar *srcBits = src.constBits();
    const uchar *maskBits = mask.constBits();
    uchar *dstBits = result.bits();
    const qsizetype srcStride = src.bytesPerLine();
    const qsizetype maskStride = mask.bytesPerLine();
    const qsizetype dstStride = result.bytesPerLine();

    runRowsSafe(h, 16, false, [=](int yStart, int yEnd) {
        for (int y = yStart; y < yEnd; ++y) {
            const QRgb *srcRow = reinterpret_cast<const QRgb *>(
                srcBits + static_cast<qsizetype>(y) * srcStride);
            const uchar *maskRow = maskBits + static_cast<qsizetype>(y) * maskStride;
            QRgb *dstRow = reinterpret_cast<QRgb *>(
                dstBits + static_cast<qsizetype>(y) * dstStride);

            for (int x = 0; x < w; ++x)
                dstRow[x] = scalePremultiplied(srcRow[x], maskRow[x]);
        }
    });

    return result;
}

// ============================================================
//  MaskSystem — track matte
// ============================================================

static int trackMatteLumaRec601(QRgb pixel)
{
    // AE/Premiere luma matte uses Rec.601 (ref: Adobe AE Luma Matte / Premiere Matte Luma docs; ITU-R BT.601-7 Sec. 2.5.1).
    return static_cast<int>(0.299 * qRed(pixel)
                          + 0.587 * qGreen(pixel)
                          + 0.114 * qBlue(pixel));
}

QImage MaskSystem::applyTrackMatte(const QImage &sourceImage,
                                   const QImage &matteImage,
                                   TrackMatteType matteType)
{
    if (matteType == TrackMatteType::None || sourceImage.isNull() || matteImage.isNull())
        return sourceImage;

    QImage src = sourceImage;
    if (src.format() != QImage::Format_ARGB32_Premultiplied)
        src = src.convertToFormat(QImage::Format_ARGB32_Premultiplied);

    QImage matte = matteImage;
    if (matte.format() != QImage::Format_ARGB32_Premultiplied)
        matte = matte.convertToFormat(QImage::Format_ARGB32_Premultiplied);

    if (matte.size() != src.size())
        matte = matte.scaled(src.size(), Qt::IgnoreAspectRatio, Qt::SmoothTransformation);

    QImage matteRgb;
    const bool useLuma = matteType == TrackMatteType::LumaMatte
                      || matteType == TrackMatteType::LumaInvertedMatte;
    if (useLuma)
        matteRgb = matte.convertToFormat(QImage::Format_ARGB32);

    if (src.isNull() || matte.isNull() || (useLuma && matteRgb.isNull()))
        return QImage();

    const int w = src.width();
    const int h = src.height();

    QImage result(w, h, QImage::Format_ARGB32_Premultiplied);
    if (result.isNull())
        return result;

    // Luma mattes read the un-premultiplied copy, alpha mattes the matte itself.
    const QImage &channelImage = useLuma ? matteRgb : matte;

    const uchar *srcBits = src.constBits();
    const uchar *matteBits = channelImage.constBits();
    uchar *dstBits = result.bits();
    const qsizetype srcStride = src.bytesPerLine();
    const qsizetype matteStride = channelImage.bytesPerLine();
    const qsizetype dstStride = result.bytesPerLine();

    // Extract the matte value and apply it to the source in a single pass.
    const auto apply = [=](auto matteValue) {
        runRowsSafe(h, 16, useLuma, [=](int yStart, int yEnd) {
            for (int y = yStart; y < yEnd; ++y) {
                const QRgb *srcRow = reinterpret_cast<const QRgb *>(
                    srcBits + static_cast<qsizetype>(y) * srcStride);
                const QRgb *matteRow = reinterpret_cast<const QRgb *>(
                    matteBits + static_cast<qsizetype>(y) * matteStride);
                QRgb *dstRow = reinterpret_cast<QRgb *>(
                    dstBits + static_cast<qsizetype>(y) * dstStride);

                for (int x = 0; x < w; ++x) {
                    dstRow[x] = scalePremultiplied(
                        srcRow[x], qBound(0, matteValue(matteRow[x]), 255));
                }
            }
        });
    };

    switch (matteType) {
    case TrackMatteType::AlphaMatte:
        apply([](QRgb p) { return qAlpha(p); });
        break;
    case TrackMatteType::AlphaInvertedMatte:
        apply([](QRgb p) { return 255 - qAlpha(p); });
        break;
    case TrackMatteType::LumaMatte:
        apply([](QRgb p) { return trackMatteLumaRec601(p); });
        break;
    case TrackMatteType::LumaInvertedMatte:
        apply([](QRgb p) { return 255 - trackMatteLumaRec601(p); });
        break;
    case TrackMatteType::None:  // returned early above
    default:
        // An out-of-range type (possible from a loaded project) mattes
        // everything out.
        apply([](QRgb) { return 0; });
        break;
    }

    return result;
}

// ============================================================
//  MaskSystem — serialisation
// ============================================================

QJsonObject MaskSystem::toJson() const
{
    QJsonObject obj;

    QJsonArray masksArr;
    for (const auto &m : m_masks)
        masksArr.append(m.toJson());
    obj["masks"] = masksArr;

    return obj;
}

void MaskSystem::fromJson(const QJsonObject &obj)
{
    m_masks.clear();

    QJsonArray masksArr = obj["masks"].toArray();
    m_masks.reserve(masksArr.size());
    for (const auto &val : masksArr)
        m_masks.append(Mask::fromJson(val.toObject()));
}
