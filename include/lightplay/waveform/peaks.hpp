#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace lightplay::waveform {

// Waveform peaks for the optional waveform view: 50 buckets/second,
// min/max/RMS per bucket. A 2-hour film is 360k buckets; serialised as
// three int16 values that is ~2.2 MB, as float ~4.3 MB in memory only
// while the waveform is shown. Off = never computed = zero cost.

struct PeakBucket {
    float minSample = 0.0f;
    float maxSample = 0.0f;
    float rms = 0.0f;
    bool loud = false;  // peak above the loud threshold (scream/gunshot)
};

struct PeaksConfig {
    double sampleRateHz = 48000.0;
    std::size_t channels = 2;
    double bucketsPerSecond = 50.0;
    double loudThresholdDb = -9.0;  // absolute peak flag threshold
};

[[nodiscard]] std::vector<PeakBucket> computePeaks(const float* interleaved,
                                                   std::size_t frames,
                                                   const PeaksConfig& config);

// Compact serialisation for the per-file cache: header + int16 triplets.
// Returns empty vector on invalid input.
[[nodiscard]] std::vector<std::uint8_t> serialisePeaks(const std::vector<PeakBucket>& peaks,
                                                       double bucketsPerSecond);
[[nodiscard]] bool deserialisePeaks(const std::vector<std::uint8_t>& bytes,
                                    std::vector<PeakBucket>& peaksOut,
                                    double& bucketsPerSecondOut);

} // namespace lightplay::waveform
