#include "lightplay/audio/loudness.hpp"

#include <algorithm>
#include <cmath>

namespace lightplay::audio {
namespace {

double clampd(double v, double lo, double hi) noexcept {
    return std::min(hi, std::max(lo, v));
}

} // namespace

double GainCurve::gainDbAt(double timeSeconds) const noexcept {
    if (gainDb.empty() || !std::isfinite(hopMs) || hopMs <= 0.0) {
        return gainDb.empty() ? 0.0
                              : (std::isfinite(gainDb.front()) ? gainDb.front() : 0.0);
    }
    if (!std::isfinite(timeSeconds) || timeSeconds <= 0.0) {
        return std::isfinite(gainDb.front()) ? gainDb.front() : 0.0;
    }
    const double pos = timeSeconds * 1000.0 / hopMs;
    const std::size_t idx = static_cast<std::size_t>(pos);
    if (idx + 1 >= gainDb.size()) {
        return gainDb.back();
    }
    const double frac = pos - static_cast<double>(idx);
    const double a = std::isfinite(gainDb[idx]) ? gainDb[idx] : 0.0;
    const double b = std::isfinite(gainDb[idx + 1]) ? gainDb[idx + 1] : 0.0;
    return a * (1.0 - frac) + b * frac;
}

std::vector<float> shortTermLoudnessDb(const float* interleaved, std::size_t frames,
                                       const LevellingConfig& config) {
    std::vector<float> out;
    if (interleaved == nullptr || frames == 0 || config.channels == 0 ||
        config.channels > 64 || !std::isfinite(config.sampleRateHz) ||
        config.sampleRateHz <= 0.0) {
        return out;
    }
    const double rate = std::clamp(config.sampleRateHz, 1000.0, 384000.0);
    const double hopMs = std::isfinite(config.hopMs)
                             ? std::clamp(config.hopMs, 0.1, 10000.0) : 10.0;
    const double windowMs = std::isfinite(config.windowMs)
                                ? std::clamp(config.windowMs, hopMs, 60000.0) : 400.0;
    const std::size_t hop = static_cast<std::size_t>(
        std::max(1.0, std::round(hopMs * rate / 1000.0)));
    const std::size_t window = static_cast<std::size_t>(
        std::max(1.0, std::round(windowMs * rate / 1000.0)));
    const std::size_t hops = (frames + hop - 1) / hop;
    out.reserve(hops);

    // Per-hop mean-square energy first (cheap), then sliding window sum.
    std::vector<double> hopEnergy(hops, 0.0);
    for (std::size_t h = 0; h < hops; ++h) {
        const std::size_t begin = h * hop;
        const std::size_t end = std::min(frames, begin + hop);
        double sum = 0.0;
        for (std::size_t f = begin; f < end; ++f) {
            for (std::size_t ch = 0; ch < config.channels; ++ch) {
                const double s = interleaved[f * config.channels + ch];
                if (std::isfinite(s)) {
                    sum += s * s;
                }
            }
        }
        const std::size_t count = (end - begin) * config.channels;
        hopEnergy[h] = count > 0 ? sum / static_cast<double>(count) : 0.0;
    }

    const std::size_t windowHops = std::max<std::size_t>(1, window / hop);
    double sliding = 0.0;
    for (std::size_t h = 0; h < hops; ++h) {
        sliding += hopEnergy[h];
        if (h >= windowHops) {
            sliding -= hopEnergy[h - windowHops];
        }
        const std::size_t n = std::min(h + 1, windowHops);
        const double meanSquare = sliding / static_cast<double>(n);
        // -0.691 dB is the BS.1770 calibration offset; kept so numbers are
        // in a familiar LUFS-like range even with our simplified weighting.
        const double db = meanSquare > 0.0
                              ? 10.0 * std::log10(meanSquare) - 0.691
                              : -120.0;
        out.push_back(static_cast<float>(db));
    }
    return out;
}

double programmeLoudnessDb(const std::vector<float>& shortTermDb,
                           double percentile) noexcept {
    std::vector<float> active;
    active.reserve(shortTermDb.size());
    for (float db : shortTermDb) {
        if (std::isfinite(db) && db > -70.0f) {  // absolute gate, BS.1770 style
            active.push_back(std::min(db, 30.0f));
        }
    }
    if (active.empty()) {
        return -70.0;
    }
    std::sort(active.begin(), active.end());
    const double rank = clampd(std::isfinite(percentile) ? percentile : 60.0,
                               0.0, 100.0) / 100.0 *
                        static_cast<double>(active.size() - 1);
    const std::size_t lo = static_cast<std::size_t>(rank);
    const std::size_t hi = std::min(active.size() - 1, lo + 1);
    const double frac = rank - static_cast<double>(lo);
    return active[lo] * (1.0 - frac) + active[hi] * frac;
}

GainCurve computeLevellingCurve(const float* interleaved, std::size_t frames,
                                const LevellingConfig& config) {
    GainCurve curve;
    curve.hopMs = std::isfinite(config.hopMs)
                      ? std::clamp(config.hopMs, 0.1, 10000.0) : 10.0;
    const double target = std::isfinite(config.targetLoudnessDb)
                              ? std::clamp(config.targetLoudnessDb, -60.0, 0.0) : -23.0;
    const double maxBoost = std::isfinite(config.maxBoostDb)
                                ? std::clamp(config.maxBoostDb, 0.0, 24.0) : 12.0;
    const double maxCut = std::isfinite(config.maxCutDb)
                              ? std::clamp(config.maxCutDb, -60.0, 0.0) : -24.0;
    const double attackMs = std::isfinite(config.attackMs)
                                ? std::clamp(config.attackMs, 1.0, 10000.0) : 250.0;
    const double releaseMs = std::isfinite(config.releaseMs)
                                 ? std::clamp(config.releaseMs, 1.0, 30000.0) : 800.0;
    const std::vector<float> loudness = shortTermLoudnessDb(interleaved, frames, config);
    if (loudness.empty()) {
        return curve;
    }
    curve.gainDb.resize(loudness.size());

    // Desired gain per hop, then attack/release smoothing. Attack is
    // applied backwards in time as well (look-ahead): gain must already be
    // down before a loud section starts, which pre-analysis makes free.
    std::vector<double> desired(loudness.size());
    for (std::size_t i = 0; i < loudness.size(); ++i) {
        if (loudness[i] <= -70.0f) {
            desired[i] = 0.0;  // silence: do not boost hiss
        } else {
            desired[i] = clampd(target - loudness[i], maxCut, maxBoost);
        }
    }
    const double attackCoeff = 1.0 - std::exp(-curve.hopMs / attackMs);
    const double releaseCoeff = 1.0 - std::exp(-curve.hopMs / releaseMs);

    // Backward pass: pre-duck before loud sections.
    for (std::size_t i = loudness.size() - 1; i-- > 0;) {
        const double allowed = desired[i + 1] + (0.0 - desired[i + 1]) * 0.0 +
                               curve.hopMs / attackMs * 24.0;
        if (desired[i] > allowed) {
            desired[i] = std::max(desired[i + 1], allowed);
        }
    }
    double gain = desired.front();
    for (std::size_t i = 0; i < loudness.size(); ++i) {
        const double coeff = desired[i] < gain ? attackCoeff : releaseCoeff;
        gain += (desired[i] - gain) * coeff;
        curve.gainDb[i] = static_cast<float>(gain);
    }
    return curve;
}

void applyGainCurve(float* interleaved, std::size_t frames, std::size_t channels,
                    double sampleRateHz, const GainCurve& curve,
                    double startTimeSeconds) noexcept {
    if (interleaved == nullptr || channels == 0 || channels > 64 ||
        curve.gainDb.empty() || !std::isfinite(sampleRateHz) ||
        sampleRateHz <= 0.0 || !std::isfinite(curve.hopMs) || curve.hopMs <= 0.0) {
        return;
    }
    sampleRateHz = std::clamp(sampleRateHz, 1000.0, 384000.0);
    if (!std::isfinite(startTimeSeconds)) startTimeSeconds = 0.0;
    // Gain is defined per hop (10 ms); interpolate the linear gain across
    // each hop with one multiply-add per frame. The previous pow() per
    // frame was the single most expensive line in the whole audio chain
    // (harsh perf test, 2026-12-11).
    const double framesPerHop = curve.hopMs * sampleRateHz / 1000.0;
    std::size_t f = 0;
    while (f < frames) {
        const double t = startTimeSeconds + static_cast<double>(f) / sampleRateHz;
        const double gainNowDb = curve.gainDbAt(t);
        const double gainNextDb =
            curve.gainDbAt(t + curve.hopMs / 1000.0);
        const double gainNow = std::pow(10.0, gainNowDb / 20.0);
        const double gainNext = std::pow(10.0, gainNextDb / 20.0);
        const std::size_t hopFrames = static_cast<std::size_t>(
            std::max(1.0, std::round(framesPerHop)));
        const std::size_t n = std::min(hopFrames, frames - f);
        const double step = n > 0 ? (gainNext - gainNow) / static_cast<double>(n)
                                  : 0.0;
        double gain = gainNow;
        for (std::size_t i = 0; i < n; ++i, ++f) {
            for (std::size_t ch = 0; ch < channels; ++ch) {
                float& sample = interleaved[f * channels + ch];
                sample = std::isfinite(sample)
                             ? static_cast<float>(sample * gain)
                             : 0.0f;
            }
            gain += step;
        }
    }
}

} // namespace lightplay::audio
