#pragma once

#include <QByteArray>
#include <QString>
#include <QtGlobal>

#include "hdr16live_settings.h"

namespace hdrexport16 {

inline bool enabledFromEnvValue(const QString& v)
{
    return v == QStringLiteral("1");
}

inline bool enabledFromEnv()
{
    return enabledFromEnvValue(QString::fromLatin1(qgetenv("VEDITOR_HDR_EXPORT16")));
}

inline bool resolveEnabled(bool envPresent, const QByteArray &envValue, bool settingsValue)
{
    return resolveGpuCompositeEnabled(envPresent, envValue, settingsValue);
}

inline bool effectiveEnabled()
{
    return hdr16live::effectiveEnabled("VEDITOR_HDR_EXPORT16");
}

inline bool preview16Applicable(bool flagEnabled, bool hasMatte, int layerCount, bool allRgba64)
{
    return flagEnabled && !hasMatte && layerCount >= 2 && allRgba64;
}

} // namespace hdrexport16
