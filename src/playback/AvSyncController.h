#pragma once

#include "AudibleClockTracker.h"

namespace playback {

enum class AvSyncMode { Off, Soft, Full };

struct CatchupCandidate {
    int64_t previousUs;
    int64_t timelineUs;
    int64_t entryEndUs;
    double periodNs;
};

struct CatchupPath {
    bool composite = false;
    bool timelineDriven = false;
    bool nested = false;
    bool resyncing = false;
    bool monotonicPresentation = false;

    bool allowsSkip() const
    {
        return monotonicPresentation && !composite && !timelineDriven && !nested && !resyncing;
    }
};

class AvSyncController {
public:
    AvSyncController();
    AvSyncMode mode() const { return m_mode; }
    void setModeForTesting(AvSyncMode mode) { m_mode = mode; }
    void resetGuard(int64_t nowMonoNs) { m_guardStartMonoNs = nowMonoNs; }
    bool inStartupGuard(int64_t nowNs, const AudibleClockSnapshot &audio) const;

    bool shouldSkipNextFrame(const AudibleClockSnapshot &audio, int64_t nowNs,
                             const CatchupCandidate &frame, int skipped, int64_t elapsedNs,
                             double speed, bool sequenceActive, bool playing, bool walking) const;
    // Commit only after checking the actual successor (including VFR jumps).
    static bool canReplace(const CatchupCandidate &frame, int64_t nextUs, int64_t audioUs);
    void finishTick(int skipped, bool presented);

    // The snapshot must be evaluated at presentedMonoNs. Its consumption
    // count belongs to this generation only (maintained by AudibleClockTracker).
    int64_t computeAdjustment(const AudibleClockSnapshot &audio, int64_t presentedMonoNs,
                              int64_t presentedTimelineUs, double periodNs, bool wasOverrun,
                              double playbackSpeed, bool sequenceActive, bool playing,
                              bool walking, int skipped = 0) const;

private:
    bool eligible(const AudibleClockSnapshot &audio, int64_t nowNs, int64_t timelineUs,
                  double periodNs, double speed, bool sequenceActive, bool playing,
                  bool walking) const;
    bool m_skipCooldown = false;
    AvSyncMode m_mode = AvSyncMode::Soft;
    int64_t m_guardStartMonoNs = -1;
};

} // namespace playback
