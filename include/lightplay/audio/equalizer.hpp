#pragma once

#include "lightplay/audio/biquad.hpp"

#include <cstddef>
#include <vector>

namespace lightplay::audio {

struct EqBand {
    FilterType type = FilterType::Peaking;
    double frequencyHz = 1000.0;
    double q = 1.0;
    double gainDb = 0.0;
};

// Graphic equalizer: a cascade of biquad sections, one per band.
// Bypassed (or all gains exactly 0 dB) costs one branch per block.
class Equalizer {
public:
    Equalizer(double sampleRateHz, std::size_t channels);

    void setSampleRate(double sampleRateHz);
    void setChannels(std::size_t channels);
    void setBands(const std::vector<EqBand>& bands);
    void setBandGain(std::size_t index, double gainDb);
    void setEnabled(bool enabled) noexcept { enabled_ = enabled; }
    [[nodiscard]] bool enabled() const noexcept { return enabled_; }
    [[nodiscard]] std::size_t bandCount() const noexcept { return bands_.size(); }
    void reset() noexcept;

    void process(float* interleaved, std::size_t frames) noexcept;

    // The classic 10-band layout (31.5 Hz .. 16 kHz), shelf at both ends.
    [[nodiscard]] static std::vector<EqBand> defaultTenBands();

private:
    void rebuild(bool snap);

    double sampleRateHz_;
    std::size_t channels_;
    bool enabled_ = false;
    std::vector<EqBand> bands_;
    std::vector<Biquad> sections_;
};

} // namespace lightplay::audio
