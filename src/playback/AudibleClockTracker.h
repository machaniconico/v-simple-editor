#pragma once

#include <atomic>
#include <cstdint>

namespace playback {

struct AudibleClockSnapshot {
    int64_t audibleUs = 0;
    int64_t observedUs = 0;
    int64_t observedMonoNs = 0;
    int64_t ceilingUs = 0;
    uint64_t generation = 0;
    uint32_t confirmedConsumptionCount = 0;
    bool validForSync = false;
    bool hasAudiblePosition = false;
};

// Single serialized writer (AudioMixer::m_controlMutex), arbitrary readers.
// PCM is 48 kHz stereo s16. All queue lengths internally are sample frames.
class AudibleClockTracker {
public:
    enum class Seek { Committed, ContinuousBoundary, Scrub };
    enum class Action { Preserve, RetainQueue, ResetSink };
    enum class Output { Mapped, Silence, Stalled };
    static constexpr int64_t maxStaleNs = 250'000'000;

    // Compare the ring head after late drops, before consuming this block.
    static bool isRingAlignedForSync(int64_t ringStartTlUs, int64_t cursorUs)
    {
        // Both clocks retain fractional frame time. Allow small seek residuals.
        constexpr uint64_t kMappedAlignmentToleranceUs = 100;
        // Unsigned subtraction also handles timestamps spanning INT64_MIN/MAX.
        const auto delta = ringStartTlUs >= cursorUs
            ? uint64_t(ringStartTlUs) - uint64_t(cursorUs)
            : uint64_t(cursorUs) - uint64_t(ringStartTlUs);
        return delta <= kMappedAlignmentToleranceUs;
    }

    static bool isMappedBlock(int64_t ringStartTlUs, int64_t cursorUs,
                              int64_t copiedBytes, int64_t requestedBytes)
    {
        return copiedBytes == requestedBytes && isRingAlignedForSync(ringStartTlUs, cursorUs);
    }

    // routeGain already accounts for mute/solo, fader and pre/post sends.
    // Ignore instantaneous fade and sample values, including zero crossings.
    static bool hasOutput(bool clipMuted, double routeGain, double volume, bool automated)
    {
        return !clipMuted && routeGain > 0.0 && (volume > 0.0 || automated);
    }

    void reset(int64_t targetUs);
    Action seek(int64_t targetUs, Seek kind, bool active, bool shortInterval);
    void invalidate(int64_t nowNs);
    // Unmapped silence advances the cursor except during decoder warmup.
    void pull(int64_t capacityBytes, int64_t freeBytes, int64_t returnedBytes,
              int64_t nowNs, Output output);
    int64_t writeUs() const { return position(m_written); } // writer only

    AudibleClockSnapshot snapshot(int64_t nowNs) const;

private:
    int64_t position(int64_t frames) const;
    void publish();

    int64_t m_anchorUs = 0;
    int64_t m_written = 0;
    int64_t m_previousQueue = -1;
    int64_t m_previousNs = 0;
    int64_t m_oldFrames = 0;
    AudibleClockSnapshot m_state;

    std::atomic<uint64_t> m_sequence{0}, m_generation{0};
    std::atomic<int64_t> m_floor{0}, m_observed{0}, m_time{0}, m_ceiling{0};
    std::atomic<uint32_t> m_count{0};
    std::atomic<bool> m_hasPosition{false};
};

} // namespace playback
