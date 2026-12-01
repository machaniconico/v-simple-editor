#pragma once

#include <QJsonObject>
#include <QString>
#include <QVector>

namespace transcript {

struct TranscriptWord {
    QString text;
    double startSec = 0.0;
    double endSec = 0.0;
    double confidence = 1.0;
    bool deleted = false;
};

struct CutInterval {
    double startSec = 0.0;
    double endSec = 0.0;
    QString reason;
};

// Word-level timestamped transcript model for text-based NLE ripple editing
// (Premiere Pro / DaVinci Resolve / CapCut style text-driven cuts & filler removal).
class TranscriptDocument
{
public:
    QVector<TranscriptWord> words;

    // Marks Japanese & English filler words ("えー", "あの", "um", "uh", etc.) as deleted.
    int markFillerWordsDeleted();

    // Marks all words containing `substring` (case-insensitive) as deleted.
    int markPhraseDeleted(const QString &substring);

    // Computes sorted, merged non-overlapping timeline cut intervals from deleted words
    // and optional silence pauses >= `minPauseSec` (disabled when <= 0).
    QVector<CutInterval> computeCutIntervals(double minPauseSec = 0.0, double padSec = 0.0) const;

    // Returns concatenated surviving (non-deleted) transcript text.
    QString editedTranscriptText() const;

    // SRT import / export
    QString exportSrt(double maxBlockDurationSec = 4.0) const;
    static TranscriptDocument importSrt(const QString &srtContent);

    // JSON persistence
    QJsonObject toJson() const;
    static TranscriptDocument fromJson(const QJsonObject &obj);
};

} // namespace transcript
