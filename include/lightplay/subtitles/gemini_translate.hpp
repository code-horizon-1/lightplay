#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>
namespace lightplay::subtitles {
// Speech -> Arabic TEXT subtitles via Google Gemini (never voice-to-
// voice; user spec). Research 2026-12-11: generateContent REST
// (generativelanguage.googleapis.com/v1beta/models/<model>:generateContent,
// x-goog-api-key header), audio inlineData base64; latest Flash
// gemini-3.8-flash (configurable, user may pick another stable model).
// Dedicated gemini-transcribe-1 (2026-12-10) is transcription-only and
// its JSON mode is rejected on generateContent, so translation uses a
// multimodal Flash model in one pass. Audio tokens ~32/s. No shipped/
// fake key: user pastes their own Google AI Studio key, settings only.
// Internet budget: audio is downmixed/resampled to 16 kHz mono PCM16
// (32 KB/s, ~2.56 MB/min after base64) in 240 s chunks (~10 MB request,
// under inline limits), sequential, explicit action only, cancellable.
// RAM: one chunk at a time (~7.7 MB PCM), regardless of film length.
inline constexpr std::string_view kGeminiDefaultModel = "gemini-3.8-flash";
inline constexpr double kGeminiChunkSeconds = 240.0;
inline constexpr double kGeminiChunkOverlapSeconds = 5.0;

struct SubtitleCue {
    double startSeconds = 0.0;
    double endSeconds = 0.0;
    std::string source;  // transcribed speech (may be empty)
    std::string arabic;  // translated text (SRT body)
};
struct ChunkPlan { double startSeconds = 0.0; double lengthSeconds = 0.0; };
// Overlapping chunks so a sentence cut at a boundary is heard whole in
// the next chunk; dedupe in repairCues drops the overlap repeats.
[[nodiscard]] std::vector<ChunkPlan> planChunks(double durationSeconds,
                                                double chunkSeconds = kGeminiChunkSeconds,
                                                double overlapSeconds = kGeminiChunkOverlapSeconds);
[[nodiscard]] bool validGeminiModel(std::string_view model);
[[nodiscard]] std::string geminiEndpoint(std::string_view model);  // "" if invalid
[[nodiscard]] std::string base64Encode(const std::uint8_t* data, std::size_t bytes);
[[nodiscard]] std::string jsonEscape(std::string_view value);
// Few-shot style: example Arabic cues (from burned-in subtitle OCR or an
// .srt the user trusts). Returns a bounded prompt block + stats; empty
// examples -> empty block. OCR itself is not bundled (lightness): the
// user supplies OCR/SRT text, design in docs/UPDATES_AND_AI.md.
struct StyleProfile {
    std::size_t examples = 0;
    double averageChars = 0.0;
    std::string promptBlock;
};
[[nodiscard]] StyleProfile styleProfileFromExamples(std::string_view exampleText);
[[nodiscard]] std::string buildGeminiPrompt(double chunkLengthSeconds,
                                            const StyleProfile& style);
// Full generateContent request JSON with inline WAV audio.
[[nodiscard]] std::string buildGeminiRequestJson(std::string_view prompt,
                                                 const std::uint8_t* wav,
                                                 std::size_t wavBytes);
// Parse model text: JSON array of {start,end,source,arabic} (also
// tolerates ```json fences and surrounding prose). Bounded cue count.
[[nodiscard]] std::vector<SubtitleCue> parseCuesJson(std::string_view text);
// Timing repair: offset to absolute time, clamp, sort, drop empty /
// duplicate / overlap-repeat cues, enforce 0.8..7 s duration and
// >=0.08 s gaps, no overlaps. keepFromSeconds drops cues that start
// before it (overlap region already covered by the previous chunk).
[[nodiscard]] std::vector<SubtitleCue> repairCues(std::vector<SubtitleCue> cues,
                                                  double offsetSeconds,
                                                  double mediaDurationSeconds,
                                                  double keepFromSeconds = 0.0);
[[nodiscard]] std::string renderSrt(const std::vector<SubtitleCue>& cues);
// WAV (PCM16/24/32, float32, extensible) -> 16 kHz mono PCM16 WAV bytes.
// Returns empty on unsupported/corrupt input. Bounded output size.
[[nodiscard]] std::vector<std::uint8_t> wavToMono16k(const std::uint8_t* wav,
                                                     std::size_t wavBytes);
// Upload estimate for the confirmation dialog (MB, base64 included).
[[nodiscard]] double estimatedUploadMegabytes(double durationSeconds);
} // namespace lightplay::subtitles
