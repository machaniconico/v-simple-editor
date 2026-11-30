#include "../ProjectHealthDialog.h"

#include <QDebug>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QPushButton>
#include <QTableWidget>
#include <QTemporaryDir>

int runWave76ProjectHealthDialogSelftest()
{
    qInfo() << "=== Wave 76 ProjectHealthDialog GUI & JSON Report Export Selftest ===";
    QTemporaryDir tmpDir;
    if (!tmpDir.isValid()) {
        qWarning() << "[wave76] Failed to create QTemporaryDir";
        return 1;
    }

    int passed = 0;

    // G1: All Wave 76 dialog controls present
    {
        ProjectHealthDialog dlg;
        auto *summary = dlg.findChild<QLabel *>(QStringLiteral("health_summary_label"));
        auto *table = dlg.findChild<QTableWidget *>(QStringLiteral("health_issues_table"));
        auto *expBtn = dlg.findChild<QPushButton *>(QStringLiteral("health_export_json_btn"));
        auto *clsBtn = dlg.findChild<QPushButton *>(QStringLiteral("health_close_btn"));
        if (summary && table && expBtn && clsBtn) {
            qInfo() << "[wave76] G1 PASS: ProjectHealthDialog controls present";
            ++passed;
        } else {
            qWarning() << "[wave76] G1 fail: missing controls";
        }
    }

    // G2: Clean timeline runAudit shows export-ready status & 0 rows
    {
        Timeline tl;
        tl.addVideoTrack();
        ClipInfo c;
        c.filePath = QStringLiteral("solid://ok");
        c.duration = 5.0; c.inPoint = 0.0; c.outPoint = 5.0;
        tl.videoTracks()[0]->setClips({c});

        ProjectHealthDialog dlg;
        dlg.runAudit(&tl, {}, {}, nullptr);
        auto *summary = dlg.findChild<QLabel *>(QStringLiteral("health_summary_label"));
        auto *table = dlg.findChild<QTableWidget *>(QStringLiteral("health_issues_table"));
        if (dlg.report().isExportReady() && table->rowCount() == 0
            && summary->text().contains(QStringLiteral("書き出し準備完了"))) {
            qInfo() << "[wave76] G2 PASS: clean timeline renders export-ready banner & 0 rows";
            ++passed;
        } else {
            qWarning() << "[wave76] G2 fail:" << summary->text();
        }
    }

    // G3: Mixed Error + Warning + Info issues populate table rows with severity labels
    {
        Timeline tl;
        tl.addVideoTrack();
        ClipInfo bad;
        bad.filePath = tmpDir.path() + QStringLiteral("/offline.mp4");
        bad.duration = 4.0; bad.inPoint = 0.0; bad.outPoint = 4.0;
        bad.lutFilePath = tmpDir.path() + QStringLiteral("/missing.cube");
        bad.lutIntensity = 1.0;
        tl.videoTracks()[0]->setClips({bad});

        ProjectHealthDialog dlg;
        dlg.runAudit(&tl, {}, {}, nullptr);
        auto *summary = dlg.findChild<QLabel *>(QStringLiteral("health_summary_label"));
        auto *table = dlg.findChild<QTableWidget *>(QStringLiteral("health_issues_table"));
        if (!dlg.report().isExportReady() && table->rowCount() == 2
            && summary->text().contains(QStringLiteral("要修正"))
            && table->item(0, 0)->text() == QStringLiteral("ERROR")
            && table->item(1, 0)->text() == QStringLiteral("WARN")) {
            qInfo() << "[wave76] G3 PASS: ERROR/WARN issues populate table & non-ready summary";
            ++passed;
        } else {
            qWarning() << "[wave76] G3 fail: rows=" << table->rowCount() << summary->text();
        }
    }

    // G4: JSON report file export round-trip
    {
        health::HealthReport rep;
        rep.videoClipCount = 4;
        rep.audioClipCount = 2;
        rep.warningCount = 1;
        rep.issues.append({health::Severity::Warning, QStringLiteral("MISSING_LUT"),
                           QStringLiteral("V1[0]"), QStringLiteral("Missing LUT")});

        ProjectHealthDialog dlg;
        dlg.setReport(rep);
        const QString jsonPath = tmpDir.path() + QStringLiteral("/health_report.json");
        QString err;
        if (dlg.exportReportJson(jsonPath, &err)) {
            QFile f(jsonPath);
            if (f.open(QIODevice::ReadOnly)) {
                const QJsonDocument doc = QJsonDocument::fromJson(f.readAll());
                const QJsonObject obj = doc.object();
                if (doc.isObject() && obj.value(QStringLiteral("videoClipCount")).toInt() == 4
                    && obj.value(QStringLiteral("warningCount")).toInt() == 1) {
                    qInfo() << "[wave76] G4 PASS: JSON health report file export valid";
                    ++passed;
                }
            }
        } else {
            qWarning() << "[wave76] G4 fail:" << err;
        }
    }

    // G5: Empty export path rejected cleanly
    {
        ProjectHealthDialog dlg;
        QString err;
        if (!dlg.exportReportJson(QString(), &err) && !err.isEmpty()) {
            qInfo() << "[wave76] G5 PASS: empty export path cleanly rejected";
            ++passed;
        } else {
            qWarning() << "[wave76] G5 fail";
        }
    }

    // G6: Re-running audit clears stale rows cleanly
    {
        ProjectHealthDialog dlg;
        health::HealthReport dirty;
        dirty.errorCount = 1;
        dirty.issues.append({health::Severity::Error, QStringLiteral("OFFLINE_MEDIA"),
                             QStringLiteral("V1[0]"), QStringLiteral("Missing")});
        dlg.setReport(dirty);
        dlg.runAudit(nullptr, {}, {}, nullptr);
        auto *table = dlg.findChild<QTableWidget *>(QStringLiteral("health_issues_table"));
        if (table->rowCount() == 0 && dlg.report().isExportReady()) {
            qInfo() << "[wave76] G6 PASS: re-audit clears stale rows cleanly";
            ++passed;
        } else {
            qWarning() << "[wave76] G6 fail: rows=" << table->rowCount();
        }
    }

    // G7: INFO severity row renders "INFO" label
    {
        health::HealthReport rep;
        rep.infoCount = 1;
        rep.issues.append({health::Severity::Info, QStringLiteral("DNG_RAW_DEFAULT"),
                           QStringLiteral("V1[0]"), QStringLiteral("Consider As-Shot WB")});
        ProjectHealthDialog dlg;
        dlg.setReport(rep);
        auto *table = dlg.findChild<QTableWidget *>(QStringLiteral("health_issues_table"));
        if (table->rowCount() == 1 && table->item(0, 0)->text() == QStringLiteral("INFO")) {
            qInfo() << "[wave76] G7 PASS: INFO advisory renders cleanly";
            ++passed;
        } else {
            qWarning() << "[wave76] G7 fail";
        }
    }

    // G8: Surround hot LFE + unresolved plugin combined UI audit
    {
        surround::SurroundProjectState sp;
        sp.includeLfeInDownmix = true;
        surround::SurroundPanParams hot; hot.lfeSend = 0.95;
        sp.setTrackParams(0, hot);

        extplugin::ExternalPluginProjectState ext;
        ext.ofxClipChains.insert(QStringLiteral("c1"), {{QStringLiteral("NoSuchOFX"), {}, true}});

        ProjectHealthDialog dlg;
        dlg.runAudit(nullptr, sp, ext, nullptr);
        auto *table = dlg.findChild<QTableWidget *>(QStringLiteral("health_issues_table"));
        if (table->rowCount() == 2 && dlg.report().warningCount == 2) {
            qInfo() << "[wave76] G8 PASS: combined Surround + ExternalPlugin audit renders 2 warnings";
            ++passed;
        } else {
            qWarning() << "[wave76] G8 fail: rows=" << table->rowCount();
        }
    }

    qInfo() << "=== Wave 76 Summary:" << passed << "/ 8 gates PASS ===";
    return (passed == 8) ? 0 : 1;
}
