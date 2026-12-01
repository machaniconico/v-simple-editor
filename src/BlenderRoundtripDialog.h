#pragma once

#include "BlenderVfxRoundtrip.h"

#include <QDialog>

class QComboBox;
class QLabel;
class QLineEdit;
class QSpinBox;

class BlenderRoundtripDialog : public QDialog
{
    Q_OBJECT

public:
    explicit BlenderRoundtripDialog(const Camera3D *camera = nullptr, QWidget *parent = nullptr);

    // Project frame rate used for the camera keyframe timing and Blender scene fps.
    void setProjectFps(double fps);
    double projectFps() const { return m_fps; }

    blender::vfx::BlenderRenderSpec currentSpec() const;
    QString generatedScriptPreview() const;
    bool exportScriptFile(const QString &pyPath, QString *errorOut = nullptr) const;

signals:
    // Emitted after a successful background render with the frames in order.
    void framesRendered(const QStringList &framePaths, double fps);

private slots:
    void onBrowseOutputDir();
    void onExportScript();
    void onRunRender();

private:
    Camera3D m_camera;
    double m_fps = 30.0;
    QLabel *m_blenderStatusLabel = nullptr;
    QLineEdit *m_outputDirEdit = nullptr;
    QSpinBox *m_widthSpin = nullptr;
    QSpinBox *m_heightSpin = nullptr;
    QSpinBox *m_startFrameSpin = nullptr;
    QSpinBox *m_endFrameSpin = nullptr;
    QComboBox *m_formatCombo = nullptr;
    QLabel *m_resultLabel = nullptr;
};
