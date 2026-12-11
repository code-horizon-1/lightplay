#include "lightplay/audio/audio_chain.hpp"

#include <utility>

namespace lightplay::audio {

AudioChain::AudioChain(const Config& config)
    : config_(config),
      eq_(config.sampleRateHz, config.channels),
      limiter_(TruePeakLimiter::Config{config.sampleRateHz, config.channels}) {}

void AudioChain::process(float* interleaved, std::size_t frames) noexcept {
    if (interleaved == nullptr || frames == 0) {
        return;
    }
    eq_.process(interleaved, frames);
    if (levellingEnabled_ && !gainCurve_.gainDb.empty()) {
        applyGainCurve(interleaved, frames, config_.channels, config_.sampleRateHz,
                       gainCurve_, mediaTimeSeconds_);
    }
    // Ceiling limiter is always the final stage. Nothing after it, ever.
    limiter_.process(interleaved, frames);
    mediaTimeSeconds_ += static_cast<double>(frames) / config_.sampleRateHz;
}

} // namespace lightplay::audio
