// Keep the Windows environment adapter local to the shared selftest.
#include "SelftestGate.h"
#include "../AudioMixer.h"
#include "../GLPreview.h"
#include "../Timeline.h"
#include "../VideoPlayer.h"
#include "../playback/V1DecodePrefetcher.h"
#include <qt_windows.h>

namespace {
bool putTestEnv(const char *name, const QByteArray &value)
{
    // Keep the CRT copy in sync for qgetenv and the player. The CRT deletes
    // empty values, so restore a present, empty Win32 entry in that case.
    if (!value.isEmpty())
        return qputenv(name, value);
    qunsetenv(name);
    return SetEnvironmentVariableW(QString::fromLatin1(name).toStdWString().c_str(), L"");
}

bool unsetTestEnv(const char *name)
{
    // The CRT may already consider the variable absent.
    qunsetenv(name);
    return SetEnvironmentVariableW(QString::fromLatin1(name).toStdWString().c_str(), nullptr)
        || GetLastError() == ERROR_ENVVAR_NOT_FOUND;
}

bool testEnvIsSet(const char *name)
{
    // Check the process environment directly even on CRT-backed Qt builds.
    const auto key = QString::fromLatin1(name).toStdWString();
    SetLastError(ERROR_SUCCESS);
    return GetEnvironmentVariableW(key.c_str(), nullptr, 0) != 0
        || GetLastError() == ERROR_SUCCESS;
}
} // namespace

#define qputenv putTestEnv
#define qunsetenv unsetTestEnv
#define qEnvironmentVariableIsSet testEnvIsSet
#include "v1_decode_prefetch_selftest.cpp"
#undef qEnvironmentVariableIsSet
#undef qunsetenv
#undef qputenv
