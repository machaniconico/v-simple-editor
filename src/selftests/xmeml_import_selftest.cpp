#include "../ArchiveUtils.h"
#include "../AudioMeterWidget.h"
#include "../MainWindow.h"
#include "../DavinciResolveXmlExporter.h"
#include "../FcpxmlExporter.h"
#include "../NativeNleImport.h"
#include "../PremiereXmlExporter.h"
#include "../Timeline.h"
#include "../XmemlImport.h"
#include "SelftestGate.h"

#include <QApplication>
#include <QDir>
#include <QDockWidget>
#include <QFrame>
#include <QImage>
#include <QOffscreenSurface>
#include <QOpenGLContext>
#include <QScrollArea>
#include <QScrollBar>
#include <QFile>
#include <QTemporaryDir>
#include <QtEndian>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#ifdef near
#undef near
#endif
#else
#include <csignal>
#include <sys/resource.h>
#endif

#include <cmath>
#include <cstdio>

int runXmemlImportSelftest()
{
    selftest::GateTally tally;
    auto near = [](double a, double b, double eps = 1e-3) { return std::abs(a - b) < eps; };
    const auto hasSettings = [&](const Timeline &timeline, int width, int height, double fps) {
        int actualWidth = 0, actualHeight = 0;
        double actualFps = 0.0;
        timeline.activeSequenceEffectiveSettings(actualWidth, actualHeight, actualFps);
        return actualWidth == width && actualHeight == height && near(actualFps, fps);
    };

    QTemporaryDir dir;
    if (!dir.isValid()) {
        tally.gate(1, false, "Cannot create temporary directory");
        for (int gate = 2; gate <= 22; ++gate)
            tally.skip(gate, "Cannot create temporary directory");
        return tally.finish("xmeml-import");
    }

    // Create dummy media files on disk so path resolution counts resolved files
    auto touchFile = [&](const QString &name) {
        const QString p = dir.filePath(name);
        QFile f(p);
        if (f.open(QIODevice::WriteOnly))
            f.write("dummy");
        return p;
    };
    const QString mediaA = touchFile(QStringLiteral("clip_a.mp4"));
    const QString mediaB = touchFile(QStringLiteral("clip_b.mov"));

    // -----------------------------------------------------------------------
    // G1: Roundtrip with PremiereXmlExporter::generateCombinedXml (2 sequences)
    // -----------------------------------------------------------------------
    {
        QList<PremiereHighlight> highlights;
        highlights.append({mediaA, QStringLiteral("Opening Seq"), 0.0, 4.0});
        highlights.append({mediaB, QStringLiteral("Second Seq"), 10.0, 15.0});
        PremiereVideoInfo vinfo{1920, 1080, 30.0};
        const QString xmlPath = dir.filePath(QStringLiteral("premiere_combined.xml"));
        const bool exported = PremiereXmlExporter::generateCombinedXml(
            highlights, vinfo, xmlPath, QStringLiteral("Test Project"));

        auto res = xmeml::readXmeml(xmlPath);
        const bool ok = exported
            && res.error.isEmpty()
            && res.title == QStringLiteral("Opening Seq")
            && res.videoTracks.size() >= 1 && res.videoTracks[0].size() == 1
            && res.audioTracks.size() >= 1 && res.audioTracks[0].size() == 1
            && near(res.videoTracks[0][0].effectiveDuration(), 4.0)
            && res.sequences.size() == 1
            && res.sequences[0].name == QStringLiteral("Second Seq")
            && res.resolvedFiles == 2 && res.unresolvedFiles == 0;
        std::fprintf(stderr, "G1 premiere-roundtrip ok=%d err=%s title=%s vClips=%d aClips=%d extraSeqs=%d resolved=%d\n",
                     int(ok), res.error.toUtf8().constData(), res.title.toUtf8().constData(),
                     int(res.videoTracks.isEmpty() ? 0 : res.videoTracks[0].size()),
                     int(res.audioTracks.isEmpty() ? 0 : res.audioTracks[0].size()),
                     int(res.sequences.size()), res.resolvedFiles);
        tally.gate(1, ok);
    }

    // -----------------------------------------------------------------------
    // G2: Roundtrip with DavinciResolveXmlExporter::buildXml (multi-track xmeml v4)
    // -----------------------------------------------------------------------
    {
        davinci::xml::ExporterConfig cfg;
        cfg.sequenceName = QStringLiteral("Resolve Seq");
        cfg.fps = 24;
        cfg.width = 3840;
        cfg.height = 2160;
        QVector<davinci::xml::ClipEntry> entries;
        entries.append({mediaA, 0, 72, 0, 0});   // 0..3s on V1
        entries.append({mediaB, 96, 144, 0, 0}); // 4..6s on V1 (1s gap)
        entries.append({mediaB, 24, 72, 1, 0});  // 1..3s on V2

        const QString xml = davinci::xml::buildXml(entries, cfg);
        auto res = xmeml::parseXml(xml, dir.path());
        const bool ok = res.error.isEmpty()
            && res.title == QStringLiteral("Resolve Seq")
            && near(res.fps, 24.0)
            && res.width == 3840 && res.height == 2160
            && res.videoTracks.size() == 2
            && res.videoTracks[0].size() == 2
            && near(res.videoTracks[0][0].effectiveDuration(), 3.0)
            && near(res.videoTracks[0][1].leadInSec, 1.0)
            && near(res.videoTracks[0][1].effectiveDuration(), 2.0)
            && res.videoTracks[1].size() == 1
            && near(res.videoTracks[1][0].leadInSec, 1.0);
        std::fprintf(stderr, "G2 davinci-roundtrip ok=%d err=%s tracks=%d\n",
                     int(ok), res.error.toUtf8().constData(), int(res.videoTracks.size()));
        tally.gate(2, ok);
    }

    // -----------------------------------------------------------------------
    // G3: Full FCP7 XML features (NTSC 29.97, filters, transitions, markers,
    //     file back-ref, nested sequence, applyImport onto Timeline)
    // -----------------------------------------------------------------------
    {
        const QString urlA = QUrl::fromLocalFile(mediaA).toString();
        const QString fullXml = QStringLiteral(R"(<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE xmeml>
<xmeml version="5">
  <sequence id="seq-main">
    <name>Full Feature Seq</name>
    <rate><timebase>30</timebase><ntsc>TRUE</ntsc></rate>
    <marker>
      <name>Intro</name>
      <comment>Start marker</comment>
      <in>30</in>
      <out>60</out>
      <color><red>0</red><green>255</green><blue>128</blue></color>
    </marker>
    <media>
      <video>
        <format><samplecharacteristics><width>1920</width><height>1080</height></samplecharacteristics></format>
        <track>
          <clipitem id="v1">
            <name>Shot A</name>
            <start>0</start><end>-1</end>
            <in>30</in><out>150</out>
            <file id="file-a"><name>clip_a</name><pathurl>%1</pathurl><duration>300</duration></file>
            <filter>
              <effect>
                <name>Time Remap</name><effectid>timeremap</effectid>
                <parameter><parameterid>speed</parameterid><value>200</value></parameter>
              </effect>
            </filter>
            <filter>
              <effect>
                <name>Opacity</name><effectid>opacity</effectid>
                <parameter><parameterid>opacity</parameterid><value>75</value></parameter>
              </effect>
            </filter>
            <link><linkclipref>v1</linkclipref></link>
            <link><linkclipref>a1</linkclipref></link>
          </clipitem>
          <transitionitem>
            <start>50</start><end>70</end>
            <alignment>center</alignment>
            <effect><name>Cross Dissolve</name><effectid>CrossDissolve</effectid></effect>
          </transitionitem>
          <clipitem id="v2">
            <name>Nested Sub</name>
            <start>-1</start><end>120</end>
            <in>0</in><out>60</out>
            <sequence id="seq-sub"/>
          </clipitem>
        </track>
      </video>
      <audio>
        <track>
          <clipitem id="a1">
            <name>Shot A Audio</name>
            <start>0</start><end>60</end>
            <in>30</in><out>90</out>
            <file id="file-a"/>
            <filter>
              <effect>
                <name>Audio Levels</name><effectid>audiolevels</effectid>
                <parameter><parameterid>level</parameterid><value>0.5</value></parameter>
              </effect>
            </filter>
            <link><linkclipref>v1</linkclipref></link>
            <link><linkclipref>a1</linkclipref></link>
          </clipitem>
        </track>
      </audio>
    </media>
  </sequence>
  <sequence id="seq-sub">
    <name>Sub Seq</name>
    <rate><timebase>30</timebase><ntsc>FALSE</ntsc></rate>
    <media>
      <video><track>
        <clipitem id="sv1"><name>SubClip</name><start>0</start><end>60</end><in>0</in><out>60</out><file id="file-a"/></clipitem>
      </track></video>
    </media>
  </sequence>
</xmeml>)").arg(urlA);

        auto res = xmeml::parseXml(fullXml, dir.path());
        Timeline tl;
        QStringList warnings;
        const bool applied = xmeml::applyImport(tl, res, &warnings);
        const bool ok = res.error.isEmpty() && applied
            && near(res.fps, 30.0 * 1000.0 / 1001.0, 1e-4)
            && res.videoTracks[0].size() == 2
            && near(res.videoTracks[0][0].speed, 2.0)
            && near(res.videoTracks[0][0].opacity, 0.75)
            && res.videoTracks[0][0].trailOut.type == TransitionType::CrossDissolve
            && !res.videoTracks[0][1].sequenceRefId.isEmpty()
            && res.audioTracks[0].size() == 1
            && near(res.audioTracks[0][0].volume, 0.5)
            && res.videoTracks[0][0].linkGroup > 0
            && res.videoTracks[0][0].linkGroup == res.audioTracks[0][0].linkGroup
            && tl.markers().size() == 1
            && tl.markers()[0].label == QStringLiteral("Intro")
            && tl.markers()[0].durationUs > 0;
        std::fprintf(stderr, "G3 full-xmeml ok=%d applied=%d fps=%.4f markers=%d\n",
                     int(ok), int(applied), res.fps, int(tl.markers().size()));
        tally.gate(3, ok);
    }

    // -----------------------------------------------------------------------
    // G4: ArchiveUtils (gzipStore -> gunzip, writeZipStore -> readZipEntries,
    //     plus real zlib-compressed Fixed/Dynamic Huffman DEFLATE via qCompress)
    // -----------------------------------------------------------------------
    {
        const QByteArray payload = QByteArray("Hello Premiere & DaVinci Archive! 0123456789 ABCDEF ").repeated(200);
        const QByteArray gz = archive::gzipStore(payload);
        QByteArray gunzipped;
        QString err;
        const bool gzOk = archive::isGzipData(gz)
            && archive::gunzip(gz, &gunzipped, &err)
            && gunzipped == payload;

        // Real compressed DEFLATE stream from Qt's zlib qCompress:
        // [4-byte BE uncompressed size][2-byte zlib header][raw deflate][4-byte Adler32]
        const QByteArray qComp = qCompress(payload, 9);
        const QByteArray rawDeflate = qComp.mid(6, qComp.size() - 10);
        QByteArray inflated;
        const bool huffOk = archive::inflateRaw(rawDeflate, &inflated, &err)
            && inflated == payload;

        QMap<QString, QByteArray> files;
        files.insert(QStringLiteral("project.xml"), QByteArray("<Project/>"));
        files.insert(QStringLiteral("SeqContainer/seq1.xml"), payload);
        const QByteArray zip = archive::writeZipStore(files);
        QMap<QString, QByteArray> extracted;
        const bool zipOk = archive::isZipData(zip)
            && archive::readZipEntries(zip, &extracted, &err)
            && extracted.size() == 2
            && extracted.value(QStringLiteral("project.xml")) == QByteArray("<Project/>")
            && extracted.value(QStringLiteral("SeqContainer/seq1.xml")) == payload;

        std::fprintf(stderr, "G4 archive-utils ok=%d gzOk=%d huffOk=%d zipOk=%d\n",
                     int(gzOk && huffOk && zipOk), int(gzOk), int(huffOk), int(zipOk));
        tally.gate(4, gzOk && huffOk && zipOk);
    }

    // -----------------------------------------------------------------------
    // G5: Adobe Premiere Pro .prproj (gzip-compressed XML) import + applyImport
    // -----------------------------------------------------------------------
    {
        // 1 sec = 254016000000 ticks; 30fps = 8467200000 ticks/frame
        const QString prprojXml = QStringLiteral(R"(<?xml version="1.0" encoding="UTF-8"?>
<PremiereData Version="3">
  <Media ObjectID="10">
    <Title>Clip A</Title>
    <ActualMediaFilePath>%1</ActualMediaFilePath>
  </Media>
  <VideoMediaSource ObjectID="11">
    <Media ObjectRef="10"/>
  </VideoMediaSource>
  <VideoClip ObjectID="12">
    <Name>Clip A</Name>
    <Source ObjectRef="11"/>
    <InPoint>254016000000</InPoint>
    <OutPoint>1016064000000</OutPoint>
  </VideoClip>
  <SubClip ObjectID="13">
    <Name>Shot 1</Name>
    <Clip ObjectRef="12"/>
  </SubClip>
  <VideoClipTrackItem ObjectID="20">
    <Start>508032000000</Start>
    <End>1270080000000</End>
    <SubClip ObjectRef="13"/>
  </VideoClipTrackItem>
  <VideoClipTrack ObjectID="30">
    <TrackItems><TrackItem ObjectRef="20"/></TrackItems>
  </VideoClipTrack>
  <VideoTrackGroup ObjectID="40">
    <Tracks><Track ObjectRef="30"/></Tracks>
  </VideoTrackGroup>
  <Sequence ObjectID="50">
    <Name>Premiere Main</Name>
    <FrameRate>8467200000</FrameRate>
    <TrackGroups><TrackGroup ObjectRef="40"/></TrackGroups>
  </Sequence>
</PremiereData>)").arg(mediaA);

        const QString prprojPath = dir.filePath(QStringLiteral("test.prproj"));
        QFile f(prprojPath);
        const bool wrote = f.open(QIODevice::WriteOnly)
            && f.write(archive::gzipStore(prprojXml.toUtf8())) > 0;
        f.close();

        auto res = nativenle::readPrproj(prprojPath);
        Timeline tl;
        tl.setProjectOutputConfig(3840, 2160, true, 60.0);
        const bool applied = xmeml::applyImport(tl, res);
        const bool ok = wrote && res.error.isEmpty() && applied
            && hasSettings(tl, 3840, 2160, 60.0)
            && res.title == QStringLiteral("Premiere Main")
            && near(res.fps, 30.0)
            && res.videoTracks.size() == 1 && res.videoTracks[0].size() == 1
            && near(res.videoTracks[0][0].leadInSec, 2.0)
            && near(res.videoTracks[0][0].inPoint, 1.0)
            && near(res.videoTracks[0][0].outPoint, 4.0)
            && res.resolvedFiles == 1;
        std::fprintf(stderr, "G5 prproj-import ok=%d err=%s title=%s\n",
                     int(ok), res.error.toUtf8().constData(), res.title.toUtf8().constData());
        tally.gate(5, ok);
    }

    // -----------------------------------------------------------------------
    // G6: DaVinci Resolve .drp (ZIP archive) import + applyImport
    // -----------------------------------------------------------------------
    {
        QMap<QString, QByteArray> drpEntries;
        drpEntries.insert(QStringLiteral("project.xml"),
            QByteArray("<SM_Project><ProjectName>Resolve Demo</ProjectName><TimelineFrameRate>24</TimelineFrameRate></SM_Project>"));
        drpEntries.insert(QStringLiteral("MediaPool/Master/MpFolder.xml"),
            QStringLiteral("<MediaPool><Sm2MpMedia DbId=\"mp-1\"><ClipName>B Roll</ClipName><FilePath>%1</FilePath></Sm2MpMedia></MediaPool>")
                .arg(mediaB).toUtf8());
        drpEntries.insert(QStringLiteral("SeqContainer/timeline1.xml"),
            QByteArray("<Sm2Sequence><Name>Resolve Edit</Name>"
                       "<BtVideoTrack><Sm2TiVideoClip><Name>B Roll</Name><MediaRef>mp-1</MediaRef>"
                       "<Start>24</Start><Duration>72</Duration><MediaStartTime>48</MediaStartTime>"
                       "</Sm2TiVideoClip></BtVideoTrack></Sm2Sequence>"));

        const QString drpPath = dir.filePath(QStringLiteral("demo.drp"));
        QFile f(drpPath);
        const bool wrote = f.open(QIODevice::WriteOnly)
            && f.write(archive::writeZipStore(drpEntries)) > 0;
        f.close();

        auto res = nativenle::readDrp(drpPath);
        Timeline tl;
        tl.setProjectOutputConfig(3840, 2160, true, 60.0);
        const bool applied = xmeml::applyImport(tl, res);
        const bool ok = wrote && res.error.isEmpty() && applied
            && hasSettings(tl, 3840, 2160, 60.0)
            && res.title == QStringLiteral("Resolve Edit")
            && near(res.fps, 24.0)
            && res.videoTracks.size() == 1 && res.videoTracks[0].size() == 1
            && near(res.videoTracks[0][0].leadInSec, 1.0)
            && near(res.videoTracks[0][0].inPoint, 2.0)
            && near(res.videoTracks[0][0].effectiveDuration(), 3.0)
            && res.resolvedFiles == 1;
        std::fprintf(stderr, "G6 drp-import ok=%d err=%s title=%s\n",
                     int(ok), res.error.toUtf8().constData(), res.title.toUtf8().constData());
        tally.gate(6, ok);
    }

    // -----------------------------------------------------------------------
    // G7: Final Cut Pro .fcpxmld bundle import
    // -----------------------------------------------------------------------
    {
        const QString bundleDir = dir.filePath(QStringLiteral("MyEdit.fcpxmld"));
        QDir().mkpath(bundleDir);
        fcpx::xml::ExporterConfig cfg;
        cfg.projectName = QStringLiteral("Bundle Project");
        const QVector<fcpx::xml::ClipEntry> clips{{mediaA, 0.0, 2.0, 0.0, QStringLiteral("BundleClip")}};
        const bool exported = fcpx::xml::exportProject(
            QDir(bundleDir).filePath(QStringLiteral("Info.fcpxml")), clips, cfg);
        auto res = nativenle::readFcpxmlOrBundle(bundleDir);
        const bool ok = exported && res.error.isEmpty()
            && res.title == QStringLiteral("Bundle Project")
            && res.videoTracks.size() == 1 && res.videoTracks[0].size() == 1;
        std::fprintf(stderr, "G7 fcpxmld-bundle ok=%d err=%s\n",
                     int(ok), res.error.toUtf8().constData());
        tally.gate(7, ok);
    }

    // -----------------------------------------------------------------------
    // G8: clip-extractor SE + BGM + Shorts + Japanese UTF-8 file:/// XML
    //     Verifies split-mono A1-A2 (Source), A3-A4 (BGM), A5-A6 (SE) collapse
    //     into 3 stereo tracks (A1/A2/A3) with exact SE cue timestamps.
    // -----------------------------------------------------------------------
    {
        const QString jpClip = touchFile(QStringLiteral("00h01m00s_神プレイ切り抜き.mp4"));
        const QString bgmWav = touchFile(QStringLiteral("bgm_upbeat.wav"));
        const QString seWav  = touchFile(QStringLiteral("se_boom.wav"));

        const QString clipExtractorXml = QStringLiteral(R"(<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE xmeml>
<xmeml version="4">
  <project>
    <name>clip-extractor-session</name>
    <children>
      <bin>
        <name>Media</name>
        <children>
          <clip id="masterclip-source">
            <name>input</name>
            <file id="file-source"><name>input</name><pathurl>%1</pathurl><duration>3600</duration></file>
          </clip>
          <clip id="masterclip-clip-1">
            <name>神プレイ切り抜き</name>
            <file id="file-clip-1"><name>00h01m00s_神プレイ切り抜き</name><pathurl>%2</pathurl><duration>600</duration></file>
          </clip>
          <clip id="masterclip-audio-1">
            <name>bgm_upbeat</name>
            <file id="file-audio-1"><name>bgm_upbeat</name><pathurl>%3</pathurl><duration>600</duration></file>
          </clip>
          <clip id="masterclip-audio-2">
            <name>se_boom</name>
            <file id="file-audio-2"><name>se_boom</name><pathurl>%4</pathurl><duration>60</duration></file>
          </clip>
        </children>
      </bin>
      <sequence id="sequence-1">
        <name>clip-extractor-session</name>
        <duration>3600</duration>
        <rate><timebase>60</timebase><ntsc>FALSE</ntsc></rate>
        <media>
          <video>
            <format><samplecharacteristics><width>1920</width><height>1080</height><rate><timebase>60</timebase><ntsc>FALSE</ntsc></rate></samplecharacteristics></format>
            <track>
              <clipitem id="clipitem-v1-1"><name>input</name><start>0</start><end>3600</end><in>0</in><out>3600</out><file id="file-source"/></clipitem>
            </track>
            <track>
              <clipitem id="clipitem-v2-1"><name>神プレイ切り抜き</name><start>600</start><end>1200</end><in>0</in><out>600</out><file id="file-clip-1"/></clipitem>
            </track>
          </video>
          <audio>
            <track>
              <clipitem id="clipitem-a1-1"><name>input</name><start>0</start><end>3600</end><in>0</in><out>3600</out><file id="file-source"/><sourcetrack><mediatype>audio</mediatype><trackindex>1</trackindex></sourcetrack></clipitem>
            </track>
            <track>
              <clipitem id="clipitem-a2-1"><name>input</name><start>0</start><end>3600</end><in>0</in><out>3600</out><file id="file-source"/><sourcetrack><mediatype>audio</mediatype><trackindex>2</trackindex></sourcetrack></clipitem>
            </track>
            <track>
              <clipitem id="clipitem-bgm-a1-1-1"><name>BGM: bgm_upbeat</name><start>600</start><end>1200</end><in>0</in><out>600</out><file id="file-audio-1"/><sourcetrack><mediatype>audio</mediatype><trackindex>1</trackindex></sourcetrack></clipitem>
            </track>
            <track>
              <clipitem id="clipitem-bgm-a2-1-1"><name>BGM: bgm_upbeat</name><start>600</start><end>1200</end><in>0</in><out>600</out><file id="file-audio-1"/><sourcetrack><mediatype>audio</mediatype><trackindex>2</trackindex></sourcetrack></clipitem>
            </track>
            <track>
              <clipitem id="clipitem-se-a1-1-1"><name>SE: se_boom</name><start>720</start><end>780</end><in>0</in><out>60</out><file id="file-audio-2"/><sourcetrack><mediatype>audio</mediatype><trackindex>1</trackindex></sourcetrack></clipitem>
              <clipitem id="clipitem-se-a1-2-1"><name>SE: se_boom</name><start>960</start><end>1020</end><in>0</in><out>60</out><file id="file-audio-2"/><sourcetrack><mediatype>audio</mediatype><trackindex>1</trackindex></sourcetrack></clipitem>
            </track>
            <track>
              <clipitem id="clipitem-se-a2-1-1"><name>SE: se_boom</name><start>720</start><end>780</end><in>0</in><out>60</out><file id="file-audio-2"/><sourcetrack><mediatype>audio</mediatype><trackindex>2</trackindex></sourcetrack></clipitem>
              <clipitem id="clipitem-se-a2-2-1"><name>SE: se_boom</name><start>960</start><end>1020</end><in>0</in><out>60</out><file id="file-audio-2"/><sourcetrack><mediatype>audio</mediatype><trackindex>2</trackindex></sourcetrack></clipitem>
            </track>
          </audio>
        </media>
      </sequence>
    </children>
  </project>
</xmeml>)")
            .arg(QUrl::fromLocalFile(mediaA).toString(),
                 QUrl::fromLocalFile(jpClip).toString(),
                 QUrl::fromLocalFile(bgmWav).toString(),
                 QUrl::fromLocalFile(seWav).toString());

        auto res = xmeml::parseXml(clipExtractorXml, dir.path());
        Timeline tl;
        const bool applied = xmeml::applyImport(tl, res);
        const bool ok = res.error.isEmpty() && applied
            && near(res.fps, 60.0)
            && res.videoTracks.size() == 2
            && res.videoTracks[1].size() == 1
            && res.videoTracks[1][0].filePath == jpClip
            && near(res.videoTracks[1][0].leadInSec, 10.0)
            && res.audioTracks.size() == 3 // 6 split-mono tracks collapsed to 3 stereo tracks!
            && res.audioTracks[1].size() == 1
            && res.audioTracks[1][0].displayName == QStringLiteral("BGM: bgm_upbeat")
            && near(res.audioTracks[1][0].leadInSec, 10.0)
            && res.audioTracks[2].size() == 2
            && res.audioTracks[2][0].displayName == QStringLiteral("SE: se_boom")
            && near(res.audioTracks[2][0].leadInSec, 12.0) // 720 / 60 = 12.0s
            && near(res.audioTracks[2][1].leadInSec, 3.0)  // 960/60 - 780/60 = 3.0s gap
            && res.resolvedFiles == 4 && res.unresolvedFiles == 0;
        std::fprintf(stderr, "G8 clip-extractor-se-bgm ok=%d vTracks=%d aTracks=%d resolved=%d\n",
                     int(ok), int(res.videoTracks.size()), int(res.audioTracks.size()), res.resolvedFiles);
        tally.gate(8, ok);
    }

    // -----------------------------------------------------------------------
    // G9: Full-Timeline PremiereXmlExporter::exportTimeline -> xmeml::readXmeml
    //     bidirectional roundtrip (V+A, gaps, links, speed, opacity, volume,
    //     transitions, markers)
    // -----------------------------------------------------------------------
    {
        Timeline srcTl;
        QVector<QVector<ClipInfo>> vTracks(1), aTracks(1);
        const int grp = srcTl.allocateLinkGroup();
        ClipInfo vc;
        vc.filePath = mediaA;
        vc.displayName = QStringLiteral("Main Shot");
        vc.inPoint = 1.0;
        vc.outPoint = 5.0;
        vc.duration = 10.0;
        vc.leadInSec = 1.5;
        vc.speed = 2.0;
        vc.opacity = 0.8;
        vc.linkGroup = grp;
        vc.trailOut.type = TransitionType::DipToBlack;
        vc.trailOut.duration = 1.0;
        vTracks[0].append(vc);

        ClipInfo ac;
        ac.filePath = mediaA;
        ac.displayName = QStringLiteral("Main Audio");
        ac.inPoint = 1.0;
        ac.outPoint = 5.0;
        ac.duration = 10.0;
        ac.leadInSec = 1.5;
        ac.speed = 2.0;
        ac.volume = 0.6;
        ac.linkGroup = grp;
        aTracks[0].append(ac);

        srcTl.createSequence(QStringLiteral("Full RT"), vTracks, aTracks);
        const int mid = srcTl.addMarker(2000000LL, QStringLiteral("Chapter 1"), QColor(0, 200, 100));
        Marker m; m.id = mid; m.timelineUs = 2000000LL; m.label = QStringLiteral("Chapter 1");
        m.note = QStringLiteral("Roundtrip note"); m.durationUs = 1000000LL; m.color = QColor(0, 200, 100);
        srcTl.updateMarker(mid, m);

        const QString outPath = dir.filePath(QStringLiteral("full_timeline_rt.xml"));
        PremiereVideoInfo vinfo{1920, 1080, 30.0};
        const bool exported = PremiereXmlExporter::exportTimeline(srcTl, vinfo, outPath, QStringLiteral("Full RT"));
        auto res = xmeml::readXmeml(outPath);
        Timeline dstTl;
        const bool applied = xmeml::applyImport(dstTl, res);
        const bool ok = exported && res.error.isEmpty() && applied
            && res.videoTracks.size() == 1 && res.videoTracks[0].size() == 1
            && res.audioTracks.size() == 1 && res.audioTracks[0].size() == 1
            && near(res.videoTracks[0][0].leadInSec, 1.5, 0.05)
            && near(res.videoTracks[0][0].speed, 2.0, 0.01)
            && near(res.videoTracks[0][0].opacity, 0.8, 0.01)
            && res.videoTracks[0][0].trailOut.type == TransitionType::DipToBlack
            && near(res.audioTracks[0][0].volume, 0.6, 0.01)
            && res.videoTracks[0][0].linkGroup > 0
            && res.videoTracks[0][0].linkGroup == res.audioTracks[0][0].linkGroup
            && dstTl.markers().size() == 1
            && dstTl.markers()[0].label == QStringLiteral("Chapter 1")
            && dstTl.markers()[0].note == QStringLiteral("Roundtrip note");
        std::fprintf(stderr, "G9 full-timeline-roundtrip ok=%d exported=%d applied=%d err=%s\n",
                     int(ok), int(exported), int(applied), res.error.toUtf8().constData());
        tally.gate(9, ok);
    }

    {
        // The inner edges use -1 and should resolve to the adjacent cuts at frames 30 and 60.
        auto result = xmeml::parseXml(QStringLiteral(R"(
<xmeml><sequence><name>Two cuts</name><rate><timebase>30</timebase><ntsc>FALSE</ntsc></rate>
<media><video><track>
<clipitem><name>A</name><start>0</start><end>-1</end><in>0</in><out>30</out></clipitem>
<transitionitem><start>26</start><end>34</end><alignment>center</alignment><effect><name>Cross Dissolve</name></effect></transitionitem>
<clipitem><name>B</name><start>-1</start><end>-1</end><in>0</in><out>30</out></clipitem>
<transitionitem><start>56</start><end>64</end><alignment>center</alignment><effect><name>Dip to Black</name></effect></transitionitem>
<clipitem><name>C</name><start>-1</start><end>90</end><in>0</in><out>30</out></clipitem>
</track></video></media></sequence></xmeml>)"), dir.path());
        const bool adjacencyOk = result.error.isEmpty() && result.videoTracks.size() == 1
            && result.videoTracks.first().size() == 3
            && near(result.videoTracks.first()[2].leadInSec, 0.0)
            && result.videoTracks.first()[1].trailOut.type == TransitionType::DipToBlack;
        // FCP7 includes the source handles in the in/out values around a centered transition.
        auto withHandles = xmeml::parseXml(QStringLiteral(R"(
<xmeml><sequence><name>Transition handles</name><rate><timebase>30</timebase><ntsc>FALSE</ntsc></rate>
<media><video><track>
<clipitem><name>A</name><start>0</start><end>-1</end><in>20</in><out>55</out></clipitem>
<transitionitem><start>25</start><end>35</end><alignment>center</alignment><effect><name>Cross Dissolve</name></effect></transitionitem>
<clipitem><name>B</name><start>-1</start><end>60</end><in>15</in><out>50</out></clipitem>
</track></video></media></sequence></xmeml>)"), dir.path());
        const bool handlesOk = withHandles.error.isEmpty() && withHandles.videoTracks.size() == 1
            && withHandles.videoTracks.first().size() == 2
            && near(withHandles.videoTracks.first()[0].effectiveDuration(), 1.0)
            && near(withHandles.videoTracks.first()[0].outPoint, 50.0 / 30.0)
            && withHandles.videoTracks.first()[0].duration >= 55.0 / 30.0
            && near(withHandles.videoTracks.first()[1].effectiveDuration(), 1.0)
            && near(withHandles.videoTracks.first()[1].leadInSec, 0.0);
        std::fprintf(stderr, "G10 adjacent cuts=%d source handles=%d tracks=%d/%d\n",
                     int(adjacencyOk), int(handlesOk), int(result.videoTracks.size()),
                     int(withHandles.videoTracks.size()));
        tally.gate(10, adjacencyOk && handlesOk);
    }

    {
        Timeline source;
        QVector<QVector<ClipInfo>> video(1), audio(1);
        ClipInfo clip;
        clip.filePath = mediaA;
        clip.duration = clip.outPoint = 2.0;
        clip.leadIn.type = TransitionType::FadeIn;
        clip.leadIn.duration = 0.5;
        video[0].append(clip);
        clip.displayName = QStringLiteral("Second fade");
        clip.leadIn.duration = 0.4;
        video[0].append(clip);
        source.createSequence(QStringLiteral("Fade In"), video, audio);
        auto result = xmeml::parseXml(PremiereXmlExporter::buildTimelineXml(
            source, PremiereVideoInfo{1920, 1080, 30.0}, QStringLiteral("Fade In")), dir.path());
        const bool ok = result.error.isEmpty() && result.videoTracks.size() == 1
            && result.videoTracks.first().size() == 2
            && result.videoTracks.first()[0].leadIn.type == TransitionType::FadeIn
            && near(result.videoTracks.first()[0].leadIn.duration, 0.5)
            && near(result.videoTracks.first()[0].effectiveDuration(), 2.0)
            && result.videoTracks.first()[0].trailOut.type == TransitionType::None
            && result.videoTracks.first()[1].leadIn.type == TransitionType::FadeIn
            && near(result.videoTracks.first()[1].leadIn.duration, 0.4)
            && near(result.videoTracks.first()[1].leadInSec, 0.0);
        std::fprintf(stderr, "G11 fade-in roundtrip ok=%d\n", int(ok));
        tally.gate(11, ok);
    }

    {
        auto result = xmeml::parseXml(QStringLiteral(R"(
<xmeml><sequence><name>24 fps</name><rate><timebase>24</timebase><ntsc>FALSE</ntsc></rate>
<media><video><format><samplecharacteristics><width>1280</width><height>720</height></samplecharacteristics></format>
<track><clipitem><name>Clip</name><start>0</start><end>24</end><in>0</in><out>24</out></clipitem></track>
</video></media></sequence></xmeml>)"), dir.path());
        Timeline target;
        const bool applied = xmeml::applyImport(target, result);
        int width = 0, height = 0;
        double fps = 0.0;
        target.activeSequenceEffectiveSettings(width, height, fps);
        const bool explicitOk = applied && width == 1280 && height == 720 && near(fps, 24.0)
            && near(target.projectFrameRate(), 30.0);

        Timeline inherited;
        inherited.setProjectOutputConfig(3840, 2160, true, 60.0);
        auto incomplete = xmeml::parseXml(QStringLiteral(R"(
<xmeml><sequence><name>Width only</name><media><video>
<format><samplecharacteristics><width>1280</width></samplecharacteristics></format>
</video></media></sequence></xmeml>)"), dir.path());
        const bool inheritedOk = xmeml::applyImport(inherited, incomplete)
            && hasSettings(inherited, 3840, 2160, 60.0);
        std::fprintf(stderr, "G12 explicit=%d inherited=%d actual=%dx%d@%.3f\n",
                     int(explicitOk), int(inheritedOk), width, height, fps);
        tally.gate(12, explicitOk && inheritedOk);
    }


    {
        QDir(dir.path()).mkpath(QStringLiteral("media"));
        const QString path = touchFile(QStringLiteral("media/localhost_clip.mp4"));
        QUrl url = QUrl::fromLocalFile(path);
        url.setHost(QStringLiteral("localhost"));
        auto result = xmeml::parseXml(QStringLiteral(R"(
<xmeml><sequence><name>Local URL</name><media><video><track>
<clipitem><name>On Disk</name><start>0</start><end>30</end><in>0</in><out>30</out>
<file id="media"><pathurl>%1</pathurl></file></clipitem>
</track></video></media></sequence></xmeml>)").arg(url.toString()), dir.path());
        const bool ok = result.error.isEmpty() && result.resolvedFiles == 1 && result.unresolvedFiles == 0;
        std::fprintf(stderr, "G13 localhost media URL ok=%d existing=%d resolved=%d unresolved=%d\n",
                     int(ok), int(QFileInfo::exists(path)), result.resolvedFiles, result.unresolvedFiles);
        tally.gate(13, ok);
    }

    {
        auto result = xmeml::parseXml(QStringLiteral(R"(
<xmeml><sequence id="parent"><name>Parent</name><media><video><track>
<clipitem id="nest"><name>Nested</name><start>0</start><end>30</end><in>0</in><out>30</out>
<sequence id="child"><name>Child</name><media><video><track>
<clipitem id="leaf"><name>Forward reference</name><start>0</start><end>30</end><in>0</in><out>30</out>
<sequence id="grand"/></clipitem>
</track></video></media></sequence></clipitem>
<clipitem><name>Inline definition</name><start>30</start><end>60</end><in>0</in><out>30</out>
<sequence id="grand"><name>Imported grandchild</name><media><video><track>
<clipitem><name>Media</name><start>0</start><end>30</end><in>0</in><out>30</out>
<file id="media"><pathurl>%1</pathurl></file></clipitem>
</track></video></media></sequence></clipitem>
</track></video></media></sequence></xmeml>)").arg(QUrl::fromLocalFile(mediaA).toString()), dir.path());
        Timeline target;
        TimelineSequence existing;
        existing.id = QStringLiteral("grand");
        existing.name = QStringLiteral("Existing sequence");
        const bool seeded = target.addSequence(existing);
        const bool applied = xmeml::applyImport(target, result);
        QString parentChildId;
        if (applied && !result.videoTracks.first().isEmpty())
            parentChildId = result.videoTracks.first().first().sequenceRefId;
        TimelineSequence child;
        TimelineSequence importedGrandchild;
        QString originalName;
        for (const auto &sequence : target.sequences()) {
            if (sequence.id == parentChildId)
                child = sequence;
            if (sequence.name == QStringLiteral("Imported grandchild"))
                importedGrandchild = sequence;
            if (sequence.id == existing.id)
                originalName = sequence.name;
        }
        const bool ok = seeded && applied && result.sequences.size() == 2
            && child.name == QStringLiteral("Child") && !importedGrandchild.id.isEmpty()
            && importedGrandchild.id != existing.id && originalName == existing.name
            && !child.videoTracks.isEmpty() && !child.videoTracks.first().isEmpty()
            && child.videoTracks.first().first().sequenceRefId == importedGrandchild.id;
        std::fprintf(stderr, "G14 inline nested sequence ok=%d children=%lld warnings=%lld\n",
                     int(ok), static_cast<long long>(result.sequences.size()),
                     static_cast<long long>(result.warnings.size()));
        tally.gate(14, ok);
    }


    const auto testAudioMeters = [&]() {
        QOpenGLContext context;
        QOffscreenSurface surface;
        surface.create();
        if (!context.create() || !surface.isValid() || !context.makeCurrent(&surface)) {
            tally.skip(15, "Audio Meters requires a platform with OpenGL support");
            return;
        }
        context.doneCurrent();

        MainWindow window;
        auto *dock = window.findChild<QDockWidget *>(QStringLiteral("AudioMetersDock"));
        auto *timeline = window.findChild<Timeline *>(QStringLiteral("mainTimeline"));
        if (!dock || !timeline) {
            tally.gate(15, false, "Audio Meters dock or timeline unavailable");
            return;
        }
        dock->setFloating(true);
        dock->resize(320, 440);
        dock->show();
        QApplication::processEvents();

        // Locate the painted red 0 dB label, then compare it to both actual
        // meter geometries. This also works with the pre-fix QLabel scale.
        auto aligned = [&](bool expectScrollbar, const QString &screenshot) {
            QWidget *content = dock->widget();
            if (!content)
                return false;
            auto *master = content->findChild<QFrame *>(QStringLiteral("masterStripCard"));
            auto *track = content->findChild<QFrame *>(QStringLiteral("meterStripCard"));
            auto *masterMeter = master ? master->findChild<AudioMeterWidget *>() : nullptr;
            auto *trackMeter = track ? track->findChild<AudioMeterWidget *>() : nullptr;
            auto *scroll = content->findChild<QScrollArea *>();
            if (!masterMeter || !trackMeter || !scroll
                || scroll->horizontalScrollBar()->isVisible() != expectScrollbar)
                return false;
            masterMeter->setLevels(1.0f, 1.0f, 0.0f, 0.0f);
            const QPixmap snapshot = dock->grab();
            if (!screenshot.isEmpty())
                snapshot.save(screenshot);
            const QImage image = snapshot.toImage();
            const qreal dpr = snapshot.devicePixelRatio();
            const int trackX = qRound(track->mapTo(dock, QPoint()).x() * dpr);
            const int contentY = qRound(content->mapTo(dock, QPoint()).y() * dpr);
            int top = image.height();
            int bottom = -1;
            for (int y = contentY; y < image.height(); ++y) {
                for (int x = 0; x < trackX; ++x) {
                    const QColor pixel = image.pixelColor(x, y);
                    if (pixel.red() > 150 && pixel.red() - pixel.green() > 35
                        && pixel.red() - pixel.blue() > 30) {
                        top = qMin(top, y);
                        bottom = qMax(bottom, y);
                    }
                }
            }
            const auto zeroY = [&](const AudioMeterWidget *meter) {
                return meter->mapTo(dock, QPoint()).y()
                    + 1.0 + (meter->height() - 2.0) * 3.0 / 63.0;
            };
            const qreal labelY = (top + bottom) / (2.0 * dpr);
            const qreal masterY = zeroY(masterMeter);
            const qreal trackY = zeroY(trackMeter);
            std::fprintf(stderr, "G15 scrollbar=%d labelY=%.1f masterY=%.1f trackY=%.1f\n",
                         int(expectScrollbar), labelY, masterY, trackY);
            const int masterTop = masterMeter->mapTo(dock, QPoint()).y();
            const int trackTop = trackMeter->mapTo(dock, QPoint()).y();
            const bool sameRange = qAbs(masterTop - trackTop) <= 1
                && qAbs(masterTop + masterMeter->height() - trackTop - trackMeter->height()) <= 1;
            return bottom >= 0 && sameRange
                && qAbs(labelY - masterY) <= 4.0 && qAbs(labelY - trackY) <= 4.0;
        };
        const QString screenshot = qEnvironmentVariable("VEDITOR_XMEML_METER_SCREENSHOT");
        const bool normal = aligned(false, screenshot);
        while (timeline->audioTrackCount() < 19)
            timeline->addAudioTrack(false);
        const bool added = QMetaObject::invokeMethod(&window, "addAudioTrack", Qt::DirectConnection);
        QApplication::processEvents();
        const bool scrolled = added && aligned(true, QString());
        dock->hide();
        tally.gate(15, normal && scrolled);
    };
    testAudioMeters();

    // G16: Store entries consume their actual payload size, including after earlier entries.
    {
        const QMap<QString, QByteArray> files = {
            {QStringLiteral("first"), QByteArray(4, 'a')},
            {QStringLiteral("second"), QByteArray(6, 'b')}
        };
        const QByteArray validZip = archive::writeZipStore(files);
        QMap<QString, QByteArray> extracted;
        QString error;
        const bool exactLimit = archive::readZipEntries(validZip, &extracted, &error, 10)
            && extracted == files;

        QByteArray malformedZip = validZip;
        const auto centralDirectory = qFromLittleEndian<quint32>(validZip.constData() + validZip.size() - 6);
        const auto secondEntry = centralDirectory + 46 + files.firstKey().size();
        qToLittleEndian<quint32>(0, malformedZip.data() + secondEntry + 24);
        const bool overLimit = !archive::readZipEntries(malformedZip, &extracted, &error, 9)
            && error.contains(QStringLiteral("上限")) && !extracted.contains(QStringLiteral("second"));
        const bool invalidSize = !archive::readZipEntries(malformedZip, &extracted, &error, 10)
            && error.contains(QStringLiteral("サイズが不正"));

        qToLittleEndian<quint32>(7, malformedZip.data() + secondEntry + 20);
        qToLittleEndian<quint32>(7, malformedZip.data() + secondEntry + 24);
        const bool outsideData = !archive::readZipEntries(malformedZip, &extracted, &error, 11)
            && error.contains(QStringLiteral("データが範囲外"));
        tally.gate(16, exactLimit && overLimit && invalidSize && outsideData,
                   "ZIP Store size and remaining limit");
    }

    // G17: Exercise both recursive FCP7 paths and all three Premiere wrappers.
    {
        const auto nested = [](const QString &open, const QString &close, const QString &contents, int count) {
            return open.repeated(count) + contents + close.repeated(count);
        };
        const auto depthError = [](const xmeml::ImportResult &result) {
            return result.error.contains(QStringLiteral("入れ子が深すぎます"))
                && result.title.isEmpty() && result.sequences.isEmpty();
        };
        const auto xmemlDepth = [&](const QString &open, const QString &close, int depth) {
            return xmeml::parseXml(QStringLiteral("<xmeml>%1</xmeml>")
                .arg(nested(open, close, QStringLiteral("<sequence><name>Inner</name></sequence>"), depth)));
        };
        const QString bin = QStringLiteral("<bin><children>");
        const QString binEnd = QStringLiteral("</children></bin>");
        const QString inlineSequence = QStringLiteral("<sequence><media><video><track><clipitem>");
        const QString inlineEnd = QStringLiteral("</clipitem></track></video></media></sequence>");
        bool ok = xmemlDepth(bin, binEnd, 2).error.isEmpty()
            && xmemlDepth(inlineSequence, inlineEnd, 2).error.isEmpty()
            && depthError(xmemlDepth(bin, binEnd, 140))
            && depthError(xmemlDepth(inlineSequence, inlineEnd, 140));

        const auto prprojDepth = [&](const QString &object, const QString &wrapper, int count) {
            return nativenle::parsePrprojXml(QStringLiteral(
                "<PremiereData><Sequence ObjectID=\"1\"/><%1 ObjectID=\"2\">%2</%1></PremiereData>")
                .arg(object, nested(QStringLiteral("<%1>").arg(wrapper),
                                    QStringLiteral("</%1>").arg(wrapper), QString(), count)));
        };
        for (const auto &entry : {qMakePair(QStringLiteral("VideoClipTrackItem"), QStringLiteral("TrackItem")),
                                  qMakePair(QStringLiteral("VideoClipTrack"), QStringLiteral("Track")),
                                  qMakePair(QStringLiteral("VideoTrackGroup"), QStringLiteral("TrackGroup"))}) {
            const bool shallow = prprojDepth(entry.first, entry.second, 2).error.isEmpty();
            const bool deep = depthError(prprojDepth(entry.first, entry.second, 140));
            ok = ok && shallow && deep;
        }
        tally.gate(17, ok, "FCP7 and Premiere recursive XML depth limits");
    }

    // G18: A complete track followed by a truncated document must fail the entire DRP.
    {
        const QString timelineEntry = QStringLiteral("SeqContainer/timeline1.xml");
        const QByteArray track = "<Sequence><Name>Resolve Edit</Name>"
            "<BtVideoTrack><Clip><Name>Shot</Name><Start>0</Start><Duration>30</Duration>"
            "</Clip></BtVideoTrack>";
        const QMap<QString, QByteArray> valid = {{timelineEntry, track + "</Sequence>"}};
        bool ok = nativenle::parseDrpArchive(archive::writeZipStore(valid)).error.isEmpty();
        for (const auto &entry : {qMakePair(timelineEntry, track),
                                  qMakePair(QStringLiteral("project.xml"), QByteArray("<Project><Name>Demo</Name>")),
                                  qMakePair(QStringLiteral("MediaPool/pool.xml"), QByteArray("<MediaPool><MediaPoolItem/>")),
                                  qMakePair(QStringLiteral("embedded.xml"), QByteArray("<xmeml><sequence/>"))}) {
            auto broken = valid;
            broken.insert(entry.first, entry.second);
            const auto result = nativenle::parseDrpArchive(archive::writeZipStore(broken));
            ok = ok && result.error.contains(QStringLiteral("XML 構文エラー"))
                && result.error.contains(entry.first) && result.title.isEmpty()
                && result.sequences.isEmpty();
        }
        tally.gate(18, ok, "DRP rejects malformed native and embedded XML");
    }

    // G19: Both reference types reach the same track. The synthesized sequence gets one copy.
    {
        const QString tracks = QStringLiteral(R"(
<Media ObjectID="10" ObjectUID="media"><FilePath>%1</FilePath></Media>
<VideoClipTrackItem ObjectID="20" ObjectUID="item">
  <Start>0</Start><End>254016000000</End><Media ObjectURef="media"/>
</VideoClipTrackItem>
<VideoClipTrack ObjectID="30" ObjectUID="abc"><TrackItems><TrackItem ObjectURef="item"/></TrackItems></VideoClipTrack>
)").arg(mediaA.toHtmlEscaped());
        const QString sequence = QStringLiteral(R"(
<VideoTrackGroup ObjectID="40" ObjectUID="group"><Tracks><Track %1/></Tracks></VideoTrackGroup>
<Sequence ObjectID="50"><TrackGroups><TrackGroup ObjectURef="group"/></TrackGroups></Sequence>
)");
        const auto resolvesTrack = [&](const QString &contents) {
            const auto result = nativenle::parsePrprojXml(
                QStringLiteral("<PremiereData>") + tracks + contents + QStringLiteral("</PremiereData>"), dir.path());
            return result.error.isEmpty() && result.videoTracks.size() == 1
                && result.videoTracks.first().size() == 1
                && result.videoTracks.first().first().filePath == mediaA;
        };
        tally.gate(19, resolvesTrack(sequence.arg(QStringLiteral("ObjectRef=\"30\"")))
                        && resolvesTrack(sequence.arg(QStringLiteral("ObjectURef=\"abc\"")))
                        && resolvesTrack(QString()), "Premiere ObjectRef and ObjectURef aliases");
    }

    // G20: Match ID-less stereo channels by inline path.
    {
        const QString lane = QStringLiteral(R"(
<track><clipitem><start>0</start><end>30</end><in>0</in><out>30</out>
<file><pathurl>%1</pathurl></file><sourcetrack><trackindex>%2</trackindex></sourcetrack>
</clipitem></track>
)");
        const auto withAudio = [&](const QString &rightMedia) {
            return xmeml::parseXml(QStringLiteral("<xmeml><sequence><name>Audio</name><media><audio>%1%2"
                "</audio></media></sequence></xmeml>")
                .arg(lane.arg(mediaA.toHtmlEscaped(), QStringLiteral("1")),
                     lane.arg(rightMedia.toHtmlEscaped(), QStringLiteral("2"))), dir.path());
        };
        const auto distinct = withAudio(mediaB);
        const auto stereo = withAudio(mediaA);
        tally.gate(20, distinct.error.isEmpty() && distinct.audioTracks.size() == 2
                        && distinct.audioTracks[0].size() == 1 && distinct.audioTracks[1].size() == 1
                        && distinct.audioTracks[0][0].filePath == mediaA
                        && distinct.audioTracks[1][0].filePath == mediaB
                        && stereo.error.isEmpty() && stereo.audioTracks.size() == 1
                        && stereo.audioTracks.first().size() == 1, "ID-less split audio source identity");
    }

    // G21: Undo/Redo treats imported sequences and markers as a single operation.
    {
        auto result = xmeml::parseXml(QStringLiteral(R"(
<xmeml><sequence><name>Imported</name>
<marker><name>Imported marker</name><comment>Span note</comment><in>30</in><out>60</out></marker>
</sequence><sequence id="extra"><name>Extra</name></sequence></xmeml>
)"));
        Timeline timeline;
        const auto before = timeline.sequences();
        const QString beforeId = timeline.activeSequenceId();
        const int originalId = timeline.addMarker(0, QStringLiteral("Original marker"));
        const bool applied = xmeml::applyImport(timeline, result);
        const bool imported = timeline.markers().size() == 2 && timeline.canUndo();
        const Marker marker = timeline.markers().value(1);
        const QString importedId = timeline.activeSequenceId();
        const int importedCount = timeline.sequences().size();
        timeline.undo();
        const bool undone = timeline.activeSequenceId() == beforeId
            && timeline.sequences().size() == before.size()
            && timeline.markers().size() == 1 && timeline.markers().first().id == originalId;
        const int laterId = timeline.addMarker(3000000, QStringLiteral("Later marker"));
        timeline.redo();
        const Marker redone = timeline.markerById(marker.id);
        tally.gate(21, applied && imported && undone && laterId > marker.id
                        && timeline.activeSequenceId() == importedId
                        && timeline.sequences().size() == importedCount
                        && timeline.markers().size() == 3 && redone.label == QStringLiteral("Imported marker")
                        && redone.note == QStringLiteral("Span note") && redone.durationUs == 1000000,
                   "Import markers follow the sequence undo point");
    }

    // G22: An export that cannot finish leaves the original XML byte-for-byte intact.
    {
        const QString path = dir.filePath(QStringLiteral("atomic-export.xml"));
        const QByteArray previous = "<xmeml><!-- previous export --></xmeml>";
        QFile file(path);
        const bool wrote = file.open(QIODevice::WriteOnly) && file.write(previous) == previous.size();
        file.close();
        Timeline timeline;
        const auto exportXml = [&]() { return PremiereXmlExporter::exportTimeline(timeline, {}, path); };
        bool rejected = false;
#ifdef Q_OS_WIN
        // Allow direct writes to the old destination while blocking its replacement.
        const QString nativePath = QDir::toNativeSeparators(path);
        const HANDLE lock = CreateFileW(reinterpret_cast<LPCWSTR>(nativePath.utf16()),
            GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
            FILE_ATTRIBUTE_NORMAL, nullptr);
        if (lock != INVALID_HANDLE_VALUE) {
            rejected = !exportXml();
            CloseHandle(lock);
        }
#else
        // A small file-size limit forces a short write without filling the filesystem.
        struct rlimit originalLimit {};
        if (getrlimit(RLIMIT_FSIZE, &originalLimit) == 0) {
            struct rlimit limited = originalLimit;
            limited.rlim_cur = qMin<rlim_t>(originalLimit.rlim_cur, 64);
            const auto previousHandler = std::signal(SIGXFSZ, SIG_IGN);
            if (previousHandler != SIG_ERR) {
                if (setrlimit(RLIMIT_FSIZE, &limited) == 0) {
                    rejected = !exportXml();
                    rejected = (setrlimit(RLIMIT_FSIZE, &originalLimit) == 0) && rejected;
                }
                std::signal(SIGXFSZ, previousHandler);
            }
        }
#endif
        const bool preserved = file.open(QIODevice::ReadOnly) && file.readAll() == previous;
        file.close();
        tally.gate(22, wrote && rejected && preserved && exportXml(), "Failed export preserves existing XML");
    }

    return tally.finish("xmeml-import");
}
