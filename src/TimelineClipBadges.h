#pragma once

#include <QColor>
#include <QFontMetrics>
#include <QString>
#include <QVector>

struct ClipInfo;
enum class TransitionType;

enum class BadgeCategory { VideoEffect, Color, MaskStyle, Motion, Audio };
struct ClipBadge {
    QString label;
    BadgeCategory category;
    bool muted = false;
};

QString clipDurationText(const ClipInfo &clip);
QVector<ClipBadge> collectClipBadges(const ClipInfo &clip, bool isAudioTrack);
QString transitionDisplayLabel(TransitionType type, double durationSec, int availableWidthPx,
                               const QFontMetrics &fm);
QColor transitionBadgeColor(TransitionType type);
QString transitionTooltip(TransitionType type, double durationSec, bool start);
QString formatClipRichTooltip(const ClipInfo &clip, bool isAudioTrack, bool offline);
QString formatSelectionSummary(const ClipInfo &clip, bool isAudioTrack);
double waveformPeakForClipPixel(const ClipInfo &clip, int px, int clipWidth);
