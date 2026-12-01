#pragma once

#include "MotionTemplateLibrary.h"

#include <QDialog>

class QLabel;
class QLineEdit;
class QListWidget;
class QSlider;

class MotionTemplateBrowserDialog : public QDialog
{
    Q_OBJECT

public:
    explicit MotionTemplateBrowserDialog(QWidget *parent = nullptr);

    void selectTemplate(const QString &templateId);
    mogrtpack::MotionTemplateParams currentParams() const;
    QImage currentPreviewImage() const { return m_lastPreview; }
    bool exportPreviewPng(const QString &pngPath) const;

signals:
    void templateApplied(const mogrtpack::MotionTemplateParams &params);

private slots:
    void onTemplateRowChanged(int row);
    void onParamsEdited();
    void onExportPng();

private:
    void refreshPreview();

    QListWidget *m_list = nullptr;
    QLabel *m_previewLabel = nullptr;
    QLineEdit *m_titleEdit = nullptr;
    QLineEdit *m_subtitleEdit = nullptr;
    QSlider *m_timeSlider = nullptr;
    QColor m_accentColor = QColor(59, 130, 246);
    QImage m_lastPreview;
};
