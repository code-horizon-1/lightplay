#pragma once

#include <cstddef>
#include <vector>

namespace lightplay::audio {

// Multichannel -> stereo downmix with dialogue (centre) boost.
// Coefficients follow the ITU-R BS.775 style matrix used by broadcasters:
// centre and surrounds enter at -3 dB, LFE is optional and low by default.
// Output is scaled so a full-scale signal on every input channel cannot
// clip the stereo result.

enum class ChannelLayout {
    Mono,
    Stereo,
    FivePointOne,   // FL FR C LFE SL SR
    SevenPointOne,  // FL FR C LFE BL BR SL SR
};

struct DownmixConfig {
    ChannelLayout layout = ChannelLayout::FivePointOne;
    double centreBoostDb = 0.0;  // user dialogue boost, 0..+12 dB
    double lfeGainDb = -12.0;    // LFE contribution; very low = off
};

[[nodiscard]] std::size_t channelCount(ChannelLayout layout) noexcept;

// Convert interleaved multichannel PCM to interleaved stereo.
// Returns frames*2 samples. Stereo input is copied (centre boost n/a).
[[nodiscard]] std::vector<float> downmixToStereo(const float* interleaved,
                                                 std::size_t frames,
                                                 const DownmixConfig& config);

} // namespace lightplay::audio
