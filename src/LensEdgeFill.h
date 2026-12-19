#pragma once

#include "VideoEffect.h"

namespace videoeffect {
// LensDistortion uses RGB for the two packed centers. Its unused alpha byte
// travels with the effect through stack edits and undo. Existing effects
// (alpha 255) inherit the source media's transparency as before.
inline bool transparentLensEdge(const VideoEffect &effect, bool mediaHasAlpha)
{
    switch (effect.keyColor.alpha()) {
    case 0: return true;
    case 1: return false;
    default: return mediaHasAlpha;
    }
}

inline void setTransparentLensEdge(VideoEffect &effect, bool transparent)
{
    effect.keyColor.setAlpha(transparent ? 0 : 1);
}
} // namespace videoeffect
