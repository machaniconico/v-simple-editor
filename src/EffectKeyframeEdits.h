#pragma once

class KeyframeManager;

namespace effectctrl {
void shiftEffectKeyframeTracks(KeyframeManager &keyframes, int firstEffectIndex, int delta);
void removeEffectKeyframeTracks(KeyframeManager &keyframes, int removedEffectIndex);
} // namespace effectctrl
