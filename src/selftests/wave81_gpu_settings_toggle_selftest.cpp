#include "../MainWindow.h"
#include "../ShortcutManager.h"
#include "../Timeline.h"
#include "../TimelineFrameRenderer.h"
#include "../gpu/GpuShaderPipeline.h"

#include <QAction>
#include <QDebug>
#include <QFile>
#include <QSettings>
#include <QTemporaryDir>
#include <QTextStream>

int runWave81GpuSettingsToggleSelftest()
{
    qInfo() << "=== Wave 81 GPU Shader Pipeline GUI Toggle & QSettings Selftest ===";
    QTemporaryDir tmpDir;
    if (!tmpDir.isValid()) {
        qWarning() << "[wave81] Failed to create QTemporaryDir";
        return 1;
    }

    // Save original state to restore on exit
    const QByteArray origEnv = qgetenv("VEDITOR_GPU_SHADER_PIPE");
    const bool hadOrigEnv = qEnvironmentVariableIsSet("VEDITOR_GPU_SHADER_PIPE");
    QSettings settings(QStringLiteral("VSimpleEditor"), QStringLiteral("VSimpleEditor"));
    const bool hadOrigSetting = settings.contains(QStringLiteral("gpu/shaderPipelineEnabled"));
    const QVariant origSetting = settings.value(QStringLiteral("gpu/shaderPipelineEnabled"));

    auto restoreState = [&]() {
        gpupipe::clearGpuLutCache();
        if (hadOrigEnv)
            qputenv("VEDITOR_GPU_SHADER_PIPE", origEnv);
        else
            qunsetenv("VEDITOR_GPU_SHADER_PIPE");
        if (hadOrigSetting)
            settings.setValue(QStringLiteral("gpu/shaderPipelineEnabled"), origSetting);
        else
            settings.remove(QStringLiteral("gpu/shaderPipelineEnabled"));
        settings.sync();
    };

    int passed = 0;

    // G1: Default is false when env & QSettings are unset
    qunsetenv("VEDITOR_GPU_SHADER_PIPE");
    settings.remove(QStringLiteral("gpu/shaderPipelineEnabled"));
    settings.sync();
    if (!gpupipe::gpuShaderPipeSettingEnabled() && !gpupipe::gpuShaderPipeEnabled()) {
        qInfo() << "[wave81] G1 PASS: default GPU shader pipeline is false";
        ++passed;
    } else {
        qWarning() << "[wave81] G1 fail: expected default false";
    }

    // G2: QSettings persistence enables gpuShaderPipeEnabled() without env var
    gpupipe::setGpuShaderPipeSettingEnabled(true);
    if (gpupipe::gpuShaderPipeSettingEnabled() && gpupipe::gpuShaderPipeEnabled()) {
        qInfo() << "[wave81] G2 PASS: QSettings=true enables gpuShaderPipeEnabled()";
        ++passed;
    } else {
        qWarning() << "[wave81] G2 fail";
    }

    // G3: Env override VEDITOR_GPU_SHADER_PIPE=0 forces OFF even when QSettings=true
    qputenv("VEDITOR_GPU_SHADER_PIPE", "0");
    if (!gpupipe::gpuShaderPipeEnabled() && gpupipe::gpuShaderPipeSettingEnabled()) {
        qInfo() << "[wave81] G3 PASS: env=0 overrides QSettings=true";
        ++passed;
    } else {
        qWarning() << "[wave81] G3 fail";
    }

    // G4: Env override VEDITOR_GPU_SHADER_PIPE=1 forces ON even when QSettings=false
    gpupipe::setGpuShaderPipeSettingEnabled(false);
    qputenv("VEDITOR_GPU_SHADER_PIPE", "1");
    if (gpupipe::gpuShaderPipeEnabled() && !gpupipe::gpuShaderPipeSettingEnabled()) {
        qInfo() << "[wave81] G4 PASS: env=1 overrides QSettings=false";
        ++passed;
    } else {
        qWarning() << "[wave81] G4 fail";
    }

    // G5: MainWindow Tools menu exposes checkable action_gpu_shader_pipe reflecting state
    qunsetenv("VEDITOR_GPU_SHADER_PIPE");
    gpupipe::setGpuShaderPipeSettingEnabled(false);
    MainWindow win;
    QAction *gpuAct = win.findChild<QAction *>(QStringLiteral("action_gpu_shader_pipe"));
    if (gpuAct && gpuAct->isCheckable() && !gpuAct->isChecked()) {
        qInfo() << "[wave81] G5 PASS: MainWindow action_gpu_shader_pipe checkable & initially false";
        ++passed;
    } else {
        qWarning() << "[wave81] G5 fail: action_gpu_shader_pipe missing or wrong initial state";
    }

    // G6: Toggling action_gpu_shader_pipe persists to QSettings (ON -> OFF -> ON)
    if (gpuAct) {
        gpuAct->setChecked(true);
        const bool afterOn = gpupipe::gpuShaderPipeSettingEnabled() && gpupipe::gpuShaderPipeEnabled();
        gpuAct->setChecked(false);
        const bool afterOff = !gpupipe::gpuShaderPipeSettingEnabled() && !gpupipe::gpuShaderPipeEnabled();
        if (afterOn && afterOff) {
            qInfo() << "[wave81] G6 PASS: toggling action_gpu_shader_pipe persists ON/OFF to QSettings";
            ++passed;
        } else {
            qWarning() << "[wave81] G6 fail: afterOn=" << afterOn << "afterOff=" << afterOff;
        }
    }

    // G7: TimelineFrameRenderer activates GPU fused RAW+3D LUT path via QSettings (env unset!)
    {
        const QString cubePath = tmpDir.path() + QStringLiteral("/wave81_warm.cube");
        QFile cf(cubePath);
        if (cf.open(QIODevice::WriteOnly | QIODevice::Text)) {
            QTextStream ts(&cf);
            ts << "LUT_3D_SIZE 2\n";
            ts << "0.0 0.0 0.0\n1.0 0.0 0.0\n0.0 1.0 0.0\n1.0 1.0 0.0\n";
            ts << "0.0 0.0 1.0\n1.0 0.0 1.0\n0.0 1.0 1.0\n1.0 1.0 1.0\n";
            cf.close();
        }

        Shape s;
        s.type = ShapeType::Rectangle;
        s.position = QPointF(32, 32);
        s.properties.size = QSizeF(64, 64);
        s.fill.enabled = true;
        s.fill.color = QColor(120, 140, 160, 255);
        s.stroke.enabled = false;

        Timeline tl;
        tl.setProjectOutputConfig(64, 64, true, 30.0);
        ClipInfo clip;
        clip.inPoint = 0.0;
        clip.outPoint = 2.0;
        clip.duration = 2.0;
        clip.speed = 1.0;
        clip.shapes.append(s);
        clip.cameraRaw.enabled = true;
        clip.cameraRaw.exposureEv = 0.5;
        clip.lutFilePath = cubePath;
        clip.lutIntensity = 1.0;
        tl.videoTracks().first()->addClip(clip);

        gpupipe::clearGpuLutCache();
        if (gpuAct)
            gpuAct->setChecked(true);
        const QImage rendered = tlrender::renderFrameAt(&tl, 500000, QSize(64, 64));
        const bool usedGpuLut = (gpupipe::cachedGpuLutPath() == cubePath);
        if (!rendered.isNull() && usedGpuLut) {
            qInfo() << "[wave81] G7 PASS: TimelineFrameRenderer activated GPU fused RAW+LUT via QSettings";
            ++passed;
        } else {
            qWarning() << "[wave81] G7 fail: null=" << rendered.isNull()
                       << "cachedLut=" << gpupipe::cachedGpuLutPath();
        }
    }

    // G8: MainWindow live shortcut audit still reports 0 conflicts
    {
        const auto conflicts = shortcut::ShortcutManager::auditWidgetActions(&win);
        if (conflicts.isEmpty()) {
            qInfo() << "[wave81] G8 PASS: MainWindow live shortcut conflicts = 0";
            ++passed;
        } else {
            qWarning() << "[wave81] G8 fail: shortcut conflicts=" << conflicts.size();
        }
    }

    restoreState();
    qInfo() << "=== Wave 81 Summary:" << passed << "/ 8 gates PASS ===";
    return (passed == 8) ? 0 : 1;
}
