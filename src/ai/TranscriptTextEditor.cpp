#include "TranscriptTextEditor.h"

#include <QJsonArray>
#include <QRegularExpression>
#include <QSet>
#include <algorithm>
#include <cmath>

namespace transcript {

namespace {

QString formatSrtTime(double sec)
{
    const qint64 msTotal = qMax<qint64>(0, static_cast<qint64>(std::llround(sec * 1000.0)));
    const qint64 h = msTotal / 3600000;
    const qint64 m = (msTotal % 3600000) / 60000;
    const qint64 s = (msTotal % 60000) / 1000;
    const qint64 ms = msTotal % 1000;
    return QStringLiteral("%1:%2:%3,%4")
        .arg(h, 2, 10, QChar('0'))
        .arg(m, 2, 10, QChar('0'))
        .arg(s, 2, 10, QChar('0'))
        .arg(ms, 3, 10, QChar('0'));
}

double parseSrtTime(const QString &ts)
{
    static const QRegularExpression re(QStringLiteral(R"((\d+):(\d+):(\d+)[,.](\d+))"));
    const auto m = re.match(ts.trimmed());
    if (!m.hasMatch())
        return 0.0;
    const double frac = (QStringLiteral("0.") + m.captured(4)).toDouble();
    return m.captured(1).toDouble() * 3600.0
         + m.captured(2).toDouble() * 60.0
         + m.captured(3).toDouble()
         + frac;
}

} // namespace

int TranscriptDocument::markFillerWordsDeleted()
{
    static const QSet<QString> kFillers = {
        QStringLiteral("えー"), QStringLiteral("えーと"), QStringLiteral("えっと"),
        QStringLiteral("あの"), QStringLiteral("あのー"), QStringLiteral("まあ"),
        QStringLiteral("そのー"), QStringLiteral("うーん"),
        QStringLiteral("um"), QStringLiteral("uh"), QStringLiteral("erm"),
        QStringLiteral("hmm"), QStringLiteral("uhh"), QStringLiteral("umm")
    };
    int count = 0;
    for (auto &w : words) {
        const QString norm = w.text.trimmed().toLower()
            .remove(QRegularExpression(QStringLiteral(R"([,\.\!\?、。])")));
        if (!w.deleted && kFillers.contains(norm)) {
            w.deleted = true;
            ++count;
        }
    }
    return count;
}

int TranscriptDocument::markPhraseDeleted(const QString &substring)
{
    const QString needle = substring.trimmed();
    if (needle.isEmpty())
        return 0;
    int count = 0;
    for (auto &w : words) {
        if (!w.deleted && w.text.contains(needle, Qt::CaseInsensitive)) {
            w.deleted = true;
            ++count;
        }
    }
    return count;
}

QVector<CutInterval> TranscriptDocument::computeCutIntervals(double minPauseSec, double padSec) const
{
    const double safePause = std::isfinite(minPauseSec) ? std::max(0.0, minPauseSec) : 0.0;
    const double safePad = std::isfinite(padSec) ? std::max(0.0, padSec) : 0.0;

    QVector<CutInterval> raw;
    for (const auto &w : words) {
        if (!std::isfinite(w.startSec) || !std::isfinite(w.endSec))
            continue;
        if (w.deleted && w.endSec > w.startSec) {
            CutInterval ci;
            ci.startSec = qMax(0.0, w.startSec - safePad);
            ci.endSec = w.endSec + safePad;
            ci.reason = QStringLiteral("deleted_word:%1").arg(w.text);
            raw.append(ci);
        }
    }

    if (safePause > 0.0 && words.size() >= 2) {
        // 1. Any individual inter-word silence gap (including adjacent to deleted fillers)
        for (int i = 0; i + 1 < words.size(); ++i) {
            if (!std::isfinite(words[i].endSec) || !std::isfinite(words[i + 1].startSec))
                continue;
            const double gap = words[i + 1].startSec - words[i].endSec;
            if (gap >= safePause) {
                CutInterval ci;
                ci.startSec = qMax(0.0, words[i].endSec);
                ci.endSec = words[i + 1].startSec;
                ci.reason = QStringLiteral("silence_gap");
                raw.append(ci);
            }
        }
        // 2. Combined non-speech silence between consecutive surviving (!deleted) words
        int prevKept = -1;
        for (int i = 0; i < words.size(); ++i) {
            if (!std::isfinite(words[i].startSec) || !std::isfinite(words[i].endSec))
                continue;
            if (words[i].deleted)
                continue;
            if (prevKept >= 0 && i > prevKept + 1) {
                double silenceSum = 0.0;
                for (int k = prevKept; k < i; ++k) {
                    if (std::isfinite(words[k].endSec) && std::isfinite(words[k + 1].startSec))
                        silenceSum += std::max(0.0, words[k + 1].startSec - words[k].endSec);
                }
                if (silenceSum >= safePause && words[i].startSec > words[prevKept].endSec) {
                    CutInterval ci;
                    ci.startSec = qMax(0.0, words[prevKept].endSec);
                    ci.endSec = words[i].startSec;
                    ci.reason = QStringLiteral("silence_gap");
                    raw.append(ci);
                }
            }
            prevKept = i;
        }
    }

    std::sort(raw.begin(), raw.end(), [](const CutInterval &a, const CutInterval &b) {
        if (a.startSec != b.startSec)
            return a.startSec < b.startSec;
        return a.endSec < b.endSec;
    });

    QVector<CutInterval> merged;
    for (const auto &ci : raw) {
        if (!merged.isEmpty() && ci.startSec <= merged.last().endSec + 1e-4) {
            merged.last().endSec = qMax(merged.last().endSec, ci.endSec);
        } else {
            merged.append(ci);
        }
    }
    return merged;
}

QString TranscriptDocument::editedTranscriptText() const
{
    QStringList parts;
    for (const auto &w : words) {
        if (!w.deleted && !w.text.trimmed().isEmpty())
            parts.append(w.text.trimmed());
    }
    return parts.join(QStringLiteral(" "));
}

QString TranscriptDocument::exportSrt(double maxBlockDurationSec) const
{
    QString out;
    int blockIdx = 1;
    QStringList curWords;
    double blockStart = -1.0;
    double blockEnd = 0.0;

    auto flush = [&]() {
        if (curWords.isEmpty())
            return;
        out += QStringLiteral("%1\n%2 --> %3\n%4\n\n")
            .arg(blockIdx++)
            .arg(formatSrtTime(blockStart), formatSrtTime(blockEnd), curWords.join(QStringLiteral(" ")));
        curWords.clear();
        blockStart = -1.0;
    };

    for (const auto &w : words) {
        if (w.deleted) {
            flush();
            continue;
        }
        if (blockStart < 0.0) {
            blockStart = w.startSec;
            blockEnd = w.endSec;
            curWords.append(w.text);
        } else if (w.endSec - blockStart > maxBlockDurationSec || curWords.size() >= 10) {
            flush();
            blockStart = w.startSec;
            blockEnd = w.endSec;
            curWords.append(w.text);
        } else {
            blockEnd = w.endSec;
            curWords.append(w.text);
        }
    }
    flush();
    return out;
}

TranscriptDocument TranscriptDocument::importSrt(const QString &srtContent)
{
    TranscriptDocument doc;
    const QString normalized = QString(srtContent).replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    const QStringList blocks = normalized.split(QStringLiteral("\n\n"), Qt::SkipEmptyParts);
    for (const QString &blk : blocks) {
        const QStringList lines = blk.split(QChar('\n'), Qt::SkipEmptyParts);
        if (lines.size() < 3)
            continue;
        const int arrowIdx = lines[1].indexOf(QStringLiteral("-->"));
        if (arrowIdx < 0)
            continue;
        const double st = parseSrtTime(lines[1].left(arrowIdx));
        const double en = parseSrtTime(lines[1].mid(arrowIdx + 3));
        const QString text = lines.mid(2).join(QStringLiteral(" ")).trimmed();
        const QStringList tokens = text.split(QRegularExpression(QStringLiteral(R"(\s+)")), Qt::SkipEmptyParts);
        if (tokens.isEmpty() || en <= st)
            continue;
        const double step = (en - st) / static_cast<double>(tokens.size());
        for (int i = 0; i < tokens.size(); ++i) {
            TranscriptWord w;
            w.text = tokens[i];
            w.startSec = st + step * i;
            w.endSec = st + step * (i + 1);
            doc.words.append(w);
        }
    }
    return doc;
}

QJsonObject TranscriptDocument::toJson() const
{
    QJsonArray arr;
    for (const auto &w : words) {
        arr.append(QJsonObject{
            {QStringLiteral("text"), w.text},
            {QStringLiteral("startSec"), w.startSec},
            {QStringLiteral("endSec"), w.endSec},
            {QStringLiteral("confidence"), w.confidence},
            {QStringLiteral("deleted"), w.deleted}
        });
    }
    return QJsonObject{{QStringLiteral("version"), 1}, {QStringLiteral("words"), arr}};
}

TranscriptDocument TranscriptDocument::fromJson(const QJsonObject &obj)
{
    TranscriptDocument doc;
    const QJsonArray arr = obj.value(QStringLiteral("words")).toArray();
    for (const QJsonValue &v : arr) {
        const QJsonObject o = v.toObject();
        TranscriptWord w;
        w.text = o.value(QStringLiteral("text")).toString();
        const double rawStart = o.value(QStringLiteral("startSec")).toDouble(0.0);
        const double rawEnd = o.value(QStringLiteral("endSec")).toDouble(0.0);
        const double rawConf = o.value(QStringLiteral("confidence")).toDouble(1.0);
        w.startSec = std::isfinite(rawStart) ? std::max(0.0, rawStart) : 0.0;
        w.endSec = std::isfinite(rawEnd) ? std::max(w.startSec, rawEnd) : w.startSec;
        w.confidence = std::isfinite(rawConf) ? std::clamp(rawConf, 0.0, 1.0) : 1.0;
        w.deleted = o.value(QStringLiteral("deleted")).toBool(false);
        doc.words.append(w);
    }
    return doc;
}

} // namespace transcript
