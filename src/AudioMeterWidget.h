#pragma once

#include <QPointer>
#include <QRectF>
#include <QTimer>
#include <QVector>
#include <QWidget>
#include <QContextMenuEvent>

class AudioMeterWidget : public QWidget
{
    Q_OBJECT

public:
    explicit AudioMeterWidget(QWidget* parent = nullptr);

    // Shared dB -> y mapping of the vertical meter: `track` is the rect the
    // level runs along (bottom = minDb, top = maxDb). Used by paintEvent and
    // by AudioMeterScaleWidget so labels sit exactly on the meter's levels.
    static qreal yForDb(float db, const QRectF& track, float minDb, float maxDb);
    // Widget-local rect the vertical level runs along (the inner meter frame).
    QRectF verticalTrackRect() const;
    // Widget-local y for `db` in the vertical orientation.
    qreal yForDb(float db) const;

    void setOrientation(Qt::Orientation orientation);
    Qt::Orientation orientation() const { return m_orientation; }
    int peakHoldMs() const { return 1500; }
    QSize sizeHint() const override;

    void setTrackIndex(int idx) { m_trackIndex = idx; }
    int trackIndex() const { return m_trackIndex; }
    double currentPeakHoldDb() const;

public slots:
    void setLevels(float pkL, float pkR, float rmsL, float rmsR);
    void resetPeakHold();

signals:
    void requestEqPresetMenu(int trackIdx, QPoint globalPos);
    void requestCompressorDialog();
    void requestAutoDuckDialog();
    void requestNormalize(int trackIdx, double gainDb);
    void requestNormalizeAll();
    void requestResetAllMeters();

protected:
    void paintEvent(QPaintEvent* event) override;
    void showEvent(QShowEvent* event) override;
    void hideEvent(QHideEvent* event) override;
    void contextMenuEvent(QContextMenuEvent* event) override;

private slots:
    void onDecayTick();

private:
    static constexpr int kTickMs = 50;
    static constexpr float kDecayDbPerTick = 1.7f;
    static constexpr float kMinDb = -60.0f;
    static constexpr float kMaxDb = 3.0f;
    static constexpr float kRepaintThresholdDb = 0.5f;

    struct ChannelState {
        float peakDb = kMinDb;
        float rmsDb = kMinDb;
        float holdDb = kMinDb;
        float lastPaintedPeakDb = kMinDb;
        float lastPaintedRmsDb = kMinDb;
        float lastPaintedHoldDb = kMinDb;
        qint64 holdElapsedMs = 0;
    };

    static float clampDb(float db);
    static float linearToDb(float linear);
    static bool differsForPaint(float a, float b);

    void updateChannel(ChannelState& channel, float peakDb, float rmsDb);
    void decayChannel(ChannelState& channel);
    bool syncPaintState();

    QTimer m_decayTimer;
    Qt::Orientation m_orientation = Qt::Vertical;
    ChannelState m_left;
    ChannelState m_right;
    float m_minDb = kMinDb;
    float m_maxDb = kMaxDb;
    int m_trackIndex = -1;
};

// Vertical dB labels for the Audio Meters dock. Each label is drawn at the
// reference meter's own dB -> y position (mapped into this widget), so the
// scale follows the meter's exact geometry, including when a horizontal
// scrollbar shortens the track strips.
class AudioMeterScaleWidget : public QWidget
{
    Q_OBJECT

public:
    explicit AudioMeterScaleWidget(QWidget* parent = nullptr);

    void setReferenceMeter(AudioMeterWidget* meter);
    AudioMeterWidget* referenceMeter() const { return m_reference; }
    // This widget's y for `db` (label centre / tick position).
    qreal labelYForDb(float db) const;
    // The dB values that get a label.
    static QVector<float> labelDbs();
    QSize sizeHint() const override;

protected:
    void paintEvent(QPaintEvent* event) override;
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    void unwatch();

    QPointer<AudioMeterWidget> m_reference;
    QVector<QPointer<QWidget>> m_watched;
};
