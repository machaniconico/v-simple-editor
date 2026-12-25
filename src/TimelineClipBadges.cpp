#include "TimelineClipBadges.h"
#include "Timeline.h"

#include <QFileInfo>
#include <cmath>

QString clipDurationText(const ClipInfo &clip)
{
    const int seconds = static_cast<int>(clip.effectiveDuration());
    return QStringLiteral("%1:%2").arg(seconds / 60, 2, 10, QChar('0'))
                                 .arg(seconds % 60, 2, 10, QChar('0'));
}

QVector<ClipBadge> collectClipBadges(const ClipInfo &clip, bool isAudioTrack)
{
    using C = BadgeCategory;
    QVector<ClipBadge> badges;
    for (const auto &fx : clip.effects)
        badges.push_back({VideoEffect::typeName(fx.type), C::VideoEffect, !fx.enabled});
    if (!clip.colorCorrection.isDefault()) badges.push_back({"色補正", C::Color});
    if (clip.colorCurves.hasCurves()) badges.push_back({"カーブ", C::Color});
    if (clip.hslSecondary.isActive()) badges.push_back({"HSL", C::Color});
    if (clip.hasLut()) badges.push_back({"LUT", C::Color});
    if (clip.hasMask()) badges.push_back({"マスク", C::MaskStyle});
    if (!clip.layerStyle.isIdentity()) badges.push_back({"スタイル", C::MaskStyle});
    if (clip.keyframes.hasAnyKeyframes()) badges.push_back({"KF", C::Motion});
    if (!clip.stabilizerKeyframes.isEmpty()) badges.push_back({"手ぶれ補正", C::Motion});
    if (clip.hasTimeRemap()) badges.push_back({"リマップ", C::Motion});
    if (isAudioTrack) {
        if (clip.volume != 1.0)
            badges.push_back({QStringLiteral("音量 %1%").arg(qRound(clip.volume * 100)), C::Audio});
        if (clip.clipEqEnabled) badges.push_back({"EQ", C::Audio});
        if (clip.pan != 0.0) badges.push_back({"パン", C::Audio});
        if (!clip.volumeEnvelope.isEmpty()) badges.push_back({"音量KF", C::Audio});
    }
    return badges;
}

namespace {
struct TransitionNames {
    QString full;
    QString abbreviated;
    QString code;
};

TransitionNames names(TransitionType type)
{
    using T = TransitionType;
    switch (type) {
    case T::None: return {};
    case T::FadeIn: return {"フェードイン", "イン", "Fi"};
    case T::FadeOut: return {"フェードアウト", "アウト", "Fo"};
    case T::CrossDissolve: return {"クロスディゾルブ", "ディゾルブ", "X"};
    case T::WipeLeft: return {"ワイプ左", "左拭", "WL"};
    case T::WipeRight: return {"ワイプ右", "右拭", "WR"};
    case T::WipeUp: return {"ワイプ上", "上拭", "WU"};
    case T::WipeDown: return {"ワイプ下", "下拭", "WD"};
    case T::SlideLeft: return {"スライド左", "左移動", "SL"};
    case T::SlideRight: return {"スライド右", "右移動", "SR"};
    case T::SlideUp: return {"スライド上", "上移動", "SU"};
    case T::SlideDown: return {"スライド下", "下移動", "SD"};
    case T::DipToBlack: return {"黒へディップ", "黒転", "DB"};
    case T::DipToWhite: return {"白へディップ", "白転", "DW"};
    case T::IrisRound: return {"円形アイリス", "円開", "IR"};
    case T::IrisBox: return {"矩形アイリス", "角開", "IB"};
    case T::ClockWipe: return {"時計回りワイプ", "時計", "CW"};
    case T::BarnDoorHorizontal: return {"観音開き（横）", "横開", "BH"};
    case T::BarnDoorVertical: return {"観音開き（縦）", "縦開", "BV"};
    case T::PushLeft: return {"プッシュ左", "左押", "PL"};
    case T::PushRight: return {"プッシュ右", "右押", "PR"};
    case T::PushUp: return {"プッシュ上", "上押", "PU"};
    case T::PushDown: return {"プッシュ下", "下押", "PD"};
    case T::CrossZoom: return {"クロスズーム", "ズーム", "CZ"};
    case T::FilmDissolve: return {"フィルムディゾルブ", "フィルム", "Fd"};
    case T::SpinCW: return {"右回転", "右転", "S+"};
    case T::SpinCCW: return {"左回転", "左転", "S-"};
    case T::DitherDissolve: return {"ディザディゾルブ", "ディザ", "Dt"};
    case T::IrisRoundClose: return {"円形アイリス閉じ", "円閉", "ir"};
    case T::IrisBoxClose: return {"矩形アイリス閉じ", "角閉", "ib"};
    case T::BarnDoorHClose: return {"観音閉じ（横）", "横閉", "bH"};
    case T::BarnDoorVClose: return {"観音閉じ（縦）", "縦閉", "bV"};
    case T::ClockWipeCCW: return {"反時計回りワイプ", "逆時計", "cw"};
    case T::WhipPanLeft: return {"ウィップパン左", "左パン", "<<"};
    case T::WhipPanRight: return {"ウィップパン右", "右パン", ">>"};
    case T::Glitch: return {"グリッチ", "ノイズ", "G!"};
    case T::MorphCut: return {"モーフカット", "モーフ", "MC"};
    case T::LightLeak: return {"光漏れ", "光", "LL"};
    case T::FlipHorizontal: return {"水平反転", "横反転", "FH"};
    case T::FlipVertical: return {"垂直反転", "縦反転", "FV"};
    case T::LensFlare: return {"レンズフレア", "フレア", "Lf"};
    case T::FilmBurn: return {"フィルム焼け", "焼け", "FB"};
    case T::Pixelate: return {"ピクセル化", "画素", "Px"};
    case T::BlurDissolve: return {"ぼかしディゾルブ", "ぼかし", "Bl"};
    case T::CameraShake: return {"カメラ揺れ", "揺れ", "Sk"};
    case T::ColorChannelShift: return {"色チャンネルシフト", "色ずれ", "Ch"};
    }
    return {Transition::typeName(type), {}, {}};
}

QString clipName(const ClipInfo &clip)
{
    return clip.displayName.isEmpty() ? QFileInfo(clip.filePath).fileName() : clip.displayName;
}

QStringList badgeLabels(const ClipInfo &clip, bool audio)
{
    QStringList labels;
    for (const auto &badge : collectClipBadges(clip, audio))
        labels << (badge.muted ? badge.label + QStringLiteral(" (無効)") : badge.label);
    return labels;
}

QString transitionText(TransitionType type, double seconds, bool start)
{
    return QStringLiteral("%1: %2 %3秒").arg(start ? "開始" : "終了", names(type).full)
        .arg(seconds, 0, 'f', 2);
}
} // namespace

QString transitionDisplayLabel(TransitionType type, double durationSec, int availableWidthPx,
                               const QFontMetrics &fm)
{
    if (type == TransitionType::None) return {};
    const auto n = names(type);
    const QString duration = QStringLiteral("%1s").arg(durationSec, 0, 'f', 1);
    for (const auto &name : {n.full, n.abbreviated, n.code}) {
        const QString label = name + ' ' + duration;
        if (fm.horizontalAdvance(label) <= availableWidthPx) return label;
    }
    return duration;
}

QColor transitionBadgeColor(TransitionType type)
{
    using T = TransitionType;
    switch (type) {
    case T::None: return Qt::transparent;
    case T::FadeIn: case T::FadeOut: case T::DipToBlack: case T::DipToWhite:
        return QColor(255, 200, 80);
    case T::CrossDissolve: case T::FilmDissolve: case T::DitherDissolve: case T::BlurDissolve:
        return QColor(103, 218, 253);
    case T::WipeLeft: case T::WipeRight: case T::WipeUp: case T::WipeDown:
    case T::SlideLeft: case T::SlideRight: case T::SlideUp: case T::SlideDown:
    case T::PushLeft: case T::PushRight: case T::PushUp: case T::PushDown:
    case T::ClockWipe: case T::ClockWipeCCW:
        return QColor(79, 221, 186);
    default: return QColor(255, 151, 196);
    }
}

QString transitionTooltip(TransitionType type, double durationSec, bool start)
{
    return transitionText(type, durationSec, start) + QStringLiteral(" — 端をドラッグして長さ調整");
}

QString formatClipRichTooltip(const ClipInfo &clip, bool isAudioTrack, bool offline)
{
    QStringList lines;
    lines << QStringLiteral("<b>%1</b>").arg(clipName(clip).toHtmlEscaped());
    if (offline) lines << QStringLiteral("<b>オフライン</b>");
    lines << QStringLiteral("尺: %1　速度: %2×%3").arg(clipDurationText(clip),
        QString::number(clip.speed), clip.reversed ? "（リバース）" : "");
    const auto labels = badgeLabels(clip, isAudioTrack);
    if (!labels.isEmpty()) {
        lines << QStringLiteral("<b>エフェクト・処理</b>");
        for (const auto &label : labels) lines << "• " + label.toHtmlEscaped();
    }
    for (const auto *t : {&clip.leadIn, &clip.trailOut})
        if (t->type != TransitionType::None)
            lines << transitionTooltip(t->type, t->duration, t == &clip.leadIn).toHtmlEscaped();
    return "<qt>" + lines.join("<br>") + "</qt>";
}

QString formatSelectionSummary(const ClipInfo &clip, bool isAudioTrack)
{
    QString summary = QStringLiteral("選択: %1 (%2)").arg(clipName(clip), clipDurationText(clip));
    const auto labels = badgeLabels(clip, isAudioTrack);
    if (!labels.isEmpty()) summary += " | FX: " + labels.join(", ");
    QStringList transitions;
    for (const auto *t : {&clip.leadIn, &clip.trailOut})
        if (t->type != TransitionType::None)
            transitions << transitionText(t->type, t->duration, t == &clip.leadIn);
    if (!transitions.isEmpty()) summary += " | Tr: " + transitions.join(", ");
    return summary;
}

double waveformPeakForClipPixel(const ClipInfo &clip, int px, int clipWidth)
{
    const auto &wf = clip.waveform;
    if (wf.isEmpty() || px < 0 || px >= clipWidth) return 0;
    if (clip.reversed) px = clipWidth - 1 - px;
    const int count = wf.peaks.size();
    double start = 0, end = count;
    if (wf.duration > 0) {
        const double out = clip.outPoint > 0 ? clip.outPoint
                         : clip.duration > 0 ? clip.duration : wf.duration;
        start = qBound(0.0, clip.inPoint / wf.duration, 1.0) * count;
        end = qBound(0.0, out / wf.duration, 1.0) * count;
    }
    if (end <= start) return 0;
    // Snap round-off at exact bucket boundaries before taking the half-open range.
    auto boundary = [&](int x) {
        const double value = start + (end - start) * x / clipWidth;
        const double nearest = std::round(value);
        return qFuzzyCompare(value, nearest) ? nearest : value;
    };
    const int first = int(std::floor(boundary(px)));
    const int limit = qMin(count, int(std::ceil(boundary(px + 1))));
    float peak = 0;
    for (int i = first; i < limit; ++i) peak = qMax(peak, wf.peaks.at(i));
    return peak * qMax(0.0, clip.volume);
}
