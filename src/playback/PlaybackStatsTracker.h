#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <QString>

namespace playback {

struct AudibleClockSnapshot;

// GUI thread only. Independent rings keep swap, tick and audio lifetimes separate.
class PlaybackStatsTracker {
public:
    enum class PathKind { CPU, Direct, GPU, Cache };
    struct Snapshot {
        bool hasFps = false, hasAv = false, hasTick = false;
        double fps = 0, avMs = 0;
        // Negative durations mean the stage did not run.
        double decodeMs = -1, composeMs = -1, totalMs = -1;
        int64_t skipped = 0;
        int decodeDivisor = 1, canvasDivisor = 1;
        PathKind path = PathKind::Direct;
        int width = 0, height = 0;
        QString hudText(bool submit) const;
    };

    void recordPresented(int64_t nowNs);
    // A nonpositive decode divisor keeps the previous proxy, path and size.
    void recordTick(int64_t nowNs, int64_t decodeNs, int64_t composeNs, int64_t totalNs,
                    int skippedFrames, int decodeDivisor, int canvasDivisor, PathKind path,
                    int width = 0, int height = 0);
    void recordAvOffsetUs(int64_t nowNs, int64_t offsetUs, uint64_t audioGeneration);
    void recordAudio(int64_t nowNs, int64_t videoUs, const AudibleClockSnapshot &audio);
    void recordInvalidAudio(int64_t nowNs, uint64_t audioGeneration);
    bool hasNewAudioGeneration(uint64_t generation) const
    {
        return m_lastAvNs && generation > m_avGeneration;
    }
    void invalidateAudio() { m_audio.clear(); }
    bool shouldRefreshHud(int64_t nowNs);
    Snapshot snapshot(int64_t nowNs) const;
    void resetSession();

private:
    struct Presentation { int64_t ns; };
    struct Offset { int64_t ns, us; };
    struct Tick {
        int64_t ns, decode, compose, total;
        int skipped, decodeDivisor, canvasDivisor;
        PathKind path;
        int width, height;
    };
    template<class T> struct Ring {
        static constexpr unsigned capacity = 512;
        std::array<T, capacity> data;
        unsigned next = 0, count = 0;
        void clear() { next = count = 0; }
        const T &recent(unsigned i) const { return data[(next + capacity - 1 - i) % capacity]; }
        void add(T value) {
            if (count && value.ns < recent(0).ns)
                return;
            data[next] = value;
            next = (next + 1) % capacity;
            if (count < capacity)
                ++count;
        }
        template<class F> void visit(int64_t now, F accept) const {
            for (unsigned i = 0; i < count; ++i) {
                const auto &v = recent(i);
                if (v.ns > now)
                    continue;
                if (uint64_t(now) - uint64_t(v.ns) > 2'000'000'000ULL)
                    break;
                accept(v);
            }
        }
    };
    Ring<Presentation> m_frames;
    Ring<Tick> m_ticks;
    Ring<Offset> m_audio;
    uint64_t m_avGeneration = 0;
    std::optional<int64_t> m_lastAvNs;
    bool acceptsAudio(int64_t nowNs, uint64_t generation) const
    {
        return !m_lastAvNs || (generation >= m_avGeneration && nowNs >= *m_lastAvNs);
    }
    std::optional<int64_t> m_refresh;
};

} // namespace playback
