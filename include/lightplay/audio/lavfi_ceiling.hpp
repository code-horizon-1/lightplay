#pragma once

#include <algorithm>
#include <cmath>

namespace lightplay::audio {

struct LavfiCeiling {
    double limit;
    double inputGain;
    double outputGain;
};

// alimiter's smallest linear limit is 1/16. For a lower requested
// sample-peak ceiling, shift the signal into its supported range and
// undo exactly that gain after limiting. With makeup gain disabled,
// samples not affected by limiting keep the same gain.
inline LavfiCeiling lavfiCeiling(double db) noexcept {
    constexpr double minimum = 1.0 / 16.0;
    const double safeDb = std::isfinite(db) ? std::clamp(db, -60.0, 0.0) : -12.0;
    const double target = std::pow(10.0, safeDb / 20.0);
    if (target >= minimum)
        return {target, 1.0, 1.0};
    return {minimum, minimum / target, target / minimum};
}

} // namespace lightplay::audio
