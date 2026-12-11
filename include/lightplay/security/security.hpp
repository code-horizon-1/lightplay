#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>
namespace lightplay::security {
// Central, Qt-free input-validation for every untrusted surface:
// playlists, protocol handler, archive entries, proxy/update/subtitle
// URLs, API keys. Research basis (2026-12-11): crafted subtitles/
// playlists (VLC CVE-2007-6681/6683), FFmpeg/libass parser CVEs,
// yt-dlp --exec/aria2c injection (CVE-2025-54072, CVE-2026-50574),
// zip-slip, DLL search-order hijacking, option injection via
// filenames/URLs. Rule: allow-list schemes, bound everything, never
// let untrusted text become an option/filter/header.

[[nodiscard]] bool hasControlChars(std::string_view s) noexcept;
// Local path (incl. Windows drive/UNC) or allow-listed scheme only:
// http, https, rtsp, rtmp, udp, archive. Rejects lavfi:, fd:,
// memory:, avdevice:, file:, smb:, data:, javascript:, leading '-'
// (option injection), control chars, and overlong targets.
[[nodiscard]] bool isSafeMediaTarget(std::string_view target);
[[nodiscard]] bool isHttpsUrl(std::string_view url);
[[nodiscard]] bool validProxyUrl(std::string_view url);  // empty = off, valid
// lightplay://<percent-encoded target> -> target, "" when unsafe.
[[nodiscard]] std::string unwrapLightPlayProtocol(std::string_view arg);
[[nodiscard]] std::string percentDecode(std::string_view s);
// mpv archive://<archive>|<entry>, both sides escaped (% | ~);
// "" when entry is absolute, traverses (..), or has control chars.
[[nodiscard]] std::string archiveEntryUrl(std::string_view archiveAbsPath,
                                          std::string_view entry);
// Bounded m3u/m3u8/pls parse: skips comments/#EXT*/PLS headers,
// FileN= entries, drops unsafe targets, caps entries + line length.
[[nodiscard]] std::vector<std::string> parsePlaylist(
    std::string_view text, std::size_t maxEntries = 100000);
// Strip HTML/script tags, ASS override blocks {\...}, control chars;
// cap length. For subtitle text that reaches SRT/libass rendering.
[[nodiscard]] std::string sanitizeSubtitleText(std::string_view text,
                                               std::size_t maxChars = 500);
// API keys go into HTTP headers: no whitespace/control/CRLF, bounded.
[[nodiscard]] bool validApiKey(std::string_view key) noexcept;
[[nodiscard]] std::string redactSecrets(
    std::string_view text, const std::vector<std::string_view>& secrets);
[[nodiscard]] bool constantTimeEqual(std::string_view a,
                                     std::string_view b) noexcept;
// Lexical same-path check (case-folded, ./ ../ resolved textually,
// both slash kinds) for overwrite protection. Symlinks: caller also
// compares canonical paths when both exist.
[[nodiscard]] bool samePathLexical(std::string_view a, std::string_view b);
// Pre-analysis disk-cache consistency: counts must match duration so a
// hostile cache cannot force huge allocations (gain 10M floats was
// 40 MB, peaks far more, before this gate).
[[nodiscard]] bool validCacheCounts(double durationSeconds, double hopMs,
                                    std::uint64_t eventCount,
                                    std::uint64_t gainCount,
                                    std::uint64_t peakCount) noexcept;
// Finite, clamped, plain-decimal formatting for lavfi/mpv numeric
// options: NaN/Inf/hostile settings can never inject filter syntax.
[[nodiscard]] std::string safeNumber(double value, double lo, double hi,
                                     int decimals = 2);
}  // namespace lightplay::security
