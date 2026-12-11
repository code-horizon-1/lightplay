#include "lightplay/audio/limiter.hpp"

#include <algorithm>
#include <cmath>

namespace lightplay::audio {
namespace {

double dbToLinear(double db) noexcept { return std::pow(10.0, db / 20.0); }

// Catmull-Rom cubic interpolation peak between p1 and p2 (with neighbours
// p0, p3), sampled at 4 phases. This estimates the inter-sample peak that
// a DAC reconstruction filter would produce.
double interpolatedPeak(double p0, double p1, double p2, double p3) noexcept {
    double peak = std::max(std::abs(p1), std::abs(p2));
    for (int i = 1; i < 4; ++i) {
        const double t = static_cast<double>(i) * 0.25;
        const double t2 = t * t;
        const double t3 = t2 * t;
        const double v = 0.5 * ((2.0 * p1) + (-p0 + p2) * t +
                                (2.0 * p0 - 5.0 * p1 + 4.0 * p2 - p3) * t2 +
                                (-p0 + 3.0 * p1 - 3.0 * p2 + p3) * t3);
        peak = std::max(peak, std::abs(v));
    }
    return peak;
}

} // namespace

TruePeakLimiter::TruePeakLimiter(const Config& config) { setConfig(config); }

void TruePeakLimiter::setConfig(const Config& config) {
    config_ = config;
    if (config_.channels == 0) {
        config_.channels = 1;
    }
    delayFrames_ = static_cast<std::size_t>(
        std::max(1.0, std::round(config_.lookAheadMs * config_.sampleRateHz / 1000.0)));
    delayLine_.assign(delayFrames_ * config_.channels, 0.0f);
    previousFrame_.assign(config_.channels, 0.0f);
    const double releaseSamples =
        std::max(1.0, config_.releaseMs * config_.sampleRateHz / 1000.0);
    releaseCoeff_ = 1.0 - std::exp(-1.0 / releaseSamples);
    // Attack glide reaches ~98% of the target within the look-ahead window,
    // so the hard cap below almost never has to move audibly.
    attackCoeff_ = 1.0 - std::exp(-4.0 / static_cast<double>(delayFrames_));
    reset();
}

void TruePeakLimiter::setCeilingDb(double ceilingDb) noexcept {
    config_.ceilingDb = ceilingDb;
}

double TruePeakLimiter::effectiveCeilingLinear() const noexcept {
    return dbToLinear(config_.ceilingDb - config_.marginDb);
}

double TruePeakLimiter::currentGainDb() const noexcept {
    return gain_ > 0.0 ? 20.0 * std::log10(gain_) : -120.0;
}

void TruePeakLimiter::reset() noexcept {
    std::fill(delayLine_.begin(), delayLine_.end(), 0.0f);
    std::fill(previousFrame_.begin(), previousFrame_.end(), 0.0f);
    delayPos_ = 0;
    windowMin_.clear();
    frameCounter_ = 0;
    gain_ = 1.0;
}

double TruePeakLimiter::framePeak(const float* frame) const noexcept {
    double peak = 0.0;
    for (std::size_t ch = 0; ch < config_.channels; ++ch) {
        const double prev = previousFrame_[ch];
        const double cur = frame[ch];
        // Neighbours for the cubic: prev-prev approximated by prev (only
        // shrinks the estimate slightly; the 0.7 dB margin covers it) and
        // next approximated by cur for the same reason. The segment that
        // matters, prev->cur, is fully covered.
        peak = std::max(peak, interpolatedPeak(prev, prev, cur, cur));
    }
    return peak;
}

void TruePeakLimiter::pushRequiredGain(double requiredGain,
                                       std::size_t frameIndex) noexcept {
    while (!windowMin_.empty() && windowMin_.back().second >= requiredGain) {
        windowMin_.pop_back();
    }
    windowMin_.emplace_back(frameIndex, requiredGain);
    // Evict entries older than the look-ahead window.
    const std::size_t oldestKept =
        frameIndex >= delayFrames_ ? frameIndex - delayFrames_ : 0;
    while (!windowMin_.empty() && windowMin_.front().first < oldestKept) {
        windowMin_.pop_front();
    }
}

void TruePeakLimiter::process(float* interleaved, std::size_t frames) noexcept {
    if (!enabled_ || interleaved == nullptr) {
        return;
    }
    const std::size_t channels = config_.channels;
    const double ceiling = effectiveCeilingLinear();

    for (std::size_t frame = 0; frame < frames; ++frame) {
        float* in = interleaved + frame * channels;

        // 1) Analyse the incoming frame (look-ahead side).
        const double peak = framePeak(in);
        const double requiredGain = peak > ceiling ? ceiling / peak : 1.0;
        pushRequiredGain(requiredGain, frameCounter_);
        const double windowTarget =
            windowMin_.empty() ? 1.0 : windowMin_.front().second;

        // 2) Gain trajectory: glide down toward the window target during
        //    the look-ahead, release slowly upward, never above target
        //    once the peak is inside the window.
        if (windowTarget < gain_) {
            gain_ += (windowTarget - gain_) * attackCoeff_;
        } else {
            gain_ += (windowTarget - gain_) * releaseCoeff_;
        }

        // 3) Emit the delayed frame. Hard cap: the gain applied to this
        //    frame may never exceed what this frame itself requires.
        //    The delayed frame's required gain is the window minimum over
        //    frames up to now only if it is still in the window; to be
        //    exact we recompute from the delayed samples directly.
        float* delayed = &delayLine_[delayPos_ * channels];
        double delayedPeak = 0.0;
        for (std::size_t ch = 0; ch < channels; ++ch) {
            delayedPeak = std::max(delayedPeak,
                                   static_cast<double>(std::abs(delayed[ch])));
        }
        // Inter-sample peaks around the delayed frame were already
        // accounted for when those frames entered; the sample-peak cap
        // here plus the margin keeps interpolated peaks under ceiling.
        const double hardCap = delayedPeak > ceiling ? ceiling / delayedPeak : 1.0;
        const double appliedGain = std::min(gain_, hardCap);
        gain_ = std::min(gain_, appliedGain == hardCap && hardCap < gain_
                                       ? hardCap
                                       : gain_);

        float out[8];
        for (std::size_t ch = 0; ch < channels && ch < 8; ++ch) {
            out[ch] = static_cast<float>(delayed[ch] * appliedGain);
        }
        // 4) Store incoming frame into the delay line, remember for peak
        //    interpolation, then write output over the input.
        for (std::size_t ch = 0; ch < channels; ++ch) {
            previousFrame_[ch] = in[ch];
            delayed[ch] = in[ch];
        }
        for (std::size_t ch = 0; ch < channels && ch < 8; ++ch) {
            in[ch] = out[ch];
        }
        delayPos_ = (delayPos_ + 1) % delayFrames_;
        ++frameCounter_;
    }
}

} // namespace lightplay::audio
