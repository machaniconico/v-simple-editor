#pragma once

#include <QObject>
#include <QHash>
#include <QVector>
#include <QStack>
#include <QStringList>
#include <functional>
#include "Timeline.h"

// ABI note: UndoManager does NOT persist across sessions, so adding fields
// here is always backward-compatible — no migration needed. New fields
// default to -1 (no selection) and any stale undo entry that lacks them will
// simply clear the selection on that axis during restore.
struct TimelineState {
    // One ClipInfo vector per VIDEO row (videoTracks[0] = V1, [1] = V2, ...)
    // and per AUDIO row (audioTracks[0] = A1, [1] = A2, ...). Earlier
    // single-track versions only stored V1+A1 here, so undo silently
    // dropped any clip that lived on V2/V3 — this multi-track layout
    // restores the whole timeline state.
    QVector<QVector<ClipInfo>> videoTracks;
    QVector<QVector<ClipInfo>> audioTracks;
    // Project/timeline-level generated captions.  Keeping these outside
    // ClipInfo prevents split/copy/delete/reorder from multiplying or losing
    // the canonical word-caption set.
    QVector<EnhancedTextOverlay> generatedCaptionOverlays;
    // Legacy V1-relative selection (kept for source compatibility).
    int selectedClip = -1;
    // V2+ track-aware selection: (track index, clip index) — -1 means
    // no selection. Populated by currentState() and honoured by
    // restoreState() so Ctrl+Z doesn't clear a selection on V2/V3.
    int selectedVideoTrackIndex = -1;
    int selectedVideoClipIndex = -1;
    int selectedAudioTrackIndex = -1;
    int selectedAudioClipIndex = -1;
    int activeVideoTrackIndex = -1;
    int activeAudioTrackIndex = -1;
    double playheadPos = 0.0;
    QVector<QString> videoTrackNames, audioTrackNames;
    QVector<QColor> videoTrackColors, audioTrackColors;
    QVector<double> audioTrackGains;
    QVector<double> audioTrackPans;
    QJsonObject externalTrackState;
    // US-2106: Timeline::trackFlagsToJson (lock / mute / solo / hide). Empty =
    // not captured: restore leaves the live flags alone.
    QJsonObject trackFlags;
    // Bus routing snapshot (MainWindow::m_audioBusRouting stays the SSOT) taken
    // through Timeline::setBusRoutingBridge. Empty = not captured: restore skips it.
    QJsonObject audioBusRouting;
    // US-1302: MainWindow's position-keyed sidecars, taken through
    // Timeline::setSidecarStateHooks. Empty = not captured: restore skips it.
    QJsonObject sidecarState;
    // Identity of the track structure, shared by ordinary edits. A new
    // add/remove/move gets a fresh revision, including compound operations.
    quint64 trackStructureRevision = 0;
    QHash<QString, QString> clipParentEntries;
    QHash<QString, TimelineTrackMatteEntry> trackMatteEntries;
    QHash<QString, RotoClipEntry> rotoEntries;
    // スナップショット時のプロジェクト出力ジオメトリ。SNS プリセット(プロジェクトを
    // 9:16 にリサイズする)適用後の Ctrl+Z が、クリップの fit だけでなく**元の
    // プロジェクトサイズも**復元できるよう捕捉する。これが無いと undo は fit を戻すが
    // プロジェクトは 9:16 のまま残り、元アスペクトのクリップが 9:16 を充填=縦伸び。
    // projectWidth <= 0 = 未捕捉(レガシー/空ベースライン): restore はサイズをスキップ。
    int projectWidth = -1;
    int projectHeight = -1;
    bool projectExplicitOutput = false;
};

class UndoManager : public QObject
{
    Q_OBJECT

public:
    explicit UndoManager(QObject *parent = nullptr);

    void saveState(const TimelineState &state, const QString &description,
                   const QVector<Marker> &addedMarkers = {},
                   const QVector<Marker> &removedMarkers = {});
    bool canUndo() const { return m_undoStack.size() > 1; }
    bool canRedo() const { return !m_redoStack.isEmpty(); }

    TimelineState undo();
    TimelineState redo();

    QString undoDescription() const;
    QString redoDescription() const;

    int indexOfId(quint64 id) const;
    quint64 currentId() const { return m_undoStack.isEmpty() ? 0 : m_undoStack.top().id; }
    int currentIndex() const { return m_undoStack.size() - 1; }

    // saveState の累積回数。MAX_UNDO で先頭が落ちて size が変わらなくても増えるので、
    // 「この操作で undo が積まれたか」は currentIndex の差分ではなくこの値で判定する。
    quint64 saveSerial() const { return m_saveSerial; }

    static constexpr int MAX_UNDO = 100;

    QStringList historyDescriptions() const;

    bool jumpTo(int index);

    void clear();
    void clearAddedMarkers();
    void updateCurrentExternalTrackState(const QJsonObject &state);
    // Sets the current entry's projectExplicitOutput (an explicit-output-only
    // settings change records no undo point of its own). No-op when empty.
    void updateCurrentProjectOutput(bool explicitOutput);
    // Replaces the current entry's state (description kept) for an edit that
    // records no undo point of its own. Drops the redo stack, leaves saveSerial
    // unchanged and signals only when redo entries were dropped. No-op when empty.
    void updateCurrentState(const TimelineState &state);

    // Clean state = the id of the entry that was last saved. Every saveState gets a
    // new, monotonic id, so a clean entry dropped by MAX_UNDO or by a redo branch
    // never comes back to the top. updateCurrentState makes the clean entry
    // unreachable (its content no longer matches the saved file).
    void markClean();
    bool isClean() const;

signals:
    void stateChanged();
    void historyChanged();
    void stateJumpRequested(const TimelineState &state);
    // Direct connection: on undo the timeline returns the live versions for redo.
    void undoAddedMarkers(QVector<Marker> &markers);
    void redoAddedMarkers(const QVector<Marker> &markers);
    // Emitted when isClean() changes (saveState / undo / redo / clear /
    // updateCurrentState / markClean).
    void cleanChanged();

private:
    struct Entry {
        TimelineState state;
        QString description;
        quint64 id = 0;
        QVector<Marker> addedMarkers;
        QVector<Marker> removedMarkers;
    };

    QStack<Entry> m_undoStack;
    QStack<Entry> m_redoStack;
    quint64 m_saveSerial = 0;
    quint64 m_cleanEntryId = 0; // 0 = unreachable
};
