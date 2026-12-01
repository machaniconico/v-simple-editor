#pragma once

#include <QColor>
#include <QImage>
#include <QJsonObject>
#include <QSize>
#include <QString>
#include <QVector>

namespace mogrtpack {

struct MotionTemplatePreset {
    QString id;
    QString category;
    QString displayName;
    QString defaultTitle;
    QString defaultSubtitle;
    QColor accentColor;
    double defaultDurationSec = 4.0;
};

struct MotionTemplateParams {
    QString templateId = QStringLiteral("broadcast_lower_third");
    QString title = QStringLiteral("V Simple Editor");
    QString subtitle = QStringLiteral("Broadcast Graphics Pack");
    QColor accentColor = QColor(59, 130, 246);
    double scale = 1.0;

    QJsonObject toJson() const;
    static MotionTemplateParams fromJson(const QJsonObject &obj);
};

// Returns the 10 curated built-in animated motion graphics templates.
QVector<MotionTemplatePreset> builtinPresets();

// Looks up a preset by ID (returns empty id if not found).
MotionTemplatePreset findPreset(const QString &templateId);

// Renders an animated RGBA8888 graphics overlay frame at normalized time t in [0, 1].
QImage renderTemplateFrame(const MotionTemplateParams &params,
                           const QSize &canvasSize,
                           double normalizedTime01);

} // namespace mogrtpack
