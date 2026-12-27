#pragma once

#include <cstdint>
#include <functional>

namespace speedramp { struct SpeedRamp; }

namespace playback {

// One outstanding single-shot timer. All timestamps are monotonic nanoseconds.
// Supplying now explicitly lets the same code run against a virtual clock.
class PlaybackDeadlineScheduler {
public:
    static int64_t nowNs();
    void reset(int64_t nowNs);
    void invalidate();
    // One rebase per discard batch, before the single display reservation.
    void rebaseAfterCatchup(int64_t nowNs);
    void pause() { invalidate(); }
    void setClipBoundaryRate(int fpsNum, int fpsDen);

    // Present the cut synchronously. Keep the running deadline and its
    // fractional carry, and leave the first step to the next timer firing.
    template<class Present>
    bool handoffClip(int num, int den, int64_t firstUs, int64_t &timelineUs, Present present)
    {
        setClipBoundaryRate(num, den);
        timelineUs = firstUs;
        return present();
    }

    // Evaluate once, after source mapping and before timer rounding.
    using SyncAdjustment = std::function<int64_t(double periodNs, bool overrun)>;
    int64_t lastSyncAdjustNs() const { return m_lastSyncAdjustNs; }

    // Return the delay in ms, or -1 if inactive or already scheduled.
    int advanceFixed(int64_t nowNs, double speed, const SyncAdjustment &sync = {});
    int advanceVariable(int64_t nowNs, double periodNs, const SyncAdjustment &sync = {});
    int advanceSource(int64_t nowNs, double playbackSpeed, double clipSpeed,
                      int64_t sourceUs, int64_t clipInUs, const speedramp::SpeedRamp *ramp,
                      double ptsPeriodNs = 0, double rawFrameDurationNs = 0,
                      double tickNs = 0.0, const SyncAdjustment &sync = {});
    int64_t timelineStepUs(double playbackSpeed);
    int64_t finalFrameSourceSpanUs(double lastFramePeriodNs) const;
    int64_t finalFrameEndSourceUs(int64_t currentPositionUs, int64_t lastDecodedFramePtsUs,
                                 double lastFramePeriodNs) const;
    bool reachesClipEndAtEof(bool decoderEof, int64_t projectedEndTimelineUs,
                             int64_t entryEndUs) const;
    double reprojectionSourceStepUs(double previousPeriodNs, double incomingPtsDeltaNs) const;
    bool acceptsReprojection(int64_t deltaUs, double clipSpeed, double sourceStepUs,
                             int64_t mappedSpanUs = 0) const;

    uint64_t token() const { return m_token; }
    bool consume(uint64_t token);
    int64_t deadlineNs() const { return m_deadlineNs; }
    // Zero selects the rational CFR path.
    double presentationPeriodNs(double deltaNs, double durationNs, double tickNs,
                                double previousPeriodNs = 0.0) const;
    double validatedFrameDurationNs(double durationNs) const;
    double sourcePeriodNs() const { return 1e9 * m_fpsDen / m_fpsNum; }

private:
    int arm(int64_t nowNs, int64_t incrementNs, double periodNs, const SyncAdjustment &sync);
    void carryFraction();
    bool isSaneSourcePeriod(double periodNs) const;

    int m_fpsNum = 30;
    int m_fpsDen = 1;
    bool m_active = false;
    bool m_pending = false;
    uint64_t m_token = 0;
    int64_t m_lastSyncAdjustNs = 0;
    int64_t m_deadlineNs = 0;
    int64_t m_remainder = 0;
    int64_t m_divisor = 1;
    double m_fractionNs = 0;
    double m_stepFractionUs = 0;
    int64_t m_rampEndUs = -1;
    double m_rampEndFractionUs = 0;
    int64_t m_rampSourceUs = 0;
    double m_rampResidualNs = 0;
};

} // namespace playback
