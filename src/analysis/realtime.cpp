#include "lightplay/analysis/realtime.hpp"

#include <algorithm>
#include <cmath>

namespace lightplay::analysis {
namespace {
constexpr double kHopSeconds = 0.010;  // 10 ms bins, gunshot peak kept
double sane(double v, double fallback, double lo, double hi) noexcept {
    return std::isfinite(v) ? std::clamp(v, lo, hi) : fallback;
}
RealtimeConfig saneConfig(RealtimeConfig c) noexcept {
    c.sampleRateHz = sane(c.sampleRateHz, 48000.0, 1000.0, 384000.0);
    c.channels = std::clamp<std::size_t>(c.channels, 1, 64);
    c.ceilingDb = sane(c.ceilingDb, -12.0, -80.0, 0.0);
    c.lookAheadSeconds = sane(c.lookAheadSeconds, 2.0, 0.0, 30.0);
    c.preDuckSeconds = sane(c.preDuckSeconds, 0.25, 0.0, c.lookAheadSeconds);
    c.postHoldSeconds = sane(c.postHoldSeconds, 0.35, 0.0, 10.0);
    c.windowSeconds = sane(c.windowSeconds, 30.0, 1.0, 300.0);
    return c;
}
}

void RealtimePlanner::reset() noexcept {
    bins_.clear();
    nextStart_ = -1.0;
    analysedUntil_ = 0.0;
    framesInBin_ = 0;
    binPeak_ = 0.0f;
}

void RealtimePlanner::addChunk(const float* interleaved, std::size_t frames,
                               double startSeconds) {
    if (interleaved == nullptr || frames == 0 || config_.channels == 0 ||
        config_.channels > 64 || !std::isfinite(config_.sampleRateHz) ||
        config_.sampleRateHz < 1000.0 || config_.sampleRateHz > 384000.0 ||
        !std::isfinite(startSeconds)) {
        return;
    }
    const RealtimeConfig cfg = saneConfig(config_);
    if (nextStart_ < 0.0 || std::abs(startSeconds - nextStart_) > 0.05) {
        reset();  // seek / discontinuity: never mix timelines
        binStart_ = startSeconds;
    }
    const std::size_t framesPerBin = std::max<std::size_t>(
        1, static_cast<std::size_t>(std::llround(kHopSeconds * cfg.sampleRateHz)));
    for (std::size_t f = 0; f < frames; ++f) {
        for (std::size_t c = 0; c < cfg.channels; ++c) {
            const float v = interleaved[f * cfg.channels + c];
            if (std::isfinite(v)) {
                binPeak_ = std::max(binPeak_, std::abs(v));
            }
        }
        if (++framesInBin_ >= framesPerBin) {
            bins_.push_back(Bin{binStart_, binPeak_});
            binStart_ += kHopSeconds;
            framesInBin_ = 0;
            binPeak_ = 0.0f;
            // Bounded ring: drop bins older than the window behind the
            // newest analysed time.
            const double cutoff = binStart_ - cfg.windowSeconds;
            while (!bins_.empty() && bins_.front().startSeconds < cutoff) {
                bins_.pop_front();
            }
        }
    }
    nextStart_ = startSeconds +
                 static_cast<double>(frames) / cfg.sampleRateHz;
    analysedUntil_ = nextStart_;
}

double RealtimePlanner::gainDbAt(double positionSeconds) const {
    if (!std::isfinite(positionSeconds) || bins_.empty()) {
        return 0.0;
    }
    const RealtimeConfig cfg = saneConfig(config_);
    const double ceilingLinear = std::pow(10.0, cfg.ceilingDb / 20.0);
    double gainDb = 0.0;
    for (const Bin& bin : bins_) {
        const double binEnd = bin.startSeconds + kHopSeconds;
        if (binEnd + cfg.postHoldSeconds < positionSeconds) {
            continue;  // already past, hold expired
        }
        if (bin.startSeconds > positionSeconds + cfg.lookAheadSeconds) {
            break;  // beyond look-ahead (bins are time-ordered)
        }
        if (bin.peak <= ceilingLinear || bin.peak <= 0.0f) {
            continue;
        }
        const double requiredDb =
            20.0 * std::log10(ceilingLinear / bin.peak);  // negative
        // Ramp factor: 0 at lookAhead before the bin, 1 from
        // preDuck before it through postHold after it, then release.
        double factor = 1.0;
        const double untilBin = bin.startSeconds - positionSeconds;
        if (untilBin > cfg.preDuckSeconds) {
            const double span =
                std::max(0.01, cfg.lookAheadSeconds - cfg.preDuckSeconds);
            factor = std::clamp(1.0 - (untilBin - cfg.preDuckSeconds) / span,
                                0.0, 1.0);
            factor = factor * factor * (3.0 - 2.0 * factor);  // smoothstep
        }
        gainDb = std::min(gainDb, requiredDb * factor);
    }
    return std::clamp(gainDb, -60.0, 0.0);  // pure gain, never boost
}

std::size_t RealtimePlanner::stateBytes() const noexcept {
    return bins_.size() * sizeof(Bin) + sizeof(*this);
}

} // namespace lightplay::analysis
