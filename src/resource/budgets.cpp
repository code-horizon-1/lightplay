#include "lightplay/resource/budgets.hpp"
#include <cmath>
namespace lightplay::resource {
std::size_t lruEvictCount(const std::uint64_t* sizes, std::size_t count,
                          std::uint64_t totalCap, std::size_t maxFiles) noexcept {
    if (sizes == nullptr) return 0;
    std::uint64_t total = 0;
    for (std::size_t i = 0; i < count; ++i) total += sizes[i];
    std::size_t evict = 0;
    while (evict < count &&
           (total > totalCap || count - evict > maxFiles)) {
        total -= sizes[evict];
        ++evict;
    }
    return evict;
}
std::uint64_t preAnalysisResidentBytes(double duration, double hopMs) noexcept {
    if (!std::isfinite(duration) || duration <= 0.0 ||
        !std::isfinite(hopMs) || hopMs <= 0.0)
        return 0;
    const auto gain = static_cast<std::uint64_t>(duration * 1000.0 / hopMs) * 4;
    const auto peaks = static_cast<std::uint64_t>(duration * 50.0) * 16;
    const auto bins = static_cast<std::uint64_t>(duration * 100.0) * 8;
    return gain + peaks + bins;
}
}  // namespace lightplay::resource
