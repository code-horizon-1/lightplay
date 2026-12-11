#pragma once

// Biquad filter design following the RBJ Audio EQ Cookbook
// (Robert Bristow-Johnson, public-domain formulas, widely republished).
// Clean-room implementation for LightPlay; no third-party code copied.

#include <cstddef>
#include <vector>

namespace lightplay::audio {

enum class FilterType {
    Peaking,
    LowShelf,
    HighShelf,
    LowPass,
    HighPass,
};

struct BiquadCoefficients {
    double b0 = 1.0;
    double b1 = 0.0;
    double b2 = 0.0;
    double a1 = 0.0;
    double a2 = 0.0;
};

// Design one biquad section. gainDb is ignored for LowPass/HighPass.
// Returns identity coefficients for invalid parameters (frequency outside
// (0, Nyquist), non-positive Q or sample rate) so a bad UI value can never
// destabilise the audio path.
[[nodiscard]] BiquadCoefficients designBiquad(FilterType type, double sampleRateHz,
                                              double frequencyHz, double q,
                                              double gainDb) noexcept;

// Magnitude response in dB of a coefficient set at one frequency.
// Used by tests and by the EQ curve display; not in the realtime path.
[[nodiscard]] double magnitudeDb(const BiquadCoefficients& c, double sampleRateHz,
                                 double frequencyHz) noexcept;

// One biquad section with per-channel state and click-free coefficient
// smoothing: when the target coefficients change, the live coefficients
// glide toward them with a one-pole smoother instead of jumping, which
// avoids zipper noise when the user drags an EQ slider.
class Biquad {
public:
    explicit Biquad(std::size_t channels = 2);

    void setChannels(std::size_t channels);
    void setTargetCoefficients(const BiquadCoefficients& target) noexcept;
    // Snap live coefficients to the target immediately (init / reset).
    void snapToTarget() noexcept;
    void reset() noexcept;

    // Smoothing time constant in samples; 0 disables smoothing.
    void setSmoothingSamples(double samples) noexcept { smoothingSamples_ = samples; }

    // Process interleaved float samples in place.
    void process(float* interleaved, std::size_t frames) noexcept;

    [[nodiscard]] const BiquadCoefficients& liveCoefficients() const noexcept {
        return live_;
    }

private:
    struct State {
        double x1 = 0.0, x2 = 0.0, y1 = 0.0, y2 = 0.0;
    };

    std::size_t channels_;
    std::vector<State> state_;
    BiquadCoefficients live_{};
    BiquadCoefficients target_{};
    double smoothingSamples_ = 256.0;
};

} // namespace lightplay::audio
