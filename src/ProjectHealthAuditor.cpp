#include "ProjectHealthAuditor.h"
#include "EffectPlugin.h"
#include "ShortcutManager.h"
#include "color/BayerDngDecoder.h"

#include <QFileInfo>
#include <QJsonArray>

namespace health {

namespace {

QString severityToString(Severity s)
{
    switch (s) {
    case Severity::Error:   return QStringLiteral("error");
    case Severity::Warning: return QStringLiteral("warning");
    case Severity::Info:    return QStringLiteral("info");
    }
    return QStringLiteral("info");
}

bool isVirtualMediaPath(const QString &path)
{
    return path.isEmpty()
        || path.startsWith(QLatin1String("solid://"))
        || path.startsWith(QLatin1String("nested://"))
        || path.startsWith(QLatin1String("null://"))
        || path.startsWith(QLatin1String("shape://"))
        || path.startsWith(QLatin1String("text://"));
}

} // namespace

QJsonObject HealthIssue::toJson() const
{
    return QJsonObject{
        {QStringLiteral("severity"), severityToString(severity)},
        {QStringLiteral("code"), code},
        {QStringLiteral("location"), location},
        {QStringLiteral("message"), message}
    };
}

QJsonObject HealthReport::toJson() const
{
    QJsonArray arr;
    for (const auto &iss : issues)
        arr.append(iss.toJson());
    return QJsonObject{
        {QStringLiteral("exportReady"), isExportReady()},
        {QStringLiteral("videoClipCount"), videoClipCount},
        {QStringLiteral("audioClipCount"), audioClipCount},
        {QStringLiteral("errorCount"), errorCount},
        {QStringLiteral("warningCount"), warningCount},
        {QStringLiteral("infoCount"), infoCount},
        {QStringLiteral("issues"), arr}
    };
}

HealthReport auditProjectHealth(const Timeline *timeline,
                                const surround::SurroundProjectState &surroundState,
                                const extplugin::ExternalPluginProjectState &externalPlugins,
                                const QWidget *mainWindow)
{
    HealthReport rep;
    auto addIssue = [&](Severity sev, const QString &code, const QString &loc, const QString &msg) {
        rep.issues.append(HealthIssue{sev, code, loc, msg});
        if (sev == Severity::Error) ++rep.errorCount;
        else if (sev == Severity::Warning) ++rep.warningCount;
        else ++rep.infoCount;
    };

    if (timeline) {
        // 1. Audit video tracks & clips
        const auto vTracks = timeline->videoTracks();
        for (int ti = 0; ti < vTracks.size(); ++ti) {
            const TimelineTrack *tr = vTracks[ti];
            if (!tr) continue;
            const auto clips = tr->clips();
            for (int ci = 0; ci < clips.size(); ++ci) {
                ++rep.videoClipCount;
                const ClipInfo &c = clips[ci];
                const QString loc = QStringLiteral("V%1[%2]").arg(ti + 1).arg(ci);

                if (c.duration <= 0.0 || c.outPoint <= c.inPoint) {
                    addIssue(Severity::Error, QStringLiteral("INVALID_CLIP_TIMING"), loc,
                             QStringLiteral("Clip has non-positive duration or inverted in/out points"));
                }

                if (c.shapes.isEmpty() && !isVirtualMediaPath(c.filePath) && !QFileInfo::exists(c.filePath)) {
                    addIssue(Severity::Error, QStringLiteral("OFFLINE_MEDIA"), loc,
                             QStringLiteral("Media file not found: %1").arg(c.filePath));
                }

                if (c.hasLut() && !QFileInfo::exists(c.lutFilePath)) {
                    addIssue(Severity::Warning, QStringLiteral("MISSING_LUT"), loc,
                             QStringLiteral("3D LUT file not found: %1").arg(c.lutFilePath));
                }

                if (bayerdng::isDngExtension(c.filePath) && c.cameraRaw.isDefault()) {
                    addIssue(Severity::Info, QStringLiteral("DNG_RAW_DEFAULT"), loc,
                             QStringLiteral("CinemaDNG clip has default Camera RAW settings; consider As-Shot WB"));
                }
            }
        }

        // 2. Audit audio tracks & clips
        const auto aTracks = timeline->audioTracks();
        for (int ti = 0; ti < aTracks.size(); ++ti) {
            const TimelineTrack *tr = aTracks[ti];
            if (!tr) continue;
            const auto clips = tr->clips();
            for (int ci = 0; ci < clips.size(); ++ci) {
                ++rep.audioClipCount;
                const ClipInfo &c = clips[ci];
                const QString loc = QStringLiteral("A%1[%2]").arg(ti + 1).arg(ci);

                if (c.duration <= 0.0 || c.outPoint <= c.inPoint) {
                    addIssue(Severity::Error, QStringLiteral("INVALID_CLIP_TIMING"), loc,
                             QStringLiteral("Audio clip has non-positive duration"));
                }
                if (!isVirtualMediaPath(c.filePath) && !QFileInfo::exists(c.filePath)) {
                    addIssue(Severity::Error, QStringLiteral("OFFLINE_MEDIA"), loc,
                             QStringLiteral("Audio media file not found: %1").arg(c.filePath));
                }
            }
        }
    }

    // 3. Audit external OFX/VST3 plugin chain resolution
    for (auto it = externalPlugins.ofxClipChains.constBegin(); it != externalPlugins.ofxClipChains.constEnd(); ++it) {
        for (const auto &slot : it.value()) {
            if (!slot.enabled) continue;
            if (!PluginRegistry::instance().findByName(slot.pluginName)) {
                addIssue(Severity::Warning, QStringLiteral("UNRESOLVED_OFX_PLUGIN"),
                         QStringLiteral("OFX:%1").arg(it.key()),
                         QStringLiteral("OFX plugin not loaded in registry: %1").arg(slot.pluginName));
            }
        }
    }
    for (auto it = externalPlugins.vst3TrackChains.constBegin(); it != externalPlugins.vst3TrackChains.constEnd(); ++it) {
        for (const auto &slot : it.value()) {
            if (!slot.enabled) continue;
            if (!extplugin::ExternalPluginChainManager::instance().findVst3ById(slot.pluginId)) {
                addIssue(Severity::Warning, QStringLiteral("UNRESOLVED_VST3_PLUGIN"),
                         QStringLiteral("VST3:A%1").arg(it.key() + 1),
                         QStringLiteral("VST3 plugin instance not loaded: %1").arg(slot.pluginId));
            }
        }
    }

    // 4. Audit 5.1ch surround LFE overload risk in stereo downmix
    if (surroundState.includeLfeInDownmix) {
        for (auto it = surroundState.trackParams.constBegin(); it != surroundState.trackParams.constEnd(); ++it) {
            if (it.value().lfeSend > 0.85) {
                addIssue(Severity::Warning, QStringLiteral("SURROUND_LFE_HOT"),
                         QStringLiteral("Surround:A%1").arg(it.key() + 1),
                         QStringLiteral("High LFE send (%1) with LFE-in-downmix enabled may clip stereo bus")
                             .arg(it.value().lfeSend, 0, 'f', 2));
            }
        }
    }

    // 5. Audit live MainWindow shortcut conflicts (if window provided)
    if (mainWindow) {
        const auto conflicts = shortcut::ShortcutManager::auditWidgetActions(mainWindow);
        for (const auto &c : conflicts) {
            addIssue(Severity::Warning, QStringLiteral("SHORTCUT_CONFLICT"),
                     c.sequence.toString(QKeySequence::PortableText),
                     QStringLiteral("Ambiguous shortcut shared by: %1").arg(c.actionIds.join(QStringLiteral(", "))));
        }
    }

    return rep;
}

} // namespace health
