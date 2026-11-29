#pragma once

#include <QDialog>
#include "color/CameraRawDevelop.h"

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QSpinBox;

class CameraRawPanel : public QDialog
{
    Q_OBJECT

public:
    explicit CameraRawPanel(QWidget *parent = nullptr);

    void setParams(const cameraraw::CameraRawParams &params);
    cameraraw::CameraRawParams params() const;

signals:
    void paramsChanged(const cameraraw::CameraRawParams &params);

private slots:
    void onControlChanged();
    void onReset();

private:
    bool m_updating = false;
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
};
