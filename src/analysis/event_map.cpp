#include "lightplay/analysis/event_map.hpp"

#include <algorithm>
#include <cmath>

namespace lightplay::analysis {
namespace {

double linearToDb(double v) noexcept {
    return v > 0.0 ? 20.0 * std::log10(v) : -120.0;
}

} // namespace

EventMap analyseEvents(const float* interleaved, std::size_t frames,
                       const EventMapConfig& config) {
    EventMap map;
    if (interleaved == nullptr || frames == 0 || config.channels == 0) {
        return map;
    }
    const double sampleRate = config.sampleRateHz;
    const std::size_t binFrames = static_cast<std::size_t>(
        std::max(1.0, std::round(sampleRate / 1000.0)));  // 1 ms bins
    const std::size_t bins = (frames + binFrames - 1) / binFrames;
    std::vector<float> binPeakDb(bins, -120.0f);

    double programmePeak = 0.0;
    for (std::size_t b = 0; b < bins; ++b) {
        const std::size_t begin = b * binFrames;
        const std::size_t end = std::min(frames, begin + binFrames);
        double peak = 0.0;
        for (std::size_t f = begin; f < end; ++f) {
            for (std::size_t ch = 0; ch < config.channels; ++ch) {
                const float v = interleaved[f * config.channels + ch];
                if (std::isfinite(v)) {
                    peak = std::max(peak, static_cast<double>(std::abs(v)));
                }
            }
        }
        programmePeak = std::max(programmePeak, peak);
        binPeakDb[b] = static_cast<float>(linearToDb(peak));
    }
    map.programmePeakDb = linearToDb(programmePeak);

    // Dialogue level from short-term loudness percentile.
    audio::LevellingConfig loudConfig;
    loudConfig.sampleRateHz = sampleRate;
    loudConfig.channels = config.channels;
    const auto loudness = audio::shortTermLoudnessDb(interleaved, frames, loudConfig);
    map.dialogueLevelDb = audio::programmeLoudnessDb(loudness, 50.0);

    const double thresholdDb =
        std::max(config.absolutePeakFloorDb,
                 map.dialogueLevelDb + config.loudAboveDialogueDb);
    const std::size_t mergeGapBins = static_cast<std::size_t>(
        std::max(0.0, config.mergeGapMs));  // 1 bin == 1 ms

    std::size_t b = 0;
    while (b < bins) {
        if (binPeakDb[b] < thresholdDb) {
            ++b;
            continue;
        }
        const std::size_t start = b;
        std::size_t lastLoud = b;
        double peakDb = binPeakDb[b];
        while (b < bins) {
            if (binPeakDb[b] >= thresholdDb) {
                lastLoud = b;
                peakDb = std::max(peakDb, static_cast<double>(binPeakDb[b]));
            } else if (b - lastLoud > mergeGapBins) {
                break;
            }
            ++b;
        }
        LoudEvent event;
        event.startSeconds = static_cast<double>(start) / 1000.0;
        event.endSeconds = static_cast<double>(lastLoud + 1) / 1000.0;
        event.peakDb = peakDb;
        const double durationMs = (event.endSeconds - event.startSeconds) * 1000.0;
        event.kind = durationMs <= 60.0 ? EventKind::Transient
                                        : EventKind::SustainedLoud;
        // Loudness of the event span (max short-term value inside it).
        const std::size_t hopIdx = static_cast<std::size_t>(
            event.startSeconds * 1000.0 / loudConfig.hopMs);
        double eventLoudness = -120.0;
        for (std::size_t i = hopIdx;
             i < loudness.size() &&
             static_cast<double>(i) * loudConfig.hopMs / 1000.0 < event.endSeconds;
             ++i) {
            eventLoudness = std::max(eventLoudness, static_cast<double>(loudness[i]));
        }
        event.loudnessDb = eventLoudness;
        map.events.push_back(event);
    }
    return map;
}

audio::GainCurve duckingCurve(const EventMap& map, double durationSeconds,
                              double ceilingDb, double hopMs) {
    audio::GainCurve curve;
    curve.hopMs = hopMs;
    const std::size_t hops = static_cast<std::size_t>(
        std::max(1.0, std::ceil(durationSeconds * 1000.0 / hopMs)));
    // Baseline is an upper bound, not 0 dB: combineMin() takes the minimum
    // with the levelling curve, so a 0 dB baseline silently cancelled
    // every levelling boost (dialogue never rose; harsh real-file test
    // 2026-12-11). +12 dB = LevellingConfig's default max boost.
    curve.gainDb.assign(hops, 12.0f);

    const double preSeconds = 0.250;
    const double postSeconds = 0.350;
    for (const LoudEvent& event : map.events) {
        const double neededDb = std::min(0.0, ceilingDb - event.peakDb);
        if (neededDb >= 0.0) {
            continue;
        }
        const double rampStart = std::max(0.0, event.startSeconds - preSeconds);
        const double rampEnd = event.endSeconds + postSeconds;
        for (std::size_t h = 0; h < hops; ++h) {
            const double t = static_cast<double>(h) * hopMs / 1000.0;
            if (t < rampStart || t > rampEnd) {
                continue;
            }
            double factor = 1.0;
            if (t < event.startSeconds) {
                factor = (t - rampStart) / std::max(1e-9, event.startSeconds - rampStart);
            } else if (t > event.endSeconds) {
                factor = 1.0 - (t - event.endSeconds) / postSeconds;
            }
            const float gain = static_cast<float>(neededDb * std::clamp(factor, 0.0, 1.0));
            curve.gainDb[h] = std::min(curve.gainDb[h], gain);
        }
    }
    return curve;
}

audio::GainCurve combineMin(const audio::GainCurve& a, const audio::GainCurve& b) {
    audio::GainCurve out;
    out.hopMs = a.hopMs;
    const std::size_t n = std::max(a.gainDb.size(), b.gainDb.size());
    out.gainDb.resize(n);
    for (std::size_t i = 0; i < n; ++i) {
        const float av = a.gainDb.empty()
                             ? 0.0f
                             : a.gainDb[std::min(i, a.gainDb.size() - 1)];
        const float bv = b.gainDb.empty()
                             ? 0.0f
                             : b.gainDb[std::min(i, b.gainDb.size() - 1)];
        out.gainDb[i] = std::min(av, bv);
    }
    return out;
}

} // namespace lightplay::analysis
