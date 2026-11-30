#pragma once

#include <QDialog>
#include <array>
#include "SurroundPanner.h"

class QCheckBox;
class QDoubleSpinBox;
class QLabel;
class QProgressBar;
class SurroundPadWidget;

class SurroundPannerDialog : public QDialog
{
    Q_OBJECT

public:
    explicit SurroundPannerDialog(QWidget *parent = nullptr);

    void setParams(const surround::SurroundPanParams &params);
    surround::SurroundPanParams params() const;

    bool includeLfeInDownmix() const;
    void setIncludeLfeInDownmix(bool include);

    // Generates a short 440Hz test sine panned with current params and writes 5.1ch WAV.
    bool exportTestWav51(const QString &wavPath, QString *errorOut = nullptr) const;

signals:
    void paramsChanged(const surround::SurroundPanParams &params);

private slots:
    void onSpinChanged();
    void onPadChanged(double panX, double panY);
    void onReset();
    void onExportTestWav();

private:
    void updateGainMeters();

    bool m_updating = false;
    SurroundPadWidget *m_pad = nullptr;
    QDoubleSpinBox *m_panXSpin = nullptr;
    QDoubleSpinBox *m_panYSpin = nullptr;
    QDoubleSpinBox *m_centerSpin = nullptr;
    QDoubleSpinBox *m_lfeSpin = nullptr;
    QDoubleSpinBox *m_divergenceSpin = nullptr;
    QCheckBox *m_downmixLfeCheck = nullptr;
    std::array<QProgressBar *, surround::kChannelCount> m_gainBars{};
    std::array<QLabel *, surround::kChannelCount> m_gainLabels{};
    QLabel *m_powerLabel = nullptr;
};
