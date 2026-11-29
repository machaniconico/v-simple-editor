#pragma once

#include <QHash>
#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QVector>
#include <functional>

namespace hwctrl {

enum class ControllerProtocol {
    MidiCC = 0,
    MidiNote = 1,
    HidJog = 2,
    HidButton = 3
};

struct ControllerEvent {
    ControllerProtocol protocol = ControllerProtocol::MidiCC;
    int channel = 0;   // MIDI channel 0..15 or HID device index
    int code = 0;      // MIDI CC/Note number or HID control ID
    double value = 0.0; // normalized 0..1 for CC/Note/Button, signed delta for HidJog
};

struct ControllerBinding {
    ControllerProtocol protocol = ControllerProtocol::MidiCC;
    int channel = 0;
    int code = 0;
    QString actionId;
    double sensitivity = 1.0;
    bool relative = false;

    bool matches(const ControllerEvent &ev) const;
    QJsonObject toJson() const;
    static ControllerBinding fromJson(const QJsonObject &obj);
};

struct ControllerProfile {
    QString name;
    QString deviceHint;
    QVector<ControllerBinding> bindings;

    QJsonObject toJson() const;
    static ControllerProfile fromJson(const QJsonObject &obj);
};

// Built-in presets: "speed_editor", "tangent_ripple", "generic_midi"
QStringList builtinProfileIds();
ControllerProfile builtinProfile(const QString &profileId);

// Pure headless router mapping physical controller (MIDI/HID) events to editor actions.
class HardwareControllerRouter
{
public:
    using ActionHandler = std::function<void(const QString &actionId, double scaledValue)>;

    void setProfile(const ControllerProfile &profile);
    const ControllerProfile &profile() const { return m_profile; }

    void registerHandler(const QString &actionId, ActionHandler handler);
    void setGlobalHandler(ActionHandler handler);

    // MIDI Learn: next incoming event binds to `actionId` and cancels learn mode.
    void startLearn(const QString &actionId, double sensitivity = 1.0);
    void cancelLearn();
    bool isLearning() const { return !m_learnActionId.isEmpty(); }

    // Dispatches a physical (or injected test) event. Returns true if handled or learned.
    bool dispatchEvent(const ControllerEvent &ev);

    bool saveProfileToFile(const QString &filePath) const;
    bool loadProfileFromFile(const QString &filePath);

    struct DispatchedAction {
        QString actionId;
        double value = 0.0;
    };
    const QVector<DispatchedAction> &history() const { return m_history; }
    void clearHistory() { m_history.clear(); }

private:
    ControllerProfile m_profile;
    QHash<QString, ActionHandler> m_handlers;
    ActionHandler m_globalHandler;
    QString m_learnActionId;
    double m_learnSensitivity = 1.0;
    QVector<DispatchedAction> m_history;
};

} // namespace hwctrl
