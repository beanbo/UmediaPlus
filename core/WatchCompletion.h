#pragma once
#include <algorithm>

namespace ump {
inline bool watchedAt(double positionMs, double durationMs, double creditsMs = -1) {
    if (durationMs <= 0 || positionMs <= 0 || positionMs < durationMs / 2) return false;
    if (creditsMs > 0 && creditsMs < durationMs && positionMs >= creditsMs) return true;
    return durationMs - positionMs <= std::max(180000.0, durationMs / 20);
}
}
