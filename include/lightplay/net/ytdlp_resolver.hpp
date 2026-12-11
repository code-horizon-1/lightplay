#pragma once

#include <string>
#include <string_view>

namespace lightplay::net {

// Web player-server resolver tier (user addition): direct HLS/DASH/HTTP
// streams play in libmpv directly; page URLs (YouTube etc.) resolve via
// yt-dlp, downloaded ON FIRST USE only (never bundled, never background)
// from the official GitHub release, pinned to an exact stable version
// and verified against its published SHA-256 before it is ever run.
// A hash mismatch deletes the download and refuses to execute it.
//
// Research (2026-12-11): latest stable yt-dlp is 2026.12.06 (released
// 2026-12-06); yt-dlp.exe is the official Win10+ x64 standalone binary
// with yt-dlp-ejs bundled. Full YouTube support additionally needs an
// external JavaScript runtime (deno >= 2.3 recommended, node >= 22, or
// QuickJS >= 2025-04-26; older QuickJS can take minutes). There is no
// official pinned Windows QuickJS binary to download-verify, so
// LightPlay detects an installed runtime and passes --js-runtimes via
// mpv ytdl-raw-options; without one, extraction still works for most
// sites with possibly fewer YouTube formats (stated honestly in UI).
// DRM services (Netflix etc.) cannot play in this pipeline, by design.

struct YtDlpPin {
    std::string_view version;
    std::string_view downloadUrl;
    std::string_view sha256Hex;  // of yt-dlp.exe, from SHA2-256SUMS
};

[[nodiscard]] YtDlpPin ytDlpPin() noexcept;

// True for URLs libmpv can stream directly (no resolver needed):
// .m3u8/.mpd/.mp4/.webm/.mp3/... path suffixes, rtsp/rtmp.
[[nodiscard]] bool isDirectStreamUrl(std::string_view url);
// True for http(s) page URLs that need the yt-dlp resolver tier.
[[nodiscard]] bool needsResolver(std::string_view url);

// mpv ytdl-format value capping quality (bandwidth + Skylake HW decode):
// H.264 up to maxHeight + best audio, sane fallbacks. maxHeight is
// clamped to [144, 1080] - higher only burns CPU/bandwidth here.
[[nodiscard]] std::string ytdlFormatForHeight(int maxHeight);

// Expected stream bandwidth for the quality cap, MB per hour (typical
// H.264+AAC bitrates; for the user's internet-budget display).
[[nodiscard]] double estimatedMegabytesPerHour(int maxHeight);

// Parse a GNU-style SHA2-256SUMS body and return the hash listed for
// fileName, or "" when absent/malformed. Comparison is the caller's
// job against the pin (never trust the sums file alone).
[[nodiscard]] std::string sha256FromSums(std::string_view sumsBody,
                                         std::string_view fileName);
[[nodiscard]] bool sha256Matches(std::string_view actualHex,
                                 std::string_view expectedHex);

} // namespace lightplay::net
