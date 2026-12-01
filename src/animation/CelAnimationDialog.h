#pragma once

#include "CelAnimationEngine.h"

#include <QDialog>

class CelCanvasWidget;
class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QLabel;
class QTimer;

class CelAnimationDialog : public QDialog
{
    Q_OBJECT

public:
    explicit CelAnimationDialog(QWidget *parent = nullptr);

    celanim::CelAnimationDocument &document() { return m_doc; }
    const celanim::CelAnimationDocument &document() const { return m_doc; }

    int currentFrameIndex() const { return m_currentFrame; }
    void setCurrentFrameIndex(int idx);
    bool onionSkinEnabled() const;
    void setOnionSkinEnabled(bool on);
    QStringList exportSequenceToDir(const QString &dirPath, QString *errorOut = nullptr) const;

signals:
    void sequenceExported(const QStringList &pngPaths, double fps);

private slots:
    void onAddFrame();
    void onDuplicateFrame();
    void onDeleteFrame();
    void onPrevFrame();
    void onNextFrame();
    void onUndoStroke();
    void onTogglePlay();
    void onPlayTick();
    void onExportPngSequence();
    void onToolParamsChanged();

private:
    void refreshCanvasAndLabel();

    celanim::CelAnimationDocument m_doc;
    int m_currentFrame = 0;
    CelCanvasWidget *m_canvas = nullptr;
    QLabel *m_frameLabel = nullptr;
    QCheckBox *m_onionCheck = nullptr;
    QCheckBox *m_eraserCheck = nullptr;
    QDoubleSpinBox *m_brushSizeSpin = nullptr;
    QComboBox *m_colorCombo = nullptr;
    QComboBox *m_fpsCombo = nullptr;
    QTimer *m_playTimer = nullptr;
};
