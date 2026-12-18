#include "PremiereXmlExporter.h"
#include "Timeline.h"

#include <QFileInfo>
#include <QHash>
#include <QMap>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QUrl>
#include <QXmlStreamWriter>
#include <cmath>

// ---------------------------------------------------------------------------
// Internal helpers
// ---------------------------------------------------------------------------

static bool isNtsc(double fps)
{
    return std::abs(fps - std::round(fps)) > 0.01;
}

static QString ntscString(double fps)
{
    return isNtsc(fps) ? QStringLiteral("TRUE") : QStringLiteral("FALSE");
}

static int frameDuration(double durationSec, double fps)
{
    return static_cast<int>(std::round(durationSec * fps));
}

// Write <rate> element (timebase + ntsc)
static void writeRate(QXmlStreamWriter& w, double fps)
{
    w.writeStartElement(QStringLiteral("rate"));
    w.writeTextElement(QStringLiteral("timebase"), QString::number(static_cast<int>(std::round(fps))));
    w.writeTextElement(QStringLiteral("ntsc"), ntscString(fps));
    w.writeEndElement(); // rate
}

// Write <samplecharacteristics> for video format
static void writeVideoSampleChars(QXmlStreamWriter& w, int width, int height, double fps)
{
    w.writeStartElement(QStringLiteral("samplecharacteristics"));
    w.writeTextElement(QStringLiteral("width"), QString::number(width));
    w.writeTextElement(QStringLiteral("height"), QString::number(height));
    writeRate(w, fps);
    w.writeEndElement(); // samplecharacteristics
}

// Write <format> element inside <video>
static void writeVideoFormat(QXmlStreamWriter& w, int width, int height, double fps)
{
    w.writeStartElement(QStringLiteral("format"));
    writeVideoSampleChars(w, width, height, fps);
    w.writeEndElement(); // format
}

// Write <file id="file-N"> element.
// In a clipitem inside the sequence, this is the full definition.
// In audio clipitems, it is just a reference (<file id="file-N"/>).
static void writeFileElement(QXmlStreamWriter& w,
                              const QString& fileId,
                              const PremiereHighlight& h,
                              const PremiereVideoInfo& info,
                              int frames)
{
    w.writeStartElement(QStringLiteral("file"));
    w.writeAttribute(QStringLiteral("id"), fileId);

    // name = stem of clip path
    const QFileInfo fi(h.filePath);
    w.writeTextElement(QStringLiteral("name"), fi.completeBaseName());

    // pathurl as file:// URI
    w.writeTextElement(QStringLiteral("pathurl"), QUrl::fromLocalFile(h.filePath).toString());

    w.writeTextElement(QStringLiteral("duration"), QString::number(frames));
    writeRate(w, info.fps);

    // media samplecharacteristics
    w.writeStartElement(QStringLiteral("media"));

    w.writeStartElement(QStringLiteral("video"));
    w.writeStartElement(QStringLiteral("samplecharacteristics"));
    w.writeTextElement(QStringLiteral("width"), QString::number(info.width));
    w.writeTextElement(QStringLiteral("height"), QString::number(info.height));
    w.writeEndElement(); // samplecharacteristics
    w.writeEndElement(); // video

    w.writeStartElement(QStringLiteral("audio"));
    w.writeStartElement(QStringLiteral("samplecharacteristics"));
    w.writeTextElement(QStringLiteral("depth"), QStringLiteral("16"));
    w.writeTextElement(QStringLiteral("samplerate"), QStringLiteral("48000"));
    w.writeEndElement(); // samplecharacteristics
    w.writeEndElement(); // audio

    w.writeEndElement(); // media
    w.writeEndElement(); // file
}

// Write a <sequence id="sequence-N"> element.
static void writeSequence(QXmlStreamWriter& w,
                           int seqIndex,
                           const QString& fileId,
                           const PremiereHighlight& h,
                           const PremiereVideoInfo& info)
{
    const int frames = frameDuration(h.durationSec(), info.fps);

    w.writeStartElement(QStringLiteral("sequence"));
    w.writeAttribute(QStringLiteral("id"), QStringLiteral("sequence-%1").arg(seqIndex));

    w.writeTextElement(QStringLiteral("name"), h.title);
    w.writeTextElement(QStringLiteral("duration"), QString::number(frames));

    writeRate(w, info.fps);

    // <timecode>
    w.writeStartElement(QStringLiteral("timecode"));
    {
        // timecode rate — NDF (ntsc=FALSE)
        w.writeStartElement(QStringLiteral("rate"));
        w.writeTextElement(QStringLiteral("timebase"), QString::number(static_cast<int>(std::round(info.fps))));
        w.writeTextElement(QStringLiteral("ntsc"), QStringLiteral("FALSE"));
        w.writeEndElement(); // rate
    }
    w.writeTextElement(QStringLiteral("string"), QStringLiteral("00:00:00:00"));
    w.writeTextElement(QStringLiteral("frame"), QStringLiteral("0"));
    w.writeTextElement(QStringLiteral("displayformat"), QStringLiteral("NDF"));
    w.writeEndElement(); // timecode

    // <media>
    w.writeStartElement(QStringLiteral("media"));

    // --- video ---
    w.writeStartElement(QStringLiteral("video"));
    writeVideoFormat(w, info.width, info.height, info.fps);

    w.writeStartElement(QStringLiteral("track"));
    {
        w.writeStartElement(QStringLiteral("clipitem"));
        w.writeAttribute(QStringLiteral("id"), QStringLiteral("clipitem-v-%1").arg(seqIndex));

        w.writeTextElement(QStringLiteral("name"), h.title);
        w.writeTextElement(QStringLiteral("start"), QStringLiteral("0"));
        w.writeTextElement(QStringLiteral("end"), QString::number(frames));
        w.writeTextElement(QStringLiteral("in"), QStringLiteral("0"));
        w.writeTextElement(QStringLiteral("out"), QString::number(frames));

        writeFileElement(w, fileId, h, info, frames);

        w.writeEndElement(); // clipitem
    }
    w.writeEndElement(); // track
    w.writeEndElement(); // video

    // --- audio (stereo: 2 tracks) ---
    w.writeStartElement(QStringLiteral("audio"));
    for (int ch = 1; ch <= 2; ++ch) {
        w.writeStartElement(QStringLiteral("track"));

        w.writeStartElement(QStringLiteral("clipitem"));
        w.writeAttribute(QStringLiteral("id"), QStringLiteral("clipitem-a%1-%2").arg(ch).arg(seqIndex));

        w.writeTextElement(QStringLiteral("name"), h.title);
        w.writeTextElement(QStringLiteral("start"), QStringLiteral("0"));
        w.writeTextElement(QStringLiteral("end"), QString::number(frames));
        w.writeTextElement(QStringLiteral("in"), QStringLiteral("0"));
        w.writeTextElement(QStringLiteral("out"), QString::number(frames));

        // file reference only (id attr, no body repeated)
        w.writeStartElement(QStringLiteral("file"));
        w.writeAttribute(QStringLiteral("id"), fileId);
        w.writeEndElement(); // file

        w.writeStartElement(QStringLiteral("sourcetrack"));
        w.writeTextElement(QStringLiteral("mediatype"), QStringLiteral("audio"));
        w.writeTextElement(QStringLiteral("trackindex"), QString::number(ch));
        w.writeEndElement(); // sourcetrack

        w.writeEndElement(); // clipitem
        w.writeEndElement(); // track
    }
    w.writeEndElement(); // audio

    w.writeEndElement(); // media
    w.writeEndElement(); // sequence
}

// Write DOCTYPE header + xmeml body into an open device.
// Returns false if the writer entered an error state.
static bool writeXmemlToFile(QIODevice& file,
                              const QList<PremiereHighlight>& highlights,
                              const PremiereVideoInfo& videoInfo,
                              const QString& projectName,
                              bool individualMode,         // true → no bin wrapper
                              int seqIndexOffset = 1)      // 1-based start
{
    // Write DOCTYPE preamble manually (QXmlStreamWriter cannot emit <!DOCTYPE ...>)
    static const char kDoctype[] =
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<!DOCTYPE xmeml>\n";
    if (file.write(kDoctype, sizeof(kDoctype) - 1) != sizeof(kDoctype) - 1)
        return false;

    QXmlStreamWriter w(&file);
    w.setAutoFormatting(true);
    w.setAutoFormattingIndent(2);

    // Do NOT call writeStartDocument() — DOCTYPE was already written manually.

    w.writeStartElement(QStringLiteral("xmeml"));
    w.writeAttribute(QStringLiteral("version"), QStringLiteral("4"));

    w.writeStartElement(QStringLiteral("project"));
    w.writeTextElement(QStringLiteral("name"), projectName);

    w.writeStartElement(QStringLiteral("children"));

    if (!individualMode) {
        // Combined mode: add a bin for media files
        w.writeStartElement(QStringLiteral("bin"));
        w.writeTextElement(QStringLiteral("name"), QStringLiteral("Media"));
        w.writeStartElement(QStringLiteral("children"));

        for (int i = 0; i < highlights.size(); ++i) {
            const PremiereHighlight& h = highlights[i];
            const int seqIdx = seqIndexOffset + i;
            const QString fileId = QStringLiteral("file-%1").arg(seqIdx);
            const int frames = frameDuration(h.durationSec(), videoInfo.fps);

            // masterclip in bin
            w.writeStartElement(QStringLiteral("clip"));
            w.writeAttribute(QStringLiteral("id"), QStringLiteral("masterclip-%1").arg(seqIdx));
            w.writeTextElement(QStringLiteral("name"), h.title);
            writeFileElement(w, fileId, h, videoInfo, frames);
            w.writeEndElement(); // clip
        }

        w.writeEndElement(); // children (bin)
        w.writeEndElement(); // bin
    }

    // Sequences
    for (int i = 0; i < highlights.size(); ++i) {
        const int seqIdx = seqIndexOffset + i;
        const QString fileId = QStringLiteral("file-%1").arg(seqIdx);
        writeSequence(w, seqIdx, fileId, highlights[i], videoInfo);
    }

    w.writeEndElement(); // children (project)
    w.writeEndElement(); // project
    w.writeEndElement(); // xmeml

    return !w.hasError();
}

// ---------------------------------------------------------------------------
// Public static methods
// ---------------------------------------------------------------------------

bool PremiereXmlExporter::generateCombinedXml(
    const QList<PremiereHighlight>& highlights,
    const PremiereVideoInfo& videoInfo,
    const QString& outputPath,
    const QString& projectName)
{
    if (highlights.isEmpty())
        return false;

    QSaveFile file(outputPath);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Text)) {
        return false;
    }

    if (!writeXmemlToFile(file, highlights, videoInfo, projectName,
                          /*individualMode=*/false, /*seqIndexOffset=*/1)) {
        file.cancelWriting();
        return false;
    }
    return file.commit();
}

QList<QString> PremiereXmlExporter::generateIndividualXmls(
    const QList<PremiereHighlight>& highlights,
    const PremiereVideoInfo& videoInfo,
    const QString& outputDir)
{
    QList<QString> result;

    for (int i = 0; i < highlights.size(); ++i) {
        const PremiereHighlight& h = highlights[i];

        // File name: use title, sanitised, with a 1-based zero-padded index
        // prefix so highlights sharing the same title never overwrite each other.
        QString safeName = h.title;
        safeName.replace(QRegularExpression(QStringLiteral("[/\\\\:*?\"<>|]")), QStringLiteral("_"));
        if (safeName.isEmpty())
            safeName = QStringLiteral("clip");

        const QString prefix = QStringLiteral("%1-").arg(i + 1, 3, 10, QLatin1Char('0'));
        const QString outputPath =
            outputDir + QStringLiteral("/") + prefix + safeName + QStringLiteral(".xml");

        QSaveFile file(outputPath);
        if (!file.open(QIODevice::WriteOnly | QIODevice::Text))
            continue;

        QList<PremiereHighlight> single;
        single.append(h);

        if (!writeXmemlToFile(file, single, videoInfo, h.title,
                              /*individualMode=*/true, /*seqIndexOffset=*/1)) {
            file.cancelWriting();
            continue;
        }
        if (file.commit())
            result.append(outputPath);
    }

    return result;
}

QString PremiereXmlExporter::buildTimelineXml(
    const Timeline& timeline,
    const PremiereVideoInfo& videoInfo,
    const QString& projectName)
{
    const double fps = videoInfo.fps > 0.0 ? videoInfo.fps : 30.0;
    const int width = videoInfo.width > 0 ? videoInfo.width : 1920;
    const int height = videoInfo.height > 0 ? videoInfo.height : 1080;

    // Pre-assign unique file IDs and clipitem IDs (grouped by linkGroup)
    QHash<QString, QString> pathToFileId;
    QSet<QString> definedFileIds;
    int nextFileNum = 1;
    auto getFileId = [&](const QString& path) -> QString {
        auto it = pathToFileId.find(path);
        if (it == pathToFileId.end()) {
            const QString id = QStringLiteral("file-%1").arg(nextFileNum++);
            it = pathToFileId.insert(path, id);
        }
        return it.value();
    };

    struct ClipIdRec {
        QString itemId;
        bool isAudio = false;
        int trackIdx = 0;
        int clipIdx = 0;
    };
    QMap<int, QVector<ClipIdRec>> linkGroups;

    const auto& vTracks = timeline.videoTracks();
    const auto& aTracks = timeline.audioTracks();
    const int vTrackCount = vTracks.size();
    const int aTrackCount = aTracks.size();

    QVector<QVector<QString>> vClipIds(vTrackCount);
    QVector<QVector<QString>> aClipIds(aTrackCount);
    int totalFrames = 0;

    for (int t = 0; t < vTrackCount; ++t) {
        if (!vTracks[t]) continue;
        const auto& clips = vTracks[t]->clips();
        vClipIds[t].resize(clips.size());
        double cursor = 0.0;
        for (int i = 0; i < clips.size(); ++i) {
            const auto& c = clips[i];
            const QString id = QStringLiteral("clipitem-v%1-%2").arg(t + 1).arg(i + 1);
            vClipIds[t][i] = id;
            if (c.linkGroup > 0)
                linkGroups[c.linkGroup].append({id, false, t + 1, i + 1});
            cursor += qMax(0.0, c.leadInSec) + c.effectiveDuration();
            totalFrames = qMax(totalFrames, frameDuration(cursor, fps));
        }
    }
    for (int t = 0; t < aTrackCount; ++t) {
        if (!aTracks[t]) continue;
        const auto& clips = aTracks[t]->clips();
        aClipIds[t].resize(clips.size());
        double cursor = 0.0;
        for (int i = 0; i < clips.size(); ++i) {
            const auto& c = clips[i];
            const QString id = QStringLiteral("clipitem-a%1-%2").arg(t + 1).arg(i + 1);
            aClipIds[t][i] = id;
            if (c.linkGroup > 0)
                linkGroups[c.linkGroup].append({id, true, t + 1, i + 1});
            cursor += qMax(0.0, c.leadInSec) + c.effectiveDuration();
            totalFrames = qMax(totalFrames, frameDuration(cursor, fps));
        }
    }

    QString out;
    QXmlStreamWriter w(&out);
    w.setAutoFormatting(true);
    w.setAutoFormattingIndent(2);
    w.writeStartDocument(QStringLiteral("1.0"));
    w.writeDTD(QStringLiteral("<!DOCTYPE xmeml>"));

    w.writeStartElement(QStringLiteral("xmeml"));
    w.writeAttribute(QStringLiteral("version"), QStringLiteral("4"));
    w.writeStartElement(QStringLiteral("project"));
    w.writeTextElement(QStringLiteral("name"), projectName);
    w.writeStartElement(QStringLiteral("children"));

    w.writeStartElement(QStringLiteral("sequence"));
    w.writeAttribute(QStringLiteral("id"), QStringLiteral("sequence-1"));
    w.writeTextElement(QStringLiteral("name"), projectName);
    w.writeTextElement(QStringLiteral("duration"), QString::number(totalFrames));
    writeRate(w, fps);

    // Markers
    for (const Marker& m : timeline.markers()) {
        w.writeStartElement(QStringLiteral("marker"));
        w.writeTextElement(QStringLiteral("name"), m.label);
        if (!m.note.isEmpty())
            w.writeTextElement(QStringLiteral("comment"), m.note);
        const int inF = frameDuration(static_cast<double>(m.timelineUs) / 1e6, fps);
        w.writeTextElement(QStringLiteral("in"), QString::number(inF));
        const int outF = m.durationUs > 0
            ? frameDuration(static_cast<double>(m.timelineUs + m.durationUs) / 1e6, fps)
            : -1;
        w.writeTextElement(QStringLiteral("out"), QString::number(outF));
        if (m.color.isValid()) {
            w.writeStartElement(QStringLiteral("color"));
            w.writeTextElement(QStringLiteral("red"), QString::number(m.color.red()));
            w.writeTextElement(QStringLiteral("green"), QString::number(m.color.green()));
            w.writeTextElement(QStringLiteral("blue"), QString::number(m.color.blue()));
            w.writeEndElement();
        }
        w.writeEndElement(); // marker
    }

    auto writeClipItem = [&](const ClipInfo& c, const QString& itemId,
                             bool isAudio, double startSec) {
        const double durSec = c.effectiveDuration();
        const int startF = frameDuration(startSec, fps);
        const int endF = frameDuration(startSec + durSec, fps);
        const int inF = frameDuration(qMax(0.0, c.inPoint), fps);
        const double srcOut = (c.outPoint > c.inPoint) ? c.outPoint : (c.inPoint + durSec * qMax(0.05, c.speed));
        const int outF = frameDuration(srcOut, fps);
        const int fileDurF = frameDuration(qMax(c.duration, srcOut), fps);

        w.writeStartElement(QStringLiteral("clipitem"));
        w.writeAttribute(QStringLiteral("id"), itemId);
        w.writeTextElement(QStringLiteral("name"),
                           c.displayName.isEmpty() ? QFileInfo(c.filePath).fileName() : c.displayName);
        w.writeTextElement(QStringLiteral("enabled"), c.visible ? QStringLiteral("TRUE") : QStringLiteral("FALSE"));
        w.writeTextElement(QStringLiteral("duration"), QString::number(qMax(1, fileDurF)));
        writeRate(w, fps);
        w.writeTextElement(QStringLiteral("start"), QString::number(startF));
        w.writeTextElement(QStringLiteral("end"), QString::number(endF));
        w.writeTextElement(QStringLiteral("in"), QString::number(inF));
        w.writeTextElement(QStringLiteral("out"), QString::number(outF));

        if (!c.filePath.isEmpty()) {
            const QString fileId = getFileId(c.filePath);
            w.writeStartElement(QStringLiteral("file"));
            w.writeAttribute(QStringLiteral("id"), fileId);
            if (!definedFileIds.contains(fileId)) {
                definedFileIds.insert(fileId);
                w.writeTextElement(QStringLiteral("name"), QFileInfo(c.filePath).completeBaseName());
                w.writeTextElement(QStringLiteral("pathurl"), QUrl::fromLocalFile(c.filePath).toString());
                w.writeTextElement(QStringLiteral("duration"), QString::number(qMax(1, fileDurF)));
                writeRate(w, fps);
            }
            w.writeEndElement(); // file
        }

        // Speed / Time Remap filter
        if (std::abs(c.speed - 1.0) > 1e-4 || c.reversed) {
            w.writeStartElement(QStringLiteral("filter"));
            w.writeStartElement(QStringLiteral("effect"));
            w.writeTextElement(QStringLiteral("name"), QStringLiteral("Time Remap"));
            w.writeTextElement(QStringLiteral("effectid"), QStringLiteral("timeremap"));
            w.writeStartElement(QStringLiteral("parameter"));
            w.writeTextElement(QStringLiteral("parameterid"), QStringLiteral("speed"));
            w.writeTextElement(QStringLiteral("value"), QString::number(c.speed * 100.0, 'f', 2));
            w.writeEndElement();
            if (c.reversed) {
                w.writeStartElement(QStringLiteral("parameter"));
                w.writeTextElement(QStringLiteral("parameterid"), QStringLiteral("reverse"));
                w.writeTextElement(QStringLiteral("value"), QStringLiteral("TRUE"));
                w.writeEndElement();
            }
            w.writeEndElement();
            w.writeEndElement();
        }

        // Opacity filter (video)
        if (!isAudio && std::abs(c.opacity - 1.0) > 1e-4) {
            w.writeStartElement(QStringLiteral("filter"));
            w.writeStartElement(QStringLiteral("effect"));
            w.writeTextElement(QStringLiteral("name"), QStringLiteral("Opacity"));
            w.writeTextElement(QStringLiteral("effectid"), QStringLiteral("opacity"));
            w.writeStartElement(QStringLiteral("parameter"));
            w.writeTextElement(QStringLiteral("parameterid"), QStringLiteral("opacity"));
            w.writeTextElement(QStringLiteral("value"), QString::number(c.opacity * 100.0, 'f', 2));
            w.writeEndElement();
            w.writeEndElement();
            w.writeEndElement();
        }

        // Audio levels filter (audio)
        if (isAudio && std::abs(c.volume - 1.0) > 1e-4) {
            w.writeStartElement(QStringLiteral("filter"));
            w.writeStartElement(QStringLiteral("effect"));
            w.writeTextElement(QStringLiteral("name"), QStringLiteral("Audio Levels"));
            w.writeTextElement(QStringLiteral("effectid"), QStringLiteral("audiolevels"));
            w.writeStartElement(QStringLiteral("parameter"));
            w.writeTextElement(QStringLiteral("parameterid"), QStringLiteral("level"));
            w.writeTextElement(QStringLiteral("value"), QString::number(c.volume, 'f', 4));
            w.writeEndElement();
            w.writeEndElement();
            w.writeEndElement();
        }

        // Link entries
        if (c.linkGroup > 0 && linkGroups.contains(c.linkGroup)) {
            for (const auto& rec : linkGroups.value(c.linkGroup)) {
                w.writeStartElement(QStringLiteral("link"));
                w.writeTextElement(QStringLiteral("linkclipref"), rec.itemId);
                w.writeTextElement(QStringLiteral("mediatype"),
                                   rec.isAudio ? QStringLiteral("audio") : QStringLiteral("video"));
                w.writeTextElement(QStringLiteral("trackindex"), QString::number(rec.trackIdx));
                w.writeTextElement(QStringLiteral("clipindex"), QString::number(rec.clipIdx));
                w.writeEndElement();
            }
        }

        w.writeEndElement(); // clipitem

        // Trail-out transition
        if (!isAudio && c.trailOut.type != TransitionType::None && c.trailOut.duration > 0.0) {
            const int halfF = qMax(1, frameDuration(c.trailOut.duration * 0.5, fps));
            w.writeStartElement(QStringLiteral("transitionitem"));
            w.writeTextElement(QStringLiteral("start"), QString::number(qMax(0, endF - halfF)));
            w.writeTextElement(QStringLiteral("end"), QString::number(endF + halfF));
            w.writeTextElement(QStringLiteral("alignment"), QStringLiteral("center"));
            w.writeStartElement(QStringLiteral("effect"));
            w.writeTextElement(QStringLiteral("name"), Transition::typeName(c.trailOut.type));
            w.writeTextElement(QStringLiteral("effectid"), Transition::typeName(c.trailOut.type).remove(QLatin1Char(' ')));
            w.writeEndElement();
            w.writeEndElement();
        }
    };

    // Video lead-in (e.g. Fade In, or a dissolve only on the incoming edge).
    // A lead-in that merely mirrors the abutting previous clip's trail-out is
    // already carried by that clip's centered transitionitem. Any other lead-in
    // is written before its clipitem as a "start-black" transition beginning at
    // the clip's start, so a reader attaches it to this clip's head only.
    auto writeLeadIn = [&](const QVector<ClipInfo>& clips, int i, double startSec) {
        const ClipInfo& c = clips[i];
        if (c.leadIn.type == TransitionType::None || c.leadIn.duration <= 0.0)
            return;
        const int durF = qMax(1, frameDuration(c.leadIn.duration, fps));
        if (i > 0 && c.leadInSec <= 1e-6) {
            const ClipInfo& prev = clips[i - 1];
            const bool mirrored = isOverlapTransition(c.leadIn.type)
                && prev.trailOut.type == c.leadIn.type
                && qAbs(frameDuration(prev.trailOut.duration, fps) - durF) <= 1;
            if (mirrored)
                return;
        }
        const int startF = frameDuration(startSec, fps);
        w.writeStartElement(QStringLiteral("transitionitem"));
        w.writeTextElement(QStringLiteral("start"), QString::number(startF));
        w.writeTextElement(QStringLiteral("end"), QString::number(startF + durF));
        w.writeTextElement(QStringLiteral("alignment"), QStringLiteral("start-black"));
        w.writeStartElement(QStringLiteral("effect"));
        w.writeTextElement(QStringLiteral("name"), Transition::typeName(c.leadIn.type));
        w.writeTextElement(QStringLiteral("effectid"), Transition::typeName(c.leadIn.type).remove(QLatin1Char(' ')));
        w.writeEndElement();
        w.writeEndElement();
    };

    w.writeStartElement(QStringLiteral("media"));

    // Video tracks
    w.writeStartElement(QStringLiteral("video"));
    writeVideoFormat(w, width, height, fps);
    for (int t = 0; t < vTrackCount; ++t) {
        if (!vTracks[t]) continue;
        w.writeStartElement(QStringLiteral("track"));
        const auto& clips = vTracks[t]->clips();
        double cursor = 0.0;
        for (int i = 0; i < clips.size(); ++i) {
            cursor += qMax(0.0, clips[i].leadInSec);
            writeLeadIn(clips, i, cursor);
            writeClipItem(clips[i], vClipIds[t][i], false, cursor);
            cursor += clips[i].effectiveDuration();
        }
        w.writeEndElement(); // track
    }
    w.writeEndElement(); // video

    // Audio tracks
    w.writeStartElement(QStringLiteral("audio"));
    for (int t = 0; t < aTrackCount; ++t) {
        if (!aTracks[t]) continue;
        w.writeStartElement(QStringLiteral("track"));
        const auto& clips = aTracks[t]->clips();
        double cursor = 0.0;
        for (int i = 0; i < clips.size(); ++i) {
            cursor += qMax(0.0, clips[i].leadInSec);
            writeClipItem(clips[i], aClipIds[t][i], true, cursor);
            cursor += clips[i].effectiveDuration();
        }
        w.writeEndElement(); // track
    }
    w.writeEndElement(); // audio

    w.writeEndElement(); // media
    w.writeEndElement(); // sequence
    w.writeEndElement(); // children
    w.writeEndElement(); // project
    w.writeEndElement(); // xmeml
    w.writeEndDocument();
    return w.hasError() ? QString() : out;
}

bool PremiereXmlExporter::exportTimeline(
    const Timeline& timeline,
    const PremiereVideoInfo& videoInfo,
    const QString& outputPath,
    const QString& projectName)
{
    const QString xml = buildTimelineXml(timeline, videoInfo, projectName);
    if (xml.isEmpty())
        return false;
    QSaveFile file(outputPath);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Text))
        return false;
    const QByteArray bytes = xml.toUtf8();
    if (file.write(bytes) != bytes.size()) {
        file.cancelWriting();
        return false;
    }
    return file.commit();
}
