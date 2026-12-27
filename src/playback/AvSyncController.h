#pragma once

#include "AudibleClockTracker.h"

namespace playback {

enum class AvSyncMode { Off, Soft, Full };

class AvSyncController {
public:
    AvSyncController();
    AvSyncMode mode() const { return m_mode; }
    void setModeForTesting(AvSyncMode mode) { m_mode = mode; }
    void resetGuard(int64_t nowMonoNs) { m_guardStartMonoNs = nowMonoNs; }

    // The snapshot must be evaluated at presentedMonoNs. Its consumption
    // count belongs to this generation only (maintained by AudibleClockTracker).
    int64_t computeAdjustment(const AudibleClockSnapshot &audio, int64_t presentedMonoNs,
                              int64_t presentedTimelineUs, double periodNs, bool wasOverrun,
                              double playbackSpeed, bool sequenceActive, bool playing,
                              bool walking) const;

private:
    AvSyncMode m_mode = AvSyncMode::Soft;
    int64_t m_guardStartMonoNs = -1;
};

} // namespace playback
