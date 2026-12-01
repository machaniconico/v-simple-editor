#pragma once

#include <QDialog>
#include "color/CameraRawDevelop.h"

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QLabel;
class QPushButton;
class QSpinBox;

class CameraRawPanel : public QDialog
{
    Q_OBJECT

public:
    explicit CameraRawPanel(QWidget *parent = nullptr);

    void setParams(const cameraraw::CameraRawParams &params);
    cameraraw::CameraRawParams params() const;

    // Wave 73: CinemaDNG As-Shot White Balance metadata loading
    void setSourceFilePath(const QString &filePath);
    QString sourceFilePath() const { return m_sourceFilePath; }
    bool applyAsShotWhiteBalanceFromDng(const QString &dngPath, QString *errorOut = nullptr);

signals:
    void paramsChanged(const cameraraw::CameraRawParams &params);

private slots:
    void onControlChanged();
    void onReset();
    void onLoadAsShotWbClicked();

private:
    bool m_updating = false;
    int m_baseIso = 800;
    QString m_sourceFilePath;
    QCheckBox *m_enabledCheck = nullptr;
    QComboBox *m_gammaCombo = nullptr;
    QComboBox *m_colorSpaceCombo = nullptr;
    QDoubleSpinBox *m_exposureSpin = nullptr;
    QSpinBox *m_isoSpin = nullptr;
    QDoubleSpinBox *m_tempSpin = nullptr;
    QDoubleSpinBox *m_tintSpin = nullptr;
    QDoubleSpinBox *m_highlightSpin = nullptr;
    QDoubleSpinBox *m_shadowSpin = nullptr;
    QDoubleSpinBox *m_contrastSpin = nullptr;
    QDoubleSpinBox *m_saturationSpin = nullptr;
    QPushButton *m_asShotBtn = nullptr;
    QLabel *m_dngMetaLabel = nullptr;
};
