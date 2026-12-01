#include "MotionTemplateLibrary.h"

#include <QFont>
#include <QPainter>
#include <QPainterPath>
#include <algorithm>
#include <cmath>

namespace mogrtpack {

namespace {

double easeOutCubic(double t)
{
    const double u = 1.0 - std::clamp(t, 0.0, 1.0);
    return 1.0 - u * u * u;
}

double envelope01(double t01)
{
    const double t = std::clamp(t01, 0.0, 1.0);
    if (t < 0.15)
        return easeOutCubic(t / 0.15);
    if (t > 0.85)
        return easeOutCubic((1.0 - t) / 0.15);
    return 1.0;
}

} // namespace

QJsonObject MotionTemplateParams::toJson() const
{
    return QJsonObject{
        {QStringLiteral("templateId"), templateId},
        {QStringLiteral("title"), title},
        {QStringLiteral("subtitle"), subtitle},
        {QStringLiteral("accentColor"), accentColor.name(QColor::HexArgb)},
        {QStringLiteral("scale"), scale}
    };
}

MotionTemplateParams MotionTemplateParams::fromJson(const QJsonObject &obj)
{
    MotionTemplateParams p;
    p.templateId = obj.value(QStringLiteral("templateId")).toString(p.templateId);
    p.title = obj.value(QStringLiteral("title")).toString(p.title);
    p.subtitle = obj.value(QStringLiteral("subtitle")).toString(p.subtitle);
    const QColor c(obj.value(QStringLiteral("accentColor")).toString());
    if (c.isValid())
        p.accentColor = c;
    p.scale = std::clamp(obj.value(QStringLiteral("scale")).toDouble(1.0), 0.25, 3.0);
    return p;
}

QVector<MotionTemplatePreset> builtinPresets()
{
    return {
        {QStringLiteral("broadcast_lower_third"), QStringLiteral("Lower Third"), QStringLiteral("Broadcast Lower Third"), QStringLiteral("Speaker Name"), QStringLiteral("Director / Editor"), QColor(59, 130, 246), 4.0},
        {QStringLiteral("youtube_subscribe_pill"), QStringLiteral("Social"), QStringLiteral("YouTube Subscribe Pill"), QStringLiteral("SUBSCRIBE"), QStringLiteral("チャンネル登録"), QColor(239, 68, 68), 3.5},
        {QStringLiteral("kinetic_title"), QStringLiteral("Titles"), QStringLiteral("Kinetic Center Title"), QStringLiteral("CINEMATIC STORY"), QStringLiteral("4K 60FPS"), QColor(245, 158, 11), 4.0},
        {QStringLiteral("news_ticker"), QStringLiteral("Broadcast"), QStringLiteral("Breaking News Ticker"), QStringLiteral("BREAKING"), QStringLiteral("Live Update Banner"), QColor(220, 38, 38), 6.0},
        {QStringLiteral("callout_box"), QStringLiteral("Annotation"), QStringLiteral("Annotation Callout Box"), QStringLiteral("KEY POINT"), QStringLiteral("Detail description"), QColor(16, 185, 129), 3.0},
        {QStringLiteral("split_screen_divider"), QStringLiteral("Layout"), QStringLiteral("Split-Screen Label"), QStringLiteral("BEFORE / AFTER"), QStringLiteral("Color Grade"), QColor(139, 92, 246), 4.0},
        {QStringLiteral("chapter_card"), QStringLiteral("Titles"), QStringLiteral("Chapter Intro Card"), QStringLiteral("CHAPTER 01"), QStringLiteral("Introduction"), QColor(14, 165, 233), 3.5},
        {QStringLiteral("countdown_timer"), QStringLiteral("Utility"), QStringLiteral("Countdown Overlay"), QStringLiteral("00:05"), QStringLiteral("STARTING SOON"), QColor(234, 88, 12), 5.0},
        {QStringLiteral("social_handle"), QStringLiteral("Social"), QStringLiteral("Social Handle Badge"), QStringLiteral("@vsimpleeditor"), QStringLiteral("Follow for more"), QColor(236, 72, 153), 3.0},
        {QStringLiteral("end_screen_cta"), QStringLiteral("Social"), QStringLiteral("End Screen CTA Card"), QStringLiteral("WATCH NEXT"), QStringLiteral("Thanks for watching!"), QColor(99, 102, 241), 5.0}
    };
}

MotionTemplatePreset findPreset(const QString &templateId)
{
    for (const auto &p : builtinPresets()) {
        if (p.id == templateId)
            return p;
    }
    return {};
}

QImage renderTemplateFrame(const MotionTemplateParams &params,
                           const QSize &canvasSize,
                           double normalizedTime01)
{
    const int w = qMax(64, canvasSize.width());
    const int h = qMax(64, canvasSize.height());
    QImage img(w, h, QImage::Format_RGBA8888);
    img.fill(Qt::transparent);

    const double env = envelope01(normalizedTime01);
    if (env <= 1e-4)
        return img;

    QPainter painter(&img);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setRenderHint(QPainter::TextAntialiasing, true);
    painter.setOpacity(env);

    const double s = std::clamp(params.scale, 0.25, 3.0) * (static_cast<double>(h) / 1080.0);
    const QColor accent = params.accentColor.isValid() ? params.accentColor : QColor(59, 130, 246);
    const double slidePx = (1.0 - env) * 60.0 * s;

    QFont titleFont(QStringLiteral("Segoe UI"), qMax(8, static_cast<int>(std::llround(36.0 * s))), QFont::Bold);
    QFont subFont(QStringLiteral("Segoe UI"), qMax(7, static_cast<int>(std::llround(22.0 * s))), QFont::Normal);

    if (params.templateId == QStringLiteral("kinetic_title")
        || params.templateId == QStringLiteral("chapter_card")
        || params.templateId == QStringLiteral("end_screen_cta")) {
        const QRectF card(w * 0.15, h * 0.36 + slidePx * 0.5, w * 0.70, h * 0.28);
        painter.setPen(Qt::NoPen);
        painter.setBrush(QColor(18, 22, 30, 215));
        painter.drawRoundedRect(card, 16.0 * s, 16.0 * s);
        painter.setBrush(accent);
        painter.drawRect(QRectF(card.left(), card.bottom() - 8.0 * s, card.width() * env, 8.0 * s));

        painter.setPen(Qt::white);
        painter.setFont(titleFont);
        painter.drawText(card.adjusted(20 * s, 18 * s, -20 * s, -card.height() * 0.35),
                         Qt::AlignCenter, params.title);
        painter.setPen(QColor(210, 220, 235));
        painter.setFont(subFont);
        painter.drawText(card.adjusted(20 * s, card.height() * 0.52, -20 * s, -16 * s),
                         Qt::AlignCenter, params.subtitle);
    } else if (params.templateId == QStringLiteral("news_ticker")) {
        const double barH = 74.0 * s;
        const QRectF bar(0, h - barH - 24.0 * s, w, barH);
        painter.setPen(Qt::NoPen);
        painter.setBrush(QColor(15, 18, 24, 230));
        painter.drawRect(bar);
        const QRectF badge(bar.left(), bar.top(), 220.0 * s, barH);
        painter.setBrush(accent);
        painter.drawRect(badge);
        painter.setPen(Qt::white);
        painter.setFont(subFont);
        painter.drawText(badge, Qt::AlignCenter, params.title);
        painter.drawText(bar.adjusted(240.0 * s, 0, -20.0 * s, 0), Qt::AlignVCenter | Qt::AlignLeft, params.subtitle);
    } else {
        // Broadcast lower third / social pill / callout / badge layout
        const double boxW = std::min(w * 0.55, 640.0 * s);
        const double boxH = 128.0 * s;
        const QRectF box(64.0 * s - slidePx, h - boxH - 72.0 * s, boxW, boxH);
        painter.setPen(Qt::NoPen);
        painter.setBrush(QColor(20, 24, 32, 225));
        painter.drawRoundedRect(box, 14.0 * s, 14.0 * s);
        painter.setBrush(accent);
        painter.drawRoundedRect(QRectF(box.left(), box.top(), 12.0 * s, box.height()), 6.0 * s, 6.0 * s);

        painter.setPen(Qt::white);
        painter.setFont(titleFont);
        painter.drawText(box.adjusted(28.0 * s, 14.0 * s, -16.0 * s, -boxH * 0.42),
                         Qt::AlignVCenter | Qt::AlignLeft, params.title);
        painter.setPen(QColor(200, 212, 228));
        painter.setFont(subFont);
        painter.drawText(box.adjusted(28.0 * s, boxH * 0.54, -16.0 * s, -12.0 * s),
                         Qt::AlignVCenter | Qt::AlignLeft, params.subtitle);
    }

    return img;
}

} // namespace mogrtpack
