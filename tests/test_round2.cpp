// Round 2 violent testing (user demand 2026-12-11): after tests+fixes,
// repeat deeper and more violent, all possible/impossible scenarios,
// even very simple ones. Property-based + mutation + boundaries +
// concurrency + audio extremes + adversarial corpora + regressions.
// Deterministic seeds; CI-fast; runs under ASan+UBSan on Linux.
#include "test_harness.hpp"

#include "lightplay/analysis/event_map.hpp"
#include "lightplay/device/device_policy.hpp"
#include "lightplay/analysis/realtime.hpp"
#include "lightplay/archive/zip_listing.hpp"
#include "lightplay/audio/audio_chain.hpp"
#include "lightplay/audio/biquad.hpp"
#include "lightplay/audio/downmix.hpp"
#include "lightplay/audio/equalizer.hpp"
#include "lightplay/audio/limiter.hpp"
#include "lightplay/audio/loudness.hpp"
#include "lightplay/extras/extras.hpp"
#include "lightplay/net/update_check.hpp"
#include "lightplay/net/ytdlp_resolver.hpp"
#include "lightplay/resource/budgets.hpp"
#include "lightplay/security/security.hpp"
#include "lightplay/subtitles/gemini_translate.hpp"
#include "lightplay/subtitles/opensubtitles.hpp"
#include "lightplay/tools/encode_job.hpp"
#include "lightplay/waveform/peaks.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {
using namespace lightplay;
constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr double kInf = std::numeric_limits<double>::infinity();

struct Rng {
    std::uint64_t s;
    explicit Rng(std::uint64_t seed = 0x123456789ABCDEFull) : s(seed ? seed : 1) {}
    std::uint64_t next() { s ^= s << 13; s ^= s >> 7; s ^= s << 17; return s; }
    std::size_t below(std::size_t n) { return n ? std::size_t(next() % n) : 0; }
    double unit() { return double(next() >> 11) / double(1ull << 53); }
    double range(double lo, double hi) { return lo + (hi - lo) * unit(); }
    float sample() { return float(range(-1.5, 1.5)); }
    std::string bytes(std::size_t n) {
        std::string o(n, '\0');
        for (auto& c : o) c = char(next() & 0xFF);
        return o;
    }
    // Mutate: bit flips, truncations, extensions, byte swaps, zeroing.
    std::string mutate(std::string v) {
        const int ops = 1 + int(below(6));
        for (int i = 0; i < ops; ++i) {
            switch (below(6)) {
            case 0: if (!v.empty()) v[below(v.size())] ^= char(1u << below(8)); break;
            case 1: if (!v.empty()) v.resize(below(v.size() + 1)); break;
            case 2: v += bytes(below(64)); break;
            case 3: if (v.size() > 1) std::swap(v[below(v.size())], v[below(v.size())]); break;
            case 4: if (!v.empty()) v[below(v.size())] = '\0'; break;
            default: if (!v.empty()) v.insert(below(v.size() + 1), bytes(below(16))); break;
            }
        }
        return v;
    }
};

bool allFinite(const std::vector<float>& v) {
    return std::all_of(v.begin(), v.end(), [](float x) { return std::isfinite(x); });
}
double peakOf(const std::vector<float>& v) {
    double p = 0;
    for (float x : v) p = std::max(p, double(std::abs(x)));
    return p;
}
// Catmull-Rom inter-sample peak, independent reimplementation for checks.
double cubicPeak(const std::vector<float>& v, std::size_t ch) {
    double peak = peakOf(v);
    const std::size_t frames = ch ? v.size() / ch : 0;
    for (std::size_t c = 0; c < ch; ++c)
        for (std::size_t f = 1; f + 2 < frames; ++f) {
            const double p0 = v[(f - 1) * ch + c], p1 = v[f * ch + c];
            const double p2 = v[(f + 1) * ch + c], p3 = v[(f + 2) * ch + c];
            for (int i = 1; i < 16; ++i) {
                const double t = i / 16.0, t2 = t * t, t3 = t2 * t;
                const double x = 0.5 * ((2 * p1) + (-p0 + p2) * t +
                    (2 * p0 - 5 * p1 + 4 * p2 - p3) * t2 +
                    (-p0 + 3 * p1 - 3 * p2 + p3) * t3);
                peak = std::max(peak, std::abs(x));
            }
        }
    return peak;
}
std::vector<float> programme(Rng& rng, std::size_t frames, std::size_t ch, int kind) {
    std::vector<float> v(frames * ch);
    for (std::size_t f = 0; f < frames; ++f)
        for (std::size_t c = 0; c < ch; ++c) {
            float x = 0;
            switch (kind % 8) {
            case 0: x = rng.sample(); break;                                  // noise
            case 1: x = (f / 7) % 2 ? 1.0f : -1.0f; break;                    // square
            case 2: x = f % 997 == 0 ? 1.0f : 0.0f; break;                    // impulses
            case 3: x = 0.9f; break;                                          // DC
            case 4: x = float(std::sin(double(f) * 0.11 + double(c))); break;         // tone
            case 5: x = f < frames / 2 ? 0.01f * rng.sample() : rng.sample(); break;
            case 6: x = float(std::sin(double(f) * 2.9)); break;              // near Nyquist
            default: x = (f % 3 == 0) ? -1.0f : 1.0f; break;                  // cubic overshoot pattern
            }
            v[f * ch + c] = x;
        }
    return v;
}
}  // namespace

// --- Audio extremes + boundaries -------------------------------------------
LP_TEST(round2_limiter_all_rates_channels_ceilings_chunked) {
    Rng rng(11);
    const double rates[] = {8000, 11025, 16000, 22050, 32000, 44100, 48000, 88200, 96000, 176400, 192000};
    const double ceilings[] = {0.0, -0.1, -3, -12, -24, -48, -60};
    for (double rate : rates)
        for (std::size_t ch : {1u, 2u, 3u, 6u, 8u, 12u, 16u})
            for (double ceilDb : ceilings) {
                audio::TruePeakLimiter::Config cfg;
                cfg.sampleRateHz = rate; cfg.channels = ch; cfg.ceilingDb = ceilDb;
                auto whole = programme(rng, 4000, ch, int(rng.below(8)));
                auto chunked = whole;
                audio::TruePeakLimiter a(cfg), b(cfg);
                a.process(whole.data(), 4000);
                std::size_t pos = 0;
                while (pos < 4000) {
                    const std::size_t n = std::min<std::size_t>(1 + rng.below(700), 4000 - pos);
                    b.process(chunked.data() + pos * ch, n);
                    pos += n;
                }
                LP_CHECK(whole == chunked);  // chunk boundaries invisible
                LP_CHECK(allFinite(whole));
                const double ceilLin = std::pow(10.0, (ceilDb - cfg.marginDb) / 20.0);
                // Skip priming latency; then sample+cubic peak <= ceiling.
                std::vector<float> tail(whole.begin() + std::ptrdiff_t(a.latencySamples() * ch), whole.end());
                LP_CHECK(peakOf(tail) <= ceilLin * 1.0001);
                if (cubicPeak(tail, ch) > ceilLin * 1.02)
                    std::printf("  [limiter-fail] rate=%.0f ch=%zu ceil=%.1f cubic=%.6f limit=%.6f\n",
                                rate, ch, ceilDb, cubicPeak(tail, ch), ceilLin * 1.02);
                LP_CHECK(cubicPeak(tail, ch) <= ceilLin * 1.02);
            }
}

LP_TEST(round2_limiter_hostile_config_never_nan_or_huge_alloc) {
    // Impossible configs must degrade safely, never UB / giant alloc / NaN out.
    const double bad[] = {kNaN, kInf, -kInf, 0.0, -1.0, 1e18, 1e-9};
    for (double v : bad) {
        for (int field = 0; field < 5; ++field) {
            audio::TruePeakLimiter::Config cfg;
            cfg.channels = 2;
            if (field == 0) cfg.sampleRateHz = v;
            if (field == 1) cfg.ceilingDb = v;
            if (field == 2) cfg.marginDb = v;
            if (field == 3) cfg.lookAheadMs = v;
            if (field == 4) cfg.releaseMs = v;
            audio::TruePeakLimiter lim(cfg);
            LP_CHECK(lim.latencySamples() <= 192000);  // bounded delay line
            LP_CHECK(std::isfinite(lim.effectiveCeilingLinear()));
            LP_CHECK(lim.effectiveCeilingLinear() > 0.0);
            std::vector<float> buf(4096, 1.0f);
            lim.process(buf.data(), 2048);
            LP_CHECK(allFinite(buf));
            LP_CHECK(peakOf(buf) <= 1.0001);
            lim.setCeilingDb(v);
            std::vector<float> buf2(4096, -1.0f);
            lim.process(buf2.data(), 2048);
            LP_CHECK(allFinite(buf2));
        }
    }
    audio::TruePeakLimiter::Config cfg; cfg.channels = 100000;  // absurd
    audio::TruePeakLimiter lim(cfg);
    std::vector<float> buf(64, 0.5f);
    lim.process(buf.data(), 1);  // must not read/write out of bounds
    LP_CHECK(allFinite(buf));
}

LP_TEST(round2_biquad_eq_extremes_finite) {
    Rng rng(22);
    const double vals[] = {kNaN, kInf, -kInf, 0, -0.0, 1e-12, 1e12, -1000, 1000};
    for (auto type : {audio::FilterType::Peaking, audio::FilterType::LowShelf,
                      audio::FilterType::HighShelf, audio::FilterType::LowPass,
                      audio::FilterType::HighPass})
        for (double sr : vals) for (double f : vals) for (double q : vals) {
            const auto c = audio::designBiquad(type, sr, f, q, rng.range(-60, 60));
            LP_CHECK(std::isfinite(c.b0) && std::isfinite(c.b1) && std::isfinite(c.b2) &&
                     std::isfinite(c.a1) && std::isfinite(c.a2));
            LP_CHECK(std::isfinite(audio::magnitudeDb(c, sr, f)));
        }
    for (double gain : {-1000.0, -60.0, -24.0, 24.0, 60.0, 1000.0, kNaN, kInf}) {
        audio::Equalizer eq(48000, 2);
        eq.setEnabled(true);
        for (std::size_t i = 0; i < eq.bandCount(); ++i) eq.setBandGain(i, gain);
        auto buf = programme(rng, 8192, 2, 0);
        eq.process(buf.data(), 8192);
        LP_CHECK(allFinite(buf));
        eq.setSampleRate(kNaN); eq.setChannels(0);
        eq.process(buf.data(), 8192);
        LP_CHECK(allFinite(buf));
        eq.setChannels(7); eq.setSampleRate(8000);
        std::vector<float> buf7(8192 * 7, 0.5f);
        eq.process(buf7.data(), 8192);
        LP_CHECK(allFinite(buf7));
    }
    // Hostile coefficients + smoothing extremes straight into Biquad.
    for (double smooth : {kNaN, kInf, -5.0, 0.0, 1e18}) {
        audio::Biquad bq(2);
        bq.setSmoothingSamples(smooth);
        bq.setTargetCoefficients({kNaN, kInf, 0, 0, 0});
        std::vector<float> buf(2048, 0.25f);
        bq.process(buf.data(), 1024);
        LP_CHECK(allFinite(buf));
    }
    // Denormals / subnormals must not stall or blow up.
    audio::Biquad bq(2);
    bq.setTargetCoefficients(audio::designBiquad(audio::FilterType::Peaking, 48000, 1000, 1, 12));
    bq.snapToTarget();
    std::vector<float> den(48000 * 2, std::numeric_limits<float>::denorm_min());
    const auto t0 = std::chrono::steady_clock::now();
    bq.process(den.data(), 48000);
    LP_CHECK(std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() < 2.0);
    LP_CHECK(allFinite(den));
}

LP_TEST(round2_downmix_loudness_gaincurve_boundaries) {
    Rng rng(33);
    for (auto layout : {audio::ChannelLayout::Mono, audio::ChannelLayout::Stereo,
                        audio::ChannelLayout::FivePointOne, audio::ChannelLayout::SevenPointOne})
        for (double boost : {-100.0, 0.0, 12.0, 100.0, kNaN, kInf})
            for (double lfe : {-100.0, -12.0, 0.0, 100.0, kNaN, kInf}) {
                const std::size_t ch = audio::channelCount(layout);
                auto in = programme(rng, 1000, ch, 1);
                audio::DownmixConfig cfg; cfg.layout = layout;
                cfg.centreBoostDb = boost; cfg.lfeGainDb = lfe;
                const auto out = audio::downmixToStereo(in.data(), 1000, cfg);
                LP_CHECK(out.size() == 2000);
                LP_CHECK(allFinite(out));
                if (std::isfinite(boost) && std::isfinite(lfe) && boost <= 12)
                    LP_CHECK(peakOf(out) <= 1.0001);  // full-scale in, no clip out
            }
    LP_CHECK(audio::downmixToStereo(nullptr, 10, {}).size() == 20);
    LP_CHECK(audio::downmixToStereo(nullptr, 0, {}).empty());

    // GainCurve: every impossible time/hop.
    audio::GainCurve curve; curve.hopMs = 10; curve.gainDb = {-6, 0, 6};
    for (double t : {kNaN, kInf, -kInf, -1.0, 0.0, 1e18}) LP_CHECK(std::isfinite(curve.gainDbAt(t)));
    for (double hop : {0.0, -10.0, kNaN, kInf, 1e-12, 1e12}) {
        curve.hopMs = hop;
        LP_CHECK(std::isfinite(curve.gainDbAt(1.0)));
        std::vector<float> buf(2000, 0.5f);
        audio::applyGainCurve(buf.data(), 1000, 2, 48000, curve, kNaN);
        LP_CHECK(allFinite(buf));
    }
    LP_CHECK(std::isfinite(audio::programmeLoudnessDb({}, kNaN)));
    LP_CHECK(std::isfinite(audio::programmeLoudnessDb({float(kNaN), float(kInf), -20.0f}, 1e9)));
    LP_CHECK(std::isfinite(audio::programmeLoudnessDb({-20, -10}, -50)));
    for (double sr : {0.0, -48000.0, kNaN, kInf, 1e15}) {
        audio::LevellingConfig cfg; cfg.sampleRateHz = sr;
        auto in = programme(rng, 1000, 2, 0);
        LP_CHECK(allFinite(audio::shortTermLoudnessDb(in.data(), 1000, cfg)));
        const auto c = audio::computeLevellingCurve(in.data(), 1000, cfg);
        LP_CHECK(allFinite(c.gainDb));
    }
    // Levelling gain always within [maxCut, maxBoost] for sane config.
    {
        auto in = programme(rng, 48000, 2, 5);
        const auto c = audio::computeLevellingCurve(in.data(), 48000, {});
        for (float g : c.gainDb) LP_CHECK(g >= -24.01f && g <= 12.01f);
    }
}

LP_TEST(round2_chain_chunked_equals_whole_and_hostile) {
    Rng rng(44);
    for (int trial = 0; trial < 30; ++trial) {
        audio::AudioChain::Config cfg; cfg.channels = 2;
        audio::AudioChain a(cfg), b(cfg);
        for (auto* chain : {&a, &b}) {
            chain->equalizer().setEnabled(true);
            chain->equalizer().setBandGain(3, 6);
            chain->setLevellingEnabled(true);
            audio::GainCurve gc; gc.hopMs = 10; gc.gainDb.assign(200, -3.0f);
            chain->setGainCurve(gc);
            chain->ceiling().setCeilingDb(-12);
        }
        auto whole = programme(rng, 9600, 2, trial);
        auto chunked = whole;
        a.process(whole.data(), 9600);
        std::size_t pos = 0;
        while (pos < 9600) {
            const std::size_t n = std::min<std::size_t>(1 + rng.below(999), 9600 - pos);
            b.process(chunked.data() + pos * 2, n);
            pos += n;
        }
        // Levelling interpolation is hop-quantised: allow tiny drift, but
        // ceiling must hold in both and outputs must stay close.
        LP_CHECK(allFinite(whole) && allFinite(chunked));
        double maxDiff = 0;
        for (std::size_t i = 0; i < whole.size(); ++i)
            maxDiff = std::max(maxDiff, double(std::abs(whole[i] - chunked[i])));
        LP_CHECK(maxDiff < 0.05);
        LP_CHECK(peakOf(whole) <= 0.26 && peakOf(chunked) <= 0.26);
    }
    audio::AudioChain::Config bad; bad.sampleRateHz = 0; bad.channels = 0;
    audio::AudioChain chain(bad);
    std::vector<float> buf(100, 1.0f);
    chain.process(buf.data(), 50);
    chain.process(nullptr, 10);
    chain.process(buf.data(), 0);
    LP_CHECK(allFinite(buf));
}

// --- Analysis: random splits must equal whole ------------------------------
LP_TEST(round2_streaming_random_splits_equal_whole) {
    Rng rng(55);
    for (int trial = 0; trial < 40; ++trial) {
        const std::size_t frames = 4800 + rng.below(48000);
        auto pcm = programme(rng, frames, 2, trial);
        // Sprinkle NaN/Inf/denormals: must be invisible to results.
        for (int i = 0; i < 20; ++i) pcm[rng.below(pcm.size())] = float(kNaN);
        analysis::StreamingAnalyser whole({});
        whole.addChunk(pcm.data(), frames);
        const auto expect = whole.finalise(-12, trial % 2 == 0);
        analysis::StreamingAnalyser split({});
        std::size_t pos = 0;
        while (pos < frames) {
            const std::size_t n = std::min<std::size_t>(1 + rng.below(5000), frames - pos);
            split.addChunk(pcm.data() + pos * 2, n);
            pos += n;
        }
        const auto got = split.finalise(-12, trial % 2 == 0);
        LP_CHECK(got.map.events.size() == expect.map.events.size());
        LP_CHECK(got.gainCurve.gainDb == expect.gainCurve.gainDb);
        LP_CHECK(got.peaks.size() == expect.peaks.size());
        LP_CHECK_NEAR(got.durationSeconds, expect.durationSeconds, 1e-9);
        for (float g : got.gainCurve.gainDb) {
            LP_CHECK(std::isfinite(g));
            if (trial % 2 == 1) LP_CHECK(g <= 0.001f);  // ducking-only never boosts
        }
        LP_CHECK(split.stateBytes() < 64ull << 20);
    }
    // Empty / 1 frame / hostile config / hostile ceiling.
    analysis::StreamingAnalyser empty({});
    LP_CHECK(empty.finalise(-12, true).gainCurve.gainDb.empty());
    std::vector<float> one = {1.0f, -1.0f};
    analysis::StreamingAnalyser single({});
    single.addChunk(one.data(), 1);
    LP_CHECK(allFinite(single.finalise(kNaN, true).gainCurve.gainDb));
    analysis::EventMapConfig bad; bad.sampleRateHz = kNaN; bad.channels = 0;
    analysis::StreamingAnalyser hostile(bad);
    hostile.addChunk(one.data(), 1);
    LP_CHECK(hostile.secondsAnalysed() == 0.0);
    LP_CHECK(analysis::analyseEvents(one.data(), 1, bad).events.empty());
    LP_CHECK(analysis::analyseEvents(nullptr, 100, {}).events.empty());
    // duckingCurve / combineMin impossible inputs stay finite + bounded.
    analysis::EventMap map;
    map.events.push_back({kNaN, kInf, kNaN, 0, analysis::EventKind::Transient});
    map.events.push_back({-5, -1, 0, 0, analysis::EventKind::SustainedLoud});
    for (double dur : {0.0, -1.0, kNaN, kInf, 1e15})
        for (double hop : {0.0, -10.0, kNaN, kInf, 10.0}) {
            const auto c = analysis::duckingCurve(map, dur, -12, hop);
            LP_CHECK(c.gainDb.size() <= 10000000);
            LP_CHECK(allFinite(c.gainDb));
        }
    audio::GainCurve a; a.gainDb = {float(kNaN), 5};
    audio::GainCurve b; b.gainDb = {-3};
    LP_CHECK(allFinite(analysis::combineMin(a, b).gainDb));
}

LP_TEST(round2_realtime_random_splits_seeks_and_bounds) {
    Rng rng(66);
    auto pcm = programme(rng, 48000 * 6, 2, 5);  // quiet then loud
    analysis::RealtimePlanner whole({});
    whole.addChunk(pcm.data(), 48000 * 6, 0.0);
    analysis::RealtimePlanner split({});
    std::size_t pos = 0;
    while (pos < 48000 * 6) {
        const std::size_t n = std::min<std::size_t>(1 + rng.below(20000), 48000 * 6 - pos);
        split.addChunk(pcm.data() + pos * 2, n, double(pos) / 48000.0);
        pos += n;
    }
    for (double t = 0; t < 6.0; t += 0.013) {
        LP_CHECK_NEAR(split.gainDbAt(t), whole.gainDbAt(t), 0.01);
        LP_CHECK(whole.gainDbAt(t) <= 0.0 && whole.gainDbAt(t) >= -60.0);
    }
    // Gain must already be down before the loud half (t=3s) starts.
    LP_CHECK(whole.gainDbAt(2.9) < -1.0);
    LP_CHECK(whole.gainDbAt(3.0) < -3.0);
    // Seek backwards / gap / NaN start: reset, never crash, gain sane.
    split.addChunk(pcm.data(), 4800, 100.0);
    LP_CHECK(std::isfinite(split.gainDbAt(100.0)));
    split.addChunk(pcm.data(), 4800, kNaN);
    split.addChunk(nullptr, 10, 0);
    LP_CHECK(split.gainDbAt(kNaN) == 0.0);
    LP_CHECK(split.gainDbAt(kInf) == 0.0);
    // Long programme: state stays bounded (ring), time stays linear-ish.
    analysis::RealtimePlanner longRun({});
    auto chunk = programme(rng, 48000, 2, 0);
    const auto t0 = std::chrono::steady_clock::now();
    for (int s = 0; s < 600; ++s) longRun.addChunk(chunk.data(), 48000, double(s));
    LP_CHECK(longRun.stateBytes() < 1024 * 1024);
    LP_CHECK(std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() < 5.0);
    // Hostile config.
    analysis::RealtimeConfig bad;
    bad.sampleRateHz = 1e18; bad.ceilingDb = kNaN; bad.windowSeconds = -5;
    bad.lookAheadSeconds = kNaN;
    analysis::RealtimePlanner hostile(bad);
    hostile.addChunk(chunk.data(), 4800, 0.0);
    LP_CHECK(std::isfinite(hostile.gainDbAt(0.0)));
    LP_CHECK(hostile.gainDbAt(0.0) <= 0.0);
}

LP_TEST(round2_concurrency_independent_instances_and_const_reads) {
    // Core objects are per-instance (no shared mutable state): hammering
    // many instances in parallel must give identical results to serial.
    Rng rng(77);
    auto pcm = programme(rng, 48000, 2, 0);
    auto runOne = [&]() {
        audio::AudioChain chain({});
        chain.ceiling().setCeilingDb(-12);
        auto buf = pcm;
        chain.process(buf.data(), 48000);
        analysis::RealtimePlanner planner({});
        planner.addChunk(pcm.data(), 48000, 0.0);
        analysis::StreamingAnalyser analyser({});
        analyser.addChunk(pcm.data(), 48000);
        return std::pair{peakOf(buf), planner.gainDbAt(0.5) +
                         double(analyser.finalise(-12, true).map.events.size())};
    };
    const auto expect = runOne();
    std::atomic<int> mismatches{0};
    std::vector<std::thread> threads;
    for (int i = 0; i < 8; ++i)
        threads.emplace_back([&] {
            for (int r = 0; r < 10; ++r)
                if (runOne() != expect) ++mismatches;
        });
    for (auto& t : threads) t.join();
    LP_CHECK(mismatches == 0);
    // Concurrent const reads (gainDbAt) on one planner: data-race free.
    analysis::RealtimePlanner planner({});
    planner.addChunk(pcm.data(), 48000, 0.0);
    std::atomic<double> sum{0};
    threads.clear();
    for (int i = 0; i < 8; ++i)
        threads.emplace_back([&] {
            double local = 0;
            for (int r = 0; r < 2000; ++r) local += planner.gainDbAt(r * 0.0004);
            double prev = sum.load();
            while (!sum.compare_exchange_weak(prev, prev + local)) {}
        });
    for (auto& t : threads) t.join();
    LP_CHECK(std::isfinite(sum.load()));
}

// --- Waveform serialisation mutation ---------------------------------------
LP_TEST(round2_waveform_roundtrip_and_mutation) {
    Rng rng(88);
    for (int trial = 0; trial < 50; ++trial) {
        const std::size_t frames = rng.below(100000);
        auto pcm = programme(rng, frames, 2, trial);
        if (!pcm.empty()) pcm[0] = float(kNaN);
        waveform::PeaksConfig cfg;
        cfg.bucketsPerSecond = std::vector<double>{1, 10, 50, 100, 1000}[rng.below(5)];
        const auto peaks = waveform::computePeaks(pcm.data(), frames, cfg);
        for (const auto& p : peaks) {
            LP_CHECK(std::isfinite(p.minSample) && std::isfinite(p.maxSample) &&
                     std::isfinite(p.rms));
            LP_CHECK(p.minSample <= 0.0f && p.maxSample >= 0.0f && p.rms >= 0.0f);
        }
        const auto bytes = waveform::serialisePeaks(peaks, cfg.bucketsPerSecond);
        std::vector<waveform::PeakBucket> back;
        double rate = 0;
        LP_CHECK(waveform::deserialisePeaks(bytes, back, rate));
        LP_CHECK(back.size() == peaks.size());
        LP_CHECK_NEAR(rate, cfg.bucketsPerSecond, 0.01);
        // Every truncation + 200 mutations: reject or bounded, never crash.
        for (std::size_t cut = 0; cut < bytes.size(); cut += 1 + bytes.size() / 37) {
            std::vector<waveform::PeakBucket> out; double r = 0;
            const std::vector<std::uint8_t> trunc(bytes.begin(), bytes.begin() + std::ptrdiff_t(cut));
            if (waveform::deserialisePeaks(trunc, out, r))
                LP_CHECK(out.size() * 6 + 16 == trunc.size());
        }
        for (int m = 0; m < 200; ++m) {
            auto mutated = bytes;
            if (!mutated.empty()) mutated[rng.below(mutated.size())] ^= std::uint8_t(1u << rng.below(8));
            std::vector<waveform::PeakBucket> out; double r = 0;
            if (waveform::deserialisePeaks(mutated, out, r)) {
                LP_CHECK(out.size() * 6 + 16 == mutated.size());
                for (const auto& p : out) LP_CHECK(std::isfinite(p.rms));
            }
        }
    }
    // Hostile config / values.
    waveform::PeaksConfig bad; bad.sampleRateHz = kNaN; bad.bucketsPerSecond = kInf;
    std::vector<float> buf(100, 0.5f);
    LP_CHECK(waveform::computePeaks(buf.data(), 50, bad).size() <= 10000);
    std::vector<waveform::PeakBucket> nanPeaks(3);
    nanPeaks[0].minSample = float(kNaN); nanPeaks[0].maxSample = float(kInf);
    nanPeaks[0].rms = float(kNaN);
    LP_CHECK(!waveform::serialisePeaks(nanPeaks, kNaN).empty());
    LP_CHECK(!waveform::serialisePeaks(nanPeaks, 1e18).empty());
}

// --- Adversarial corpora: mutation of valid seeds, invariants always ------
LP_TEST(round2_parser_mutation_invariants) {
    Rng rng(99);
    const std::string playlistSeed =
        "#EXTM3U\n#EXTINF:-1,Title\nmovie.mkv\nhttps://example.com/v.m3u8\n"
        "C:\\Videos\\a b.mp4\n[playlist]\nFile1=song.flac\n";
    const std::string appcastSeed =
        "<rss><channel><item><enclosure url=\"https://example.com/LightPlay-9.9.9.zip\" "
        "sparkle:version=\"9.9.9\" sparkle:edSignature=\"abc\" length=\"123\"/></item></channel></rss>";
    const std::string cuesSeed =
        "[{\"start\":0,\"end\":2,\"source\":\"hi\",\"arabic\":\"مرحبا\"},"
        "{\"start\":2.5,\"end\":4,\"source\":\"bye\",\"arabic\":\"وداعا\"}]";
    const std::string sumsSeed =
        "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa  yt-dlp.exe\n";
    for (int i = 0; i < 3000; ++i) {
        const auto pl = security::parsePlaylist(rng.mutate(playlistSeed), 1000);
        LP_CHECK(pl.size() <= 1000);
        for (const auto& e : pl) LP_CHECK(security::isSafeMediaTarget(e));
        const auto item = net::parseAppcast(rng.mutate(appcastSeed));
        LP_CHECK(item.url.empty() || security::isHttpsUrl(item.url));
        LP_CHECK(item.lengthBytes >= 0);
        const auto cues = subtitles::parseCuesJson(rng.mutate(cuesSeed));
        LP_CHECK(cues.size() <= 10000);
        const auto repaired = subtitles::repairCues(cues, rng.range(-10, 10), 3600);
        for (std::size_t k = 0; k < repaired.size(); ++k) {
            LP_CHECK(std::isfinite(repaired[k].startSeconds));
            LP_CHECK(repaired[k].endSeconds > repaired[k].startSeconds);
            LP_CHECK(repaired[k].endSeconds - repaired[k].startSeconds <= 7.001);
            if (k) LP_CHECK(repaired[k].startSeconds >= repaired[k - 1].endSeconds + 0.079);
        }
        const std::string hash = net::sha256FromSums(rng.mutate(sumsSeed), "yt-dlp.exe");
        LP_CHECK(hash.empty() || hash.size() == 64);
        const std::string sub = security::sanitizeSubtitleText(rng.mutate(
            "<b>hi</b>{\\pos(1,2)}<script>x</script>\x1b[31mred"));
        LP_CHECK(sub.find('<') == std::string::npos);
        LP_CHECK(sub.find('{') == std::string::npos);
        LP_CHECK(sub.find_first_of("\x01\x02\x1b\x7f") == std::string::npos);
        LP_CHECK(security::sanitizeSubtitleText(sub) == sub);  // idempotent
        const std::string target = rng.mutate("https://example.com/movie.mkv");
        if (security::isSafeMediaTarget(target)) {
            LP_CHECK(!security::hasControlChars(target));
            LP_CHECK(target.empty() || target[0] != '-');
        }
        const std::string unwrapped = security::unwrapLightPlayProtocol(
            rng.mutate("lightplay://https%3A%2F%2Fexample.com%2Fv.mp4"));
        LP_CHECK(unwrapped.empty() || security::isSafeMediaTarget(unwrapped));
        const std::string archiveUrl = security::archiveEntryUrl(
            rng.mutate("/tmp/a.zip"), rng.mutate("dir/movie.mkv"));
        LP_CHECK(archiveUrl.empty() || archiveUrl.rfind("archive://", 0) == 0);
    }
}

LP_TEST(round2_zip_every_truncation_and_mutation) {
    // Build a valid zip (same hand-crafted recipe as round 1), then cut
    // at EVERY length and flip bits everywhere: never crash, bounded out.
    std::string blob;
    const auto put16 = [&blob](std::uint16_t v) {
        blob += char(v & 0xFF); blob += char(v >> 8); };
    const auto put32 = [&blob](std::uint32_t v) {
        for (int i = 0; i < 4; ++i) blob += char((v >> (8 * i)) & 0xFF); };
    const char* names[] = {"a.mkv", "dir/b c.mp4", "فيلم.mkv"};
    std::vector<std::uint32_t> offsets;
    for (const char* name : names) {
        offsets.push_back(std::uint32_t(blob.size()));
        put32(0x04034b50); put16(20); put16(0x800); put16(0); put16(0); put16(0);
        put32(0); put32(10); put32(10);
        put16(std::uint16_t(std::string(name).size())); put16(0);
        blob += name; blob.append(10, 'x');
    }
    const auto cdStart = std::uint32_t(blob.size());
    for (std::size_t i = 0; i < 3; ++i) {
        put32(0x02014b50); put16(20); put16(20); put16(0x800); put16(0);
        put16(0); put16(0); put32(0); put32(10); put32(10);
        put16(std::uint16_t(std::string(names[i]).size()));
        put16(0); put16(0); put16(0); put16(0); put32(0); put32(offsets[i]);
        blob += names[i];
    }
    put32(0x06054b50); put16(0); put16(0); put16(3); put16(3);
    put32(std::uint32_t(blob.size()) - cdStart); put32(cdStart); put16(0);
    const auto path = std::filesystem::temp_directory_path() / "lp_round2.zip";
    auto tryBlob = [&](const std::string& data) {
        { std::ofstream f(path, std::ios::binary); f << data; }
        std::vector<archive::ZipEntry> out;
        if (archive::listZipEntries(path, out)) LP_CHECK(out.size() <= 100000);
    };
    tryBlob(blob);
    for (std::size_t cut = 0; cut <= blob.size(); ++cut) tryBlob(blob.substr(0, cut));
    Rng rng(111);
    for (int i = 0; i < 600; ++i) tryBlob(rng.mutate(blob));
    tryBlob("");
    tryBlob(std::string(1 << 20, '\0'));
    std::filesystem::remove(path);
    { std::vector<archive::ZipEntry> missing; LP_CHECK(!archive::listZipEntries(path, missing)); }
}

LP_TEST(round2_gemini_opensubtitles_ytdlp_properties) {
    Rng rng(222);
    // planChunks: coverage, overlap, bounds for every duration shape.
    for (double dur : {0.0, -5.0, 0.001, 1.0, 239.0, 240.0, 241.0, 3600.0, 86400.0, kNaN, kInf}) {
        const auto chunks = subtitles::planChunks(dur);
        if (!(dur > 0) || !std::isfinite(dur)) { LP_CHECK(chunks.empty()); continue; }
        LP_CHECK(!chunks.empty());
        LP_CHECK(chunks.front().startSeconds == 0.0);
        double covered = 0;
        for (const auto& c : chunks) {
            LP_CHECK(c.lengthSeconds > 0 && c.lengthSeconds <= 240.001);
            LP_CHECK(c.startSeconds <= covered + 0.001);  // no gaps
            covered = std::max(covered, c.startSeconds + c.lengthSeconds);
        }
        LP_CHECK(covered >= dur - 0.001);
    }
    LP_CHECK(subtitles::planChunks(100, 0, 0).size() <= 10000);
    LP_CHECK(subtitles::planChunks(100, 10, 50).size() <= 10000);  // overlap > chunk
    // base64 round-trip vs independent decoder; jsonEscape safety.
    for (int i = 0; i < 200; ++i) {
        const std::string raw = rng.bytes(rng.below(300));
        const std::string enc = subtitles::base64Encode(
            reinterpret_cast<const std::uint8_t*>(raw.data()), raw.size());
        LP_CHECK(enc.size() % 4 == 0);
        LP_CHECK(enc.find_first_not_of(
            "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/=") ==
            std::string::npos);
        const std::string esc = subtitles::jsonEscape(raw);
        LP_CHECK(!security::hasControlChars(esc));
        LP_CHECK(esc.find('"') == std::string::npos ||
                 esc.find("\\\"") != std::string::npos);
    }
    const std::string longModel(200, 'a');
    for (const std::string& m : std::vector<std::string>{"", "gemini-3.8-flash", "../etc", "a b", "a/b",
                                "a?key=x", "GEMINI", longModel}) {
        const std::string ep = subtitles::geminiEndpoint(m);
        LP_CHECK(ep.empty() || ep.rfind("https://", 0) == 0);
        LP_CHECK(ep.find("key=") == std::string::npos);  // key never in URL
    }
    LP_CHECK(std::isfinite(subtitles::estimatedUploadMegabytes(kNaN)));
    LP_CHECK(subtitles::estimatedUploadMegabytes(-100) >= 0);
    // WAV mutation: bounded output or empty.
    std::string wav = "RIFF\x24\x00\x00\x00WAVEfmt \x10\x00\x00\x00\x01\x00\x02\x00"
                      "\x80\xbb\x00\x00\x00\x77\x01\x00\x04\x00\x10\x00data\x04\x00\x00\x00\x01\x02\x03\x04";
    for (int i = 0; i < 500; ++i) {
        const std::string m = rng.mutate(wav);
        const auto out = subtitles::wavToMono16k(
            reinterpret_cast<const std::uint8_t*>(m.data()), m.size());
        LP_CHECK(out.size() <= (64ull << 20));
    }
    // OpenSubtitles: percent-encode round-trip, hash boundaries, URL safety.
    for (int i = 0; i < 200; ++i) {
        const std::string raw = rng.bytes(rng.below(80));
        LP_CHECK(security::percentDecode(subtitles::percentEncode(raw)) == raw);
    }
    std::vector<std::uint8_t> head(65536, 1), tail(65536, 2);
    LP_CHECK(subtitles::movieHash(131072, head.data(), head.size(), tail.data(), tail.size()).size() == 16);
    LP_CHECK(subtitles::movieHash(100, head.data(), 100, tail.data(), 100).empty());
    LP_CHECK(subtitles::movieHash(0, nullptr, 0, nullptr, 0).empty());
    LP_CHECK(subtitles::searchUrl("", "", "").empty());
    const std::string url = subtitles::searchUrl("a&b=c#d", "ar,en", "0123456789abcdef");
    LP_CHECK(url.rfind("https://", 0) == 0);
    LP_CHECK(url.find("a%26b%3Dc%23d") != std::string::npos);
    // yt-dlp classification/format/bandwidth boundaries.
    for (int h : {-100, 0, 143, 144, 720, 1080, 4320, 100000}) {
        LP_CHECK(!net::ytdlFormatForHeight(h).empty());
        LP_CHECK(net::estimatedMegabytesPerHour(h) > 0);
        LP_CHECK(net::estimatedMegabytesPerHour(h) <= net::estimatedMegabytesPerHour(1080) + 1);
    }
    for (const char* u : {"", "https://youtube.com/watch?v=x", "https://x/v.m3u8",
                          "https://x/v.MPD?token=1", "rtsp://cam/s", "file:///etc/passwd",
                          "https://x/movie.mkv", "javascript:alert(1)"}) {
        LP_CHECK(!(net::isDirectStreamUrl(u) && net::needsResolver(u)));
    }
    LP_CHECK(net::sha256Matches(std::string(64, 'A'), std::string(64, 'a')));
    LP_CHECK(!net::sha256Matches("AB", "ab"));  // short hash never matches
    LP_CHECK(!net::sha256Matches("ab", "ac"));
    LP_CHECK(!net::sha256Matches("", ""));
}

LP_TEST(round2_encode_update_extras_boundaries) {
    Rng rng(333);
    const tools::EncodePreset presets[] = {
        tools::EncodePreset::Mp4H264, tools::EncodePreset::MkvH265,
        tools::EncodePreset::WebmVp9, tools::EncodePreset::Mp3Audio,
        tools::EncodePreset::GifClip, tools::EncodePreset::CopyTrim};
    for (auto preset : presets)
        for (double start : {-10.0, 0.0, 5.0, 1e12, kNaN, kInf})
            for (double end : {-2.0, -1.0, 0.0, 3.0, 1e12, kNaN, kInf}) {
                tools::EncodeJob job;
                job.preset = preset;
                job.inputs = {"in.mkv"};
                job.outputPath = std::string("out") + tools::presetExtension(preset);
                job.startSeconds = start; job.endSeconds = end;
                job.gifWidth = int(rng.range(-1000, 5000));
                job.gifFps = int(rng.range(-10, 200));
                job.qualityCrf = int(rng.range(-100, 200));
                const auto plan = tools::planEncodeJob(job);
                if (plan.valid) {
                    LP_CHECK(std::isfinite(start) && start >= 0);
                    for (const auto& [name, value] : plan.options) {
                        LP_CHECK(!security::hasControlChars(name + value));
                        LP_CHECK(name.find("--exec") == std::string::npos);
                    }
                }
            }
    // Overwrite / injection / merge abuse.
    for (const char* out : {"in.mkv", "IN.MKV", "./in.mkv", "dir/../in.mkv", ""}) {
        tools::EncodeJob job; job.inputs = {"in.mkv"}; job.outputPath = out;
        LP_CHECK(!tools::planEncodeJob(job).valid);
    }
    {
        tools::EncodeJob job;
        job.inputs.assign(100000, "in.mkv"); job.outputPath = "out.mp4";
        LP_CHECK(!tools::planEncodeJob(job).valid);  // merge cap
        job.inputs = {"--script=evil.lua"}; 
        LP_CHECK(!tools::planEncodeJob(job).valid);
    }
    // compareVersions: antisymmetry + reflexivity over random junk.
    const char* versions[] = {"", "0", "0.0.1", "1.0", "1.0.0", "0.10.0", "0.9.9",
                              "999999999999999999.0", "a.b.c", "1..2", "-1.0", "1.0-beta"};
    for (const char* a : versions) for (const char* b : versions) {
        LP_CHECK(net::compareVersions(a, b) == -net::compareVersions(b, a));
        if (std::string(a) == b) LP_CHECK(net::compareVersions(a, b) == 0);
    }
    LP_CHECK(net::compareVersions("0.10.0", "0.9.9") > 0);
    for (const std::string& p : std::vector<std::string>{"movie.mp4", "MOVIE.MKV", "a.tar.gz", ".mp4", "mp4", "",
                          "dir.name/file", "x.mp4 ", std::string("x.mp4\0y", 7)})
        LP_CHECK(extras::isThumbnailExtension(p) ==
                 (p == "movie.mp4" || p == "MOVIE.MKV" || p == ".mp4"));
    LP_CHECK(extras::shaderSourceLooksValid(extras::sharpenShaderSource()));
    LP_CHECK(!extras::shaderSourceLooksValid(std::string(9000, 'x')));
    const std::string crash = extras::crashDumpFileName(-1, 99, 99, 99, 99, 99, -42);
    LP_CHECK(crash.find('/') == std::string::npos && crash.find('\\') == std::string::npos);
    LP_CHECK(crash.size() < 64);
    // Library filter: query is literal, results subset, caps respected.
    std::vector<std::string> paths = {"a/movie.mkv", "b/SONG.flac", "c/readme.txt", "d/فيلم.mp4"};
    LP_CHECK(net::filterLibrary(paths, "movie").size() == 1);
    LP_CHECK(net::filterLibrary(paths, ".*").empty());
    LP_CHECK(net::filterLibrary(paths, "").size() <= paths.size());
}

LP_TEST(round2_security_properties_and_simple_scenarios) {
    Rng rng(444);
    // Simple user scenarios: Arabic names, spaces, long paths, UNC, drive.
    LP_CHECK(security::isSafeMediaTarget("C:\\أفلام\\فيلم العروس الساحرة.mkv"));
    LP_CHECK(security::isSafeMediaTarget("\\\\server\\share\\movie.mkv"));
    LP_CHECK(security::isSafeMediaTarget(std::string("C:\\") + std::string(300, 'a') + ".mkv"));
    LP_CHECK(!security::isSafeMediaTarget(std::string(100000, 'a')));
    LP_CHECK(security::validProxyUrl(""));
    LP_CHECK(security::validProxyUrl("socks5://127.0.0.1:1080"));
    LP_CHECK(security::validProxyUrl("socks5://user:pass@proxy.example:1080"));  // proxy auth is a feature
    for (const char* bad : {"http://", "ftp://x", "http://a b", "http://x:0",
                            "http://x:99999", "http://x\r\nInject: 1"})
        LP_CHECK(!security::validProxyUrl(bad));
    for (int i = 0; i < 2000; ++i) {
        const std::string s = rng.bytes(rng.below(120));
        LP_CHECK(security::constantTimeEqual(s, s));
        LP_CHECK(!security::constantTimeEqual(s, s + "x"));
        const std::string redacted = security::redactSecrets("key=" + s + " end", {s});
        if (s.size() > 3) LP_CHECK(redacted.find(s) == std::string::npos);
        const std::string num = security::safeNumber(rng.range(-1e6, 1e6), -12, 12, 2);
        LP_CHECK(num.find_first_not_of("-0123456789.") == std::string::npos);
        const double parsed = std::stod(num);
        LP_CHECK(parsed >= -12.001 && parsed <= 12.001);
        LP_CHECK(security::samePathLexical(s, s));
    }
    LP_CHECK(security::safeNumber(kNaN, -1, 1).find("nan") == std::string::npos);
    LP_CHECK(security::safeNumber(kInf, -1, 1) == "1.00");
    LP_CHECK(security::samePathLexical("C:\\A\\B.mkv", "c:/a/./b.mkv"));
    LP_CHECK(security::samePathLexical("a/b/../c.mkv", "a/c.mkv"));
    LP_CHECK(!security::samePathLexical("a/b.mkv", "a/c.mkv"));
    LP_CHECK(!security::validApiKey(""));
    LP_CHECK(!security::validApiKey("abc\r\nX-Inject: 1"));
    LP_CHECK(security::validApiKey("AIzaSyExampleKey_123-abc"));
    // Cache-count gate monotonic: more claimed than duration allows = reject.
    LP_CHECK(security::validCacheCounts(3600, 10, 10, 360000, 180000));
    LP_CHECK(!security::validCacheCounts(3600, 10, 10, 10000000, 180000));
    LP_CHECK(!security::validCacheCounts(kNaN, 10, 0, 0, 0));
    LP_CHECK(!security::validCacheCounts(3600, 0, 0, 0, 0));
}

LP_TEST(round2_resource_bounds_under_attack) {
    Rng rng(555);
    // LRU: brute-force property + overflow sizes.
    for (int trial = 0; trial < 500; ++trial) {
        std::vector<std::uint64_t> sizes(rng.below(40));
        for (auto& s : sizes) s = rng.below(1 << 20);
        const std::uint64_t cap = rng.below(1 << 22);
        const std::size_t maxFiles = rng.below(40);
        const std::size_t evict = resource::lruEvictCount(
            sizes.data(), sizes.size(), cap, maxFiles);
        LP_CHECK(evict <= sizes.size());
        std::uint64_t remaining = 0;
        for (std::size_t i = evict; i < sizes.size(); ++i) remaining += sizes[i];
        LP_CHECK(remaining <= cap || evict == sizes.size());
        LP_CHECK(sizes.size() - evict <= maxFiles || evict == sizes.size());
        if (evict > 0) {  // minimal: evicting one fewer must violate a cap
            std::uint64_t before = remaining + sizes[evict - 1];
            LP_CHECK(before > cap || sizes.size() - (evict - 1) > maxFiles);
        }
    }
    const std::uint64_t huge[] = {std::numeric_limits<std::uint64_t>::max(),
                                  std::numeric_limits<std::uint64_t>::max(), 1};
    LP_CHECK(resource::lruEvictCount(huge, 3, 100, 32) == 2);  // evict both max, keep the 1-byte file
    LP_CHECK(resource::lruEvictCount(nullptr, 5, 100, 32) == 0);
    for (double dur : {0.0, -1.0, 7200.0, 1e12, kNaN, kInf}) {
        const auto bytes = resource::preAnalysisResidentBytes(dur, 10);
        if (dur == 7200.0) LP_CHECK(bytes < 64ull << 20);
        if (!(dur > 0) || !std::isfinite(dur)) LP_CHECK(bytes == 0);
    }
    LP_CHECK(resource::preAnalysisResidentBytes(1e18, 0.001) ==
             std::numeric_limits<std::uint64_t>::max());  // saturate, never wrap small
    // Parser time bounds on max-size hostile inputs (generous CI bound).
    const std::string bigPlaylist(16ull << 20, 'a');
    const std::string bigAppcast(1ull << 20, '<');
    const auto t0 = std::chrono::steady_clock::now();
    LP_CHECK(security::parsePlaylist(bigPlaylist).size() <= 100000);
    (void)net::parseAppcast(bigAppcast);
    (void)subtitles::parseCuesJson(std::string(4ull << 20, '['));
    (void)security::sanitizeSubtitleText(std::string(1ull << 20, '<'));
    LP_CHECK(std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() < 5.0);
    // Budget constants themselves (user: never large cache).
    static_assert(resource::kStreamCacheBytes <= 32ull << 20);
    static_assert(resource::kDiskCacheTotalBytes <= 64ull << 20);
    static_assert(resource::kPollMinimisedMs >= resource::kPollPausedMs);
}

LP_TEST(round2_cache_large_inventory_and_exact_limits) {
    constexpr std::size_t fileCount = 100000;
    constexpr std::uint64_t oneMiB = 1ull << 20;
    std::vector<std::uint64_t> sizes(fileCount, oneMiB);

    // Largest retained suffix under the normal file-count and byte caps.
    LP_CHECK(resource::lruEvictCount(sizes.data(), sizes.size(),
                                    resource::kDiskCacheTotalBytes,
                                    resource::kDiskCacheMaxFiles)
             == fileCount - resource::kDiskCacheMaxFiles);
    LP_CHECK(resource::lruEvictCount(sizes.data(), sizes.size(),
                                    fileCount * oneMiB, fileCount) == 0);
    LP_CHECK(resource::lruEvictCount(sizes.data(), sizes.size(), 0, 0)
             == fileCount);
    // Zero-length files cost no byte budget but still count as files.
    sizes.back() = 0;
    LP_CHECK(resource::lruEvictCount(sizes.data(), sizes.size(), 0, fileCount)
             == fileCount - 1);

    constexpr auto max = std::numeric_limits<std::uint64_t>::max();
    constexpr std::uint64_t exactlyFits[] = {max - 1, 1};
    constexpr std::uint64_t exceedsByOne[] = {max, 1};
    LP_CHECK(resource::lruEvictCount(exactlyFits, 2, max, 2) == 0);
    LP_CHECK(resource::lruEvictCount(exceedsByOne, 2, max, 2) == 1);
}

LP_TEST(round2_regressions_every_prior_bug) {
    Rng rng(666);
    // 1. Inter-sample cubic overshoot (-,+,+,-) broke ceiling (round harsh).
    {
        std::vector<float> buf(48000 * 2);
        for (std::size_t f = 0; f < 48000; ++f)
            buf[f * 2] = buf[f * 2 + 1] = (f % 4 == 1 || f % 4 == 2) ? 1.0f : -1.0f;
        audio::TruePeakLimiter lim({48000, 2, -12, 0.7, 5, 120});
        lim.process(buf.data(), 48000);
        std::vector<float> tail(buf.begin() + 480, buf.end());
        LP_CHECK(cubicPeak(tail, 2) <= std::pow(10.0, -12.7 / 20.0) * 1.02);
    }
    // 2. NaN/Inf poisoning EQ/limiter/analyser state forever.
    {
        audio::AudioChain chain({});
        chain.equalizer().setEnabled(true);
        chain.equalizer().setBandGain(5, 12);
        std::vector<float> bad(2000, float(kNaN));
        chain.process(bad.data(), 1000);
        auto good = programme(rng, 48000, 2, 4);
        chain.process(good.data(), 48000);
        LP_CHECK(allFinite(good));
        LP_CHECK(peakOf(good) > 0.001);  // recovered, not stuck silent
    }
    // 3. >8 channels were unlimited.
    {
        auto buf = programme(rng, 8000, 12, 1);
        audio::TruePeakLimiter lim({48000, 12, -12, 0.7, 5, 120});
        lim.process(buf.data(), 8000);
        LP_CHECK(peakOf(buf) <= 0.26);
    }
    // 4. Ducking baseline cancelled levelling boost.
    {
        analysis::EventMap map;  // no events: baseline must allow boost
        const auto duck = analysis::duckingCurve(map, 10, -12, 10);
        audio::GainCurve level; level.hopMs = 10; level.gainDb.assign(duck.gainDb.size(), 6.0f);
        const auto combined = analysis::combineMin(level, duck);
        LP_CHECK(combined.gainDb[0] == 6.0f);
    }
    // 5. Gunshot in last <10 ms seen by streaming analyser.
    {
        std::vector<float> buf(48000 * 2, 0.001f);
        buf[buf.size() - 2] = buf[buf.size() - 1] = 1.0f;
        analysis::StreamingAnalyser analyser({});
        analyser.addChunk(buf.data(), 48000);
        LP_CHECK(analyser.finalise(-12, false).map.programmePeakDb > -1.0);
    }
    // 6. Security round: option injection, zip-slip, downgrade, SHA.
    LP_CHECK(!security::isSafeMediaTarget("--script=evil.lua"));
    LP_CHECK(security::archiveEntryUrl("/tmp/a.zip", "../../evil.mkv").empty());
    LP_CHECK(!net::isUpdateAvailable("9.9.9", {"1.0.0", "https://x/y.zip", "sig", "", 1}));
    LP_CHECK(!net::sha256Matches("00", net::ytDlpPin().sha256Hex));
    // 7. Silence stays silence; quiet dialogue untouched by ceiling.
    {
        std::vector<float> silence(96000, 0.0f);
        audio::TruePeakLimiter lim({48000, 2, -12, 0.7, 5, 120});
        lim.process(silence.data(), 48000);
        LP_CHECK(peakOf(silence) == 0.0);
    }
}

LP_TEST(round2_device_policy_bluetooth_sleep_display) {
    using namespace device;
    DevicePolicy pol;
    // Bluetooth disconnect: pause-mute, never auto-resume on stable.
    LP_CHECK(pol.onEvent(Event::AudioLost, 0).action == Action::PauseMute);
    LP_CHECK(pol.pausedByDevice());
    LP_CHECK(pol.onEvent(Event::AudioStable, 5000).action == Action::StayPaused);
    LP_CHECK(pol.onEvent(Event::UserResume, 6000).action == Action::RampResume);
    LP_CHECK(!pol.pausedByDevice());
    // Flapping: circuit breaker after 5 attempts in 30 s.
    DevicePolicy flap;
    int pauses = 0;
    for (int i = 0; i < 25; ++i)  // within one 30 s window
        if (flap.onEvent(Event::AudioChanged, i * 1100).action == Action::PauseMute) ++pauses;
    LP_CHECK(pauses <= 5);
    LP_CHECK(flap.onEvent(Event::AudioChanged, 28000).action == Action::StayPaused);
    // Sleep/wake: suspend pauses, wake stays paused, user resumes.
    DevicePolicy power;
    LP_CHECK(power.onEvent(Event::Suspend, 0).action == Action::PauseMute);
    LP_CHECK(power.onEvent(Event::UserResume, 1000).action == Action::StayPaused);
    LP_CHECK(power.onEvent(Event::Resume, 2000).action == Action::StayPaused);
    LP_CHECK(power.onEvent(Event::UserResume, 3000).action == Action::RampResume);
    // Display unplug geometry clamp, incl. impossible rects.
    Rng rng(777);
    for (int i = 0; i < 2000; ++i) {
        const Rect screen{int(rng.below(2000)) - 500, int(rng.below(1000)),
                          200 + int(rng.below(3000)), 200 + int(rng.below(2000))};
        const Rect win{int(rng.below(6000)) - 3000, int(rng.below(4000)) - 2000,
                       int(rng.below(5000)), int(rng.below(3000))};
        const Rect c = clampToScreen(win, screen);
        LP_CHECK(c.x >= screen.x && c.y >= screen.y);
        LP_CHECK(c.x + c.w <= screen.x + screen.w);
        LP_CHECK(c.y + c.h <= screen.y + screen.h);
        LP_CHECK(c.w >= 1 && c.h >= 1);
    }
    LP_CHECK(endpointKey("").size() > 0);
    LP_CHECK(endpointKey(std::string("BT\x01\x02 Headset", 11)).find('\x01') == std::string::npos);
    LP_CHECK(endpointKey(std::string(500, 'a')).size() <= 64);
    LP_CHECK(clampAudioDelayMs(kNaN) == 0.0);
    LP_CHECK(clampAudioDelayMs(1e9) == 2000.0);
    LP_CHECK(clampAudioDelayMs(-1e9) == -2000.0);
}
