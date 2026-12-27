#include "AudibleClockTracker.h"

#include <algorithm>
#include <limits>

namespace playback {
namespace {
constexpr int64_t frameBytes = 4;
constexpr int64_t toleranceUs = 20'000;
constexpr int64_t maxBytes = std::numeric_limits<int32_t>::max();

int64_t framesUs(int64_t frames)
{
    return frames / 48'000 * 1'000'000 + frames % 48'000 * 1'000'000 / 48'000;
}

AudibleClockSnapshot estimate(AudibleClockSnapshot s, int64_t now)
{
    s.validForSync = false;
    if (!s.confirmedConsumptionCount || now < s.observedMonoNs)
        return s;
    const auto elapsed = now - s.observedMonoNs;
    const auto delta = std::min(elapsed, AudibleClockTracker::maxStaleNs) / 1000;
    const auto advance = std::min(delta, s.ceilingUs - s.observedUs);
    s.audibleUs = std::max(s.audibleUs, s.observedUs + advance);
    s.validForSync = elapsed <= AudibleClockTracker::maxStaleNs && s.audibleUs < s.ceilingUs;
    return s;
}
} // namespace

int64_t AudibleClockTracker::position(int64_t frames) const
{
    return m_anchorUs + framesUs(frames);
}

void AudibleClockTracker::reset(int64_t targetUs)
{
    const auto generation = m_state.generation + 1;
    m_state = {};
    m_state.generation = generation;
    m_anchorUs = std::max<int64_t>(0, targetUs);
    m_written = 0;
    m_previousQueue = -1;
    m_oldFrames = 0;
    m_state.audibleUs = m_state.observedUs = m_state.ceilingUs = m_anchorUs;
    m_state.hasAudiblePosition = true;
    publish();
}

AudibleClockTracker::Action AudibleClockTracker::seek(
    int64_t targetUs, Seek kind, bool active, bool shortInterval)
{
    if (active && (kind == Seek::ContinuousBoundary || targetUs == writeUs()))
        return Action::Preserve;
    reset(targetUs);
    // The first subsequent observation measures the retained prefix directly.
    return active && kind == Seek::Scrub && shortInterval
        ? Action::RetainQueue : Action::ResetSink;
}

void AudibleClockTracker::invalidate(int64_t now)
{
    m_state = estimate(m_state, now);
    m_state.confirmedConsumptionCount = 0;
    m_previousQueue = -1;
    publish();
}

void AudibleClockTracker::pull(int64_t capacity, int64_t freeBytes, int64_t bytes,
                               int64_t now, Output output)
{
    if (output == Output::Stalled || bytes <= 0 || bytes > maxBytes || bytes % frameBytes != 0) {
        invalidate(now);
        return;
    }
    const auto returned = bytes / frameBytes;
    // Bound the conversion before multiplying, including extreme test inputs.
    constexpr auto limit = std::numeric_limits<int64_t>::max();
    if (m_written + returned > limit / 1'000'000 * 48'000
        || framesUs(m_written + returned) > limit - m_anchorUs) {
        invalidate(now);
        return;
    }
    m_written += returned;
    if (output != Output::Mapped || now < 0 || capacity <= 0 || capacity > maxBytes
        || freeBytes < bytes || freeBytes > capacity
        || capacity % frameBytes || freeBytes % frameBytes) {
        invalidate(now);
        return;
    }

    const auto before = (capacity - freeBytes) / frameBytes;
    const auto after = before + returned;
    const auto previous = m_previousQueue;
    if (previous >= 0 && (before > previous || now < m_previousNs)) {
        invalidate(now);
        return;
    }

    // FIFO: only the suffix written since the last discontinuity is trusted.
    // Draining exactly the old prefix is insufficient to confirm playback.
    const auto consumed = previous < 0 ? 0 : previous - before;
    const auto mappedConsumed = previous >= 0 && consumed > m_oldFrames;
    m_oldFrames = previous < 0 ? before : std::max<int64_t>(0, m_oldFrames - consumed);
    const auto elapsed = previous < 0 ? 0 : now - m_previousNs;
    m_previousNs = now;
    m_previousQueue = after;
    const auto prior = estimate(m_state, now);
    m_state.audibleUs = prior.audibleUs;
    m_state.ceilingUs = writeUs();
    if (m_oldFrames) {
        m_state.confirmedConsumptionCount = 0;
        publish();
        return;
    }

    const auto observed = position(m_written - after);
    const bool inconsistent = previous >= 0
        && (elapsed > maxStaleNs || framesUs(consumed) > elapsed / 1000 + toleranceUs
            || prior.audibleUs - observed > toleranceUs
            || elapsed / 1000 > framesUs(previous) + toleranceUs);
    auto &count = m_state.confirmedConsumptionCount;
    if (!mappedConsumed || inconsistent)
        count = 0;
    else if (count < std::numeric_limits<uint32_t>::max())
        ++count;

    m_state.observedMonoNs = now;
    m_state.observedUs = observed;
    m_state.hasAudiblePosition = true;
    // Keep a floor separate from the raw position so timing jitter cannot
    // accumulate as a positive bias across pulls.
    m_state.audibleUs = std::max(prior.audibleUs, observed);
    publish();
}

// Sequential consistency puts both sequence checks and all payload accesses
// in one total order. No plain field is concurrently read by the GUI.
static_assert(std::atomic<uint64_t>::is_always_lock_free
              && std::atomic<int64_t>::is_always_lock_free
              && std::atomic<uint32_t>::is_always_lock_free
              && std::atomic<bool>::is_always_lock_free);

void AudibleClockTracker::publish()
{
    ++m_sequence;
    m_floor = m_state.audibleUs;
    m_observed = m_state.observedUs;
    m_time = m_state.observedMonoNs;
    m_ceiling = m_state.ceilingUs;
    m_generation = m_state.generation;
    m_count = m_state.confirmedConsumptionCount;
    m_hasPosition = m_state.hasAudiblePosition;
    ++m_sequence;
}

AudibleClockSnapshot AudibleClockTracker::snapshot(int64_t now) const
{
    for (int attempt = 0; attempt < 8; ++attempt) {
        const auto seq = m_sequence.load();
        if (seq & 1) continue;
        AudibleClockSnapshot s;
        s.audibleUs = m_floor.load();
        s.observedUs = m_observed.load();
        s.observedMonoNs = m_time.load();
        s.ceilingUs = m_ceiling.load();
        s.generation = m_generation.load();
        s.confirmedConsumptionCount = m_count.load();
        s.hasAudiblePosition = m_hasPosition.load();
        if (seq == m_sequence.load()) return estimate(s, now);
    }
    return {};
}
} // namespace playback
