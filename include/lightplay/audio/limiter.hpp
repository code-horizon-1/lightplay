#pragma once

#include <cstddef>
#include <deque>
#include <utility>
#include <vector>

namespace lightplay::audio {

// Look-ahead true-peak brickwall limiter — the "fixed sound ceiling".
//
// Guarantee: after the look-ahead delay is primed, no output sample and no
// cubic-interpolated inter-sample peak exceeds the effective ceiling
// (ceilingDb - marginDb). The gain applied to a frame is never larger than
// the gain that frame itself requires, because a hard cap is applied on top
// of the smoothed gain trajectory. This is what makes the ceiling provable
// sample-by-sample in tests, unlike a reactive limiter that lets the first
// milliseconds of a scream or gunshot through.
//
// Detection oversamples each frame 4x with Catmull-Rom cubic interpolation
// between the previous and current sample, per channel, stereo-linked
// (one gain for all channels, so the stereo image never wobbles).
// The default 0.7 dB internal margin covers the known under-read of
// 4x detection versus an ideal true-peak meter.
class TruePeakLimiter {
public:
    struct Config {
        double sampleRateHz = 48000.0;
        std::size_t channels = 2;
        double ceilingDb = -6.0;   // user-visible ceiling
        double marginDb = 0.7;     // internal safety margin
        double lookAheadMs = 5.0;  // >= 5 ms catches 3-12 ms gunshot blasts
        double releaseMs = 120.0;  // gain recovery time constant
    };

    explicit TruePeakLimiter(const Config& config);

    void setConfig(const Config& config);
    void setCeilingDb(double ceilingDb) noexcept;
    void setEnabled(bool enabled) noexcept { enabled_ = enabled; }
    [[nodiscard]] bool enabled() const noexcept { return enabled_; }
    [[nodiscard]] double effectiveCeilingLinear() const noexcept;
    [[nodiscard]] std::size_t latencySamples() const noexcept { return delayFrames_; }
    [[nodiscard]] double currentGainDb() const noexcept;
    void reset() noexcept;

    // Process interleaved float samples in place. Output is delayed by
    // latencySamples(); the first latencySamples() frames are silence.
    // When disabled, samples pass through untouched with zero delay added
    // by this stage (callers that need constant latency keep it enabled
    // with a 0 dB ceiling instead).
    void process(float* interleaved, std::size_t frames) noexcept;

private:
    // Exact cubic inter-sample peak of the segment history_[1]->history_[2]
    // using history_[0] and the incoming frame as neighbours.
    [[nodiscard]] double segmentPeak(const float* incoming) const noexcept;
    void pushRequiredGain(double requiredGain, std::size_t frameIndex) noexcept;

    Config config_;
    bool enabled_ = true;
    std::size_t delayFrames_ = 0;
    std::vector<float> delayLine_;       // ring buffer, frames * channels
    std::vector<double> requiredGainLine_;  // per-frame hard-cap gain, ring
    std::size_t delayPos_ = 0;
    // Last three sanitised input frames (f-3, f-2, f-1) for exact
    // inter-sample segment evaluation when frame f arrives.
    std::vector<float> history_;         // 3 * channels
    // Monotonic deque of (frameIndex, requiredGain) for sliding-window min.
    std::deque<std::pair<std::size_t, double>> windowMin_;
    std::size_t frameCounter_ = 0;
    double gain_ = 1.0;
    double releaseCoeff_ = 0.0;
    double attackCoeff_ = 0.0;
};

} // namespace lightplay::audio
