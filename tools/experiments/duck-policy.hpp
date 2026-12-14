#pragma once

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

} // namespace lightplay::experiments
