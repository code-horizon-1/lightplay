#pragma once

#include "lightplay/audio/equalizer.hpp"
#include "lightplay/audio/limiter.hpp"
#include "lightplay/audio/loudness.hpp"

#include <cstddef>
#include <utility>

namespace lightplay::audio {

// The engine-independent audio chain, in order:
//   EQ -> levelling/ducking gain curve -> true-peak ceiling limiter (last)
// The ceiling limiter is ALWAYS last and nothing may follow it; that
// ordering is the never-exceed guarantee. Each stage has its own toggle
// (user requirement: ceiling and FxSound-style features are separate
// options); a disabled stage costs one branch per block.
class AudioChain {
public:
    struct Config {
        double sampleRateHz = 48000.0;
        std::size_t channels = 2;
    };

    explicit AudioChain(const Config& config);

    Equalizer& equalizer() noexcept { return eq_; }
    TruePeakLimiter& ceiling() noexcept { return limiter_; }

    void setLevellingEnabled(bool enabled) noexcept { levellingEnabled_ = enabled; }
    [[nodiscard]] bool levellingEnabled() const noexcept { return levellingEnabled_; }
    void setGainCurve(GainCurve curve) { gainCurve_ = std::move(curve); }
    void setMediaTimeSeconds(double t) noexcept { mediaTimeSeconds_ = t; }

    // Process one block in place; media time advances by the block length.
    void process(float* interleaved, std::size_t frames) noexcept;

private:
    Config config_;
    Equalizer eq_;
    TruePeakLimiter limiter_;
    GainCurve gainCurve_;
    bool levellingEnabled_ = false;
    double mediaTimeSeconds_ = 0.0;
};

} // namespace lightplay::audio
