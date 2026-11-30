#include "../CameraRawPanel.h"
#include "../color/BayerDngDecoder.h"

#include <QDebug>
#include <QLabel>
#include <QPushButton>
#include <QTemporaryDir>

#include <cmath>

namespace {

bool writeDngWithWb(const QString &path, int bps, bool hasWb, const std::array<double, 3> &neutral)
{
    bayerdng::RawBayerImage raw;
    raw.width = 16; raw.height = 16;
    raw.bitsPerSample = bps;
    raw.whiteLevel = (bps == 16) ? 65535u : ((1u << bps) - 1u);
    raw.hasAsShotNeutral = hasWb;
    raw.asShotNeutral = neutral;
    raw.samples.assign(16 * 16, static_cast<uint16_t>(raw.whiteLevel / 2));
    return bayerdng::writePackedDng(path, raw, bps);
}

} // namespace

int runWave73CameraRawPanelAsShotSelftest()
{
    qInfo() << "=== Wave 73 CameraRawPanel CinemaDNG As-Shot WB Integration Selftest ===";
    QTemporaryDir tmpDir;
    if (!tmpDir.isValid()) {
        qWarning() << "[wave73] Failed to create QTemporaryDir";
        return 1;
    }

    int passed = 0;

    // G1: Wave 73 UI controls present
    {
        CameraRawPanel panel;
        auto *btn = panel.findChild<QPushButton *>(QStringLiteral("cameraraw_asshot_wb_btn"));
        auto *lbl = panel.findChild<QLabel *>(QStringLiteral("cameraraw_dng_meta_label"));
        if (btn && lbl) {
            qInfo() << "[wave73] G1 PASS: CameraRawPanel As-Shot WB button & metadata label present";
            ++passed;
        } else {
            qWarning() << "[wave73] G1 fail: missing controls";
        }
    }

    // G2: Apply As-Shot WB from 12-bit warm CinemaDNG
    const QString warmDng = tmpDir.path() + QStringLiteral("/warm_12bit.dng");
    writeDngWithWb(warmDng, 12, true, {0.62, 1.0, 0.98});
    {
        CameraRawPanel panel;
        cameraraw::CameraRawParams init;
        init.exposureEv = 1.25;
        init.iso = 1600;
        panel.setParams(init);

        QString err;
        int signalCount = 0;
        QObject::connect(&panel, &CameraRawPanel::paramsChanged, [&](const cameraraw::CameraRawParams &) {
            ++signalCount;
        });

        const bool ok = panel.applyAsShotWhiteBalanceFromDng(warmDng, &err);
        const auto out = panel.params();
        auto *lbl = panel.findChild<QLabel *>(QStringLiteral("cameraraw_dng_meta_label"));
        if (ok && out.enabled && out.colorTempK > 6500.0
            && std::abs(out.exposureEv - 1.25) < 1e-4 && out.iso == 1600
            && signalCount == 1
            && lbl && lbl->text().contains(QStringLiteral("12-bit"))) {
            qInfo() << "[wave73] G2 PASS: 12-bit DNG As-Shot WB applied & exposure/ISO preserved (tempK="
                    << out.colorTempK << ")";
            ++passed;
        } else {
            qWarning() << "[wave73] G2 fail: ok=" << ok << "err=" << err << "tempK=" << out.colorTempK;
        }
    }

    // G3: Apply As-Shot WB from 14-bit cool CinemaDNG
    const QString coolDng = tmpDir.path() + QStringLiteral("/cool_14bit.dng");
    writeDngWithWb(coolDng, 14, true, {1.05, 1.0, 0.62});
    {
        CameraRawPanel panel;
        QString err;
        const bool ok = panel.applyAsShotWhiteBalanceFromDng(coolDng, &err);
        const auto out = panel.params();
        if (ok && out.enabled && out.colorTempK < 4500.0) {
            qInfo() << "[wave73] G3 PASS: 14-bit cool DNG As-Shot WB applied (tempK=" << out.colorTempK << ")";
            ++passed;
        } else {
            qWarning() << "[wave73] G3 fail: ok=" << ok << "tempK=" << out.colorTempK;
        }
    }

    // G4: DNG without AsShotNeutral tag rejected with clear error
    const QString noWbDng = tmpDir.path() + QStringLiteral("/no_wb.dng");
    writeDngWithWb(noWbDng, 16, false, {1.0, 1.0, 1.0});
    {
        CameraRawPanel panel;
        QString err;
        const bool ok = panel.applyAsShotWhiteBalanceFromDng(noWbDng, &err);
        if (!ok && !err.isEmpty()) {
            qInfo() << "[wave73] G4 PASS: DNG missing Tag 50728 cleanly rejected";
            ++passed;
        } else {
            qWarning() << "[wave73] G4 fail: expected rejection for missing AsShotNeutral";
        }
    }

    // G5: Missing / empty file path rejected cleanly
    {
        CameraRawPanel panel;
        QString err1, err2;
        const bool ok1 = panel.applyAsShotWhiteBalanceFromDng(QString(), &err1);
        const bool ok2 = panel.applyAsShotWhiteBalanceFromDng(tmpDir.path() + QStringLiteral("/missing.dng"), &err2);
        if (!ok1 && !ok2 && !err1.isEmpty() && !err2.isEmpty()) {
            qInfo() << "[wave73] G5 PASS: empty & missing DNG paths safely rejected";
            ++passed;
        } else {
            qWarning() << "[wave73] G5 fail";
        }
    }

    // G6: sourceFilePath getter/setter
    {
        CameraRawPanel panel;
        panel.setSourceFilePath(warmDng);
        if (panel.sourceFilePath() == warmDng) {
            qInfo() << "[wave73] G6 PASS: sourceFilePath round-trip";
            ++passed;
        }
    }

    // G7: Reset restores default 5600K and resets metadata label
    {
        CameraRawPanel panel;
        panel.applyAsShotWhiteBalanceFromDng(warmDng);
        auto *lbl = panel.findChild<QLabel *>(QStringLiteral("cameraraw_dng_meta_label"));
        // Trigger reset via reset button
        for (auto *btn : panel.findChildren<QPushButton *>()) {
            if (btn->text() == QStringLiteral("リセット"))
                btn->click();
        }
        if (panel.params().isDefault() && lbl && lbl->text().contains(QStringLiteral("未読込"))) {
            qInfo() << "[wave73] G7 PASS: Reset restores default params & metadata label";
            ++passed;
        } else {
            qWarning() << "[wave73] G7 fail: reset did not restore state";
        }
    }

    // G8: Neutral AsShotNeutral (1,1,1) sets 5600K / 0 tint
    const QString neutDng = tmpDir.path() + QStringLiteral("/neutral_10bit.dng");
    writeDngWithWb(neutDng, 10, true, {1.0, 1.0, 1.0});
    {
        CameraRawPanel panel;
        const bool ok = panel.applyAsShotWhiteBalanceFromDng(neutDng);
        const auto out = panel.params();
        if (ok && std::abs(out.colorTempK - 5600.0) < 1.0 && std::abs(out.tint) < 0.1) {
            qInfo() << "[wave73] G8 PASS: 10-bit neutral DNG -> 5600K / 0.0 tint";
            ++passed;
        } else {
            qWarning() << "[wave73] G8 fail: tempK=" << out.colorTempK << "tint=" << out.tint;
        }
    }

    qInfo() << "=== Wave 73 Summary:" << passed << "/ 8 gates PASS ===";
    return (passed == 8) ? 0 : 1;
}
