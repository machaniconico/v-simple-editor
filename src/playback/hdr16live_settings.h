#pragma once

#include <QSettings>
#include "../gpucomposite_flag.h"

namespace hdr16live {

inline constexpr char settingKey[] = "hdr16LiveComposite";

inline bool settingEnabled(const QSettings &settings)
{
    return settings.value(QLatin1String(settingKey), false).toBool();
}

inline bool effectiveEnabled(const char *envName)
{
    if (qEnvironmentVariableIsSet(envName))
        return resolveGpuCompositeEnabled(true, qgetenv(envName), false);
    return settingEnabled(QSettings());
}

} // namespace hdr16live
