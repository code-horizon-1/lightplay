#include "lightplay/audio/downmix.hpp"

#include <cmath>

namespace lightplay::audio {
namespace {
double dbToLinear(double db) noexcept { return std::pow(10.0, db / 20.0); }
} // namespace

std::size_t channelCount(ChannelLayout layout) noexcept {
    switch (layout) {
    case ChannelLayout::Mono: return 1;
    case ChannelLayout::Stereo: return 2;
    case ChannelLayout::FivePointOne: return 6;
    case ChannelLayout::SevenPointOne: return 8;
    }
    return 2;
}

std::vector<float> downmixToStereo(const float* interleaved, std::size_t frames,
                                   const DownmixConfig& config) {
    std::vector<float> out(frames * 2, 0.0f);
    if (interleaved == nullptr) {
        return out;
    }
    const double centre = dbToLinear(-3.0 + config.centreBoostDb);
    const double surround = dbToLinear(-3.0);
    const double lfe = dbToLinear(config.lfeGainDb);
    // Normalisation: worst case every channel full scale, in phase.
    double norm = 1.0;
    if (config.layout == ChannelLayout::FivePointOne) {
        norm = 1.0 / (1.0 + centre + surround + lfe);
    } else if (config.layout == ChannelLayout::SevenPointOne) {
        norm = 1.0 / (1.0 + centre + 2.0 * surround + lfe);
    }

    for (std::size_t f = 0; f < frames; ++f) {
        double left = 0.0;
        double right = 0.0;
        switch (config.layout) {
        case ChannelLayout::Mono:
            left = right = interleaved[f];
            break;
        case ChannelLayout::Stereo:
            left = interleaved[f * 2];
            right = interleaved[f * 2 + 1];
            break;
        case ChannelLayout::FivePointOne: {
            const float* s = interleaved + f * 6;  // FL FR C LFE SL SR
            left = s[0] + centre * s[2] + surround * s[4] + lfe * s[3];
            right = s[1] + centre * s[2] + surround * s[5] + lfe * s[3];
            left *= norm;
            right *= norm;
            break;
        }
        case ChannelLayout::SevenPointOne: {
            const float* s = interleaved + f * 8;  // FL FR C LFE BL BR SL SR
            left = s[0] + centre * s[2] + surround * (s[4] + s[6]) + lfe * s[3];
            right = s[1] + centre * s[2] + surround * (s[5] + s[7]) + lfe * s[3];
            left *= norm;
            right *= norm;
            break;
        }
        }
        out[f * 2] = static_cast<float>(left);
        out[f * 2 + 1] = static_cast<float>(right);
    }
    return out;
}

} // namespace lightplay::audio
