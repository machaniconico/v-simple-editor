#include "MotionTemplateBrowserDialog.h"

#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPixmap>
#include <QPushButton>
#include <QSlider>
#include <QVBoxLayout>

MotionTemplateBrowserDialog::MotionTemplateBrowserDialog(QWidget *parent)
    : QDialog(parent)
{
    setWindowTitle(QStringLiteral("モーショングラフィックス (MOGRT) テンプレートブラウザ"));
    setObjectName(QStringLiteral("MotionTemplateBrowserDialog"));
    resize(760, 480);

    auto *root = new QVBoxLayout(this);
    auto *body = new QHBoxLayout();

    m_list = new QListWidget(this);
    m_list->setObjectName(QStringLiteral("mogrt_preset_list"));
    m_list->setMinimumWidth(230);
    for (const auto &pr : mogrtpack::builtinPresets()) {
        auto *item = new QListWidgetItem(
            QStringLiteral("[%1] %2").arg(pr.category, pr.displayName), m_list);
        item->setData(Qt::UserRole, pr.id);
    }
    body->addWidget(m_list, 1);

    auto *rightCol = new QVBoxLayout();
    m_previewLabel = new QLabel(this);
    m_previewLabel->setObjectName(QStringLiteral("mogrt_preview_label"));
    m_previewLabel->setMinimumSize(440, 248);
    m_previewLabel->setAlignment(Qt::AlignCenter);
    m_previewLabel->setStyleSheet(QStringLiteral("background:#151820; border:1px solid #333;"));
    rightCol->addWidget(m_previewLabel, 1);

    auto *form = new QFormLayout();
    m_titleEdit = new QLineEdit(this);
    m_titleEdit->setObjectName(QStringLiteral("mogrt_title_edit"));
    m_subtitleEdit = new QLineEdit(this);
    m_subtitleEdit->setObjectName(QStringLiteral("mogrt_subtitle_edit"));
    m_timeSlider = new QSlider(Qt::Horizontal, this);
    m_timeSlider->setObjectName(QStringLiteral("mogrt_time_slider"));
    m_timeSlider->setRange(0, 100);
    m_timeSlider->setValue(50);

    form->addRow(QStringLiteral("タイトル:"), m_titleEdit);
    form->addRow(QStringLiteral("サブタイトル:"), m_subtitleEdit);
    form->addRow(QStringLiteral("アニメーション位置:"), m_timeSlider);
    rightCol->addLayout(form);

    body->addLayout(rightCol, 2);
    root->addLayout(body);

    auto *bottomRow = new QHBoxLayout();
    auto *exportPngBtn = new QPushButton(QStringLiteral("プレビュー PNG 書き出し..."), this);
    exportPngBtn->setObjectName(QStringLiteral("mogrt_export_png_btn"));
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    bottomRow->addWidget(exportPngBtn);
    bottomRow->addStretch();
    bottomRow->addWidget(buttons);
    root->addLayout(bottomRow);

    connect(m_list, &QListWidget::currentRowChanged, this, &MotionTemplateBrowserDialog::onTemplateRowChanged);
    connect(m_titleEdit, &QLineEdit::textChanged, this, &MotionTemplateBrowserDialog::onParamsEdited);
    connect(m_subtitleEdit, &QLineEdit::textChanged, this, &MotionTemplateBrowserDialog::onParamsEdited);
    connect(m_timeSlider, &QSlider::valueChanged, this, &MotionTemplateBrowserDialog::onParamsEdited);
    connect(exportPngBtn, &QPushButton::clicked, this, &MotionTemplateBrowserDialog::onExportPng);
    connect(buttons, &QDialogButtonBox::accepted, this, [this]() {
        emit templateApplied(currentParams());
        accept();
    });
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

    if (m_list->count() > 0)
        m_list->setCurrentRow(0);
}

void MotionTemplateBrowserDialog::selectTemplate(const QString &templateId)
{
    if (!m_list)
        return;
    for (int i = 0; i < m_list->count(); ++i) {
        if (m_list->item(i)->data(Qt::UserRole).toString() == templateId) {
            m_list->setCurrentRow(i);
            return;
        }
    }
}

mogrtpack::MotionTemplateParams MotionTemplateBrowserDialog::currentParams() const
{
    mogrtpack::MotionTemplateParams p;
    if (m_list && m_list->currentItem())
        p.templateId = m_list->currentItem()->data(Qt::UserRole).toString();
    if (m_titleEdit)
        p.title = m_titleEdit->text();
    if (m_subtitleEdit)
        p.subtitle = m_subtitleEdit->text();
    p.accentColor = m_accentColor;
    return p;
}

bool MotionTemplateBrowserDialog::exportPreviewPng(const QString &pngPath) const
{
    return !m_lastPreview.isNull() && !pngPath.isEmpty() && m_lastPreview.save(pngPath, "PNG");
}

void MotionTemplateBrowserDialog::onTemplateRowChanged(int row)
{
    if (!m_list || row < 0 || row >= m_list->count())
        return;
    const QString id = m_list->item(row)->data(Qt::UserRole).toString();
    const auto preset = mogrtpack::findPreset(id);
    if (!preset.id.isEmpty()) {
        m_accentColor = preset.accentColor;
        m_titleEdit->setText(preset.defaultTitle);
        m_subtitleEdit->setText(preset.defaultSubtitle);
    }
    refreshPreview();
}

void MotionTemplateBrowserDialog::onParamsEdited()
{
    refreshPreview();
}

void MotionTemplateBrowserDialog::onExportPng()
{
    const QString path = QFileDialog::getSaveFileName(this, QStringLiteral("テンプレート PNG 書き出し"), QStringLiteral("template_preview.png"), QStringLiteral("PNG (*.png)"));
    if (!path.isEmpty())
        exportPreviewPng(path);
}

void MotionTemplateBrowserDialog::refreshPreview()
{
    const double t01 = m_timeSlider ? (static_cast<double>(m_timeSlider->value()) / 100.0) : 0.5;
    m_lastPreview = mogrtpack::renderTemplateFrame(currentParams(), QSize(640, 360), t01);
    if (m_previewLabel && !m_lastPreview.isNull()) {
        m_previewLabel->setPixmap(QPixmap::fromImage(m_lastPreview)
            .scaled(m_previewLabel->size(), Qt::KeepAspectRatio, Qt::SmoothTransformation));
    }
}
