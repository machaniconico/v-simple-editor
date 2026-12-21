#pragma once

#include <QByteArray>
#include <QtGlobal>

#include "hdr16live_settings.h"

namespace hdroverlay {

inline QByteArray enabledFromEnvValue()
{
    return qgetenv("VEDITOR_HDR_OVERLAY");
}

inline bool enabledFromEnv()
{
    return enabledFromEnvValue() == QByteArrayLiteral("1");
}

inline bool resolveEnabled(bool envPresent, const QByteArray &envValue, bool settingsValue)
{
    return resolveGpuCompositeEnabled(envPresent, envValue, settingsValue);
}

inline bool effectiveEnabled()
{
    return hdr16live::effectiveEnabled("VEDITOR_HDR_OVERLAY");
}

inline bool wantRgba64(bool flag, bool clipIsHdr)
{
    return flag && clipIsHdr;
}

} // namespace hdroverlay
