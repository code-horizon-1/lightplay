#pragma once

#include "lightplay/audio/loudness.hpp"

#include <cstddef>
#include <vector>

namespace lightplay::analysis {

// Pre-analysis event map: where are the screams, gunshots and fight scenes,
// and how much must each be ducked so it never exceeds the user's ceiling?
//
// Two detectors run together because neither is sufficient alone:
//  - a 1 ms peak envelope catches 3-12 ms gunshot blasts that loudness
//    averaging dilutes by ~19 dB (mathematically invisible to LUFS-only
//    control), and
//  - short-term loudness catches sustained shouting/fighting.
// A semantic classifier (e.g. YAMNet) may later deepen ducking below
// dialogue level, but it is never in the safety path: the envelope +
// brickwall ceiling are the guarantee.

enum class EventKind {
    SustainedLoud,  // screaming / shouting / fight scene
    Transient,      // gunshot / door slam / explosion onset
};

struct LoudEvent {
    double startSeconds = 0.0;
    double endSeconds = 0.0;
    double peakDb = -120.0;
    double loudnessDb = -120.0;
    EventKind kind = EventKind::SustainedLoud;
};

struct EventMapConfig {
    double sampleRateHz = 48000.0;
    std::size_t channels = 2;
    // A section is "loud" when its peak exceeds dialogue level + this.
    double loudAboveDialogueDb = 10.0;
    // Absolute floor so quiet programmes do not flag everything.
    double absolutePeakFloorDb = -18.0;
    double preDuckMs = 250.0;   // start ducking before the event
    double postDuckMs = 350.0;  // hold after the event
    double mergeGapMs = 400.0;  // merge events closer than this
};

struct EventMap {
    std::vector<LoudEvent> events;
    double dialogueLevelDb = -23.0;
    double programmePeakDb = -120.0;
};

[[nodiscard]] EventMap analyseEvents(const float* interleaved, std::size_t frames,
                                     const EventMapConfig& config);

// Build the ducking gain curve (dB per hop) that brings every event peak
// down to ceilingDb, with pre/post ramps. This curve is an UPPER BOUND on
// gain (+12 dB baseline outside events), combined with the levelling
// curve by taking the minimum gain at each hop; do not apply it alone.
[[nodiscard]] audio::GainCurve duckingCurve(const EventMap& map, double durationSeconds,
                                            double ceilingDb, double hopMs = 10.0);

// Element-wise minimum of two gain curves (same hop assumed; the shorter
// curve is extended with its last value).
[[nodiscard]] audio::GainCurve combineMin(const audio::GainCurve& a,
                                          const audio::GainCurve& b);

} // namespace lightplay::analysis
