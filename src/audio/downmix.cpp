#include "lightplay/audio/downmix.hpp"

#include <algorithm>
#include <cmath>

namespace lightplay::audio {
namespace {
double dbToLinear(double db) noexcept { return std::pow(10.0, db / 20.0); }
double clean(float v) noexcept { return std::isfinite(v) ? v : 0.0; }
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
    const auto saneDb = [](double v, double fallback, double lo, double hi) {
        return std::isfinite(v) ? std::clamp(v, lo, hi) : fallback;
    };
    const double centre = dbToLinear(-3.0 + saneDb(config.centreBoostDb, 0.0, -24.0, 24.0));
    const double surround = dbToLinear(-3.0);
    const double lfe = dbToLinear(saneDb(config.lfeGainDb, -12.0, -60.0, 12.0));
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
            left = right = clean(interleaved[f]);
            break;
        case ChannelLayout::Stereo:
            left = clean(interleaved[f * 2]);
            right = clean(interleaved[f * 2 + 1]);
            break;
        case ChannelLayout::FivePointOne: {
            const float* s = interleaved + f * 6;  // FL FR C LFE SL SR
            left = clean(s[0]) + centre * clean(s[2]) + surround * clean(s[4]) + lfe * clean(s[3]);
            right = clean(s[1]) + centre * clean(s[2]) + surround * clean(s[5]) + lfe * clean(s[3]);
            left *= norm;
            right *= norm;
            break;
        }
        case ChannelLayout::SevenPointOne: {
            const float* s = interleaved + f * 8;  // FL FR C LFE BL BR SL SR
            left = clean(s[0]) + centre * clean(s[2]) + surround * (clean(s[4]) + clean(s[6])) + lfe * clean(s[3]);
            right = clean(s[1]) + centre * clean(s[2]) + surround * (clean(s[5]) + clean(s[7])) + lfe * clean(s[3]);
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
