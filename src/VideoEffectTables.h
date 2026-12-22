#pragma once

#include <QImage>
#include <array>

namespace videoeffect {
quint32 grainFrameSeed(const QImage &input);
std::array<int, 256> curvesLut(double shadows, double highlights, double midContrast);
float decodeCameraLog(float v, int input);

// Packed 16-bit source x/y indices for nearest-neighbor GPU gathers.
QImage polarIndices(QSize size, int type, double blend);
QImage cornerPinIndices(QSize size, double hTilt, double vTilt);

bool logEnabledForTest();
void recordLogInvocation();
bool warpEnabledForTest();
void recordWarpInvocation();
} // namespace videoeffect
