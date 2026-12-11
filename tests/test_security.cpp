// Harsh security + resource-intelligence suite (user demand
// 2026-12-11). Deterministic fuzz-like malformed inputs to every
// parser, injection/traversal/DoS scenarios, cache/CPU budgets.
// Runs in CI ctest on Linux (ASan+UBSan) and Windows.
#include "test_harness.hpp"

#include "lightplay/analysis/event_map.hpp"
#include "lightplay/analysis/realtime.hpp"
#include "lightplay/archive/zip_listing.hpp"
#include "lightplay/audio/audio_chain.hpp"
#include "lightplay/extras/extras.hpp"
#include "lightplay/net/update_check.hpp"
#include "lightplay/net/ytdlp_resolver.hpp"
#include "lightplay/resource/budgets.hpp"
#include "lightplay/security/security.hpp"
#include "lightplay/subtitles/gemini_translate.hpp"
#include "lightplay/subtitles/opensubtitles.hpp"
#include "lightplay/tools/encode_job.hpp"

#include <bit>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <limits>
#include <string>
#include <vector>

namespace {
using namespace lightplay;
// Deterministic PRNG (xorshift64) - same corpus every run/platform.
struct Rng {
    std::uint64_t s = 0x9E3779B97F4A7C15ull;
    std::uint64_t next() {
        s ^= s << 13; s ^= s >> 7; s ^= s << 17; return s;
    }
    std::string bytes(std::size_t n) {
        std::string o; o.resize(n);
        for (auto& c : o) c = char(next() & 0xFF);
        return o;
    }
};
std::filesystem::path tempFile(const std::string& name,
                               const std::string& data) {
    auto p = std::filesystem::temp_directory_path() / name;
    std::ofstream f(p, std::ios::binary);
    f.write(data.data(), static_cast<std::streamsize>(data.size()));
    return p;
}
}  // namespace

LP_TEST(security_media_target_allowlist) {
    using security::isSafeMediaTarget;
    LP_CHECK(isSafeMediaTarget("C:\\Videos\\a.mkv"));
    LP_CHECK(isSafeMediaTarget("/home/u/a.mp4"));
    LP_CHECK(isSafeMediaTarget("relative/movie.mkv"));
    LP_CHECK(isSafeMediaTarget("https://example.com/v.m3u8"));
    LP_CHECK(isSafeMediaTarget("rtsp://cam.local/stream"));
    // Option / scheme injection must never reach mpv.
    for (const char* bad : {"--script=/tmp/evil.lua", "-oProxyCommand=x",
                            "lavfi=[color=red]", "fd://0", "memory://x",
                            "avdevice://dshow:video=cam", "file:///etc/passwd",
                            "smb://server/share", "data:text/plain,x",
                            "javascript:alert(1)", "http://", "https://a b/x",
                            "https://user:pass@evil.example/x.mp4",
                            "http://host:99999/x", "http://host:0/x",
                            "lightplay://x", "", "a\nb.mkv"}) {
        LP_CHECK(!isSafeMediaTarget(std::string(bad, std::char_traits<char>::length(bad))));
    }
    LP_CHECK(!isSafeMediaTarget(std::string(9000, 'a')));
    LP_CHECK(!isSafeMediaTarget(std::string("x.mkv\0--o=/tmp/x", 16)));
}

LP_TEST(security_protocol_and_proxy) {
    using namespace security;
    LP_CHECK(unwrapLightPlayProtocol("lightplay://C%3A%5CVideos%5Ca.mkv") ==
             "C:\\Videos\\a.mkv");
    LP_CHECK(unwrapLightPlayProtocol(
                 "lightplay://https%3A%2F%2Fexample.com%2Fv.mp4") ==
             "https://example.com/v.mp4");
    for (const char* bad : {"lightplay://--script%3Devil",
                            "lightplay://lavfi%3Acolor",
                            "lightplay://file%3A%2F%2F%2Fetc%2Fpasswd",
                            "lightplay://lightplay%3A%2F%2Fx",
                            "lightplay://%2e%2e%2fsecret",
                            "lightplay://"}) {
        // %2e%2e%2fsecret decodes to ../secret: a relative local path,
        // allowed as media target only if it stays a plain path.
        const std::string got = unwrapLightPlayProtocol(bad);
        LP_CHECK(got.empty() || got == "../secret");
    }
    LP_CHECK(validProxyUrl(""));
    LP_CHECK(validProxyUrl("http://127.0.0.1:8080"));
    LP_CHECK(validProxyUrl("socks5://user:pass@proxy.example:1080"));
    for (const char* bad : {"http://", "ftp://h:21", "http://h:99999",
                            "http://h:0", "http://h/path", "http://h x:80",
                            "http://h:80\r\nInjected: 1", "--proxy=x",
                            "socks5://", "http://h:abc"}) {
        LP_CHECK(!validProxyUrl(bad));
    }
}

LP_TEST(security_playlist_injection_and_caps) {
    const std::string m3u =
        "#EXTM3U\n#EXTVLCOPT:demuxdump-file=/tmp/pwn\n"
        "#EXTINF:-1,ok\nmovie.mkv\n"
        "lavfi=[color]\n--o=/tmp/pwn\nfile:///etc/passwd\n"
        "https://example.com/live.m3u8\n../up.mkv\n";
    auto entries = security::parsePlaylist(m3u);
    LP_CHECK(entries.size() == 3);
    LP_CHECK(entries[0] == "movie.mkv");
    const std::string pls =
        "[playlist]\nFile1=a.mkv\nTitle1=x\nLength1=3\n"
        "File2=--script=evil\nNumberOfEntries=2\nVersion=2\n";
    entries = security::parsePlaylist(pls);
    LP_CHECK(entries.size() == 1 && entries[0] == "a.mkv");
    // Caps: 200k entries in, 100k out; giant line dropped.
    std::string big;
    for (int i = 0; i < 200000; ++i) big += "a.mkv\n";
    LP_CHECK(security::parsePlaylist(big).size() == 100000);
    LP_CHECK(security::parsePlaylist(std::string(20000, 'x') + "\n").empty());
    Rng rng;
    for (int i = 0; i < 200; ++i) {
        auto v = security::parsePlaylist(rng.bytes(4096));
        for (const auto& e : v) LP_CHECK(security::isSafeMediaTarget(e));
    }
}

LP_TEST(security_archive_entry_traversal) {
    using security::archiveEntryUrl;
    LP_CHECK(archiveEntryUrl("C:\\a|b%c~d.zip", "movie.mkv") ==
             "archive://C:\\a%7Cb%25c%7Ed.zip|movie.mkv");
    LP_CHECK(archiveEntryUrl("/a.zip", "dir/a|b%c.mkv") ==
             "archive:///a.zip|dir/a%7Cb%25c.mkv");
    for (const char* bad : {"../evil.mkv", "a/../../evil.mkv", "/abs.mkv",
                            "\\abs.mkv", "", "a\nb.mkv"}) {
        LP_CHECK(archiveEntryUrl("/a.zip", bad).empty());
    }
}

LP_TEST(security_zip_fuzz_and_bomb_bounds) {
    Rng rng;
    std::vector<archive::ZipEntry> out;
    for (int i = 0; i < 300; ++i) {
        auto p = tempFile("lp-sec-zip.bin", rng.bytes(64 + rng.next() % 8192));
        (void)archive::listZipEntries(p, out);  // must never crash/hang
        LP_CHECK(out.size() <= 100000);
        std::filesystem::remove(p);
    }
    // Truncated / mutated valid-ish EOCD with absurd counts.
    for (std::uint32_t count : {0xFFFFFFFFu, 100001u, 999999u}) {
        std::string z(22, '\0');
        z[0] = 'P'; z[1] = 'K'; z[2] = 5; z[3] = 6;
        z[10] = char(count & 0xFF); z[11] = char((count >> 8) & 0xFF);
        auto p = tempFile("lp-sec-zip2.bin", z);
        LP_CHECK(!archive::listZipEntries(p, out));
        std::filesystem::remove(p);
    }
    LP_CHECK(!archive::listZipEntries("/nonexistent/x.zip", out));
    LP_CHECK(!archive::listZipEntries("", out));
}

LP_TEST(security_subtitle_sanitize_and_cues_fuzz) {
    LP_CHECK(security::sanitizeSubtitleText(
                 "<script>alert(1)</script>hello <b>world</b>") ==
             "alert(1)hello world");
    LP_CHECK(security::sanitizeSubtitleText("{\\pos(1,2)\\c&HFF&}text") ==
             "text");
    LP_CHECK(security::sanitizeSubtitleText(
                 std::string("a\0b\x01\x1b[31mc", 10)) == "abc");
    LP_CHECK(security::sanitizeSubtitleText(std::string(5000, 'x')).size() <=
             500);
    Rng rng;
    for (int i = 0; i < 300; ++i) {
        auto cues = subtitles::parseCuesJson(rng.bytes(2048));
        LP_CHECK(cues.size() <= 2000);
        auto repaired = subtitles::repairCues(cues, 0.0, 3600.0);
        for (const auto& c : repaired) {
            LP_CHECK(std::isfinite(c.startSeconds));
            LP_CHECK(c.endSeconds > c.startSeconds);
            LP_CHECK(c.arabic.find('<') == std::string::npos);
        }
        (void)subtitles::renderSrt(repaired);
    }
    // Hostile cue values: NaN/Inf/huge/negative, HTML payload.
    auto cues = subtitles::parseCuesJson(
        "[{\"start\":1e308,\"end\":-5,\"arabic\":\"<img src=x onerror=1>hi\"},"
        "{\"start\":0,\"end\":999999,\"arabic\":\"ok\"}]");
    auto repaired = subtitles::repairCues(cues, 0.0, 60.0);
    const std::string srt = subtitles::renderSrt(repaired);
    LP_CHECK(srt.find("onerror") == std::string::npos ||
             srt.find("<img") == std::string::npos);
    LP_CHECK(subtitles::parseCuesJson(std::string(5u << 20, '{')).empty());
}

LP_TEST(security_wav_and_moviehash_fuzz) {
    Rng rng;
    for (int i = 0; i < 300; ++i) {
        const std::string data = rng.bytes(256 + rng.next() % 8192);
        auto out = subtitles::wavToMono16k(
            reinterpret_cast<const std::uint8_t*>(data.data()), data.size());
        LP_CHECK(out.size() <= 44 + 16000u * 3600u * 2u);
    }
    // Declared-huge data chunk, tiny file: bounded by actual bytes.
    std::string wav(44, '\0');
    wav.replace(0, 4, "RIFF"); wav.replace(8, 4, "WAVE");
    wav.replace(12, 4, "fmt "); wav[16] = 16; wav[20] = 1; wav[22] = 2;
    wav[24] = std::bit_cast<char>(std::uint8_t{0x80});  // 48000, little-endian
    wav[25] = std::bit_cast<char>(std::uint8_t{0xBB});
    wav[34] = 16;
    wav.replace(36, 4, "data");
    wav[40] = wav[41] = wav[42] = wav[43] = std::bit_cast<char>(std::uint8_t{0xFF});
    auto out = subtitles::wavToMono16k(
        reinterpret_cast<const std::uint8_t*>(wav.data()), wav.size());
    LP_CHECK(out.empty());
    std::vector<std::uint8_t> head(65536, 0xFF), tail(65536, 0xFF);
    LP_CHECK(subtitles::movieHash(131072, head.data(), head.size(),
                                  tail.data(), tail.size()).size() == 16);
    LP_CHECK(subtitles::movieHash(100, head.data(), head.size(), tail.data(),
                                  tail.size()).empty());
    LP_CHECK(subtitles::movieHash(131072, nullptr, 0, tail.data(),
                                  tail.size()).empty());
    LP_CHECK(subtitles::searchUrl("a&b=c", "ar,en", "").find("a%26b%3Dc") !=
             std::string::npos);
    LP_CHECK(subtitles::searchUrl("x", "ar;DROP", "").empty());
    LP_CHECK(subtitles::searchUrl("x", "ar", "not-hex-zzzzzzzz").empty());
    LP_CHECK(subtitles::searchUrl(std::string(600, 'x'), "ar", "").empty());
}

LP_TEST(security_appcast_downgrade_and_mitm) {
    auto item = net::parseAppcast(
        "<rss><channel><item><enclosure "
        "url=\"http://evil.example/setup.exe\" sparkle:version=\"9.9.9\"/>"
        "</item></channel></rss>");
    LP_CHECK(item.url.empty());  // http rejected
    LP_CHECK(!net::isUpdateAvailable("0.1.0", item));
    item = net::parseAppcast(
        "<enclosure xurl=\"https://evil.example/x.exe\" "
        "url=\"https://github.com/x/setup.exe\" sparkle:version=\"0.2.0\" "
        "length=\"-5\"/>");
    LP_CHECK(item.url == "https://github.com/x/setup.exe");
    LP_CHECK(item.lengthBytes == 0);
    item.version = "0.0.1";  // downgrade
    LP_CHECK(!net::isUpdateAvailable("0.1.0", item));
    item.version = "0.1.0";
    LP_CHECK(!net::isUpdateAvailable("0.1.0", item));
    item.version = "1.0.0;rm -rf";
    LP_CHECK(net::parseAppcast(
                 "<enclosure url=\"https://h.example/x\" "
                 "sparkle:version=\"1.0.0;evil\"/>")
                 .version.empty());
    Rng rng;
    for (int i = 0; i < 200; ++i) {
        auto it = net::parseAppcast(rng.bytes(4096));
        LP_CHECK(it.url.empty() || security::isHttpsUrl(it.url));
        LP_CHECK(it.lengthBytes >= 0);
    }
    LP_CHECK(net::compareVersions("0.10.0", "0.9.9") > 0);
    // Must not throw/crash on overflow text; contract returns -1/0/1.
    const int overflowCmp =
        net::compareVersions("99999999999999999999.0", "1.0");
    LP_CHECK(overflowCmp >= -1 && overflowCmp <= 1);
}

LP_TEST(security_ytdlp_sha_and_classification) {
    const auto pin = net::ytDlpPin();
    LP_CHECK(security::isHttpsUrl(pin.downloadUrl));
    LP_CHECK(pin.sha256Hex.size() == 64);
    LP_CHECK(net::sha256Matches(pin.sha256Hex, pin.sha256Hex));
    std::string flipped(pin.sha256Hex);
    flipped[0] = flipped[0] == 'a' ? 'b' : 'a';
    LP_CHECK(!net::sha256Matches(flipped, pin.sha256Hex));  // refuse logic
    LP_CHECK(!net::sha256Matches("", pin.sha256Hex));
    LP_CHECK(!net::sha256Matches(pin.sha256Hex, ""));
    const std::string sums = std::string(pin.sha256Hex) + "  yt-dlp.exe\n" +
                             std::string(64, '0') + "  other.exe\n";
    LP_CHECK(net::sha256FromSums(sums, "yt-dlp.exe") == pin.sha256Hex);
    LP_CHECK(net::sha256FromSums(sums, "missing.exe").empty());
    LP_CHECK(net::sha256FromSums("zz" + sums, "yt-dlp.exe").empty());
    LP_CHECK(!net::isDirectStreamUrl("https://h.example/x.mp4\n--exec=evil"));
    LP_CHECK(!net::needsResolver("https://h.example/watch?v=1 --exec=x"));
    LP_CHECK(net::needsResolver("https://www.youtube.com/watch?v=abc"));
    LP_CHECK(net::ytdlFormatForHeight(99999).find("1080") !=
             std::string::npos);
    LP_CHECK(net::ytdlFormatForHeight(-5).find("144") != std::string::npos);
}

LP_TEST(security_encode_job_injection) {
    tools::EncodeJob job;
    job.inputs = {"movie.mkv"};
    job.outputPath = "out.mp4";
    LP_CHECK(tools::planEncodeJob(job).valid);
    for (const char* bad : {"--o=/tmp/pwn.mp4", "lavfi=[color]",
                            "https://evil.example/x.mkv", "fd://0",
                            "movie.mkv\n--exec=x"}) {
        job.inputs = {bad};
        LP_CHECK(!tools::planEncodeJob(job).valid);
    }
    job.inputs = {"C:\\Videos\\Movie.MKV"};
    job.outputPath = "c:/videos/movie.mkv";  // same file, case/slash fold
    job.preset = tools::EncodePreset::CopyTrim;
    LP_CHECK(!tools::planEncodeJob(job).valid);
    job.inputs = {"a/../movie.mkv"};
    job.outputPath = "movie.mkv";
    LP_CHECK(!tools::planEncodeJob(job).valid);
    job.inputs.assign(1001, "a.mkv");
    job.outputPath = "out.mkv";
    LP_CHECK(!tools::planEncodeJob(job).valid);
    job.inputs = {"a.mkv"};
    job.startSeconds = std::numeric_limits<double>::quiet_NaN();
    LP_CHECK(!tools::planEncodeJob(job).valid);
    job.startSeconds = 1e308;
    LP_CHECK(!tools::planEncodeJob(job).valid);
    job.startSeconds = 0;
    job.endSeconds = std::numeric_limits<double>::infinity();
    LP_CHECK(!tools::planEncodeJob(job).valid);
}

LP_TEST(security_keys_headers_and_redaction) {
    LP_CHECK(security::validApiKey("AIzaSyExampleKey123"));
    for (const char* bad : {"", "key with space", "key\r\nInjected: 1",
                            "key\n", "key\t"}) {
        LP_CHECK(!security::validApiKey(bad));
    }
    LP_CHECK(!security::validApiKey(std::string(600, 'k')));
    const std::string log = security::redactSecrets(
        "GET /x?key=SECRETKEY123 failed SECRETKEY123", {"SECRETKEY123"});
    LP_CHECK(log.find("SECRETKEY123") == std::string::npos);
    // Gemini endpoint/model injection + request JSON escaping.
    LP_CHECK(subtitles::geminiEndpoint("gemini-3.8-flash").rfind(
                 "https://", 0) == 0);
    for (const char* bad : {"../evil", "gemini?key=x", "gemini/x",
                            "other-model", "gemini x", ""}) {
        LP_CHECK(subtitles::geminiEndpoint(bad).empty());
    }
    const std::uint8_t wav[] = {'R', 'I', 'F', 'F'};
    const std::string req = subtitles::buildGeminiRequestJson(
        "prompt\"},{\"evil\":1", wav, sizeof(wav));
    LP_CHECK(req.find("\\\"evil\\\"") != std::string::npos);
    LP_CHECK(subtitles::buildGeminiRequestJson("p", nullptr, 4).empty());
    LP_CHECK(security::safeNumber(std::numeric_limits<double>::quiet_NaN(),
                                  -24, 24) == "0.00");
    LP_CHECK(security::safeNumber(1e308, -24, 24) == "24.00");
}

LP_TEST(security_cache_poisoning_bounds) {
    using security::validCacheCounts;
    LP_CHECK(validCacheCounts(7200, 10, 100, 720000, 360000));
    LP_CHECK(!validCacheCounts(60, 10, 0, 10000000, 0));   // 40 MB gain
    LP_CHECK(!validCacheCounts(60, 10, 0, 0, 10000000));   // huge peaks
    LP_CHECK(!validCacheCounts(60, 10, 1000000, 0, 0));
    LP_CHECK(!validCacheCounts(std::numeric_limits<double>::quiet_NaN(),
                               10, 0, 0, 0));
    LP_CHECK(!validCacheCounts(-1, 10, 0, 0, 0));
    LP_CHECK(!validCacheCounts(60, 0, 0, 0, 0));
    LP_CHECK(!validCacheCounts(1e308, 10, 0, 0, 0));
}

LP_TEST(resource_cache_budgets_and_lru) {
    using namespace resource;
    static_assert(kStreamCacheBytes <= 32ull << 20);
    static_assert(kDiskCacheTotalBytes <= 64ull << 20);
    static_assert(kAnalysisCacheFileMaxBytes <= 16ull << 20);
    // 2 h film resident state far under 64 MB gate.
    const auto resident = preAnalysisResidentBytes(7200, 10);
    LP_CHECK(resident > 0 && resident < 16ull << 20);
    // LRU: 40 files x 4 MiB = 160 MiB -> evict to <=64 MiB and <=32.
    std::vector<std::uint64_t> sizes(40, 4ull << 20);
    const std::size_t evict = lruEvictCount(
        sizes.data(), sizes.size(), kDiskCacheTotalBytes, kDiskCacheMaxFiles);
    LP_CHECK(sizes.size() - evict <= kDiskCacheMaxFiles);
    std::uint64_t kept = 0;
    for (std::size_t i = evict; i < sizes.size(); ++i) kept += sizes[i];
    LP_CHECK(kept <= kDiskCacheTotalBytes);
    LP_CHECK(lruEvictCount(nullptr, 0, kDiskCacheTotalBytes, 32) == 0);
    std::vector<std::uint64_t> smallSizes(3, 1024);
    LP_CHECK(lruEvictCount(smallSizes.data(), 3, kDiskCacheTotalBytes, 32) == 0);
    // Polling intelligence: minimised << paused < playing.
    static_assert(kPollMinimisedMs >= 5 * kPollPausedMs);
    static_assert(kPollPausedMs >= 4 * kPollPlayingMs);
}

LP_TEST(resource_cpu_budgets_measured) {
    // Worst-case audio chain realtime factor (measured, printed).
    audio::AudioChain chain(audio::AudioChain::Config{});
    chain.equalizer().setEnabled(true);
    for (std::size_t i = 0; i < chain.equalizer().bandCount(); ++i)
        chain.equalizer().setBandGain(i, 3.0);
    chain.ceiling().setEnabled(true);
    chain.ceiling().setCeilingDb(-12.0);
    chain.setLevellingEnabled(true);
    std::vector<float> buf(48000 * 2);
    Rng rng;
    for (auto& v : buf) v = float(int(rng.next() % 2000) - 1000) / 1000.0f;
    const auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < 20; ++i) chain.process(buf.data(), 48000);
    const double secs = std::chrono::duration<double>(
                            std::chrono::steady_clock::now() - t0)
                            .count();
    const double realtimeFactor = 20.0 / secs;  // 20 s of audio
    std::printf("  [resource] worst chain %.0fx realtime = %.3f%% of a core\n",
                realtimeFactor, 100.0 / realtimeFactor);
    LP_CHECK(realtimeFactor > 25.0);  // ASan+UBSan build; ~200x native
    for (float v : buf) LP_CHECK(std::isfinite(v));
}

LP_TEST(security_fuzz_all_parsers_deterministic) {
    Rng rng;
    for (int i = 0; i < 500; ++i) {
        const std::string data = rng.bytes(rng.next() % 4096);
        (void)security::parsePlaylist(data);
        (void)security::sanitizeSubtitleText(data);
        (void)security::unwrapLightPlayProtocol("lightplay://" + data);
        (void)net::parseAppcast(data);
        (void)net::isDirectStreamUrl(data);
        (void)net::sha256FromSums(data, "yt-dlp.exe");
        (void)subtitles::parseCuesJson(data);
        (void)subtitles::styleProfileFromExamples(data);
        (void)subtitles::searchUrl(data, "ar", "");
        auto wav = subtitles::wavToMono16k(
            reinterpret_cast<const std::uint8_t*>(data.data()), data.size());
        LP_CHECK(wav.size() <= 44 + 16000u * 3600u * 2u);
    }
    // Realtime planner + analyser with hostile floats.
    analysis::RealtimePlanner planner(analysis::RealtimeConfig{});
    std::vector<float> hostile(48000 * 2);
    for (std::size_t i = 0; i < hostile.size(); ++i) {
        hostile[i] = (i % 7 == 0) ? std::numeric_limits<float>::quiet_NaN()
                     : (i % 11 == 0) ? std::numeric_limits<float>::infinity()
                                     : 10.0f;
    }
    planner.addChunk(hostile.data(), 48000, 0.0);
    const double gain = planner.gainDbAt(0.5);
    LP_CHECK(std::isfinite(gain) && gain <= 0.0);
    LP_CHECK(extras::shaderSourceLooksValid(extras::sharpenShaderSource()));
    LP_CHECK(!extras::shaderSourceLooksValid(""));
}
