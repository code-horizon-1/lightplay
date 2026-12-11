#pragma once

#include <cstddef>
#include <deque>

namespace lightplay::analysis {

// Realtime anti-shouting planner (user mode b, 2026-12-11): analyse a
// few seconds AHEAD of playback and ride pure gain down before a scream
// / gunshot / fight reaches the listener.
//
// Research honesty (2026-12-11): stock libmpv exposes no audio-frame
// callback and no way to delay only audio by 2 s while keeping A/V sync
// (audio-delay shifts sync; cache/demuxer readahead buffers packets, not
// analysed PCM). The proven clean approach is therefore progressive
// analysis: a second decode handle scans segments ahead of the playhead
// (same ao=pcm pipeline as pre-analysis, which decodes far faster than
// realtime), this planner turns the analysed-ahead peaks into a ducking
// gain, and the in-chain ceiling limiter remains the final guarantee
// for anything not yet analysed (seek into unscanned territory, live
// streams where look-ahead is impossible by definition).
//
// Invariants: gain is pure gain and never boosts (<= 0 dB, timbre rule);
// state is a bounded ring of 10 ms peak bins (windowSeconds), so RAM is
// constant regardless of programme length; NaN/Inf samples are ignored.
struct RealtimeConfig {
    double sampleRateHz = 48000.0;
    std::size_t channels = 2;
    double ceilingDb = -12.0;
    double lookAheadSeconds = 2.0;   // ducking starts this early (ramp)
    double preDuckSeconds = 0.25;    // full duck reached this early
    double postHoldSeconds = 0.35;   // hold after the loud bin
    double windowSeconds = 30.0;     // ring size (bounded RAM)
};

class RealtimePlanner {
public:
    explicit RealtimePlanner(RealtimeConfig config) : config_(config) {}

    // Feed decoded PCM whose first frame is at absolute time
    // startSeconds. Feeding must be contiguous; a gap or backward jump
    // resets the ring (seek). Any chunk size.
    void addChunk(const float* interleaved, std::size_t frames,
                  double startSeconds);
    void reset() noexcept;

    // Ducking gain (dB, <= 0) to apply at absolute playback position.
    // Bins up to lookAheadSeconds in the future already pull the gain
    // down along a smooth ramp, reaching full duck preDuckSeconds
    // before the loud bin, so no scream onset is ever heard at full
    // level when the scan is ahead. Unanalysed future => 0 dB here and
    // the ceiling limiter is the guarantee (documented, not hidden).
    [[nodiscard]] double gainDbAt(double positionSeconds) const;
    [[nodiscard]] double analysedUntilSeconds() const noexcept {
        return analysedUntil_;
    }
    [[nodiscard]] std::size_t stateBytes() const noexcept;

private:
    struct Bin {
        double startSeconds = 0.0;
        float peak = 0.0f;
    };
    RealtimeConfig config_;
    std::deque<Bin> bins_;
    double nextStart_ = -1.0;      // expected start of next chunk
    double analysedUntil_ = 0.0;
    // Partial-bin accumulation across chunk boundaries.
    double binStart_ = 0.0;
    std::size_t framesInBin_ = 0;
    float binPeak_ = 0.0f;
};

} // namespace lightplay::analysis
