#include "lightplay/audio/biquad.hpp"

#include <algorithm>
#include <cmath>

namespace lightplay::audio {
namespace {
constexpr double kPi = 3.14159265358979323846;
}

BiquadCoefficients designBiquad(FilterType type, double sampleRateHz, double frequencyHz,
                                double q, double gainDb) noexcept {
    if (!(sampleRateHz > 0.0) || !(frequencyHz > 0.0) ||
        frequencyHz >= sampleRateHz * 0.5 || !(q > 0.0)) {
        return {};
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
    if (!(sampleRateHz > 0.0) || frequencyHz < 0.0 ||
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
    if (den <= 0.0) {
        return 0.0;
    }
    return 10.0 * std::log10(num / den);
}

Biquad::Biquad(std::size_t channels) : channels_(channels), state_(channels) {}

void Biquad::setChannels(std::size_t channels) {
    channels_ = channels;
    state_.assign(channels, State{});
}

void Biquad::setTargetCoefficients(const BiquadCoefficients& target) noexcept {
    target_ = target;
}

void Biquad::snapToTarget() noexcept { live_ = target_; }

void Biquad::reset() noexcept {
    std::fill(state_.begin(), state_.end(), State{});
}

void Biquad::process(float* interleaved, std::size_t frames) noexcept {
    if (interleaved == nullptr || channels_ == 0) {
        return;
    }
    const double smooth = smoothingSamples_ > 0.0
                              ? 1.0 - std::exp(-1.0 / smoothingSamples_)
                              : 1.0;
    for (std::size_t frame = 0; frame < frames; ++frame) {
        // Glide live coefficients toward the target (zipper-noise guard).
        live_.b0 += (target_.b0 - live_.b0) * smooth;
        live_.b1 += (target_.b1 - live_.b1) * smooth;
        live_.b2 += (target_.b2 - live_.b2) * smooth;
        live_.a1 += (target_.a1 - live_.a1) * smooth;
        live_.a2 += (target_.a2 - live_.a2) * smooth;
        for (std::size_t ch = 0; ch < channels_; ++ch) {
            State& s = state_[ch];
            const double x = interleaved[frame * channels_ + ch];
            const double y = live_.b0 * x + live_.b1 * s.x1 + live_.b2 * s.x2 -
                             live_.a1 * s.y1 - live_.a2 * s.y2;
            s.x2 = s.x1;
            s.x1 = x;
            s.y2 = s.y1;
            s.y1 = y;
            interleaved[frame * channels_ + ch] = static_cast<float>(y);
        }
    }
}

} // namespace lightplay::audio
