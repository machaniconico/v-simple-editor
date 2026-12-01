#include "ReviewCommentDialog.h"

#include <QDateTime>
#include <QDialogButtonBox>
#include <QFile>
#include <QFileDialog>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonDocument>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QTableWidget>
#include <QVBoxLayout>
#include <algorithm>

ReviewCommentDialog::ReviewCommentDialog(QWidget *parent)
    : QDialog(parent)
{
    setWindowTitle(QStringLiteral("協業レビューコメント (Frame.io JSON / Resolve EDL)"));
    setObjectName(QStringLiteral("ReviewCommentDialog"));
    resize(720, 440);

    auto *root = new QVBoxLayout(this);

    auto *topRow = new QHBoxLayout();
    auto *importBtn = new QPushButton(QStringLiteral("JSON 読込・マージ..."), this);
    importBtn->setObjectName(QStringLiteral("review_import_json_btn"));
    auto *exportJsonBtn = new QPushButton(QStringLiteral("Frame.io JSON 書き出し..."), this);
    exportJsonBtn->setObjectName(QStringLiteral("review_export_json_btn"));
    auto *exportEdlBtn = new QPushButton(QStringLiteral("Resolve EDL 書き出し..."), this);
    exportEdlBtn->setObjectName(QStringLiteral("review_export_edl_btn"));
    auto *resolveBtn = new QPushButton(QStringLiteral("解決済みを切替"), this);
    resolveBtn->setObjectName(QStringLiteral("review_toggle_resolved_btn"));

    topRow->addWidget(importBtn);
    topRow->addWidget(exportJsonBtn);
    topRow->addWidget(exportEdlBtn);
    topRow->addWidget(resolveBtn);
    topRow->addStretch();
    root->addLayout(topRow);

    m_table = new QTableWidget(0, 5, this);
    m_table->setObjectName(QStringLiteral("review_comment_table"));
    m_table->setHorizontalHeaderLabels({
        QStringLiteral("状態"), QStringLiteral("時刻(秒)"), QStringLiteral("投稿者"),
        QStringLiteral("コメント"), QStringLiteral("返信数")
    });
    m_table->horizontalHeader()->setStretchLastSection(true);
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    root->addWidget(m_table, 1);

    m_summaryLabel = new QLabel(QStringLiteral("総コメント: 0 | 未解決: 0 | 解決済み: 0"), this);
    m_summaryLabel->setObjectName(QStringLiteral("review_summary_label"));
    root->addWidget(m_summaryLabel);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
    root->addWidget(buttons);

    connect(importBtn, &QPushButton::clicked, this, &ReviewCommentDialog::onImportJson);
    connect(exportJsonBtn, &QPushButton::clicked, this, &ReviewCommentDialog::onExportJson);
    connect(exportEdlBtn, &QPushButton::clicked, this, &ReviewCommentDialog::onExportEdl);
    connect(resolveBtn, &QPushButton::clicked, this, &ReviewCommentDialog::onToggleResolved);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
}

void ReviewCommentDialog::setSession(const collab::ReviewSession &session)
{
    m_session = session;
    rebuildTable();
}

bool ReviewCommentDialog::importFrameIoJsonFile(const QString &path, bool mergeWithExisting, QString *errorOut)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        if (errorOut) *errorOut = f.errorString();
        return false;
    }
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll());
    if (!doc.isObject()) {
        if (errorOut) *errorOut = QStringLiteral("Invalid JSON review file");
        return false;
    }
    const auto incoming = collab::ReviewSession::fromFrameIoJson(doc.object());
    m_session = mergeWithExisting
        ? collab::ReviewSession::mergeSessions(m_session, incoming)
        : incoming;
    rebuildTable();
    return true;
}

bool ReviewCommentDialog::exportFrameIoJsonFile(const QString &path, QString *errorOut) const
{
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (errorOut) *errorOut = f.errorString();
        return false;
    }
    f.write(QJsonDocument(m_session.toFrameIoJson()).toJson(QJsonDocument::Indented));
    return true;
}

bool ReviewCommentDialog::exportEdlFile(const QString &path, QString *errorOut) const
{
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text)) {
        if (errorOut) *errorOut = f.errorString();
        return false;
    }
    f.write(m_session.exportEdlMarkers().toUtf8());
    return true;
}

void ReviewCommentDialog::toggleResolvedAt(int row)
{
    if (row < 0 || row >= m_session.comments.size())
        return;
    auto &c = m_session.comments[row];
    c.resolved = !c.resolved;
    c.updatedAtMs = std::max<qint64>(c.updatedAtMs + 1, QDateTime::currentMSecsSinceEpoch());
    rebuildTable();
}

void ReviewCommentDialog::onImportJson()
{
    const QString path = QFileDialog::getOpenFileName(this, QStringLiteral("レビュー JSON 読込"), QString(), QStringLiteral("JSON (*.json)"));
    if (path.isEmpty()) return;
    QString err;
    if (!importFrameIoJsonFile(path, true, &err))
        QMessageBox::warning(this, QStringLiteral("読込失敗"), err);
}

void ReviewCommentDialog::onExportJson()
{
    const QString path = QFileDialog::getSaveFileName(this, QStringLiteral("Frame.io JSON 書き出し"), QStringLiteral("review_comments.json"), QStringLiteral("JSON (*.json)"));
    if (path.isEmpty()) return;
    QString err;
    if (!exportFrameIoJsonFile(path, &err))
        QMessageBox::warning(this, QStringLiteral("書き出し失敗"), err);
}

void ReviewCommentDialog::onExportEdl()
{
    const QString path = QFileDialog::getSaveFileName(this, QStringLiteral("Resolve EDL 書き出し"), QStringLiteral("review_markers.edl"), QStringLiteral("EDL (*.edl)"));
    if (path.isEmpty()) return;
    QString err;
    if (!exportEdlFile(path, &err))
        QMessageBox::warning(this, QStringLiteral("書き出し失敗"), err);
}

void ReviewCommentDialog::onToggleResolved()
{
    if (m_table && m_table->currentRow() >= 0)
        toggleResolvedAt(m_table->currentRow());
}

void ReviewCommentDialog::rebuildTable()
{
    if (!m_table)
        return;
    m_table->setRowCount(m_session.comments.size());
    for (int i = 0; i < m_session.comments.size(); ++i) {
        const auto &c = m_session.comments[i];
        m_table->setItem(i, 0, new QTableWidgetItem(c.resolved ? QStringLiteral("RESOLVED") : QStringLiteral("OPEN")));
        m_table->setItem(i, 1, new QTableWidgetItem(QString::number(c.timeSec, 'f', 2)));
        m_table->setItem(i, 2, new QTableWidgetItem(c.author));
        m_table->setItem(i, 3, new QTableWidgetItem(c.text));
        m_table->setItem(i, 4, new QTableWidgetItem(QString::number(c.replies.size())));
    }
    if (m_summaryLabel) {
        m_summaryLabel->setText(
            QStringLiteral("総コメント: %1 | 未解決: %2 | 解決済み: %3")
                .arg(m_session.comments.size())
                .arg(m_session.openCount())
                .arg(m_session.resolvedCount()));
    }
}
