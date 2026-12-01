#include "CelAnimationEngine.h"

#include <QDir>
#include <QJsonArray>
#include <QPainter>
#include <QPen>
#include <algorithm>
#include <cmath>

namespace celanim {

namespace {

QImage tintNonTransparent(const QImage &src, const QColor &tintColor)
{
    QImage out = src.convertToFormat(QImage::Format_RGBA8888);
    const uchar tr = static_cast<uchar>(tintColor.red());
    const uchar tg = static_cast<uchar>(tintColor.green());
    const uchar tb = static_cast<uchar>(tintColor.blue());
    for (int y = 0; y < out.height(); ++y) {
        uchar *row = out.scanLine(y);
        for (int x = 0; x < out.width(); ++x) {
            if (row[x * 4 + 3] > 0) {
                row[x * 4 + 0] = tr;
                row[x * 4 + 1] = tg;
                row[x * 4 + 2] = tb;
            }
        }
    }
    return out;
}

double clampFps(double frameRate)
{
    return std::isfinite(frameRate) ? std::clamp(frameRate, kMinFps, kMaxFps) : 12.0;
}

} // namespace

QString sanitizeFilePrefix(const QString &prefix)
{
    QString out;
    out.reserve(prefix.size());
    for (const QChar ch : prefix) {
        const ushort u = ch.unicode();
        if (u < 0x20 || u == 0x7f)
            continue;
        if (QStringLiteral("/\\:*?\"<>|").contains(ch))
            continue;
        out += ch;
    }
    // Leading dots ("..", ".hidden") are dropped; the frame number and ".png" follow.
    while (out.startsWith(QChar('.')))
        out.remove(0, 1);
    out = out.trimmed();
    if (out.size() > 64)
        out.truncate(64);
    return out.isEmpty() ? QStringLiteral("cel_") : out;
}

CelAnimationDocument::CelAnimationDocument(int w, int h, double frameRate)
    : width(std::clamp(w, kMinCanvasDimension, kMaxCanvasDimension))
    , height(std::clamp(h, kMinCanvasDimension, kMaxCanvasDimension))
    , fps(clampFps(frameRate))
{
    frames.append(CelFrame{});
}

int CelAnimationDocument::addFrame(int insertAfter)
{
    if (!canAddFrame())
        return -1;
    int idx = frames.size();
    if (insertAfter >= 0 && insertAfter < frames.size()) {
        idx = insertAfter + 1;
        frames.insert(idx, CelFrame{});
    } else {
        frames.append(CelFrame{});
    }
    return idx;
}

int CelAnimationDocument::duplicateFrame(int frameIndex)
{
    if (frameIndex < 0 || frameIndex >= frames.size() || !canAddFrame())
        return -1;
    const CelFrame copy = frames.at(frameIndex);
    const int idx = frameIndex + 1;
    frames.insert(idx, copy);
    return idx;
}

bool CelAnimationDocument::deleteFrame(int frameIndex)
{
    if (frames.size() <= 1 || frameIndex < 0 || frameIndex >= frames.size())
        return false;
    frames.removeAt(frameIndex);
    return true;
}

void CelAnimationDocument::addStroke(int frameIndex, const CelStroke &stroke)
{
    if (frameIndex < 0 || frameIndex >= frames.size() || stroke.points.isEmpty())
        return;
    frames[frameIndex].strokes.append(stroke);
}

bool CelAnimationDocument::undoLastStroke(int frameIndex)
{
    if (frameIndex < 0 || frameIndex >= frames.size() || frames[frameIndex].strokes.isEmpty())
        return false;
    frames[frameIndex].strokes.removeLast();
    return true;
}

QImage CelAnimationDocument::renderFrame(int frameIndex, bool transparentBg) const
{
    QImage img(qMax(32, width), qMax(32, height), QImage::Format_RGBA8888);
    img.fill(transparentBg ? Qt::transparent : Qt::white);
    if (frameIndex < 0 || frameIndex >= frames.size())
        return img;

    QPainter painter(&img);
    painter.setRenderHint(QPainter::Antialiasing, true);

    for (const auto &st : frames.at(frameIndex).strokes) {
        if (st.points.isEmpty())
            continue;
        painter.setCompositionMode(st.isEraser ? QPainter::CompositionMode_Clear
                                               : QPainter::CompositionMode_SourceOver);
        const QColor penColor = st.isEraser ? Qt::transparent : st.color;

        if (st.points.size() == 1) {
            const double p = st.pressures.isEmpty() ? 1.0 : std::clamp(st.pressures.first(), 0.1, 1.0);
            const double r = std::max(0.5, st.width * p * 0.5);
            painter.setPen(Qt::NoPen);
            painter.setBrush(penColor);
            painter.drawEllipse(st.points.first(), r, r);
            continue;
        }

        for (int i = 1; i < st.points.size(); ++i) {
            const double p = (i < st.pressures.size()) ? std::clamp(st.pressures[i], 0.1, 1.0) : 1.0;
            QPen pen(penColor, std::max(0.5, st.width * p), Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
            painter.setPen(pen);
            painter.drawLine(st.points[i - 1], st.points[i]);
        }
    }
    return img;
}

QImage CelAnimationDocument::renderFrameWithOnionSkin(int frameIndex,
                                                      int prevCount,
                                                      int nextCount,
                                                      double baseOpacity,
                                                      bool whitePaperBg) const
{
    QImage canvas(qMax(32, width), qMax(32, height), QImage::Format_RGBA8888);
    canvas.fill(whitePaperBg ? QColor(250, 250, 252, 255) : Qt::transparent);
    if (frameIndex < 0 || frameIndex >= frames.size())
        return canvas;

    QPainter painter(&canvas);
    painter.setRenderHint(QPainter::Antialiasing, true);

    const double baseOp = std::clamp(baseOpacity, 0.05, 0.9);

    // Previous frames tinted red/magenta
    for (int d = prevCount; d >= 1; --d) {
        const int idx = frameIndex - d;
        if (idx < 0) continue;
        const QImage tinted = tintNonTransparent(renderFrame(idx, true), QColor(220, 60, 80));
        painter.setOpacity(baseOp / static_cast<double>(d));
        painter.drawImage(0, 0, tinted);
    }

    // Next frames tinted blue/cyan
    for (int d = nextCount; d >= 1; --d) {
        const int idx = frameIndex + d;
        if (idx >= frames.size()) continue;
        const QImage tinted = tintNonTransparent(renderFrame(idx, true), QColor(45, 135, 235));
        painter.setOpacity(baseOp / static_cast<double>(d));
        painter.drawImage(0, 0, tinted);
    }

    // Active frame at full opacity
    painter.setOpacity(1.0);
    painter.drawImage(0, 0, renderFrame(frameIndex, true));
    return canvas;
}

QStringList CelAnimationDocument::exportPngSequence(const QString &outputDir,
                                                    const QString &prefix,
                                                    QString *errorOut) const
{
    QStringList written;
    if (outputDir.trimmed().isEmpty()) {
        if (errorOut) *errorOut = QStringLiteral("outputDir is empty");
        return written;
    }
    if (!QDir().mkpath(outputDir)) {
        if (errorOut) *errorOut = QStringLiteral("Failed to create outputDir: %1").arg(outputDir);
        return written;
    }
    const QString safePrefix = sanitizeFilePrefix(prefix);
    QDir dir(outputDir);
    for (int i = 0; i < frames.size(); ++i) {
        const QString name = QStringLiteral("%1%2.png").arg(safePrefix).arg(i + 1, 4, 10, QChar('0'));
        const QString fullPath = dir.filePath(name);
        const QImage img = renderFrame(i, true);
        if (!img.save(fullPath, "PNG")) {
            if (errorOut) *errorOut = QStringLiteral("Failed to write PNG: %1").arg(fullPath);
            return {};
        }
        written.append(fullPath);
    }
    return written;
}

QJsonObject CelAnimationDocument::toJson() const
{
    QJsonArray frameArr;
    for (const auto &fr : frames) {
        QJsonArray strokeArr;
        for (const auto &st : fr.strokes) {
            QJsonArray pts, prs;
            for (const QPointF &pt : st.points)
                pts.append(QJsonArray{pt.x(), pt.y()});
            for (double p : st.pressures)
                prs.append(p);
            strokeArr.append(QJsonObject{
                {QStringLiteral("points"), pts},
                {QStringLiteral("pressures"), prs},
                {QStringLiteral("color"), st.color.name(QColor::HexArgb)},
                {QStringLiteral("width"), st.width},
                {QStringLiteral("isEraser"), st.isEraser}
            });
        }
        frameArr.append(QJsonObject{{QStringLiteral("strokes"), strokeArr}});
    }
    return QJsonObject{
        {QStringLiteral("version"), 1},
        {QStringLiteral("width"), width},
        {QStringLiteral("height"), height},
        {QStringLiteral("fps"), fps},
        {QStringLiteral("frames"), frameArr}
    };
}

CelAnimationDocument CelAnimationDocument::fromJson(const QJsonObject &obj)
{
    CelAnimationDocument doc(obj.value(QStringLiteral("width")).toInt(1280),
                             obj.value(QStringLiteral("height")).toInt(720),
                             obj.value(QStringLiteral("fps")).toDouble(12.0));
    doc.frames.clear();
    const QJsonArray frameArr = obj.value(QStringLiteral("frames")).toArray();
    for (const QJsonValue &fv : frameArr) {
        if (doc.frames.size() >= kMaxFrameCount)
            break;
        CelFrame fr;
        const QJsonArray strokeArr = fv.toObject().value(QStringLiteral("strokes")).toArray();
        for (const QJsonValue &sv : strokeArr) {
            const QJsonObject so = sv.toObject();
            CelStroke st;
            const double w = so.value(QStringLiteral("width")).toDouble(4.0);
            st.width = std::isfinite(w) ? std::clamp(w, 0.5, 512.0) : 4.0;
            st.isEraser = so.value(QStringLiteral("isEraser")).toBool(false);
            const QColor c(so.value(QStringLiteral("color")).toString());
            if (c.isValid()) st.color = c;
            for (const QJsonValue &pv : so.value(QStringLiteral("points")).toArray()) {
                const QJsonArray pair = pv.toArray();
                if (pair.size() < 2)
                    continue;
                const double x = pair[0].toDouble();
                const double y = pair[1].toDouble();
                if (std::isfinite(x) && std::isfinite(y))
                    st.points.append(QPointF(x, y));
            }
            for (const QJsonValue &pr : so.value(QStringLiteral("pressures")).toArray()) {
                const double p = pr.toDouble(1.0);
                st.pressures.append(std::isfinite(p) ? std::clamp(p, 0.1, 1.0) : 1.0);
            }
            if (!st.points.isEmpty())
                fr.strokes.append(st);
        }
        doc.frames.append(fr);
    }
    if (doc.frames.isEmpty())
        doc.frames.append(CelFrame{});
    return doc;
}

} // namespace celanim
