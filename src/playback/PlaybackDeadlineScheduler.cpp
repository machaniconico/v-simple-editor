#include "PlaybackDeadlineScheduler.h"
#include "../SpeedRampData.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>

namespace playback {

int64_t PlaybackDeadlineScheduler::nowNs()
{
    using namespace std::chrono;
    return duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count();
}

void PlaybackDeadlineScheduler::invalidate()
{
    ++m_token;
    m_pending = m_active = false;
    m_lastSyncAdjustNs = 0;
    m_remainder = 0;
    m_fractionNs = m_stepFractionUs = 0;
    m_rampEndUs = -1;
}

void PlaybackDeadlineScheduler::reset(int64_t now)
{
    invalidate();
    m_deadlineNs = now;
    m_active = true;
}

void PlaybackDeadlineScheduler::rebaseAfterCatchup(int64_t now)
{
    if (!m_active || m_pending)
        return;
    // Preserve fractional CFR carry. Reconstruct the ramp grid from the
    // final display PTS on advanceSource instead of charging skipped holds.
    m_deadlineNs = now;
    m_rampEndUs = -1;
}

void PlaybackDeadlineScheduler::setClipBoundaryRate(int num, int den)
{
    m_fpsNum = num > 0 && den > 0 ? num : 30;
    m_fpsDen = num > 0 && den > 0 ? den : 1;
    m_rampEndUs = -1;
}

bool PlaybackDeadlineScheduler::consume(uint64_t token)
{
    if (!m_pending || token != m_token)
        return false;
    m_pending = false;
    return true;
}

void PlaybackDeadlineScheduler::carryFraction()
{
    m_fractionNs += static_cast<double>(m_remainder) / m_divisor;
    m_remainder = 0;
}

int PlaybackDeadlineScheduler::advanceFixed(int64_t now, double speed, const SyncAdjustment &sync)
{
    if (!m_active || m_pending || !(speed > 0))
        return -1;
    // Quarter multiples include all transport presets. Even INT_MAX * 4e9
    // fits int64_t. Only the remainder, never a frame count, accumulates.
    const double quarters = speed * 4;
    if (quarters > 1024 || quarters != std::floor(quarters))
        return advanceVariable(now, sourcePeriodNs() / speed, sync);

    const int64_t divisor = m_fpsNum * static_cast<int64_t>(quarters);
    if (divisor != m_divisor) {
        carryFraction();
        // Fold whole nanoseconds carried across repeated FPS changes.
        const auto whole = static_cast<int64_t>(m_fractionNs);
        m_deadlineNs += whole;
        m_fractionNs -= whole;
        m_divisor = divisor;
    }
    const int64_t numerator = 4'000'000'000LL * m_fpsDen;
    const int64_t total = numerator + m_remainder;
    m_remainder = total % divisor;
    return arm(now, total / divisor, static_cast<double>(numerator) / divisor, sync);
}

int PlaybackDeadlineScheduler::advanceVariable(int64_t now, double periodNs, const SyncAdjustment &sync)
{
    if (!m_active || m_pending || !(periodNs > 0) || !std::isfinite(periodNs))
        return -1;
    carryFraction();
    const double total = periodNs + m_fractionNs;
    const auto whole = static_cast<int64_t>(total);
    m_fractionNs = total - whole;
    return arm(now, whole, periodNs, sync);
}

bool PlaybackDeadlineScheduler::isSaneSourcePeriod(double periodNs) const
{
    const double nominal = sourcePeriodNs();
    // Screen recordings can hold a frame for several seconds.
    return periodNs >= nominal / 10 && periodNs <= std::max(10 * nominal, 5e9);
}

double PlaybackDeadlineScheduler::validatedFrameDurationNs(double durationNs) const
{
    return isSaneSourcePeriod(durationNs) ? durationNs : 0;
}

double PlaybackDeadlineScheduler::presentationPeriodNs(double deltaNs, double durationNs,
                                                        double tickNs, double previousPeriodNs) const
{
    // Adjacent timestamp ticks can alternate on CFR with a coarse time base.
    const double nominal = sourcePeriodNs();
    const double tolerance = std::max(tickNs, 1.0);
    if (isSaneSourcePeriod(durationNs)) {
        if (std::abs(durationNs - nominal) > tolerance)
            return durationNs;
        // The PTS delta spans the previous frame's hold. Trust the current
        // nominal duration when that hold already covered the delta.
        if (previousPeriodNs > 0 && std::abs(deltaNs - previousPeriodNs) <= tolerance)
            return 0.0;
    }
    if (isSaneSourcePeriod(deltaNs) && std::abs(deltaNs - nominal) > tolerance)
        return deltaNs;
    return 0.0;
}

int PlaybackDeadlineScheduler::advanceSource(int64_t now, double speed, double clipSpeed,
                                             int64_t sourceUs, int64_t clipInUs,
                                             const speedramp::SpeedRamp *ramp,
                                             double ptsPeriodNs, double rawFrameDurationNs,
                                             double tickNs, const SyncAdjustment &sync)
{
    if (!m_active || m_pending || !std::isfinite(speed) || speed == 0 || !(clipSpeed > 0))
        return -1;
    const bool reverse = speed < 0;
    speed = std::abs(speed);
    const double nominal = sourcePeriodNs();
    const bool usePts = isSaneSourcePeriod(ptsPeriodNs);
    const double period = usePts ? ptsPeriodNs : nominal;
    if (ramp && !ramp->isIdentity()) {
        const double explicitPeriodNs = usePts ? ptsPeriodNs
            : validatedFrameDurationNs(rawFrameDurationNs);
        const bool useCfr = explicitPeriodNs == 0 || std::abs(explicitPeriodNs - nominal) <= 1.0;
        const auto sourceGapUs = std::abs(sourceUs - m_rampSourceUs);
        const double tickUs = std::ceil(tickNs / 1000.0);
        const bool continuous = m_rampEndUs >= 0 && sourceGapUs <= 1;
        const bool quantized = m_rampEndUs >= 0 && !useCfr && sourceGapUs > 1
            && sourceGapUs <= tickUs && sourceGapUs < nominal / 2000.0;
        if (!continuous) {
            m_rampSourceUs = sourceUs;
            m_rampResidualNs = 0;
            // Recover the phase of a rounded CFR timestamp on the stream grid.
            if (useCfr) {
                const double sourceNs = sourceUs * 1000.0;
                const double gridNs = std::round(sourceNs / nominal) * nominal;
                if (std::llround(gridNs / 1000) == sourceUs)
                    m_rampResidualNs = gridNs - sourceNs;
            }
        }
        // Add only to the bounded residual so long clips retain sub-us precision.
        const double rampPeriodNs = useCfr ? nominal : explicitPeriodNs;
        const double stepNs = m_rampResidualNs + (reverse ? -rampPeriodNs : rampPeriodNs);
        const int64_t stepUs = std::llround(stepNs / 1000);
        m_rampResidualNs = stepNs - stepUs * 1000.0;
        m_rampSourceUs += stepUs;
        const auto mapSource = [&](int64_t ptsUs) {
            return ramp->clampedSourceToTimelineUs(std::max<int64_t>(0, ptsUs - clipInUs), clipSpeed);
        };
        // Share the previous mapped endpoint across quantization jitter as well.
        const bool shareEndpoint = continuous || quantized;
        const int64_t begin = shareEndpoint ? m_rampEndUs : mapSource(sourceUs);
        const int64_t end = mapSource(m_rampSourceUs);
        double endFractionUs = 0;
        if (!useCfr && m_rampResidualNs != 0) {
            // Interpolate the fractional endpoint between adjacent source microseconds.
            const int64_t neighbor = mapSource(m_rampSourceUs + (m_rampResidualNs > 0 ? 1 : -1));
            endFractionUs = (neighbor - end) * (std::abs(m_rampResidualNs) / 1000.0);
        }
        const double beginFractionUs = shareEndpoint ? m_rampEndFractionUs : 0;
        const double mappedUs = static_cast<double>(end - begin) + (endFractionUs - beginFractionUs);
        m_rampEndUs = end;
        m_rampEndFractionUs = endFractionUs;
        const double intervalUs = reverse ? -mappedUs : mappedUs;
        if (intervalUs > 0)
            return advanceVariable(now, intervalUs * 1000.0 / speed, sync);
    } else {
        m_rampEndUs = -1;
    }
    return usePts ? advanceVariable(now, period / (speed * clipSpeed), sync)
                  : advanceFixed(now, speed * clipSpeed, sync);
}

int64_t PlaybackDeadlineScheduler::timelineStepUs(double speed)
{
    const double step = sourcePeriodNs() * speed / 1000 + m_stepFractionUs;
    const auto whole = std::llround(step);
    m_stepFractionUs = step - whole;
    return std::max<int64_t>(1, whole);
}

int64_t PlaybackDeadlineScheduler::finalFrameSourceSpanUs(double lastFramePeriodNs) const
{
    const double nominal = sourcePeriodNs();
    const double effectiveSourcePeriodNs = isSaneSourcePeriod(lastFramePeriodNs)
        ? std::max(nominal, lastFramePeriodNs) : nominal;
    return static_cast<int64_t>(std::ceil(effectiveSourcePeriodNs / 1000.0));
}

int64_t PlaybackDeadlineScheduler::finalFrameEndSourceUs(int64_t currentPositionUs,
                                                        int64_t lastDecodedFramePtsUs,
                                                        double lastFramePeriodNs) const
{
    // Exact seeks can leave the playhead before the frame they decoded.
    const int64_t baseUs = lastDecodedFramePtsUs >= 0
        ? std::max(currentPositionUs, lastDecodedFramePtsUs) : currentPositionUs;
    return baseUs + finalFrameSourceSpanUs(lastFramePeriodNs);
}

bool PlaybackDeadlineScheduler::reachesClipEndAtEof(bool decoderEof,
                                                    int64_t projectedEndTimelineUs,
                                                    int64_t entryEndUs) const
{
    // Up to 2 us of source timestamp rounding maps to 20 us at 0.1x.
    constexpr int64_t kRoundingMarginUs = 20;
    return decoderEof && entryEndUs - projectedEndTimelineUs <= kRoundingMarginUs;
}

double PlaybackDeadlineScheduler::reprojectionSourceStepUs(double previousPeriodNs,
                                                           double incomingPtsDeltaNs) const
{
    double sourceStepUs = std::max<int64_t>(1, std::llround(sourcePeriodNs() / 1000));
    for (double periodNs : {previousPeriodNs, incomingPtsDeltaNs}) {
        if (isSaneSourcePeriod(periodNs))
            sourceStepUs = std::max(sourceStepUs, periodNs / 1000);
    }
    return sourceStepUs;
}

bool PlaybackDeadlineScheduler::acceptsReprojection(int64_t deltaUs, double clipSpeed,
                                                    double sourceStepUs,
                                                    int64_t mappedSpanUs) const
{
    const double speed = std::max(speedramp::SpeedRamp::kMinSpeed, clipSpeed);
    const auto nominalUs = std::max<int64_t>(1, std::llround(sourcePeriodNs() / 1000));
    const auto stepUs = static_cast<int64_t>(std::ceil(sourceStepUs / speed));
    const int64_t acceptUs = 2 * std::max({nominalUs, stepUs, mappedSpanUs});
    return deltaUs >= -acceptUs && deltaUs <= acceptUs;
}

int PlaybackDeadlineScheduler::arm(int64_t now, int64_t increment, double period, const SyncAdjustment &sync)
{
    m_pending = true;
    ++m_token;
    m_deadlineNs += increment;
    const bool overrun = m_deadlineNs < now;
    m_lastSyncAdjustNs = sync ? sync(period, overrun) : 0;
    // Keep the rational phase independent of sync. Never turn a short
    // remaining wait into an overrun or shorten the recovery floor.
    if (overrun || m_deadlineNs + m_lastSyncAdjustNs < now)
        m_lastSyncAdjustNs = 0;
    m_deadlineNs += m_lastSyncAdjustNs;
    const int64_t remaining = m_deadlineNs - now;
    if (remaining < 0) {
        if (-remaining > 2 * period) {
            m_deadlineNs = now;
            m_remainder = 0;
            m_fractionNs = 0;
        }
        return static_cast<int>(std::clamp(std::ceil(period * 0.75 / 1e6), 1.0,
                                           double(std::numeric_limits<int>::max())));
    }
    return static_cast<int>(std::min<int64_t>((remaining + 999'999) / 1'000'000,
                                              std::numeric_limits<int>::max()));
}

} // namespace playback
