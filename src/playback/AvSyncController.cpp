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

int64_t AvSyncController::computeAdjustment(
    const AudibleClockSnapshot &audio, int64_t presentedMonoNs, int64_t presentedTimelineUs,
    double periodNs, bool wasOverrun, double playbackSpeed, bool sequenceActive,
    bool playing, bool walking) const
{
    if (m_mode == AvSyncMode::Off || !sequenceActive || !playing || walking
        || !(std::abs(playbackSpeed - 1.0) < 1e-6) || m_guardStartMonoNs < 0
        || presentedMonoNs < m_guardStartMonoNs
        || presentedMonoNs - m_guardStartMonoNs < 200'000'000
        || !audio.validForSync || audio.confirmedConsumptionCount < 2
        || audio.observedMonoNs > presentedMonoNs || presentedTimelineUs < 0
        || audio.audibleUs < 0 || !(periodNs > 0) || !std::isfinite(periodNs))
        return 0;

    // Both Soft and Full use timing alone in Phase 2C.
    const int64_t errorUs = audio.audibleUs - presentedTimelineUs;
    const double deadbandUs = std::max(10'000.0, std::floor(periodNs / 2000.0));
    const double excessUs = std::abs(errorUs) - deadbandUs;
    if (excessUs <= 0 || (wasOverrun && errorUs > 0))
        return 0;

    // Graduate from unity gain for the last 0.5 ms to a quarter of
    // additional error. This reaches the band without crossing its far edge.
    const double correctionUs = std::min(excessUs, 500.0 + (excessUs - 500.0) * 0.25);
    const double limitNs = std::min(2'000'000.0, std::floor(periodNs * 0.05));
    const auto adjustNs = static_cast<int64_t>(std::min(limitNs, correctionUs * 1000));
    return errorUs > 0 ? -adjustNs : adjustNs;
}

} // namespace playback
