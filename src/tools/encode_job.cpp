#include "lightplay/tools/encode_job.hpp"
#include <cmath>
#include <cstdio>
#include "lightplay/security/security.hpp"
namespace lightplay::tools {
namespace {
std::string num(double v) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%.3f", v);
    return buf;
}
bool endsWithNoCase(const std::string& s, const char* suffix) {
    const std::string suf(suffix);
    if (s.size() < suf.size()) return false;
    for (std::size_t i = 0; i < suf.size(); ++i) {
        char a = s[s.size() - suf.size() + i];
        char b = suf[i];
        if (a >= 'A' && a <= 'Z') a = static_cast<char>(a - 'A' + 'a');
        if (a != b) return false;
    }
    return true;
}
}  // namespace
const char* presetExtension(EncodePreset preset) noexcept {
    switch (preset) {
        case EncodePreset::Mp4H264: return ".mp4";
        case EncodePreset::MkvH265: return ".mkv";
        case EncodePreset::WebmVp9: return ".webm";
        case EncodePreset::Mp3Audio: return ".mp3";
        case EncodePreset::GifClip: return ".gif";
        case EncodePreset::CopyTrim: return ".mkv";
    }
    return ".mkv";
}
EncodePlan planEncodeJob(const EncodeJob& job) {
    EncodePlan plan;
    plan.outputExtension = presetExtension(job.preset);
    const auto fail = [&plan](const char* msg) {
        plan.error = msg;
        return plan;
    };
    if (job.inputs.empty()) return fail("no input file");
    if (job.inputs.size() > 1000) return fail("too many inputs");
    for (const std::string& in : job.inputs) {
        if (in.empty() || !security::isSafeMediaTarget(in) ||
            in.rfind("http", 0) == 0 || in.rfind("rtsp", 0) == 0 ||
            in.rfind("archive:", 0) == 0)
            return fail("unsafe input path");  // local files only
        if (security::samePathLexical(in, job.outputPath))
            return fail("output would overwrite input");
    }
    if (security::hasControlChars(job.outputPath) ||
        job.outputPath.rfind("-", 0) == 0)
        return fail("unsafe output path");
    if (job.outputPath.empty()) return fail("no output file");
    if (!endsWithNoCase(job.outputPath, plan.outputExtension.c_str())) {
        return fail("output extension does not match preset");
    }
    const bool trim = job.startSeconds > 0.0 || job.endSeconds > 0.0;
    if (trim && job.inputs.size() != 1) {
        return fail("trim applies to a single input; merge is whole files");
    }
    if (!std::isfinite(job.startSeconds) || job.startSeconds < 0.0 ||
        job.startSeconds > 7.0 * 86400.0) {
        return fail("invalid start time");
    }
    if (job.endSeconds > 0.0 &&
        (!std::isfinite(job.endSeconds) ||
         job.endSeconds <= job.startSeconds ||
         job.endSeconds > 7.0 * 86400.0)) {
        return fail("end time must be after start time");
    }
    if (job.qualityCrf < 10 || job.qualityCrf > 40) {
        return fail("quality out of range");
    }
    if (job.preset == EncodePreset::GifClip) {
        if (job.gifWidth < 160 || job.gifWidth > 1280 ||
            job.gifFps < 5 || job.gifFps > 30) {
            return fail("GIF size/fps out of range");
        }
        // A GIF of a whole film is gigabytes; require a bounded clip.
        if (job.endSeconds <= 0.0 ||
            job.endSeconds - job.startSeconds > 60.0) {
            return fail("GIF clip must be at most 60 seconds");
        }
    }
    auto& o = plan.options;
    // Encoding handle hygiene: no scripts/osc/subtitles burned in, no
    // network, no cache (local files, minimal RAM), untimed = as fast
    // as the encoder goes, exact seek for frame-accurate trim.
    o.emplace_back("osc", "no");
    o.emplace_back("load-scripts", "no");
    o.emplace_back("input-default-bindings", "no");
    o.emplace_back("ytdl", "no");
    o.emplace_back("cache", "no");
    o.emplace_back("untimed", "yes");
    o.emplace_back("hr-seek", "yes");
    o.emplace_back("sub", "no");
    o.emplace_back("o", job.outputPath);
    const std::string crf = std::to_string(job.qualityCrf);
    switch (job.preset) {
        case EncodePreset::Mp4H264:
            o.emplace_back("of", "mp4");
            o.emplace_back("ovc", "libx264,mpeg4");
            o.emplace_back("ovcopts", "crf=" + crf + ",preset=medium");
            o.emplace_back("oac", "aac");
            o.emplace_back("oacopts", "b=160k");
            o.emplace_back("ofopts", "movflags=+faststart");
            break;
        case EncodePreset::MkvH265:
            o.emplace_back("of", "matroska");
            o.emplace_back("ovc", "libx265,libsvtav1,mpeg4");
            o.emplace_back("ovcopts", "crf=" + crf + ",preset=medium");
            o.emplace_back("oac", "libopus,aac");
            o.emplace_back("oacopts", "b=128k");
            break;
        case EncodePreset::WebmVp9:
            o.emplace_back("of", "webm");
            o.emplace_back("ovc", "libvpx-vp9");
            o.emplace_back("ovcopts", "crf=" + crf + ",b=0,row-mt=1");
            o.emplace_back("oac", "libopus");
            o.emplace_back("oacopts", "b=128k");
            break;
        case EncodePreset::Mp3Audio:
            o.emplace_back("of", "mp3");
            o.emplace_back("vid", "no");
            o.emplace_back("oac", "libmp3lame");
            o.emplace_back("oacopts", "b=192k");
            break;
        case EncodePreset::GifClip: {
            o.emplace_back("of", "gif");
            o.emplace_back("ovc", "gif");
            o.emplace_back("oac", "no");
            // Single-pass palette from the clip itself (validated with
            // FFmpeg 8.1.2): fps cap, lanczos scale, split/palettegen/
            // paletteuse. Width even via -2 height.
            const std::string graph =
                "fps=" + std::to_string(job.gifFps) + ",scale=" +
                std::to_string(job.gifWidth) +
                ":-2:flags=lanczos,split[s0][s1];"
                "[s0]palettegen=stats_mode=diff[p];"
                "[s1][p]paletteuse=dither=bayer:bayer_scale=5";
            o.emplace_back("vf", "lavfi=[" + graph + "]");
            break;
        }
        case EncodePreset::CopyTrim:
            o.emplace_back("of", "matroska");
            o.emplace_back("ovc", "copy");
            o.emplace_back("oac", "copy");
            break;
    }
    if (job.startSeconds > 0.0) o.emplace_back("start", num(job.startSeconds));
    if (job.endSeconds > 0.0) o.emplace_back("end", num(job.endSeconds));
    plan.valid = true;
    return plan;
}
}  // namespace lightplay::tools
