#pragma once

#include "VideoEffect.h"

namespace veditor_ref {

QImage applyColorCorrection(const QImage &input, const ColorCorrection &cc);
QImage applyHslSecondary(const QImage &input, const HslSecondaryGrade &grade);
QImage applyRgbLumaCurves(const QImage &input, const ClipCurveData &curves);
QImage applyEffect(const QImage &input, const VideoEffect &effect);
QImage applyEffectStack(const QImage &input, const ColorCorrection &cc,
                        const QVector<VideoEffect> &effects);

// Shape enums use full-frame bounds (full-frame corners for Polygon and Path).
QImage blendEffectMask(const QImage &before, const QImage &after,
                       const QVector<MaskShape> &masks);
// Mask definitions use the same normalized coordinates as VideoEffect masks.
QImage blendEffectMask(const QImage &before, const QImage &after,
                       const QVector<Mask> &masks);

} // namespace veditor_ref
