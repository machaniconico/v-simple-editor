#include "PlaybackStatsTracker.h"
#include "AudibleClockTracker.h"
#include <algorithm>

namespace playback {

void PlaybackStatsTracker::resetSession()
{
    m_frames.clear();
    m_ticks.clear();
    m_audio.clear();
    m_lastAvNs.reset();
    m_refresh.reset();
}

void PlaybackStatsTracker::recordPresented(int64_t nowNs)
{
    if (!m_frames.count || nowNs > m_frames.recent(0).ns)
        m_frames.add({nowNs});
}

void PlaybackStatsTracker::recordTick(int64_t nowNs, int64_t decodeNs, int64_t composeNs,
                                      int64_t totalNs, int skippedFrames, int decodeDivisor,
                                      int canvasDivisor, PathKind path, int width, int height)
{
    Tick tick{nowNs, decodeNs, composeNs, totalNs, std::max(0, skippedFrames),
              0, 1, PathKind::Direct, 0, 0};
    if (decodeDivisor > 0) {
        tick.decodeDivisor = decodeDivisor;
        tick.canvasDivisor = std::max(1, canvasDivisor);
        tick.path = path;
        tick.width = width;
        tick.height = height;
    } else if (m_ticks.count) {
        const auto &previous = m_ticks.recent(0);
        tick.decodeDivisor = previous.decodeDivisor;
        tick.canvasDivisor = previous.canvasDivisor;
        tick.path = previous.path;
        tick.width = previous.width;
        tick.height = previous.height;
    }
    m_ticks.add(tick);
}

void PlaybackStatsTracker::recordAvOffsetUs(int64_t nowNs, int64_t offsetUs, uint64_t generation)
{
    if (!acceptsAudio(nowNs, generation))
        return;
    if (!m_lastAvNs || generation > m_avGeneration) {
        invalidateAudio();
        m_avGeneration = generation;
    }
    m_lastAvNs = nowNs;
    m_audio.add({nowNs, offsetUs});
}

void PlaybackStatsTracker::recordInvalidAudio(int64_t nowNs, uint64_t generation)
{
    if (!acceptsAudio(nowNs, generation))
        return;
    m_avGeneration = generation;
    m_lastAvNs = nowNs;
    invalidateAudio();
}

void PlaybackStatsTracker::recordAudio(int64_t nowNs, int64_t videoUs,
                                       const AudibleClockSnapshot &audio)
{
    if (!audio.validForSync || !audio.hasAudiblePosition || audio.confirmedConsumptionCount < 2
        || videoUs < 0 || audio.audibleUs < 0
        || audio.observedMonoNs > nowNs
        || uint64_t(nowNs) - uint64_t(audio.observedMonoNs) > AudibleClockTracker::maxStaleNs) {
        recordInvalidAudio(nowNs, audio.generation);
        return;
    }
    recordAvOffsetUs(nowNs, audio.audibleUs - videoUs, audio.generation);
}

bool PlaybackStatsTracker::shouldRefreshHud(int64_t nowNs)
{
    if (m_refresh && (nowNs < *m_refresh || uint64_t(nowNs) - uint64_t(*m_refresh) < 250'000'000))
        return false;
    m_refresh = nowNs;
    return true;
}

PlaybackStatsTracker::Snapshot PlaybackStatsTracker::snapshot(int64_t nowNs) const
{
    Snapshot s;
    int64_t newest = 0, oldest = 0;
    int frames = 0;
    m_frames.visit(nowNs, [&](Presentation p) {
        if (!frames++)
            newest = p.ns;
        oldest = p.ns;
    });
    if (frames >= 2 && newest > oldest) {
        s.hasFps = true;
        s.fps = (frames - 1) * 1e9 / (newest - oldest);
    }

    // Sum only at refresh, in floating point so even 512 INT64_MAX values fit.
    struct Mean {
        double sum = 0;
        int count = 0;
        void duration(int64_t ns) {
            if (ns >= 0) {
                sum += ns;
                ++count;
            }
        }
        double ms() const { return count ? sum / count / 1e6 : -1; }
    } decode, compose, total;
    m_ticks.visit(nowNs, [&](const Tick &t) {
        if (!s.hasTick) {
            s.hasTick = true;
            s.path = t.path;
            s.decodeDivisor = t.decodeDivisor;
            s.canvasDivisor = t.canvasDivisor;
            s.width = t.width;
            s.height = t.height;
        }
        s.skipped += t.skipped;
        decode.duration(t.decode);
        compose.duration(t.compose);
        total.duration(t.total);
    });
    s.decodeMs = decode.ms();
    s.composeMs = compose.ms();
    s.totalMs = total.ms();
    int offsets = 0;
    m_audio.visit(nowNs, [&](Offset o) { s.avMs += o.us; ++offsets; });
    if (offsets) {
        s.hasAv = true;
        s.avMs /= offsets * 1000.0;
    }
    return s;
}

QString PlaybackStatsTracker::Snapshot::hudText(bool submit) const
{
    const auto missing = QStringLiteral("—");
    const auto number = [](double v) { return QString::number(v, 'f', 1); };
    const auto duration = [&](double v) { return v < 0 ? missing : number(v); };
    QString proxy = missing;
    if (hasTick && decodeDivisor > 0) {
        proxy = QStringLiteral("1/%1 ").arg(decodeDivisor);
        switch (path) {
        case PathKind::CPU: proxy += QStringLiteral("CPU 1/%1").arg(canvasDivisor); break;
        case PathKind::Direct: proxy += QStringLiteral("Direct"); break;
        case PathKind::GPU: proxy += QStringLiteral("GPU"); break;
        case PathKind::Cache: proxy += QStringLiteral("Cache"); break;
        }
        if (path != PathKind::CPU && width > 0 && height > 0)
            proxy += QStringLiteral(" %1x%2").arg(width).arg(height);
    }
    return QStringLiteral("%1FPS %2  skip %3\ndec %4  comp %5  total %6 ms\nA/V %7 ms  proxy %8")
        .arg(submit ? QStringLiteral("submit ") : QString(), hasFps ? number(fps) : missing)
        .arg(qlonglong(skipped))
        .arg(duration(decodeMs), duration(composeMs), duration(totalMs),
             hasAv ? (avMs > 0 ? QStringLiteral("+") : QString()) + number(avMs) : missing, proxy);
}

} // namespace playback
