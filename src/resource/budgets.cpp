#include "lightplay/resource/budgets.hpp"
#include <cmath>
#include <limits>
namespace lightplay::resource {
std::size_t lruEvictCount(const std::uint64_t* sizes, std::size_t count,
                          std::uint64_t totalCap, std::size_t maxFiles) noexcept {
    if (sizes == nullptr) return 0;
    // Keep the largest suffix (newest files) satisfying both caps. Work
    // backwards so each candidate size is read at most once. Subtract
    // before adding to check the exact cap without overflowing uint64_t.
    std::size_t firstKept = count;
    std::uint64_t remainingBudget = totalCap;
    while (firstKept > 0 && count - firstKept < maxFiles) {
        const std::uint64_t nextSize = sizes[firstKept - 1];
        if (nextSize > remainingBudget) break;
        remainingBudget -= nextSize;
        --firstKept;
    }
    return firstKept;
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
