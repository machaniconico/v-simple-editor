#include "AvSyncController.h"

#include <QByteArray>
#include <algorithm>
#include <cmath>

namespace playback {

AvSyncController::AvSyncController()
{
    const auto mode = qgetenv("VEDITOR_AV_SYNC").trimmed().toLower();
    if (qEnvironmentVariableIntValue("VEDITOR_FORCE_FRAME_INTERVAL") != 0 || mode == "off")
        m_mode = AvSyncMode::Off;
    else if (mode == "full")
        m_mode = AvSyncMode::Full;
}

bool AvSyncController::inStartupGuard(int64_t nowNs, const AudibleClockSnapshot &audio) const
{
    constexpr int64_t kStartupGuardNs = 200'000'000;
    return m_guardStartMonoNs < 0 || nowNs < m_guardStartMonoNs
        || nowNs - m_guardStartMonoNs < kStartupGuardNs
        || audio.confirmedConsumptionCount < 2;
}

bool AvSyncController::eligible(
    const AudibleClockSnapshot &audio, int64_t presentedMonoNs, int64_t presentedTimelineUs,
    double periodNs, double playbackSpeed, bool sequenceActive,
    bool playing, bool walking) const
{
    if (m_mode == AvSyncMode::Off || !sequenceActive || !playing || walking
        || !(std::abs(playbackSpeed - 1.0) < 1e-6)
        || inStartupGuard(presentedMonoNs, audio) || !audio.validForSync
        || audio.observedMonoNs > presentedMonoNs || presentedTimelineUs < 0
        || audio.audibleUs < 0 || !(periodNs > 0) || !std::isfinite(periodNs))
        return false;
    return true;
}

bool AvSyncController::shouldSkipNextFrame(
    const AudibleClockSnapshot &audio, int64_t nowNs, const CatchupCandidate &frame,
    int skipped, int64_t elapsedNs, double speed, bool sequenceActive, bool playing,
    bool walking) const
{
    if (m_mode != AvSyncMode::Full || m_skipCooldown || skipped >= 2
        || frame.previousUs < 0 || frame.timelineUs <= frame.previousUs
        || !eligible(audio, nowNs, frame.timelineUs, frame.periodNs, speed,
                     sequenceActive, playing, walking)
        || frame.entryEndUs <= frame.timelineUs || frame.periodNs > static_cast<double>(INT64_MAX)
        || (skipped && elapsedNs >= frame.periodNs / 2))
        return false;

    const int64_t stepUs = std::llround(frame.periodNs / 1000);
    const int64_t errorUs = audio.audibleUs - frame.timelineUs;
    // Enter above 1.5 frames. Once catching up, leave a positive residual.
    return stepUs > 0 && frame.entryEndUs - frame.timelineUs > 2 * stepUs
        && errorUs > (skipped ? stepUs : stepUs * 3 / 2);
}

bool AvSyncController::canReplace(const CatchupCandidate &frame, int64_t nextUs, int64_t audioUs)
{
    return nextUs > frame.timelineUs && nextUs < frame.entryEndUs && nextUs < audioUs;
}

void AvSyncController::finishTick(int skipped, bool presented)
{
    if (skipped || presented)
        m_skipCooldown = skipped > 0;
}

int64_t AvSyncController::computeAdjustment(
    const AudibleClockSnapshot &audio, int64_t presentedMonoNs, int64_t presentedTimelineUs,
    double periodNs, bool wasOverrun, double playbackSpeed, bool sequenceActive,
    bool playing, bool walking, int skipped) const
{
    if (!eligible(audio, presentedMonoNs, presentedTimelineUs, periodNs, playbackSpeed,
                  sequenceActive, playing, walking))
        return 0;

    const int64_t errorUs = audio.audibleUs - presentedTimelineUs;
    const double deadbandUs = std::max(10'000.0, std::floor(periodNs / 2000.0));
    const double excessUs = std::abs(errorUs) - deadbandUs;
    if (excessUs <= 0 || ((wasOverrun || skipped) && errorUs > 0))
        return 0;

    // Graduate from unity gain for the last 0.5 ms to a quarter of
    // additional error. This reaches the band without crossing its far edge.
    const double correctionUs = std::min(excessUs, 500.0 + (excessUs - 500.0) * 0.25);
    const double limitNs = std::min(2'000'000.0, std::floor(periodNs * 0.05));
    const auto adjustNs = static_cast<int64_t>(std::min(limitNs, correctionUs * 1000));
    return errorUs > 0 ? -adjustNs : adjustNs;
}

} // namespace playback
