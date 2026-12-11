#pragma once

#include <cstddef>
#include <vector>

namespace lightplay::audio {

// Loudness levelling ("gain riding") for anti-shouting.
//
// The player can see the future, so levelling is computed from a look-ahead
// analysis of short-term loudness instead of reacting after a scream has
// already reached the listener (the FxSound live-capture limitation).
// This is a deliberately simple, robust design: K-weighted-ish energy
// (high-shelf pre-emphasis is approximated by a fixed weighting filter),
// 400 ms short-term windows on a 10 ms hop, target = a robust percentile
// of the programme loudness, gain clamped and smoothed with slow attack /
// slower release so dialogue does not pump.

struct LevellingConfig {
    double sampleRateHz = 48000.0;
    std::size_t channels = 2;
    double targetLoudnessDb = -23.0;  // LUFS-style target for dialogue
    double maxBoostDb = 12.0;
    double maxCutDb = -24.0;
    double hopMs = 10.0;
    double windowMs = 400.0;
    double attackMs = 250.0;   // how fast gain may fall ahead of a loud part
    double releaseMs = 800.0;  // how fast gain may rise back
};

struct GainCurve {
    double hopMs = 10.0;
    std::vector<float> gainDb;  // one value per hop
    [[nodiscard]] double gainDbAt(double timeSeconds) const noexcept;
};

// Short-term loudness (dB, relative) per hop for interleaved PCM.
[[nodiscard]] std::vector<float> shortTermLoudnessDb(const float* interleaved,
                                                     std::size_t frames,
                                                     const LevellingConfig& config);

// Robust programme loudness: percentile (0..100) of non-silent windows.
[[nodiscard]] double programmeLoudnessDb(const std::vector<float>& shortTermDb,
                                         double percentile = 60.0) noexcept;

// Full pre-analysis gain curve for a whole file (zero semantic leakage:
// every loud section is known before playback starts).
[[nodiscard]] GainCurve computeLevellingCurve(const float* interleaved,
                                              std::size_t frames,
                                              const LevellingConfig& config);

// Apply a gain curve with linear interpolation between hops, in place.
// startTimeSeconds is the media time of the first frame.
void applyGainCurve(float* interleaved, std::size_t frames, std::size_t channels,
                    double sampleRateHz, const GainCurve& curve,
                    double startTimeSeconds) noexcept;

} // namespace lightplay::audio
