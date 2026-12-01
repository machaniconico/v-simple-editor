#pragma once

#include <QJsonObject>
#include <QString>
#include <QVector>

namespace collab {

struct ReviewComment {
    QString id;
    QString author;
    double timeSec = 0.0;
    QString text;
    QString color = QStringLiteral("#3B82F6");
    bool resolved = false;
    qint64 updatedAtMs = 0;
    QVector<QString> replies;
};

// Frame-accurate collaborative review session supporting Frame.io-compatible JSON,
// Resolve/Premiere CMX 3600 marker EDL export, and deterministic LWW + reply-union merge.
class ReviewSession
{
public:
    QString projectName;
    double fps = 30.0;
    QVector<ReviewComment> comments;

    int openCount() const;
    int resolvedCount() const;

    QJsonObject toFrameIoJson() const;
    static ReviewSession fromFrameIoJson(const QJsonObject &obj);

    QString exportEdlMarkers() const;

    // Conflict-free merge: union by comment ID, Last-Write-Wins on metadata, union on replies.
    static ReviewSession mergeSessions(const ReviewSession &local, const ReviewSession &remote);
};

} // namespace collab
