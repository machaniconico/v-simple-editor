#pragma once

#include "ProjectHealthAuditor.h"

#include <QDialog>

class QLabel;
class QPushButton;
class QTableWidget;

class ProjectHealthDialog : public QDialog
{
    Q_OBJECT

public:
    explicit ProjectHealthDialog(QWidget *parent = nullptr);

    void setReport(const health::HealthReport &report);
    health::HealthReport report() const { return m_report; }

    // Runs a fresh audit against the supplied project state and updates the UI.
    void runAudit(const Timeline *timeline,
                  const surround::SurroundProjectState &surroundState,
                  const extplugin::ExternalPluginProjectState &externalPlugins,
                  const QWidget *mainWindow = nullptr);

    bool exportReportJson(const QString &filePath, QString *errorOut = nullptr) const;

private slots:
    void onExportJsonClicked();

private:
    void refreshUi();

    health::HealthReport m_report;
    QLabel *m_summaryLabel = nullptr;
    QTableWidget *m_table = nullptr;
    QPushButton *m_exportBtn = nullptr;
    QPushButton *m_closeBtn = nullptr;
};
