#include "AudioRestorationDialog.h"
#include "AudioRestoration.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QFutureWatcher>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSlider>
#include <QVBoxLayout>
#include <QtConcurrent/QtConcurrentRun>
#include <cmath>

namespace {

struct RestoreResult {
    audiorestore::FileRestoreReport report;
    QString error;
    bool ok = false;
};

}

AudioRestorationDialog::AudioRestorationDialog(QWidget *parent)
    : QDialog(parent)
{
    setWindowTitle(tr("Audio Restoration"));
    setModal(false); // modeless

    // --- File row -----------------------------------------------------------
    m_fileEdit = new QLineEdit(this);
    m_fileEdit->setPlaceholderText(tr("Select an audio or video file…"));
    connect(m_fileEdit, &QLineEdit::editingFinished,
            this, &AudioRestorationDialog::suggestOutputPath);

    auto *browseBtn = new QPushButton(tr("Browse..."), this);
    browseBtn->setAccessibleName(tr("Browse for input media"));
    connect(browseBtn, &QPushButton::clicked,
            this, &AudioRestorationDialog::onBrowseClicked);

    auto *fileRow = new QHBoxLayout;
    fileRow->addWidget(m_fileEdit, 1);
    fileRow->addWidget(browseBtn);

    m_outputEdit = new QLineEdit(this);
    m_outputEdit->setPlaceholderText(tr("Choose a WAV file…"));
    auto *browseOutputBtn = new QPushButton(tr("Browse..."), this);
    browseOutputBtn->setAccessibleName(tr("Browse for WAV output"));
    connect(browseOutputBtn, &QPushButton::clicked,
            this, &AudioRestorationDialog::onBrowseOutputClicked);

    auto *outputRow = new QHBoxLayout;
    outputRow->addWidget(m_outputEdit, 1);
    outputRow->addWidget(browseOutputBtn);

    // --- Stage toggles ------------------------------------------------------
    m_declickCheck = new QCheckBox(tr("De-click (remove single-sample spikes)"), this);
    m_declickCheck->setChecked(true);

    m_dehumCheck = new QCheckBox(tr("De-hum (notch mains + harmonics)"), this);
    m_dehumCheck->setChecked(true);

    m_gateCheck = new QCheckBox(tr("Spectral noise gate"), this);
    m_gateCheck->setChecked(true);

    // --- Noise reduction strength ------------------------------------------
    m_nrStrengthSlider = new QSlider(Qt::Horizontal, this);
    m_nrStrengthSlider->setRange(0, 200);
    m_nrStrengthSlider->setSingleStep(5);
    m_nrStrengthSlider->setPageStep(10);
    m_nrStrengthSlider->setValue(100);

    m_nrStrengthSpin = new QDoubleSpinBox(this);
    m_nrStrengthSpin->setRange(0.0, 2.0);
    m_nrStrengthSpin->setDecimals(2);
    m_nrStrengthSpin->setSingleStep(0.05);
    m_nrStrengthSpin->setValue(1.0);

    connect(m_nrStrengthSlider, &QSlider::valueChanged, this, [this](int value) {
        const QSignalBlocker blocker(m_nrStrengthSpin);
        m_nrStrengthSpin->setValue(static_cast<double>(value) / 100.0);
    });
    connect(m_nrStrengthSpin, qOverload<double>(&QDoubleSpinBox::valueChanged),
            this, [this](double value) {
        const QSignalBlocker blocker(m_nrStrengthSlider);
        m_nrStrengthSlider->setValue(qRound(value * 100.0));
    });
    connect(m_gateCheck, &QCheckBox::toggled, this, [this](bool enabled) {
        m_nrStrengthSlider->setEnabled(enabled);
        m_nrStrengthSpin->setEnabled(enabled);
    });

    // --- Hum fundamental ----------------------------------------------------
    m_humFreqCombo = new QComboBox(this);
    m_humFreqCombo->addItem(tr("50 Hz (EU/Asia)"), 50.0);
    m_humFreqCombo->addItem(tr("60 Hz (US/Japan-E)"), 60.0);

    // --- Apply --------------------------------------------------------------
    m_applyBtn = new QPushButton(tr("Restore and Save WAV"), this);
    m_applyBtn->setDefault(true);
    connect(m_applyBtn, &QPushButton::clicked,
            this, &AudioRestorationDialog::onApplyClicked);

    // --- Layout -------------------------------------------------------------
    m_settings = new QWidget(this);
    auto *form = new QFormLayout(m_settings);
    form->setContentsMargins(0, 0, 0, 0);
    auto *inputLabel = new QLabel(tr("&Input media"), m_settings);
    inputLabel->setBuddy(m_fileEdit);
    form->addRow(inputLabel, fileRow);
    auto *outputLabel = new QLabel(tr("&Output WAV"), m_settings);
    outputLabel->setBuddy(m_outputEdit);
    form->addRow(outputLabel, outputRow);
    form->addRow(m_declickCheck);
    form->addRow(m_dehumCheck);
    form->addRow(m_gateCheck);
    auto *nrRow = new QHBoxLayout;
    nrRow->addWidget(m_nrStrengthSlider, 1);
    nrRow->addWidget(m_nrStrengthSpin);
    form->addRow(tr("NR strength:"), nrRow);
    form->addRow(tr("Hum freq:"), m_humFreqCombo);

    m_status = new QLabel(tr("Select input media to begin."), this);
    m_status->setTextFormat(Qt::PlainText);
    m_status->setWordWrap(true);
    m_status->setTextInteractionFlags(Qt::TextSelectableByMouse);
    const auto resetStatus = [this] {
        m_status->setText(m_fileEdit->text().isEmpty()
            ? tr("Select input media to begin.")
            : tr("Review the WAV output path and start restoration."));
    };
    connect(m_fileEdit, &QLineEdit::textChanged, this, resetStatus);
    connect(m_outputEdit, &QLineEdit::textChanged, this, resetStatus);

    auto *mainLayout = new QVBoxLayout(this);
    mainLayout->addWidget(m_settings);
    mainLayout->addWidget(m_status);
    mainLayout->addWidget(m_applyBtn);
    m_fileEdit->setFocus();
}

void AudioRestorationDialog::onBrowseClicked()
{
    const QString path = QFileDialog::getOpenFileName(
        this,
        tr("Select Audio or Video"),
        m_fileEdit->text(),
        tr("Media Files (*.wav *.mp3 *.flac *.aac *.ogg *.opus *.m4a *.mp4 *.mov *.mkv *.webm);;All Files (*)"));

    if (path.isEmpty())
        return;
    m_fileEdit->setText(QDir::toNativeSeparators(path));
    suggestOutputPath();
}

void AudioRestorationDialog::suggestOutputPath()
{
    if (!m_outputEdit->text().isEmpty() && m_outputEdit->text() != m_suggestedOutput)
        return;

    const QFileInfo input(m_fileEdit->text().trimmed());
    if (input.fileName().isEmpty()) {
        m_suggestedInput.clear();
        m_suggestedOutput.clear();
        m_outputEdit->clear();
        return;
    }
    if (input.absoluteFilePath() == m_suggestedInput && !m_outputEdit->text().isEmpty())
        return;
    const QString stem = input.completeBaseName() + QStringLiteral("_restored");
    const QDir directory = input.absoluteDir();
    QString path = directory.filePath(stem + QStringLiteral(".wav"));
    for (int suffix = 2; QFileInfo::exists(path) || QFileInfo(path).isSymLink(); ++suffix)
        path = directory.filePath(QStringLiteral("%1_%2.wav").arg(stem).arg(suffix));
    m_suggestedInput = input.absoluteFilePath();
    m_suggestedOutput = QDir::toNativeSeparators(path);
    m_outputEdit->setText(m_suggestedOutput);
}

void AudioRestorationDialog::onBrowseOutputClicked()
{
    QFileDialog dialog(this, tr("Choose WAV Output"), m_outputEdit->text(),
                       tr("WAV Files (*.wav)"));
    dialog.setAcceptMode(QFileDialog::AcceptSave);
    dialog.setDefaultSuffix(QStringLiteral("wav"));
    dialog.setOption(QFileDialog::DontConfirmOverwrite);
    if (dialog.exec() == QDialog::Accepted)
        m_outputEdit->setText(QDir::toNativeSeparators(dialog.selectedFiles().constFirst()));
}

void AudioRestorationDialog::onApplyClicked()
{
    if (!m_applyBtn->isEnabled())
        return;

    const QFileInfo input(m_fileEdit->text().trimmed());
    if (!input.isFile()) {
        m_status->setText(tr("Choose an existing audio or video file to restore."));
        m_fileEdit->setFocus();
        return;
    }
    if (m_outputEdit->text().trimmed().isEmpty())
        suggestOutputPath();
    const QFileInfo output(m_outputEdit->text().trimmed());
    if (output.suffix().compare(QStringLiteral("wav"), Qt::CaseInsensitive) != 0
        || output.isDir() || !output.absoluteDir().exists()) {
        m_status->setText(tr("Choose a WAV filename in an existing folder."));
        m_outputEdit->setFocus();
        return;
    }
    if ((output.exists() || output.isSymLink())
        && QMessageBox::question(this, tr("Replace Existing File?"),
            tr("Replace %1 with the restored WAV?").arg(QDir::toNativeSeparators(output.absoluteFilePath())),
            QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Yes) {
        m_outputEdit->setFocus();
        return;
    }

    audiorestore::RestoreConfig cfg;
    cfg.doDeclick   = m_declickCheck->isChecked();
    cfg.doDehum     = m_dehumCheck->isChecked();
    cfg.doNoiseGate = m_gateCheck->isChecked();
    cfg.dehumFreq   = m_humFreqCombo->currentData().toDouble();
    cfg.noiseReductionStrength = m_nrStrengthSpin->value();

    m_settings->setEnabled(false);
    m_applyBtn->setEnabled(false);
    m_status->setText(tr("Restoring audio and saving WAV…"));

    const QString inputPath = input.absoluteFilePath();
    const QString outputPath = output.absoluteFilePath();
    auto *watcher = new QFutureWatcher<RestoreResult>(this);
    connect(watcher, &QFutureWatcher<RestoreResult>::finished, this, [this, watcher, outputPath] {
        const RestoreResult result = watcher->result();
        watcher->deleteLater();
        m_settings->setEnabled(true);
        m_applyBtn->setEnabled(true);
        if (!result.ok) {
            m_status->setText(tr("Restoration failed. %1\nCheck the input and output paths, then try again.")
                                  .arg(result.error));
            return;
        }

        const auto rmsText = [this](double rms) {
            const QString db = rms > 0.0
                ? locale().toString(20.0 * std::log10(rms), 'f', 1)
                : QStringLiteral("−∞");
            return tr("%1 (%2 dBFS)").arg(locale().toString(rms, 'g', 5), db);
        };
        const auto &report = result.report;
        m_status->setText(tr("Saved %1\n%2 Hz · %3\nRMS %4 → %5")
                              .arg(QDir::toNativeSeparators(outputPath),
                                   locale().toString(report.sampleRate),
                                   tr("%n channel(s)", nullptr, report.channels),
                                   rmsText(report.beforeRms), rmsText(report.afterRms)));
    });
    watcher->setFuture(QtConcurrent::run([inputPath, outputPath, cfg] {
        RestoreResult result;
        result.ok = audiorestore::processFile(inputPath, outputPath, cfg,
                                              &result.report, &result.error);
        return result;
    }));
}
