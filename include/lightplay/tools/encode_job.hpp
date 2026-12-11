#pragma once
#include <string>
#include <utility>
#include <vector>
namespace lightplay::tools {
// Clean-room transcoder/trim/merge/GIF job specification (no Qt).
// The job is executed by a SECOND libmpv handle in encoding mode
// (mpv --o/--of/--ovc/--oac), so no ffmpeg.exe is shipped and playback
// is never disturbed. This core only validates the request and builds
// the exact option list, which makes every recipe unit-testable in CI
// on Linux+Windows without an encoder present.
//
// Researched limits (mpv encoding.rst, 2026-12-11):
//  - Codec options accept a comma list tried in order, so presets list
//    the preferred encoder first and a native fallback second. That
//    matters because the shipped LGPL libmpv may lack GPL encoders
//    (libx264/libx265): H.264 falls back to native mpeg4, H.265 to
//    AV1 (libsvtav1) then mpeg4. The container stays as chosen.
//  - Stream-copy trim (--ovc=copy) cuts on keyframes only; it is
//    instant and lossless but the start can shift to the previous
//    keyframe. Re-encode trim is frame-accurate (hr-seek).
//  - Multiple inputs encode sequentially into one output (merge);
//    inputs should share codec/resolution for a clean result, and
//    --orawts is never used (mpv warns it breaks multi-file encodes).
//  - GIF uses a single-pass lavfi split+palettegen+paletteuse graph
//    (palette from the actual clip), fps/width capped for size.
enum class EncodePreset {
    Mp4H264,       // .mp4  libx264/aac (fallback mpeg4)
    MkvH265,       // .mkv  libx265/libopus (fallback libsvtav1, mpeg4)
    WebmVp9,       // .webm libvpx-vp9/libopus
    Mp3Audio,      // .mp3  audio only, libmp3lame (fallback aac in .m4a name kept by caller)
    GifClip,       // .gif  palette GIF, no audio
    CopyTrim,      // .mkv  stream copy, keyframe cut, instant
};
struct EncodeJob {
    EncodePreset preset = EncodePreset::Mp4H264;
    std::vector<std::string> inputs;   // 1 = convert/trim, >1 = merge
    std::string outputPath;
    double startSeconds = 0.0;         // trim start (single input only)
    double endSeconds = -1.0;          // -1 = to end (single input only)
    int gifWidth = 480;                // GIF only, 160..1280
    int gifFps = 12;                   // GIF only, 5..30
    int qualityCrf = 23;               // re-encode presets, 10..40
};
struct EncodePlan {
    bool valid = false;
    std::string error;  // English diagnostic; UI shows translated text
    std::string outputExtension;  // ".mp4" etc, for save-dialog filter
    // mpv options in apply order (name, value), excluding the inputs.
    std::vector<std::pair<std::string, std::string>> options;
};
[[nodiscard]] EncodePlan planEncodeJob(const EncodeJob& job);
[[nodiscard]] const char* presetExtension(EncodePreset preset) noexcept;
}  // namespace lightplay::tools
