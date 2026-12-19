#include "XmemlImport.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QMap>
#include <QSet>
#include <QUrl>
#include <QXmlStreamReader>

#include <algorithm>
#include <cmath>

namespace xmeml {

namespace {

constexpr int kMaxXmlDepth = 128;

bool checkXmlDepth(QXmlStreamReader &r, int depth)
{
    if (depth <= kMaxXmlDepth)
        return true;
    r.raiseError(QStringLiteral("FCP7 XML の入れ子が深すぎます (上限 %1 段)").arg(kMaxXmlDepth));
    return false;
}

struct FileDef {
    QString id;
    QString name;
    QString pathUrl;
    double durationFrames = 0.0;
    double fps = 0.0;
};

struct RawMarker {
    QString name;
    QString comment;
    double inFrame = 0.0;
    double outFrame = -1.0;
    QColor color;
};

struct RawTransition {
    double startFrame = 0.0;
    double endFrame = 0.0;
    QString name;
    QString effectId;
    QString alignment; // start, center, end, start-black, end-black
    // Neighbouring <clipitem> indices in XML track order (-1 = none directly adjacent).
    int prevClip = -1;
    int nextClip = -1;
};

struct RawClipItem {
    QString id;
    QString name;
    QString fileId;
    FileDef inlineFile;
    QString sequenceRefId;
    bool hasStart = false;
    bool hasEnd = false;
    bool hasIn = false;
    bool hasOut = false;
    double startFrame = -1.0;
    double endFrame = -1.0;
    double inFrame = 0.0;
    double outFrame = 0.0;
    double durationFrames = 0.0;
    double fps = 0.0;
    bool enabled = true;
    double speed = 1.0;
    bool reversed = false;
    double volume = 1.0;
    double opacity = 1.0;
    int sourceTrackIndex = 0; // <sourcetrack><trackindex> (1=L, 2=R for split-mono audio)
    QStringList linkedClipIds;
    QVector<RawMarker> markers;
    // Neighbouring <transitionitem> indices in XML track order (-1 = none directly adjacent).
    int prevTransition = -1;
    int nextTransition = -1;
};

struct RawTrack {
    bool isAudio = false;
    bool enabled = true;
    QVector<RawClipItem> clips;
    QVector<RawTransition> transitions;
};

struct RawSequence {
    QString id;
    QString name;
    double fps = 30.0; // timing fallback when no <rate> is present
    int width = 0;     // 0 = not stated (inherit the project resolution)
    int height = 0;
    QVector<RawTrack> videoTracks;
    QVector<RawTrack> audioTracks;
    QVector<RawMarker> markers;
    // True when the element had child content (a definition), false for an
    // id-only reference such as <sequence id="x"/>.
    bool hasContent = false;
};

RawSequence parseSequenceElement(QXmlStreamReader &r,
                                 QHash<QString, FileDef> &fileTable,
                                 QStringList &warnings,
                                 QVector<RawSequence> &nestedOut,
                                 int depth);

double parseRateElement(QXmlStreamReader &r, double fallbackFps)
{
    double timebase = 0.0;
    bool ntsc = false;
    while (r.readNextStartElement()) {
        if (r.name() == QLatin1String("timebase")) {
            bool ok = false;
            const double tb = r.readElementText().trimmed().toDouble(&ok);
            if (ok && tb > 0.0)
                timebase = tb;
        } else if (r.name() == QLatin1String("ntsc")) {
            const QString v = r.readElementText().trimmed().toUpper();
            ntsc = (v == QLatin1String("TRUE") || v == QLatin1String("1"));
        } else {
            r.skipCurrentElement();
        }
    }
    if (timebase <= 0.0)
        return fallbackFps;
    return ntsc ? (timebase * 1000.0 / 1001.0) : timebase;
}

FileDef parseFileElement(QXmlStreamReader &r)
{
    FileDef def;
    def.id = r.attributes().value(QLatin1String("id")).toString();
    while (r.readNextStartElement()) {
        if (r.name() == QLatin1String("name")) {
            def.name = r.readElementText().trimmed();
        } else if (r.name() == QLatin1String("pathurl")) {
            def.pathUrl = r.readElementText().trimmed();
        } else if (r.name() == QLatin1String("duration")) {
            bool ok = false;
            const double d = r.readElementText().trimmed().toDouble(&ok);
            if (ok && d > 0.0)
                def.durationFrames = d;
        } else if (r.name() == QLatin1String("rate")) {
            def.fps = parseRateElement(r, 0.0);
        } else {
            r.skipCurrentElement();
        }
    }
    return def;
}

void mergeFileDef(QHash<QString, FileDef> &table, const FileDef &def)
{
    if (def.id.isEmpty())
        return;
    FileDef &existing = table[def.id];
    existing.id = def.id;
    if (!def.pathUrl.isEmpty())
        existing.pathUrl = def.pathUrl;
    if (!def.name.isEmpty())
        existing.name = def.name;
    if (def.durationFrames > 0.0)
        existing.durationFrames = def.durationFrames;
    if (def.fps > 0.0)
        existing.fps = def.fps;
}

RawMarker parseMarkerElement(QXmlStreamReader &r)
{
    RawMarker m;
    while (r.readNextStartElement()) {
        if (r.name() == QLatin1String("name")) {
            m.name = r.readElementText().trimmed();
        } else if (r.name() == QLatin1String("comment")) {
            m.comment = r.readElementText().trimmed();
        } else if (r.name() == QLatin1String("in")) {
            bool ok = false;
            const double v = r.readElementText().trimmed().toDouble(&ok);
            if (ok) m.inFrame = v;
        } else if (r.name() == QLatin1String("out")) {
            bool ok = false;
            const double v = r.readElementText().trimmed().toDouble(&ok);
            if (ok) m.outFrame = v;
        } else if (r.name() == QLatin1String("color")) {
            int cr = 255, cg = 80, cb = 80;
            bool hasColor = false;
            while (r.readNextStartElement()) {
                if (r.name() == QLatin1String("red")) {
                    cr = r.readElementText().trimmed().toInt();
                    hasColor = true;
                } else if (r.name() == QLatin1String("green")) {
                    cg = r.readElementText().trimmed().toInt();
                    hasColor = true;
                } else if (r.name() == QLatin1String("blue")) {
                    cb = r.readElementText().trimmed().toInt();
                    hasColor = true;
                } else {
                    r.skipCurrentElement();
                }
            }
            if (hasColor)
                m.color = QColor(qBound(0, cr, 255), qBound(0, cg, 255), qBound(0, cb, 255));
        } else {
            r.skipCurrentElement();
        }
    }
    return m;
}

void parseFilterElement(QXmlStreamReader &r, RawClipItem &clip, QStringList &warnings)
{
    QString effectId;
    QString effectName;
    QHash<QString, QString> params;

    while (r.readNextStartElement()) {
        if (r.name() == QLatin1String("effect")) {
            while (r.readNextStartElement()) {
                if (r.name() == QLatin1String("effectid")) {
                    effectId = r.readElementText().trimmed().toLower();
                } else if (r.name() == QLatin1String("name")) {
                    effectName = r.readElementText().trimmed();
                } else if (r.name() == QLatin1String("parameter")) {
                    QString pid;
                    QString val;
                    while (r.readNextStartElement()) {
                        if (r.name() == QLatin1String("parameterid")) {
                            pid = r.readElementText().trimmed().toLower();
                        } else if (r.name() == QLatin1String("value")) {
                            val = r.readElementText().trimmed();
                        } else {
                            r.skipCurrentElement();
                        }
                    }
                    if (!pid.isEmpty() && !val.isEmpty())
                        params.insert(pid, val);
                } else {
                    r.skipCurrentElement();
                }
            }
        } else {
            r.skipCurrentElement();
        }
    }

    if (effectId == QLatin1String("timeremap")
        || effectName.compare(QLatin1String("Time Remap"), Qt::CaseInsensitive) == 0) {
        if (params.contains(QStringLiteral("speed"))) {
            bool ok = false;
            const double pct = params.value(QStringLiteral("speed")).toDouble(&ok);
            if (ok && pct > 0.0)
                clip.speed = qBound(0.05, pct / 100.0, 16.0);
        }
        if (params.contains(QStringLiteral("reverse"))) {
            const QString rv = params.value(QStringLiteral("reverse")).toUpper();
            clip.reversed = (rv == QLatin1String("TRUE") || rv == QLatin1String("1"));
        }
    } else if (effectId == QLatin1String("audiolevels")
               || effectName.compare(QLatin1String("Audio Levels"), Qt::CaseInsensitive) == 0) {
        if (params.contains(QStringLiteral("level"))) {
            bool ok = false;
            const double lvl = params.value(QStringLiteral("level")).toDouble(&ok);
            if (ok && lvl >= 0.0)
                clip.volume = qBound(0.0, lvl, 4.0);
        }
    } else if (effectId == QLatin1String("opacity")
               || effectName.compare(QLatin1String("Opacity"), Qt::CaseInsensitive) == 0) {
        if (params.contains(QStringLiteral("opacity"))) {
            bool ok = false;
            const double op = params.value(QStringLiteral("opacity")).toDouble(&ok);
            if (ok)
                clip.opacity = qBound(0.0, op / 100.0, 1.0);
        }
    } else if (!effectName.isEmpty() || !effectId.isEmpty()) {
        const QString label = !effectName.isEmpty() ? effectName : effectId;
        warnings.append(QStringLiteral("未対応エフェクトをスキップしました: %1 (クリップ: %2)")
                            .arg(label, clip.name));
    }
}

RawClipItem parseClipItemElement(QXmlStreamReader &r,
                                 double defaultFps,
                                 QHash<QString, FileDef> &fileTable,
                                 QStringList &warnings,
                                 QVector<RawSequence> &nestedOut,
                                 int depth)
{
    RawClipItem clip;
    clip.id = r.attributes().value(QLatin1String("id")).toString();
    clip.fps = defaultFps;

    while (r.readNextStartElement()) {
        const QStringView tag = r.name();
        if (tag == QLatin1String("name")) {
            clip.name = r.readElementText().trimmed();
        } else if (tag == QLatin1String("start")) {
            bool ok = false;
            const double v = r.readElementText().trimmed().toDouble(&ok);
            if (ok) {
                clip.startFrame = v;
                clip.hasStart = true;
            }
        } else if (tag == QLatin1String("end")) {
            bool ok = false;
            const double v = r.readElementText().trimmed().toDouble(&ok);
            if (ok) {
                clip.endFrame = v;
                clip.hasEnd = true;
            }
        } else if (tag == QLatin1String("in")) {
            bool ok = false;
            const double v = r.readElementText().trimmed().toDouble(&ok);
            if (ok) {
                clip.inFrame = v;
                clip.hasIn = true;
            }
        } else if (tag == QLatin1String("out")) {
            bool ok = false;
            const double v = r.readElementText().trimmed().toDouble(&ok);
            if (ok) {
                clip.outFrame = v;
                clip.hasOut = true;
            }
        } else if (tag == QLatin1String("duration")) {
            bool ok = false;
            const double v = r.readElementText().trimmed().toDouble(&ok);
            if (ok && v > 0.0)
                clip.durationFrames = v;
        } else if (tag == QLatin1String("rate")) {
            clip.fps = parseRateElement(r, clip.fps);
        } else if (tag == QLatin1String("enabled")) {
            const QString v = r.readElementText().trimmed().toUpper();
            clip.enabled = !(v == QLatin1String("FALSE") || v == QLatin1String("0"));
        } else if (tag == QLatin1String("file")) {
            FileDef fd = parseFileElement(r);
            clip.fileId = fd.id;
            clip.inlineFile = fd;
            mergeFileDef(fileTable, fd);
        } else if (tag == QLatin1String("sequence")) {
            // Either an id-only reference (<sequence id="x"/>) or Premiere's
            // inline definition of the nested sequence on its first use.
            RawSequence nested = parseSequenceElement(r, fileTable, warnings, nestedOut, depth + 1);
            clip.sequenceRefId = nested.id;
            if (nested.hasContent && !nested.id.isEmpty())
                nestedOut.append(nested);
        } else if (tag == QLatin1String("link")) {
            while (r.readNextStartElement()) {
                if (r.name() == QLatin1String("linkclipref")) {
                    const QString ref = r.readElementText().trimmed();
                    if (!ref.isEmpty())
                        clip.linkedClipIds.append(ref);
                } else {
                    r.skipCurrentElement();
                }
            }
        } else if (tag == QLatin1String("sourcetrack")) {
            while (r.readNextStartElement()) {
                if (r.name() == QLatin1String("trackindex")) {
                    clip.sourceTrackIndex = r.readElementText().trimmed().toInt();
                } else {
                    r.skipCurrentElement();
                }
            }
        } else if (tag == QLatin1String("filter")) {
            parseFilterElement(r, clip, warnings);
        } else if (tag == QLatin1String("marker")) {
            clip.markers.append(parseMarkerElement(r));
        } else {
            r.skipCurrentElement();
        }
    }
    return clip;
}

RawTransition parseTransitionItemElement(QXmlStreamReader &r)
{
    RawTransition tr;
    while (r.readNextStartElement()) {
        if (r.name() == QLatin1String("start")) {
            tr.startFrame = r.readElementText().trimmed().toDouble();
        } else if (r.name() == QLatin1String("end")) {
            tr.endFrame = r.readElementText().trimmed().toDouble();
        } else if (r.name() == QLatin1String("alignment")) {
            tr.alignment = r.readElementText().trimmed().toLower();
        } else if (r.name() == QLatin1String("effect")) {
            while (r.readNextStartElement()) {
                if (r.name() == QLatin1String("name"))
                    tr.name = r.readElementText().trimmed();
                else if (r.name() == QLatin1String("effectid"))
                    tr.effectId = r.readElementText().trimmed().toLower();
                else
                    r.skipCurrentElement();
            }
        } else {
            r.skipCurrentElement();
        }
    }
    return tr;
}

RawTrack parseTrackElement(QXmlStreamReader &r,
                           bool isAudio,
                           double seqFps,
                           QHash<QString, FileDef> &fileTable,
                           QStringList &warnings,
                           QVector<RawSequence> &nestedOut,
                           int depth)
{
    RawTrack track;
    track.isAudio = isAudio;
    // Last item kind in XML track order: 0 = none, 1 = clipitem, 2 = transitionitem.
    int lastKind = 0;
    while (r.readNextStartElement()) {
        if (r.name() == QLatin1String("clipitem")) {
            RawClipItem clip = parseClipItemElement(r, seqFps, fileTable, warnings, nestedOut, depth + 1);
            const int ci = track.clips.size();
            if (lastKind == 2) {
                const int ti = track.transitions.size() - 1;
                clip.prevTransition = ti;
                track.transitions[ti].nextClip = ci;
            }
            track.clips.append(clip);
            lastKind = 1;
        } else if (r.name() == QLatin1String("transitionitem")) {
            RawTransition tr = parseTransitionItemElement(r);
            const int ti = track.transitions.size();
            if (lastKind == 1) {
                const int ci = track.clips.size() - 1;
                tr.prevClip = ci;
                track.clips[ci].nextTransition = ti;
            }
            track.transitions.append(tr);
            lastKind = 2;
        } else if (r.name() == QLatin1String("enabled")) {
            const QString v = r.readElementText().trimmed().toUpper();
            track.enabled = !(v == QLatin1String("FALSE") || v == QLatin1String("0"));
        } else {
            r.skipCurrentElement();
        }
    }
    return track;
}

RawSequence parseSequenceElement(QXmlStreamReader &r,
                                 QHash<QString, FileDef> &fileTable,
                                 QStringList &warnings,
                                 QVector<RawSequence> &nestedOut,
                                 int depth)
{
    RawSequence seq;
    if (!checkXmlDepth(r, depth))
        return seq;
    seq.id = r.attributes().value(QLatin1String("id")).toString();
    bool hasSeqRate = false;

    while (r.readNextStartElement()) {
        seq.hasContent = true;
        const QStringView tag = r.name();
        if (tag == QLatin1String("name")) {
            seq.name = r.readElementText().trimmed();
        } else if (tag == QLatin1String("rate")) {
            seq.fps = parseRateElement(r, seq.fps);
            hasSeqRate = true;
        } else if (tag == QLatin1String("marker")) {
            seq.markers.append(parseMarkerElement(r));
        } else if (tag == QLatin1String("media")) {
            while (r.readNextStartElement()) {
                if (r.name() == QLatin1String("video")) {
                    while (r.readNextStartElement()) {
                        if (r.name() == QLatin1String("format")) {
                            while (r.readNextStartElement()) {
                                if (r.name() == QLatin1String("samplecharacteristics")) {
                                    while (r.readNextStartElement()) {
                                        if (r.name() == QLatin1String("width")) {
                                            const int w = r.readElementText().trimmed().toInt();
                                            if (w > 0) seq.width = w;
                                        } else if (r.name() == QLatin1String("height")) {
                                            const int h = r.readElementText().trimmed().toInt();
                                            if (h > 0) seq.height = h;
                                        } else if (r.name() == QLatin1String("rate")) {
                                            const double fmtFps = parseRateElement(r, seq.fps);
                                            if (!hasSeqRate) seq.fps = fmtFps;
                                        } else {
                                            r.skipCurrentElement();
                                        }
                                    }
                                } else {
                                    r.skipCurrentElement();
                                }
                            }
                        } else if (r.name() == QLatin1String("track")) {
                            seq.videoTracks.append(parseTrackElement(r, false, seq.fps, fileTable, warnings, nestedOut, depth + 3));
                        } else {
                            r.skipCurrentElement();
                        }
                    }
                } else if (r.name() == QLatin1String("audio")) {
                    while (r.readNextStartElement()) {
                        if (r.name() == QLatin1String("track")) {
                            seq.audioTracks.append(parseTrackElement(r, true, seq.fps, fileTable, warnings, nestedOut, depth + 3));
                        } else {
                            r.skipCurrentElement();
                        }
                    }
                } else {
                    r.skipCurrentElement();
                }
            }
        } else {
            r.skipCurrentElement();
        }
    }
    // A frame size is only meaningful when both dimensions were stated.
    if (seq.width <= 0 || seq.height <= 0) {
        seq.width = 0;
        seq.height = 0;
    }
    return seq;
}

void collectSequencesAndFiles(QXmlStreamReader &r,
                              QVector<RawSequence> &sequences,
                              QVector<RawSequence> &nested,
                              QHash<QString, FileDef> &fileTable,
                              QStringList &warnings,
                              int depth)
{
    if (!checkXmlDepth(r, depth))
        return;
    while (r.readNextStartElement()) {
        const QStringView tag = r.name();
        if (tag == QLatin1String("sequence")) {
            sequences.append(parseSequenceElement(r, fileTable, warnings, nested, depth + 1));
        } else if (tag == QLatin1String("file")) {
            mergeFileDef(fileTable, parseFileElement(r));
        } else if (tag == QLatin1String("project") || tag == QLatin1String("children")
                   || tag == QLatin1String("bin") || tag == QLatin1String("clip")
                   || tag == QLatin1String("masterclip")) {
            collectSequencesAndFiles(r, sequences, nested, fileTable, warnings, depth + 1);
        } else {
            r.skipCurrentElement();
        }
    }
}

QString decodePathUrl(const QString &pathUrl, const QString &fallbackDir,
                      int &resolvedCount, int &unresolvedCount,
                      QSet<QString> &countedPaths)
{
    QString local;
    if (pathUrl.startsWith(QLatin1String("file:"), Qt::CaseInsensitive)) {
        QUrl url(pathUrl);
        if (url.isValid()) {
            if (url.host().compare(QLatin1String("localhost"), Qt::CaseInsensitive) == 0) {
                // file://localhost/C%3a/... (Premiere / FCP7 on Windows) or
                // file://localhost/abs/path (macOS / Unix). QUrl::toLocalFile()
                // would turn the host into a UNC "//localhost/..." path.
                local = url.path(QUrl::FullyDecoded);
            } else {
                // file:///C:/..., file:///abs and genuine UNC file://server/share/...
                local = url.toLocalFile();
            }
            if (local.isEmpty())
                local = QUrl::fromPercentEncoding(url.path().toUtf8());
        }
    }
    if (local.isEmpty()) {
        local = QUrl::fromPercentEncoding(pathUrl.toUtf8());
    }

    // Normalize leading slash before Windows drive letter: "/C:/foo" -> "C:/foo"
    if (local.size() >= 3 && local.at(0) == QLatin1Char('/')
        && local.at(1).isLetter() && local.at(2) == QLatin1Char(':')) {
        local = local.mid(1);
    }

    QString finalPath = local;
    // Relative media paths (e.g. "media/shot.mov") resolve against the XML's folder.
    const bool driveQualified = local.size() >= 2 && local.at(0).isLetter()
        && local.at(1) == QLatin1Char(':');
    if (!finalPath.isEmpty() && !fallbackDir.isEmpty() && !driveQualified
        && QDir::isRelativePath(finalPath)) {
        const QString xmlRelative = QDir::cleanPath(QDir(fallbackDir).filePath(finalPath));
        if (QFileInfo::exists(xmlRelative))
            finalPath = xmlRelative;
    }
    if (!finalPath.isEmpty() && !QFileInfo::exists(finalPath) && !fallbackDir.isEmpty()) {
        const QString byName = QDir(fallbackDir).filePath(QFileInfo(finalPath).fileName());
        if (QFileInfo::exists(byName))
            finalPath = byName;
    }

    if (!finalPath.isEmpty() && !countedPaths.contains(finalPath)) {
        countedPaths.insert(finalPath);
        if (QFileInfo::exists(finalPath))
            ++resolvedCount;
        else
            ++unresolvedCount;
    }
    return finalPath;
}

TransitionType mapTransitionType(const QString &name, const QString &effectId)
{
    const QString key = (name + QLatin1Char(' ') + effectId).toLower();
    if (key.contains(QLatin1String("dip to black")) || key.contains(QLatin1String("diptoblack")))
        return TransitionType::DipToBlack;
    if (key.contains(QLatin1String("dip to white")) || key.contains(QLatin1String("diptowhite")))
        return TransitionType::DipToWhite;
    if (key.contains(QLatin1String("film dissolve")))
        return TransitionType::FilmDissolve;
    if (key.contains(QLatin1String("wipe")))
        return TransitionType::WipeLeft;
    if (key.contains(QLatin1String("push")))
        return TransitionType::PushLeft;
    if (key.contains(QLatin1String("slide")))
        return TransitionType::SlideLeft;
    if (key.contains(QLatin1String("fade out")) || key.contains(QLatin1String("fadeout")))
        return TransitionType::FadeOut;
    if (key.contains(QLatin1String("fade")))
        return TransitionType::FadeIn;
    return TransitionType::CrossDissolve;
}

bool isStartBlack(const RawTransition &tr)
{
    return tr.alignment == QLatin1String("start-black");
}

bool isEndBlack(const RawTransition &tr)
{
    return tr.alignment == QLatin1String("end-black");
}

// The edit point (sequence frames) a <transitionitem> belongs to, per <alignment>:
// "start" begins at the cut, "end" finishes at it, "center" (default) straddles it.
double transitionCutFrame(const RawTransition &tr)
{
    if (tr.alignment == QLatin1String("start") || isStartBlack(tr))
        return tr.startFrame;
    if (tr.alignment == QLatin1String("end") || isEndBlack(tr))
        return tr.endFrame;
    return 0.5 * (tr.startFrame + tr.endFrame);
}

TransitionAlignment transitionAlignmentFor(const RawTransition &tr)
{
    if (tr.alignment == QLatin1String("start") || isStartBlack(tr))
        return TransitionAlignment::Start;
    if (tr.alignment == QLatin1String("end") || isEndBlack(tr))
        return TransitionAlignment::End;
    return TransitionAlignment::Center;
}

void buildSequenceTracks(const RawSequence &rawSeq,
                         const QHash<QString, FileDef> &fileTable,
                         const QSet<QString> &knownSequenceIds,
                         const QString &directory,
                         QVector<QVector<ClipInfo>> &outVideoTracks,
                         QVector<QVector<ClipInfo>> &outAudioTracks,
                         QVector<Marker> &outMarkers,
                         QStringList &warnings,
                         int &resolvedFiles,
                         int &unresolvedFiles,
                         QSet<QString> &countedPaths)
{
    const double seqFps = rawSeq.fps > 0.0 ? rawSeq.fps : 30.0;

    // Build Union-Find for linked clipitems across video and audio tracks
    QHash<QString, QString> ufParent;
    auto ufFind = [&](const QString &x) {
        QString cur = x;
        while (ufParent.contains(cur) && ufParent.value(cur) != cur)
            cur = ufParent.value(cur);
        return cur;
    };
    auto ufUnion = [&](const QString &a, const QString &b) {
        if (a.isEmpty() || b.isEmpty()) return;
        if (!ufParent.contains(a)) ufParent.insert(a, a);
        if (!ufParent.contains(b)) ufParent.insert(b, b);
        const QString ra = ufFind(a);
        const QString rb = ufFind(b);
        if (ra != rb) ufParent.insert(ra, rb);
    };

    for (const auto &t : rawSeq.videoTracks)
        for (const auto &c : t.clips)
            for (const auto &ref : c.linkedClipIds)
                ufUnion(c.id, ref);
    for (const auto &t : rawSeq.audioTracks)
        for (const auto &c : t.clips)
            for (const auto &ref : c.linkedClipIds)
                ufUnion(c.id, ref);

    QHash<QString, int> rootCount;
    for (auto it = ufParent.constBegin(); it != ufParent.constEnd(); ++it)
        rootCount[ufFind(it.key())]++;

    QHash<QString, int> rootToGroup;
    int nextGroup = 1;
    auto linkGroupFor = [&](const QString &clipId) -> int {
        if (clipId.isEmpty() || !ufParent.contains(clipId))
            return 0;
        const QString root = ufFind(clipId);
        if (rootCount.value(root) < 2)
            return 0;
        auto it = rootToGroup.find(root);
        if (it == rootToGroup.end())
            it = rootToGroup.insert(root, nextGroup++);
        return it.value();
    };

    struct PlacedClip {
        double startSec = 0.0;
        double endSec = 0.0;
        int rawIndex = -1; // index into RawTrack::clips (XML track order)
        ClipInfo clip;
    };

    auto processTracks = [&](const QVector<RawTrack> &rawTracks,
                             QVector<QVector<ClipInfo>> &outTracks) {
        outTracks.clear();
        for (const RawTrack &rt : rawTracks) {
            QVector<PlacedClip> placed;
            placed.reserve(rt.clips.size());
            double prevResolvedEndF = -1.0; // previous clipitem's end in XML order

            // Resolve transition sentinels (-1) on start/end using the
            // <transitionitem> directly adjacent in XML track order.
            for (int ci = 0; ci < rt.clips.size(); ++ci) {
                const RawClipItem &rc = rt.clips[ci];
                const double clipFps = rc.fps > 0.0 ? rc.fps : seqFps;

                double startF = rc.startFrame;
                double endF = rc.endFrame;
                // Transition handles (sequence frames) that FCP7 folds into the
                // clip's source in/out but that lie outside its logical span.
                double preHandleF = 0.0;
                double postHandleF = 0.0;
                bool startSentinel = false;
                bool endSentinel = false;

                if (rc.hasStart && startF < 0.0) {
                    startSentinel = true;
                    if (rc.prevTransition >= 0) {
                        const RawTransition &tr = rt.transitions[rc.prevTransition];
                        startF = transitionCutFrame(tr);
                        preHandleF = qMax(0.0, startF - tr.startFrame);
                    } else {
                        startF = prevResolvedEndF >= 0.0 ? prevResolvedEndF : 0.0;
                        warnings.append(QStringLiteral(
                            "トランジションに隣接しない開始位置 (-1) を前クリップの終了位置で解決しました: %1")
                                            .arg(rc.name));
                    }
                }
                if (rc.hasEnd && endF < 0.0) {
                    endSentinel = true;
                    if (rc.nextTransition >= 0) {
                        const RawTransition &tr = rt.transitions[rc.nextTransition];
                        endF = transitionCutFrame(tr);
                        postHandleF = qMax(0.0, tr.endFrame - endF);
                    } else {
                        // Leave endF negative: the in/out span fallback below sizes it.
                        warnings.append(QStringLiteral(
                            "トランジションに隣接しない終了位置 (-1) をソース範囲で解決しました: %1")
                                            .arg(rc.name));
                    }
                }

                // Fallback when <start>/<end> are omitted (e.g. DavinciResolveXmlExporter)
                if (!rc.hasStart && !rc.hasEnd) {
                    if (rc.hasIn && rc.hasOut && rc.outFrame > rc.inFrame) {
                        startF = rc.inFrame;
                        endF = rc.outFrame;
                    } else {
                        startF = 0.0;
                        endF = rc.durationFrames > 0.0 ? rc.durationFrames : 0.0;
                    }
                } else if (rc.hasStart && !rc.hasEnd) {
                    const double span = (rc.hasOut && rc.outFrame > rc.inFrame)
                        ? (rc.outFrame - rc.inFrame)
                        : rc.durationFrames;
                    endF = startF + qMax(0.0, span);
                }

                if (endF <= startF) {
                    if (rc.hasOut && rc.outFrame > rc.inFrame)
                        endF = startF + (rc.outFrame - rc.inFrame);
                    else if (rc.durationFrames > 0.0)
                        endF = startF + rc.durationFrames;
                }
                if (endF <= startF)
                    continue;
                prevResolvedEndF = endF;

                const double startSec = qMax(0.0, startF / seqFps);
                const double endSec = qMax(startSec, endF / seqFps);
                const double timelineDur = endSec - startSec;

                const FileDef fdef = !rc.fileId.isEmpty() && fileTable.contains(rc.fileId)
                    ? fileTable.value(rc.fileId)
                    : rc.inlineFile;

                ClipInfo info;
                info.displayName = !rc.name.isEmpty() ? rc.name : fdef.name;
                info.speed = rc.speed;
                info.reversed = rc.reversed;
                info.volume = rc.volume;
                info.opacity = rc.opacity;
                info.visible = rc.enabled && rt.enabled;
                info.linkGroup = linkGroupFor(rc.id);

                if (!rc.sequenceRefId.isEmpty() && knownSequenceIds.contains(rc.sequenceRefId)) {
                    info.sequenceRefId = rc.sequenceRefId;
                    info.filePath = timeline_nesting::sequenceClipFilePath(rc.sequenceRefId);
                } else if (!fdef.pathUrl.isEmpty()) {
                    info.filePath = decodePathUrl(fdef.pathUrl, directory,
                                                  resolvedFiles, unresolvedFiles, countedPaths);
                }

                if (info.displayName.isEmpty() && !info.filePath.isEmpty())
                    info.displayName = QFileInfo(info.filePath).fileName();

                double inSec = rc.hasIn ? qMax(0.0, rc.inFrame / clipFps) : 0.0;
                double outSec = rc.hasOut && rc.outFrame > rc.inFrame
                    ? (rc.outFrame / clipFps)
                    : (inSec + timelineDur * info.speed);
                if (outSec <= inSec)
                    outSec = inSec + timelineDur * info.speed;
                // Source extent advertised by <in>/<out> before handle trimming; it
                // stays a lower bound on the media duration so the trimmed handles
                // remain borrowable (either source edge, so also for reversed clips).
                const double advertisedSourceEndSec = outSec;

                // FCP7 source in/out of a transitioned edge include the media the
                // transition borrows beyond the cut. The timeline model keeps those
                // as separate media handles, so trim them off the logical span
                // (otherwise the clip overlaps its neighbour and bumps to a new lane).
                if ((startSentinel && preHandleF > 0.0) || (endSentinel && postHandleF > 0.0)) {
                    const double spd = qMax(0.05, info.speed);
                    const double frameSec = 1.0 / seqFps;
                    const double excessSec = (outSec - inSec) / spd - timelineDur;
                    if (excessSec > 0.5 * frameSec) {
                        const double preSec = startSentinel ? preHandleF / seqFps : 0.0;
                        const double postSec = endSentinel ? postHandleF / seqFps : 0.0;
                        double pre = 0.0;
                        double post = 0.0;
                        if (std::abs(excessSec - (preSec + postSec)) <= frameSec) {
                            pre = preSec;
                            post = postSec;
                        } else if (postSec > 0.0 && std::abs(excessSec - postSec) <= frameSec) {
                            post = postSec;
                        } else if (preSec > 0.0 && std::abs(excessSec - preSec) <= frameSec) {
                            pre = preSec;
                        } else {
                            pre = qMin(excessSec, preSec);
                            post = qMin(excessSec - pre, postSec);
                        }
                        // Reversed playback maps the timeline head to the source out.
                        if (!info.reversed) {
                            inSec += pre * spd;
                            outSec -= post * spd;
                        } else {
                            outSec -= pre * spd;
                            inSec += post * spd;
                        }
                    }
                }

                const double fileDurSec = fdef.durationFrames > 0.0
                    ? (fdef.durationFrames / (fdef.fps > 0.0 ? fdef.fps : clipFps))
                    : (rc.durationFrames > 0.0 ? (rc.durationFrames / clipFps) : outSec);

                info.inPoint = inSec;
                info.outPoint = outSec;
                info.duration = qMax(fileDurSec, qMax(outSec, advertisedSourceEndSec));

                // Collect clip-level markers mapped to timeline time
                for (const RawMarker &rm : rc.markers) {
                    Marker m;
                    const double relSec = qMax(0.0, (rm.inFrame / clipFps) - inSec) / qMax(0.05, info.speed);
                    m.timelineUs = static_cast<qint64>(std::llround((startSec + relSec) * 1e6));
                    if (rm.outFrame > rm.inFrame) {
                        const double durSec = ((rm.outFrame - rm.inFrame) / clipFps) / qMax(0.05, info.speed);
                        m.durationUs = static_cast<qint64>(std::llround(durSec * 1e6));
                    }
                    m.label = rm.name;
                    m.note = rm.comment;
                    if (rm.color.isValid()) m.color = rm.color;
                    outMarkers.append(m);
                }

                placed.append({startSec, endSec, ci, info});
            }

            // Sort placed clips by startSec
            std::stable_sort(placed.begin(), placed.end(),
                             [](const PlacedClip &a, const PlacedClip &b) {
                                 return a.startSec < b.startSec;
                             });

            // Attach each <transitionitem> to the clips adjacent to it in XML
            // track order, verified against the edit point its alignment implies.
            QHash<int, int> placedByRaw;
            for (int i = 0; i < placed.size(); ++i)
                placedByRaw.insert(placed[i].rawIndex, i);
            const double edgeTol = 1.5 / seqFps;
            for (const RawTransition &tr : rt.transitions) {
                const double trStart = tr.startFrame / seqFps;
                const double trEnd = tr.endFrame / seqFps;
                const double cutSec = transitionCutFrame(tr) / seqFps;
                Transition t;
                t.type = mapTransitionType(tr.name, tr.effectId);
                t.duration = qMax(0.05, trEnd - trStart);
                t.alignment = transitionAlignmentFor(tr);

                int prevIdx = placedByRaw.value(tr.prevClip, -1);
                int nextIdx = placedByRaw.value(tr.nextClip, -1);
                if (prevIdx >= 0 && std::abs(placed[prevIdx].endSec - cutSec) > edgeTol)
                    prevIdx = -1;
                if (nextIdx >= 0 && std::abs(placed[nextIdx].startSec - cutSec) > edgeTol)
                    nextIdx = -1;
                if (isStartBlack(tr))
                    prevIdx = -1; // from black into the following clip only
                if (isEndBlack(tr))
                    nextIdx = -1; // from the preceding clip to black only

                // No usable XML-order neighbour (e.g. writers that list transitions
                // apart from their clips): match a clip edge exactly at the cut.
                if (prevIdx < 0 && nextIdx < 0) {
                    for (int i = 0; i < placed.size(); ++i) {
                        if (!isStartBlack(tr) && prevIdx < 0
                            && std::abs(placed[i].endSec - cutSec) <= edgeTol)
                            prevIdx = i;
                        if (!isEndBlack(tr) && nextIdx < 0
                            && std::abs(placed[i].startSec - cutSec) <= edgeTol)
                            nextIdx = i;
                    }
                    if (prevIdx >= 0 && nextIdx == prevIdx)
                        nextIdx = -1;
                }

                if (prevIdx >= 0 && nextIdx >= 0) {
                    placed[prevIdx].clip.trailOut = t;
                    // Overlap transitions are modelled as a matching A.trailOut / B.leadIn pair.
                    if (isOverlapTransition(t.type))
                        placed[nextIdx].clip.leadIn = t;
                } else if (prevIdx >= 0) {
                    placed[prevIdx].clip.trailOut = t;
                } else if (nextIdx >= 0) {
                    placed[nextIdx].clip.leadIn = t;
                } else {
                    warnings.append(QStringLiteral(
                        "隣接クリップを特定できないトランジションをスキップしました: %1 (%2-%3)")
                                        .arg(!tr.name.isEmpty() ? tr.name : tr.effectId)
                                        .arg(tr.startFrame)
                                        .arg(tr.endFrame));
                }
            }

            // Distribute into non-overlapping lanes (auto-bump overlaps with warning)
            QVector<QVector<ClipInfo>> lanes;
            QVector<double> laneEnds;
            // Sub-frame rounding between start/end and in/out frames is not an overlap.
            const double laneTol = qMax(1e-4, 0.5 / seqFps);
            for (auto &pc : placed) {
                int targetLane = -1;
                for (int l = 0; l < laneEnds.size(); ++l) {
                    if (pc.startSec + laneTol >= laneEnds[l]) {
                        targetLane = l;
                        break;
                    }
                }
                if (targetLane < 0) {
                    if (!lanes.isEmpty()) {
                        warnings.append(QStringLiteral("重複クリップを別トラックへ配置しました: %1")
                                            .arg(pc.clip.displayName));
                    }
                    targetLane = lanes.size();
                    lanes.append(QVector<ClipInfo>{});
                    laneEnds.append(0.0);
                }
                pc.clip.leadInSec = qMax(0.0, pc.startSec - laneEnds[targetLane]);
                lanes[targetLane].append(pc.clip);
                laneEnds[targetLane] = pc.startSec + pc.clip.effectiveDuration();
            }

            if (lanes.isEmpty()) {
                // Keep empty track only if it's the first track
            } else {
                for (const auto &lane : lanes)
                    outTracks.append(lane);
            }
        }
        if (outTracks.isEmpty())
            outTracks.append(QVector<ClipInfo>{});
    };

    // Collapse split-mono stereo audio track pairs (ch1 + ch2 referencing the
    // same source and timing — standard in Premiere Pro & clip-extractor XML)
    // into a single stereo track so audio is not played doubled (+6 dB).
    QVector<RawTrack> mergedAudioTracks;
    mergedAudioTracks.reserve(rawSeq.audioTracks.size());
    for (int ti = 0; ti < rawSeq.audioTracks.size(); ++ti) {
        const RawTrack &t1 = rawSeq.audioTracks[ti];
        if (ti + 1 < rawSeq.audioTracks.size()) {
            const RawTrack &t2 = rawSeq.audioTracks[ti + 1];
            bool isStereoPair = !t1.clips.isEmpty() && t1.clips.size() == t2.clips.size();
            for (int ci = 0; isStereoPair && ci < t1.clips.size(); ++ci) {
                const RawClipItem &c1 = t1.clips[ci];
                const RawClipItem &c2 = t2.clips[ci];
                const bool sameSource = c1.fileId == c2.fileId
                    && (!c1.fileId.isEmpty() || (!c1.inlineFile.pathUrl.isEmpty()
                        && c1.inlineFile.pathUrl == c2.inlineFile.pathUrl));
                if (c1.sourceTrackIndex != 1 || c2.sourceTrackIndex != 2
                    || !sameSource
                    || std::abs(c1.startFrame - c2.startFrame) > 0.5
                    || std::abs(c1.endFrame - c2.endFrame) > 0.5
                    || std::abs(c1.inFrame - c2.inFrame) > 0.5
                    || std::abs(c1.outFrame - c2.outFrame) > 0.5) {
                    isStereoPair = false;
                }
            }
            if (isStereoPair) {
                mergedAudioTracks.append(t1);
                ++ti; // skip redundant R channel track
                continue;
            }
        }
        mergedAudioTracks.append(t1);
    }

    processTracks(rawSeq.videoTracks, outVideoTracks);
    processTracks(mergedAudioTracks, outAudioTracks);

    // Sequence-level markers
    for (const RawMarker &rm : rawSeq.markers) {
        Marker m;
        m.timelineUs = static_cast<qint64>(std::llround(qMax(0.0, rm.inFrame / seqFps) * 1e6));
        if (rm.outFrame > rm.inFrame)
            m.durationUs = static_cast<qint64>(std::llround(((rm.outFrame - rm.inFrame) / seqFps) * 1e6));
        m.label = rm.name;
        m.note = rm.comment;
        if (rm.color.isValid()) m.color = rm.color;
        outMarkers.append(m);
    }
}

} // namespace

ImportResult parseXml(const QString &xml, const QString &directory)
{
    ImportResult result;
    QXmlStreamReader r(xml);

    bool foundXmeml = false;
    QVector<RawSequence> topLevelSequences;
    QVector<RawSequence> nestedSequences;
    QHash<QString, FileDef> fileTable;

    while (!r.atEnd()) {
        if (r.readNextStartElement()) {
            if (r.name() == QLatin1String("xmeml")) {
                foundXmeml = true;
                collectSequencesAndFiles(r, topLevelSequences, nestedSequences,
                                         fileTable, result.warnings, 1);
                break;
            }
        }
    }
    while (!r.atEnd())
        r.readNext();

    if (r.hasError()) {
        result.error = QStringLiteral("XML 構文エラー (行 %1): %2")
                           .arg(r.lineNumber())
                           .arg(r.errorString());
        return result;
    }

    // The first top-level sequence stays the primary. Inline definitions found
    // inside <clipitem> follow; each id is registered once, preferring a real
    // definition over an id-only placeholder.
    QVector<RawSequence> rawSequences;
    {
        QHash<QString, int> indexById;
        auto addSequence = [&](const RawSequence &seq, bool isTopLevel) {
            if (seq.id.isEmpty()) {
                rawSequences.append(seq);
                return;
            }
            const auto it = indexById.constFind(seq.id);
            if (it == indexById.constEnd()) {
                // An id-only nested reference is not a definition.
                if (!isTopLevel && !seq.hasContent)
                    return;
                indexById.insert(seq.id, rawSequences.size());
                rawSequences.append(seq);
                return;
            }
            RawSequence &existing = rawSequences[it.value()];
            if (!existing.hasContent && seq.hasContent) {
                // Keep the slot (and so the primary position) but take the definition.
                existing = seq;
            }
        };
        for (const RawSequence &seq : topLevelSequences)
            addSequence(seq, true);
        for (const RawSequence &seq : nestedSequences)
            addSequence(seq, false);
    }

    if (!foundXmeml) {
        result.error = QStringLiteral("FCP7 XML (<xmeml>) のルート要素が見つかりません。");
        return result;
    }
    if (rawSequences.isEmpty()) {
        result.error = QStringLiteral("<xmeml> 内に <sequence> が見つかりません。");
        return result;
    }

    QSet<QString> knownSeqIds;
    for (const auto &s : rawSequences) {
        if (!s.id.isEmpty())
            knownSeqIds.insert(s.id);
    }

    QSet<QString> countedPaths;

    // Build primary sequence (index 0)
    const RawSequence &primary = rawSequences.first();
    result.title = primary.name.isEmpty() ? QStringLiteral("Imported XML") : primary.name;
    result.fps = primary.fps > 0.0 ? primary.fps : 30.0;
    result.width = primary.width;
    result.height = primary.height;

    buildSequenceTracks(primary, fileTable, knownSeqIds, directory,
                        result.videoTracks, result.audioTracks, result.markers,
                        result.warnings, result.resolvedFiles, result.unresolvedFiles,
                        countedPaths);

    // Build any additional / nested sequences (index 1..N-1)
    for (int i = 1; i < rawSequences.size(); ++i) {
        const RawSequence &rs = rawSequences[i];
        TimelineSequence ts;
        ts.id = rs.id.isEmpty() ? QStringLiteral("xmeml-seq-%1").arg(i) : rs.id;
        ts.name = rs.name.isEmpty() ? ts.id : rs.name;
        // Per-sequence settings as parsed (normalized in applyImport).
        ts.width = rs.width;
        ts.height = rs.height;
        ts.fps = rs.fps > 0.0 ? rs.fps : 0.0;
        QVector<Marker> subMarkers;
        buildSequenceTracks(rs, fileTable, knownSeqIds, directory,
                            ts.videoTracks, ts.audioTracks, subMarkers,
                            result.warnings, result.resolvedFiles, result.unresolvedFiles,
                            countedPaths);
        result.sequences.append(ts);
    }

    return result;
}

ImportResult readXmeml(const QString &filePath)
{
    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly)) {
        ImportResult r;
        r.error = QStringLiteral("XML ファイルを開けません: %1").arg(filePath);
        return r;
    }
    auto result = parseXml(QString::fromUtf8(file.readAll()), QFileInfo(filePath).absolutePath());
    if (result.title.trimmed().isEmpty())
        result.title = QFileInfo(filePath).completeBaseName();
    return result;
}

bool applyImport(Timeline &timeline, ImportResult &result, QStringList *warnings)
{
    if (warnings)
        warnings->append(result.warnings);
    if (!result.error.isEmpty() || result.title.trimmed().isEmpty())
        return false;

    const QString defaultId = QStringLiteral("main");
    const QString activeId = timeline.activeSequenceId().isEmpty()
        ? defaultId : timeline.activeSequenceId();

    QMap<QString, QString> renamed;
    QSet<QString> added;

    auto rewrite = [&](QVector<QVector<ClipInfo>> &tracks) {
        for (auto &track : tracks) {
            for (auto &clip : track) {
                if (!clip.sequenceRefId.isEmpty() && renamed.contains(clip.sequenceRefId)) {
                    clip.sequenceRefId = renamed.value(clip.sequenceRefId);
                    clip.filePath = timeline_nesting::sequenceClipFilePath(clip.sequenceRefId);
                }
            }
        }
    };

    auto rollback = [&]() {
        if (added.isEmpty())
            return false;
        QVector<TimelineSequence> kept;
        for (const auto &seq : timeline.sequences()) {
            if (!added.contains(seq.id))
                kept.append(seq);
        }
        timeline.setSequences(kept, activeId);
        return false;
    };

    auto relink = [&](QVector<QVector<ClipInfo>> &video, QVector<QVector<ClipInfo>> &audio) {
        QMap<int, int> assigned;
        for (auto *tracks : {&video, &audio}) {
            for (auto &track : *tracks) {
                for (auto &clip : track) {
                    if (clip.linkGroup <= 0)
                        continue;
                    auto it = assigned.find(clip.linkGroup);
                    if (it == assigned.end())
                        it = assigned.insert(clip.linkGroup, timeline.allocateLinkGroup());
                    clip.linkGroup = it.value();
                }
            }
        }
    };

    for (auto &seq : result.sequences)
        relink(seq.videoTracks, seq.audioTracks);
    relink(result.videoTracks, result.audioTracks);

    // Plan every imported sequence id up front so forward references (a sequence
    // using one defined later in the document) are rewritten consistently and
    // never bind to a pre-existing project sequence that shares the XML id.
    {
        QSet<QString> taken;
        taken.insert(defaultId);
        for (const auto &existing : timeline.sequences())
            taken.insert(existing.id);
        for (auto &seq : result.sequences) {
            const QString base = seq.id.trimmed().isEmpty()
                ? QStringLiteral("xmeml-seq") : seq.id.trimmed();
            QString candidate = base;
            for (int suffix = 2; taken.contains(candidate); ++suffix)
                candidate = QStringLiteral("%1-%2").arg(base).arg(suffix);
            taken.insert(candidate);
            if (candidate != seq.id) {
                if (seq.id.isEmpty())
                    seq.id = candidate; // nothing can reference an id-less sequence
                else
                    renamed.insert(seq.id, candidate);
            }
        }
    }

    for (auto &seq : result.sequences) {
        rewrite(seq.videoTracks);
        rewrite(seq.audioTracks);
        const QString planned = renamed.value(seq.id, seq.id);
        seq.id = planned;
        // Same normalization Timeline applies to per-sequence settings.
        if (seq.width > 0 && seq.height > 0 && std::isfinite(seq.fps) && seq.fps > 0.0) {
            seq.width = qBound(2, seq.width & ~1, 7680);
            seq.height = qBound(2, seq.height & ~1, 7680);
            seq.fps = std::clamp(seq.fps, 1.0, 240.0);
        } else {
            seq.width = 0;
            seq.height = 0;
            seq.fps = 0.0;
        }
        QSet<QString> before;
        for (const auto &existing : timeline.sequences())
            before.insert(existing.id);
        timeline.addSequence(seq);
        QStringList fresh;
        for (const auto &existing : timeline.sequences()) {
            if (!before.contains(existing.id) && existing.id != defaultId)
                fresh.append(existing.id);
        }
        for (const QString &id : fresh)
            added.insert(id);
        if (fresh.size() != 1 || fresh.first() != planned) {
            if (warnings)
                warnings->append(QStringLiteral("追加シーケンスを登録できません: %1").arg(seq.id));
            return rollback();
        }
    }

    rewrite(result.videoTracks);
    rewrite(result.audioTracks);
    if (!timeline.createSequence(result.title, result.videoTracks, result.audioTracks,
                                 result.width, result.height, result.fps, result.markers))
        return rollback();
    return true;
}

} // namespace xmeml
