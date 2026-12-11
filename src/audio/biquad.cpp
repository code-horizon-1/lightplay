#include "lightplay/audio/biquad.hpp"

#include <algorithm>
#include <cmath>

namespace lightplay::audio {
namespace {
constexpr double kPi = 3.14159265358979323846;
}

BiquadCoefficients designBiquad(FilterType type, double sampleRateHz, double frequencyHz,
                                double q, double gainDb) noexcept {
    if (!std::isfinite(sampleRateHz) || !std::isfinite(frequencyHz) ||
        !std::isfinite(q) || !std::isfinite(gainDb) ||
        !(sampleRateHz > 0.0) || !(frequencyHz > 0.0) ||
        frequencyHz >= sampleRateHz * 0.5 || !(q > 0.0)) {
        return {};
    }
    q = std::clamp(q, 0.01, 100.0);
    gainDb = std::clamp(gainDb, -60.0, 60.0);
    if (gainDb == 0.0 && type != FilterType::LowPass &&
        type != FilterType::HighPass) {
        return {};  // exact identity: flat EQ bands cost nothing
    }
    const double w0 = 2.0 * kPi * frequencyHz / sampleRateHz;
    const double cosW0 = std::cos(w0);
    const double sinW0 = std::sin(w0);
    const double alpha = sinW0 / (2.0 * q);
    const double a = std::pow(10.0, gainDb / 40.0);  // shelf/peaking amplitude

    double b0 = 1.0, b1 = 0.0, b2 = 0.0, a0 = 1.0, a1 = 0.0, a2 = 0.0;
    switch (type) {
    case FilterType::Peaking:
        b0 = 1.0 + alpha * a;
        b1 = -2.0 * cosW0;
        b2 = 1.0 - alpha * a;
        a0 = 1.0 + alpha / a;
        a1 = -2.0 * cosW0;
        a2 = 1.0 - alpha / a;
        break;
    case FilterType::LowShelf: {
        const double twoSqrtAAlpha = 2.0 * std::sqrt(a) * alpha;
        b0 = a * ((a + 1.0) - (a - 1.0) * cosW0 + twoSqrtAAlpha);
        b1 = 2.0 * a * ((a - 1.0) - (a + 1.0) * cosW0);
        b2 = a * ((a + 1.0) - (a - 1.0) * cosW0 - twoSqrtAAlpha);
        a0 = (a + 1.0) + (a - 1.0) * cosW0 + twoSqrtAAlpha;
        a1 = -2.0 * ((a - 1.0) + (a + 1.0) * cosW0);
        a2 = (a + 1.0) + (a - 1.0) * cosW0 - twoSqrtAAlpha;
        break;
    }
    case FilterType::HighShelf: {
        const double twoSqrtAAlpha = 2.0 * std::sqrt(a) * alpha;
        b0 = a * ((a + 1.0) + (a - 1.0) * cosW0 + twoSqrtAAlpha);
        b1 = -2.0 * a * ((a - 1.0) + (a + 1.0) * cosW0);
        b2 = a * ((a + 1.0) + (a - 1.0) * cosW0 - twoSqrtAAlpha);
        a0 = (a + 1.0) - (a - 1.0) * cosW0 + twoSqrtAAlpha;
        a1 = 2.0 * ((a - 1.0) - (a + 1.0) * cosW0);
        a2 = (a + 1.0) - (a - 1.0) * cosW0 - twoSqrtAAlpha;
        break;
    }
    case FilterType::LowPass:
        b0 = (1.0 - cosW0) * 0.5;
        b1 = 1.0 - cosW0;
        b2 = (1.0 - cosW0) * 0.5;
        a0 = 1.0 + alpha;
        a1 = -2.0 * cosW0;
        a2 = 1.0 - alpha;
        break;
    case FilterType::HighPass:
        b0 = (1.0 + cosW0) * 0.5;
        b1 = -(1.0 + cosW0);
        b2 = (1.0 + cosW0) * 0.5;
        a0 = 1.0 + alpha;
        a1 = -2.0 * cosW0;
        a2 = 1.0 - alpha;
        break;
    }
    return {b0 / a0, b1 / a0, b2 / a0, a1 / a0, a2 / a0};
}

double magnitudeDb(const BiquadCoefficients& c, double sampleRateHz,
                   double frequencyHz) noexcept {
    if (!std::isfinite(sampleRateHz) || !std::isfinite(frequencyHz) ||
        !std::isfinite(c.b0 + c.b1 + c.b2 + c.a1 + c.a2) ||
        !(sampleRateHz > 0.0) || frequencyHz < 0.0 ||
        frequencyHz >= sampleRateHz * 0.5) {
        return 0.0;
    }
    const double w = 2.0 * kPi * frequencyHz / sampleRateHz;
    const double cosW = std::cos(w);
    const double cos2W = std::cos(2.0 * w);
    const double sinW = std::sin(w);
    const double sin2W = std::sin(2.0 * w);
    const double numRe = c.b0 + c.b1 * cosW + c.b2 * cos2W;
    const double numIm = -(c.b1 * sinW + c.b2 * sin2W);
    const double denRe = 1.0 + c.a1 * cosW + c.a2 * cos2W;
    const double denIm = -(c.a1 * sinW + c.a2 * sin2W);
    const double num = numRe * numRe + numIm * numIm;
    const double den = denRe * denRe + denIm * denIm;
    if (!(den > 0.0) || !std::isfinite(num / den)) {
        return 0.0;
    }
    return std::clamp(10.0 * std::log10(num / den), -200.0, 200.0);
}

Biquad::Biquad(std::size_t channels) : channels_(channels), state_(channels) {}

void Biquad::setChannels(std::size_t channels) {
    channels_ = channels;
    state_.assign(channels, State{});
}

void Biquad::setTargetCoefficients(const BiquadCoefficients& target) noexcept {
    const auto sane = [](double v, double fallback) {
        return std::isfinite(v) ? std::clamp(v, -100.0, 100.0) : fallback;
    };
    target_ = {sane(target.b0, 1.0), sane(target.b1, 0.0), sane(target.b2, 0.0),
               sane(target.a1, 0.0), sane(target.a2, 0.0)};
}

void Biquad::snapToTarget() noexcept { live_ = target_; }

void Biquad::reset() noexcept {
    std::fill(state_.begin(), state_.end(), State{});
}

void Biquad::process(float* interleaved, std::size_t frames) noexcept {
    if (interleaved == nullptr || channels_ == 0) {
        return;
    }
    const auto isIdentity = [](const BiquadCoefficients& c) {
        return c.b0 == 1.0 && c.b1 == 0.0 && c.b2 == 0.0 && c.a1 == 0.0 &&
               c.a2 == 0.0;
    };
    // Flat band (the common case: most EQ bands at 0 dB) is O(channels),
    // not a full filter pass: only the last two frames are needed to keep
    // state in sync so enabling the band later does not click. Non-finite
    // samples are sanitised by the ceiling limiter, always last in chain.
    if (isIdentity(live_) && isIdentity(target_)) {
        if (frames >= 2) {
            for (std::size_t ch = 0; ch < channels_; ++ch) {
                State& st = state_[ch];
                const double x1 = interleaved[(frames - 1) * channels_ + ch];
                const double x2 = interleaved[(frames - 2) * channels_ + ch];
                st.x1 = std::isfinite(x1) ? x1 : 0.0;
                st.x2 = std::isfinite(x2) ? x2 : 0.0;
                st.y1 = st.x1;
                st.y2 = st.x2;
            }
        }
        return;
    }
    const double smooth = (std::isfinite(smoothingSamples_) && smoothingSamples_ > 0.0)
                              ? 1.0 - std::exp(-1.0 / std::min(smoothingSamples_, 1e7))
                              : 1.0;
    // Glide live coefficients toward the target (zipper guard), snapping
    // once close: an asymptotic glide never reaches exact equality, so
    // without the snap every frame paid glide math forever (harsh perf
    // test, 2026-12-11). Settling takes ~8 time constants (~2048 samples
    // at the default), inaudible and one-off per slider move.
    std::size_t glideFrames = 0;
    if (!(live_.b0 == target_.b0 && live_.b1 == target_.b1 &&
          live_.b2 == target_.b2 && live_.a1 == target_.a1 &&
          live_.a2 == target_.a2)) {
        const double maxDiff =
            std::max({std::abs(target_.b0 - live_.b0),
                      std::abs(target_.b1 - live_.b1),
                      std::abs(target_.b2 - live_.b2),
                      std::abs(target_.a1 - live_.a1),
                      std::abs(target_.a2 - live_.a2)});
        if (maxDiff < 1e-9 || smooth >= 1.0) {
            live_ = target_;
        } else {
            const double framesToSettle =
                std::log(1e-9 / maxDiff) / std::log(1.0 - smooth);
            // Chunk-boundary invisibility: only snap when the settle
            // point falls inside THIS block. Clamping to `frames` and
            // then snapping made small blocks settle instantly while
            // one big block glided (round-2 violent test).
            glideFrames = framesToSettle <= static_cast<double>(frames)
                ? static_cast<std::size_t>(std::max(1.0, framesToSettle))
                : frames + 1;  // glide whole block, do not snap yet
        }
    }
    const std::size_t glideEnd = std::min(glideFrames, frames);
    std::size_t frame = 0;
    for (; frame < glideEnd; ++frame) {
        live_.b0 += (target_.b0 - live_.b0) * smooth;
        live_.b1 += (target_.b1 - live_.b1) * smooth;
        live_.b2 += (target_.b2 - live_.b2) * smooth;
        live_.a1 += (target_.a1 - live_.a1) * smooth;
        live_.a2 += (target_.a2 - live_.a2) * smooth;
        for (std::size_t ch = 0; ch < channels_; ++ch) {
            State& s = state_[ch];
            double x = interleaved[frame * channels_ + ch];
            if (!std::isfinite(x)) {
                x = 0.0;
            }
            double y = live_.b0 * x + live_.b1 * s.x1 + live_.b2 * s.x2 -
                       live_.a1 * s.y1 - live_.a2 * s.y2;
            if (!std::isfinite(y)) {
                y = 0.0;
                s = State{};
            }
            s.x2 = s.x1;
            s.x1 = x;
            s.y2 = s.y1;
            s.y1 = y;
            interleaved[frame * channels_ + ch] = static_cast<float>(y);
        }
    }
    if (glideEnd > 0 && glideEnd >= glideFrames) {
        live_ = target_;  // snapped: remaining frames use exact target
    }
    // Settled fast path: hoisted coefficients and state, no per-frame
    // branching beyond the finite checks.
    const double b0 = live_.b0, b1 = live_.b1, b2 = live_.b2;
    const double a1 = live_.a1, a2 = live_.a2;
    if (channels_ == 2) {
        State s0 = state_[0];
        State s1 = state_[1];
        for (; frame < frames; ++frame) {
            float* in = interleaved + frame * 2;
            double x0 = in[0];
            double x1 = in[1];
            if (!std::isfinite(x0)) x0 = 0.0;
            if (!std::isfinite(x1)) x1 = 0.0;
            double y0 = b0 * x0 + b1 * s0.x1 + b2 * s0.x2 - a1 * s0.y1 - a2 * s0.y2;
            double y1 = b0 * x1 + b1 * s1.x1 + b2 * s1.x2 - a1 * s1.y1 - a2 * s1.y2;
            if (!std::isfinite(y0)) { y0 = 0.0; s0 = State{}; }
            if (!std::isfinite(y1)) { y1 = 0.0; s1 = State{}; }
            s0.x2 = s0.x1; s0.x1 = x0; s0.y2 = s0.y1; s0.y1 = y0;
            s1.x2 = s1.x1; s1.x1 = x1; s1.y2 = s1.y1; s1.y1 = y1;
            in[0] = static_cast<float>(y0);
            in[1] = static_cast<float>(y1);
        }
        state_[0] = s0;
        state_[1] = s1;
        return;
    }
    for (; frame < frames; ++frame) {
        for (std::size_t ch = 0; ch < channels_; ++ch) {
            State& s = state_[ch];
            double x = interleaved[frame * channels_ + ch];
            if (!std::isfinite(x)) {
                x = 0.0;  // corrupt sample must not poison IIR state forever
            }
            double y = b0 * x + b1 * s.x1 + b2 * s.x2 - a1 * s.y1 - a2 * s.y2;
            if (!std::isfinite(y)) {
                y = 0.0;
                s = State{};
            }
            s.x2 = s.x1;
            s.x1 = x;
            s.y2 = s.y1;
            s.y1 = y;
            interleaved[frame * channels_ + ch] = static_cast<float>(y);
        }
    }
}

} // namespace lightplay::audio
