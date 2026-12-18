#include "NativeNleImport.h"

#include "ArchiveUtils.h"

#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QSet>
#include <QXmlStreamReader>

#include <algorithm>
#include <cmath>

namespace nativenle {

namespace {

QString resolveMediaPath(const QString &rawPath,
                         const QString &fallbackDir,
                         int &resolvedCount,
                         int &unresolvedCount,
                         QSet<QString> &countedPaths)
{
    QString path = rawPath.trimmed();
    if (path.isEmpty())
        return {};
    path.replace(QLatin1Char('\\'), QLatin1Char('/'));

    if (!QFileInfo::exists(path) && !fallbackDir.isEmpty()) {
        const QString byName = QDir(fallbackDir).filePath(QFileInfo(path).fileName());
        if (QFileInfo::exists(byName))
            path = byName;
    }

    if (!countedPaths.contains(path)) {
        countedPaths.insert(path);
        if (QFileInfo::exists(path))
            ++resolvedCount;
        else
            ++unresolvedCount;
    }
    return path;
}

// ===========================================================================
// Adobe Premiere Pro (.prproj) parser
// ===========================================================================

struct PrMedia {
    QString title;
    QString filePath;
};

struct PrMediaSource {
    QString mediaRef;
};

struct PrClip {
    QString name;
    QString sourceRef;
    QString mediaRef;
    qint64 inTicks = 0;
    qint64 outTicks = 0;
    bool hasIn = false;
    bool hasOut = false;
};

struct PrSubClip {
    QString name;
    QString clipRef;
};

struct PrTrackItem {
    bool isAudio = false;
    QString name;
    QString subClipRef;
    QString clipRef;
    QString mediaRef;
    qint64 startTicks = 0;
    qint64 endTicks = 0;
    qint64 inTicks = 0;
    qint64 outTicks = 0;
    bool hasIn = false;
    bool hasOut = false;
};

struct PrTrack {
    QString id;
    bool isAudio = false;
    QStringList itemRefs;
};

struct PrTrackGroup {
    bool isAudio = false;
    QStringList trackRefs;
};

struct PrSequence {
    QString id;
    QString name;
    double fps = 30.0;
    QStringList trackGroupRefs;
};

constexpr int kMaxXmlDepth = 128;

bool checkPrprojDepth(QXmlStreamReader &r, int depth)
{
    if (depth <= kMaxXmlDepth)
        return true;
    r.raiseError(QStringLiteral("Premiere XML の入れ子が深すぎます (上限 %1 段)").arg(kMaxXmlDepth));
    return false;
}

// Premiere uses separate namespaces for numeric IDs and UIDs.
QString idKey(const QString &id)
{
    return QStringLiteral("id:") + id;
}

QString uidKey(const QString &uid)
{
    return QStringLiteral("uid:") + uid;
}

QString attrObjectRef(const QXmlStreamAttributes &attrs)
{
    const QString id = attrs.value(QLatin1String("ObjectRef")).toString();
    if (!id.isEmpty())
        return idKey(id);
    const QString uid = attrs.value(QLatin1String("ObjectURef")).toString();
    return uid.isEmpty() ? QString() : uidKey(uid);
}

template<typename T>
void registerPrObject(QHash<QString, T> &objects, const QString &id, const QString &uid,
                      const T &object)
{
    if (!id.isEmpty())
        objects.insert(idKey(id), object);
    if (!uid.isEmpty())
        objects.insert(uidKey(uid), object);
}

void parsePrprojElementTree(QXmlStreamReader &r,
                            QHash<QString, PrMedia> &medias,
                            QHash<QString, PrMediaSource> &mediaSources,
                            QHash<QString, PrClip> &clips,
                            QHash<QString, PrSubClip> &subClips,
                            QHash<QString, PrTrackItem> &trackItems,
                            QHash<QString, PrTrack> &tracks,
                            QHash<QString, PrTrackGroup> &trackGroups,
                            QVector<PrSequence> &sequences)
{
    while (r.readNextStartElement()) {
        const QStringView tag = r.name();
        const QString id = r.attributes().value(QLatin1String("ObjectID")).toString();
        const QString uid = r.attributes().value(QLatin1String("ObjectUID")).toString();
        const bool hasObjectKey = !id.isEmpty() || !uid.isEmpty();

        if (tag == QLatin1String("Media") && hasObjectKey) {
            PrMedia m;
            while (r.readNextStartElement()) {
                if (r.name() == QLatin1String("ActualMediaFilePath")
                    || r.name() == QLatin1String("FilePath")) {
                    const QString p = r.readElementText().trimmed();
                    if (!p.isEmpty()) m.filePath = p;
                } else if (r.name() == QLatin1String("Title")) {
                    m.title = r.readElementText().trimmed();
                } else {
                    r.skipCurrentElement();
                }
            }
            registerPrObject(medias, id, uid, m);
        } else if ((tag == QLatin1String("VideoMediaSource")
                    || tag == QLatin1String("AudioMediaSource")
                    || tag == QLatin1String("MediaSource")) && hasObjectKey) {
            PrMediaSource ms;
            while (r.readNextStartElement()) {
                if (r.name() == QLatin1String("MediaSource") || r.name() == QLatin1String("Media")) {
                    const QString ref = attrObjectRef(r.attributes());
                    if (!ref.isEmpty()) ms.mediaRef = ref;
                    r.skipCurrentElement();
                } else {
                    r.skipCurrentElement();
                }
            }
            registerPrObject(mediaSources, id, uid, ms);
        } else if ((tag == QLatin1String("VideoClip")
                    || tag == QLatin1String("AudioClip")
                    || tag == QLatin1String("Clip")) && hasObjectKey) {
            PrClip c;
            while (r.readNextStartElement()) {
                const QStringView ct = r.name();
                if (ct == QLatin1String("Name")) {
                    c.name = r.readElementText().trimmed();
                } else if (ct == QLatin1String("Source")) {
                    c.sourceRef = attrObjectRef(r.attributes());
                    r.skipCurrentElement();
                } else if (ct == QLatin1String("Media")) {
                    c.mediaRef = attrObjectRef(r.attributes());
                    r.skipCurrentElement();
                } else if (ct == QLatin1String("InPoint")) {
                    bool ok = false;
                    const qint64 v = r.readElementText().trimmed().toLongLong(&ok);
                    if (ok) { c.inTicks = v; c.hasIn = true; }
                } else if (ct == QLatin1String("OutPoint")) {
                    bool ok = false;
                    const qint64 v = r.readElementText().trimmed().toLongLong(&ok);
                    if (ok) { c.outTicks = v; c.hasOut = true; }
                } else if (ct == QLatin1String("Clip")) {
                    // Nested <Clip> wrapper inside <VideoClip>/<AudioClip>
                    while (r.readNextStartElement()) {
                        if (r.name() == QLatin1String("Source")) {
                            c.sourceRef = attrObjectRef(r.attributes());
                            r.skipCurrentElement();
                        } else if (r.name() == QLatin1String("InPoint")) {
                            bool ok = false;
                            const qint64 v = r.readElementText().trimmed().toLongLong(&ok);
                            if (ok) { c.inTicks = v; c.hasIn = true; }
                        } else if (r.name() == QLatin1String("OutPoint")) {
                            bool ok = false;
                            const qint64 v = r.readElementText().trimmed().toLongLong(&ok);
                            if (ok) { c.outTicks = v; c.hasOut = true; }
                        } else {
                            r.skipCurrentElement();
                        }
                    }
                } else {
                    r.skipCurrentElement();
                }
            }
            registerPrObject(clips, id, uid, c);
        } else if (tag == QLatin1String("SubClip") && hasObjectKey) {
            PrSubClip sc;
            while (r.readNextStartElement()) {
                if (r.name() == QLatin1String("Name")) {
                    sc.name = r.readElementText().trimmed();
                } else if (r.name() == QLatin1String("Clip")) {
                    sc.clipRef = attrObjectRef(r.attributes());
                    r.skipCurrentElement();
                } else {
                    r.skipCurrentElement();
                }
            }
            registerPrObject(subClips, id, uid, sc);
        } else if ((tag == QLatin1String("VideoClipTrackItem")
                    || tag == QLatin1String("AudioClipTrackItem")) && hasObjectKey) {
            PrTrackItem item;
            item.isAudio = (tag == QLatin1String("AudioClipTrackItem"));
            auto readTrackItemChildren = [&](auto &&self, int depth) -> void {
                if (!checkPrprojDepth(r, depth))
                    return;
                while (r.readNextStartElement()) {
                    const QStringView it = r.name();
                    if (it == QLatin1String("Name")) {
                        item.name = r.readElementText().trimmed();
                    } else if (it == QLatin1String("Start")) {
                        item.startTicks = r.readElementText().trimmed().toLongLong();
                    } else if (it == QLatin1String("End")) {
                        item.endTicks = r.readElementText().trimmed().toLongLong();
                    } else if (it == QLatin1String("InPoint")) {
                        bool ok = false;
                        const qint64 v = r.readElementText().trimmed().toLongLong(&ok);
                        if (ok) { item.inTicks = v; item.hasIn = true; }
                    } else if (it == QLatin1String("OutPoint")) {
                        bool ok = false;
                        const qint64 v = r.readElementText().trimmed().toLongLong(&ok);
                        if (ok) { item.outTicks = v; item.hasOut = true; }
                    } else if (it == QLatin1String("SubClip")) {
                        const QString ref = attrObjectRef(r.attributes());
                        if (!ref.isEmpty()) item.subClipRef = ref;
                        r.skipCurrentElement();
                    } else if (it == QLatin1String("Clip")) {
                        const QString ref = attrObjectRef(r.attributes());
                        if (!ref.isEmpty()) item.clipRef = ref;
                        r.skipCurrentElement();
                    } else if (it == QLatin1String("Media")) {
                        const QString ref = attrObjectRef(r.attributes());
                        if (!ref.isEmpty()) item.mediaRef = ref;
                        r.skipCurrentElement();
                    } else if (it == QLatin1String("ClipTrackItem")
                               || it == QLatin1String("TrackItem")) {
                        self(self, depth + 1);
                    } else {
                        r.skipCurrentElement();
                    }
                }
            };
            readTrackItemChildren(readTrackItemChildren, 2);
            registerPrObject(trackItems, id, uid, item);
        } else if ((tag == QLatin1String("VideoClipTrack")
                    || tag == QLatin1String("AudioClipTrack")) && hasObjectKey) {
            PrTrack tr;
            tr.id = id.isEmpty() ? uidKey(uid) : idKey(id);
            tr.isAudio = (tag == QLatin1String("AudioClipTrack"));
            auto readTrackChildren = [&](auto &&self, int depth) -> void {
                if (!checkPrprojDepth(r, depth))
                    return;
                while (r.readNextStartElement()) {
                    const QStringView tt = r.name();
                    if (tt == QLatin1String("TrackItem")) {
                        const QString ref = attrObjectRef(r.attributes());
                        if (!ref.isEmpty()) tr.itemRefs.append(ref);
                        r.skipCurrentElement();
                    } else if (tt == QLatin1String("TrackItems")
                               || tt == QLatin1String("ClipTrack")
                               || tt == QLatin1String("Track")) {
                        self(self, depth + 1);
                    } else {
                        r.skipCurrentElement();
                    }
                }
            };
            readTrackChildren(readTrackChildren, 2);
            registerPrObject(tracks, id, uid, tr);
        } else if ((tag == QLatin1String("VideoTrackGroup")
                    || tag == QLatin1String("AudioTrackGroup")) && hasObjectKey) {
            PrTrackGroup tg;
            tg.isAudio = (tag == QLatin1String("AudioTrackGroup"));
            auto readGroupChildren = [&](auto &&self, int depth) -> void {
                if (!checkPrprojDepth(r, depth))
                    return;
                while (r.readNextStartElement()) {
                    const QStringView gt = r.name();
                    if (gt == QLatin1String("Track")) {
                        const QString ref = attrObjectRef(r.attributes());
                        if (!ref.isEmpty()) tg.trackRefs.append(ref);
                        r.skipCurrentElement();
                    } else if (gt == QLatin1String("Tracks")
                               || gt == QLatin1String("TrackGroup")) {
                        self(self, depth + 1);
                    } else {
                        r.skipCurrentElement();
                    }
                }
            };
            readGroupChildren(readGroupChildren, 2);
            registerPrObject(trackGroups, id, uid, tg);
        } else if (tag == QLatin1String("Sequence") && hasObjectKey) {
            PrSequence seq;
            seq.id = id.isEmpty() ? uid : id;
            while (r.readNextStartElement()) {
                const QStringView st = r.name();
                if (st == QLatin1String("Name")) {
                    seq.name = r.readElementText().trimmed();
                } else if (st == QLatin1String("FrameRate")) {
                    bool ok = false;
                    const double ticks = r.readElementText().trimmed().toDouble(&ok);
                    if (ok && ticks > 0.0)
                        seq.fps = kPremiereTicksPerSecond / ticks;
                } else if (st == QLatin1String("TrackGroups")) {
                    while (r.readNextStartElement()) {
                        if (r.name() == QLatin1String("TrackGroup")) {
                            const QString ref = attrObjectRef(r.attributes());
                            if (!ref.isEmpty()) {
                                seq.trackGroupRefs.append(ref);
                                r.skipCurrentElement();
                            } else {
                                // Some Premiere versions wrap TrackGroup in <TrackGroup><Second ObjectRef="..."/>
                                while (r.readNextStartElement()) {
                                    if (r.name() == QLatin1String("Second")) {
                                        const QString sref = attrObjectRef(r.attributes());
                                        if (!sref.isEmpty()) seq.trackGroupRefs.append(sref);
                                    }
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
            sequences.append(seq);
        } else {
            r.skipCurrentElement();
        }
    }
}

// ===========================================================================
// DaVinci Resolve (.drp) parser
// ===========================================================================

struct DrpMediaItem {
    QString id;
    QString name;
    QString filePath;
    double fps = 0.0;
};

struct DrpClip {
    QString name;
    QString mediaRef;
    QString filePath;
    double startFrames = 0.0;
    double durationFrames = 0.0;
    double inFrames = 0.0;
    bool hasIn = false;
};

struct DrpTrack {
    bool isAudio = false;
    QVector<DrpClip> clips;
};

struct DrpSequence {
    QString name;
    double fps = 30.0;
    QVector<DrpTrack> videoTracks;
    QVector<DrpTrack> audioTracks;
};

void parseDrpMediaPoolXml(QXmlStreamReader &r, QHash<QString, DrpMediaItem> &mediaMap)
{
    while (!r.atEnd()) {
        if (!r.readNextStartElement())
            continue;
        const QStringView tag = r.name();
        if (tag == QLatin1String("Sm2MpMedia")
            || tag == QLatin1String("MediaPoolItem")
            || tag == QLatin1String("BtMediaInfo")) {
            DrpMediaItem item;
            item.id = r.attributes().value(QLatin1String("DbId")).toString();
            if (item.id.isEmpty())
                item.id = r.attributes().value(QLatin1String("id")).toString();
            QString dir, fname;
            while (r.readNextStartElement()) {
                const QStringView ct = r.name();
                if (ct == QLatin1String("DbId") || ct == QLatin1String("MediaId")) {
                    const QString v = r.readElementText().trimmed();
                    if (!v.isEmpty()) item.id = v;
                } else if (ct == QLatin1String("ClipName") || ct == QLatin1String("Name")) {
                    const QString v = r.readElementText().trimmed();
                    if (!v.isEmpty()) {
                        if (item.name.isEmpty()) item.name = v;
                        if (ct == QLatin1String("Name")) fname = v;
                    }
                } else if (ct == QLatin1String("FilePath") || ct == QLatin1String("MediaFilePath")) {
                    const QString v = r.readElementText().trimmed();
                    if (!v.isEmpty()) item.filePath = v;
                } else if (ct == QLatin1String("Dir") || ct == QLatin1String("MediaDir")) {
                    dir = r.readElementText().trimmed();
                } else if (ct == QLatin1String("FPS") || ct == QLatin1String("FrameRate")) {
                    bool ok = false;
                    const double f = r.readElementText().trimmed().toDouble(&ok);
                    if (ok && f > 0.0) item.fps = f;
                } else {
                    r.skipCurrentElement();
                }
            }
            if (item.filePath.isEmpty() && !dir.isEmpty() && !fname.isEmpty())
                item.filePath = QDir(dir).filePath(fname);
            if (!item.id.isEmpty())
                mediaMap.insert(item.id, item);
            if (!item.name.isEmpty() && !mediaMap.contains(item.name))
                mediaMap.insert(item.name, item);
        }
    }
}

void parseDrpSequenceXml(QXmlStreamReader &r, double defaultFps,
                         QVector<DrpSequence> &sequences)
{
    DrpSequence seq;
    seq.fps = defaultFps;
    bool foundAnyTrack = false;

    auto readClip = [&](QXmlStreamReader &xr) -> DrpClip {
        DrpClip c;
        while (xr.readNextStartElement()) {
            const QStringView ct = xr.name();
            if (ct == QLatin1String("Name") || ct == QLatin1String("ClipName")) {
                c.name = xr.readElementText().trimmed();
            } else if (ct == QLatin1String("MediaRef") || ct == QLatin1String("MediaId")
                       || ct == QLatin1String("MediaPoolItemId")) {
                c.mediaRef = xr.readElementText().trimmed();
            } else if (ct == QLatin1String("FilePath") || ct == QLatin1String("MediaFilePath")) {
                c.filePath = xr.readElementText().trimmed();
            } else if (ct == QLatin1String("Start") || ct == QLatin1String("RecordStart")) {
                c.startFrames = xr.readElementText().trimmed().toDouble();
            } else if (ct == QLatin1String("Duration") || ct == QLatin1String("Length")) {
                c.durationFrames = xr.readElementText().trimmed().toDouble();
            } else if (ct == QLatin1String("MediaStartTime") || ct == QLatin1String("In")
                       || ct == QLatin1String("SourceStart")) {
                bool ok = false;
                const double v = xr.readElementText().trimmed().toDouble(&ok);
                if (ok) { c.inFrames = v; c.hasIn = true; }
            } else {
                xr.skipCurrentElement();
            }
        }
        return c;
    };

    while (!r.atEnd()) {
        if (!r.readNextStartElement())
            continue;
        const QStringView tag = r.name();
        if (tag == QLatin1String("Name") && seq.name.isEmpty()) {
            seq.name = r.readElementText().trimmed();
        } else if (tag == QLatin1String("TimelineFrameRate") || tag == QLatin1String("FrameRate")) {
            bool ok = false;
            const double f = r.readElementText().trimmed().toDouble(&ok);
            if (ok && f > 0.0) seq.fps = f;
        } else if (tag == QLatin1String("BtVideoTrack") || tag == QLatin1String("Sm2TiVideoTrack")
                   || tag == QLatin1String("VideoTrack")) {
            DrpTrack tr;
            tr.isAudio = false;
            while (r.readNextStartElement()) {
                const QStringView ct = r.name();
                if (ct == QLatin1String("Sm2TiVideoClip") || ct == QLatin1String("VideoClip")
                    || ct == QLatin1String("Clip")) {
                    DrpClip c = readClip(r);
                    if (c.durationFrames > 0.0)
                        tr.clips.append(c);
                } else {
                    r.skipCurrentElement();
                }
            }
            if (!tr.clips.isEmpty()) {
                seq.videoTracks.append(tr);
                foundAnyTrack = true;
            }
        } else if (tag == QLatin1String("BtAudioTrack") || tag == QLatin1String("Sm2TiAudioTrack")
                   || tag == QLatin1String("AudioTrack")) {
            DrpTrack tr;
            tr.isAudio = true;
            while (r.readNextStartElement()) {
                const QStringView ct = r.name();
                if (ct == QLatin1String("Sm2TiAudioClip") || ct == QLatin1String("AudioClip")
                    || ct == QLatin1String("Clip")) {
                    DrpClip c = readClip(r);
                    if (c.durationFrames > 0.0)
                        tr.clips.append(c);
                } else {
                    r.skipCurrentElement();
                }
            }
            if (!tr.clips.isEmpty()) {
                seq.audioTracks.append(tr);
                foundAnyTrack = true;
            }
        }
    }

    if (!r.hasError() && foundAnyTrack)
        sequences.append(seq);
}

} // namespace

// ===========================================================================
// Public API
// ===========================================================================

xmeml::ImportResult parsePrprojXml(const QString &xml, const QString &directory)
{
    xmeml::ImportResult result;
    QXmlStreamReader r(xml);

    bool foundRoot = false;
    QHash<QString, PrMedia> medias;
    QHash<QString, PrMediaSource> mediaSources;
    QHash<QString, PrClip> clips;
    QHash<QString, PrSubClip> subClips;
    QHash<QString, PrTrackItem> trackItems;
    QHash<QString, PrTrack> tracks;
    QHash<QString, PrTrackGroup> trackGroups;
    QVector<PrSequence> sequences;

    while (!r.atEnd()) {
        if (r.readNextStartElement()) {
            if (r.name() == QLatin1String("PremiereData")) {
                foundRoot = true;
                parsePrprojElementTree(r, medias, mediaSources, clips, subClips,
                                       trackItems, tracks, trackGroups, sequences);
                break;
            }
        }
    }

    while (!r.atEnd())
        r.readNext();

    if (r.hasError()) {
        result.error = QStringLiteral("Premiere プロジェクト XML 構文エラー (行 %1): %2")
                           .arg(r.lineNumber())
                           .arg(r.errorString());
        return result;
    }
    if (!foundRoot) {
        result.error = QStringLiteral("有効な Adobe Premiere Pro プロジェクト (<PremiereData>) ではありません。");
        return result;
    }

    QSet<QString> countedPaths;

    auto resolveItemClip = [&](const PrTrackItem &item) -> ClipInfo {
        ClipInfo ci;
        QString mediaId = item.mediaRef;
        QString clipId = item.clipRef;
        QString name = item.name;

        if (!item.subClipRef.isEmpty() && subClips.contains(item.subClipRef)) {
            const PrSubClip &sc = subClips.value(item.subClipRef);
            if (name.isEmpty()) name = sc.name;
            if (clipId.isEmpty()) clipId = sc.clipRef;
        }
        qint64 inTicks = item.inTicks;
        qint64 outTicks = item.outTicks;
        bool hasIn = item.hasIn;
        bool hasOut = item.hasOut;

        if (!clipId.isEmpty() && clips.contains(clipId)) {
            const PrClip &pc = clips.value(clipId);
            if (name.isEmpty()) name = pc.name;
            if (!hasIn && pc.hasIn) { inTicks = pc.inTicks; hasIn = true; }
            if (!hasOut && pc.hasOut) { outTicks = pc.outTicks; hasOut = true; }
            if (mediaId.isEmpty()) mediaId = pc.mediaRef;
            if (mediaId.isEmpty() && !pc.sourceRef.isEmpty() && mediaSources.contains(pc.sourceRef))
                mediaId = mediaSources.value(pc.sourceRef).mediaRef;
        }

        QString rawPath;
        if (!mediaId.isEmpty() && medias.contains(mediaId)) {
            const PrMedia &pm = medias.value(mediaId);
            rawPath = pm.filePath;
            if (name.isEmpty()) name = pm.title;
        }

        const double startSec = qMax(0.0, static_cast<double>(item.startTicks) / kPremiereTicksPerSecond);
        const double endSec = qMax(startSec, static_cast<double>(item.endTicks) / kPremiereTicksPerSecond);
        const double durSec = endSec - startSec;

        ci.filePath = resolveMediaPath(rawPath, directory,
                                       result.resolvedFiles, result.unresolvedFiles, countedPaths);
        ci.displayName = !name.isEmpty() ? name : QFileInfo(ci.filePath).fileName();
        ci.inPoint = hasIn ? qMax(0.0, static_cast<double>(inTicks) / kPremiereTicksPerSecond) : 0.0;
        ci.outPoint = (hasOut && outTicks > inTicks)
            ? (static_cast<double>(outTicks) / kPremiereTicksPerSecond)
            : (ci.inPoint + durSec);
        ci.duration = qMax(ci.outPoint, ci.inPoint + durSec);
        return ci;
    };

    auto buildTrackList = [&](const QStringList &trackIds,
                              QVector<QVector<ClipInfo>> &outTracks) {
        outTracks.clear();
        for (const QString &tid : trackIds) {
            if (!tracks.contains(tid))
                continue;
            const PrTrack &tr = tracks.value(tid);
            struct Placed { double startSec; ClipInfo clip; };
            QVector<Placed> placed;
            for (const QString &iid : tr.itemRefs) {
                if (!trackItems.contains(iid))
                    continue;
                const PrTrackItem &ti = trackItems.value(iid);
                if (ti.endTicks <= ti.startTicks)
                    continue;
                const double startSec = qMax(0.0, static_cast<double>(ti.startTicks) / kPremiereTicksPerSecond);
                placed.append({startSec, resolveItemClip(ti)});
            }
            if (placed.isEmpty())
                continue;
            std::stable_sort(placed.begin(), placed.end(),
                             [](const Placed &a, const Placed &b) { return a.startSec < b.startSec; });
            QVector<ClipInfo> lane;
            double cursor = 0.0;
            for (auto &p : placed) {
                p.clip.leadInSec = qMax(0.0, p.startSec - cursor);
                lane.append(p.clip);
                cursor = p.startSec + p.clip.effectiveDuration();
            }
            outTracks.append(lane);
        }
        if (outTracks.isEmpty())
            outTracks.append(QVector<ClipInfo>{});
    };

    // If no <Sequence> object was present, synthesize one from all tracks found
    if (sequences.isEmpty() && !tracks.isEmpty()) {
        PrSequence synth;
        synth.id = QStringLiteral("prproj-seq-0");
        synth.name = QStringLiteral("Premiere Project");
        PrTrackGroup vtg, atg;
        atg.isAudio = true;
        for (auto it = tracks.constBegin(); it != tracks.constEnd(); ++it) {
            if (it.key() != it.value().id)
                continue; // The other key is an alias for the same track.
            if (it.value().isAudio) atg.trackRefs.append(it.key());
            else vtg.trackRefs.append(it.key());
        }
        // No parsed sequence references these groups.
        const QString videoGroup = QStringLiteral("synth:video");
        const QString audioGroup = QStringLiteral("synth:audio");
        trackGroups.insert(videoGroup, vtg);
        trackGroups.insert(audioGroup, atg);
        synth.trackGroupRefs << videoGroup << audioGroup;
        sequences.append(synth);
    }

    if (sequences.isEmpty()) {
        result.error = QStringLiteral("Premiere プロジェクト内にシーケンスが見つかりません。");
        return result;
    }

    auto populateSequence = [&](const PrSequence &seq,
                                QVector<QVector<ClipInfo>> &vTracks,
                                QVector<QVector<ClipInfo>> &aTracks) {
        QStringList vIds, aIds;
        for (const QString &tgId : seq.trackGroupRefs) {
            if (!trackGroups.contains(tgId))
                continue;
            const PrTrackGroup &tg = trackGroups.value(tgId);
            if (tg.isAudio) aIds.append(tg.trackRefs);
            else vIds.append(tg.trackRefs);
        }
        buildTrackList(vIds, vTracks);
        buildTrackList(aIds, aTracks);
    };

    const PrSequence &primary = sequences.first();
    result.title = primary.name.isEmpty() ? QStringLiteral("Premiere Sequence") : primary.name;
    result.fps = primary.fps > 0.0 ? primary.fps : 30.0;
    populateSequence(primary, result.videoTracks, result.audioTracks);

    for (int i = 1; i < sequences.size(); ++i) {
        TimelineSequence ts;
        ts.id = sequences[i].id.isEmpty() ? QStringLiteral("prproj-seq-%1").arg(i) : sequences[i].id;
        ts.name = sequences[i].name.isEmpty() ? ts.id : sequences[i].name;
        populateSequence(sequences[i], ts.videoTracks, ts.audioTracks);
        result.sequences.append(ts);
    }

    result.warnings.append(QStringLiteral(
        "Premiere Pro プロジェクト (.prproj) からタイムライン構成を抽出しました。Premiere 固有エフェクトや一部キーフレームは省略されます。"));
    return result;
}

xmeml::ImportResult readPrproj(const QString &filePath)
{
    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly)) {
        xmeml::ImportResult r;
        r.error = QStringLiteral(".prproj ファイルを開けません: %1").arg(filePath);
        return r;
    }
    const QByteArray raw = file.readAll();
    QByteArray xmlBytes;
    if (archive::isGzipData(raw)) {
        QString gunzipErr;
        if (!archive::gunzip(raw, &xmlBytes, &gunzipErr)) {
            xmeml::ImportResult r;
            r.error = QStringLiteral(".prproj の gzip 展開に失敗しました: %1").arg(gunzipErr);
            return r;
        }
    } else {
        xmlBytes = raw;
    }

    auto result = parsePrprojXml(QString::fromUtf8(xmlBytes), QFileInfo(filePath).absolutePath());
    if (result.title.trimmed().isEmpty())
        result.title = QFileInfo(filePath).completeBaseName();
    return result;
}

xmeml::ImportResult parseDrpArchive(const QByteArray &zipData, const QString &directory)
{
    xmeml::ImportResult result;
    QMap<QString, QByteArray> entries;
    QString zipErr;
    if (!archive::readZipEntries(zipData, &entries, &zipErr)) {
        result.error = QStringLiteral(".drp アーカイブの読み込みに失敗しました: %1").arg(zipErr);
        return result;
    }

    auto checkXml = [&](const QXmlStreamReader &r, const QString &entryName) {
        if (!r.hasError())
            return true;
        result.error = QStringLiteral(".drp 内の XML 構文エラー (%1、行 %2): %3")
                           .arg(entryName).arg(r.lineNumber()).arg(r.errorString());
        return false;
    };

    // 1. Check if an embedded FCP7 XML (<xmeml>) exists inside the archive
    for (auto it = entries.constBegin(); it != entries.constEnd(); ++it) {
        if (it.key().endsWith(QLatin1String(".xml"), Qt::CaseInsensitive)
            && it.value().contains("<xmeml")) {
            auto xres = xmeml::parseXml(QString::fromUtf8(it.value()), directory);
            if (xres.error.isEmpty())
                return xres;
            // A well-formed embedded XML without an importable sequence can
            // fall back to the native timeline files.
            QXmlStreamReader r(it.value());
            while (!r.atEnd())
                r.readNext();
            if (!checkXml(r, it.key()))
                return result;
        }
    }

    // 2. Parse project.xml for project name & default FPS
    QString projectName;
    double projectFps = 30.0;
    for (auto it = entries.constBegin(); it != entries.constEnd(); ++it) {
        if (it.key().endsWith(QLatin1String("project.xml"), Qt::CaseInsensitive)) {
            QXmlStreamReader r(it.value());
            while (!r.atEnd()) {
                if (!r.readNextStartElement()) continue;
                if (r.name() == QLatin1String("ProjectName") || r.name() == QLatin1String("Name")) {
                    const QString v = r.readElementText().trimmed();
                    if (projectName.isEmpty() && !v.isEmpty()) projectName = v;
                } else if (r.name() == QLatin1String("TimelineFrameRate")) {
                    bool ok = false;
                    const double f = r.readElementText().trimmed().toDouble(&ok);
                    if (ok && f > 0.0) projectFps = f;
                }
            }
            if (!checkXml(r, it.key()))
                return result;
        }
    }

    // 3. Parse MediaPool XMLs
    QHash<QString, DrpMediaItem> mediaMap;
    for (auto it = entries.constBegin(); it != entries.constEnd(); ++it) {
        if (it.key().contains(QLatin1String("MediaPool"), Qt::CaseInsensitive)
            && it.key().endsWith(QLatin1String(".xml"), Qt::CaseInsensitive)) {
            QXmlStreamReader r(it.value());
            parseDrpMediaPoolXml(r, mediaMap);
            if (!checkXml(r, it.key()))
                return result;
        }
    }

    // 4. Parse SeqContainer XMLs
    QVector<DrpSequence> sequences;
    for (auto it = entries.constBegin(); it != entries.constEnd(); ++it) {
        if ((it.key().contains(QLatin1String("SeqContainer"), Qt::CaseInsensitive)
             || it.key().contains(QLatin1String("Sequence"), Qt::CaseInsensitive))
            && it.key().endsWith(QLatin1String(".xml"), Qt::CaseInsensitive)) {
            QXmlStreamReader r(it.value());
            parseDrpSequenceXml(r, projectFps, sequences);
            if (!checkXml(r, it.key()))
                return result;
        }
    }

    if (sequences.isEmpty()) {
        result.error = QStringLiteral(".drp 内に読み取り可能なタイムライン (SeqContainer) が見つかりません。DaVinci Resolve から FCPXML または FCP7 XML での書き出しもお試しください。");
        return result;
    }

    QSet<QString> countedPaths;
    auto convertTracks = [&](const QVector<DrpTrack> &srcTracks,
                             double seqFps,
                             QVector<QVector<ClipInfo>> &dstTracks) {
        dstTracks.clear();
        const double fps = seqFps > 0.0 ? seqFps : 30.0;
        for (const DrpTrack &tr : srcTracks) {
            struct Placed { double startSec; ClipInfo clip; };
            QVector<Placed> placed;
            for (const DrpClip &dc : tr.clips) {
                if (dc.durationFrames <= 0.0) continue;
                QString rawPath = dc.filePath;
                QString name = dc.name;
                if (rawPath.isEmpty() && !dc.mediaRef.isEmpty() && mediaMap.contains(dc.mediaRef)) {
                    const DrpMediaItem &mi = mediaMap.value(dc.mediaRef);
                    rawPath = mi.filePath;
                    if (name.isEmpty()) name = mi.name;
                }
                if (rawPath.isEmpty() && !name.isEmpty() && mediaMap.contains(name)) {
                    rawPath = mediaMap.value(name).filePath;
                }

                const double startSec = qMax(0.0, dc.startFrames / fps);
                const double durSec = dc.durationFrames / fps;
                const double inSec = dc.hasIn ? qMax(0.0, dc.inFrames / fps) : 0.0;

                ClipInfo ci;
                ci.filePath = resolveMediaPath(rawPath, directory,
                                               result.resolvedFiles, result.unresolvedFiles, countedPaths);
                ci.displayName = !name.isEmpty() ? name : QFileInfo(ci.filePath).fileName();
                ci.inPoint = inSec;
                ci.outPoint = inSec + durSec;
                ci.duration = ci.outPoint;
                placed.append({startSec, ci});
            }
            if (placed.isEmpty())
                continue;
            std::stable_sort(placed.begin(), placed.end(),
                             [](const Placed &a, const Placed &b) { return a.startSec < b.startSec; });
            QVector<ClipInfo> lane;
            double cursor = 0.0;
            for (auto &p : placed) {
                p.clip.leadInSec = qMax(0.0, p.startSec - cursor);
                lane.append(p.clip);
                cursor = p.startSec + p.clip.effectiveDuration();
            }
            dstTracks.append(lane);
        }
        if (dstTracks.isEmpty())
            dstTracks.append(QVector<ClipInfo>{});
    };

    const DrpSequence &primary = sequences.first();
    result.title = !primary.name.isEmpty()
        ? primary.name
        : (!projectName.isEmpty() ? projectName : QStringLiteral("DaVinci Resolve Project"));
    result.fps = primary.fps > 0.0 ? primary.fps : projectFps;
    convertTracks(primary.videoTracks, result.fps, result.videoTracks);
    convertTracks(primary.audioTracks, result.fps, result.audioTracks);

    for (int i = 1; i < sequences.size(); ++i) {
        TimelineSequence ts;
        ts.id = QStringLiteral("drp-seq-%1").arg(i);
        ts.name = sequences[i].name.isEmpty() ? ts.id : sequences[i].name;
        convertTracks(sequences[i].videoTracks, sequences[i].fps, ts.videoTracks);
        convertTracks(sequences[i].audioTracks, sequences[i].fps, ts.audioTracks);
        result.sequences.append(ts);
    }

    result.warnings.append(QStringLiteral(
        "DaVinci Resolve プロジェクト (.drp) からタイムライン構成を抽出しました。Color ノードや Fusion 合成は省略されます。"));
    return result;
}

xmeml::ImportResult readDrp(const QString &filePath)
{
    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly)) {
        xmeml::ImportResult r;
        r.error = QStringLiteral(".drp ファイルを開けません: %1").arg(filePath);
        return r;
    }
    auto result = parseDrpArchive(file.readAll(), QFileInfo(filePath).absolutePath());
    if (result.title.trimmed().isEmpty())
        result.title = QFileInfo(filePath).completeBaseName();
    return result;
}

fcpx::xml::ImportResult readFcpxmlOrBundle(const QString &path)
{
    const QFileInfo fi(path);
    if (fi.isDir()) {
        // .fcpxmld bundle: look for Info.fcpxml first
        const QString infoXml = QDir(path).filePath(QStringLiteral("Info.fcpxml"));
        if (QFileInfo::exists(infoXml))
            return fcpx::xml::readFcpxml(infoXml);

        // Scan for any *.fcpxml inside the bundle (.fcpxmld / .fcpbundle)
        QDirIterator it(path, {QStringLiteral("*.fcpxml")}, QDir::Files, QDirIterator::Subdirectories);
        if (it.hasNext())
            return fcpx::xml::readFcpxml(it.next());

        fcpx::xml::ImportResult r;
        r.error = QStringLiteral(
            "バンドル内に FCPXML (Info.fcpxml) が見つかりません: %1\n"
            "Final Cut Pro から「ファイル → XML を書き出す (.fcpxml / .fcpxmld)」で書き出したファイルをご使用ください。")
                      .arg(path);
        return r;
    }
    return fcpx::xml::readFcpxml(path);
}

} // namespace nativenle
