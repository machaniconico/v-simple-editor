#pragma once

#include "TranscriptTextEditor.h"

#include <QDialog>

class QDoubleSpinBox;
class QLabel;
class QListWidget;
class QPlainTextEdit;

class TranscriptEditorDialog : public QDialog
{
    Q_OBJECT

public:
    explicit TranscriptEditorDialog(QWidget *parent = nullptr);

    void setDocument(const transcript::TranscriptDocument &doc);
    transcript::TranscriptDocument document() const { return m_doc; }

    // Programmatic actions (also connected to UI buttons)
    int removeFillerWords();
    QVector<transcript::CutInterval> refreshCutPreview();
    bool importSrtFile(const QString &path, QString *errorOut = nullptr);
    bool exportSrtFile(const QString &path, QString *errorOut = nullptr) const;

signals:
    void cutsReady(const QVector<transcript::CutInterval> &cuts);

private slots:
    void onLoadSrt();
    void onExportSrt();
    void onRemoveFillers();
    void onWordItemChanged();
    void onApplyCuts();

private:
    void rebuildWordList();
    void updateSummaryUi();

    transcript::TranscriptDocument m_doc;
    bool m_updating = false;
    QListWidget *m_wordList = nullptr;
    QDoubleSpinBox *m_minPauseSpin = nullptr;
    QPlainTextEdit *m_previewEdit = nullptr;
    QLabel *m_summaryLabel = nullptr;
    QVector<transcript::CutInterval> m_lastCuts;
};
