#include "HardwareController.h"

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>

#include <algorithm>
#include <cmath>

namespace hwctrl {

namespace {

QString protocolToString(ControllerProtocol p)
{
    switch (p) {
    case ControllerProtocol::MidiCC:    return QStringLiteral("MidiCC");
    case ControllerProtocol::MidiNote:  return QStringLiteral("MidiNote");
    case ControllerProtocol::HidJog:    return QStringLiteral("HidJog");
    case ControllerProtocol::HidButton: return QStringLiteral("HidButton");
    }
    return QStringLiteral("MidiCC");
}

ControllerProtocol protocolFromString(const QString &s)
{
    if (s == QLatin1String("MidiNote"))  return ControllerProtocol::MidiNote;
    if (s == QLatin1String("HidJog"))    return ControllerProtocol::HidJog;
    if (s == QLatin1String("HidButton")) return ControllerProtocol::HidButton;
    return ControllerProtocol::MidiCC;
}

} // namespace

bool ControllerBinding::matches(const ControllerEvent &ev) const
{
    return protocol == ev.protocol && channel == ev.channel && code == ev.code;
}

QJsonObject ControllerBinding::toJson() const
{
    QJsonObject obj;
    obj[QStringLiteral("protocol")] = protocolToString(protocol);
    obj[QStringLiteral("channel")] = channel;
    obj[QStringLiteral("code")] = code;
    obj[QStringLiteral("actionId")] = actionId;
    if (std::abs(sensitivity - 1.0) > 1e-6)
        obj[QStringLiteral("sensitivity")] = sensitivity;
    if (relative)
        obj[QStringLiteral("relative")] = true;
    return obj;
}

ControllerBinding ControllerBinding::fromJson(const QJsonObject &obj)
{
    ControllerBinding b;
    b.protocol = protocolFromString(obj.value(QStringLiteral("protocol")).toString());
    b.channel = std::clamp(obj.value(QStringLiteral("channel")).toInt(0), 0, 255);
    b.code = std::clamp(obj.value(QStringLiteral("code")).toInt(0), 0, 65535);
    b.actionId = obj.value(QStringLiteral("actionId")).toString();
    const double sens = obj.value(QStringLiteral("sensitivity")).toDouble(1.0);
    b.sensitivity = std::isfinite(sens) ? std::clamp(sens, -1000.0, 1000.0) : 1.0;
    b.relative = obj.value(QStringLiteral("relative")).toBool(false);
    return b;
}

QJsonObject ControllerProfile::toJson() const
{
    QJsonObject obj;
    obj[QStringLiteral("name")] = name;
    obj[QStringLiteral("deviceHint")] = deviceHint;
    QJsonArray arr;
    for (const auto &b : bindings)
        arr.append(b.toJson());
    obj[QStringLiteral("bindings")] = arr;
    return obj;
}

ControllerProfile ControllerProfile::fromJson(const QJsonObject &obj)
{
    constexpr int kMaxBindings = 1024;
    ControllerProfile p;
    p.name = obj.value(QStringLiteral("name")).toString();
    p.deviceHint = obj.value(QStringLiteral("deviceHint")).toString();
    for (const QJsonValue &v : obj.value(QStringLiteral("bindings")).toArray()) {
        if (p.bindings.size() >= kMaxBindings)
            break;
        if (v.isObject()) {
            ControllerBinding b = ControllerBinding::fromJson(v.toObject());
            if (!b.actionId.isEmpty())
                p.bindings.append(b);
        }
    }
    return p;
}

QStringList builtinProfileIds()
{
    return {
        QStringLiteral("speed_editor"),
        QStringLiteral("tangent_ripple"),
        QStringLiteral("generic_midi")
    };
}

ControllerProfile builtinProfile(const QString &profileId)
{
    ControllerProfile p;
    if (profileId == QLatin1String("speed_editor")) {
        p.name = QStringLiteral("Speed Editor (Jog/Shuttle)");
        p.deviceHint = QStringLiteral("Blackmagic Speed Editor");
        p.bindings = {
            {ControllerProtocol::HidJog,    0, 1, QStringLiteral("transport.jog"),         1.0, true},
            {ControllerProtocol::HidButton, 0, 1, QStringLiteral("transport.toggle_play"), 1.0, false},
            {ControllerProtocol::HidButton, 0, 2, QStringLiteral("edit.split_at_playhead"),1.0, false},
            {ControllerProtocol::HidButton, 0, 3, QStringLiteral("mark.in"),               1.0, false},
            {ControllerProtocol::HidButton, 0, 4, QStringLiteral("mark.out"),              1.0, false},
            {ControllerProtocol::HidButton, 0, 11, QStringLiteral("multicam.angle_1"),     1.0, false},
            {ControllerProtocol::HidButton, 0, 12, QStringLiteral("multicam.angle_2"),     1.0, false},
            {ControllerProtocol::HidButton, 0, 13, QStringLiteral("multicam.angle_3"),     1.0, false},
            {ControllerProtocol::HidButton, 0, 14, QStringLiteral("multicam.angle_4"),     1.0, false},
        };
        return p;
    }
    if (profileId == QLatin1String("tangent_ripple")) {
        p.name = QStringLiteral("Tangent Color Panel");
        p.deviceHint = QStringLiteral("Tangent Ripple / Element");
        p.bindings = {
            {ControllerProtocol::HidJog,    0, 10, QStringLiteral("color.lift_y"),    0.01, true},
            {ControllerProtocol::HidJog,    0, 11, QStringLiteral("color.gamma_y"),   0.01, true},
            {ControllerProtocol::HidJog,    0, 12, QStringLiteral("color.gain_y"),    0.01, true},
            {ControllerProtocol::MidiCC,    0, 20, QStringLiteral("color.saturation"),2.0,  false},
            {ControllerProtocol::HidButton, 0, 20, QStringLiteral("color.reset"),     1.0,  false},
        };
        return p;
    }
    // Default: generic_midi
    p.name = QStringLiteral("Generic MIDI Controller");
    p.deviceHint = QStringLiteral("USB MIDI");
    p.bindings = {
        {ControllerProtocol::MidiCC,   0, 1,  QStringLiteral("mixer.track_volume_1"), 1.0, false},
        {ControllerProtocol::MidiCC,   0, 2,  QStringLiteral("mixer.track_volume_2"), 1.0, false},
        {ControllerProtocol::MidiCC,   0, 10, QStringLiteral("surround.pan_x"),       1.0, false},
        {ControllerProtocol::MidiCC,   0, 11, QStringLiteral("surround.pan_y"),       1.0, false},
        {ControllerProtocol::MidiNote, 0, 60, QStringLiteral("transport.toggle_play"),1.0, false},
    };
    return p;
}

void HardwareControllerRouter::setProfile(const ControllerProfile &profile)
{
    m_profile = profile;
}

void HardwareControllerRouter::registerHandler(const QString &actionId, ActionHandler handler)
{
    if (!actionId.isEmpty())
        m_handlers.insert(actionId, std::move(handler));
}

void HardwareControllerRouter::setGlobalHandler(ActionHandler handler)
{
    m_globalHandler = std::move(handler);
}

void HardwareControllerRouter::startLearn(const QString &actionId, double sensitivity)
{
    m_learnActionId = actionId;
    m_learnSensitivity = sensitivity;
}

void HardwareControllerRouter::cancelLearn()
{
    m_learnActionId.clear();
}

bool HardwareControllerRouter::dispatchEvent(const ControllerEvent &ev)
{
    if (!std::isfinite(ev.value))
        return false;

    if (!m_learnActionId.isEmpty()) {
        // Replace any existing binding for the same control
        for (int i = m_profile.bindings.size() - 1; i >= 0; --i) {
            if (m_profile.bindings[i].matches(ev))
                m_profile.bindings.remove(i);
        }
        ControllerBinding nb;
        nb.protocol = ev.protocol;
        nb.channel = ev.channel;
        nb.code = ev.code;
        nb.actionId = m_learnActionId;
        nb.sensitivity = m_learnSensitivity;
        nb.relative = (ev.protocol == ControllerProtocol::HidJog);
        m_profile.bindings.append(nb);
        m_learnActionId.clear();
        return true;
    }

    bool matched = false;
    for (const auto &b : m_profile.bindings) {
        if (!b.matches(ev) || b.actionId.isEmpty())
            continue;
        const double scaled = ev.value * b.sensitivity;
        m_history.append(DispatchedAction{b.actionId, scaled});
        if (auto it = m_handlers.constFind(b.actionId); it != m_handlers.constEnd() && *it)
            (*it)(b.actionId, scaled);
        if (m_globalHandler)
            m_globalHandler(b.actionId, scaled);
        matched = true;
    }
    return matched;
}

bool HardwareControllerRouter::saveProfileToFile(const QString &filePath) const
{
    QFile f(filePath);
    if (!f.open(QIODevice::WriteOnly))
        return false;
    f.write(QJsonDocument(m_profile.toJson()).toJson(QJsonDocument::Indented));
    return true;
}

bool HardwareControllerRouter::loadProfileFromFile(const QString &filePath)
{
    QFile f(filePath);
    if (!f.open(QIODevice::ReadOnly))
        return false;
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll());
    if (!doc.isObject())
        return false;
    m_profile = ControllerProfile::fromJson(doc.object());
    return true;
}

} // namespace hwctrl
