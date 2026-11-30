#include "ExternalPluginChain.h"

#include <QJsonArray>
#include <QMutexLocker>
#include <cmath>
#include <vector>

namespace extplugin {

namespace {
bool doubleVecEq(const QVector<double> &a, const QVector<double> &b)
{
    if (a.size() != b.size())
        return false;
    for (int i = 0; i < a.size(); ++i) {
        if (std::abs(a[i] - b[i]) > 1e-6)
            return false;
    }
    return true;
}
} // namespace

bool OfxClipPluginSlot::operator==(const OfxClipPluginSlot &o) const
{
    return pluginName == o.pluginName && enabled == o.enabled && doubleVecEq(params, o.params);
}

QJsonObject OfxClipPluginSlot::toJson() const
{
    QJsonObject obj;
    obj[QStringLiteral("pluginName")] = pluginName;
    if (!enabled)
        obj[QStringLiteral("enabled")] = false;
    if (!params.isEmpty()) {
        QJsonArray arr;
        for (double v : params)
            arr.append(v);
        obj[QStringLiteral("params")] = arr;
    }
    return obj;
}

OfxClipPluginSlot OfxClipPluginSlot::fromJson(const QJsonObject &obj)
{
    constexpr int kMaxParamsPerSlot = 256;
    OfxClipPluginSlot s;
    s.pluginName = obj.value(QStringLiteral("pluginName")).toString();
    s.enabled = obj.value(QStringLiteral("enabled")).toBool(true);
    for (const QJsonValue &v : obj.value(QStringLiteral("params")).toArray()) {
        if (s.params.size() >= kMaxParamsPerSlot)
            break;
        const double d = v.toDouble(0.0);
        s.params.append(std::isfinite(d) ? d : 0.0);
    }
    return s;
}

bool Vst3TrackPluginSlot::operator==(const Vst3TrackPluginSlot &o) const
{
    return pluginId == o.pluginId && pluginName == o.pluginName
        && enabled == o.enabled && doubleVecEq(params, o.params);
}

QJsonObject Vst3TrackPluginSlot::toJson() const
{
    QJsonObject obj;
    obj[QStringLiteral("pluginId")] = pluginId;
    if (!pluginName.isEmpty())
        obj[QStringLiteral("pluginName")] = pluginName;
    if (!enabled)
        obj[QStringLiteral("enabled")] = false;
    if (!params.isEmpty()) {
        QJsonArray arr;
        for (double v : params)
            arr.append(v);
        obj[QStringLiteral("params")] = arr;
    }
    return obj;
}

Vst3TrackPluginSlot Vst3TrackPluginSlot::fromJson(const QJsonObject &obj)
{
    constexpr int kMaxParamsPerSlot = 256;
    Vst3TrackPluginSlot s;
    s.pluginId = obj.value(QStringLiteral("pluginId")).toString();
    s.pluginName = obj.value(QStringLiteral("pluginName")).toString();
    s.enabled = obj.value(QStringLiteral("enabled")).toBool(true);
    for (const QJsonValue &v : obj.value(QStringLiteral("params")).toArray()) {
        if (s.params.size() >= kMaxParamsPerSlot)
            break;
        const double d = v.toDouble(0.0);
        s.params.append(std::isfinite(d) ? d : 0.0);
    }
    return s;
}

bool ExternalPluginProjectState::isDefault() const
{
    for (auto it = ofxClipChains.constBegin(); it != ofxClipChains.constEnd(); ++it) {
        if (!it.value().isEmpty())
            return false;
    }
    for (auto it = vst3TrackChains.constBegin(); it != vst3TrackChains.constEnd(); ++it) {
        if (!it.value().isEmpty())
            return false;
    }
    return true;
}

bool ExternalPluginProjectState::operator==(const ExternalPluginProjectState &o) const
{
    return ofxClipChains == o.ofxClipChains && vst3TrackChains == o.vst3TrackChains;
}

QJsonObject ExternalPluginProjectState::toJson() const
{
    QJsonObject root;
    QJsonObject ofxObj;
    for (auto it = ofxClipChains.constBegin(); it != ofxClipChains.constEnd(); ++it) {
        if (it.value().isEmpty())
            continue;
        QJsonArray arr;
        for (const auto &slot : it.value())
            arr.append(slot.toJson());
        ofxObj[it.key()] = arr;
    }
    if (!ofxObj.isEmpty())
        root[QStringLiteral("ofxClips")] = ofxObj;

    QJsonObject vstObj;
    for (auto it = vst3TrackChains.constBegin(); it != vst3TrackChains.constEnd(); ++it) {
        if (it.value().isEmpty())
            continue;
        QJsonArray arr;
        for (const auto &slot : it.value())
            arr.append(slot.toJson());
        vstObj[QString::number(it.key())] = arr;
    }
    if (!vstObj.isEmpty())
        root[QStringLiteral("vst3Tracks")] = vstObj;

    return root;
}

ExternalPluginProjectState ExternalPluginProjectState::fromJson(const QJsonObject &obj)
{
    constexpr int kMaxSlotsPerChain = 64;
    constexpr int kMaxTrackIndex = 4096;
    ExternalPluginProjectState st;
    const QJsonObject ofxObj = obj.value(QStringLiteral("ofxClips")).toObject();
    for (auto it = ofxObj.constBegin(); it != ofxObj.constEnd(); ++it) {
        if (it.key().isEmpty())
            continue;
        QVector<OfxClipPluginSlot> slotsVec;
        for (const QJsonValue &v : it.value().toArray()) {
            if (slotsVec.size() >= kMaxSlotsPerChain)
                break;
            if (v.isObject()) {
                OfxClipPluginSlot s = OfxClipPluginSlot::fromJson(v.toObject());
                if (!s.pluginName.isEmpty())
                    slotsVec.append(s);
            }
        }
        if (!slotsVec.isEmpty())
            st.ofxClipChains.insert(it.key(), slotsVec);
    }

    const QJsonObject vstObj = obj.value(QStringLiteral("vst3Tracks")).toObject();
    for (auto it = vstObj.constBegin(); it != vstObj.constEnd(); ++it) {
        bool ok = false;
        const int trackIdx = it.key().toInt(&ok);
        if (!ok || trackIdx < 0 || trackIdx > kMaxTrackIndex)
            continue;
        QVector<Vst3TrackPluginSlot> slotsVec;
        for (const QJsonValue &v : it.value().toArray()) {
            if (slotsVec.size() >= kMaxSlotsPerChain)
                break;
            if (v.isObject()) {
                Vst3TrackPluginSlot s = Vst3TrackPluginSlot::fromJson(v.toObject());
                if (!s.pluginId.isEmpty())
                    slotsVec.append(s);
            }
        }
        if (!slotsVec.isEmpty())
            st.vst3TrackChains.insert(trackIdx, slotsVec);
    }
    return st;
}

ExternalPluginChainManager &ExternalPluginChainManager::instance()
{
    static ExternalPluginChainManager mgr;
    return mgr;
}

void ExternalPluginChainManager::setState(const ExternalPluginProjectState &state)
{
    QMutexLocker lock(&m_mutex);
    m_state = state;
}

ExternalPluginProjectState ExternalPluginChainManager::state() const
{
    QMutexLocker lock(&m_mutex);
    return m_state;
}

void ExternalPluginChainManager::clear()
{
    QMutexLocker lock(&m_mutex);
    m_state = ExternalPluginProjectState{};
    m_vst3Instances.clear();
}

void ExternalPluginChainManager::addOfxSlot(const QString &clipKey, const OfxClipPluginSlot &slot)
{
    if (clipKey.isEmpty() || slot.pluginName.isEmpty())
        return;
    QMutexLocker lock(&m_mutex);
    m_state.ofxClipChains[clipKey].append(slot);
}

void ExternalPluginChainManager::clearOfxSlots(const QString &clipKey)
{
    QMutexLocker lock(&m_mutex);
    m_state.ofxClipChains.remove(clipKey);
}

bool ExternalPluginChainManager::hasOfxForClip(const QString &clipKey) const
{
    if (clipKey.isEmpty())
        return false;
    QMutexLocker lock(&m_mutex);
    const auto it = m_state.ofxClipChains.constFind(clipKey);
    return it != m_state.ofxClipChains.constEnd() && !it.value().isEmpty();
}

QImage ExternalPluginChainManager::processOfxClipFrame(const QString &clipKey, const QImage &input) const
{
    if (clipKey.isEmpty() || input.isNull())
        return input;

    QVector<OfxClipPluginSlot> slotsCopy;
    {
        QMutexLocker lock(&m_mutex);
        const auto it = m_state.ofxClipChains.constFind(clipKey);
        if (it == m_state.ofxClipChains.constEnd() || it.value().isEmpty())
            return input;
        slotsCopy = it.value();
    }

    QImage cur = input;
    for (const auto &slot : slotsCopy) {
        if (!slot.enabled || slot.pluginName.isEmpty())
            continue;
        auto plugin = PluginRegistry::instance().findByName(slot.pluginName);
        if (!plugin)
            continue;
        QImage out = plugin->process(cur, slot.params);
        if (!out.isNull())
            cur = out;
    }
    return cur;
}

void ExternalPluginChainManager::registerVst3Instance(
    const std::shared_ptr<ExternalAudioPluginInstance> &inst)
{
    if (!inst || inst->id().isEmpty())
        return;
    QMutexLocker lock(&m_mutex);
    m_vst3Instances.insert(inst->id(), inst);
}

void ExternalPluginChainManager::unregisterVst3Instance(const QString &pluginId)
{
    QMutexLocker lock(&m_mutex);
    m_vst3Instances.remove(pluginId);
}

std::shared_ptr<ExternalAudioPluginInstance> ExternalPluginChainManager::findVst3ById(
    const QString &pluginId) const
{
    QMutexLocker lock(&m_mutex);
    return m_vst3Instances.value(pluginId, nullptr);
}

void ExternalPluginChainManager::addVst3Slot(int trackIdx, const Vst3TrackPluginSlot &slot)
{
    if (trackIdx < 0 || slot.pluginId.isEmpty())
        return;
    QMutexLocker lock(&m_mutex);
    m_state.vst3TrackChains[trackIdx].append(slot);
}

void ExternalPluginChainManager::clearVst3Slots(int trackIdx)
{
    QMutexLocker lock(&m_mutex);
    m_state.vst3TrackChains.remove(trackIdx);
}

bool ExternalPluginChainManager::hasVst3ForTrack(int trackIdx) const
{
    if (trackIdx < 0)
        return false;
    QMutexLocker lock(&m_mutex);
    const auto it = m_state.vst3TrackChains.constFind(trackIdx);
    return it != m_state.vst3TrackChains.constEnd() && !it.value().isEmpty();
}

bool ExternalPluginChainManager::processVst3TrackInterleaved(
    int trackIdx, float *interleavedStereo, int numFrames, int sampleRate) const
{
    if (trackIdx < 0 || !interleavedStereo || numFrames <= 0)
        return false;

    QVector<Vst3TrackPluginSlot> slotsCopy;
    QHash<QString, std::shared_ptr<ExternalAudioPluginInstance>> instancesCopy;
    {
        QMutexLocker lock(&m_mutex);
        const auto it = m_state.vst3TrackChains.constFind(trackIdx);
        if (it == m_state.vst3TrackChains.constEnd() || it.value().isEmpty())
            return false;
        slotsCopy = it.value();
        for (const auto &s : slotsCopy) {
            if (s.enabled) {
                auto inst = m_vst3Instances.value(s.pluginId, nullptr);
                if (inst && inst->isValid() && inst->isEnabled())
                    instancesCopy.insert(s.pluginId, inst);
            }
        }
    }

    if (instancesCopy.isEmpty())
        return false;

    std::vector<float> left(static_cast<size_t>(numFrames));
    std::vector<float> right(static_cast<size_t>(numFrames));
    for (int i = 0; i < numFrames; ++i) {
        left[i]  = interleavedStereo[i * 2];
        right[i] = interleavedStereo[i * 2 + 1];
    }

    bool anyProcessed = false;
    for (const auto &slot : slotsCopy) {
        if (!slot.enabled)
            continue;
        auto inst = instancesCopy.value(slot.pluginId, nullptr);
        if (!inst)
            continue;
        if (inst->processStereo(left.data(), right.data(), numFrames, sampleRate, slot.params))
            anyProcessed = true;
    }

    if (anyProcessed) {
        for (int i = 0; i < numFrames; ++i) {
            interleavedStereo[i * 2]     = left[i];
            interleavedStereo[i * 2 + 1] = right[i];
        }
    }
    return anyProcessed;
}

} // namespace extplugin
