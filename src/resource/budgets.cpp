#include "lightplay/resource/budgets.hpp"
#include <cmath>
#include <limits>
namespace lightplay::resource {
std::size_t lruEvictCount(const std::uint64_t* sizes, std::size_t count,
                          std::uint64_t totalCap, std::size_t maxFiles) noexcept {
    if (sizes == nullptr) return 0;
    // Remaining total recomputed saturating each step: subtracting from
    // a saturated total under-counts hostile sizes (max,max,1 vs cap 100
    // must evict all three; round-2 violent test).
    const auto remainingTotal = [&](std::size_t from) {
        std::uint64_t total = 0;
        for (std::size_t i = from; i < count; ++i)
            total = (std::numeric_limits<std::uint64_t>::max() - total < sizes[i])
                        ? std::numeric_limits<std::uint64_t>::max()
                        : total + sizes[i];
        return total;
    };
    std::size_t evict = 0;
    while (evict < count &&
           (remainingTotal(evict) > totalCap || count - evict > maxFiles))
        ++evict;
    return evict;
}
std::uint64_t preAnalysisResidentBytes(double duration, double hopMs) noexcept {
    if (!std::isfinite(duration) || duration <= 0.0 ||
        !std::isfinite(hopMs) || hopMs <= 0.0)
        return 0;
    const double estimate = duration * 1000.0 / hopMs * 4.0 +
                            duration * 50.0 * 16.0 + duration * 100.0 * 8.0;
    if (!(estimate < 1.8e19)) {
        return std::numeric_limits<std::uint64_t>::max();  // saturate
    }
    return static_cast<std::uint64_t>(estimate);
}
}  // namespace lightplay::resource
