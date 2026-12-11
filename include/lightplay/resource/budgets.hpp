#pragma once
#include <cstddef>
#include <cstdint>
namespace lightplay::resource {
// Resource-intelligence budgets (user rule: RAM+CPU minimal, NEVER
// large cache storage). Single source of truth, asserted by tests;
// UI/player constants must not exceed these.
inline constexpr std::uint64_t kStreamCacheBytes = 30ull << 20;  // demuxer 24+6 MiB
inline constexpr int kStreamCacheSeconds = 15;
inline constexpr std::uint64_t kDiskCacheTotalBytes = 64ull << 20;  // all analysis cache
inline constexpr std::size_t kDiskCacheMaxFiles = 32;
inline constexpr std::uint64_t kAnalysisCacheFileMaxBytes = 16ull << 20;
inline constexpr std::uint64_t kSubtitleDownloadMaxBytes = 5ull << 20;
inline constexpr std::uint64_t kAppcastMaxBytes = 1ull << 20;
inline constexpr std::uint64_t kApiJsonMaxBytes = 4ull << 20;
inline constexpr std::uint64_t kYtDlpDownloadMaxBytes = 64ull << 20;
inline constexpr std::uint64_t kPlaylistFileMaxBytes = 16ull << 20;
inline constexpr std::size_t kPlaylistMaxEntries = 100000;
inline constexpr std::size_t kFolderScanMaxEntries = 100000;
inline constexpr std::size_t kLibraryMaxEntries = 5000;
// Polling: playing = 4 Hz position UI; paused/idle = 1 Hz heartbeat
// (event wakeups still arrive via mpv events on next poll); minimised
// = 0.2 Hz. No timer at all before first playback initialisation.
inline constexpr int kPollPlayingMs = 250;
inline constexpr int kPollPausedMs = 1000;
inline constexpr int kPollMinimisedMs = 5000;
// LRU eviction decision for the disk cache: given file sizes oldest
// first, how many oldest files to delete to fit total+count caps.
[[nodiscard]] std::size_t lruEvictCount(const std::uint64_t* sizesOldestFirst,
                                        std::size_t count,
                                        std::uint64_t totalCap,
                                        std::size_t maxFiles) noexcept;
// Estimated resident bytes of pre-analysis result for a duration:
// gain curve (float/hop) + waveform peaks (16 B/bucket at 50/s) +
// analyser bins. Used by budget tests; must stay << 64 MB for 2 h.
[[nodiscard]] std::uint64_t preAnalysisResidentBytes(double durationSeconds,
                                                     double hopMs) noexcept;
}  // namespace lightplay::resource
