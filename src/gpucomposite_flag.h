#pragma once

#include <QByteArray>
#include <QSettings>

inline bool resolveGpuCompositeEnabled(bool envPresent,
                                       const QByteArray& envValue,
                                       bool settingsValue)
{
    return envPresent ? (envValue == "1") : settingsValue;
}

namespace gpucomposite {

inline constexpr char settingKey[] = "gpuComposite";
inline constexpr bool defaultEnabled = true;
inline constexpr char envVarName[] = "VEDITOR_GPU_COMPOSITE";

inline bool settingEnabled(const QSettings &settings)
{
    return settings.value(QLatin1String(settingKey), defaultEnabled).toBool();
}

inline void setSettingEnabled(QSettings &settings, bool enabled)
{
    settings.setValue(QLatin1String(settingKey), enabled);
}

inline bool effectiveEnabled(const QSettings &settings, const QByteArray &envValue)
{
    return resolveGpuCompositeEnabled(!envValue.isEmpty(), envValue, settingEnabled(settings));
}

inline bool effectiveEnabled(const QSettings &settings)
{
    return effectiveEnabled(settings, qgetenv(envVarName));
}

} // namespace gpucomposite
