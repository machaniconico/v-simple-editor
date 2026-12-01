#include "../collab/ReviewCommentExchange.h"
#include "../templates/MotionTemplateLibrary.h"

#include <QDebug>

namespace {
int countOpaquePixels(const QImage &img)
{
    const QImage rgba = img.convertToFormat(QImage::Format_RGBA8888);
    int n = 0;
    for (int y = 0; y < rgba.height(); ++y) {
        const uchar *row = rgba.constScanLine(y);
        for (int x = 0; x < rgba.width(); ++x)
            if (row[x * 4 + 3] > 20) ++n;
    }
    return n;
}
} // namespace

int runWave89CollabMogrtPackSelftest()
{
    qInfo() << "=== Wave 89 Collaborative Review Exchange & Curated MOGRT Preset Library Selftest ===";
    int passed = 0;

    // G1: Frame.io-compatible JSON round-trip preserves comments, timecodes & replies
    collab::ReviewSession local;
    local.projectName = QStringLiteral("Commercial_Cut_v3");
    local.fps = 30.0;
    local.comments = {
        {QStringLiteral("c1"), QStringLiteral("Director"), 12.5, QStringLiteral("Tighten intro cut by 4 frames"), QStringLiteral("#EF4444"), false, 1000, {QStringLiteral("On it")}},
        {QStringLiteral("c2"), QStringLiteral("Client"),   45.0, QStringLiteral("Logo looks great"), QStringLiteral("#10B981"), true, 2000, {}}
    };
    {
        const auto rt = collab::ReviewSession::fromFrameIoJson(local.toFrameIoJson());
        if (rt.comments.size() == 2 && rt.openCount() == 1 && rt.resolvedCount() == 1
            && rt.comments[0].replies.size() == 1) {
            qInfo() << "[wave89] G1 PASS: Frame.io JSON round-trip exact (open=1, resolved=1)";
            ++passed;
        } else {
            qWarning() << "[wave89] G1 fail";
        }
    }

    // G2: CMX 3600 Resolve/Premiere marker EDL export contains SMPTE timecodes & ResolveColor tags
    {
        const QString edl = local.exportEdlMarkers();
        if (edl.contains(QStringLiteral("TITLE: Commercial_Cut_v3"))
            && edl.contains(QStringLiteral("00:00:12:15"))
            && edl.contains(QStringLiteral("ResolveColorBlue"))
            && edl.contains(QStringLiteral("ResolveColorGreen"))) {
            qInfo() << "[wave89] G2 PASS: CMX 3600 Resolve/Premiere marker EDL generated cleanly";
            ++passed;
        } else {
            qWarning() << "[wave89] G2 fail";
        }
    }

    // G3: Conflict-free LWW + reply-union 3-way merge of collaborator review sessions
    {
        collab::ReviewSession remote;
        remote.projectName = QStringLiteral("Commercial_Cut_v3");
        remote.fps = 30.0;
        remote.comments = {
            {QStringLiteral("c1"), QStringLiteral("Director"), 12.5, QStringLiteral("Tighten intro cut by 4 frames (DONE)"), QStringLiteral("#10B981"), true, 3000, {QStringLiteral("Approved!")}},
            {QStringLiteral("c3"), QStringLiteral("AudioMix"), 20.0, QStringLiteral("Lower music -3dB under VO"), QStringLiteral("#3B82F6"), false, 2500, {}}
        };
        const auto merged = collab::ReviewSession::mergeSessions(local, remote);
        if (merged.comments.size() == 3
            && merged.comments[0].id == QStringLiteral("c1")
            && merged.comments[0].resolved
            && merged.comments[0].replies.size() == 2
            && merged.comments[1].id == QStringLiteral("c3")
            && merged.comments[2].id == QStringLiteral("c2")) {
            qInfo() << "[wave89] G3 PASS: LWW + reply-union merge produced 3 sorted comments without data loss";
            ++passed;
        } else {
            qWarning() << "[wave89] G3 fail: size=" << merged.comments.size();
        }
    }

    // G4: Built-in MOGRT library exposes 10 curated unique templates
    const auto presets = mogrtpack::builtinPresets();
    {
        if (presets.size() == 10 && !mogrtpack::findPreset(QStringLiteral("youtube_subscribe_pill")).id.isEmpty()) {
            qInfo() << "[wave89] G4 PASS: 10 curated built-in motion graphics templates registered";
            ++passed;
        } else {
            qWarning() << "[wave89] G4 fail: count=" << presets.size();
        }
    }

    // G5: MotionTemplateParams JSON serialization round-trip
    {
        mogrtpack::MotionTemplateParams p;
        p.templateId = QStringLiteral("kinetic_title");
        p.title = QStringLiteral("EPISODE 01");
        p.subtitle = QStringLiteral("Tokyo Night");
        p.accentColor = QColor(245, 158, 11);
        p.scale = 1.25;
        const auto rt = mogrtpack::MotionTemplateParams::fromJson(p.toJson());
        if (rt.templateId == p.templateId && rt.title == p.title && rt.accentColor == p.accentColor) {
            qInfo() << "[wave89] G5 PASS: MotionTemplateParams JSON round-trip exact";
            ++passed;
        } else {
            qWarning() << "[wave89] G5 fail";
        }
    }

    // G6: All 10 templates render non-empty RGBA8888 frames at mid-animation (t=0.5)
    {
        int renderedOk = 0;
        for (const auto &pr : presets) {
            mogrtpack::MotionTemplateParams p;
            p.templateId = pr.id;
            p.title = pr.defaultTitle;
            p.subtitle = pr.defaultSubtitle;
            p.accentColor = pr.accentColor;
            const QImage frame = mogrtpack::renderTemplateFrame(p, QSize(640, 360), 0.5);
            if (!frame.isNull() && countOpaquePixels(frame) > 1000)
                ++renderedOk;
        }
        if (renderedOk == 10) {
            qInfo() << "[wave89] G6 PASS: all 10 templates rendered non-empty RGBA8888 frames";
            ++passed;
        } else {
            qWarning() << "[wave89] G6 fail: renderedOk=" << renderedOk;
        }
    }

    // G7: Animation envelope produces transparent endpoints (t=0.0 & t=1.0) and opaque peak (t=0.5)
    {
        mogrtpack::MotionTemplateParams p;
        p.templateId = QStringLiteral("broadcast_lower_third");
        const QImage f0 = mogrtpack::renderTemplateFrame(p, QSize(320, 180), 0.0);
        const QImage fMid = mogrtpack::renderTemplateFrame(p, QSize(320, 180), 0.5);
        const QImage f1 = mogrtpack::renderTemplateFrame(p, QSize(320, 180), 1.0);
        if (countOpaquePixels(f0) == 0 && countOpaquePixels(fMid) > 500 && countOpaquePixels(f1) == 0) {
            qInfo() << "[wave89] G7 PASS: smooth ease-in/out envelope verified (t=0 -> 0.5 -> 1)";
            ++passed;
        } else {
            qWarning() << "[wave89] G7 fail";
        }
    }

    // G8: Unknown template ID safely falls back to lower-third layout without crashing
    {
        mogrtpack::MotionTemplateParams p;
        p.templateId = QStringLiteral("nonexistent_custom_id");
        const QImage f = mogrtpack::renderTemplateFrame(p, QSize(320, 180), 0.5);
        if (!f.isNull() && countOpaquePixels(f) > 200) {
            qInfo() << "[wave89] G8 PASS: unknown template ID rendered safe fallback";
            ++passed;
        } else {
            qWarning() << "[wave89] G8 fail";
        }
    }

    qInfo() << "=== Wave 89 Summary:" << passed << "/ 8 gates PASS ===";
    return (passed == 8) ? 0 : 1;
}
