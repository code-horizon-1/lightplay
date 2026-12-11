#include "lightplay/analysis/event_map.hpp"

#include <algorithm>
#include <cmath>

namespace lightplay::analysis {
namespace {

double linearToDb(double v) noexcept {
    return (std::isfinite(v) && v > 0.0)
               ? std::clamp(20.0 * std::log10(v), -120.0, 60.0) : -120.0;
}
double sane(double v, double fallback, double lo, double hi) noexcept {
    return std::isfinite(v) ? std::clamp(v, lo, hi) : fallback;
}
EventMapConfig saneConfig(EventMapConfig c) noexcept {
    c.sampleRateHz = sane(c.sampleRateHz, 48000.0, 1000.0, 384000.0);
    c.channels = std::clamp<std::size_t>(c.channels, 1, 64);
    c.loudAboveDialogueDb = sane(c.loudAboveDialogueDb, 10.0, 0.0, 60.0);
    c.absolutePeakFloorDb = sane(c.absolutePeakFloorDb, -18.0, -120.0, 0.0);
    c.preDuckMs = sane(c.preDuckMs, 250.0, 0.0, 10000.0);
    c.postDuckMs = sane(c.postDuckMs, 350.0, 0.0, 10000.0);
    c.mergeGapMs = sane(c.mergeGapMs, 400.0, 0.0, 60000.0);
    return c;
}

} // namespace

EventMap analyseEvents(const float* interleaved, std::size_t frames,
                       const EventMapConfig& config) {
    EventMap map;
    if (interleaved == nullptr || frames == 0 || config.channels == 0 ||
        config.channels > 64 || !std::isfinite(config.sampleRateHz) ||
        config.sampleRateHz <= 0.0) {
        return map;
    }
    const EventMapConfig cfg = saneConfig(config);
    const double sampleRate = cfg.sampleRateHz;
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
            for (std::size_t ch = 0; ch < cfg.channels; ++ch) {
                const float v = interleaved[f * cfg.channels + ch];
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
    loudConfig.channels = cfg.channels;
    const auto loudness = audio::shortTermLoudnessDb(interleaved, frames, loudConfig);
    map.dialogueLevelDb = audio::programmeLoudnessDb(loudness, 50.0);

    const double thresholdDb =
        std::max(cfg.absolutePeakFloorDb,
                 map.dialogueLevelDb + cfg.loudAboveDialogueDb);
    const std::size_t mergeGapBins = static_cast<std::size_t>(
        std::max(0.0, cfg.mergeGapMs));  // 1 bin == 1 ms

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
    curve.hopMs = sane(hopMs, 10.0, 0.1, 10000.0);
    const double duration = sane(durationSeconds, 0.0, 0.0, 86400.0 * 7);
    const double ceiling = sane(ceilingDb, -12.0, -80.0, 0.0);
    const std::size_t hops = static_cast<std::size_t>(
        std::clamp(std::ceil(duration * 1000.0 / curve.hopMs), 1.0, 10000000.0));
    // Baseline is an upper bound, not 0 dB: combineMin() takes the minimum
    // with the levelling curve, so a 0 dB baseline silently cancelled
    // every levelling boost (dialogue never rose; harsh real-file test
    // 2026-12-11). +12 dB = LevellingConfig's default max boost.
    curve.gainDb.assign(hops, 12.0f);

    const double preSeconds = 0.250;
    const double postSeconds = 0.350;
    for (const LoudEvent& rawEvent : map.events) {
        if (!std::isfinite(rawEvent.startSeconds) ||
            !std::isfinite(rawEvent.endSeconds) ||
            !std::isfinite(rawEvent.peakDb)) {
            continue;  // hostile event: ignore, ceiling limiter still guards
        }
        LoudEvent event = rawEvent;
        event.startSeconds = std::clamp(event.startSeconds, 0.0, duration);
        event.endSeconds = std::clamp(event.endSeconds, event.startSeconds, duration);
        const double neededDb = std::min(0.0, ceiling - event.peakDb);
        if (neededDb >= 0.0) {
            continue;
        }
        const double rampStart = std::max(0.0, event.startSeconds - preSeconds);
        const double rampEnd = event.endSeconds + postSeconds;
        for (std::size_t h = 0; h < hops; ++h) {
            const double t = static_cast<double>(h) * curve.hopMs / 1000.0;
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
        const float rawA = a.gainDb.empty()
                               ? 0.0f
                               : a.gainDb[std::min(i, a.gainDb.size() - 1)];
        const float rawB = b.gainDb.empty()
                               ? 0.0f
                               : b.gainDb[std::min(i, b.gainDb.size() - 1)];
        const float av = std::isfinite(rawA) ? rawA : 0.0f;
        const float bv = std::isfinite(rawB) ? rawB : 0.0f;
        out.gainDb[i] = std::min(av, bv);
    }
    return out;
}


// --- StreamingAnalyser -----------------------------------------------------
namespace {
constexpr double kHopMs = 10.0;
}

void StreamingAnalyser::addChunk(const float* interleaved, std::size_t frames) {
    if (interleaved == nullptr || frames == 0 || config_.channels == 0 ||
        config_.channels > 64 || !std::isfinite(config_.sampleRateHz) ||
        config_.sampleRateHz < 1000.0 || config_.sampleRateHz > 384000.0) {
        return;
    }
    const std::size_t binFrames = static_cast<std::size_t>(
        std::max(1.0, std::round(config_.sampleRateHz * kHopMs / 1000.0)));
    std::size_t f = 0;
    while (f < frames) {
        const std::size_t n = std::min(binFrames - framesInBin_, frames - f);
        for (std::size_t i = 0; i < n; ++i) {
            for (std::size_t ch = 0; ch < config_.channels; ++ch) {
                const float v = interleaved[(f + i) * config_.channels + ch];
                if (std::isfinite(v)) {
                    binPeak_ = std::max(binPeak_, std::abs(v));
                    binSumSquares_ += static_cast<double>(v) * v;
                }
            }
        }
        f += n;
        framesInBin_ += n;
        totalFrames_ += n;
        if (framesInBin_ == binFrames) {
            Bin bin;
            bin.peak = binPeak_;
            bin.meanSquare = static_cast<float>(
                binSumSquares_ /
                static_cast<double>(binFrames * config_.channels));
            bins_.push_back(bin);
            framesInBin_ = 0;
            binSumSquares_ = 0.0;
            binPeak_ = 0.0f;
        }
    }
}

double StreamingAnalyser::secondsAnalysed() const noexcept {
    return config_.sampleRateHz > 0.0
               ? static_cast<double>(totalFrames_) / config_.sampleRateHz
               : 0.0;
}

std::size_t StreamingAnalyser::stateBytes() const noexcept {
    return bins_.capacity() * sizeof(Bin);
}

PreAnalysisResult StreamingAnalyser::finalise(double ceilingDb,
                                              bool levellingEnabled) const {
    PreAnalysisResult result;
    result.durationSeconds = secondsAnalysed();
    // Include the trailing partial bin so a gunshot in the last <10 ms
    // is still seen.
    std::vector<Bin> bins = bins_;
    if (framesInBin_ > 0) {
        Bin bin;
        bin.peak = binPeak_;
        bin.meanSquare = static_cast<float>(
            binSumSquares_ /
            static_cast<double>(framesInBin_ * config_.channels));
        bins.push_back(bin);
    }
    if (bins.empty()) {
        return result;
    }

    // Short-term loudness per hop: 400 ms sliding window over bin energy
    // (same recipe as audio::shortTermLoudnessDb, from bins not PCM).
    constexpr std::size_t kWindowHops = 40;
    std::vector<float> loudness(bins.size(), -120.0f);
    double sliding = 0.0;
    double programmePeak = 0.0;
    for (std::size_t i = 0; i < bins.size(); ++i) {
        sliding += bins[i].meanSquare;
        if (i >= kWindowHops) {
            sliding -= bins[i - kWindowHops].meanSquare;
        }
        const std::size_t n = std::min(i + 1, kWindowHops);
        const double meanSquare = sliding / static_cast<double>(n);
        loudness[i] = meanSquare > 0.0
                          ? static_cast<float>(10.0 * std::log10(meanSquare) - 0.691)
                          : -120.0f;
        programmePeak = std::max(programmePeak, static_cast<double>(bins[i].peak));
    }
    result.map.programmePeakDb = linearToDb(programmePeak);
    result.map.dialogueLevelDb = audio::programmeLoudnessDb(loudness, 50.0);

    // Events: same threshold/merge rules as analyseEvents(), on 10 ms bins.
    const EventMapConfig cfg = saneConfig(config_);
    const double thresholdDb =
        std::max(cfg.absolutePeakFloorDb,
                 result.map.dialogueLevelDb + cfg.loudAboveDialogueDb);
    const std::size_t mergeGapBins = static_cast<std::size_t>(
        std::max(0.0, cfg.mergeGapMs / kHopMs));
    std::size_t b = 0;
    while (b < bins.size()) {
        if (linearToDb(bins[b].peak) < thresholdDb) {
            ++b;
            continue;
        }
        const std::size_t start = b;
        std::size_t lastLoud = b;
        double peakDb = linearToDb(bins[b].peak);
        double eventLoudness = loudness[b];
        while (b < bins.size()) {
            if (linearToDb(bins[b].peak) >= thresholdDb) {
                lastLoud = b;
                peakDb = std::max(peakDb, linearToDb(bins[b].peak));
                eventLoudness = std::max(eventLoudness,
                                         static_cast<double>(loudness[b]));
            } else if (b - lastLoud > mergeGapBins) {
                break;
            }
            ++b;
        }
        LoudEvent event;
        event.startSeconds = static_cast<double>(start) * kHopMs / 1000.0;
        event.endSeconds = static_cast<double>(lastLoud + 1) * kHopMs / 1000.0;
        event.peakDb = peakDb;
        event.loudnessDb = eventLoudness;
        event.kind = (event.endSeconds - event.startSeconds) * 1000.0 <= 60.0
                         ? EventKind::Transient
                         : EventKind::SustainedLoud;
        result.map.events.push_back(event);
    }

    // Gain curve: ducking (safety) combined with levelling (comfort).
    audio::GainCurve ducking = duckingCurve(
        result.map, std::max(result.durationSeconds, kHopMs / 1000.0), ceilingDb,
        kHopMs);
    if (levellingEnabled) {
        audio::LevellingConfig levelling;
        std::vector<double> desired(loudness.size());
        for (std::size_t i = 0; i < loudness.size(); ++i) {
            desired[i] = loudness[i] <= -70.0f
                             ? 0.0
                             : std::clamp(levelling.targetLoudnessDb - loudness[i],
                                          levelling.maxCutDb, levelling.maxBoostDb);
        }
        // Look-ahead pre-duck (same backward pass as computeLevellingCurve).
        for (std::size_t i = desired.size() - 1; i-- > 0;) {
            const double allowed = desired[i + 1] +
                                   kHopMs / std::max(1.0, levelling.attackMs) * 24.0;
            if (desired[i] > allowed) {
                desired[i] = std::max(desired[i + 1], allowed);
            }
        }
        audio::GainCurve levellingCurve;
        levellingCurve.hopMs = kHopMs;
        levellingCurve.gainDb.resize(desired.size());
        const double attackCoeff =
            1.0 - std::exp(-kHopMs / std::max(1.0, levelling.attackMs));
        const double releaseCoeff =
            1.0 - std::exp(-kHopMs / std::max(1.0, levelling.releaseMs));
        double gain = desired.empty() ? 0.0 : desired.front();
        for (std::size_t i = 0; i < desired.size(); ++i) {
            const double coeff = desired[i] < gain ? attackCoeff : releaseCoeff;
            gain += (desired[i] - gain) * coeff;
            levellingCurve.gainDb[i] = static_cast<float>(gain);
        }
        result.gainCurve = combineMin(levellingCurve, ducking);
    } else {
        // Ducking only: cap the +12 dB upper-bound baseline at 0 dB so
        // quiet parts are never boosted when levelling is off.
        for (float& g : ducking.gainDb) {
            g = std::min(g, 0.0f);
        }
        result.gainCurve = ducking;
    }

    // Waveform peaks from bins: 50 buckets/s = 2 bins per bucket. Min/max
    // are the symmetric peak (exact magnitude, sign unknown from bins -
    // the widget draws magnitude, so this is visually exact).
    const std::size_t buckets = (bins.size() + 1) / 2;
    result.peaks.resize(buckets);
    const double loudLinear = std::pow(10.0, -9.0 / 20.0);
    for (std::size_t i = 0; i < buckets; ++i) {
        float peak = bins[2 * i].peak;
        double energy = bins[2 * i].meanSquare;
        std::size_t n = 1;
        if (2 * i + 1 < bins.size()) {
            peak = std::max(peak, bins[2 * i + 1].peak);
            energy += bins[2 * i + 1].meanSquare;
            n = 2;
        }
        waveform::PeakBucket& bucket = result.peaks[i];
        bucket.minSample = -peak;
        bucket.maxSample = peak;
        bucket.rms = static_cast<float>(std::sqrt(energy / static_cast<double>(n)));
        bucket.loud = peak >= loudLinear;
    }
    return result;
}

} // namespace lightplay::analysis
