#include "AudioExportMix.h"
#include "ExternalPluginChain.h"
#include "ExportDialog.h"
#include "RenderQueue.h"
#include "Timeline.h"
#include "libavcore/AudioExtract.h"
#include "playback/AudioPan.h"
#include <QCoreApplication>
#include <QDateTime>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QProcess>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QThread>
#include <algorithm>
#include <atomic>
#include <cmath>

namespace audiofxexport {
// Thread-local instrumentation: export tests cannot alter another worker.
thread_local bool masterEqBypass = false;
thread_local quint64 masterEqPasses = 0;
void setMasterEqBypassForTest(bool bypass)
{
    masterEqBypass = bypass;
    masterEqPasses = 0;
}
quint64 masterEqPassesForTest() { return masterEqPasses; }
} // namespace audiofxexport

namespace {
std::atomic<int> s_buildMixPlanGuiThreadCalls{0};
std::atomic<int> s_buildMixPlanOtherThreadCalls{0};

// One point of mergeDuckingEnvelope's working list. rawGain is a ducking point's own gain
// before the existing envelope is evaluated at it; a merge across the sources reads it.
struct DuckMergePoint {
    double time = 0.0;
    double gain = 1.0;
    double rawGain = 1.0;
    bool fromDucking = false;
};

QString volumeExpressionForEntry(const PlaybackEntry &entry)
{
    QVector<AudioGainPoint> env = audioexport::sortedDedupedEnvelope(entry.volumeEnvelope);
    if (env.isEmpty())
        return audioexport::ffmpegNumber(audio::clampClipGain(entry.volume));

    auto linearExpr = [](const AudioGainPoint &a,
                         const AudioGainPoint &b) {
        const double span = b.time - a.time;
        if (span <= 0.000001)
            return audioexport::ffmpegNumber(b.gain);
        return QStringLiteral("(%1+(%2-%1)*(t-%3)/%4)")
            .arg(audioexport::ffmpegNumber(a.gain),
                 audioexport::ffmpegNumber(b.gain),
                 audioexport::ffmpegNumber(a.time),
                 audioexport::ffmpegNumber(span));
    };

    QString expr = audioexport::ffmpegNumber(env.last().gain);
    for (int i = env.size() - 2; i >= 0; --i) {
        const QString segment = linearExpr(env[i], env[i + 1]);
        expr = QStringLiteral("if(lt(t,%1),%2,%3)")
            .arg(audioexport::ffmpegNumber(env[i + 1].time), segment, expr);
    }
    expr = QStringLiteral("if(lt(t,%1),%2,%3)")
        .arg(audioexport::ffmpegNumber(env.first().time),
             audioexport::ffmpegNumber(env.first().gain),
             expr);
    return expr;
}

QString cubicFadeExpression(const QString &progress, TransitionEasing easing)
{
    // The progress is clamped before applying the same cubic curves as applyEasing().
    switch (easing) {
    case TransitionEasing::EaseIn:
        return QStringLiteral("pow(%1,3)").arg(progress);
    case TransitionEasing::EaseOut:
        return QStringLiteral("1-pow(1-%1,3)").arg(progress);
    case TransitionEasing::EaseInOut:
        return QStringLiteral("if(lt(%1,0.5),4*pow(%1,3),1-4*pow(1-%1,3))").arg(progress);
    case TransitionEasing::Linear:
        return progress;
    }
    return progress;
}

struct EntryVolumeAndFades {
    QString volumeExpression;
    TransitionType leadInType;
    TransitionType trailOutType;

    void adjustFadeFrameSize(QString &chain, const PlaybackEntry &entry) const
    {
        // Only fades folded into volume need finer timestamps. At 48 kHz,
        // eval=frame then holds gain for 1.33 ms instead of up to 85 ms.
        if (leadInType != entry.leadInType || trailOutType != entry.trailOutType)
            chain.replace(QStringLiteral("volume='"), QStringLiteral("asetnsamples=n=64:p=0,volume='"));
    }
};

EntryVolumeAndFades entryVolumeAndFades(const PlaybackEntry &entry, double clipDuration)
{
    EntryVolumeAndFades result{volumeExpressionForEntry(entry), entry.leadInType, entry.trailOutType};
    // PostFx single-quotes the whole volume expression and sets eval=frame.
    // Function argument commas go inside those quotes without backslashes.
    if (entry.leadInType == TransitionType::FadeIn && entry.leadInEasing != TransitionEasing::Linear
        && std::isfinite(entry.leadInDuration) && entry.leadInDuration > 0.0) {
        const QString progress = QStringLiteral("clip(t/%1,0,1)")
            .arg(QString::number(entry.leadInDuration, 'g', 15));
        result.volumeExpression = QStringLiteral("(%1)*(%2)")
            .arg(result.volumeExpression, cubicFadeExpression(progress, entry.leadInEasing));
        result.leadInType = TransitionType::None;
    }
    if (entry.trailOutType == TransitionType::FadeOut && entry.trailOutEasing != TransitionEasing::Linear
        && std::isfinite(entry.trailOutDuration) && entry.trailOutDuration > 0.0) {
        const QString progress = QStringLiteral("clip((%1-t)/%2,0,1)")
            .arg(QString::number(clipDuration, 'g', 15), QString::number(entry.trailOutDuration, 'g', 15));
        result.volumeExpression = QStringLiteral("(%1)*(%2)")
            .arg(result.volumeExpression, cubicFadeExpression(progress, entry.trailOutEasing));
        result.trailOutType = TransitionType::None;
    }
    return result;
}

QString exportAudioFilterChainForEntry(int inputIndex,
                                       const PlaybackEntry &entry,
                                       AudioChannelMode channelMode,
                                       bool reversed,
                                       double rampFactor)
{
    const int delayMs = qMax(0, qRound(entry.timelineStart * 1000.0));
    const QString clipIn = audioexport::ffmpegNumber(entry.clipIn);
    const QString clipOut = audioexport::ffmpegNumber(entry.clipOut);
    const double timelineLength = entry.timelineEnd - entry.timelineStart;
    const double clipDuration = exportAudioMixEntryClipDuration(clipIn.toDouble(), clipOut.toDouble(),
        entry.speed, reversed, rampFactor, timelineLength);
    const auto fades = entryVolumeAndFades(entry, clipDuration);
    QString chain = buildExportAudioMixEntryFilterChain(
        inputIndex,
        clipIn,
        clipOut,
        delayMs,
        fades.volumeExpression,
        channelMode,
        reversed,
        entry.speed,
        fades.leadInType,
        entry.leadInDuration,
        fades.trailOutType,
        entry.trailOutDuration,
        rampFactor,
        timelineLength);
    fades.adjustFadeFrameSize(chain, entry);
    return chain;
}

// The track-FX path's clip wav (PreFx) and post-DSP (PostFx) chains of plan entry i.
QString trackFxPreChain(const audioexport::MixPlan &plan, int i)
{
    const PlaybackEntry &entry = plan.entries[i];
    return buildExportAudioMixEntryPreFxFilterChain(0,
        audioexport::ffmpegNumber(entry.clipIn), audioexport::ffmpegNumber(entry.clipOut),
        plan.channelModes.value(i, AudioChannelMode::Stereo), plan.reversed.value(i, false),
        entry.speed, plan.rampFactors.value(i, 1.0), entry.timelineEnd - entry.timelineStart);
}

QString trackFxPostChain(const audioexport::MixPlan &plan, int i)
{
    const PlaybackEntry &entry = plan.entries[i];
    const double rampFactor = plan.rampFactors.value(i, 1.0);
    const bool reversed = plan.reversed.value(i, false);
    const double timelineLength = entry.timelineEnd - entry.timelineStart;
    const bool fixedPointFades = !reversed && std::isfinite(rampFactor) && rampFactor > 0.0
        && std::abs(rampFactor - 1.0) > 1e-9
        && std::isfinite(timelineLength) && timelineLength > 0.0;
    const double clipDuration = exportAudioMixEntryClipDuration(entry.clipIn, entry.clipOut,
        entry.speed, reversed, rampFactor, timelineLength);
    const auto fades = entryVolumeAndFades(entry, clipDuration);
    QString chain = buildExportAudioMixEntryPostFxFilterChain(i,
        qMax(0, qRound(entry.timelineStart * 1000.0)),
        fades.volumeExpression, clipDuration,
        fades.leadInType, entry.leadInDuration, fades.trailOutType, entry.trailOutDuration,
        fixedPointFades);
    fades.adjustFadeFrameSize(chain, entry);
    return chain;
}
} // namespace

double audioexport::exportAudioRampFactor(const ClipInfo &clip, bool reversed, double entrySpeed,
                                          bool envForce, bool *nonConstant)
{
    if (nonConstant)
        *nonConstant = false;
    if (reversed || clip.isSequenceReference()
        || !resolveAudioAtempoEnabled(envForce, clip.atempoEnabled))
        return 1.0;
    const double uniform = entrySpeed > 0.0 ? entrySpeed : 1.0;
    if (clip.speedRamp.isIdentity()) {
        // Wave 25 (B5): forward uniform-speed clips (no ramp or identity ramp)
        // with atempo enabled resample by their uniform speed and cut at timeline
        // length so audio does not spill into the following clip.
        const double factor = qBound(speedramp::SpeedRamp::kMinSpeed, uniform,
                                     speedramp::SpeedRamp::kMaxSpeed);
        return std::abs(factor - 1.0) <= 1e-9 ? 1.0 : factor;
    }
    const auto &keys = clip.speedRamp.keyframes;
    if (keys.isEmpty())
        return 1.0;
    // A project-loaded ramp whose first key starts after clip time 0 holds source 0 before
    // that key (SpeedRamp::timelineToSourceUs), so speed is not constant from timeline 0.
    if (keys.first().clipTimeUs != 0) {
        if (nonConstant)
            *nonConstant = true;
        return 1.0;
    }
    for (const auto &key : keys) {
        if (std::abs(key.speed - keys.first().speed) > 1e-9) {
            if (nonConstant)
                *nonConstant = true;
            return 1.0;
        }
    }
    // AudioMixer readData: speedMul = ramp slope x entry speed, bounded to the ramp range.
    const double factor = qBound(speedramp::SpeedRamp::kMinSpeed, keys.first().speed * uniform,
                                 speedramp::SpeedRamp::kMaxSpeed);
    return std::abs(factor - 1.0) <= 1e-9 ? 1.0 : factor;
}

bool audioexport::exportAudioHasVariableRamp(const ClipInfo &clip, bool reversed,
                                             double entrySpeed, bool envForce)
{
    bool nonConstant = false;
    exportAudioRampFactor(clip, reversed, entrySpeed, envForce, &nonConstant);
    return nonConstant;
}

double audioexport::variableRampSourceTimeSec(double timelineLocalSec, double entrySpeed,
                                              const speedramp::SpeedRamp &ramp)
{
    if (!std::isfinite(timelineLocalSec) || timelineLocalSec <= 0.0)
        return 0.0;
    const double uniSpeed = (std::isfinite(entrySpeed) && entrySpeed > 0.0) ? entrySpeed : 1.0;
    const qint64 localUs = qRound64(timelineLocalSec * 1000000.0);
    return static_cast<double>(ramp.clampedTimelineToSourceUs(localUs, uniSpeed)) / 1000000.0;
}

bool audioexport::resampleVariableSpeedRamp(const std::vector<float> &srcInterleaved,
                                            int sampleRate, int channels,
                                            double entrySpeed,
                                            const speedramp::SpeedRamp &ramp,
                                            double timelineLengthSec,
                                            std::vector<float> &outInterleaved)
{
    if (sampleRate <= 0 || channels < 1 || !std::isfinite(timelineLengthSec)
        || timelineLengthSec <= 0.0 || srcInterleaved.empty())
        return false;

    const size_t srcFrames = srcInterleaved.size() / static_cast<size_t>(channels);
    if (srcFrames == 0)
        return false;

    const qint64 outFrames = qMax<qint64>(1, qRound64(timelineLengthSec * static_cast<double>(sampleRate)));
    outInterleaved.assign(static_cast<size_t>(outFrames) * static_cast<size_t>(channels), 0.0f);

    const double invSr = 1.0 / static_cast<double>(sampleRate);
    const double srD = static_cast<double>(sampleRate);
    const double maxSrcFrame = static_cast<double>(srcFrames - 1);
    // 2 ms cosine taper at the very end of the source buffer to avoid a click
    // if a fast ramp exhausts the source before timelineLengthSec.
    const double fadeFrames = std::min(static_cast<double>(srcFrames) * 0.25,
                                       std::max(1.0, 0.002 * srD));
    const double fadeStartFrame = maxSrcFrame - fadeFrames;

    auto sampleAt = [&](qint64 idx, int ch) -> double {
        const qint64 clamped = qBound<qint64>(0, idx, static_cast<qint64>(srcFrames) - 1);
        return static_cast<double>(srcInterleaved[static_cast<size_t>(clamped) * static_cast<size_t>(channels) + static_cast<size_t>(ch)]);
    };

    for (qint64 k = 0; k < outFrames; ++k) {
        const double tSec = static_cast<double>(k) * invSr;
        const double srcSec = variableRampSourceTimeSec(tSec, entrySpeed, ramp);
        const double srcPos = srcSec * srD;
        if (srcPos < 0.0 || srcPos > maxSrcFrame)
            continue; // silence after source exhaustion

        const qint64 i1 = static_cast<qint64>(std::floor(srcPos));
        const double frac = srcPos - static_cast<double>(i1);
        const double f2 = frac * frac;
        const double f3 = f2 * frac;

        double endTaper = 1.0;
        if (fadeFrames > 0.0 && srcPos > fadeStartFrame) {
            const double u = std::clamp((srcPos - fadeStartFrame) / fadeFrames, 0.0, 1.0);
            endTaper = 0.5 * (1.0 + std::cos(3.14159265358979323846 * u));
        }

        const size_t outBase = static_cast<size_t>(k) * static_cast<size_t>(channels);
        for (int ch = 0; ch < channels; ++ch) {
            // 4-point Catmull-Rom cubic interpolation
            const double p0 = sampleAt(i1 - 1, ch);
            const double p1 = sampleAt(i1,     ch);
            const double p2 = sampleAt(i1 + 1, ch);
            const double p3 = sampleAt(i1 + 2, ch);
            const double y = 0.5 * ((2.0 * p1)
                + (-p0 + p2) * frac
                + (2.0 * p0 - 5.0 * p1 + 4.0 * p2 - p3) * f2
                + (-p0 + 3.0 * p1 - 3.0 * p2 + p3) * f3);
            outInterleaved[outBase + static_cast<size_t>(ch)] =
                static_cast<float>(std::clamp(y * endTaper, -1.0, 1.0));
        }
    }
    return true;
}

QString audioexport::singleChainForTest(const MixPlan &plan, int index)
{
    if (index < 0 || index >= plan.entries.size())
        return {};
    return exportAudioFilterChainForEntry(index, plan.entries[index],
        plan.channelModes.value(index, AudioChannelMode::Stereo),
        plan.reversed.value(index, false), plan.rampFactors.value(index, 1.0));
}

QString audioexport::trackFxPreChainForTest(const MixPlan &plan, int index)
{
    return index >= 0 && index < plan.entries.size() ? trackFxPreChain(plan, index) : QString();
}

QString audioexport::trackFxPostChainForTest(const MixPlan &plan, int index)
{
    return index >= 0 && index < plan.entries.size() ? trackFxPostChain(plan, index) : QString();
}

QString audioexport::findFfmpegBinary()
{
    QString path = QStandardPaths::findExecutable(QStringLiteral("ffmpeg"));
    if (!path.isEmpty())
        return path;

    const QStringList searchPaths = {
        QStringLiteral("/usr/local/bin"),
        QStringLiteral("/opt/homebrew/bin"),
        QStringLiteral("/usr/bin")
    };
    return QStandardPaths::findExecutable(QStringLiteral("ffmpeg"), searchPaths);
}

QString audioexport::ffmpegNumber(double value)
{
    if (!std::isfinite(value))
        value = 0.0;
    return QString::number(value, 'f', 6);
}

QVector<AudioGainPoint> audioexport::sortedDedupedEnvelope(QVector<AudioGainPoint> env)
{
    // Stable: equal times keep their authored order, as the preview reads them.
    std::stable_sort(env.begin(), env.end(),
                     [](const AudioGainPoint &a, const AudioGainPoint &b) {
                         return a.time < b.time;
                     });
    QVector<AudioGainPoint> out;
    out.reserve(env.size());
    for (const AudioGainPoint &point : env) {
        AudioGainPoint p;
        p.time = qMax(0.0, point.time);
        p.gain = audio::clampClipGain(point.gain);
        // The preview (audio::evaluateVolumeEnvelope) interpolates every point,
        // so a fast ramp and a step stay. Only the middle of a run at one instant
        // (within ffmpegNumber's resolution) is dropped: the run's first gain is
        // what the preview reaches it with, the last what it leaves it with.
        const int n = out.size();
        if (n >= 2 && p.time - out[n - 2].time <= 0.000001)
            out.last() = p;
        else
            out.append(p);
    }
    return out;
}

QVector<AudioGainPoint> audioexport::mergeDuckingEnvelope(const QVector<AudioGainPoint> &existing,
                                                          const QVector<AudioGainPoint> &ducking,
                                                          double fallbackGain)
{
    if (ducking.isEmpty())
        return existing;
    if (existing.isEmpty())
        return ducking;

    const double base = audio::clampClipGain(fallbackGain);
    const double duckFirst = ducking.first().time;
    const double duckLast = ducking.last().time;
    auto duckAt = [&](double t) {
        if (t < duckFirst || t > duckLast)
            return base;
        return audio::evaluateVolumeEnvelope(ducking, t, base);
    };

    // Existing points come first, so the stable sort keeps them ahead of a ducking point at
    // the same time and keeps an authored same-time run in order.
    QVector<DuckMergePoint> points;
    points.reserve(existing.size() + ducking.size());
    for (const AudioGainPoint &point : existing) {
        DuckMergePoint p;
        p.time = qMax(0.0, point.time);
        p.gain = audio::clampClipGain(qMin(point.gain, duckAt(point.time)));
        points.append(p);
    }
    for (const AudioGainPoint &point : ducking) {
        const double existingGain = audio::evaluateVolumeEnvelope(existing,
                                                                  point.time,
                                                                  fallbackGain);
        DuckMergePoint p;
        p.time = qMax(0.0, point.time);
        p.gain = audio::clampClipGain(qMin(existingGain, point.gain));
        p.rawGain = audio::clampClipGain(point.gain);
        p.fromDucking = true;
        points.append(p);
    }
    std::stable_sort(points.begin(), points.end(),
                     [](const DuckMergePoint &a, const DuckMergePoint &b) {
                         return a.time < b.time;
                     });

    QVector<DuckMergePoint> out;
    out.reserve(points.size());
    for (const DuckMergePoint &p : points) {
        const int n = out.size();
        if (n >= 1 && out[n - 1].fromDucking != p.fromDucking
            && std::abs(out[n - 1].time - p.time) <= 0.001) {
            // Across the sources, within 1 ms: one point. The ducking side gives its raw
            // gain, not the value interpolated on the existing envelope, which would sink
            // a little further on every re-apply near a ramp.
            DuckMergePoint &last = out[n - 1];
            const double existingGain = last.fromDucking ? p.gain : last.gain;
            const double duckGain = last.fromDucking ? last.rawGain : p.rawGain;
            last.gain = qMin(existingGain, duckGain);
            last.fromDucking = false;
        } else if (n >= 2 && out[n - 1].fromDucking == p.fromDucking
                   && out[n - 2].fromDucking == p.fromDucking
                   && p.time - out[n - 2].time <= 0.000001) {
            // Same source, same instant: sortedDedupedEnvelope's rule, first and last stay.
            out[n - 1] = p;
        } else {
            out.append(p);
        }
    }

    QVector<AudioGainPoint> merged;
    merged.reserve(out.size());
    for (const DuckMergePoint &p : out)
        merged.append({p.time, p.gain});
    return merged;
}

QString audioexport::nextExportAudioMixPath()
{
    // Called from the GUI thread (buildMixPlan) and prepareJobAsync's worker (measureAndConvert).
    static std::atomic<int> serial{0};
    const QString dirPath = QDir::tempPath()
        + QStringLiteral("/v-simple-editor-audio-mix");
    QDir().mkpath(dirPath);
    return dirPath
        + QStringLiteral("/ducking_mix_%1_%2.m4a")
              .arg(QDateTime::currentMSecsSinceEpoch())
              .arg(++serial);
}

bool audioexport::runFfmpegForAudioMix(const QStringList &args, QString *error)
{
    const QString ffmpeg = findFfmpegBinary();
    if (ffmpeg.isEmpty()) {
        if (error)
            *error = QStringLiteral("ffmpeg が見つからないため、ダッキング済み audio mix を作成できません。");
        return false;
    }

    QProcess process;
    process.start(ffmpeg, args);
    if (!process.waitForStarted(5000)) {
        if (error)
            *error = QStringLiteral("ffmpeg を起動できませんでした。");
        return false;
    }
    process.waitForFinished(-1);
    if (process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0) {
        if (error) {
            *error = QStringLiteral("audio mix の作成に失敗しました。\n%1")
                .arg(QString::fromUtf8(process.readAllStandardError()));
        }
        return false;
    }
    return true;
}

int audioexport::buildMixPlanGuiThreadCallsForTest() { return s_buildMixPlanGuiThreadCalls.load(); }
int audioexport::buildMixPlanOtherThreadCallsForTest() { return s_buildMixPlanOtherThreadCalls.load(); }

audioexport::MixPlan audioexport::buildMixPlan(Timeline *timeline, AudioMixer *mixer,
                                               const MixOptions &options)
{
    const QCoreApplication *app = QCoreApplication::instance();
    if (app && QThread::currentThread() == app->thread()) ++s_buildMixPlanGuiThreadCalls;
    else ++s_buildMixPlanOtherThreadCalls;
    MixPlan plan;
    if (!timeline) {
        plan.passthrough = true;
        return plan;
    }
    if (mixer) {
        plan.masterChain = mixer->masterChain();
        const audiobus::AudioBusRouting routing = mixer->busRouting();
        plan.surroundState = mixer->surroundState();
        for (int track = 0; track < timeline->audioTracks().size(); ++track) {
            const trackfx::Chain chain = mixer->trackChain(track);
            plan.trackChains.insert(track, chain);
            plan.legacyEqConfigs.insert(track, mixer->trackEqConfig(track));
            plan.legacyEqCoeffs.insert(track, mixer->trackEqCoeffs(track));
            plan.legacyEqEnabled.insert(track, mixer->trackEqEnabled(track));
            plan.trackGains.insert(track, mixer->trackGain(track));
            plan.trackPans.insert(track, mixer->trackPan(track));
            // MIXER-DOCK: non-unity gain needs the existing post-DSP gain path,
            // including when no track effect is enabled.
            plan.useTrackFx = plan.useTrackFx || mixer->trackGain(track) != 1.0;
            plan.useTrackFx = plan.useTrackFx || mixer->trackPan(track) != 0.0;
            // US-1122: a bus gain / mute / solo or an AUX send scales the track on the DSP path.
            const audiobus::RouteGains route = routing.resolveTrackRouteGains(track);
            plan.routeGains.insert(track, route);
            plan.useTrackFx = plan.useTrackFx || !route.isIdentity();
            plan.useTrackFx = plan.useTrackFx || chain.eqEnabled || chain.compEnabled
                || chain.reverbEnabled || chain.nrEnabled || chain.deesser.enabled
                || chain.multibandComp.enabled
                || (plan.legacyEqEnabled.value(track) && !plan.legacyEqConfigs.value(track).isDefault())
                || !plan.surroundState.paramsForTrack(track).isDefault()
                || extplugin::ExternalPluginChainManager::instance().hasVst3ForTrack(track);
        }
    }
    // Track solo (same rule as the live mixer's trackAudible): with any audio track
    // soloed only soloed tracks sound. Mute is dropped earlier by entry.audioMuted.
    bool anyTrackSolo = false;
    for (const TimelineTrack *audioTrack : timeline->audioTracks())
        anyTrackSolo = anyTrackSolo || (audioTrack && audioTrack->isSolo());
    const auto trackAudible = [&](int track) {
        const QVector<TimelineTrack *> &tracks = timeline->audioTracks();
        return !anyTrackSolo || (track >= 0 && track < tracks.size() && tracks[track] && tracks[track]->isSolo());
    };
    // A solo changes which clips sound, so the source audio can not be muxed as is.
    plan.useTrackFx = plan.useTrackFx || anyTrackSolo;
    const QVector<PlaybackEntry> entries = timeline->computeAudioPlaybackSequence();
    // Any un-muted clip EQ needs the DSP path (and rules out passthrough).
    for (const PlaybackEntry &entry : entries)
        plan.useTrackFx = plan.useTrackFx || (entry.clipEqEnabled && !entry.audioMuted);
    // A clip pan has no passthrough / legacy-chain equivalent: it needs the DSP path's pan=.
    for (const PlaybackEntry &entry : entries)
        plan.useTrackFx = plan.useTrackFx || (entry.pan != 0.0 && !entry.audioMuted);
    plan.useMasterEq = (plan.masterChain.eqEnabled || plan.masterChain.deesser.enabled
                        || plan.masterChain.multibandComp.enabled)
        && !audiofxexport::masterEqBypass;
    const QVector<bool> reversedFlags =
        audioReversedFlagsForPlaybackEntries(entries);
    const bool atempoEnvForce = audioAtempoEnvForce();
    // The clip the preview mixer reads the ramp and the atempo flag from.
    const QVector<TimelineTrack *> &audioTracks = timeline->audioTracks();
    const auto rampFactorOf = [&](int entryIndex, bool *nonConstant) {
        const PlaybackEntry &entry = entries[entryIndex];
        if (nonConstant)
            *nonConstant = false;
        if (entry.sourceTrack < 0 || entry.sourceTrack >= audioTracks.size()
            || !audioTracks[entry.sourceTrack]
            || entry.sourceClipIndex < 0
            || entry.sourceClipIndex >= audioTracks[entry.sourceTrack]->clips().size())
            return 1.0;
        return exportAudioRampFactor(
            audioTracks[entry.sourceTrack]->clips()[entry.sourceClipIndex],
            reversedFlags.value(entryIndex, false), entry.speed, atempoEnvForce, nonConstant);
    };
    // Wave 37: variable (non-constant) speed ramps with atempo enabled are resampled
    // in C++ float PCM on the track-FX path rather than falling back to 1x passthrough.
    for (int entryIndex = 0; entryIndex < entries.size(); ++entryIndex) {
        const PlaybackEntry &entry = entries[entryIndex];
        if (entry.audioMuted || !trackAudible(entry.sourceTrack)
            || entry.timelineEnd <= entry.timelineStart || entry.clipOut <= entry.clipIn
            || !QFileInfo::exists(entry.filePath))
            continue;
        bool nonConstant = false;
        rampFactorOf(entryIndex, &nonConstant);
        if (nonConstant)
            plan.useTrackFx = true;
    }
    if (options.forcedOutputPath.isEmpty() && !plan.useTrackFx && !plan.useMasterEq
        && loudnessauto::timelineAudioMatchesPassthrough(timeline)) {
        plan.passthrough = true;
        return plan;
    }

    plan.renderInPlace = !options.forcedOutputPath.isEmpty();
    plan.durationSeconds = qMax(0.001, plan.renderInPlace
        ? options.forcedDurationSeconds : timeline->totalDuration());
    plan.outputPath = options.forcedOutputPath.isEmpty()
        ? nextExportAudioMixPath() : options.forcedOutputPath;
    plan.audioKbps = options.audioKbps;

    plan.entries.reserve(entries.size());
    plan.reversed.reserve(entries.size());
    plan.rampFactors.reserve(entries.size());
    plan.variableRamps.reserve(entries.size());
    plan.channelModes.reserve(entries.size());
    for (int entryIndex = 0; entryIndex < entries.size(); ++entryIndex) {
        const PlaybackEntry &entry = entries[entryIndex];
        if (entry.audioMuted)
            continue;
        if (!trackAudible(entry.sourceTrack))
            continue;
        if (entry.timelineEnd <= entry.timelineStart)
            continue;
        if (entry.clipOut <= entry.clipIn)
            continue;
        if (!QFileInfo::exists(entry.filePath))
            continue;
        const bool reversed = reversedFlags.value(entryIndex, false);
        if (reversed && entry.clipOut - entry.clipIn > 10.0 * 60.0) {
            qWarning().noquote()
                << QStringLiteral("音声の逆再生クリップが10分の上限を超えたため、書き出しでは無音にします: %1")
                       .arg(entry.filePath);
            continue;
        }
        bool nonConstant = false;
        const double rampFactor = rampFactorOf(entryIndex, &nonConstant);
        speedramp::SpeedRamp varRamp;
        if (nonConstant
            && entry.sourceTrack >= 0 && entry.sourceTrack < audioTracks.size()
            && audioTracks[entry.sourceTrack]
            && entry.sourceClipIndex >= 0
            && entry.sourceClipIndex < audioTracks[entry.sourceTrack]->clips().size()) {
            varRamp = audioTracks[entry.sourceTrack]->clips()[entry.sourceClipIndex].speedRamp;
        }
        plan.entries.append(entry);
        plan.reversed.append(reversed);
        plan.rampFactors.append(rampFactor);
        plan.variableRamps.append(varRamp);
        plan.channelModes.append(audioChannelModeForPlaybackEntry(entry));
    }
    return plan;
}

namespace {
std::atomic<int> s_prepareDelayMs{0};
}

void audioexport::setPrepareDelayForTest(int ms) { s_prepareDelayMs.store(ms); }

QString audioexport::executeMixPlan(const MixPlan &plan, const std::function<bool()> &cancelled,
                                    QString *error)
{
    if (const int delayMs = s_prepareDelayMs.load(); delayMs > 0)
        QThread::msleep(static_cast<unsigned long>(delayMs));
    if (plan.passthrough)
        return {};
    const QVector<PlaybackEntry> &validEntries = plan.entries;
    const double durationSeconds = plan.durationSeconds;
    const bool renderInPlace = plan.renderInPlace;
    const QString &outputPath = plan.outputPath;
    const auto runFfmpeg = [&](const QStringList &args) {
        if (cancelled && cancelled()) {
            if (error) *error = QStringLiteral("音声ミックスの作成がキャンセルされました。");
            return false;
        }
        return runFfmpegForAudioMix(args, error);
    };
    // Audio-only export uses a PCM intermediate so lossy encoding happens only
    // at the final output. Keep the default video-export arguments unchanged.
    const bool pcmIntermediate = renderInPlace
        && QFileInfo(outputPath).suffix().compare(QStringLiteral("wav"), Qt::CaseInsensitive) == 0;
    QStringList outputArgs;
    if (pcmIntermediate) {
        outputArgs << QStringLiteral("-c:a") << QStringLiteral("pcm_s16le");
    } else {
        outputArgs << exportaudio::aacAudioArgs(plan.audioKbps)
                   << QStringLiteral("-movflags") << QStringLiteral("+faststart");
    }
    outputArgs << outputPath;

    // Default path retains precisely the original single-pass arguments.
    // Enabled master EQ is applied once to the final amix output, including
    // every track's clip/track gain and pan, using the playback EQ processor.
    const auto finishMixUncleaned = [&](QStringList mixArgs) -> QString {
        if (!plan.useMasterEq) {
            mixArgs << outputArgs;
            return runFfmpeg(mixArgs) ? outputPath : QString();
        }
        ++audiofxexport::masterEqPasses;
        QTemporaryDir masterTemporary;
        if (!masterTemporary.isValid()) {
            if (error) *error = QStringLiteral("マスター EQ の一時フォルダーを作成できません。");
            return {};
        }
        const QString mixPath = masterTemporary.filePath(QStringLiteral("master.wav"));
        mixArgs << QStringLiteral("-ar") << QString::number(AudioMixer::kSampleRateHz)
                << QStringLiteral("-ac") << QString::number(AudioMixer::kChannels)
                << QStringLiteral("-c:a") << QStringLiteral("pcm_f32le") << mixPath;
        if (!runFfmpeg(mixArgs)) return {};
        std::vector<float> samples;
        int rate = 0, channels = 0;
        if (!libavcore::readWavFloatInterleaved(mixPath, &samples, &rate, &channels, error))
            return {};
        if (rate != AudioMixer::kSampleRateHz || channels != AudioMixer::kChannels) {
            if (error) *error = QStringLiteral("マスター音声の形式が不正です。");
            return {};
        }
        AudioMixer::MasterEqFilter masterProcessor;
        masterProcessor.setEq(plan.masterChain.eqEnabled ? plan.masterChain.eq : trackfx::EqSettings{});
        masterProcessor.setDeEsser(plan.masterChain.deesser);
        masterProcessor.setMultibandComp(plan.masterChain.multibandComp, /*allowSolo=*/false);
        const size_t frames = samples.size() / channels;
        for (size_t frame = 0; frame < frames; frame += 4096)
            masterProcessor.process(samples.data() + frame * channels,
                static_cast<int>(std::min<size_t>(4096, frames - frame)));
        if (!libavcore::writeWavFloatInterleaved(mixPath, samples, rate, channels, error))
            return {};
        QStringList encodeArgs{QStringLiteral("-y"), QStringLiteral("-i"), mixPath,
                               QStringLiteral("-vn")};
        encodeArgs << outputArgs;
        return runFfmpeg(encodeArgs) ? outputPath : QString();
    };
    // Whoever creates the intermediate removes it again when the mix fails: ffmpeg may have
    // written part of outputPath, and the caller only gets an empty path back.
    const auto finishMix = [&](QStringList mixArgs) -> QString {
        QString result = finishMixUncleaned(mixArgs);
        if (exportaudio::failAfterWriteForTest && !result.isEmpty()) {
            exportaudio::outputExistedBeforeCleanupForTest = QFile::exists(outputPath);
            if (error) *error = QStringLiteral("test: forced failure after write");
            result.clear();
        }
        if (result.isEmpty())
            QFile::remove(outputPath);
        return result;
    };

    QStringList args;
    args << QStringLiteral("-y");
    for (const PlaybackEntry &entry : validEntries)
        args << QStringLiteral("-i") << entry.filePath;

    if (validEntries.isEmpty()) {
        args << QStringLiteral("-f") << QStringLiteral("lavfi")
             << QStringLiteral("-i")
             << QStringLiteral("anullsrc=channel_layout=stereo:sample_rate=48000")
             << QStringLiteral("-t") << ffmpegNumber(durationSeconds)
             << QStringLiteral("-vn");
        return finishMix(args);
    }

    if (plan.useTrackFx) {
        // Settings were snapshot into the plan before starting any potentially long render.
        // Every track (including dry tracks) remains float until the master mix.
        QTemporaryDir temporary;
        if (!temporary.isValid()) {
            if (error) *error = QStringLiteral("トラック音声の一時フォルダーを作成できません。");
            return {};
        }
        // Process source clips in timeline order, retaining each track's DSP
        // histories across clips. Gaps/delays never enter the DSP or NR detector.
        QVector<int> orderedEntries;
        for (int i = 0; i < validEntries.size(); ++i)
            orderedEntries.append(i);
        std::stable_sort(orderedEntries.begin(), orderedEntries.end(), [&](int a, int b) {
            return validEntries[a].timelineStart < validEntries[b].timelineStart;
        });
        QMap<int, QVector<int>> entriesByTrack;
        for (int i : orderedEntries)
            entriesByTrack[validEntries[i].sourceTrack].append(i);
        QVector<QString> clipPaths(validEntries.size());
        for (auto it = entriesByTrack.cbegin(); it != entriesByTrack.cend(); ++it) {
            const int track = it.key();
            std::vector<DspEntry> buffers;
            buffers.reserve(it.value().size());
            for (int i : it.value()) {
                const PlaybackEntry &entry = validEntries[i];
                const QString clipPath = temporary.filePath(QStringLiteral("clip_%1.wav").arg(i));
                const QString filter = trackFxPreChain(plan, i);
                QStringList clipArgs{QStringLiteral("-y"), QStringLiteral("-i"), entry.filePath};
                clipArgs << QStringLiteral("-filter_complex") << filter
                         << QStringLiteral("-map") << QStringLiteral("[prefx0]")
                         << QStringLiteral("-vn") << QStringLiteral("-c:a") << QStringLiteral("pcm_f32le")
                         << clipPath;
                if (!runFfmpeg(clipArgs)) return {};
                std::vector<float> samples;
                int rate = 0, channels = 0;
                if (!libavcore::readWavFloatInterleaved(clipPath, &samples, &rate, &channels, error))
                    return {};
                if (rate != AudioMixer::kSampleRateHz || channels != AudioMixer::kChannels) {
                    if (error) *error = QStringLiteral("トラック音声の形式が不正です。");
                    return {};
                }
                // A resampled entry's wav is padded to its timeline length once the source is
                // used up; drop that padding so the DSP does not run over it (a gap). The source
                // can end before the clip's span: keep at most the length the same chain gives
                // without its apad / atrim=end stages.
                if (plan.rampFactors.value(i, 1.0) != 1.0) {
                    size_t keep = static_cast<size_t>(qMax<qint64>(0, qRound64(
                        exportAudioMixEntryClipDuration(entry.clipIn, entry.clipOut, entry.speed,
                            plan.reversed.value(i, false), plan.rampFactors.value(i, 1.0),
                            entry.timelineEnd - entry.timelineStart)
                        * AudioMixer::kSampleRateHz))) * AudioMixer::kChannels;
                    const QString padStages = QStringLiteral(",apad=whole_dur=%1,atrim=end=%1")
                        .arg(ffmpegNumber(entry.timelineEnd - entry.timelineStart));
                    if (filter.contains(padStages)) {
                        const QString realPath = temporary.filePath(QStringLiteral("clip_%1_real.wav").arg(i));
                        QStringList realArgs{QStringLiteral("-y"), QStringLiteral("-i"), entry.filePath};
                        realArgs << QStringLiteral("-filter_complex") << QString(filter).remove(padStages)
                                 << QStringLiteral("-map") << QStringLiteral("[prefx0]")
                                 << QStringLiteral("-vn") << QStringLiteral("-c:a") << QStringLiteral("pcm_f32le")
                                 << realPath;
                        if (!runFfmpeg(realArgs)) return {};
                        std::vector<float> real;
                        int realRate = 0, realChannels = 0;
                        if (!libavcore::readWavFloatInterleaved(realPath, &real, &realRate, &realChannels, error))
                            return {};
                        QFile::remove(realPath);
                        if (realRate == rate && realChannels == channels)
                            keep = qMin(keep, real.size());
                    }
                    if (samples.size() > keep)
                        samples.resize(keep);
                }
                // Wave 37: variable speed-ramp C++ Catmull-Rom resampling.
                const speedramp::SpeedRamp varRamp = plan.variableRamps.value(i);
                if (!varRamp.keyframes.isEmpty()) {
                    std::vector<float> resampled;
                    if (resampleVariableSpeedRamp(samples, rate, channels, entry.speed,
                                                  varRamp, entry.timelineEnd - entry.timelineStart,
                                                  resampled)) {
                        samples = std::move(resampled);
                    }
                }
                buffers.push_back({qRound64(entry.timelineStart * AudioMixer::kSampleRateHz),
                                   std::move(samples)});
                clipPaths[i] = clipPath;
            }
            for (int k = 0; k < it.value().size(); ++k) {
                const PlaybackEntry &entry = validEntries[it.value()[k]];
                if (entry.clipEqEnabled) processClipEq(buffers[k], entry.clipEq);
            }
            processTrackEntries(buffers, plan.trackChains.value(track),
                plan.legacyEqCoeffs.value(track), plan.legacyEqEnabled.value(track, false),
                plan.legacyEqConfigs.value(track).preamp);
            // Wave 55: per-track external VST3 FX cascade (matches live AudioMixer SSOT).
            if (extplugin::ExternalPluginChainManager::instance().hasVst3ForTrack(track)) {
                for (auto &buf : buffers) {
                    const int frames = static_cast<int>(buf.samples.size() / AudioMixer::kChannels);
                    if (frames > 0) {
                        extplugin::ExternalPluginChainManager::instance().processVst3TrackInterleaved(
                            track, buf.samples.data(), frames, AudioMixer::kSampleRateHz);
                    }
                }
            }
            // Give a resampled entry its timeline length back (silence after the source), so
            // a last ramped entry does not end the mix early (atrim cannot lengthen it).
            for (int k = 0; k < it.value().size(); ++k) {
                const int index = it.value()[k];
                if (plan.rampFactors.value(index, 1.0) == 1.0)
                    continue;
                const PlaybackEntry &entry = validEntries[index];
                const size_t full = static_cast<size_t>(qMax<qint64>(0, qRound64(
                    (entry.timelineEnd - entry.timelineStart) * AudioMixer::kSampleRateHz)))
                    * AudioMixer::kChannels;
                if (buffers[k].samples.size() < full)
                    buffers[k].samples.resize(full, 0.0f);
            }
            for (size_t index = 0; index < buffers.size(); ++index) {
                if (!libavcore::writeWavFloatInterleaved(clipPaths[it.value()[static_cast<int>(index)]],
                        buffers[index].samples, AudioMixer::kSampleRateHz, AudioMixer::kChannels, error))
                    return {};
            }
        }
        QStringList finalArgs{QStringLiteral("-y")};
        QStringList finalInputs, finalChains;
        for (int i = 0; i < validEntries.size(); ++i) {
            const PlaybackEntry &entry = validEntries[i];
            finalArgs << QStringLiteral("-i") << clipPaths[i];
            QString post = trackFxPostChain(plan, i);
            // Static track gain, bus / AUX route gains and clip balance also belong after the DSP.
            // Route mix = trackGain × post + pre (pre-fader sends skip the fader, US-1122).
            const auto clipPan = audiopan::balanceGains(entry.pan);
            const double trackPan = plan.trackPans.value(entry.sourceTrack, 0.0);
            const auto trackPanGains = audiopan::balanceGains(trackPan);
            audiopan::BalanceGains pan{clipPan.left * trackPanGains.left,
                                       clipPan.right * trackPanGains.right};
            // Wave 55: per-track 5.1ch surround BS.775 stereo downmix parity with AudioMixer.
            const auto surParams = plan.surroundState.paramsForTrack(entry.sourceTrack);
            const bool surroundActive = !surParams.isDefault();
            if (surroundActive) {
                const auto surGains = surround::computeStereoDownmixGains(
                    surParams, plan.surroundState.includeLfeInDownmix);
                pan.left *= surGains.first;
                pan.right *= surGains.second;
            }
            const audiobus::RouteGains route = plan.routeGains.value(entry.sourceTrack);
            const double gain = plan.trackGains.value(entry.sourceTrack, 1.0) * route.post + route.pre;
            if (gain != 1.0 || entry.pan != 0.0 || trackPan != 0.0 || surroundActive) {
                post.insert(QStringLiteral("[%1:a]").arg(i).size(),
                    QStringLiteral("pan=stereo|c0=%1*c0|c1=%2*c1,")
                        .arg(ffmpegNumber(gain * pan.left), ffmpegNumber(gain * pan.right)));
            }
            finalChains << post;
            if (renderInPlace) {
                finalChains << QStringLiteral("[a%1]asetpts=N/SR/TB[rip%1]").arg(i);
                finalInputs << QStringLiteral("[rip%1]").arg(i);
            } else {
                finalInputs << QStringLiteral("[a%1]").arg(i);
            }
        }
        finalChains << QStringLiteral("%1amix=inputs=%2:normalize=0:duration=longest,"
                                      "%4atrim=duration=%3,asetpts=PTS-STARTPTS[aout]")
            .arg(finalInputs.join(QString()), QString::number(finalInputs.size()),
                 ffmpegNumber(durationSeconds),
                 renderInPlace ? QStringLiteral("asetpts=N/SR/TB,apad,") : QString());
        const QString finalFilter = finalChains.join(QLatin1Char(';'));
        finalArgs << QStringLiteral("-filter_complex") << finalFilter
                  << QStringLiteral("-map") << QStringLiteral("[aout]") << QStringLiteral("-vn");
        return finishMix(finalArgs);
    }

    QStringList chains;
    QStringList mixInputs;
    for (int i = 0; i < validEntries.size(); ++i) {
        const PlaybackEntry &entry = validEntries[i];
        chains << exportAudioFilterChainForEntry(
            i,
            entry,
            plan.channelModes.value(i, AudioChannelMode::Stereo),
            plan.reversed.value(i, false),
            plan.rampFactors.value(i, 1.0));
        if (renderInPlace) {
            // adelay can leave unset timestamps on its generated silence.
            // amix propagates them; atrim then cuts at the first real PTS.
            // Count samples after delay so both silence and content are 0-origin.
            chains << QStringLiteral("[a%1]asetpts=N/SR/TB[rip%1]").arg(i);
            mixInputs << QStringLiteral("[rip%1]").arg(i);
        } else {
            mixInputs << QStringLiteral("[a%1]").arg(i);
        }
    }

    chains << QStringLiteral("%1amix=inputs=%2:normalize=0:duration=longest,"
                             "%4atrim=duration=%3,"
                             "asetpts=PTS-STARTPTS[aout]")
        .arg(mixInputs.join(QString()), QString::number(validEntries.size()),
             ffmpegNumber(durationSeconds),
             renderInPlace ? QStringLiteral("asetpts=N/SR/TB,apad,") : QString());

    args << QStringLiteral("-filter_complex") << chains.join(QStringLiteral(";"))
         << QStringLiteral("-map") << QStringLiteral("[aout]")
         << QStringLiteral("-vn");
    return finishMix(args);
}

QString audioexport::measureAndConvert(const MixPlan &plan, const QString &mixPath, RenderJob &job,
                                       QString *error, const std::function<bool()> &cancelled)
{
    QString localError;
    if (!error) error = &localError;
    // The measurement WAV is removed below; registering it makes removeTempFiles retry if that fails.
    if (!mixPath.isEmpty()) RenderQueue::addTempFile(job.exportConfig, mixPath);
    QString measurementPath = mixPath;
    QTemporaryDir rangeTemporary;
    if (!mixPath.isEmpty() && plan.trimMeasurement) {
        if (cancelled && cancelled()) return {};
        measurementPath = rangeTemporary.filePath(QStringLiteral("range.wav"));
        const QStringList args{QStringLiteral("-y"), QStringLiteral("-i"), mixPath,
            QStringLiteral("-ss"), ffmpegNumber(plan.measureStartSec), QStringLiteral("-t"),
            ffmpegNumber(plan.measureEndSec - plan.measureStartSec),
            QStringLiteral("-vn"), QStringLiteral("-c:a"), QStringLiteral("pcm_s16le"), measurementPath};
        if (!rangeTemporary.isValid() || !runFfmpegForAudioMix(args, error)) measurementPath.clear();
    }
    QString message = RenderQueue::measureAutoLoudness(job.exportConfig, measurementPath);
    if (!error->isEmpty()) {
        message += QStringLiteral(" / 警告: ") + *error;
        job.exportConfig["loudnessAutoStatus"] = message;
        qWarning().noquote() << message;
    }
    if (!mixPath.isEmpty()) {
        if (cancelled && cancelled()) return message;
        // The existing queue muxes compressed audio by stream copy. Use the
        // same AAC intermediate as the ordinary timeline mix after measuring PCM.
        const QString muxPath = nextExportAudioMixPath();
        QStringList args{QStringLiteral("-y"), QStringLiteral("-i"), mixPath, QStringLiteral("-vn")};
        args << exportaudio::aacAudioArgs(job.exportConfig.value("audioBitrate").toInt()) << muxPath;
        RenderQueue::addTempFile(job.exportConfig, muxPath);
        bool converted = runFfmpegForAudioMix(args, error);
        if (converted && plan.failAacConvertForTest) {
            converted = false;
            *error = QStringLiteral("test: forced AAC conversion failure");
        }
        if (converted) RenderQueue::setIntermediateProjectFile(job, muxPath);
        else {
            message += QStringLiteral(" / 音声ミックス変換失敗: ") + *error;
            job.exportConfig["loudnessAutoStatus"] = message;
            job.exportConfig["loudnessAutoError"] = *error;
            qWarning().noquote() << message;
        }
        QFile::remove(mixPath);
    }
    return message;
}

void audioexport::processTrackEntries(std::vector<DspEntry> &entries,
                                      const trackfx::Chain &chain,
                                      const std::array<AudioMixer::EqBandCoefs, 3> &coeffs,
                                      bool eqEnabled, double preampDb)
{
    // Sort indices so callers retain their clip-to-buffer mapping.
    std::vector<size_t> order;
    for (size_t i = 0; i < entries.size(); ++i)
        if (!entries[i].samples.empty()) order.push_back(i);
    std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) {
        return entries[a].frameStart < entries[b].frameStart;
    });
    if (order.empty()) return;
    trackfx::Processor processor(chain, AudioMixer::kSampleRateHz, AudioMixer::kChannels);
    processor.setMultibandCompAllowSolo(false);
    processor.reset();
    std::array<std::array<double, 4>, 3> z{};
    const double preamp = std::pow(10.0, preampDb / 20.0);
    qint64 end = entries[order.front()].frameStart;
    for (size_t i : order)
        end = std::max(end, entries[i].frameStart + static_cast<qint64>(entries[i].samples.size() / 2));
    for (qint64 t = entries[order.front()].frameStart; t < end;) {
        const qint64 blockEnd = std::min(t + 1024, end);
        qint64 next = end;
        bool active = false;
        for (size_t i : order) {
            auto &entry = entries[i];
            const qint64 first = std::max(t, entry.frameStart);
            const qint64 last = std::min(blockEnd,
                entry.frameStart + static_cast<qint64>(entry.samples.size() / 2));
            if (entry.frameStart >= blockEnd) next = std::min(next, entry.frameStart);
            if (first >= last) continue;
            active = true;
            float *block = entry.samples.data() + 2 * static_cast<size_t>(first - entry.frameStart);
            const int count = static_cast<int>(last - first);
            processor.process(block, count);
            if (!eqEnabled) continue;
            // Same double cascade as MixerIODevice::readData. In particular,
            // never saturate/quantize between the legacy EQ and preamp/gain.
            for (int sample = 0; sample < count * 2; ++sample) {
                double value = block[sample];
                const int ch = sample & 1;
                for (int b = 0; b < 3; ++b) {
                    const auto &c = coeffs[b];
                    const double w = value - c.a1 * z[b][ch] - c.a2 * z[b][ch + 2];
                    value = c.b0 * w + c.b1 * z[b][ch] + c.b2 * z[b][ch + 2];
                    z[b][ch + 2] = z[b][ch];
                    z[b][ch] = w;
                }
                block[sample] = static_cast<float>(value * preamp);
            }
        }
        // Gaps do not advance DSP histories or feed silence to NR/reverb.
        t = active ? blockEnd : next;
    }
}

void audioexport::processClipEq(DspEntry &entry, const trackfx::EqSettings &eq)
{
    if (entry.samples.empty()) return;
    trackfx::Chain chain;
    chain.eq = eq;
    chain.eqEnabled = true;
    trackfx::Processor processor(chain, AudioMixer::kSampleRateHz, AudioMixer::kChannels);
    processor.setMultibandCompAllowSolo(false);
    processor.reset();
    const qint64 frames = static_cast<qint64>(entry.samples.size() / 2);
    for (qint64 f = 0; f < frames; f += 1024)
        processor.process(entry.samples.data() + 2 * f, static_cast<int>(std::min<qint64>(1024, frames - f)));
}
