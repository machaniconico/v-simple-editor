#pragma once

#include <QDialog>
#include <array>
#include "SurroundPanner.h"
#include "SurroundMeterLimiter.h"

class QCheckBox;
class QComboBox;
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

    // Wave 52: Per-track surround state editing
    void setTrackCount(int trackCount);
    void setProjectState(const surround::SurroundProjectState &state);
    surround::SurroundProjectState projectState() const;
    void selectTrack(int trackIndex);
    int currentTrackIndex() const { return m_currentTrack; }

    // Generates a short 440Hz test sine panned with current params and writes 5.1ch WAV.
    bool exportTestWav51(const QString &wavPath, QString *errorOut = nullptr) const;

    // Wave 67: Live 5.1ch Peak/RMS metering readout & linked-limited multi-track WAV export.
    void feedLiveMeterReading(const surround::SurroundMeterReading &reading);
    surround::SurroundMeterReading lastMeterReading() const { return m_lastMeter; }
    bool exportMultiTrackWav51(const QString &wavPath,
                               const QVector<std::pair<int, std::vector<float>>> &trackStereoBuffers,
                               int sampleRate = 48000,
                               surround::SurroundMeterReading *meterOut = nullptr,
                               QString *errorOut = nullptr) const;

    // Wave 82: BS.1770-4 LUFS loudness normalization export controls & live readout.
    bool lufsNormalizeEnabled() const;
    void setLufsNormalizeEnabled(bool enabled);
    double targetLufs() const;
    void setTargetLufs(double lufs);
    void updateLufsReadout(const surround::Loudness51Report &report);
    surround::Loudness51Report lastLoudnessReport() const { return m_lastLoudness; }

signals:
    void paramsChanged(const surround::SurroundPanParams &params);

private slots:
    void onTrackChanged(int comboIndex);
    void onSpinChanged();
    void onPadChanged(double panX, double panY);
    void onReset();
    void onExportTestWav();

private:
    void updateGainMeters();

    bool m_updating = false;
    int m_currentTrack = 0;
    surround::SurroundProjectState m_state;
    QComboBox *m_trackCombo = nullptr;
    QCheckBox *m_export51Check = nullptr;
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
    QLabel *m_meterReadoutLabel = nullptr;
    QCheckBox *m_lufsNormCheck = nullptr;
    QComboBox *m_lufsTargetCombo = nullptr;
    QLabel *m_lufsReadoutLabel = nullptr;
    surround::SurroundMeterReading m_lastMeter;
    mutable surround::Loudness51Report m_lastLoudness;
};
