#include "../MainWindow.h"
#include "../ShortcutManager.h"
#include "../ai/TranscriptEditorDialog.h"
#include "../collab/ReviewCommentDialog.h"
#include "../templates/MotionTemplateBrowserDialog.h"

#include <QAction>
#include <QDebug>
#include <QFileInfo>
#include <QLabel>
#include <QListWidget>
#include <QTableWidget>
#include <QTemporaryDir>

int runWave91ProGuiPanelsSelftest()
{
    qInfo() << "=== Wave 91 Pro GUI Panels (Transcript, MOGRT Browser & Review Comments) Selftest ===";
    QTemporaryDir tmpDir;
    if (!tmpDir.isValid()) {
        qWarning() << "[wave91] Failed to create QTemporaryDir";
        return 1;
    }

    int passed = 0;

    // G1: TranscriptEditorDialog filler removal & live cut interval calculation
    {
        TranscriptEditorDialog dlg;
        transcript::TranscriptDocument doc;
        doc.words = {
            {QStringLiteral("今日は"),   0.0, 0.5, 1.0, false},
            {QStringLiteral("えーと"),   0.5, 0.9, 0.9, false},
            {QStringLiteral("編集します"), 0.9, 1.6, 1.0, false}
        };
        dlg.setDocument(doc);
        const int removed = dlg.removeFillerWords();
        const auto cuts = dlg.refreshCutPreview();
        auto *summary = dlg.findChild<QLabel *>(QStringLiteral("transcript_summary_label"));
        if (removed == 1 && cuts.size() == 1
            && dlg.document().editedTranscriptText() == QStringLiteral("今日は 編集します")
            && summary && summary->text().contains(QStringLiteral("カット区間: 1"))) {
            qInfo() << "[wave91] G1 PASS: TranscriptEditorDialog removed filler & computed 1 cut";
            ++passed;
        } else {
            qWarning() << "[wave91] G1 fail: removed=" << removed << "cuts=" << cuts.size();
        }
    }

    // G2: TranscriptEditorDialog SRT export -> re-import file round-trip
    {
        TranscriptEditorDialog dlg;
        transcript::TranscriptDocument doc;
        doc.words = {
            {QStringLiteral("Alpha"), 0.0, 0.5, 1.0, false},
            {QStringLiteral("Beta"),  0.5, 1.0, 1.0, false}
        };
        dlg.setDocument(doc);
        const QString srtPath = tmpDir.path() + QStringLiteral("/wave91_edit.srt");
        TranscriptEditorDialog dlg2;
        if (dlg.exportSrtFile(srtPath) && dlg2.importSrtFile(srtPath)
            && dlg2.document().editedTranscriptText() == QStringLiteral("Alpha Beta")) {
            qInfo() << "[wave91] G2 PASS: TranscriptEditorDialog SRT file round-trip exact";
            ++passed;
        } else {
            qWarning() << "[wave91] G2 fail";
        }
    }

    // G3: MotionTemplateBrowserDialog loads 10 presets & switches selection cleanly
    {
        MotionTemplateBrowserDialog dlg;
        auto *list = dlg.findChild<QListWidget *>(QStringLiteral("mogrt_preset_list"));
        dlg.selectTemplate(QStringLiteral("youtube_subscribe_pill"));
        const auto params = dlg.currentParams();
        if (list && list->count() == 10
            && params.templateId == QStringLiteral("youtube_subscribe_pill")
            && !dlg.currentPreviewImage().isNull()) {
            qInfo() << "[wave91] G3 PASS: MotionTemplateBrowserDialog loaded 10 presets & rendered preview";
            ++passed;
        } else {
            qWarning() << "[wave91] G3 fail: id=" << params.templateId;
        }
    }

    // G4: MotionTemplateBrowserDialog PNG export writes valid non-empty image
    {
        MotionTemplateBrowserDialog dlg;
        dlg.selectTemplate(QStringLiteral("kinetic_title"));
        const QString pngPath = tmpDir.path() + QStringLiteral("/wave91_mogrt.png");
        if (dlg.exportPreviewPng(pngPath) && QFileInfo(pngPath).size() > 1024) {
            qInfo() << "[wave91] G4 PASS: MotionTemplateBrowserDialog exported PNG (" << QFileInfo(pngPath).size() << "bytes)";
            ++passed;
        } else {
            qWarning() << "[wave91] G4 fail";
        }
    }

    // G5: ReviewCommentDialog renders table, toggles resolved state & updates summary
    {
        ReviewCommentDialog dlg;
        collab::ReviewSession s;
        s.projectName = QStringLiteral("Wave91_Cut");
        s.fps = 30.0;
        s.comments = {
            {QStringLiteral("r1"), QStringLiteral("Alice"), 5.0, QStringLiteral("Fix color"), QStringLiteral("#EF4444"), false, 1000, {}},
            {QStringLiteral("r2"), QStringLiteral("Bob"),   9.0, QStringLiteral("Trim audio"), QStringLiteral("#3B82F6"), false, 1100, {}}
        };
        dlg.setSession(s);
        dlg.toggleResolvedAt(0);
        auto *tbl = dlg.findChild<QTableWidget *>(QStringLiteral("review_comment_table"));
        auto *lbl = dlg.findChild<QLabel *>(QStringLiteral("review_summary_label"));
        if (tbl && tbl->rowCount() == 2 && dlg.session().resolvedCount() == 1
            && lbl && lbl->text().contains(QStringLiteral("解決済み: 1"))) {
            qInfo() << "[wave91] G5 PASS: ReviewCommentDialog table & resolved toggle verified";
            ++passed;
        } else {
            qWarning() << "[wave91] G5 fail";
        }
    }

    // G6: ReviewCommentDialog JSON merge + Resolve EDL file export
    {
        ReviewCommentDialog dlg;
        collab::ReviewSession s1;
        s1.projectName = QStringLiteral("Wave91_Cut");
        s1.comments = {{QStringLiteral("r1"), QStringLiteral("Alice"), 2.0, QStringLiteral("Note A"), QStringLiteral("#3B82F6"), false, 1000, {}}};
        dlg.setSession(s1);
        const QString jsonPath = tmpDir.path() + QStringLiteral("/wave91_remote.json");
        const QString edlPath  = tmpDir.path() + QStringLiteral("/wave91_markers.edl");
        ReviewCommentDialog remoteDlg;
        collab::ReviewSession s2;
        s2.projectName = QStringLiteral("Wave91_Cut");
        s2.comments = {{QStringLiteral("r2"), QStringLiteral("Bob"), 8.0, QStringLiteral("Note B"), QStringLiteral("#10B981"), true, 2000, {}}};
        remoteDlg.setSession(s2);
        if (remoteDlg.exportFrameIoJsonFile(jsonPath)
            && dlg.importFrameIoJsonFile(jsonPath, /*mergeWithExisting=*/true)
            && dlg.session().comments.size() == 2
            && dlg.exportEdlFile(edlPath)
            && QFileInfo(edlPath).size() > 50) {
            qInfo() << "[wave91] G6 PASS: ReviewCommentDialog 3-way JSON merge + EDL file export";
            ++passed;
        } else {
            qWarning() << "[wave91] G6 fail";
        }
    }

    // G7: MainWindow Tools menu wires all 3 new actions
    MainWindow win;
    auto *actTr = win.findChild<QAction *>(QStringLiteral("action_transcript_editor"));
    auto *actMg = win.findChild<QAction *>(QStringLiteral("action_motion_template_browser"));
    auto *actRv = win.findChild<QAction *>(QStringLiteral("action_review_comments"));
    if (actTr && actMg && actRv) {
        qInfo() << "[wave91] G7 PASS: MainWindow exposes transcript, MOGRT browser & review actions";
        ++passed;
    } else {
        qWarning() << "[wave91] G7 fail: missing MainWindow action(s)";
    }

    // G8: MainWindow live shortcut audit still reports 0 conflicts
    {
        const auto conflicts = shortcut::ShortcutManager::auditWidgetActions(&win);
        if (conflicts.isEmpty()) {
            qInfo() << "[wave91] G8 PASS: MainWindow live shortcut conflicts = 0";
            ++passed;
        } else {
            qWarning() << "[wave91] G8 fail: conflicts=" << conflicts.size();
        }
    }

    qInfo() << "=== Wave 91 Summary:" << passed << "/ 8 gates PASS ===";
    return (passed == 8) ? 0 : 1;
}
