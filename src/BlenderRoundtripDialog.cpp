#include "BlenderRoundtripDialog.h"

#include <QApplication>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QSpinBox>
#include <QVBoxLayout>

#include <cmath>

BlenderRoundtripDialog::BlenderRoundtripDialog(const Camera3D *camera, QWidget *parent)
    : QDialog(parent)
{
    if (camera)
        m_camera = *camera;

    setWindowTitle(QStringLiteral("Blender 3D カメラ連携 / VFX バックグラウンドレンダリング"));
    setObjectName(QStringLiteral("BlenderRoundtripDialog"));
    setMinimumWidth(540);

    auto *root = new QVBoxLayout(this);
    auto *form = new QFormLayout();

    const QString detected = blender::vfx::discoverBlenderExecutable();
    m_blenderStatusLabel = new QLabel(
        detected.isEmpty() ? QStringLiteral("未検出 (VEDITOR_BLENDER_EXE を設定してください)") : detected, this);
    m_blenderStatusLabel->setObjectName(QStringLiteral("blender_status_label"));

    auto *dirRow = new QHBoxLayout();
    m_outputDirEdit = new QLineEdit(QDir::temp().filePath(QStringLiteral("veditor_blender_out")), this);
    m_outputDirEdit->setObjectName(QStringLiteral("blender_outdir_edit"));
    auto *browseBtn = new QPushButton(QStringLiteral("参照..."), this);
    dirRow->addWidget(m_outputDirEdit, 1);
    dirRow->addWidget(browseBtn);

    m_widthSpin = new QSpinBox(this);
    m_widthSpin->setRange(64, 7680);
    m_widthSpin->setValue(1920);
    m_heightSpin = new QSpinBox(this);
    m_heightSpin->setRange(64, 4320);
    m_heightSpin->setValue(1080);
    m_startFrameSpin = new QSpinBox(this);
    m_startFrameSpin->setRange(1, 100000);
    m_startFrameSpin->setValue(1);
    m_endFrameSpin = new QSpinBox(this);
    m_endFrameSpin->setRange(1, 100000);
    m_endFrameSpin->setValue(30);

    m_formatCombo = new QComboBox(this);
    m_formatCombo->setObjectName(QStringLiteral("blender_format_combo"));
    m_formatCombo->addItem(QStringLiteral("PNG (RGBA 透過)"), QStringLiteral("PNG"));
    m_formatCombo->addItem(QStringLiteral("OpenEXR (HDR リニア)"), QStringLiteral("OPEN_EXR"));

    form->addRow(QStringLiteral("検出された Blender:"), m_blenderStatusLabel);
    form->addRow(QStringLiteral("出力フォルダ:"), dirRow);
    form->addRow(QStringLiteral("解像度 幅:"), m_widthSpin);
    form->addRow(QStringLiteral("解像度 高さ:"), m_heightSpin);
    form->addRow(QStringLiteral("開始フレーム:"), m_startFrameSpin);
    form->addRow(QStringLiteral("終了フレーム:"), m_endFrameSpin);
    form->addRow(QStringLiteral("出力フォーマット:"), m_formatCombo);
    root->addLayout(form);

    m_resultLabel = new QLabel(QStringLiteral("待機中"), this);
    m_resultLabel->setObjectName(QStringLiteral("blender_result_label"));
    root->addWidget(m_resultLabel);

    auto *btnRow = new QHBoxLayout();
    auto *exportBtn = new QPushButton(QStringLiteral("bpy スクリプト書き出し..."), this);
    exportBtn->setObjectName(QStringLiteral("blender_export_script_btn"));
    auto *renderBtn = new QPushButton(QStringLiteral("Blender バックグラウンドレンダリング実行"), this);
    renderBtn->setObjectName(QStringLiteral("blender_run_render_btn"));
    btnRow->addWidget(exportBtn);
    btnRow->addWidget(renderBtn);
    btnRow->addStretch();
    root->addLayout(btnRow);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
    root->addWidget(buttons);

    connect(browseBtn, &QPushButton::clicked, this, &BlenderRoundtripDialog::onBrowseOutputDir);
    connect(exportBtn, &QPushButton::clicked, this, &BlenderRoundtripDialog::onExportScript);
    connect(renderBtn, &QPushButton::clicked, this, &BlenderRoundtripDialog::onRunRender);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
}

blender::vfx::BlenderRenderSpec BlenderRoundtripDialog::currentSpec() const
{
    blender::vfx::BlenderRenderSpec spec;
    spec.outputDir = m_outputDirEdit ? m_outputDirEdit->text().trimmed() : QString();
    spec.width = m_widthSpin ? m_widthSpin->value() : 1920;
    spec.height = m_heightSpin ? m_heightSpin->value() : 1080;
    spec.startFrame = m_startFrameSpin ? m_startFrameSpin->value() : 1;
    spec.endFrame = m_endFrameSpin ? m_endFrameSpin->value() : 1;
    spec.imageFormat = m_formatCombo ? m_formatCombo->currentData().toString() : QStringLiteral("PNG");
    spec.fps = m_fps;
    return spec;
}

void BlenderRoundtripDialog::setProjectFps(double fps)
{
    m_fps = (std::isfinite(fps) && fps > 1.0) ? fps : 30.0;
}

QString BlenderRoundtripDialog::generatedScriptPreview() const
{
    return blender::vfx::generateCameraBpyScript(m_camera, currentSpec());
}

bool BlenderRoundtripDialog::exportScriptFile(const QString &pyPath, QString *errorOut) const
{
    QFile f(pyPath);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text)) {
        if (errorOut) *errorOut = f.errorString();
        return false;
    }
    f.write(generatedScriptPreview().toUtf8());
    return true;
}

void BlenderRoundtripDialog::onBrowseOutputDir()
{
    const QString dir = QFileDialog::getExistingDirectory(this, QStringLiteral("出力フォルダ選択"), m_outputDirEdit->text());
    if (!dir.isEmpty())
        m_outputDirEdit->setText(dir);
}

void BlenderRoundtripDialog::onExportScript()
{
    const QString path = QFileDialog::getSaveFileName(this, QStringLiteral("Blender bpy スクリプト保存"),
                                                      QStringLiteral("veditor_camera.py"), QStringLiteral("Python (*.py)"));
    if (path.isEmpty()) return;
    QString err;
    if (exportScriptFile(path, &err))
        m_resultLabel->setText(QStringLiteral("保存完了: %1").arg(path));
    else
        QMessageBox::warning(this, QStringLiteral("保存失敗"), err);
}

void BlenderRoundtripDialog::onRunRender()
{
    const blender::vfx::BlenderRenderSpec spec = currentSpec();
    if (spec.outputDir.isEmpty()) {
        QMessageBox::warning(this, QStringLiteral("出力フォルダ未指定"),
                             QStringLiteral("レンダリング結果を保存する出力フォルダを指定してください。"));
        return;
    }
    // The render is synchronous (Blender runs headless); show a busy cursor and the
    // state so the dialog does not look frozen.
    m_resultLabel->setText(QStringLiteral("Blender でレンダリング中... (最大 120 秒)"));
    m_resultLabel->repaint();
    QApplication::setOverrideCursor(Qt::WaitCursor);
    const auto res = blender::vfx::renderCameraToFrames(m_camera, spec);
    QApplication::restoreOverrideCursor();
    if (res.ok) {
        m_resultLabel->setText(QStringLiteral("レンダリング完了: %1 フレーム (%2 ms)")
                                   .arg(res.renderedFiles.size())
                                   .arg(res.elapsedMs));
        emit framesRendered(res.renderedFiles, spec.fps);
    } else {
        m_resultLabel->setText(QStringLiteral("失敗: %1").arg(res.error));
    }
}
