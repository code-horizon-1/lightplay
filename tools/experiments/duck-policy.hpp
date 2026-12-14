#pragma once

#include <algorithm>
#include <cmath>
#include <optional>

namespace lightplay::experiments {

// Candidate discrete strength mapping for synthetic comparisons only. Do not
// use the fixed playback ceiling or levelling as inputs to this policy.
enum class DuckStrength { off, gentle, standard, strong };

[[nodiscard]] constexpr std::optional<double> duckTargetDb(DuckStrength strength) noexcept {
    switch (strength) {
    case DuckStrength::off: return std::nullopt;
    case DuckStrength::gentle: return -9.0;
    case DuckStrength::standard: return -12.0;
    case DuckStrength::strong: return -18.0;
    }
    return std::nullopt;
}

// Keep a reserve behind the playhead when the planner retains only 30s.
inline constexpr double kCandidateScanLeadSeconds = 20.0;

inline constexpr double kMinimumStartupLeadSeconds = 2.0;
inline constexpr double kClockResolutionSeconds = 0.02;

// The worker budgets the end of each decode request, not its start.
// A zero-length request means wait/finished and must not be decoded.
[[nodiscard]] inline double nextChunkSeconds(double start, double playhead,
                                            double duration) noexcept {
    if (!std::isfinite(start) || !std::isfinite(playhead) || !std::isfinite(duration) ||
        start < 0.0 || playhead < 0.0 || duration <= 0.0 || start >= duration ||
        playhead >= duration)
        return 0.0;
    const double length = std::min({10.0, duration-start,
                                    kCandidateScanLeadSeconds + (playhead-start)});
    if (length <= 0.0)
        return 0.0;
    if (length < kClockResolutionSeconds && length < duration-start)
        return 0.0; // avoid a busy loop on tiny budget fragments, but finish the EOF tail
    return length;
}

enum class ScanCoverage { hold, ready };

// Only contiguous coverage from the current seek/file generation is usable.
// 'coveredFrom' is the oldest still retained analysis, not the scan origin.
[[nodiscard]] inline ScanCoverage scanCoverage(bool sameGeneration, double playhead,
                                                double duration, double coveredFrom,
                                                double coveredUntil) noexcept {
    if (!sameGeneration || !std::isfinite(playhead) || !std::isfinite(duration) ||
        !std::isfinite(coveredFrom) || !std::isfinite(coveredUntil) ||
        playhead < 0.0 || playhead >= duration || coveredFrom < 0.0 ||
        coveredFrom > playhead || coveredUntil <= playhead)
        return ScanCoverage::hold;
    return coveredUntil >= std::min(duration, playhead + kMinimumStartupLeadSeconds)
        ? ScanCoverage::ready : ScanCoverage::hold;
}

} // namespace lightplay::experiments
