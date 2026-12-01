#include "ReviewCommentExchange.h"

#include <QHash>
#include <QJsonArray>
#include <algorithm>
#include <cmath>

namespace collab {

namespace {

QString formatSmpte(double sec, double fps)
{
    const double safeFps = (fps > 1.0) ? fps : 30.0;
    const int totalFrames = qMax(0, static_cast<int>(std::llround(sec * safeFps)));
    const int fpsInt = qMax(1, static_cast<int>(std::llround(safeFps)));
    const int ff = totalFrames % fpsInt;
    const int totalSec = totalFrames / fpsInt;
    const int ss = totalSec % 60;
    const int mm = (totalSec / 60) % 60;
    const int hh = totalSec / 3600;
    return QStringLiteral("%1:%2:%3:%4")
        .arg(hh, 2, 10, QChar('0')).arg(mm, 2, 10, QChar('0'))
        .arg(ss, 2, 10, QChar('0')).arg(ff, 2, 10, QChar('0'));
}

} // namespace

int ReviewSession::openCount() const
{
    int n = 0;
    for (const auto &c : comments)
        if (!c.resolved) ++n;
    return n;
}

int ReviewSession::resolvedCount() const
{
    int n = 0;
    for (const auto &c : comments)
        if (c.resolved) ++n;
    return n;
}

QJsonObject ReviewSession::toFrameIoJson() const
{
    QJsonArray arr;
    for (const auto &c : comments) {
        QJsonArray reps;
        for (const QString &r : c.replies)
            reps.append(r);
        arr.append(QJsonObject{
            {QStringLiteral("id"), c.id},
            {QStringLiteral("author"), c.author},
            {QStringLiteral("timestamp"), c.timeSec},
            {QStringLiteral("timecode"), formatSmpte(c.timeSec, fps)},
            {QStringLiteral("text"), c.text},
            {QStringLiteral("color"), c.color},
            {QStringLiteral("completed"), c.resolved},
            {QStringLiteral("updatedAtMs"), c.updatedAtMs},
            {QStringLiteral("replies"), reps}
        });
    }
    return QJsonObject{
        {QStringLiteral("schema"), QStringLiteral("vsimpleeditor.review.v1")},
        {QStringLiteral("projectName"), projectName},
        {QStringLiteral("fps"), fps},
        {QStringLiteral("comments"), arr}
    };
}

ReviewSession ReviewSession::fromFrameIoJson(const QJsonObject &obj)
{
    ReviewSession s;
    s.projectName = obj.value(QStringLiteral("projectName")).toString();
    s.fps = obj.value(QStringLiteral("fps")).toDouble(30.0);
    const QJsonArray arr = obj.value(QStringLiteral("comments")).toArray();
    for (const QJsonValue &v : arr) {
        const QJsonObject o = v.toObject();
        ReviewComment c;
        c.id = o.value(QStringLiteral("id")).toString();
        c.author = o.value(QStringLiteral("author")).toString();
        c.timeSec = o.value(QStringLiteral("timestamp")).toDouble();
        c.text = o.value(QStringLiteral("text")).toString();
        c.color = o.value(QStringLiteral("color")).toString(QStringLiteral("#3B82F6"));
        c.resolved = o.value(QStringLiteral("completed")).toBool(false);
        c.updatedAtMs = static_cast<qint64>(o.value(QStringLiteral("updatedAtMs")).toDouble());
        const QJsonArray reps = o.value(QStringLiteral("replies")).toArray();
        for (const QJsonValue &rv : reps)
            c.replies.append(rv.toString());
        s.comments.append(c);
    }
    return s;
}

QString ReviewSession::exportEdlMarkers() const
{
    QString out;
    out += QStringLiteral("TITLE: %1\nFCM: NON-DROP FRAME\n\n")
               .arg(projectName.isEmpty() ? QStringLiteral("REVIEW_MARKERS") : projectName);
    int idx = 1;
    for (const auto &c : comments) {
        const QString tcIn  = formatSmpte(c.timeSec, fps);
        const QString tcOut = formatSmpte(c.timeSec + (1.0 / qMax(1.0, fps)), fps);
        const QString colorName = c.resolved ? QStringLiteral("ResolveColorGreen") : QStringLiteral("ResolveColorBlue");
        out += QStringLiteral("%1  001      V     C        %2 %3 %2 %3\n")
                   .arg(idx++, 3, 10, QChar('0')).arg(tcIn, tcOut);
        out += QStringLiteral(" |C:%1 |M:[%2] %3 |D:1\n\n")
                   .arg(colorName, c.author, c.text);
    }
    return out;
}

ReviewSession ReviewSession::mergeSessions(const ReviewSession &local, const ReviewSession &remote)
{
    ReviewSession out;
    out.projectName = !local.projectName.isEmpty() ? local.projectName : remote.projectName;
    out.fps = (local.fps > 1.0) ? local.fps : remote.fps;

    QHash<QString, ReviewComment> byId;
    auto insertOrMerge = [&](const ReviewComment &c) {
        if (c.id.isEmpty())
            return;
        auto it = byId.find(c.id);
        if (it == byId.end()) {
            byId.insert(c.id, c);
            return;
        }
        ReviewComment merged = (c.updatedAtMs > it->updatedAtMs) ? c : *it;
        // Preserve union of replies from both sides
        QVector<QString> allReplies = it->replies;
        for (const QString &r : c.replies) {
            if (!allReplies.contains(r))
                allReplies.append(r);
        }
        merged.replies = allReplies;
        *it = merged;
    };

    for (const auto &c : local.comments)  insertOrMerge(c);
    for (const auto &c : remote.comments) insertOrMerge(c);

    for (auto it = byId.cbegin(); it != byId.cend(); ++it)
        out.comments.append(it.value());

    std::sort(out.comments.begin(), out.comments.end(), [](const ReviewComment &a, const ReviewComment &b) {
        if (std::abs(a.timeSec - b.timeSec) > 1e-6)
            return a.timeSec < b.timeSec;
        return a.id < b.id;
    });
    return out;
}

} // namespace collab
