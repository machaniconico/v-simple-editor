#pragma once

#include "ExternalPluginHost.h"

#include <QHash>
#include <QImage>
#include <QJsonObject>
#include <QMap>
#include <QMutex>
#include <QString>
#include <QVector>
#include <memory>

namespace extplugin {

struct OfxClipPluginSlot {
    QString pluginName;
    QVector<double> params;
    bool enabled = true;

    bool operator==(const OfxClipPluginSlot &o) const;
    bool operator!=(const OfxClipPluginSlot &o) const { return !(*this == o); }
    QJsonObject toJson() const;
    static OfxClipPluginSlot fromJson(const QJsonObject &obj);
};

struct Vst3TrackPluginSlot {
    QString pluginId;
    QString pluginName;
    QVector<double> params;
    bool enabled = true;

    bool operator==(const Vst3TrackPluginSlot &o) const;
    bool operator!=(const Vst3TrackPluginSlot &o) const { return !(*this == o); }
    QJsonObject toJson() const;
    static Vst3TrackPluginSlot fromJson(const QJsonObject &obj);
};

// Wave 54: Sparse project-level external plugin chains (per-clip OFX & per-track VST3).
struct ExternalPluginProjectState {
    QMap<QString, QVector<OfxClipPluginSlot>> ofxClipChains;   // key: clip filePath or "track:clip"
    QMap<int, QVector<Vst3TrackPluginSlot>> vst3TrackChains;   // key: audio track index

    bool isDefault() const;
    bool operator==(const ExternalPluginProjectState &o) const;
    bool operator!=(const ExternalPluginProjectState &o) const { return !(*this == o); }

    QJsonObject toJson() const;
    static ExternalPluginProjectState fromJson(const QJsonObject &obj);
};

// Thread-safe SSOT manager bridging ExternalPluginHost, TimelineFrameRenderer (OFX),
// AudioMixer (VST3), ProjectFile (.veditor), and ExternalPluginHostDialog.
class ExternalPluginChainManager
{
public:
    static ExternalPluginChainManager &instance();

    void setState(const ExternalPluginProjectState &state);
    ExternalPluginProjectState state() const;
    void clear();

    // OpenFX per-clip chain operations
    void addOfxSlot(const QString &clipKey, const OfxClipPluginSlot &slot);
    void clearOfxSlots(const QString &clipKey);
    bool hasOfxForClip(const QString &clipKey) const;
    // Applies enabled OFX slots registered in PluginRegistry. Strict no-op when empty/disabled.
    QImage processOfxClipFrame(const QString &clipKey, const QImage &input) const;

    // VST3 per-track chain operations & runtime instance registry
    void registerVst3Instance(const std::shared_ptr<ExternalAudioPluginInstance> &inst);
    void unregisterVst3Instance(const QString &pluginId);
    std::shared_ptr<ExternalAudioPluginInstance> findVst3ById(const QString &pluginId) const;

    void addVst3Slot(int trackIdx, const Vst3TrackPluginSlot &slot);
    void clearVst3Slots(int trackIdx);
    bool hasVst3ForTrack(int trackIdx) const;
    // Processes interleaved stereo float samples in-place through enabled VST3 track slots.
    // Strict no-op (returns false) when no enabled slots exist for `trackIdx`.
    bool processVst3TrackInterleaved(int trackIdx, float *interleavedStereo,
                                     int numFrames, int sampleRate = 48000) const;

private:
    ExternalPluginChainManager() = default;

    mutable QMutex m_mutex;
    ExternalPluginProjectState m_state;
    QHash<QString, std::shared_ptr<ExternalAudioPluginInstance>> m_vst3Instances;
};

} // namespace extplugin
