#include "CameraRawPanel.h"
#include "color/BayerDngDecoder.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFormLayout>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QSpinBox>
#include <QVBoxLayout>
#include <algorithm>

CameraRawPanel::CameraRawPanel(QWidget *parent)
    : QDialog(parent)
{
    setWindowTitle(QStringLiteral("Camera RAW 現像設定"));
    resize(380, 420);

    auto *root = new QVBoxLayout(this);
    auto *form = new QFormLayout();

    m_enabledCheck = new QCheckBox(QStringLiteral("Camera RAW 非破壊現像を有効化"), this);
    root->addWidget(m_enabledCheck);

    m_gammaCombo = new QComboBox(this);
    m_gammaCombo->addItems({QStringLiteral("Rec.709"), QStringLiteral("Linear"),
                            QStringLiteral("ARRI LogC3"), QStringLiteral("Sony S-Log3"),
                            QStringLiteral("RED Log3G10")});
    form->addRow(QStringLiteral("デコードガンマ:"), m_gammaCombo);

    m_colorSpaceCombo = new QComboBox(this);
    m_colorSpaceCombo->addItems({QStringLiteral("Rec.709"), QStringLiteral("Rec.2020"),
                                 QStringLiteral("Display P3"), QStringLiteral("ACEScg")});
    form->addRow(QStringLiteral("色空間:"), m_colorSpaceCombo);

    m_exposureSpin = new QDoubleSpinBox(this);
    m_exposureSpin->setRange(-5.0, 5.0);
    m_exposureSpin->setSingleStep(0.1);
    m_exposureSpin->setSuffix(QStringLiteral(" EV"));
    form->addRow(QStringLiteral("露出:"), m_exposureSpin);

    m_isoSpin = new QSpinBox(this);
    m_isoSpin->setRange(100, 12800);
    m_isoSpin->setSingleStep(100);
    m_isoSpin->setValue(800);
    form->addRow(QStringLiteral("ISO:"), m_isoSpin);

    m_tempSpin = new QDoubleSpinBox(this);
    m_tempSpin->setRange(2000.0, 12000.0);
    m_tempSpin->setSingleStep(100.0);
    m_tempSpin->setValue(5600.0);
    m_tempSpin->setSuffix(QStringLiteral(" K"));
    form->addRow(QStringLiteral("色温度:"), m_tempSpin);

    m_tintSpin = new QDoubleSpinBox(this);
    m_tintSpin->setRange(-100.0, 100.0);
    m_tintSpin->setSingleStep(1.0);
    form->addRow(QStringLiteral("ティント:"), m_tintSpin);

    m_highlightSpin = new QDoubleSpinBox(this);
    m_highlightSpin->setRange(0.0, 1.0);
    m_highlightSpin->setSingleStep(0.05);
    form->addRow(QStringLiteral("ハイライト復元:"), m_highlightSpin);

    m_shadowSpin = new QDoubleSpinBox(this);
    m_shadowSpin->setRange(-1.0, 1.0);
    m_shadowSpin->setSingleStep(0.05);
    form->addRow(QStringLiteral("シャドウ持ち上げ:"), m_shadowSpin);

    m_contrastSpin = new QDoubleSpinBox(this);
    m_contrastSpin->setRange(-1.0, 1.0);
    m_contrastSpin->setSingleStep(0.05);
    form->addRow(QStringLiteral("コントラスト:"), m_contrastSpin);

    m_saturationSpin = new QDoubleSpinBox(this);
    m_saturationSpin->setRange(0.0, 2.0);
    m_saturationSpin->setSingleStep(0.05);
    m_saturationSpin->setValue(1.0);
    form->addRow(QStringLiteral("彩度:"), m_saturationSpin);

    root->addLayout(form);

    m_asShotBtn = new QPushButton(QStringLiteral("As-Shot WB 読込 (DNG)..."), this);
    m_asShotBtn->setObjectName(QStringLiteral("cameraraw_asshot_wb_btn"));
    m_dngMetaLabel = new QLabel(QStringLiteral("DNG メタデータ: 未読込"), this);
    m_dngMetaLabel->setObjectName(QStringLiteral("cameraraw_dng_meta_label"));
    root->addWidget(m_asShotBtn);
    root->addWidget(m_dngMetaLabel);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    auto *resetBtn = buttons->addButton(QStringLiteral("リセット"), QDialogButtonBox::ResetRole);
    root->addWidget(buttons);

    connect(m_asShotBtn, &QPushButton::clicked, this, &CameraRawPanel::onLoadAsShotWbClicked);

    connect(m_enabledCheck, &QCheckBox::toggled, this, &CameraRawPanel::onControlChanged);
    connect(m_gammaCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, &CameraRawPanel::onControlChanged);
    connect(m_colorSpaceCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, &CameraRawPanel::onControlChanged);
    connect(m_exposureSpin, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, &CameraRawPanel::onControlChanged);
    connect(m_isoSpin, QOverload<int>::of(&QSpinBox::valueChanged), this, &CameraRawPanel::onControlChanged);
    connect(m_tempSpin, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, &CameraRawPanel::onControlChanged);
    connect(m_tintSpin, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, &CameraRawPanel::onControlChanged);
    connect(m_highlightSpin, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, &CameraRawPanel::onControlChanged);
    connect(m_shadowSpin, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, &CameraRawPanel::onControlChanged);
    connect(m_contrastSpin, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, &CameraRawPanel::onControlChanged);
    connect(m_saturationSpin, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, &CameraRawPanel::onControlChanged);
    connect(resetBtn, &QPushButton::clicked, this, &CameraRawPanel::onReset);
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
}

void CameraRawPanel::setParams(const cameraraw::CameraRawParams &p)
{
    m_updating = true;
    m_baseIso = std::clamp(p.baseIso, 100, 12800);
    m_enabledCheck->setChecked(p.enabled);
    m_gammaCombo->setCurrentIndex(static_cast<int>(p.decodeGamma));
    m_colorSpaceCombo->setCurrentIndex(static_cast<int>(p.colorSpace));
    m_exposureSpin->setValue(p.exposureEv);
    m_isoSpin->setValue(p.iso);
    m_tempSpin->setValue(p.colorTempK);
    m_tintSpin->setValue(p.tint);
    m_highlightSpin->setValue(p.highlightRecovery);
    m_shadowSpin->setValue(p.shadowLift);
    m_contrastSpin->setValue(p.contrast);
    m_saturationSpin->setValue(p.saturation);
    m_updating = false;
}

cameraraw::CameraRawParams CameraRawPanel::params() const
{
    cameraraw::CameraRawParams p;
    p.enabled = m_enabledCheck->isChecked();
    p.decodeGamma = static_cast<cameraraw::RawGammaSpace>(m_gammaCombo->currentIndex());
    p.colorSpace = static_cast<cameraraw::RawColorSpace>(m_colorSpaceCombo->currentIndex());
    p.exposureEv = m_exposureSpin->value();
    p.iso = m_isoSpin->value();
    p.baseIso = m_baseIso;
    p.colorTempK = m_tempSpin->value();
    p.tint = m_tintSpin->value();
    p.highlightRecovery = m_highlightSpin->value();
    p.shadowLift = m_shadowSpin->value();
    p.contrast = m_contrastSpin->value();
    p.saturation = m_saturationSpin->value();
    return p;
}

void CameraRawPanel::onControlChanged()
{
    if (m_updating)
        return;
    emit paramsChanged(params());
}

void CameraRawPanel::onReset()
{
    setParams(cameraraw::CameraRawParams{});
    if (m_dngMetaLabel)
        m_dngMetaLabel->setText(QStringLiteral("DNG メタデータ: 未読込"));
    emit paramsChanged(params());
}

void CameraRawPanel::setSourceFilePath(const QString &filePath)
{
    m_sourceFilePath = filePath;
}

bool CameraRawPanel::applyAsShotWhiteBalanceFromDng(const QString &dngPath, QString *errorOut)
{
    if (dngPath.isEmpty()) {
        if (errorOut) *errorOut = QStringLiteral("DNG ファイルパスが空です");
        return false;
    }
    bayerdng::RawBayerImage raw;
    if (!bayerdng::decodeDngFile(dngPath, raw, errorOut))
        return false;
    if (!raw.hasAsShotNeutral) {
        if (errorOut) *errorOut = QStringLiteral("この DNG には AsShotNeutral (Tag 50728) が含まれていません");
        return false;
    }

    double tempK = 5600.0;
    double tint = 0.0;
    bayerdng::estimateWhiteBalanceFromAsShotNeutral(raw.asShotNeutral, tempK, tint);

    cameraraw::CameraRawParams p = params();
    p.enabled = true;
    p.colorTempK = tempK;
    p.tint = tint;
    setParams(p);

    if (m_dngMetaLabel) {
        m_dngMetaLabel->setText(
            QStringLiteral("DNG %1-bit (%2x%3) | As-Shot WB: %4 K / Tint %5")
                .arg(raw.bitsPerSample).arg(raw.width).arg(raw.height)
                .arg(tempK, 0, 'f', 0).arg(tint, 0, 'f', 1));
    }
    emit paramsChanged(params());
    return true;
}

void CameraRawPanel::onLoadAsShotWbClicked()
{
    QString path = m_sourceFilePath;
    if (path.isEmpty() || !bayerdng::isDngExtension(path)) {
        path = QFileDialog::getOpenFileName(
            this, QStringLiteral("CinemaDNG ファイルを選択"), QString(),
            QStringLiteral("DNG Files (*.dng)"));
    }
    if (path.isEmpty())
        return;
    QString err;
    if (!applyAsShotWhiteBalanceFromDng(path, &err))
        QMessageBox::warning(this, QStringLiteral("As-Shot WB 読込エラー"), err);
}
