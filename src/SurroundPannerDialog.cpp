#include "SurroundPannerDialog.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFormLayout>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QProgressBar>
#include <QPushButton>
#include <QVBoxLayout>
#include <QtMath>
#include <cmath>
#include <vector>

class SurroundPadWidget : public QWidget
{
    Q_OBJECT

public:
    explicit SurroundPadWidget(QWidget *parent = nullptr)
        : QWidget(parent)
    {
        setMinimumSize(220, 220);
        setMouseTracking(false);
    }

    void setPan(double panX, double panY)
    {
        m_panX = qBound(-1.0, panX, 1.0);
        m_panY = qBound(-1.0, panY, 1.0);
        update();
    }

signals:
    void panEdited(double panX, double panY);

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.fillRect(rect(), QColor(28, 30, 36));

        const int margin = 26;
        const QRectF area(margin, margin, width() - 2 * margin, height() - 2 * margin);
        if (area.width() <= 10 || area.height() <= 10)
            return;

        // Soundfield guide
        p.setPen(QPen(QColor(72, 78, 92), 1.0));
        p.drawRect(area);
        p.drawEllipse(area);
        p.setPen(QPen(QColor(55, 60, 72), 1.0, Qt::DashLine));
        p.drawLine(QPointF(area.center().x(), area.top()), QPointF(area.center().x(), area.bottom()));
        p.drawLine(QPointF(area.left(), area.center().y()), QPointF(area.right(), area.center().y()));

        // Speaker markers (FL, FC, FR, BL, BR)
        struct Spk { const char *label; double x; double y; };
        const Spk speakers[] = {
            {"FL", -1.0,  1.0},
            {"FC",  0.0,  1.0},
            {"FR",  1.0,  1.0},
            {"BL", -1.0, -1.0},
            {"BR",  1.0, -1.0},
        };
        p.setPen(QColor(180, 195, 215));
        for (const auto &s : speakers) {
            const double px = area.left() + (s.x + 1.0) * 0.5 * area.width();
            const double py = area.bottom() - (s.y + 1.0) * 0.5 * area.height();
            p.setBrush(QColor(80, 130, 190));
            p.drawRect(QRectF(px - 4.0, py - 4.0, 8.0, 8.0));
            p.drawText(QRectF(px - 16.0, py - 18.0, 32.0, 14.0), Qt::AlignCenter, QString::fromLatin1(s.label));
        }

        // Source dot
        const double sx = area.left() + (m_panX + 1.0) * 0.5 * area.width();
        const double sy = area.bottom() - (m_panY + 1.0) * 0.5 * area.height();
        p.setPen(QPen(QColor(255, 230, 150), 2.0));
        p.setBrush(QColor(240, 165, 50));
        p.drawEllipse(QPointF(sx, sy), 7.5, 7.5);
    }

    void mousePressEvent(QMouseEvent *ev) override
    {
        if (ev->button() == Qt::LeftButton)
            updateFromPos(ev->position());
    }

    void mouseMoveEvent(QMouseEvent *ev) override
    {
        if (ev->buttons() & Qt::LeftButton)
            updateFromPos(ev->position());
    }

private:
    void updateFromPos(const QPointF &pos)
    {
        const int margin = 26;
        const double w = qMax(1.0, static_cast<double>(width() - 2 * margin));
        const double h = qMax(1.0, static_cast<double>(height() - 2 * margin));
        const double nx = qBound(-1.0, ((pos.x() - margin) / w) * 2.0 - 1.0, 1.0);
        const double ny = qBound(-1.0, 1.0 - ((pos.y() - margin) / h) * 2.0, 1.0);
        m_panX = nx;
        m_panY = ny;
        update();
        emit panEdited(m_panX, m_panY);
    }

    double m_panX = 0.0;
    double m_panY = 1.0;
};

SurroundPannerDialog::SurroundPannerDialog(QWidget *parent)
    : QDialog(parent)
{
    setWindowTitle(QStringLiteral("5.1ch サラウンドパンナー (VBAP / BS.775)"));
    setObjectName(QStringLiteral("SurroundPannerDialog"));
    setMinimumWidth(520);

    auto *root = new QVBoxLayout(this);

    auto *trackRow = new QHBoxLayout();
    trackRow->addWidget(new QLabel(QStringLiteral("対象オーディオトラック:"), this));
    m_trackCombo = new QComboBox(this);
    m_trackCombo->setObjectName(QStringLiteral("surround_track_combo"));
    trackRow->addWidget(m_trackCombo);
    m_export51Check = new QCheckBox(QStringLiteral("5.1ch (6ch) 書き出しを有効化"), this);
    m_export51Check->setObjectName(QStringLiteral("surround_export51_check"));
    trackRow->addWidget(m_export51Check);
    trackRow->addStretch();
    root->addLayout(trackRow);

    auto *topRow = new QHBoxLayout();

    m_pad = new SurroundPadWidget(this);
    m_pad->setObjectName(QStringLiteral("surround_pad_widget"));
    topRow->addWidget(m_pad, 1);

    auto *formBox = new QGroupBox(QStringLiteral("パン・パラメータ"), this);
    auto *form = new QFormLayout(formBox);

    auto makeDoubleSpin = [this](double minV, double maxV, double step, int dec, const QString &name) {
        auto *sp = new QDoubleSpinBox(this);
        sp->setObjectName(name);
        sp->setRange(minV, maxV);
        sp->setSingleStep(step);
        sp->setDecimals(dec);
        return sp;
    };

    m_panXSpin = makeDoubleSpin(-1.0, 1.0, 0.05, 2, QStringLiteral("surround_pan_x"));
    m_panYSpin = makeDoubleSpin(-1.0, 1.0, 0.05, 2, QStringLiteral("surround_pan_y"));
    m_centerSpin = makeDoubleSpin(0.0, 1.0, 0.05, 2, QStringLiteral("surround_center_weight"));
    m_lfeSpin = makeDoubleSpin(0.0, 1.0, 0.05, 2, QStringLiteral("surround_lfe_send"));
    m_divergenceSpin = makeDoubleSpin(0.0, 1.0, 0.05, 2, QStringLiteral("surround_divergence"));

    form->addRow(QStringLiteral("Pan X (L / R):"), m_panXSpin);
    form->addRow(QStringLiteral("Pan Y (Rear / Front):"), m_panYSpin);
    form->addRow(QStringLiteral("Center Weight:"), m_centerSpin);
    form->addRow(QStringLiteral("LFE Send:"), m_lfeSpin);
    form->addRow(QStringLiteral("Divergence:"), m_divergenceSpin);

    m_downmixLfeCheck = new QCheckBox(QStringLiteral("BS.775 ステレオダウンミックスに LFE を含める"), this);
    m_downmixLfeCheck->setObjectName(QStringLiteral("surround_downmix_lfe"));
    form->addRow(QString(), m_downmixLfeCheck);

    topRow->addWidget(formBox, 1);
    root->addLayout(topRow);

    // 6ch VBAP gain meters
    auto *meterBox = new QGroupBox(QStringLiteral("5.1ch VBAP 出力ゲイン (SMPTE: FL/FR/FC/LFE/BL/BR)"), this);
    auto *meterGrid = new QGridLayout(meterBox);
    static const char *kNames[surround::kChannelCount] = {"FL", "FR", "FC", "LFE", "BL", "BR"};
    for (int ch = 0; ch < surround::kChannelCount; ++ch) {
        auto *nameLbl = new QLabel(QString::fromLatin1(kNames[ch]), this);
        auto *bar = new QProgressBar(this);
        bar->setRange(0, 100);
        bar->setTextVisible(false);
        bar->setFixedHeight(14);
        auto *valLbl = new QLabel(QStringLiteral("0.00"), this);
        valLbl->setMinimumWidth(42);
        valLbl->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        meterGrid->addWidget(nameLbl, ch, 0);
        meterGrid->addWidget(bar, ch, 1);
        meterGrid->addWidget(valLbl, ch, 2);
        m_gainBars[ch] = bar;
        m_gainLabels[ch] = valLbl;
    }
    m_powerLabel = new QLabel(QStringLiteral("Main Power Sum: 1.000"), this);
    m_powerLabel->setObjectName(QStringLiteral("surround_power_label"));
    meterGrid->addWidget(m_powerLabel, surround::kChannelCount, 0, 1, 3);
    m_meterReadoutLabel = new QLabel(QStringLiteral("Peak: -96.0 dBFS | OK"), this);
    m_meterReadoutLabel->setObjectName(QStringLiteral("surround_meter_readout_label"));
    meterGrid->addWidget(m_meterReadoutLabel, surround::kChannelCount + 1, 0, 1, 3);
    m_lufsReadoutLabel = new QLabel(QStringLiteral("LUFS: --.- | Gain: +0.0 dB | Limiter: OFF"), this);
    m_lufsReadoutLabel->setObjectName(QStringLiteral("surround_lufs_readout_label"));
    meterGrid->addWidget(m_lufsReadoutLabel, surround::kChannelCount + 2, 0, 1, 3);
    root->addWidget(meterBox);

    auto *lufsRow = new QHBoxLayout();
    m_lufsNormCheck = new QCheckBox(QStringLiteral("BS.1770-4 LUFS 正規化 (-1.0 dBTP)"), this);
    m_lufsNormCheck->setObjectName(QStringLiteral("surround_lufs_norm_check"));
    m_lufsNormCheck->setChecked(false);
    m_lufsTargetCombo = new QComboBox(this);
    m_lufsTargetCombo->setObjectName(QStringLiteral("surround_lufs_target_combo"));
    m_lufsTargetCombo->addItem(QStringLiteral("-24.0 LUFS (放送 / EBU R128 / ARIB)"), -24.0);
    m_lufsTargetCombo->addItem(QStringLiteral("-14.0 LUFS (YouTube / 配信)"), -14.0);
    m_lufsTargetCombo->addItem(QStringLiteral("-16.0 LUFS (Podcast / Web)"), -16.0);
    m_lufsTargetCombo->setEnabled(false);
    lufsRow->addWidget(m_lufsNormCheck);
    lufsRow->addWidget(m_lufsTargetCombo);
    lufsRow->addStretch();
    root->addLayout(lufsRow);
    connect(m_lufsNormCheck, &QCheckBox::toggled, m_lufsTargetCombo, &QComboBox::setEnabled);

    auto *actionRow = new QHBoxLayout();
    auto *exportWavBtn = new QPushButton(QStringLiteral("5.1ch テスト WAV 書き出し..."), this);
    exportWavBtn->setObjectName(QStringLiteral("surround_export_wav_btn"));
    auto *resetBtn = new QPushButton(QStringLiteral("リセット"), this);
    resetBtn->setObjectName(QStringLiteral("surround_reset_btn"));
    actionRow->addWidget(exportWavBtn);
    actionRow->addStretch();
    actionRow->addWidget(resetBtn);
    root->addLayout(actionRow);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    root->addWidget(buttons);

    connect(m_trackCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &SurroundPannerDialog::onTrackChanged);
    connect(m_pad, &SurroundPadWidget::panEdited, this, &SurroundPannerDialog::onPadChanged);
    connect(m_panXSpin, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, &SurroundPannerDialog::onSpinChanged);
    connect(m_panYSpin, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, &SurroundPannerDialog::onSpinChanged);
    connect(m_centerSpin, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, &SurroundPannerDialog::onSpinChanged);
    connect(m_lfeSpin, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, &SurroundPannerDialog::onSpinChanged);
    connect(m_divergenceSpin, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, &SurroundPannerDialog::onSpinChanged);
    connect(resetBtn, &QPushButton::clicked, this, &SurroundPannerDialog::onReset);
    connect(exportWavBtn, &QPushButton::clicked, this, &SurroundPannerDialog::onExportTestWav);
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

    setTrackCount(2);
    setParams(surround::SurroundPanParams{});
}

void SurroundPannerDialog::setTrackCount(int trackCount)
{
    const int count = qMax(1, trackCount);
    m_updating = true;
    m_trackCombo->clear();
    for (int i = 0; i < count; ++i)
        m_trackCombo->addItem(QStringLiteral("A%1").arg(i + 1), i);
    m_currentTrack = qBound(0, m_currentTrack, count - 1);
    m_trackCombo->setCurrentIndex(m_currentTrack);
    m_updating = false;
}

void SurroundPannerDialog::setProjectState(const surround::SurroundProjectState &state)
{
    m_state = state;
    setIncludeLfeInDownmix(state.includeLfeInDownmix);
    if (m_export51Check)
        m_export51Check->setChecked(state.exportSurround51);
    setParams(m_state.paramsForTrack(m_currentTrack));
}

surround::SurroundProjectState SurroundPannerDialog::projectState() const
{
    surround::SurroundProjectState st = m_state;
    st.setTrackParams(m_currentTrack, params());
    st.includeLfeInDownmix = includeLfeInDownmix();
    st.exportSurround51 = m_export51Check && m_export51Check->isChecked();
    return st;
}

void SurroundPannerDialog::selectTrack(int trackIndex)
{
    if (!m_trackCombo)
        return;
    if (trackIndex >= m_trackCombo->count())
        setTrackCount(trackIndex + 1);
    m_trackCombo->setCurrentIndex(qBound(0, trackIndex, m_trackCombo->count() - 1));
}

void SurroundPannerDialog::onTrackChanged(int comboIndex)
{
    if (m_updating || comboIndex < 0)
        return;
    m_state.setTrackParams(m_currentTrack, params());
    m_currentTrack = comboIndex;
    setParams(m_state.paramsForTrack(m_currentTrack));
}

void SurroundPannerDialog::setParams(const surround::SurroundPanParams &p)
{
    m_updating = true;
    m_panXSpin->setValue(p.panX);
    m_panYSpin->setValue(p.panY);
    m_centerSpin->setValue(p.centerWeight);
    m_lfeSpin->setValue(p.lfeSend);
    m_divergenceSpin->setValue(p.divergence);
    m_pad->setPan(p.panX, p.panY);
    m_updating = false;
    updateGainMeters();
}

surround::SurroundPanParams SurroundPannerDialog::params() const
{
    surround::SurroundPanParams p;
    p.panX = m_panXSpin->value();
    p.panY = m_panYSpin->value();
    p.centerWeight = m_centerSpin->value();
    p.lfeSend = m_lfeSpin->value();
    p.divergence = m_divergenceSpin->value();
    return p;
}

bool SurroundPannerDialog::includeLfeInDownmix() const
{
    return m_downmixLfeCheck && m_downmixLfeCheck->isChecked();
}

void SurroundPannerDialog::setIncludeLfeInDownmix(bool include)
{
    if (m_downmixLfeCheck)
        m_downmixLfeCheck->setChecked(include);
}

bool SurroundPannerDialog::lufsNormalizeEnabled() const
{
    return m_lufsNormCheck && m_lufsNormCheck->isChecked();
}

void SurroundPannerDialog::setLufsNormalizeEnabled(bool enabled)
{
    if (m_lufsNormCheck)
        m_lufsNormCheck->setChecked(enabled);
}

double SurroundPannerDialog::targetLufs() const
{
    if (!m_lufsTargetCombo || m_lufsTargetCombo->currentIndex() < 0)
        return -24.0;
    return m_lufsTargetCombo->currentData().toDouble();
}

void SurroundPannerDialog::setTargetLufs(double lufs)
{
    if (!m_lufsTargetCombo)
        return;
    for (int i = 0; i < m_lufsTargetCombo->count(); ++i) {
        if (std::abs(m_lufsTargetCombo->itemData(i).toDouble() - lufs) < 0.05) {
            m_lufsTargetCombo->setCurrentIndex(i);
            return;
        }
    }
    m_lufsTargetCombo->addItem(QStringLiteral("%1 LUFS (Custom)").arg(lufs, 0, 'f', 1), lufs);
    m_lufsTargetCombo->setCurrentIndex(m_lufsTargetCombo->count() - 1);
}

void SurroundPannerDialog::updateLufsReadout(const surround::Loudness51Report &report)
{
    m_lastLoudness = report;
    if (m_lufsReadoutLabel) {
        const QString sign = (report.gainAppliedDb >= 0.0) ? QStringLiteral("+") : QString();
        m_lufsReadoutLabel->setText(
            QStringLiteral("LUFS: %1 | Gain: %2%3 dB | Limiter: %4")
                .arg(report.integratedLufs, 0, 'f', 1)
                .arg(sign)
                .arg(report.gainAppliedDb, 0, 'f', 1)
                .arg(report.limiterEngaged ? QStringLiteral("ON") : QStringLiteral("OFF")));
    }
}

bool SurroundPannerDialog::exportTestWav51(const QString &wavPath, QString *errorOut) const
{
    constexpr int kSampleRate = 48000;
    constexpr int kFrames = 4800; // 0.1s test tone
    std::vector<float> mono(kFrames);
    for (int i = 0; i < kFrames; ++i)
        mono[i] = 0.25f * static_cast<float>(std::sin(2.0 * M_PI * 440.0 * i / kSampleRate));

    std::vector<float> out51(kFrames * surround::kChannelCount, 0.0f);
    surround::panMonoTo51(mono.data(), out51.data(), kFrames, params(), false);
    if (lufsNormalizeEnabled()) {
        const auto rep = surround::normalize51ToTargetLufs(out51.data(), kFrames, targetLufs(), kSampleRate);
        const_cast<SurroundPannerDialog *>(this)->updateLufsReadout(rep);
    }
    return surround::writeWav51(wavPath, out51.data(), kFrames, kSampleRate, errorOut);
}

void SurroundPannerDialog::feedLiveMeterReading(const surround::SurroundMeterReading &reading)
{
    m_lastMeter = reading;
    for (int ch = 0; ch < surround::kChannelCount; ++ch) {
        const double pk = qBound(0.0, reading.peakLinear[ch], 1.0);
        if (m_gainBars[ch])
            m_gainBars[ch]->setValue(qRound(pk * 100.0));
        if (m_gainLabels[ch])
            m_gainLabels[ch]->setText(QStringLiteral("%1 dB").arg(reading.rmsDb[ch], 0, 'f', 1));
    }
    if (m_meterReadoutLabel) {
        const QString status = reading.clipping ? QStringLiteral("CLIP") : QStringLiteral("OK");
        m_meterReadoutLabel->setText(
            QStringLiteral("Peak: %1 dBFS | %2").arg(reading.maxPeakDb, 0, 'f', 1).arg(status));
    }
}

bool SurroundPannerDialog::exportMultiTrackWav51(
    const QString &wavPath,
    const QVector<std::pair<int, std::vector<float>>> &trackStereoBuffers,
    int sampleRate,
    surround::SurroundMeterReading *meterOut,
    QString *errorOut) const
{
    if (lufsNormalizeEnabled()) {
        surround::Loudness51Report rep;
        const bool ok = surround::renderNormalizedMultiTrack51Wav(
            wavPath, trackStereoBuffers, projectState(), targetLufs(), sampleRate, 0.891251f, &rep, errorOut);
        if (ok) {
            const_cast<SurroundPannerDialog *>(this)->updateLufsReadout(rep);
            if (meterOut)
                *meterOut = rep.meter;
        }
        return ok;
    }
    return surround::renderLimitedMultiTrack51Wav(
        wavPath, trackStereoBuffers, projectState(), sampleRate, 0.988553f, meterOut, errorOut);
}

void SurroundPannerDialog::onSpinChanged()
{
    if (m_updating)
        return;
    const auto p = params();
    m_pad->setPan(p.panX, p.panY);
    updateGainMeters();
    emit paramsChanged(p);
}

void SurroundPannerDialog::onPadChanged(double panX, double panY)
{
    m_updating = true;
    m_panXSpin->setValue(panX);
    m_panYSpin->setValue(panY);
    m_updating = false;
    updateGainMeters();
    emit paramsChanged(params());
}

void SurroundPannerDialog::onReset()
{
    setParams(surround::SurroundPanParams{});
    emit paramsChanged(params());
}

void SurroundPannerDialog::onExportTestWav()
{
    const QString path = QFileDialog::getSaveFileName(
        this,
        QStringLiteral("5.1ch テスト WAV 書き出し"),
        QStringLiteral("surround_51_test.wav"),
        QStringLiteral("WAV Audio (*.wav)"));
    if (path.isEmpty())
        return;

    QString err;
    if (exportTestWav51(path, &err)) {
        QMessageBox::information(this, QStringLiteral("5.1ch WAV 書き出し"),
                                 QStringLiteral("5.1ch WAV を書き出しました:\n%1").arg(path));
    } else {
        QMessageBox::warning(this, QStringLiteral("5.1ch WAV 書き出し失敗"), err);
    }
}

void SurroundPannerDialog::updateGainMeters()
{
    const auto gains = surround::computeVbapGains(params());
    double mainPower = 0.0;
    for (int ch = 0; ch < surround::kChannelCount; ++ch) {
        const double g = qBound(0.0, gains[ch], 1.0);
        if (m_gainBars[ch])
            m_gainBars[ch]->setValue(qRound(g * 100.0));
        if (m_gainLabels[ch])
            m_gainLabels[ch]->setText(QString::number(g, 'f', 2));
        if (ch != surround::LFE)
            mainPower += g * g;
    }
    if (m_powerLabel)
        m_powerLabel->setText(QStringLiteral("Main Power Sum: %1 (constant-power = 1.000)")
                                  .arg(QString::number(mainPower, 'f', 3)));
}

#include "SurroundPannerDialog.moc"
