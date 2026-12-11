#include "lightplay/audio/limiter.hpp"

#include <algorithm>
#include <cmath>

namespace lightplay::audio {
namespace {

double dbToLinear(double db) noexcept { return std::pow(10.0, db / 20.0); }

// Catmull-Rom cubic interpolation peak between p1 and p2 (with neighbours
// p0, p3), evaluated EXACTLY: endpoints plus derivative roots in (0,1).
// Sampling at 4 phases under-read the true cubic maximum by up to ~3%
// (round-2 violent test at -60 dB ceiling); exact evaluation costs a
// quadratic solve only on segments already near the ceiling.
double interpolatedPeak(double p0, double p1, double p2, double p3) noexcept {
    // v(t) = a t^3 + b t^2 + c t + d
    const double a = 0.5 * (-p0 + 3.0 * p1 - 3.0 * p2 + p3);
    const double b = 0.5 * (2.0 * p0 - 5.0 * p1 + 4.0 * p2 - p3);
    const double c = 0.5 * (-p0 + p2);
    const double d = p1;
    double peak = std::max(std::abs(p1), std::abs(p2));
    const auto eval = [&](double t) {
        peak = std::max(peak, std::abs(((a * t + b) * t + c) * t + d));
    };
    // Derivative 3a t^2 + 2b t + c = 0.
    const double qa = 3.0 * a, qb = 2.0 * b, qc = c;
    if (std::abs(qa) < 1e-18) {
        if (std::abs(qb) > 1e-18) {
            const double t = -qc / qb;
            if (t > 0.0 && t < 1.0) eval(t);
        }
    } else {
        const double disc = qb * qb - 4.0 * qa * qc;
        if (disc >= 0.0) {
            const double root = std::sqrt(disc);
            for (double t : {(-qb - root) / (2.0 * qa), (-qb + root) / (2.0 * qa)})
                if (t > 0.0 && t < 1.0) eval(t);
        }
    }
    return peak;
}

} // namespace

TruePeakLimiter::TruePeakLimiter(const Config& config) { setConfig(config); }

namespace {
double sane(double v, double fallback, double lo, double hi) noexcept {
    return std::isfinite(v) ? std::clamp(v, lo, hi) : fallback;
}
}  // namespace

void TruePeakLimiter::setConfig(const Config& config) {
    config_ = config;
    // Hostile/impossible config (round-2 violent tests): never UB, never
    // a giant delay-line allocation, never a NaN ceiling that silently
    // disables the guarantee.
    config_.sampleRateHz = sane(config_.sampleRateHz, 48000.0, 1000.0, 384000.0);
    config_.channels = std::clamp<std::size_t>(config_.channels, 1, 32);
    config_.ceilingDb = sane(config_.ceilingDb, -6.0, -80.0, 0.0);
    config_.marginDb = sane(config_.marginDb, 0.7, 0.0, 12.0);
    config_.lookAheadMs = sane(config_.lookAheadMs, 5.0, 0.0, 100.0);
    config_.releaseMs = sane(config_.releaseMs, 120.0, 1.0, 5000.0);
    delayFrames_ = static_cast<std::size_t>(
        std::max(4.0, std::round(config_.lookAheadMs * config_.sampleRateHz / 1000.0)));
    delayLine_.assign(delayFrames_ * config_.channels, 0.0f);
    requiredGainLine_.assign(delayFrames_, 1.0);
    history_.assign(3 * config_.channels, 0.0f);
    const double releaseSamples =
        std::max(1.0, config_.releaseMs * config_.sampleRateHz / 1000.0);
    releaseCoeff_ = 1.0 - std::exp(-1.0 / releaseSamples);
    // Attack glide reaches ~98% of the target within the look-ahead window,
    // so the hard cap below almost never has to move audibly.
    attackCoeff_ = 1.0 - std::exp(-4.0 / static_cast<double>(delayFrames_));
    reset();
}

void TruePeakLimiter::setCeilingDb(double ceilingDb) noexcept {
    config_.ceilingDb = sane(ceilingDb, config_.ceilingDb, -80.0, 0.0);
}

double TruePeakLimiter::effectiveCeilingLinear() const noexcept {
    return dbToLinear(config_.ceilingDb - config_.marginDb);
}

double TruePeakLimiter::currentGainDb() const noexcept {
    return gain_ > 0.0 ? 20.0 * std::log10(gain_) : -120.0;
}

void TruePeakLimiter::reset() noexcept {
    std::fill(delayLine_.begin(), delayLine_.end(), 0.0f);
    std::fill(requiredGainLine_.begin(), requiredGainLine_.end(), 1.0);
    std::fill(history_.begin(), history_.end(), 0.0f);
    delayPos_ = 0;
    windowMin_.clear();
    frameCounter_ = 0;
    gain_ = 1.0;
}

double TruePeakLimiter::segmentPeak(const float* incoming) const noexcept {
    // Segment history_[1] -> history_[2], neighbours history_[0] and the
    // incoming frame. Exact Catmull-Rom evaluation: the earlier
    // neighbour approximation under-read patterns like (-,+,+,-) whose
    // cubic overshoot reaches 1.25x (+1.94 dB) and broke the ceiling on
    // full-scale noise (harsh stress test, 2026-12-11).
    const std::size_t channels = config_.channels;
    double peak = 0.0;
    for (std::size_t ch = 0; ch < channels; ++ch) {
        peak = std::max(peak, interpolatedPeak(history_[ch],
                                               history_[channels + ch],
                                               history_[2 * channels + ch],
                                               incoming[ch]));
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

        // 0) Sanitise: a NaN/Inf sample (corrupt decode) must never reach
        //    the output or poison the gain trajectory.
        double samplePeak = 0.0;
        for (std::size_t ch = 0; ch < channels; ++ch) {
            if (!std::isfinite(in[ch])) {
                in[ch] = 0.0f;
            }
            samplePeak = std::max(samplePeak, static_cast<double>(std::abs(in[ch])));
        }

        // 1) Analyse the incoming frame (look-ahead side). The segment
        //    f-2 -> f-1 can now be evaluated exactly (all four cubic
        //    neighbours known) and still has ~look-ahead minus 2 frames
        //    before it is emitted. Its required gain is stored on both
        //    frames it touches, so the hard cap at emit time covers
        //    inter-sample peaks, not just sample peaks. Skipped when the
        //    worst possible cubic overshoot (1.25x) cannot reach the
        //    ceiling - the common quiet-dialogue case costs nothing.
        double requiredGain = samplePeak > ceiling ? ceiling / samplePeak : 1.0;
        if (frameCounter_ >= 2) {
            double historyPeak = samplePeak;
            for (float v : history_) {
                historyPeak = std::max(historyPeak, static_cast<double>(std::abs(v)));
            }
            if (historyPeak * 1.25 > ceiling) {
                const double segPeak = segmentPeak(in);
                if (segPeak > ceiling) {
                    const double segGain = ceiling / segPeak;
                    requiredGain = std::min(requiredGain, segGain);
                    const std::size_t posPrev1 =
                        (delayPos_ + delayFrames_ - 1) % delayFrames_;
                    const std::size_t posPrev2 =
                        (delayPos_ + delayFrames_ - 2) % delayFrames_;
                    requiredGainLine_[posPrev1] =
                        std::min(requiredGainLine_[posPrev1], segGain);
                    requiredGainLine_[posPrev2] =
                        std::min(requiredGainLine_[posPrev2], segGain);
                }
            }
        }
        pushRequiredGain(requiredGain, frameCounter_);
        const double windowTarget =
            windowMin_.empty() ? 1.0 : windowMin_.front().second;

        // 2) Gain trajectory: glide down toward the window target during
        //    the look-ahead, release slowly upward.
        if (windowTarget < gain_) {
            gain_ += (windowTarget - gain_) * attackCoeff_;
        } else {
            gain_ += (windowTarget - gain_) * releaseCoeff_;
        }

        // 3) Emit the delayed frame. Hard cap: never above the gain this
        //    frame itself requires (sample peak AND both inter-sample
        //    segments touching it, stored in requiredGainLine_).
        float* delayed = &delayLine_[delayPos_ * channels];
        double delayedPeak = 0.0;
        for (std::size_t ch = 0; ch < channels; ++ch) {
            delayedPeak = std::max(delayedPeak,
                                   static_cast<double>(std::abs(delayed[ch])));
        }
        double hardCap = delayedPeak > ceiling ? ceiling / delayedPeak : 1.0;
        hardCap = std::min(hardCap, requiredGainLine_[delayPos_]);
        const double appliedGain = std::min(gain_, hardCap);
        if (appliedGain < gain_) {
            gain_ = appliedGain;
        }

        // 4) Per channel (any channel count): emit delayed*gain, store the
        //    sanitised incoming frame and its required gain in the ring.
        for (std::size_t ch = 0; ch < channels; ++ch) {
            const float out = static_cast<float>(delayed[ch] * appliedGain);
            delayed[ch] = in[ch];
            in[ch] = out;
        }
        requiredGainLine_[delayPos_] = requiredGain;

        // 5) Shift input history (f-3, f-2, f-1) for segment evaluation.
        //    `in` now holds output, so read the stored copy in the ring.
        for (std::size_t ch = 0; ch < channels; ++ch) {
            history_[ch] = history_[channels + ch];
            history_[channels + ch] = history_[2 * channels + ch];
            history_[2 * channels + ch] = delayed[ch];
        }
        delayPos_ = (delayPos_ + 1) % delayFrames_;
        ++frameCounter_;
    }
}

} // namespace lightplay::audio
