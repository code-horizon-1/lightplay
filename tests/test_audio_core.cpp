#include "lightplay/analysis/event_map.hpp"
#include "lightplay/analysis/realtime.hpp"
#include "lightplay/net/ytdlp_resolver.hpp"
#include "lightplay/subtitles/opensubtitles.hpp"
#include "lightplay/subtitles/gemini_translate.hpp"
#include "lightplay/net/update_check.hpp"
#include "lightplay/archive/zip_listing.hpp"
#include "lightplay/tools/encode_job.hpp"
#include "lightplay/extras/extras.hpp"
#include "lightplay/audio/audio_chain.hpp"
#include "lightplay/audio/biquad.hpp"
#include "lightplay/audio/downmix.hpp"
#include "lightplay/audio/equalizer.hpp"
#include "lightplay/audio/limiter.hpp"
#include "lightplay/audio/lavfi_ceiling.hpp"
#include "lightplay/audio/loudness.hpp"
#include "lightplay/waveform/peaks.hpp"
#include "test_harness.hpp"
#include "../tools/experiments/duck-policy.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <limits>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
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

LP_TEST(lavfi_ceiling_covers_every_slider_position) {
    for (int tenth = -600; tenth <= 0; ++tenth) {
        const double db = tenth / 10.0;
        const auto p = lightplay::audio::lavfiCeiling(db);
        LP_CHECK(p.limit >= 0.0625 && p.limit <= 1.0);
        LP_CHECK(p.inputGain >= 1.0 && p.inputGain <= 64.0);
        LP_CHECK(p.outputGain >= 0.015625 && p.outputGain <= 1.0);
        LP_CHECK_NEAR(p.inputGain * p.outputGain, 1.0, 1e-12);
        LP_CHECK_NEAR(p.limit * p.outputGain, dbToLinear(db), 1e-12);
    }
    const auto bad = lightplay::audio::lavfiCeiling(
        std::numeric_limits<double>::quiet_NaN());
    LP_CHECK_NEAR(bad.limit, dbToLinear(-12.0), 1e-12);
}

LP_TEST(encode_job_presets_trim_merge_gif_validation) {
    using namespace lightplay::tools;
    const auto has = [](const EncodePlan& plan, const char* name,
                        const char* value) {
        for (const auto& kv : plan.options) {
            if (kv.first == name && kv.second == value) return true;
        }
        return false;
    };
    EncodeJob job;
    job.inputs = {"episode.mkv"};
    job.outputPath = "episode.mp4";
    EncodePlan plan = planEncodeJob(job);
    LP_CHECK(plan.valid);
    LP_CHECK(has(plan, "of", "mp4"));
    LP_CHECK(has(plan, "ovc", "libx264,mpeg4"));  // LGPL fallback chain
    LP_CHECK(has(plan, "oac", "aac"));
    LP_CHECK(has(plan, "ytdl", "no"));  // never pull network to encode
    // Frame-accurate trim bounds land as absolute start/end.
    job.startSeconds = 61.5;
    job.endSeconds = 125.0;
    plan = planEncodeJob(job);
    LP_CHECK(plan.valid && has(plan, "start", "61.500") &&
             has(plan, "end", "125.000"));
    // Invalid: end before start, overwrite input, wrong extension.
    job.endSeconds = 10.0;
    LP_CHECK(!planEncodeJob(job).valid);
    job.endSeconds = -1.0; job.startSeconds = 0.0;
    job.outputPath = "episode.mkv";
    LP_CHECK(!planEncodeJob(job).valid);
    job.outputPath = "episode.mp4"; job.inputs = {"episode.mp4"};
    LP_CHECK(!planEncodeJob(job).valid);
    // Merge: multiple whole files, trim rejected.
    job.preset = EncodePreset::MkvH265;
    job.inputs = {"a.mkv", "b.mkv"};
    job.outputPath = "merged.mkv";
    plan = planEncodeJob(job);
    LP_CHECK(plan.valid && has(plan, "ovc", "libx265,libsvtav1,mpeg4"));
    job.startSeconds = 5.0;
    LP_CHECK(!planEncodeJob(job).valid);
    job.startSeconds = 0.0;
    // GIF: bounded clip + palette graph; whole-film GIF rejected.
    job.preset = EncodePreset::GifClip;
    job.inputs = {"a.mkv"};
    job.outputPath = "clip.gif";
    LP_CHECK(!planEncodeJob(job).valid);
    job.startSeconds = 10.0; job.endSeconds = 18.0;
    plan = planEncodeJob(job);
    LP_CHECK(plan.valid && has(plan, "oac", "no"));
    bool palette = false;
    for (const auto& kv : plan.options) {
        if (kv.first == "vf" &&
            kv.second.find("palettegen") != std::string::npos &&
            kv.second.find("paletteuse") != std::string::npos) {
            palette = true;
        }
    }
    LP_CHECK(palette);
    job.endSeconds = 200.0;
    LP_CHECK(!planEncodeJob(job).valid);
    // Stream-copy trim + audio-only presets.
    job.preset = EncodePreset::CopyTrim;
    job.outputPath = "cut.mkv"; job.endSeconds = 30.0;
    plan = planEncodeJob(job);
    LP_CHECK(plan.valid && has(plan, "ovc", "copy"));
    job.preset = EncodePreset::Mp3Audio;
    job.outputPath = "song.mp3"; job.startSeconds = 0.0; job.endSeconds = -1.0;
    plan = planEncodeJob(job);
    LP_CHECK(plan.valid && has(plan, "vid", "no"));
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

LP_TEST(streaming_preanalysis_chunked_bounded_and_safe) {
    using namespace lightplay;
    const std::vector<float> pcm = makeDialogueScreamGunshot();
    const std::size_t frames = pcm.size() / 2;

    // Feed in awkward chunk sizes: boundaries must be invisible.
    analysis::StreamingAnalyser analyser(analysis::EventMapConfig{});
    std::size_t pos = 0;
    for (std::size_t chunk : {1u, 479u, 48000u, 12345u, 96000u}) {
        const std::size_t n = std::min(chunk, frames - pos);
        analyser.addChunk(pcm.data() + pos * 2, n);
        pos += n;
    }
    if (pos < frames) {
        analyser.addChunk(pcm.data() + pos * 2, frames - pos);
    }
    LP_CHECK_NEAR(analyser.secondsAnalysed(),
                  static_cast<double>(frames) / kSampleRate, 0.001);
    // 10 ms bins x 8 B: ~800 B/s of audio, far under the 64 MB gate.
    LP_CHECK(analyser.stateBytes() < 1024u * 1024u);

    const auto result = analyser.finalise(-14.0, true);
    LP_CHECK(result.map.events.size() >= 2);
    LP_CHECK(!result.gainCurve.gainDb.empty());
    LP_CHECK(result.peaks.size() >= 200);  // ~4 s * 50/s
    bool loudPeak = false;
    for (const auto& bucket : result.peaks) {
        loudPeak = loudPeak || bucket.loud;
    }
    LP_CHECK(loudPeak);

    // Apply the streamed curve + ceiling: zero leakage, as whole-buffer.
    std::vector<float> processed = pcm;
    audio::AudioChain chain(audio::AudioChain::Config{kSampleRate, 2});
    chain.setGainCurve(result.gainCurve);
    chain.setLevellingEnabled(true);
    chain.ceiling().setCeilingDb(-12.0);
    chain.ceiling().setEnabled(true);
    chain.process(processed.data(), frames);
    LP_CHECK(maxAbs(processed, 4800) <= dbToLinear(-12.0) + 1e-6);

    // Levelling off: ducking-only curve must never boost above 0 dB.
    const auto duckOnly = analyser.finalise(-14.0, false);
    double maxGain = -120.0;
    for (float g : duckOnly.gainCurve.gainDb) {
        maxGain = std::max(maxGain, static_cast<double>(g));
    }
    LP_CHECK(maxGain <= 0.0);

    // 2 h state model: 720k bins * 8 B = 5.8 MB << 64 MB gate.
    static_assert(720000u * 8u < 64u * 1024u * 1024u);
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

// ---------------------------------------------------------------------------
// Harsh performance + audio-precision tests (user demand 2026-12-11).
// These run by default in CI (Linux + Windows ctest): deterministic,
// no ffmpeg, no downloads. The same 60 s programme recipe is generated
// as a REAL 1080p H.264/AAC video locally by
// tests/make_real_video_fixture.sh; decoding that file and passing the
// raw float audio to this binary (`lightplay_core_tests file.f32 [ch]`)
// runs the identical measurement code on real codec output.
// ---------------------------------------------------------------------------
namespace {

double linearToDb(double v) { return v > 0.0 ? 20.0 * std::log10(v) : -120.0; }

// Deterministic LCG noise in [-1, 1): same on every platform/compiler.
struct Lcg {
    std::uint32_t state = 0x12345678u;
    double next() {
        state = state * 1664525u + 1013904223u;
        return static_cast<double>((state >> 9) & 0x7FFFFFu) / 4194304.0 - 1.0;
    }
};

// 60 s programme mirroring the real-video fixture timeline exactly:
// dialogue 0-10, scream 10-15, dialogue+gunshots 15-30 (17/19.5/22),
// fight noise 30-38, dialogue 38-50, silence 50-55, dialogue+gunshot 55-60.
std::vector<float> makeHarshProgramme60s() {
    const std::size_t frames = static_cast<std::size_t>(60.0 * kSampleRate);
    std::vector<float> pcm(frames * 2, 0.0f);
    Lcg noise;
    double pink = 0.0;
    for (std::size_t f = 0; f < frames; ++f) {
        const double t = static_cast<double>(f) / kSampleRate;
        const double n = noise.next();
        pink += 0.08 * (n - pink);  // crude pink-ish fight noise
        double sample = 0.0;
        const bool dialogue = (t < 10.0) || (t >= 15.0 && t < 30.0) ||
                              (t >= 38.0 && t < 50.0) || (t >= 55.0);
        if (dialogue) {
            sample = (0.055 * std::sin(2.0 * kPi * 120.0 * t) +
                      0.032 * std::sin(2.0 * kPi * 240.0 * t) +
                      0.020 * std::sin(2.0 * kPi * 480.0 * t) +
                      0.011 * std::sin(2.0 * kPi * 960.0 * t) +
                      0.006 * std::sin(2.0 * kPi * 1920.0 * t)) *
                     (0.75 + 0.25 * std::sin(2.0 * kPi * 2.7 * t));
        }
        if (t >= 10.0 && t < 15.0) {
            sample = 0.85 * std::sin(2.0 * kPi * 900.0 * t) +
                     0.13 * std::sin(2.0 * kPi * 2700.0 * t);
        }
        if (t >= 30.0 && t < 38.0) {
            sample = std::clamp(pink * 6.0, -0.95, 0.95);
        }
        for (double shot : {17.0, 19.5, 22.0, 58.0}) {
            if (t >= shot && t < shot + 0.08) {
                sample = 0.95 * n * std::exp(-(t - shot) / 0.012);
            }
        }
        pcm[f * 2] = static_cast<float>(sample);
        pcm[f * 2 + 1] = static_cast<float>(sample * 0.95);
    }
    return pcm;
}

double peakInWindow(const std::vector<float>& pcm, double beginSec, double endSec,
                    std::size_t channels = 2) {
    const std::size_t frames = pcm.size() / channels;
    const std::size_t begin = std::min(
        frames, static_cast<std::size_t>(beginSec * kSampleRate));
    const std::size_t end =
        std::min(frames, static_cast<std::size_t>(endSec * kSampleRate));
    double peak = 0.0;
    for (std::size_t f = begin; f < end; ++f) {
        for (std::size_t ch = 0; ch < channels; ++ch) {
            peak = std::max(peak, static_cast<double>(
                                      std::abs(pcm[f * channels + ch])));
        }
    }
    return peak;
}

double rmsDbInWindow(const std::vector<float>& pcm, double beginSec, double endSec) {
    const std::size_t frames = pcm.size() / 2;
    const std::size_t begin = std::min(
        frames, static_cast<std::size_t>(beginSec * kSampleRate));
    const std::size_t end =
        std::min(frames, static_cast<std::size_t>(endSec * kSampleRate));
    double sum = 0.0;
    for (std::size_t f = begin; f < end; ++f) {
        sum += static_cast<double>(pcm[f * 2]) * pcm[f * 2];
    }
    const double mean = end > begin ? sum / static_cast<double>(end - begin) : 0.0;
    return mean > 0.0 ? 10.0 * std::log10(mean) : -120.0;
}

std::size_t countAboveCeiling(const std::vector<float>& pcm, double ceiling,
                              std::size_t beginFrame) {
    std::size_t violations = 0;
    for (std::size_t i = beginFrame * 2; i < pcm.size(); ++i) {
        if (std::abs(pcm[i]) > ceiling + 1e-6) {
            ++violations;
        }
    }
    return violations;
}

bool allFinite(const std::vector<float>& pcm) {
    for (float s : pcm) {
        if (!std::isfinite(s)) {
            return false;
        }
    }
    return true;
}

// Goertzel power at one frequency over a window (channel 0).
double goertzelPowerDb(const std::vector<float>& pcm, double freqHz,
                       double beginSec, double endSec) {
    const std::size_t begin = static_cast<std::size_t>(beginSec * kSampleRate);
    const std::size_t end = static_cast<std::size_t>(endSec * kSampleRate);
    const double w = 2.0 * kPi * freqHz / kSampleRate;
    const double coeff = 2.0 * std::cos(w);
    double s1 = 0.0, s2 = 0.0;
    for (std::size_t f = begin; f < end && f * 2 < pcm.size(); ++f) {
        const double s0 = pcm[f * 2] + coeff * s1 - s2;
        s2 = s1;
        s1 = s0;
    }
    const double power = s1 * s1 + s2 * s2 - coeff * s1 * s2;
    const double n = static_cast<double>(end - begin);
    return power > 0.0 ? 10.0 * std::log10(power / (n * n)) : -120.0;
}

struct ChainResult {
    std::vector<float> pcm;
    double preAnalysisSeconds = 0.0;
    double processSeconds = 0.0;
    std::size_t eventCount = 0;
};

// Exactly what the player does: pre-analyse whole file, combine levelling
// + ducking curves, run chain (EQ off by default) with ceiling last.
ChainResult runPlayerChain(const std::vector<float>& input, double ceilingDb,
                           bool eqOn = false) {
    using namespace lightplay;
    ChainResult result;
    result.pcm = input;
    const double duration = static_cast<double>(input.size() / 2) / kSampleRate;
    const auto t0 = std::chrono::steady_clock::now();
    const analysis::EventMap map =
        analysis::analyseEvents(input.data(), input.size() / 2, {});
    const audio::GainCurve levelling =
        audio::computeLevellingCurve(input.data(), input.size() / 2, {});
    const audio::GainCurve ducking = analysis::duckingCurve(map, duration, -14.0);
    const audio::GainCurve combined = analysis::combineMin(levelling, ducking);
    const auto t1 = std::chrono::steady_clock::now();
    audio::AudioChain chain(audio::AudioChain::Config{kSampleRate, 2});
    chain.setGainCurve(combined);
    chain.setLevellingEnabled(true);
    chain.ceiling().setCeilingDb(ceilingDb);
    chain.ceiling().setEnabled(true);
    if (eqOn) {
        chain.equalizer().setEnabled(true);
        for (std::size_t band = 0; band < 10; ++band) {
            chain.equalizer().setBandGain(band, band % 2 == 0 ? 4.0 : -4.0);
        }
    }
    // Process in 10 ms blocks like a real player callback.
    const std::size_t block = 480;
    for (std::size_t f = 0; f < result.pcm.size() / 2; f += block) {
        const std::size_t n = std::min(block, result.pcm.size() / 2 - f);
        chain.process(result.pcm.data() + f * 2, n);
    }
    const auto t2 = std::chrono::steady_clock::now();
    result.preAnalysisSeconds = std::chrono::duration<double>(t1 - t0).count();
    result.processSeconds = std::chrono::duration<double>(t2 - t1).count();
    result.eventCount = map.events.size();
    return result;
}

double loudnessStdDev(const std::vector<float>& pcm) {
    const auto loud = lightplay::audio::shortTermLoudnessDb(
        pcm.data(), pcm.size() / 2, {});
    double mean = 0.0;
    std::size_t n = 0;
    for (float v : loud) {
        if (v > -60.0f) {
            mean += v;
            ++n;
        }
    }
    if (n == 0) {
        return 0.0;
    }
    mean /= static_cast<double>(n);
    double var = 0.0;
    for (float v : loud) {
        if (v > -60.0f) {
            var += (v - mean) * (v - mean);
        }
    }
    return std::sqrt(var / static_cast<double>(n));
}

} // namespace

LP_TEST(harsh_60s_programme_ceiling_and_leakage) {
    const std::vector<float> input = makeHarshProgramme60s();
    const ChainResult r = runPlayerChain(input, -12.0);
    const double ceiling = dbToLinear(-12.0);
    std::printf("  [harsh60] events=%zu preanalysis=%.3fs process=%.3fs "
                "peakBefore=%.2fdB peakAfter=%.2fdB\n",
                r.eventCount, r.preAnalysisSeconds, r.processSeconds,
                linearToDb(peakInWindow(input, 0, 60)),
                linearToDb(peakInWindow(r.pcm, 0, 60)));
    LP_CHECK(r.eventCount >= 4);  // scream, gunshots, fight found
    LP_CHECK(countAboveCeiling(r.pcm, ceiling, 4800) == 0);
    LP_CHECK(interpolatedPeakChannel(r.pcm, 0, 4800) <= ceiling + 1e-4);
    LP_CHECK(interpolatedPeakChannel(r.pcm, 1, 4800) <= ceiling + 1e-4);
    // No scream/gunshot/fight leakage above the ceiling, window by window.
    LP_CHECK(peakInWindow(r.pcm, 10, 15) <= ceiling + 1e-6);
    LP_CHECK(peakInWindow(r.pcm, 16.9, 22.2) <= ceiling + 1e-6);
    LP_CHECK(peakInWindow(r.pcm, 30, 38) <= ceiling + 1e-6);
    LP_CHECK(peakInWindow(r.pcm, 57.9, 58.3) <= ceiling + 1e-6);
    // Dialogue survives at a sane level; silence stays silent.
    const double dialogueDb = rmsDbInWindow(r.pcm, 2, 9);
    LP_CHECK(dialogueDb > -32.0 && dialogueDb < -16.0);
    // Levelling boost must survive combination with the ducking curve.
    LP_CHECK(dialogueDb > rmsDbInWindow(input, 2, 9) + 3.0);
    LP_CHECK(peakInWindow(r.pcm, 51, 54) < dbToLinear(-60.0));
    // Levelling really reduces loudness variance.
    LP_CHECK(loudnessStdDev(r.pcm) < loudnessStdDev(input) * 0.7);
    LP_CHECK(allFinite(r.pcm));
}

LP_TEST(harsh_timbre_preserved_gain_only) {
    // Dialogue-only harmonic voice; levelling + ceiling must change only
    // the overall level, never the spectral shape (voice timbre).
    std::vector<float> input(static_cast<std::size_t>(6.0 * kSampleRate) * 2);
    for (std::size_t f = 0; f < input.size() / 2; ++f) {
        const double t = static_cast<double>(f) / kSampleRate;
        const double s = (0.055 * std::sin(2.0 * kPi * 120.0 * t) +
                          0.032 * std::sin(2.0 * kPi * 240.0 * t) +
                          0.020 * std::sin(2.0 * kPi * 480.0 * t) +
                          0.011 * std::sin(2.0 * kPi * 960.0 * t) +
                          0.006 * std::sin(2.0 * kPi * 1920.0 * t)) *
                         (0.75 + 0.25 * std::sin(2.0 * kPi * 2.7 * t));
        input[f * 2] = static_cast<float>(s);
        input[f * 2 + 1] = static_cast<float>(s * 0.95);
    }
    const ChainResult r = runPlayerChain(input, -12.0);
    const double freqs[] = {120.0, 240.0, 480.0, 960.0, 1920.0};
    const double refBefore = goertzelPowerDb(input, 120.0, 2.0, 5.0);
    const double refAfter = goertzelPowerDb(r.pcm, 120.0, 2.0, 5.0);
    for (double fq : freqs) {
        const double shapeBefore = goertzelPowerDb(input, fq, 2.0, 5.0) - refBefore;
        const double shapeAfter = goertzelPowerDb(r.pcm, fq, 2.0, 5.0) - refAfter;
        std::printf("  [timbre] %.0fHz shape before=%.2fdB after=%.2fdB dev=%.3fdB\n",
                    fq, shapeBefore, shapeAfter, std::abs(shapeAfter - shapeBefore));
        LP_CHECK(std::abs(shapeAfter - shapeBefore) < 0.5);
    }
}

LP_TEST(harsh_stress_waveforms_never_exceed) {
    using namespace lightplay::audio;
    const std::size_t frames = static_cast<std::size_t>(2.0 * kSampleRate);
    const double ceiling = dbToLinear(-12.0);
    for (int kind = 0; kind < 6; ++kind) {
        std::vector<float> pcm(frames * 2);
        Lcg noise;
        for (std::size_t f = 0; f < frames; ++f) {
            const double t = static_cast<double>(f) / kSampleRate;
            double s = 0.0;
            switch (kind) {
            case 0: s = std::sin(2.0 * kPi * 440.0 * t) >= 0 ? 1.0 : -1.0; break;
            case 1: s = 1.0; break;                       // DC full scale
            case 2: s = (f % 2 == 0) ? 1.0 : -1.0; break; // Nyquist alternation
            case 3: s = noise.next(); break;              // full-scale noise
            case 4: s = (f % 4800 == 0) ? 1.0 : 0.0; break;  // impulses
            default:  // sweep 20 Hz -> 20 kHz at full scale
                s = std::sin(2.0 * kPi * (20.0 + 19980.0 * t / 2.0) * t);
                break;
            }
            pcm[f * 2] = static_cast<float>(s);
            pcm[f * 2 + 1] = static_cast<float>(-s);
        }
        TruePeakLimiter::Config config;
        config.ceilingDb = -12.0;
        TruePeakLimiter limiter(config);
        limiter.process(pcm.data(), frames);
        LP_CHECK(allFinite(pcm));
        LP_CHECK(countAboveCeiling(pcm, ceiling, 4800) == 0);
        LP_CHECK(interpolatedPeakChannel(pcm, 0, 4800) <= ceiling + 1e-4);
    }
}

LP_TEST(harsh_nan_inf_and_silence_sanitised) {
    using namespace lightplay;
    std::vector<float> pcm = makeDialogueScreamGunshot();
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const float inf = std::numeric_limits<float>::infinity();
    for (std::size_t i = 1000; i < pcm.size(); i += 9973) {
        pcm[i] = nan;
        if (i + 1 < pcm.size()) pcm[i + 1] = (i % 2 == 0) ? inf : -inf;
    }
    // Worst chain: EQ on (IIR state could be poisoned) + levelling + ceiling.
    const ChainResult r = runPlayerChain(pcm, -12.0, true);
    LP_CHECK(allFinite(r.pcm));
    LP_CHECK(countAboveCeiling(r.pcm, dbToLinear(-12.0), 4800) == 0);
    // Downmix with NaN/Inf must stay finite and unclipped.
    std::vector<float> hot(4800 * 6, 1.0f);
    hot[10] = nan;
    hot[11] = inf;
    const auto mixed = audio::downmixToStereo(hot.data(), 4800, {});
    LP_CHECK(allFinite(mixed));
    // Pure silence through everything: still exact silence, no hiss boost.
    const std::vector<float> silence(static_cast<std::size_t>(4.0 * kSampleRate) * 2,
                                     0.0f);
    const ChainResult rs = runPlayerChain(silence, -12.0, true);
    LP_CHECK(maxAbs(rs.pcm) == 0.0);
}

LP_TEST(harsh_channels_and_sample_rates) {
    using namespace lightplay::audio;
    for (std::size_t channels : {1u, 2u, 6u, 8u, 12u}) {
        const std::size_t frames = 48000;
        std::vector<float> pcm(frames * channels, 0.99f);
        TruePeakLimiter::Config config;
        config.channels = channels;
        config.ceilingDb = -12.0;
        TruePeakLimiter limiter(config);
        limiter.process(pcm.data(), frames);
        double peak = 0.0;
        for (std::size_t i = 4800 * channels; i < pcm.size(); ++i) {
            peak = std::max(peak, static_cast<double>(std::abs(pcm[i])));
        }
        LP_CHECK(allFinite(pcm));
        LP_CHECK(peak <= dbToLinear(-12.0) + 1e-6);
    }
    for (double rate : {8000.0, 22050.0, 44100.0, 96000.0, 192000.0}) {
        const std::size_t frames = static_cast<std::size_t>(rate);
        std::vector<float> pcm(frames * 2);
        for (std::size_t f = 0; f < frames; ++f) {
            const float s = static_cast<float>(
                0.99 * std::sin(2.0 * kPi * 1000.0 * static_cast<double>(f) / rate));
            pcm[f * 2] = s;
            pcm[f * 2 + 1] = s;
        }
        TruePeakLimiter::Config config;
        config.sampleRateHz = rate;
        config.ceilingDb = -12.0;
        TruePeakLimiter limiter(config);
        limiter.process(pcm.data(), frames);
        LP_CHECK(allFinite(pcm));
        LP_CHECK(maxAbs(pcm, frames / 4) <= dbToLinear(-12.0) + 1e-6);
    }
}

LP_TEST(harsh_memory_budget_model) {
    // Hard RAM budgets, deterministic (no RSS sampling in CI): the data
    // structures that scale with file length for a 2-hour film.
    constexpr double filmSeconds = 7200.0;
    constexpr std::size_t gainCurveBytes =
        static_cast<std::size_t>(filmSeconds * 100.0) * sizeof(float);
    constexpr std::size_t eventBinBytes =
        static_cast<std::size_t>(filmSeconds * 1000.0) * sizeof(float);
    constexpr std::size_t peakBytes =
        static_cast<std::size_t>(filmSeconds * 50.0) * 6;  // serialised
    std::printf("  [membudget] 2h film: gainCurve=%.2fMB eventBins=%.2fMB "
                "waveform=%.2fMB\n",
                gainCurveBytes / 1048576.0, eventBinBytes / 1048576.0,
                peakBytes / 1048576.0);
    static_assert(gainCurveBytes < 4u * 1024u * 1024u);
    static_assert(eventBinBytes < 32u * 1024u * 1024u);
    static_assert(peakBytes < 4u * 1024u * 1024u);
    // Whole-file float PCM would be ~2.8 GB for 2 h stereo: pre-analysis
    // MUST stream in chunks (documented budget gate in docs/ROADMAP.md).
    constexpr double wholeFileGb = filmSeconds * kSampleRate * 2 * 4 / 1e9;
    static_assert(wholeFileGb > 2.0);
}

LP_TEST(harsh_performance_realtime_factor) {
    // Worst-case chain (EQ on + levelling + ceiling) on 60 s stereo.
    // Bar: >50x realtime here => <2% of one core on this machine even
    // before derating; the measured number is printed for the record.
    const std::vector<float> input = makeHarshProgramme60s();
    const ChainResult r = runPlayerChain(input, -12.0, true);
    const double realtimeFactor = 60.0 / std::max(1e-9, r.processSeconds);
    const double preFactor = 60.0 / std::max(1e-9, r.preAnalysisSeconds);
    std::printf("  [perf] chain 60s in %.3fs = %.0fx realtime (%.3f%% of one "
                "core); preanalysis 60s in %.3fs = %.0fx realtime\n",
                r.processSeconds, realtimeFactor, 100.0 / realtimeFactor,
                r.preAnalysisSeconds, preFactor);
    LP_CHECK(realtimeFactor > 50.0);
    LP_CHECK(preFactor > 20.0);  // 45-min episode pre-analysis << 2-3 min budget
}

namespace {

// Measurement mode for a REAL decoded file: raw float32 interleaved audio
// (ffmpeg -f f32le). Prints the full precision/performance table.
int measureRealFile(const char* path, std::size_t channels) {
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in) {
        std::printf("cannot open %s\n", path);
        return 2;
    }
    const std::size_t bytes = static_cast<std::size_t>(in.tellg());
    std::vector<float> raw(bytes / sizeof(float));
    in.seekg(0);
    in.read(reinterpret_cast<char*>(raw.data()),
            static_cast<std::streamsize>(raw.size() * sizeof(float)));
    std::vector<float> stereo;
    if (channels == 2) {
        stereo = raw;
    } else if (channels == 6) {
        stereo = lightplay::audio::downmixToStereo(raw.data(), raw.size() / 6, {});
    } else {
        std::printf("unsupported channel count %zu (use 2 or 6)\n", channels);
        return 2;
    }
    const double duration = static_cast<double>(stereo.size() / 2) / kSampleRate;
    const double ceilingDb = -12.0;
    const double ceiling = dbToLinear(ceilingDb);
    const ChainResult r = runPlayerChain(stereo, ceilingDb);
    std::printf("=== REAL FILE MEASUREMENT %s (ch=%zu, %.2fs) ===\n", path,
                channels, duration);
    std::printf("events found: %zu\n", r.eventCount);
    std::printf("peak before %.2f dBFS, after %.2f dBFS (ceiling %.1f)\n",
                linearToDb(peakInWindow(stereo, 0, duration)),
                linearToDb(peakInWindow(r.pcm, 0, duration)), ceilingDb);
    std::printf("samples above ceiling: %zu\n",
                countAboveCeiling(r.pcm, ceiling, 4800));
    std::printf("inter-sample peak after: L %.2f dBFS R %.2f dBFS\n",
                linearToDb(interpolatedPeakChannel(r.pcm, 0, 4800)),
                linearToDb(interpolatedPeakChannel(r.pcm, 1, 4800)));
    struct Win { const char* name; double a, b; };
    for (Win w : {Win{"dialogue 2-9", 2, 9}, Win{"scream 10-15", 10, 15},
                  Win{"gunshots 16.9-22.2", 16.9, 22.2},
                  Win{"fight 30-38", 30, 38}, Win{"silence 51-54", 51, 54},
                  Win{"final gunshot 57.9-58.3", 57.9, 58.3}}) {
        std::printf("%-24s peak before %7.2f dBFS after %7.2f dBFS | RMS after "
                    "%7.2f dBFS\n",
                    w.name, linearToDb(peakInWindow(stereo, w.a, w.b)),
                    linearToDb(peakInWindow(r.pcm, w.a, w.b)),
                    rmsDbInWindow(r.pcm, w.a, w.b));
    }
    std::printf("loudness stddev before %.2f dB after %.2f dB\n",
                loudnessStdDev(stereo), loudnessStdDev(r.pcm));
    const double freqs[] = {120.0, 240.0, 480.0, 960.0, 1920.0};
    const double refB = goertzelPowerDb(stereo, 120.0, 2.0, 9.0);
    const double refA = goertzelPowerDb(r.pcm, 120.0, 2.0, 9.0);
    for (double fq : freqs) {
        const double sb = goertzelPowerDb(stereo, fq, 2.0, 9.0) - refB;
        const double sa = goertzelPowerDb(r.pcm, fq, 2.0, 9.0) - refA;
        std::printf("timbre %.0fHz shape before %.2f after %.2f dev %.3f dB\n",
                    fq, sb, sa, std::abs(sa - sb));
    }
    // Performance: 10-minute equivalent = repeat the file to >=600 s.
    const int reps = static_cast<int>(std::ceil(600.0 / duration));
    double chainSecs = 0.0;
    for (int i = 0; i < reps; ++i) {
        chainSecs += runPlayerChain(stereo, ceilingDb, true).processSeconds;
    }
    const double audioSecs = duration * reps;
    std::printf("preanalysis %.3fs for %.1fs audio = %.0fx realtime\n",
                r.preAnalysisSeconds, duration,
                duration / std::max(1e-9, r.preAnalysisSeconds));
    std::printf("chain(EQ on) %.3fs for %.0fs audio = %.0fx realtime = %.3f%% "
                "of one core (this machine)\n",
                chainSecs, audioSecs, audioSecs / chainSecs,
                100.0 * chainSecs / audioSecs);
    std::printf("finite: %s\n", allFinite(r.pcm) ? "yes" : "NO");
    return countAboveCeiling(r.pcm, ceiling, 4800) == 0 && allFinite(r.pcm) ? 0 : 1;
}

LP_TEST(zip_listing_central_directory_and_rejects_garbage) {
    // Craft a stored-entry ZIP by hand (local headers + central dir +
    // EOCD with comment), incl. a directory, an encrypted-flag entry and
    // a name with '|'/'%' (archive:// escaping is the UI's job).
    const std::string path = "lp_test_archive.zip";
    std::string blob;
    const auto put16 = [&blob](std::uint16_t v) {
        blob += static_cast<char>(v & 0xFF); blob += static_cast<char>(v >> 8); };
    const auto put32 = [&blob](std::uint32_t v) {
        for (int i = 0; i < 4; ++i) blob += static_cast<char>((v >> (8 * i)) & 0xFF); };
    struct E { const char* name; std::uint16_t flags; std::uint32_t size; };
    const E entries[] = {{"dir/", 0, 0}, {"dir/ep|1%25.mkv", 0, 12345},
                         {"secret.mp4", 1, 999}, {"song.flac", 0x800, 42}};
    std::vector<std::uint32_t> offsets;
    for (const auto& e : entries) {
        offsets.push_back(static_cast<std::uint32_t>(blob.size()));
        put32(0x04034b50); put16(20); put16(e.flags); put16(0);
        put16(0); put16(0); put32(0); put32(e.size); put32(e.size);
        put16(static_cast<std::uint16_t>(std::string(e.name).size())); put16(0);
        blob += e.name; blob.append(e.size, 'x');
    }
    const std::uint32_t cdStart = static_cast<std::uint32_t>(blob.size());
    for (std::size_t i = 0; i < 4; ++i) {
        const auto& e = entries[i];
        put32(0x02014b50); put16(20); put16(20); put16(e.flags); put16(0);
        put16(0); put16(0); put32(0); put32(e.size); put32(e.size);
        put16(static_cast<std::uint16_t>(std::string(e.name).size()));
        put16(0); put16(0); put16(0); put16(0); put32(0); put32(offsets[i]);
        blob += e.name;
    }
    const std::uint32_t cdSize =
        static_cast<std::uint32_t>(blob.size()) - cdStart;
    put32(0x06054b50); put16(0); put16(0); put16(4); put16(4);
    put32(cdSize); put32(cdStart); put16(3); blob += "abc";
    { std::ofstream f(path, std::ios::binary); f << blob; }
    std::vector<lightplay::archive::ZipEntry> out;
    LP_CHECK(lightplay::archive::listZipEntries(path, out));
    LP_CHECK(out.size() == 4);
    if (out.size() == 4) {
        LP_CHECK(out[0].isDirectory);
        LP_CHECK(out[1].name == "dir/ep|1%25.mkv");
        LP_CHECK(out[1].uncompressedSize == 12345);
        LP_CHECK(out[2].encrypted);
        LP_CHECK(!out[3].encrypted && out[3].uncompressedSize == 42);
    }
    std::remove(path.c_str());
    { std::ofstream f(path, std::ios::binary); f << "not a zip at all........"; }
    LP_CHECK(!lightplay::archive::listZipEntries(path, out));
    std::remove(path.c_str());
    LP_CHECK(!lightplay::archive::listZipEntries("lp_no_such_file.zip", out));
}

LP_TEST(realtime_planner_ducks_before_scream_and_gunshot) {
    using lightplay::analysis::RealtimeConfig;
    using lightplay::analysis::RealtimePlanner;
    RealtimeConfig cfg; cfg.ceilingDb = -12.0;
    RealtimePlanner planner(cfg);
    // 8 s: dialogue 0.07, scream 0.98 at 5.0-6.0, gunshot at 7.0.
    const std::size_t frames = static_cast<std::size_t>(8.0 * kSampleRate);
    std::vector<float> pcm(frames * 2, 0.0f);
    for (std::size_t f = 0; f < frames; ++f) {
        const double t = static_cast<double>(f) / kSampleRate;
        double v = 0.07 * std::sin(2.0 * kPi * 220.0 * t);
        if (t >= 5.0 && t < 6.0) v = 0.98 * std::sin(2.0 * kPi * 900.0 * t);
        if (t >= 7.0 && t < 7.005) v = (f % 2 == 0) ? 0.99 : -0.99;
        pcm[f * 2] = static_cast<float>(v);
        pcm[f * 2 + 1] = static_cast<float>(v);
    }
    // Feed in awkward chunks, as the segment scanner does.
    std::size_t done = 0;
    while (done < frames) {
        const std::size_t n = std::min<std::size_t>(12345, frames - done);
        planner.addChunk(pcm.data() + done * 2, n, static_cast<double>(done) / kSampleRate);
        done += n;
    }
    LP_CHECK_NEAR(planner.analysedUntilSeconds(), 8.0, 0.01);
    LP_CHECK(planner.gainDbAt(1.0) == 0.0);          // quiet: untouched
    LP_CHECK(planner.gainDbAt(3.5) < -1.0);          // ramping 1.5 s early
    const double fullDuck = 20.0 * std::log10(dbToLinear(-12.0) / 0.98);
    LP_CHECK_NEAR(planner.gainDbAt(4.8), fullDuck, 0.6);  // full pre-duck
    LP_CHECK_NEAR(planner.gainDbAt(5.5), fullDuck, 0.6);
    LP_CHECK(planner.gainDbAt(6.8) < -5.0);          // gunshot pre-duck
    LP_CHECK(planner.gainDbAt(7.6) == 0.0);          // released after hold
    for (double t = 0.0; t < 8.0; t += 0.05) {
        LP_CHECK(planner.gainDbAt(t) <= 0.0);        // never boosts
    }
    // Ceiling guarantee on analysed material: peak * gain <= ceiling.
    for (double t = 4.75; t < 6.0; t += 0.01) {
        LP_CHECK(0.98 * dbToLinear(planner.gainDbAt(t)) <=
                 dbToLinear(-12.0) * 1.02);
    }
    // Bounded RAM: feed another 10 minutes, state stays window-sized.
    std::vector<float> quiet(static_cast<std::size_t>(kSampleRate) * 2, 0.01f);
    for (int i = 0; i < 600; ++i) {
        planner.addChunk(quiet.data(), quiet.size() / 2, 8.0 + i);
    }
    std::printf("realtime state after 608 s: %zu bytes\n", planner.stateBytes());
    LP_CHECK(planner.stateBytes() < 64 * 1024);
    // Seek discontinuity resets instead of mixing timelines.
    planner.addChunk(quiet.data(), quiet.size() / 2, 0.0);
    LP_CHECK(planner.gainDbAt(5.5) == 0.0);
    // NaN/Inf cannot poison the planner.
    std::vector<float> bad(4800 * 2, std::numeric_limits<float>::quiet_NaN());
    planner.addChunk(bad.data(), 4800, 1.0);
    LP_CHECK(std::isfinite(planner.gainDbAt(1.0)));
}

LP_TEST(ytdlp_resolver_pin_classification_and_bandwidth) {
    namespace net = lightplay::net;
    const auto pin = net::ytDlpPin();
    LP_CHECK(pin.version == "2026.12.06");
    LP_CHECK(pin.sha256Hex.size() == 64);
    LP_CHECK(pin.downloadUrl.find(pin.version) != std::string_view::npos);
    LP_CHECK(net::isDirectStreamUrl("https://cdn.example.com/a/b.m3u8?tok=1"));
    LP_CHECK(net::isDirectStreamUrl("https://x.example/movie.MP4"));
    LP_CHECK(net::isDirectStreamUrl("rtsp://cam.example/live"));
    LP_CHECK(!net::isDirectStreamUrl("https://www.youtube.com/watch?v=abc"));
    LP_CHECK(net::needsResolver("https://www.youtube.com/watch?v=abc"));
    LP_CHECK(!net::needsResolver("https://cdn.example.com/a.mpd"));
    LP_CHECK(!net::needsResolver("/local/file.mp4"));
    LP_CHECK(net::ytdlFormatForHeight(720).find("height<=?720") !=
             std::string::npos);
    LP_CHECK(net::ytdlFormatForHeight(4320).find("height<=?1080") !=
             std::string::npos);  // clamped: bandwidth/CPU budget
    LP_CHECK(net::estimatedMegabytesPerHour(480) < 500.0);
    LP_CHECK(net::estimatedMegabytesPerHour(1080) > 2000.0);
    const std::string sums =
        std::string(pin.sha256Hex) + "  yt-dlp.exe\n"
        "72dc239eb5d7706361f166198753981d5353ef2d44672d0a5034a57ce595b26d  yt-dlp\n";
    LP_CHECK(net::sha256FromSums(sums, "yt-dlp.exe") == pin.sha256Hex);
    LP_CHECK(net::sha256FromSums(sums, "missing.exe").empty());
    LP_CHECK(net::sha256Matches(std::string(pin.sha256Hex), pin.sha256Hex));
    LP_CHECK(!net::sha256Matches(std::string(64, '0'), pin.sha256Hex));
    LP_CHECK(!net::sha256Matches("short", pin.sha256Hex));
}

LP_TEST(opensubtitles_moviehash_and_search_url) {
    namespace subs = lightplay::subtitles;
    std::vector<std::uint8_t> head(65536, 0), tail(65536, 0);
    // All-zero chunks: hash == fileSize.
    LP_CHECK(subs::movieHash(200000, head.data(), head.size(),
                             tail.data(), tail.size()) == "0000000000030d40");
    head[0] = 1;  // first uint64 word = 1
    LP_CHECK(subs::movieHash(200000, head.data(), head.size(),
                             tail.data(), tail.size()) == "0000000000030d41");
    LP_CHECK(subs::movieHash(1000, head.data(), head.size(),
                             tail.data(), tail.size()).empty());
    LP_CHECK(subs::movieHash(200000, nullptr, 0, tail.data(), tail.size())
                 .empty());
    const std::string url = subs::searchUrl("My Movie & Co", "ar,en",
                                            "0000000000030d41");
    LP_CHECK(url.find("api.opensubtitles.com/api/v1/subtitles?") !=
             std::string::npos);
    LP_CHECK(url.find("languages=ar,en") != std::string::npos);
    LP_CHECK(url.find("moviehash=0000000000030d41") != std::string::npos);
    LP_CHECK(url.find("query=My%20Movie%20%26%20Co") != std::string::npos);
    LP_CHECK(subs::searchUrl("", "ar", "").empty());
}


LP_TEST(gemini_chunks_prompt_request_parse_repair_srt) {
    namespace subs = lightplay::subtitles;
    auto chunks = subs::planChunks(2700.0);  // 45 min episode
    LP_CHECK(chunks.size() == 12);
    LP_CHECK(chunks[0].startSeconds == 0.0 && chunks[0].lengthSeconds == 240.0);
    LP_CHECK(chunks[1].startSeconds == 235.0);  // 5 s overlap
    LP_CHECK(chunks.back().startSeconds + chunks.back().lengthSeconds == 2700.0);
    LP_CHECK(subs::planChunks(0.0).empty());
    LP_CHECK(subs::planChunks(-5.0).empty());
    LP_CHECK(subs::validGeminiModel("gemini-3.8-flash"));
    LP_CHECK(!subs::validGeminiModel("gemini flash;rm"));
    LP_CHECK(!subs::validGeminiModel("other-model"));
    LP_CHECK(subs::geminiEndpoint("gemini-3.8-flash").find(":generateContent") != std::string::npos);
    LP_CHECK(subs::geminiEndpoint("bad model").empty());
    const std::uint8_t abc[] = {'a','b','c'};
    LP_CHECK(subs::base64Encode(abc, 3) == "YWJj");
    LP_CHECK(subs::jsonEscape("a\"b\n") == "a\\\"b\\n");
    auto style = subs::styleProfileFromExamples(
        "1\n00:00:01,000 --> 00:00:03,000\n\xd9\x85\xd8\xb1\xd8\xad\xd8\xa8\xd8\xa7 \xd8\xa8\xd9\x83\n\n2\n00:00:04,000 --> 00:00:06,000\n\xd9\x83\xd9\x8a\xd9\x81 \xd8\xa7\xd9\x84\xd8\xad\xd8\xa7\xd9\x84\xd8\x9f\n");
    LP_CHECK(style.examples == 2);
    LP_CHECK(style.promptBlock.find("Match this Arabic subtitle style") != std::string::npos);
    std::string prompt = subs::buildGeminiPrompt(240.0, style);
    LP_CHECK(prompt.find("JSON array") != std::string::npos);
    std::uint8_t wav[4] = {1,2,3,4};
    std::string req = subs::buildGeminiRequestJson(prompt, wav, 4);
    LP_CHECK(req.find("inlineData") != std::string::npos);
    LP_CHECK(req.find("audio/wav") != std::string::npos);
    LP_CHECK(subs::buildGeminiRequestJson(prompt, nullptr, 0).empty());
    // Fenced JSON, unicode escapes, junk cues, overlap repeats.
    auto cues = subs::parseCuesJson(
        "```json\n[{\"start\":1.0,\"end\":3.0,\"source\":\"Hello\",\"arabic\":\"\\u0645\\u0631\\u062d\\u0628\\u0627\"},"
        "{\"start\":2.5,\"end\":9.0,\"arabic\":\"overlap\"},"
        "{\"start\":\"bad\",\"arabic\":\"x\"},{\"start\":20,\"arabic\":\"\"}]\n```");
    LP_CHECK(cues.size() == 2);
    LP_CHECK(cues[0].arabic.size() == 10);  // 5 Arabic chars x2 bytes
    auto repaired = subs::repairCues(cues, 238.0, 2700.0, 240.0);
    LP_CHECK(repaired.size() == 1);  // first is overlap-region repeat
    LP_CHECK(repaired[0].startSeconds >= 240.0);
    auto all = subs::repairCues(cues, 0.0, 100.0);
    LP_CHECK(all.size() == 2);
    LP_CHECK(all[0].endSeconds + 0.08 <= all[1].startSeconds + 1e-9);
    LP_CHECK(all[1].endSeconds - all[1].startSeconds <= 7.0);
    std::string srt = subs::renderSrt(all);
    LP_CHECK(srt.find("00:00:01,000 -->") != std::string::npos);
    LP_CHECK(subs::estimatedUploadMegabytes(2700.0) > 100.0);
    LP_CHECK(subs::estimatedUploadMegabytes(2700.0) < 130.0);
    LP_CHECK(subs::estimatedUploadMegabytes(0.0) == 0.0);
}

LP_TEST(gemini_wav_downmix_resample_bounded) {
    namespace subs = lightplay::subtitles;
    // 48 kHz stereo PCM16, 0.1 s of constant 0.5 -> 16 kHz mono.
    const int frames = 4800;
    std::vector<std::uint8_t> wav(44 + frames * 4, 0);
    std::memcpy(wav.data(), "RIFF", 4); std::memcpy(wav.data() + 8, "WAVEfmt ", 8);
    auto put32 = [&](std::size_t at, std::uint32_t v){ for (int i = 0; i < 4; ++i) wav[at+std::size_t(i)] = std::uint8_t(v >> (8*i)); };
    auto put16 = [&](std::size_t at, std::uint16_t v){ wav[at] = std::uint8_t(v); wav[at+1] = std::uint8_t(v >> 8); };
    put32(4, 36 + frames * 4); put32(16, 16); put16(20, 1); put16(22, 2);
    put32(24, 48000); put32(28, 192000); put16(32, 4); put16(34, 16);
    std::memcpy(wav.data() + 36, "data", 4); put32(40, frames * 4);
    for (int i = 0; i < frames; ++i) {
        std::int16_t v = 16384;
        std::memcpy(wav.data() + 44 + i * 4, &v, 2);
        std::memcpy(wav.data() + 46 + i * 4, &v, 2);
    }
    auto mono = subs::wavToMono16k(wav.data(), wav.size());
    LP_CHECK(mono.size() == 44 + 1600 * 2);
    LP_CHECK(std::memcmp(mono.data() + 36, "data", 4) == 0);
    std::int16_t first = 0; std::memcpy(&first, mono.data() + 44, 2);
    LP_CHECK(first > 16000 && first < 16800);
    LP_CHECK(subs::wavToMono16k(wav.data(), 20).empty());
    LP_CHECK(subs::wavToMono16k(nullptr, 0).empty());
    wav[0] = 'X';
    LP_CHECK(subs::wavToMono16k(wav.data(), wav.size()).empty());
}

LP_TEST(update_appcast_version_and_library_filter) {
    namespace net = lightplay::net;
    auto item = net::parseAppcast(
        "<rss><channel><item><enclosure url=\"https://example.com/LightPlay-0.2.0.exe\" "
        "sparkle:version=\"0.2.0\" sparkle:edSignature=\"abc123\" length=\"12345\"/></item></channel></rss>");
    LP_CHECK(item.version == "0.2.0");
    LP_CHECK(item.edSignature == "abc123");
    LP_CHECK(item.lengthBytes == 12345);
    LP_CHECK(net::isUpdateAvailable("0.1.0", item));
    LP_CHECK(!net::isUpdateAvailable("0.2.0", item));
    LP_CHECK(net::compareVersions("0.10.0", "0.9.9") > 0);
    LP_CHECK(net::compareVersions("1.0", "1.0.0") == 0);
    auto http = net::parseAppcast("<enclosure url=\"http://x/y.exe\" sparkle:version=\"9.9\"/>");
    LP_CHECK(http.url.empty());  // HTTPS only, never plain HTTP updates
    LP_CHECK(!net::isUpdateAvailable("0.1.0", http));
    LP_CHECK(net::parseAppcast("junk").version.empty());
    LP_CHECK(net::isLibraryMediaPath("C:/Films/Ep1.MKV"));
    LP_CHECK(!net::isLibraryMediaPath("notes.txt"));
    auto lib = net::filterLibrary({"b/ep2.mp4", "a/ep1.mkv", "a/readme.txt", "a/ep1.mkv"}, "ep");
    LP_CHECK(lib.size() == 2);
    LP_CHECK(lib[0] == "a/ep1.mkv");
    LP_CHECK(net::filterLibrary({"x.mp4"}, "nomatch").empty());
}


LP_TEST(extras_shader_thumbnail_crash_names) {
    namespace ex = lightplay::extras;
    LP_CHECK(ex::shaderSourceLooksValid(ex::sharpenShaderSource()));
    LP_CHECK(!ex::shaderSourceLooksValid("junk"));
    LP_CHECK(std::string(ex::thumbnailProviderClsid()).size() == 38);
    LP_CHECK(ex::isThumbnailExtension("C:/Films/Ep1.MKV"));
    LP_CHECK(ex::isThumbnailExtension(".mp4"));
    LP_CHECK(!ex::isThumbnailExtension("song.mp3"));
    LP_CHECK(!ex::isThumbnailExtension("noext"));
    LP_CHECK(ex::thumbnailExtensions().size() == 16);
    LP_CHECK(ex::crashDumpFileName(2026,12,11,8,30,5,1234) ==
             "LightPlay-crash-20261211-083005-1234.dmp");
}

} // namespace

int main(int argc, char** argv) {
    if (argc >= 2) {
        const std::size_t channels =
            argc >= 3 ? static_cast<std::size_t>(std::atoi(argv[2])) : 2;
        return measureRealFile(argv[1], channels);
    }
    return lp_test::runAll();
}

LP_TEST(limiter_recovers_quiet_audio_after_sustained_plateau) {
    using lightplay::audio::TruePeakLimiter;
    constexpr float quiet = 128.0f / 32768.0f;
    constexpr float loud = 29000.0f / 32768.0f;
    constexpr float boosted = 1.3f * 1.3f * 1.3f;
    for (const int rate : {44100, 48000, 96000}) {
        for (const double db : {-30.0, -24.0, -12.0}) {
            for (const bool square : {false, true}) {
                TruePeakLimiter limiter({static_cast<double>(rate), 1, db, 0.0, 5.0, 120.0});
                std::vector<float> pcm(static_cast<std::size_t>(rate) * 4U);
                for (std::size_t i = 0; i < pcm.size(); ++i) {
                    const double seconds = static_cast<double>(i) / rate;
                    const bool plateau = seconds >= 1.0 && seconds < 2.5;
                    const float sign = (plateau && !square) || (i % 20 < 10) ? 1.0f : -1.0f;
                    pcm[i] = sign * (plateau ? loud : quiet) * (seconds >= 0.6 ? boosted : 1.0f);
                }
                for (std::size_t i = 0; i < pcm.size(); i += 257U) {
                    limiter.process(pcm.data() + i, std::min<std::size_t>(257U, pcm.size() - i));
                }
                const auto peak = [&](double from, double to) {
                    float result = 0.0f;
                    for (auto i = static_cast<std::size_t>(rate * from);
                         i < static_cast<std::size_t>(rate * to); ++i)
                        result = std::max(result, std::abs(pcm[i]));
                    return result;
                };
                LP_CHECK_NEAR(peak(0.2, 0.4), quiet, 2e-6);
                LP_CHECK_NEAR(peak(0.8, 0.9), quiet * boosted, 2e-6);
                LP_CHECK_NEAR(peak(3.4, 3.8), quiet * boosted, 2e-5);
                LP_CHECK(peak(0.0, 4.0) <= limiter.effectiveCeilingLinear() + 2e-7);
            }
        }
    }
}


// Characterize the core without a limiter or levelling in the signal path.
// The current UI passes -1 dB when the separate fixed ceiling is off.
// A -12 dB detector target below is an experimental control, not a user setting.
LP_TEST(duck_only_policy_characterization_without_output_limiter) {
    using namespace lightplay::analysis;
    constexpr std::size_t rate = 48000;
    constexpr std::size_t duration = 14;
    const std::size_t frames = rate * duration;
    std::vector<float> pcm(frames * 2);
    for (std::size_t i = 0; i < frames; ++i) {
        const double t = static_cast<double>(i) / static_cast<double>(rate);
        const bool loud = (t >= 5.0 && t < 5.55) || (t >= 10.25 && t < 10.33);
        const double db = loud ? -5.0 : -30.0;
        const double hz = loud ? 900.0 : 220.0;
        const double value = dbToLinear(db) * std::sin(2.0 * kPi * hz * t);
        pcm[i * 2] = static_cast<float>(value);
        pcm[i * 2 + 1] = static_cast<float>(value * 0.95);
    }
    StreamingAnalyser whole(EventMapConfig{});
    RealtimeConfig asWired;
    asWired.ceilingDb = -1.0;
    RealtimeConfig independent;
    independent.ceilingDb = -12.0;
    RealtimePlanner stock(asWired);
    RealtimePlanner probe(independent);
    auto feed = [&](std::size_t first, std::size_t end) {
        const double t = static_cast<double>(first) / static_cast<double>(rate);
        const auto* input = pcm.data() + first * 2;
        stock.addChunk(input, end - first, t);
        probe.addChunk(input, end - first, t);
        whole.addChunk(input, end - first);
    };
    const std::size_t early = 4 * rate + rate / 2;
    feed(0, early);
    LP_CHECK_NEAR(probe.gainDbAt(4.9), 0.0, 1e-6); // event not observed yet
    for (std::size_t start = early; start < frames;) {
        const auto end = std::min(frames, start + 12345);
        feed(start, end);
        start = end;
    }
    const auto actualWhole = whole.finalise(-1.0, false);
    const auto controlWhole = whole.finalise(-12.0, false);
    LP_CHECK(actualWhole.map.events.size() >= 2);
    LP_CHECK_NEAR(probe.analysedUntilSeconds(), 14.0, 0.02);
    for (double t : {1.0, 8.0, 13.0}) {
        LP_CHECK_NEAR(actualWhole.gainCurve.gainDbAt(t), 0.0, 1e-6);
        LP_CHECK_NEAR(controlWhole.gainCurve.gainDbAt(t), 0.0, 1e-6);
        LP_CHECK_NEAR(stock.gainDbAt(t), 0.0, 1e-6);
        LP_CHECK_NEAR(probe.gainDbAt(t), 0.0, 1e-6);
    }
    for (double t : {5.20, 10.28}) {
        const double currentWhole = actualWhole.gainCurve.gainDbAt(t);
        const double currentRt = stock.gainDbAt(t);
        const double candidateWhole = controlWhole.gainCurve.gainDbAt(t);
        const double candidateRt = probe.gainDbAt(t);
        std::printf("duck-only at %.2fs: UI ceiling-off parameters whole %.2f / ahead %.2f dB;"
                    " independent control whole %.2f / ahead %.2f dB\n",
                    t, currentWhole, currentRt, candidateWhole, candidateRt);
        LP_CHECK_NEAR(currentWhole, 0.0, 1e-6);
        LP_CHECK_NEAR(currentRt, 0.0, 1e-6);
        LP_CHECK_NEAR(candidateWhole, -7.0, 0.25);
        LP_CHECK_NEAR(candidateRt, -7.0, 0.25);
    }
    using lightplay::experiments::DuckStrength;
    using lightplay::experiments::duckTargetDb;
    LP_CHECK(!duckTargetDb(DuckStrength::off));
    LP_CHECK(!duckTargetDb(static_cast<DuckStrength>(999)));
    int order = 0;
    for (DuckStrength strength : {DuckStrength::gentle, DuckStrength::standard, DuckStrength::strong}) {
        const auto target = duckTargetDb(strength);
        LP_CHECK(target.has_value());
        if (!target.has_value())
            return;
        const double expected = order == 0 ? -4.0 : order == 1 ? -7.0 : -13.0;
        ++order;
        RealtimeConfig settings;
        settings.ceilingDb = *target;
        RealtimePlanner candidate(settings);
        candidate.addChunk(pcm.data(), frames, 0.0);
        const auto fileGain = whole.finalise(*target, false);
        for (double t : {5.20, 10.28}) {
            LP_CHECK_NEAR(fileGain.gainCurve.gainDbAt(t), expected, 0.25);
            LP_CHECK_NEAR(candidate.gainDbAt(t), expected, 0.25);
        }
        for (int i = 0; i < 1400; ++i) {
            const double t = static_cast<double>(i) / 100.0;
            LP_CHECK(fileGain.gainCurve.gainDbAt(t) <= 1e-6);
            LP_CHECK(candidate.gainDbAt(t) <= 1e-6);
        }
        for (double t : {1.0, 8.0, 13.0}) {
            LP_CHECK_NEAR(fileGain.gainCurve.gainDbAt(t), 0.0, 1e-6);
            LP_CHECK_NEAR(candidate.gainDbAt(t), 0.0, 1e-6);
        }
        std::printf("independent strength %d: file %.2f / ahead %.2f dB, quiet unchanged\n",
                    order, fileGain.gainCurve.gainDbAt(5.20), candidate.gainDbAt(5.20));
    }

    // Model a fast local decoder at the same playhead. This is not a UI
    // timing measurement: it tests retention of an already-analysed event.
    RealtimePlanner shortLead(independent), longLead(independent);
    shortLead.addChunk(pcm.data(), frames, 0.0);
    longLead.addChunk(pcm.data(), frames, 0.0);
    std::vector<float> quietTail(rate * 2, 0.015f);
    const double playhead = 5.20;
    for (std::size_t end = duration + 1; end <= 65; ++end) {
        const auto t = static_cast<double>(end - 1);
        longLead.addChunk(quietTail.data(), rate, t);
        if (static_cast<double>(end) <= playhead + lightplay::experiments::kCandidateScanLeadSeconds)
            shortLead.addChunk(quietTail.data(), rate, t);
    }
    const double retained = shortLead.gainDbAt(playhead);
    const double expired = longLead.gainDbAt(playhead);
    std::printf("decoder lead at same playhead: short %.2fs/%.2fdB; long %.2fs/%.2fdB\n",
                shortLead.analysedUntilSeconds()-playhead, retained,
                longLead.analysedUntilSeconds()-playhead, expired);
    LP_CHECK_NEAR(retained, -7.0, 0.25);
    LP_CHECK_NEAR(expired, 0.0, 1e-6);
    LP_CHECK(shortLead.stateBytes() < 64 * 1024);

    for (int i = 0; i < 1400; ++i) {
        const double t = static_cast<double>(i) / 100.0;
        LP_CHECK(controlWhole.gainCurve.gainDbAt(t) <= 1e-6);
        LP_CHECK(probe.gainDbAt(t) <= 1e-6);
    }
}

LP_TEST(duck_schedule_bounds_startup_seek_and_end_of_file) {
    using namespace lightplay::experiments;
    using C = ScanCoverage;
    const double bad = std::numeric_limits<double>::quiet_NaN();
    LP_CHECK_NEAR(nextChunkSeconds(0.0, 0.0, 80.0), 10.0, 1e-9);
    LP_CHECK_NEAR(nextChunkSeconds(18.0, 0.0, 80.0), 2.0, 1e-9);
    LP_CHECK_NEAR(nextChunkSeconds(19.995, 0.0, 80.0), 0.0, 1e-9);
    LP_CHECK_NEAR(nextChunkSeconds(18.01, 0.0, 80.0), 0.0, 1e-9);
    LP_CHECK_NEAR(nextChunkSeconds(75.0, 56.0, 76.0), 1.0, 1e-9);
    LP_CHECK_NEAR(nextChunkSeconds(29.995, 20.0, 30.0), 0.005, 1e-6);
    LP_CHECK_NEAR(nextChunkSeconds(bad, 0.0, 80.0), 0.0, 1e-9);
    LP_CHECK_NEAR(nextChunkSeconds(80.0, 79.0, 80.0), 0.0, 1e-9);
    LP_CHECK(scanCoverage(true, 0.0, 80.0, 0.0, 0.0) == C::hold);
    LP_CHECK(scanCoverage(true, 0.0, 80.0, 0.0, 1.99) == C::hold);
    LP_CHECK(scanCoverage(true, 0.0, 80.0, 0.0, 2.0) == C::ready);
    LP_CHECK(scanCoverage(false, 31.0, 80.0, 20.0, 40.0) == C::hold);
    LP_CHECK(scanCoverage(true, 31.0, 80.0, 31.001, 40.0) == C::hold);
    LP_CHECK(scanCoverage(true, 31.0, 80.0, 30.0, 32.5) == C::hold);
    LP_CHECK(scanCoverage(true, 31.0, 80.0, 30.0, 33.0) == C::ready);
    LP_CHECK(scanCoverage(true, 79.5, 80.0, 79.0, 80.0) == C::ready);
    LP_CHECK(scanCoverage(true, 79.5, 80.0, 79.0, 79.9) == C::hold);

    // Model variable playback progress and an instantaneous decoder. Every
    // request, including partial chunks, ends within the lead budget.
    constexpr double duration = 144.123;
    double decoded = 0.0;
    int calls = 0;
    int partial = 0;
    for (int tick = 0; tick < 500; ++tick) {
        const double playhead = static_cast<double>(tick) * 0.31;
        if (playhead >= duration)
            break;
        for (int i = 0; i < 3; ++i) {
            const double seconds = nextChunkSeconds(decoded, playhead, duration);
            if (seconds <= 0.0)
                break;
            ++calls;
            partial += seconds < 10.0 ? 1 : 0;
            decoded += seconds;
            LP_CHECK(decoded <= playhead + kCandidateScanLeadSeconds + 1e-9);
            LP_CHECK(decoded <= duration + 1e-9);
        }
        const double retainedStart = std::max(0.0, decoded - 30.0);
        LP_CHECK(scanCoverage(true, playhead, duration, retainedStart, decoded) == C::ready);
    }
    // A delayed decoder cannot be considered ready, and the old
    // generation cannot release the hold even with a large buffered range.
    const double afterSeek = 97.25;
    LP_CHECK(scanCoverage(false, afterSeek, duration, 80.0, 110.0) == C::hold);
    LP_CHECK(scanCoverage(true, afterSeek, duration, 97.0, 98.0) == C::hold);
    LP_CHECK(scanCoverage(true, afterSeek, duration, 97.0, 99.25) == C::ready);
    LP_CHECK_NEAR(decoded, duration, 1e-9);
    LP_CHECK(calls > 10 && calls <= 75);
    LP_CHECK(partial > 5);
    std::printf("duck scheduler: %d chunks, %d partial; retained coverage through %.3fs\n",
                calls, partial, decoded);
}
