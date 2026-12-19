#pragma once

#include "Overlay.h"
#include <QPainterPath>
#include <cmath>

// Hard edges use Qt's aliased cubic rasterization. Keep the CPU clip and
// the GPU coverage mask identical, including odd canvas sizes.
inline QPainterPath transitionClipPath(TransitionType type, int w, int h, double progress)
{
    const int cx = w / 2, cy = h / 2;
    const double maxR = std::sqrt(double(cx) * cx + double(cy) * cy) + 2.0;
    QPainterPath path;
    if (type == TransitionType::IrisRound || type == TransitionType::IrisRoundClose) {
        const double r = maxR * (type == TransitionType::IrisRound ? progress : 1.0 - progress);
        path.addEllipse(QPointF(cx, cy), r, r);
    } else {
        path.moveTo(cx, cy);
        const double sweep = type == TransitionType::ClockWipe ? -360.0 : 360.0;
        path.arcTo(cx - maxR, cy - maxR, maxR * 2, maxR * 2, 90.0, sweep * progress);
        path.closeSubpath();
    }
    return path;
}
