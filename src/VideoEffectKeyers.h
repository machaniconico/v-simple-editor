#pragma once

#include "VideoEffect.h"

namespace videoeffect {

inline bool isKeyer(VideoEffectType type)
{
    return type == VideoEffectType::ChromaKey || type == VideoEffectType::LumaKey
        || type == VideoEffectType::ColorKey;
}

// The thread-local switch and counter apply only to LumaKey and ColorKey.
bool keyersEnabledForTest();
void recordKeyerInvocation();

// GPU chains observe the same thread-local test switches as the CPU path.
bool flipEnabledForTest();
bool safeLeaveColorEnabledForTest();
void recordFlipInvocation();
void recordSafeLeaveColorInvocation();

} // namespace videoeffect
