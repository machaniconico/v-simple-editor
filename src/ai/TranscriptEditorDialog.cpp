#include "TranscriptEditorDialog.h"

#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFile>
#include <QFileDialog>
#include <QHBoxLayout>
#include <QLabel>
#include <QListWidget>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QVBoxLayout>

TranscriptEditorDialog::TranscriptEditorDialog(QWidget *parent)
    : QDialog(parent)
{
    setWindowTitle(QStringLiteral("文字起こしテキスト編集 (フィラー除去・自動カット)"));
    setObjectName(QStringLiteral("TranscriptEditorDialog"));
    resize(680, 480);

    auto *root = new QVBoxLayout(this);

    auto *topBar = new QHBoxLayout();
    auto *loadBtn = new QPushButton(QStringLiteral("SRT 読込..."), this);
    loadBtn->setObjectName(QStringLiteral("transcript_load_srt_btn"));
    auto *fillerBtn = new QPushButton(QStringLiteral("フィラー自動削除 (えー/あの/um)"), this);
    fillerBtn->setObjectName(QStringLiteral("transcript_remove_fillers_btn"));
    auto *exportBtn = new QPushButton(QStringLiteral("編集後 SRT 書き出し..."), this);
    exportBtn->setObjectName(QStringLiteral("transcript_export_srt_btn"));

    topBar->addWidget(loadBtn);
    topBar->addWidget(fillerBtn);
    topBar->addWidget(exportBtn);
    topBar->addStretch();
    topBar->addWidget(new QLabel(QStringLiteral("無音カット閾値(秒):"), this));
    m_minPauseSpin = new QDoubleSpinBox(this);
    m_minPauseSpin->setObjectName(QStringLiteral("transcript_min_pause_spin"));
    m_minPauseSpin->setRange(0.0, 10.0);
    m_minPauseSpin->setSingleStep(0.25);
    m_minPauseSpin->setValue(0.0);
    topBar->addWidget(m_minPauseSpin);
    root->addLayout(topBar);

    m_wordList = new QListWidget(this);
    m_wordList->setObjectName(QStringLiteral("transcript_word_list"));
    root->addWidget(m_wordList, 2);

    root->addWidget(new QLabel(QStringLiteral("編集後テキストプレビュー:"), this));
    m_previewEdit = new QPlainTextEdit(this);
    m_previewEdit->setObjectName(QStringLiteral("transcript_preview_edit"));
    m_previewEdit->setReadOnly(true);
    m_previewEdit->setMaximumHeight(96);
    root->addWidget(m_previewEdit, 1);

    m_summaryLabel = new QLabel(QStringLiteral("単語: 0 | 削除: 0 | カット区間: 0"), this);
    m_summaryLabel->setObjectName(QStringLiteral("transcript_summary_label"));
    root->addWidget(m_summaryLabel);

    auto *bottomRow = new QHBoxLayout();
    auto *applyBtn = new QPushButton(QStringLiteral("カット区間をタイムラインへ通知"), this);
    applyBtn->setObjectName(QStringLiteral("transcript_apply_cuts_btn"));
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
    bottomRow->addWidget(applyBtn);
    bottomRow->addStretch();
    bottomRow->addWidget(buttons);
    root->addLayout(bottomRow);

    connect(loadBtn, &QPushButton::clicked, this, &TranscriptEditorDialog::onLoadSrt);
    connect(fillerBtn, &QPushButton::clicked, this, &TranscriptEditorDialog::onRemoveFillers);
    connect(exportBtn, &QPushButton::clicked, this, &TranscriptEditorDialog::onExportSrt);
    connect(applyBtn, &QPushButton::clicked, this, &TranscriptEditorDialog::onApplyCuts);
    connect(m_minPauseSpin, QOverload<double>::of(&QDoubleSpinBox::valueChanged),
            this, [this](double) { refreshCutPreview(); });
    connect(m_wordList, &QListWidget::itemChanged, this, &TranscriptEditorDialog::onWordItemChanged);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
}

void TranscriptEditorDialog::setDocument(const transcript::TranscriptDocument &doc)
{
    m_doc = doc;
    rebuildWordList();
    refreshCutPreview();
}

int TranscriptEditorDialog::removeFillerWords()
{
    const int n = m_doc.markFillerWordsDeleted();
    rebuildWordList();
    refreshCutPreview();
    return n;
}

QVector<transcript::CutInterval> TranscriptEditorDialog::refreshCutPreview()
{
    const double minPause = m_minPauseSpin ? m_minPauseSpin->value() : 0.0;
    m_lastCuts = m_doc.computeCutIntervals(minPause);
    updateSummaryUi();
    return m_lastCuts;
}

bool TranscriptEditorDialog::importSrtFile(const QString &path, QString *errorOut)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) {
        if (errorOut) *errorOut = f.errorString();
        return false;
    }
    setDocument(transcript::TranscriptDocument::importSrt(QString::fromUtf8(f.readAll())));
    return true;
}

bool TranscriptEditorDialog::exportSrtFile(const QString &path, QString *errorOut) const
{
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text)) {
        if (errorOut) *errorOut = f.errorString();
        return false;
    }
    f.write(m_doc.exportSrt().toUtf8());
    return true;
}

void TranscriptEditorDialog::onLoadSrt()
{
    const QString path = QFileDialog::getOpenFileName(this, QStringLiteral("SRT 字幕読込"), QString(), QStringLiteral("SRT (*.srt);;All (*)"));
    if (path.isEmpty()) return;
    QString err;
    if (!importSrtFile(path, &err))
        QMessageBox::warning(this, QStringLiteral("読込失敗"), err);
}

void TranscriptEditorDialog::onExportSrt()
{
    const QString path = QFileDialog::getSaveFileName(this, QStringLiteral("編集後 SRT 書き出し"), QStringLiteral("edited.srt"), QStringLiteral("SRT (*.srt)"));
    if (path.isEmpty()) return;
    QString err;
    if (!exportSrtFile(path, &err))
        QMessageBox::warning(this, QStringLiteral("書き出し失敗"), err);
}

void TranscriptEditorDialog::onRemoveFillers()
{
    removeFillerWords();
}

void TranscriptEditorDialog::onWordItemChanged()
{
    if (m_updating || !m_wordList)
        return;
    const int n = qMin(m_wordList->count(), m_doc.words.size());
    for (int i = 0; i < n; ++i)
        m_doc.words[i].deleted = (m_wordList->item(i)->checkState() == Qt::Unchecked);
    refreshCutPreview();
}

void TranscriptEditorDialog::onApplyCuts()
{
    refreshCutPreview();
    emit cutsReady(m_lastCuts);
}

void TranscriptEditorDialog::rebuildWordList()
{
    if (!m_wordList)
        return;
    m_updating = true;
    m_wordList->clear();
    for (const auto &w : m_doc.words) {
        auto *item = new QListWidgetItem(
            QStringLiteral("[%1s - %2s] %3")
                .arg(w.startSec, 0, 'f', 2)
                .arg(w.endSec, 0, 'f', 2)
                .arg(w.text),
            m_wordList);
        item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
        item->setCheckState(w.deleted ? Qt::Unchecked : Qt::Checked);
    }
    m_updating = false;
}

void TranscriptEditorDialog::updateSummaryUi()
{
    int delCount = 0;
    for (const auto &w : m_doc.words)
        if (w.deleted) ++delCount;
    if (m_previewEdit)
        m_previewEdit->setPlainText(m_doc.editedTranscriptText());
    if (m_summaryLabel) {
        m_summaryLabel->setText(
            QStringLiteral("単語: %1 | 削除: %2 | カット区間: %3")
                .arg(m_doc.words.size())
                .arg(delCount)
                .arg(m_lastCuts.size()));
    }
}
