#include "ProjectHealthDialog.h"

#include <QColor>
#include <QFile>
#include <QFileDialog>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonDocument>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QVBoxLayout>

ProjectHealthDialog::ProjectHealthDialog(QWidget *parent)
    : QDialog(parent)
{
    setObjectName(QStringLiteral("projectHealthDialog"));
    setWindowTitle(QStringLiteral("書き出し前プロジェクトヘルスチェック"));
    resize(720, 440);

    auto *root = new QVBoxLayout(this);

    m_summaryLabel = new QLabel(QStringLiteral("書き出し準備完了 (エラー 0 / 警告 0 / 情報 0)"), this);
    m_summaryLabel->setObjectName(QStringLiteral("health_summary_label"));
    root->addWidget(m_summaryLabel);

    m_table = new QTableWidget(0, 4, this);
    m_table->setObjectName(QStringLiteral("health_issues_table"));
    m_table->setHorizontalHeaderLabels({
        QStringLiteral("重要度"), QStringLiteral("コード"),
        QStringLiteral("場所"), QStringLiteral("詳細")
    });
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_table->setAlternatingRowColors(true);
    m_table->verticalHeader()->setVisible(false);
    m_table->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    m_table->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    m_table->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    m_table->horizontalHeader()->setSectionResizeMode(3, QHeaderView::Stretch);
    root->addWidget(m_table, 1);

    auto *btnRow = new QHBoxLayout();
    m_exportBtn = new QPushButton(QStringLiteral("JSON レポート保存..."), this);
    m_exportBtn->setObjectName(QStringLiteral("health_export_json_btn"));
    m_closeBtn = new QPushButton(QStringLiteral("閉じる"), this);
    m_closeBtn->setObjectName(QStringLiteral("health_close_btn"));
    btnRow->addWidget(m_exportBtn);
    btnRow->addStretch();
    btnRow->addWidget(m_closeBtn);
    root->addLayout(btnRow);

    connect(m_exportBtn, &QPushButton::clicked, this, &ProjectHealthDialog::onExportJsonClicked);
    connect(m_closeBtn, &QPushButton::clicked, this, &QDialog::accept);
}

void ProjectHealthDialog::setReport(const health::HealthReport &report)
{
    m_report = report;
    refreshUi();
}

void ProjectHealthDialog::runAudit(const Timeline *timeline,
                                   const surround::SurroundProjectState &surroundState,
                                   const extplugin::ExternalPluginProjectState &externalPlugins,
                                   const QWidget *mainWindow)
{
    setReport(health::auditProjectHealth(timeline, surroundState, externalPlugins, mainWindow));
}

bool ProjectHealthDialog::exportReportJson(const QString &filePath, QString *errorOut) const
{
    if (filePath.isEmpty()) {
        if (errorOut) *errorOut = QStringLiteral("出力パスが空です");
        return false;
    }
    QFile f(filePath);
    if (!f.open(QIODevice::WriteOnly)) {
        if (errorOut) *errorOut = QStringLiteral("ファイルを開けませんでした: %1").arg(filePath);
        return false;
    }
    const QByteArray bytes = QJsonDocument(m_report.toJson()).toJson(QJsonDocument::Indented);
    if (f.write(bytes) != bytes.size()) {
        if (errorOut) *errorOut = QStringLiteral("書き込みに失敗しました");
        return false;
    }
    return true;
}

void ProjectHealthDialog::onExportJsonClicked()
{
    const QString path = QFileDialog::getSaveFileName(
        this, QStringLiteral("ヘルスチェックレポートを保存"),
        QStringLiteral("project_health_report.json"),
        QStringLiteral("JSON Files (*.json)"));
    if (path.isEmpty())
        return;
    QString err;
    if (!exportReportJson(path, &err))
        QMessageBox::warning(this, QStringLiteral("保存エラー"), err);
}

void ProjectHealthDialog::refreshUi()
{
    if (m_summaryLabel) {
        const QString status = m_report.isExportReady()
            ? QStringLiteral("書き出し準備完了")
            : QStringLiteral("要修正 (書き出し不可)");
        m_summaryLabel->setText(
            QStringLiteral("%1 | 映像クリップ: %2 / 音声クリップ: %3 | エラー: %4 / 警告: %5 / 情報: %6")
                .arg(status)
                .arg(m_report.videoClipCount)
                .arg(m_report.audioClipCount)
                .arg(m_report.errorCount)
                .arg(m_report.warningCount)
                .arg(m_report.infoCount));
    }

    if (!m_table)
        return;
    m_table->setRowCount(m_report.issues.size());
    for (int i = 0; i < m_report.issues.size(); ++i) {
        const auto &iss = m_report.issues[i];
        QString sevText = QStringLiteral("INFO");
        QColor bg(235, 245, 255);
        if (iss.severity == health::Severity::Error) {
            sevText = QStringLiteral("ERROR");
            bg = QColor(255, 224, 224);
        } else if (iss.severity == health::Severity::Warning) {
            sevText = QStringLiteral("WARN");
            bg = QColor(255, 246, 214);
        }
        auto *sevItem = new QTableWidgetItem(sevText);
        sevItem->setBackground(bg);
        m_table->setItem(i, 0, sevItem);
        m_table->setItem(i, 1, new QTableWidgetItem(iss.code));
        m_table->setItem(i, 2, new QTableWidgetItem(iss.location));
        m_table->setItem(i, 3, new QTableWidgetItem(iss.message));
    }
}
