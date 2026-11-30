#include "ShortcutManager.h"

#include <QAction>
#include <QMap>
#include <QSet>
#include <QSettings>
#include <QWidget>

namespace shortcut {

// ---------------------------------------------------------------------------
// Preset binding tables
// ---------------------------------------------------------------------------
QList<QPair<QString, QKeySequence>> ShortcutManager::presetBindingTable(Preset p)
{
    using P = QPair<QString, QKeySequence>;
    QList<P> table;

    switch (p) {
    case Preset::VEditor:
        // VEditor defaults come from registerAction; new operations are below.
        break;

    case Preset::Premiere:
        table << P{"file.open",          QKeySequence("Ctrl+O")}
              << P{"file.save",          QKeySequence("Ctrl+S")}
              << P{"file.save_as",       QKeySequence("Ctrl+Shift+S")}
              << P{"file.export",        QKeySequence("Ctrl+M")}
              << P{"edit.undo",          QKeySequence("Ctrl+Z")}
              << P{"edit.redo",          QKeySequence("Ctrl+Shift+Z")}
              << P{"edit.copy",          QKeySequence("Ctrl+C")}
              << P{"edit.paste",         QKeySequence("Ctrl+V")}
              << P{"edit.cut",           QKeySequence("Ctrl+X")}
              << P{"edit.split",         QKeySequence("Ctrl+K")}
              << P{"edit.delete",        QKeySequence("Delete")}
              << P{"playback.toggle",    QKeySequence("Space")}
              << P{"playback.mark_in",   QKeySequence("I")}
              << P{"playback.mark_out",  QKeySequence("O")}
              << P{"timeline.zoom_in",   QKeySequence("=")}
              << P{"timeline.zoom_out",  QKeySequence("-")}
              << P{"timeline.ripple_delete", QKeySequence("Shift+Delete")}
              << P{"timeline.select_all", QKeySequence("Ctrl+A")}
              << P{"view.full_screen",   QKeySequence("Ctrl+Shift+F")};
        break;

    case Preset::FinalCutPro:
        // Qt normalises Cmd → Ctrl on non-macOS
        table << P{"file.open",          QKeySequence("Ctrl+O")}
              << P{"file.save",          QKeySequence("Ctrl+S")}
              << P{"file.save_as",       QKeySequence("Ctrl+Shift+S")}
              << P{"file.export",        QKeySequence("Ctrl+E")}
              << P{"edit.undo",          QKeySequence("Ctrl+Z")}
              << P{"edit.redo",          QKeySequence("Ctrl+Shift+Z")}
              << P{"edit.copy",          QKeySequence("Ctrl+C")}
              << P{"edit.paste",         QKeySequence("Ctrl+V")}
              << P{"edit.cut",           QKeySequence("Ctrl+X")}
              << P{"edit.split",         QKeySequence("Ctrl+B")}  // Blade
              << P{"edit.delete",        QKeySequence("Delete")}
              << P{"playback.toggle",    QKeySequence("Space")}
              << P{"playback.mark_in",   QKeySequence("I")}
              << P{"playback.mark_out",  QKeySequence("O")}
              << P{"timeline.zoom_in",   QKeySequence("Ctrl+=")}
              << P{"timeline.zoom_out",  QKeySequence("Ctrl+-")}
              << P{"timeline.select_all", QKeySequence("Ctrl+A")}
              << P{"view.full_screen",   QKeySequence("Ctrl+F")}
              << P{"playback.go_to_start", QKeySequence("Home")}
              << P{"playback.go_to_end",   QKeySequence("End")};
        break;

    case Preset::DaVinci:
        table << P{"file.open",          QKeySequence("Ctrl+O")}
              << P{"file.save",          QKeySequence("Ctrl+S")}
              << P{"file.save_as",       QKeySequence("Ctrl+Shift+S")}
              << P{"file.export",        QKeySequence("Ctrl+E")}
              << P{"edit.undo",          QKeySequence("Ctrl+Z")}
              << P{"edit.redo",          QKeySequence("Ctrl+Shift+Z")}
              << P{"edit.copy",          QKeySequence("Ctrl+C")}
              << P{"edit.paste",         QKeySequence("Ctrl+V")}
              << P{"edit.cut",           QKeySequence("Ctrl+X")}
              << P{"edit.split",         QKeySequence("Ctrl+B")}  // Split Clip
              << P{"edit.delete",        QKeySequence("Delete")}
              << P{"playback.toggle",    QKeySequence("Space")}
              << P{"playback.mark_in",   QKeySequence("I")}
              << P{"playback.mark_out",  QKeySequence("O")}
              << P{"timeline.zoom_in",   QKeySequence("Ctrl+=")}
              << P{"timeline.zoom_out",  QKeySequence("Ctrl+-")}
              << P{"timeline.select_all", QKeySequence("Ctrl+A")}
              << P{"view.full_screen",   QKeySequence("Ctrl+F")}
              << P{"timeline.ripple_delete", QKeySequence("Ctrl+Delete")}
              << P{"playback.go_to_start", QKeySequence("Home")}
              << P{"playback.go_to_end",   QKeySequence("End")}
              << P{"edit.select_clip",   QKeySequence("Ctrl+L")};
        break;
    }

    // Common timeline operations are available in every preset.
    table << P{"timeline.jump_timecode", QKeySequence("Ctrl+Shift+J")}
          << P{"timeline.zoom_fit_sequence", QKeySequence()}
          << P{"timeline.zoom_selection", QKeySequence()}
          << P{"timeline.move_head_to_playhead", QKeySequence()}
          << P{"timeline.move_tail_to_playhead", QKeySequence()}
          << P{"timeline.select_same_label", QKeySequence()}
          << P{"timeline.select_forward", QKeySequence()}
          << P{"timeline.select_backward", QKeySequence()}
          << P{"timeline.blade_all", QKeySequence("Ctrl+Shift+K")}
          << P{"timeline.lift", QKeySequence()}
          << P{"timeline.duplicate", QKeySequence("Ctrl+D")}
          << P{"timeline.nudge_left", QKeySequence("Alt+Left")}
          << P{"timeline.nudge_right", QKeySequence("Alt+Right")}
          << P{"timeline.nudge_left10", QKeySequence("Alt+Shift+Left")}
          << P{"timeline.nudge_right10", QKeySequence("Alt+Shift+Right")}
          << P{"timeline.close_all_gaps", QKeySequence()};
    return table;
}

QKeySequence ShortcutManager::presetSequence(Preset p, const QString& actionId)
{
    const auto table = presetBindingTable(p);
    for (const auto& pair : table) {
        if (pair.first == actionId)
            return pair.second;
    }
    return QKeySequence();
}

// ---------------------------------------------------------------------------
// ShortcutManager
// ---------------------------------------------------------------------------
ShortcutManager::ShortcutManager(QObject* parent)
    : QObject(parent)
{
}

void ShortcutManager::registerAction(QAction*       action,
                                     const QString& actionId,
                                     const QString& displayName,
                                     const QString& category)
{
    // Update pointer if already registered
    if (m_actions.contains(actionId)) {
        m_actions[actionId] = action;
        return;
    }

    Binding b;
    b.actionId       = actionId;
    b.displayName    = displayName;
    b.category       = category;
    b.sequence       = action ? action->shortcut() : QKeySequence();
    b.defaultSequence = b.sequence;

    m_bindings.append(b);
    m_actions[actionId] = action;
}

QList<Binding> ShortcutManager::bindings() const
{
    return m_bindings;
}

Binding ShortcutManager::bindingFor(const QString& actionId) const
{
    for (const Binding& b : m_bindings) {
        if (b.actionId == actionId)
            return b;
    }
    return Binding{};
}

void ShortcutManager::setBinding(const QString& actionId, const QKeySequence& seq)
{
    for (Binding& b : m_bindings) {
        if (b.actionId == actionId) {
            b.sequence = seq;
            QPointer<QAction> act = m_actions.value(actionId);
            if (act)
                act->setShortcut(seq);
            emit bindingsChanged();
            return;
        }
    }
}

Preset ShortcutManager::currentPreset() const
{
    return m_currentPreset;
}

void ShortcutManager::applyPreset(Preset p)
{
    m_currentPreset = p;
    applyPresetInternal(p);
    emit bindingsChanged();
}

void ShortcutManager::applyPresetInternal(Preset p)
{
    for (Binding& b : m_bindings) {
        QKeySequence seq;
        if (p == Preset::VEditor) {
            seq = b.defaultSequence;
        } else {
            seq = presetSequence(p, b.actionId);
            if (seq.isEmpty())
                seq = b.defaultSequence;
        }
        b.sequence = seq;
        QPointer<QAction> act = m_actions.value(b.actionId);
        if (act)
            act->setShortcut(seq);
    }
}

QString ShortcutManager::presetDisplayName(Preset p)
{
    switch (p) {
    case Preset::VEditor:    return QStringLiteral("v-simple-editor");
    case Preset::Premiere:   return QStringLiteral("Premiere Pro 風");
    case Preset::FinalCutPro: return QStringLiteral("Final Cut Pro 風");
    case Preset::DaVinci:    return QStringLiteral("DaVinci Resolve 風");
    }
    return QString();
}

QList<Preset> ShortcutManager::availablePresets()
{
    return {Preset::VEditor, Preset::Premiere, Preset::FinalCutPro, Preset::DaVinci};
}

void ShortcutManager::resetAllToDefaults()
{
    applyPreset(Preset::VEditor);
}

void ShortcutManager::loadFromSettings()
{
    QSettings settings(QStringLiteral("VSimpleEditor"), QStringLiteral("Shortcuts"));

    // Restore preset
    const QString presetStr = settings.value(QStringLiteral("preset"),
                                              QStringLiteral("VEditor")).toString();
    Preset p = Preset::VEditor;
    if (presetStr == QLatin1String("Premiere"))
        p = Preset::Premiere;
    else if (presetStr == QLatin1String("FinalCutPro"))
        p = Preset::FinalCutPro;
    else if (presetStr == QLatin1String("DaVinci"))
        p = Preset::DaVinci;
    m_currentPreset = p;

    // Restore individual bindings
    settings.beginGroup(QStringLiteral("bindings"));
    const QStringList keys = settings.childKeys();
    for (const QString& actionId : keys) {
        // Only apply to registered actions
        bool registered = false;
        for (const Binding& b : m_bindings) {
            if (b.actionId == actionId) { registered = true; break; }
        }
        if (!registered)
            continue;

        const QString seqStr = settings.value(actionId).toString();
        QKeySequence seq(seqStr);
        setBinding(actionId, seq);
    }
    settings.endGroup();
}

void ShortcutManager::saveToSettings() const
{
    QSettings settings(QStringLiteral("VSimpleEditor"), QStringLiteral("Shortcuts"));

    // Save preset name
    QString presetStr;
    switch (m_currentPreset) {
    case Preset::VEditor:     presetStr = QStringLiteral("VEditor");     break;
    case Preset::Premiere:    presetStr = QStringLiteral("Premiere");    break;
    case Preset::FinalCutPro: presetStr = QStringLiteral("FinalCutPro"); break;
    case Preset::DaVinci:     presetStr = QStringLiteral("DaVinci");     break;
    }
    settings.setValue(QStringLiteral("preset"), presetStr);

    // Save individual bindings
    settings.beginGroup(QStringLiteral("bindings"));
    for (const Binding& b : m_bindings) {
        settings.setValue(b.actionId, b.sequence.toString());
    }
    settings.endGroup();
}

QList<Conflict> ShortcutManager::findConflicts() const
{
    QMap<QString, Conflict> bySeq;
    for (const Binding& b : m_bindings) {
        if (b.sequence.isEmpty())
            continue;
        const QString key = b.sequence.toString(QKeySequence::PortableText);
        if (key.isEmpty())
            continue;
        Conflict& c = bySeq[key];
        c.sequence = b.sequence;
        c.actionIds.append(b.actionId);
        c.displayNames.append(b.displayName.isEmpty() ? b.actionId : b.displayName);
    }

    QList<Conflict> out;
    for (auto it = bySeq.constBegin(); it != bySeq.constEnd(); ++it) {
        if (it.value().actionIds.size() > 1)
            out.append(it.value());
    }
    return out;
}

QStringList ShortcutManager::conflictingActionsFor(const QKeySequence& seq,
                                                   const QString& excludeActionId) const
{
    QStringList conflicts;
    if (seq.isEmpty())
        return conflicts;
    const QString target = seq.toString(QKeySequence::PortableText);
    for (const Binding& b : m_bindings) {
        if (b.actionId == excludeActionId || b.sequence.isEmpty())
            continue;
        if (b.sequence.toString(QKeySequence::PortableText) == target)
            conflicts.append(b.actionId);
    }
    return conflicts;
}

bool ShortcutManager::assignBindingResolvingConflicts(const QString& actionId,
                                                      const QKeySequence& seq,
                                                      QStringList* clearedActionIds)
{
    int targetIdx = -1;
    for (int i = 0; i < m_bindings.size(); ++i) {
        if (m_bindings[i].actionId == actionId) {
            targetIdx = i;
            break;
        }
    }
    if (targetIdx < 0)
        return false;

    const QString targetKey = seq.isEmpty() ? QString() : seq.toString(QKeySequence::PortableText);
    if (!targetKey.isEmpty()) {
        for (Binding& b : m_bindings) {
            if (b.actionId == actionId || b.sequence.isEmpty())
                continue;
            if (b.sequence.toString(QKeySequence::PortableText) == targetKey) {
                b.sequence = QKeySequence();
                if (QPointer<QAction> act = m_actions.value(b.actionId))
                    act->setShortcut(QKeySequence());
                if (clearedActionIds)
                    clearedActionIds->append(b.actionId);
            }
        }
    }

    m_bindings[targetIdx].sequence = seq;
    if (QPointer<QAction> act = m_actions.value(actionId))
        act->setShortcut(seq);
    emit bindingsChanged();
    return true;
}

QList<Conflict> ShortcutManager::auditPreset(Preset p)
{
    const auto table = presetBindingTable(p);
    QMap<QString, Conflict> bySeq;
    for (const auto& pair : table) {
        if (pair.second.isEmpty())
            continue;
        const QString key = pair.second.toString(QKeySequence::PortableText);
        if (key.isEmpty())
            continue;
        Conflict& c = bySeq[key];
        c.sequence = pair.second;
        c.actionIds.append(pair.first);
        c.displayNames.append(pair.first);
    }
    QList<Conflict> out;
    for (auto it = bySeq.constBegin(); it != bySeq.constEnd(); ++it) {
        if (it.value().actionIds.size() > 1)
            out.append(it.value());
    }
    return out;
}

QList<Conflict> ShortcutManager::auditWidgetActions(const QWidget* root)
{
    if (!root)
        return {};

    QSet<const QAction*> seen;
    QList<const QAction*> actions;
    auto collectFrom = [&](const QWidget* w) {
        for (const QAction* a : w->actions()) {
            if (a && !seen.contains(a)) {
                seen.insert(a);
                actions.append(a);
            }
        }
    };
    collectFrom(root);
    const auto children = root->findChildren<QWidget*>();
    for (const QWidget* child : children)
        collectFrom(child);

    QMap<QString, Conflict> bySeq;
    for (const QAction* a : actions) {
        if (!a->isEnabled())
            continue;
        const auto ctx = a->shortcutContext();
        if (ctx != Qt::WindowShortcut && ctx != Qt::ApplicationShortcut)
            continue;
        for (const QKeySequence& seq : a->shortcuts()) {
            if (seq.isEmpty())
                continue;
            const QString key = seq.toString(QKeySequence::PortableText);
            if (key.isEmpty())
                continue;
            Conflict& c = bySeq[key];
            c.sequence = seq;
            const QString id = a->objectName().isEmpty() ? a->text() : a->objectName();
            c.actionIds.append(id);
            c.displayNames.append(a->text());
        }
    }

    QList<Conflict> out;
    for (auto it = bySeq.constBegin(); it != bySeq.constEnd(); ++it) {
        if (it.value().actionIds.size() > 1)
            out.append(it.value());
    }
    return out;
}

QJsonObject ShortcutManager::exportKeymapJson() const
{
    QJsonObject root;
    root[QStringLiteral("preset")] = presetDisplayName(m_currentPreset);
    QJsonObject bindingsObj;
    for (const Binding& b : m_bindings)
        bindingsObj[b.actionId] = b.sequence.toString(QKeySequence::PortableText);
    root[QStringLiteral("bindings")] = bindingsObj;
    return root;
}

int ShortcutManager::importKeymapJson(const QJsonObject& obj, bool clearConflicts)
{
    const QJsonObject bindingsObj = obj.value(QStringLiteral("bindings")).toObject();
    if (bindingsObj.isEmpty())
        return 0;

    int applied = 0;
    for (auto it = bindingsObj.constBegin(); it != bindingsObj.constEnd(); ++it) {
        if (!it.value().isString())
            continue;
        const QString actionId = it.key();
        const QKeySequence seq(it.value().toString(), QKeySequence::PortableText);
        if (clearConflicts) {
            if (assignBindingResolvingConflicts(actionId, seq))
                ++applied;
        } else {
            bool found = false;
            for (const Binding& b : m_bindings) {
                if (b.actionId == actionId) { found = true; break; }
            }
            if (found) {
                setBinding(actionId, seq);
                ++applied;
            }
        }
    }
    return applied;
}

} // namespace shortcut
