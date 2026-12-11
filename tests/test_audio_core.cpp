#include "lightplay/analysis/event_map.hpp"
#include "lightplay/audio/audio_chain.hpp"
#include "lightplay/audio/biquad.hpp"
#include "lightplay/audio/downmix.hpp"
#include "lightplay/audio/equalizer.hpp"
#include "lightplay/audio/limiter.hpp"
#include "lightplay/audio/loudness.hpp"
#include "lightplay/waveform/peaks.hpp"
#include "test_harness.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <vector>

namespace {

constexpr double kSampleRate = 48000.0;
constexpr double kPi = 3.14159265358979323846;

double dbToLinear(double db) { return std::pow(10.0, db / 20.0); }

// Dialogue at -23 dBFS RMS-ish sine, then a full-scale scream burst, then
// dialogue again, with a 5 ms full-scale gunshot transient in the middle
// of the quiet part. This is the user's core scenario in synthetic form.
std::vector<float> makeDialogueScreamGunshot(double seconds = 4.0) {
    const std::size_t frames = static_cast<std::size_t>(seconds * kSampleRate);
    std::vector<float> pcm(frames * 2, 0.0f);
    for (std::size_t f = 0; f < frames; ++f) {
        const double t = static_cast<double>(f) / kSampleRate;
        double sample = 0.07 * std::sin(2.0 * kPi * 220.0 * t);  // dialogue
        if (t >= 1.5 && t < 2.5) {
            // Scream: loud, harmonically rich, amplitude ~0.98.
            sample = 0.85 * std::sin(2.0 * kPi * 900.0 * t) +
                     0.13 * std::sin(2.0 * kPi * 2700.0 * t);
        }
        if (t >= 3.2 && t < 3.205) {
            sample = (f % 2 == 0) ? 0.99 : -0.99;  // 5 ms gunshot blast
        }
        pcm[f * 2] = static_cast<float>(sample);
        pcm[f * 2 + 1] = static_cast<float>(sample * 0.95);
    }
    return pcm;
}

double maxAbs(const std::vector<float>& pcm, std::size_t beginFrame = 0) {
    double peak = 0.0;
    for (std::size_t i = beginFrame * 2; i < pcm.size(); ++i) {
        peak = std::max(peak, static_cast<double>(std::abs(pcm[i])));
    }
    return peak;
}

// Cubic-interpolated inter-sample peak of one channel, 4 phases.
double interpolatedPeakChannel(const std::vector<float>& pcm, std::size_t channel,
                               std::size_t beginFrame) {
    const std::size_t frames = pcm.size() / 2;
    double peak = 0.0;
    for (std::size_t f = beginFrame + 1; f + 1 < frames; ++f) {
        const double p0 = pcm[(f - 1) * 2 + channel];
        const double p1 = pcm[f * 2 + channel];
        const double p2 = pcm[(f + 1) * 2 + channel];
        const double p3 = (f + 2 < frames) ? pcm[(f + 2) * 2 + channel] : p2;
        peak = std::max(peak, std::abs(p1));
        for (int i = 1; i < 4; ++i) {
            const double t = static_cast<double>(i) * 0.25;
            const double t2 = t * t;
            const double t3 = t2 * t;
            const double v = 0.5 * ((2.0 * p1) + (-p0 + p2) * t +
                                    (2.0 * p0 - 5.0 * p1 + 4.0 * p2 - p3) * t2 +
                                    (-p0 + 3.0 * p1 - 3.0 * p2 + p3) * t3);
            peak = std::max(peak, std::abs(v));
        }
    }
    return peak;
}

} // namespace

LP_TEST(biquad_peaking_response) {
    using namespace lightplay::audio;
    const auto c = designBiquad(FilterType::Peaking, kSampleRate, 1000.0, 1.0, 6.0);
    LP_CHECK_NEAR(magnitudeDb(c, kSampleRate, 1000.0), 6.0, 0.15);
    LP_CHECK_NEAR(magnitudeDb(c, kSampleRate, 100.0), 0.0, 0.6);
    const auto cut = designBiquad(FilterType::Peaking, kSampleRate, 1000.0, 1.0, -6.0);
    LP_CHECK_NEAR(magnitudeDb(cut, kSampleRate, 1000.0), -6.0, 0.15);
    // Invalid parameters give identity, never NaN coefficients.
    const auto bad = designBiquad(FilterType::Peaking, kSampleRate, 99999.0, 1.0, 6.0);
    LP_CHECK_NEAR(bad.b0, 1.0, 1e-12);
    LP_CHECK_NEAR(magnitudeDb(bad, kSampleRate, 1000.0), 0.0, 1e-9);
}

LP_TEST(biquad_shelf_response) {
    using namespace lightplay::audio;
    const auto low = designBiquad(FilterType::LowShelf, kSampleRate, 100.0, 0.707, 6.0);
    LP_CHECK(magnitudeDb(low, kSampleRate, 30.0) > 5.0);
    LP_CHECK_NEAR(magnitudeDb(low, kSampleRate, 10000.0), 0.0, 0.3);
    const auto high = designBiquad(FilterType::HighShelf, kSampleRate, 8000.0, 0.707, 6.0);
    LP_CHECK(magnitudeDb(high, kSampleRate, 16000.0) > 5.0);
    LP_CHECK_NEAR(magnitudeDb(high, kSampleRate, 200.0), 0.0, 0.3);
}

LP_TEST(equalizer_bypass_and_boost) {
    using namespace lightplay::audio;
    std::vector<float> pcm = makeDialogueScreamGunshot(1.0);
    const std::vector<float> original = pcm;
    Equalizer eq(kSampleRate, 2);
    eq.process(pcm.data(), pcm.size() / 2);  // disabled by default
    LP_CHECK(pcm == original);

    eq.setEnabled(true);
    eq.setBandGain(5, 12.0);  // 1 kHz band
    std::vector<float> tone(48000 * 2);
    for (std::size_t f = 0; f < 48000; ++f) {
        const float s = static_cast<float>(
            0.1 * std::sin(2.0 * kPi * 1000.0 * static_cast<double>(f) / kSampleRate));
        tone[f * 2] = s;
        tone[f * 2 + 1] = s;
    }
    const double before = maxAbs(tone, 24000);
    eq.process(tone.data(), 48000);
    const double after = maxAbs(tone, 40000);
    LP_CHECK(after > before * 2.5);  // ~+12 dB at band centre, settled
}

LP_TEST(limiter_ceiling_never_exceeded_sample_by_sample) {
    using namespace lightplay::audio;
    std::vector<float> pcm = makeDialogueScreamGunshot();
    TruePeakLimiter::Config config;
    config.sampleRateHz = kSampleRate;
    config.channels = 2;
    config.ceilingDb = -12.0;  // cap loud parts at a quiet dialogue level
    TruePeakLimiter limiter(config);
    limiter.process(pcm.data(), pcm.size() / 2);

    const double ceiling = dbToLinear(-12.0);
    const std::size_t primed = limiter.latencySamples() + 64;
    // Every single output sample, after priming, must respect the ceiling.
    int violations = 0;
    for (std::size_t f = primed; f < pcm.size() / 2; ++f) {
        for (std::size_t ch = 0; ch < 2; ++ch) {
            if (std::abs(pcm[f * 2 + ch]) > ceiling + 1e-6) {
                ++violations;
            }
        }
    }
    LP_CHECK(violations == 0);
    // Inter-sample (true) peaks too.
    LP_CHECK(interpolatedPeakChannel(pcm, 0, primed) <= ceiling + 1e-4);
    LP_CHECK(interpolatedPeakChannel(pcm, 1, primed) <= ceiling + 1e-4);
    // And the limiter actually engaged (scream was really reduced).
    LP_CHECK(maxAbs(pcm, primed) > ceiling * 0.8);
}

LP_TEST(limiter_quiet_signal_untouched) {
    using namespace lightplay::audio;
    std::vector<float> pcm(48000 * 2);
    for (std::size_t f = 0; f < 48000; ++f) {
        const float s = static_cast<float>(
            0.05 * std::sin(2.0 * kPi * 440.0 * static_cast<double>(f) / kSampleRate));
        pcm[f * 2] = s;
        pcm[f * 2 + 1] = s;
    }
    TruePeakLimiter::Config config;
    config.ceilingDb = -6.0;
    TruePeakLimiter limiter(config);
    limiter.process(pcm.data(), 48000);
    // Delayed by latency, otherwise identical amplitude.
    LP_CHECK_NEAR(maxAbs(pcm, 24000), 0.05, 0.002);
    LP_CHECK_NEAR(limiter.currentGainDb(), 0.0, 0.1);
}

LP_TEST(loudness_levelling_converges) {
    using namespace lightplay::audio;
    // Quiet half (-40 dB) then loud half (-10 dB), both steady tones.
    std::vector<float> pcm(48000 * 4 * 2);
    for (std::size_t f = 0; f < 48000 * 4; ++f) {
        const double amp = f < 48000 * 2 ? dbToLinear(-40.0) : dbToLinear(-10.0);
        const float s = static_cast<float>(
            amp * std::sin(2.0 * kPi * 440.0 * static_cast<double>(f) / kSampleRate));
        pcm[f * 2] = s;
        pcm[f * 2 + 1] = s;
    }
    LevellingConfig config;
    config.targetLoudnessDb = -23.0;
    config.maxBoostDb = 20.0;  // default +12 cap would (correctly) stop short
    const GainCurve curve = computeLevellingCurve(pcm.data(), pcm.size() / 2, config);
    LP_CHECK(!curve.gainDb.empty());
    // Quiet part boosted, loud part cut, by roughly the right amounts.
    LP_CHECK(curve.gainDbAt(1.5) > 6.0);
    LP_CHECK(curve.gainDbAt(3.5) < -6.0);

    std::vector<float> levelled = pcm;
    applyGainCurve(levelled.data(), levelled.size() / 2, 2, kSampleRate, curve, 0.0);
    const auto loudness = shortTermLoudnessDb(levelled.data(), levelled.size() / 2, config);
    // After levelling, both halves sit near the target (settled regions).
    LP_CHECK_NEAR(loudness[150], -23.0, 4.0);
    LP_CHECK_NEAR(loudness[350], -23.0, 4.0);
}

LP_TEST(event_map_finds_scream_and_gunshot) {
    using namespace lightplay::analysis;
    const std::vector<float> pcm = makeDialogueScreamGunshot();
    EventMapConfig config;
    const EventMap map = analyseEvents(pcm.data(), pcm.size() / 2, config);
    LP_CHECK(map.events.size() >= 2);
    bool screamFound = false;
    bool gunshotFound = false;
    for (const LoudEvent& e : map.events) {
        if (e.startSeconds > 1.3 && e.startSeconds < 1.7 &&
            e.kind == EventKind::SustainedLoud) {
            screamFound = true;
        }
        if (e.startSeconds > 3.1 && e.startSeconds < 3.3 &&
            e.kind == EventKind::Transient) {
            gunshotFound = true;
        }
    }
    LP_CHECK(screamFound);
    LP_CHECK(gunshotFound);
    LP_CHECK(map.programmePeakDb > -1.0);
}

LP_TEST(preanalysis_ducking_plus_ceiling_zero_leakage) {
    using namespace lightplay;
    std::vector<float> pcm = makeDialogueScreamGunshot();
    const double duration = static_cast<double>(pcm.size() / 2) / kSampleRate;

    analysis::EventMapConfig eventConfig;
    const analysis::EventMap map =
        analysis::analyseEvents(pcm.data(), pcm.size() / 2, eventConfig);
    audio::LevellingConfig levellingConfig;
    const audio::GainCurve levelling =
        audio::computeLevellingCurve(pcm.data(), pcm.size() / 2, levellingConfig);
    const audio::GainCurve ducking =
        analysis::duckingCurve(map, duration, -14.0);
    const audio::GainCurve combined = analysis::combineMin(levelling, ducking);

    audio::AudioChain chain(audio::AudioChain::Config{kSampleRate, 2});
    chain.setGainCurve(combined);
    chain.setLevellingEnabled(true);
    chain.ceiling().setCeilingDb(-12.0);
    chain.ceiling().setEnabled(true);
    chain.process(pcm.data(), pcm.size() / 2);

    const double ceiling = dbToLinear(-12.0);
    LP_CHECK(maxAbs(pcm, 4800) <= ceiling + 1e-6);
    LP_CHECK(interpolatedPeakChannel(pcm, 0, 4800) <= ceiling + 1e-4);
}

LP_TEST(downmix_centre_boost_and_no_clip) {
    using namespace lightplay::audio;
    // Centre-only signal: dialogue.
    std::vector<float> pcm(4800 * 6, 0.0f);
    for (std::size_t f = 0; f < 4800; ++f) {
        pcm[f * 6 + 2] = 0.5f;  // C
    }
    DownmixConfig config;
    const auto plain = downmixToStereo(pcm.data(), 4800, config);
    config.centreBoostDb = 6.0;
    const auto boosted = downmixToStereo(pcm.data(), 4800, config);
    LP_CHECK(std::abs(boosted[0]) > std::abs(plain[0]) * 1.5);
    LP_CHECK_NEAR(plain[0], plain[1], 1e-6);  // centre is equal in L/R

    // Everything full scale: must not clip.
    std::vector<float> hot(4800 * 6, 1.0f);
    const auto mixed = downmixToStereo(hot.data(), 4800, config);
    double peak = 0.0;
    for (float s : mixed) {
        peak = std::max(peak, static_cast<double>(std::abs(s)));
    }
    LP_CHECK(peak <= 1.0);
}

LP_TEST(waveform_peaks_and_serialisation) {
    using namespace lightplay::waveform;
    const std::vector<float> pcm = makeDialogueScreamGunshot(2.0);
    PeaksConfig config;
    const auto peaks = computePeaks(pcm.data(), pcm.size() / 2, config);
    LP_CHECK(peaks.size() == 100);  // 2 s * 50 buckets/s
    // Dialogue buckets quiet, scream buckets loud (scream starts at 1.5 s).
    LP_CHECK(!peaks[25].loud);
    LP_CHECK(peaks[80].loud);
    LP_CHECK(peaks[80].maxSample > 0.7f);
    LP_CHECK(peaks[25].rms > 0.0f && peaks[25].rms < 0.2f);

    const auto bytes = serialisePeaks(peaks, 50.0);
    LP_CHECK(bytes.size() == 16 + peaks.size() * 6);
    std::vector<PeakBucket> restored;
    double rate = 0.0;
    LP_CHECK(deserialisePeaks(bytes, restored, rate));
    LP_CHECK(restored.size() == peaks.size());
    LP_CHECK_NEAR(rate, 50.0, 1e-9);
    LP_CHECK_NEAR(restored[80].maxSample, peaks[80].maxSample, 0.001);
    // Corrupt input rejected.
    std::vector<std::uint8_t> corrupt = bytes;
    corrupt[0] = 'X';
    LP_CHECK(!deserialisePeaks(corrupt, restored, rate));
}

LP_TEST(audio_chain_toggles_are_separate) {
    using namespace lightplay::audio;
    std::vector<float> pcm = makeDialogueScreamGunshot();
    AudioChain chain(AudioChain::Config{kSampleRate, 2});
    chain.ceiling().setEnabled(false);   // ceiling OFF
    chain.setLevellingEnabled(false);    // levelling OFF
    const std::vector<float> original = pcm;
    chain.process(pcm.data(), pcm.size() / 2);
    LP_CHECK(pcm == original);  // everything off = bit-identical

    // Ceiling ON alone still guarantees the cap.
    chain.ceiling().setEnabled(true);
    chain.ceiling().setCeilingDb(-12.0);
    chain.process(pcm.data(), pcm.size() / 2);
    LP_CHECK(maxAbs(pcm, 4800) <= dbToLinear(-12.0) + 1e-6);
}

int main() { return lp_test::runAll(); }
