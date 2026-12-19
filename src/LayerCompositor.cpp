#include "LayerCompositor.h"
#include "TrackMatteBake.h"

#include <QPainter>
#include <QSemaphore>
#include <QThread>
#include <QThreadPool>
#include <QTransform>
#include <QVariant>
#include <QtMath>

#include <algorithm>
#include <atomic>
#include <cfenv>
#include <memory>

// ===== CompositeLayer — name helpers =====

QString CompositeLayer::blendModeName(BlendMode mode)
{
    switch (mode) {
        case BlendMode::Normal:     return "Normal";
        case BlendMode::Add:        return "Add";
        case BlendMode::Multiply:   return "Multiply";
        case BlendMode::Screen:     return "Screen";
        case BlendMode::Overlay:    return "Overlay";
        case BlendMode::SoftLight:  return "Soft Light";
        case BlendMode::HardLight:  return "Hard Light";
        case BlendMode::Difference: return "Difference";
        case BlendMode::Exclusion:  return "Exclusion";
        case BlendMode::ColorDodge: return "Color Dodge";
        case BlendMode::ColorBurn:  return "Color Burn";
        case BlendMode::Darken:     return "Darken";
        case BlendMode::Lighten:    return "Lighten";
    }
    return "Normal";
}

BlendMode CompositeLayer::blendModeFromName(const QString &name)
{
    if (name == "Normal")      return BlendMode::Normal;
    if (name == "Add")         return BlendMode::Add;
    if (name == "Multiply")    return BlendMode::Multiply;
    if (name == "Screen")      return BlendMode::Screen;
    if (name == "Overlay")     return BlendMode::Overlay;
    if (name == "Soft Light")  return BlendMode::SoftLight;
    if (name == "Hard Light")  return BlendMode::HardLight;
    if (name == "Difference")  return BlendMode::Difference;
    if (name == "Exclusion")   return BlendMode::Exclusion;
    if (name == "Color Dodge") return BlendMode::ColorDodge;
    if (name == "Color Burn")  return BlendMode::ColorBurn;
    if (name == "Darken")      return BlendMode::Darken;
    if (name == "Lighten")     return BlendMode::Lighten;
    return BlendMode::Normal;
}

QString CompositeLayer::sourceTypeName(LayerSourceType type)
{
    switch (type) {
        case LayerSourceType::Video:      return "Video";
        case LayerSourceType::Image:      return "Image";
        case LayerSourceType::Solid:      return "Solid";
        case LayerSourceType::Shape:      return "Shape";
        case LayerSourceType::Text:       return "Text";
        case LayerSourceType::Adjustment: return "Adjustment";
    }
    return "Video";
}

LayerSourceType CompositeLayer::sourceTypeFromName(const QString &name)
{
    if (name == "Video")      return LayerSourceType::Video;
    if (name == "Image")      return LayerSourceType::Image;
    if (name == "Solid")      return LayerSourceType::Solid;
    if (name == "Shape")      return LayerSourceType::Shape;
    if (name == "Text")       return LayerSourceType::Text;
    if (name == "Adjustment") return LayerSourceType::Adjustment;
    return LayerSourceType::Video;
}

// ===== CompositeLayer — serialisation =====

QJsonObject CompositeLayer::toJson() const
{
    QJsonObject obj;
    obj["name"]      = name;
    obj["visible"]   = visible;
    obj["locked"]    = locked;
    obj["opacity"]   = opacity;
    obj["blendMode"] = blendModeName(blendMode);

    obj["posX"] = position.x();
    obj["posY"] = position.y();
    obj["scaleX"]   = scale.x();
    obj["scaleY"]   = scale.y();
    obj["rotation"] = rotation;
    obj["anchorX"]  = anchorPoint.x();
    obj["anchorY"]  = anchorPoint.y();
    obj["zOrder"]   = zOrder;

    obj["sourceType"] = sourceTypeName(sourceType);
    obj["sourcePath"] = sourcePath;
    obj["solidColorR"] = solidColor.red();
    obj["solidColorG"] = solidColor.green();
    obj["solidColorB"] = solidColor.blue();
    obj["solidColorA"] = solidColor.alpha();

    obj["inPoint"]  = inPoint;
    obj["outPoint"] = outPoint;
    obj["matteType"]             = static_cast<int>(matteType);
    obj["matteSourceLayerIndex"] = matteSourceLayerIndex;
    if (!layer3D.isDefault())
        obj["layer3D"] = layer3D.toJson();
    if (!material.isDefault())
        obj["layerMaterial"] = material.toJson();

    return obj;
}

CompositeLayer CompositeLayer::fromJson(const QJsonObject &obj)
{
    CompositeLayer l;
    l.name      = obj["name"].toString();
    l.visible   = obj["visible"].toBool(true);
    l.locked    = obj["locked"].toBool(false);
    l.opacity   = obj["opacity"].toDouble(1.0);
    l.blendMode = blendModeFromName(obj["blendMode"].toString("Normal"));

    l.position    = QPointF(obj["posX"].toDouble(0.0), obj["posY"].toDouble(0.0));
    l.scale       = QPointF(obj["scaleX"].toDouble(1.0), obj["scaleY"].toDouble(1.0));
    l.rotation    = obj["rotation"].toDouble(0.0);
    l.anchorPoint = QPointF(obj["anchorX"].toDouble(0.0), obj["anchorY"].toDouble(0.0));
    l.zOrder      = obj["zOrder"].toInt(0);

    l.sourceType = sourceTypeFromName(obj["sourceType"].toString("Video"));
    l.sourcePath = obj["sourcePath"].toString();
    l.solidColor = QColor(
        obj["solidColorR"].toInt(255),
        obj["solidColorG"].toInt(255),
        obj["solidColorB"].toInt(255),
        obj["solidColorA"].toInt(255));

    l.inPoint  = obj["inPoint"].toDouble(0.0);
    l.outPoint = obj["outPoint"].toDouble(0.0);
    l.matteType = static_cast<TrackMatteType>(
        obj["matteType"].toInt(static_cast<int>(TrackMatteType::None)));
    l.matteSourceLayerIndex = obj["matteSourceLayerIndex"].toInt(-1);
    if (obj.contains("layer3D"))
        l.layer3D = Layer3DTransform::fromJson(obj["layer3D"].toObject());
    if (obj.contains("layerMaterial"))
        l.material = LayerMaterial::fromJson(obj["layerMaterial"].toObject());

    return l;
}

// ===== LayerCompositor — layer management =====

void LayerCompositor::addLayer(const CompositeLayer &layer)
{
    m_layers.append(layer);
}

bool LayerCompositor::removeLayer(int index)
{
    if (index < 0 || index >= m_layers.size())
        return false;
    m_layers.removeAt(index);
    return true;
}

bool LayerCompositor::moveLayer(int fromIndex, int toIndex)
{
    if (fromIndex < 0 || fromIndex >= m_layers.size())
        return false;
    if (toIndex < 0 || toIndex >= m_layers.size())
        return false;
    if (fromIndex == toIndex)
        return true;

    CompositeLayer layer = m_layers[fromIndex];
    m_layers.removeAt(fromIndex);
    m_layers.insert(toIndex, layer);
    return true;
}

QVector<CompositeLayer> LayerCompositor::layers() const
{
    QVector<CompositeLayer> sorted = m_layers;
    std::sort(sorted.begin(), sorted.end(),
              [](const CompositeLayer &a, const CompositeLayer &b) {
                  return a.zOrder < b.zOrder;
              });
    return sorted;
}

// ===== Generic property setter =====

bool LayerCompositor::setLayerProperty(int index, const QString &property, const QVariant &value)
{
    if (index < 0 || index >= m_layers.size())
        return false;

    CompositeLayer &l = m_layers[index];

    if      (property == "name")        l.name        = value.toString();
    else if (property == "visible")     l.visible     = value.toBool();
    else if (property == "locked")      l.locked      = value.toBool();
    else if (property == "opacity")     l.opacity     = qBound(0.0, value.toDouble(), 1.0);
    else if (property == "blendMode")   l.blendMode   = static_cast<BlendMode>(value.toInt());
    else if (property == "position")    l.position    = value.toPointF();
    else if (property == "scale")       l.scale       = value.toPointF();
    else if (property == "rotation")    l.rotation    = value.toDouble();
    else if (property == "anchorPoint") l.anchorPoint = value.toPointF();
    else if (property == "zOrder")      l.zOrder      = value.toInt();
    else if (property == "sourceType")  l.sourceType  = static_cast<LayerSourceType>(value.toInt());
    else if (property == "sourcePath")  l.sourcePath  = value.toString();
    else if (property == "solidColor")  l.solidColor  = value.value<QColor>();
    else if (property == "inPoint")     l.inPoint     = value.toDouble();
    else if (property == "outPoint")    l.outPoint    = value.toDouble();
    else return false;

    return true;
}

// ===== Blend math — single channel (normalised 0-1) =====

namespace {

// The formulas live here once. Instantiating on the mode lets the row loop
// below carry no per-pixel switch; blendChannel() dispatches to the same code.
template <BlendMode Mode>
inline double blendChannelFor(double base, double top)
{
    if constexpr (Mode == BlendMode::Add) {
        return qMin(base + top, 1.0);
    } else if constexpr (Mode == BlendMode::Multiply) {
        return base * top;
    } else if constexpr (Mode == BlendMode::Screen) {
        return 1.0 - (1.0 - base) * (1.0 - top);
    } else if constexpr (Mode == BlendMode::Overlay) {
        return base < 0.5
            ? 2.0 * base * top
            : 1.0 - 2.0 * (1.0 - base) * (1.0 - top);
    } else if constexpr (Mode == BlendMode::SoftLight) {
        // Pegtop formula
        return (1.0 - 2.0 * top) * base * base + 2.0 * top * base;
    } else if constexpr (Mode == BlendMode::HardLight) {
        return top < 0.5
            ? 2.0 * base * top
            : 1.0 - 2.0 * (1.0 - base) * (1.0 - top);
    } else if constexpr (Mode == BlendMode::Difference) {
        return qAbs(base - top);
    } else if constexpr (Mode == BlendMode::Exclusion) {
        return base + top - 2.0 * base * top;
    } else if constexpr (Mode == BlendMode::ColorDodge) {
        if (top >= 1.0) return 1.0;
        return qMin(base / (1.0 - top), 1.0);
    } else if constexpr (Mode == BlendMode::ColorBurn) {
        if (top <= 0.0) return 0.0;
        return qMax(1.0 - (1.0 - base) / top, 0.0);
    } else if constexpr (Mode == BlendMode::Darken) {
        return qMin(base, top);
    } else if constexpr (Mode == BlendMode::Lighten) {
        return qMax(base, top);
    } else {
        static_assert(Mode == BlendMode::Normal, "unhandled BlendMode");
        return top;
    }
}

} // namespace

double LayerCompositor::blendChannel(double base, double top, BlendMode mode)
{
    switch (mode) {
        case BlendMode::Normal:     return blendChannelFor<BlendMode::Normal>(base, top);
        case BlendMode::Add:        return blendChannelFor<BlendMode::Add>(base, top);
        case BlendMode::Multiply:   return blendChannelFor<BlendMode::Multiply>(base, top);
        case BlendMode::Screen:     return blendChannelFor<BlendMode::Screen>(base, top);
        case BlendMode::Overlay:    return blendChannelFor<BlendMode::Overlay>(base, top);
        case BlendMode::SoftLight:  return blendChannelFor<BlendMode::SoftLight>(base, top);
        case BlendMode::HardLight:  return blendChannelFor<BlendMode::HardLight>(base, top);
        case BlendMode::Difference: return blendChannelFor<BlendMode::Difference>(base, top);
        case BlendMode::Exclusion:  return blendChannelFor<BlendMode::Exclusion>(base, top);
        case BlendMode::ColorDodge: return blendChannelFor<BlendMode::ColorDodge>(base, top);
        case BlendMode::ColorBurn:  return blendChannelFor<BlendMode::ColorBurn>(base, top);
        case BlendMode::Darken:     return blendChannelFor<BlendMode::Darken>(base, top);
        case BlendMode::Lighten:    return blendChannelFor<BlendMode::Lighten>(base, top);
    }
    return top;
}

// ===== Pixel-level blending (ARGB) =====

QRgb LayerCompositor::blendPixel(QRgb base, QRgb top, BlendMode mode, double opacity)
{
    double topA = qAlpha(top) / 255.0 * opacity;
    if (topA <= 0.0)
        return base;

    double baseR = qRed(base)   / 255.0;
    double baseG = qGreen(base) / 255.0;
    double baseB = qBlue(base)  / 255.0;
    double baseA = qAlpha(base) / 255.0;

    double topR = qRed(top)   / 255.0;
    double topG = qGreen(top) / 255.0;
    double topB = qBlue(top)  / 255.0;

    // Blend each channel
    double blendR = blendChannel(baseR, topR, mode);
    double blendG = blendChannel(baseG, topG, mode);
    double blendB = blendChannel(baseB, topB, mode);

    // Composite with alpha
    double outA = topA + baseA * (1.0 - topA);
    if (outA <= 0.0)
        return qRgba(0, 0, 0, 0);

    double outR = (topA * ((1.0 - baseA) * topR + baseA * blendR) + baseR * baseA * (1.0 - topA)) / outA;
    double outG = (topA * ((1.0 - baseA) * topG + baseA * blendG) + baseG * baseA * (1.0 - topA)) / outA;
    double outB = (topA * ((1.0 - baseA) * topB + baseA * blendB) + baseB * baseA * (1.0 - topA)) / outA;

    return qRgba(
        qBound(0, static_cast<int>(outR * 255.0 + 0.5), 255),
        qBound(0, static_cast<int>(outG * 255.0 + 0.5), 255),
        qBound(0, static_cast<int>(outB * 255.0 + 0.5), 255),
        qBound(0, static_cast<int>(outA * 255.0 + 0.5), 255));
}

// ===== Row blending (mode resolved once per row) =====

namespace {

// Same arithmetic, in the same order, as LayerCompositor::blendPixel. The two
// must stay in step: blendImagesSerial (blendPixel) is the reference that the
// banded path (these rows) is compared against byte for byte.
template <BlendMode Mode>
void blendRowTemplated(QRgb *baseLine, const QRgb *topLine, int w, double opacity)
{
    for (int x = 0; x < w; ++x) {
        const QRgb base = baseLine[x];
        const QRgb top = topLine[x];

        double topA = qAlpha(top) / 255.0 * opacity;
        if (topA <= 0.0)
            continue;

        double baseR = qRed(base)   / 255.0;
        double baseG = qGreen(base) / 255.0;
        double baseB = qBlue(base)  / 255.0;
        double baseA = qAlpha(base) / 255.0;

        double topR = qRed(top)   / 255.0;
        double topG = qGreen(top) / 255.0;
        double topB = qBlue(top)  / 255.0;

        double blendR = blendChannelFor<Mode>(baseR, topR);
        double blendG = blendChannelFor<Mode>(baseG, topG);
        double blendB = blendChannelFor<Mode>(baseB, topB);

        double outA = topA + baseA * (1.0 - topA);
        if (outA <= 0.0) {
            baseLine[x] = qRgba(0, 0, 0, 0);
            continue;
        }

        double outR = (topA * ((1.0 - baseA) * topR + baseA * blendR) + baseR * baseA * (1.0 - topA)) / outA;
        double outG = (topA * ((1.0 - baseA) * topG + baseA * blendG) + baseG * baseA * (1.0 - topA)) / outA;
        double outB = (topA * ((1.0 - baseA) * topB + baseA * blendB) + baseB * baseA * (1.0 - topA)) / outA;

        baseLine[x] = qRgba(
            qBound(0, static_cast<int>(outR * 255.0 + 0.5), 255),
            qBound(0, static_cast<int>(outG * 255.0 + 0.5), 255),
            qBound(0, static_cast<int>(outB * 255.0 + 0.5), 255),
            qBound(0, static_cast<int>(outA * 255.0 + 0.5), 255));
    }
}

void blendRow(QRgb *baseLine, const QRgb *topLine, int w, BlendMode mode, double opacity)
{
    switch (mode) {
        case BlendMode::Normal:     break;
        case BlendMode::Add:        return blendRowTemplated<BlendMode::Add>(baseLine, topLine, w, opacity);
        case BlendMode::Multiply:   return blendRowTemplated<BlendMode::Multiply>(baseLine, topLine, w, opacity);
        case BlendMode::Screen:     return blendRowTemplated<BlendMode::Screen>(baseLine, topLine, w, opacity);
        case BlendMode::Overlay:    return blendRowTemplated<BlendMode::Overlay>(baseLine, topLine, w, opacity);
        case BlendMode::SoftLight:  return blendRowTemplated<BlendMode::SoftLight>(baseLine, topLine, w, opacity);
        case BlendMode::HardLight:  return blendRowTemplated<BlendMode::HardLight>(baseLine, topLine, w, opacity);
        case BlendMode::Difference: return blendRowTemplated<BlendMode::Difference>(baseLine, topLine, w, opacity);
        case BlendMode::Exclusion:  return blendRowTemplated<BlendMode::Exclusion>(baseLine, topLine, w, opacity);
        case BlendMode::ColorDodge: return blendRowTemplated<BlendMode::ColorDodge>(baseLine, topLine, w, opacity);
        case BlendMode::ColorBurn:  return blendRowTemplated<BlendMode::ColorBurn>(baseLine, topLine, w, opacity);
        case BlendMode::Darken:     return blendRowTemplated<BlendMode::Darken>(baseLine, topLine, w, opacity);
        case BlendMode::Lighten:    return blendRowTemplated<BlendMode::Lighten>(baseLine, topLine, w, opacity);
    }
    // Normal, and any out-of-range value (blendChannel returns top for those).
    blendRowTemplated<BlendMode::Normal>(baseLine, topLine, w, opacity);
}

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

} // namespace

// ===== Image-level blending =====

QImage LayerCompositor::blendImagesSerial(const QImage &base, const QImage &top,
                                          BlendMode mode, double opacity)
{
    QImage result = base.convertToFormat(QImage::Format_ARGB32);
    const QImage topImg = (top.format() == QImage::Format_ARGB32)
        ? top : top.convertToFormat(QImage::Format_ARGB32);
    if (result.isNull() || topImg.isNull())
        return result;

    int w = qMin(result.width(),  topImg.width());
    int h = qMin(result.height(), topImg.height());

    for (int y = 0; y < h; ++y) {
        QRgb *baseLine = reinterpret_cast<QRgb *>(result.scanLine(y));
        const QRgb *topLine = reinterpret_cast<const QRgb *>(topImg.constScanLine(y));
        for (int x = 0; x < w; ++x) {
            baseLine[x] = blendPixel(baseLine[x], topLine[x], mode, opacity);
        }
    }

    return result;
}

QImage LayerCompositor::blendImages(const QImage &base, const QImage &top,
                                    BlendMode mode, double opacity)
{
    // Convert keeps the size, so the band count can be decided up front.
    constexpr qint64 kMinBandedPixels = 256 * 256;
    const int w = qMin(base.width(),  top.width());
    const int h = qMin(base.height(), top.height());
    const int bands = qMin(QThread::idealThreadCount(), h / 64);
    // Pool workers do not take over the caller's rounding mode, so each one
    // adopts it below. If it cannot be read, stay on the calling thread.
    const int callerRound = std::fegetround();
    if (bands <= 1 || static_cast<qint64>(w) * h < kMinBandedPixels
        || callerRound < 0)
        return blendImagesSerial(base, top, mode, opacity);

    QImage result = base.convertToFormat(QImage::Format_ARGB32);
    const QImage topImg = (top.format() == QImage::Format_ARGB32)
        ? top : top.convertToFormat(QImage::Format_ARGB32);
    if (result.isNull() || topImg.isNull() || w <= 0 || h <= 0)
        return result;

    // Take both pointers once before spawning so the detach happens here,
    // not concurrently in the workers.
    uchar *baseBits = result.bits();
    const uchar *topBits = topImg.constBits();
    if (!baseBits || !topBits)
        return result;
    const qsizetype baseStride = result.bytesPerLine();
    const qsizetype topStride = topImg.bytesPerLine();

    // Disjoint row bands; the last band takes the remainder. Workers and the
    // calling thread claim bands from one counter, so the caller alone finishes
    // every band when the global pool has no free thread (QtConcurrent's
    // blockingMap does not make progress in that case, which would deadlock a
    // caller that is itself a pool thread).
    struct Bands {
        std::atomic<int> next{0};
        QSemaphore done;
    };
    auto bandState = std::make_shared<Bands>();
    const int rowsPerBand = h / qMax(bands, 1);
    auto runBands = [=]() {
        const ScopedRoundingMode rounding(callerRound);
        for (;;) {
            const int i = bandState->next.fetch_add(1);
            if (i >= bands)
                return;
            const int y0 = i * rowsPerBand;
            const int y1 = (i == bands - 1) ? h : y0 + rowsPerBand;
            for (int y = y0; y < y1; ++y) {
                QRgb *baseLine = reinterpret_cast<QRgb *>(
                    baseBits + static_cast<qsizetype>(y) * baseStride);
                const QRgb *topLine = reinterpret_cast<const QRgb *>(
                    topBits + static_cast<qsizetype>(y) * topStride);
                blendRow(baseLine, topLine, w, mode, opacity);
            }
            bandState->done.release();
        }
    };
    // Nothing may leave this scope while a started worker still writes into
    // result. If spawning throws, stop spawning: runBands() below drains the
    // remaining bands and acquire() waits for those the workers claimed.
    try {
        for (int i = 1; i < bands; ++i)
            QThreadPool::globalInstance()->tryStart(runBands);
    } catch (...) {
    }
    runBands();
    bandState->done.acquire(bands);

    return result;
}

// ===== Transform a layer image =====

QImage LayerCompositor::transformLayer(const QImage &source, const CompositeLayer &layer,
                                       const QSize &canvasSize)
{
    QImage canvas(canvasSize, QImage::Format_ARGB32);
    canvas.fill(Qt::transparent);

    QPainter painter(&canvas);
    painter.setRenderHint(QPainter::SmoothPixmapTransform, true);

    QTransform transform;
    // Translate to position
    transform.translate(layer.position.x(), layer.position.y());
    // Translate to anchor, rotate, then translate back
    transform.translate(layer.anchorPoint.x(), layer.anchorPoint.y());
    transform.rotate(layer.rotation);
    transform.scale(layer.scale.x(), layer.scale.y());
    transform.translate(-layer.anchorPoint.x(), -layer.anchorPoint.y());

    painter.setTransform(transform);
    painter.drawImage(0, 0, source);
    painter.end();

    return canvas;
}

// ===== Composite all visible layers =====

QImage LayerCompositor::compositeFrame(const QVector<CompositeLayer> &layers,
                                       const QSize &canvasSize, double time)
{
    return compositeFrame(layers, canvasSize, time, {}, QVector3D());
}

QImage LayerCompositor::compositeFrame(const QVector<CompositeLayer> &layers,
                                       const QSize &canvasSize, double time,
                                       const QVector<Light3DState> &lights,
                                       const QVector3D &viewPos)
{
    // Routes ALL layers through the shared trackmatte::composite SSOT, whose
    // isValidMatteSource hard-reserves index 0 as the base. Kept ASCENDING by
    // zOrder to preserve the matte ADJACENCY contract (matching renderFrameAt's
    // matte branch and buildSpecialClipComposite); the V1-on-top z-order flip
    // is applied to the non-matte SSOT paths only.
    QVector<CompositeLayer> sorted = layers;
    std::sort(sorted.begin(), sorted.end(),
              [](const CompositeLayer &a, const CompositeLayer &b) {
                  return a.zOrder < b.zOrder;
              });

    QVector<QImage> layerImages;
    layerImages.reserve(sorted.size());
    auto renderLayerImage = [&](const CompositeLayer &layer) -> QImage {
        QImage layerImage;
        if (layer.sourceType == LayerSourceType::Solid) {
            layerImage = QImage(canvasSize, QImage::Format_ARGB32);
            layerImage.fill(layer.solidColor);
        } else if (layer.sourceType == LayerSourceType::Image) {
            layerImage = QImage(layer.sourcePath);
            if (layerImage.isNull())
                return QImage();
            if (layerImage.format() != QImage::Format_ARGB32)
                layerImage = layerImage.convertToFormat(QImage::Format_ARGB32);
        } else {
            return QImage();
        }
        return transformLayer(layerImage, layer, canvasSize);
    };

    for (const CompositeLayer &layer : sorted) {
        if (time < layer.inPoint) {
            layerImages.append(QImage());
            continue;
        }
        if (layer.outPoint > 0.0 && time > layer.outPoint) {
            layerImages.append(QImage());
            continue;
        }
        QImage layerImage = renderLayerImage(layer);
        if (light3d::hasActiveLights(lights) && !layerImage.isNull()) {
            const QVector3D center = light3d::layerCenterWorld(
                QSizeF(canvasSize), layer.position);
            layerImage = light3d::applyLighting(
                layerImage, lights, layer.layer3D, center,
                QSizeF(canvasSize), viewPos, layer.material);
        }
        layerImages.append(layerImage);
    }

    return trackmatte::composite(sorted, layerImages, canvasSize);
}

// ===== Serialisation =====

QJsonObject LayerCompositor::toJson() const
{
    QJsonObject obj;
    QJsonArray arr;
    for (const auto &l : m_layers)
        arr.append(l.toJson());
    obj["layers"] = arr;
    return obj;
}

LayerCompositor LayerCompositor::fromJson(const QJsonObject &obj)
{
    LayerCompositor comp;
    const QJsonArray arr = obj["layers"].toArray();
    for (const auto &v : arr)
        comp.m_layers.append(CompositeLayer::fromJson(v.toObject()));
    return comp;
}
