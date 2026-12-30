// gpu_composite_flag_selftest.cpp
// Headless selftest for VEDITOR_GPU_COMPOSITE and saved preferences.
// Run via: --selftest=gpu-composite-flag

#include <cstdio>
#include <optional>

#include <QTemporaryDir>

#include "SelftestRegistry.h"
#include "../gpucomposite_flag.h"

int runGpuCompositeFlagSelftest()
{
    int passed = 0;
    int failed = 0;

    const struct {
        const char *description;
        QByteArray envValue;
        std::optional<bool> saved;
        bool effective;
    } cases[] = {
        {"env absent, setting unset", {}, std::nullopt, true},
        {"env absent, saved false", {}, false, false},
        {"env absent, saved true", {}, true, true},
        {"env 0, setting unset", QByteArray("0"), std::nullopt, false},
        {"env 0, saved true", QByteArray("0"), true, false},
        {"env 1, saved false", QByteArray("1"), false, true},
        {"env empty, setting unset", QByteArray(""), std::nullopt, true},
        {"env empty, saved false", QByteArray(""), false, false},
        {"env empty, saved true", QByteArray(""), true, true},
        {"env yes, saved true", QByteArray("yes"), true, false},
    };

    const QTemporaryDir dir;
    const auto key = QLatin1String(gpucomposite::settingKey);
    int gate = 0;
    for (const auto &row : cases) {
        ++gate;
        bool ok = false;
        if (dir.isValid()) {
            QSettings settings(dir.filePath(QStringLiteral("flag-%1.ini").arg(gate)),
                               QSettings::IniFormat);
            if (row.saved.has_value())
                gpucomposite::setSettingEnabled(settings, *row.saved);
            ok = gpucomposite::settingEnabled(settings) == row.saved.value_or(true)
                && gpucomposite::effectiveEnabled(settings, row.envValue) == row.effective
                && settings.contains(key) == row.saved.has_value();
        }
        std::printf("[gpu-composite-flag] %s G%d %s\n",
                    ok ? "PASS" : "FAIL", gate, row.description);
        ok ? ++passed : ++failed;
    }

    std::printf("[gpu-composite-flag] summary: passed=%d failed=%d\n",
                passed, failed);
    selftests::reportTally(passed, failed, 0);
    return failed == 0 ? 0 : 1;
}
