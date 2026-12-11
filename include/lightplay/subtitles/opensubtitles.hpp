#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace lightplay::subtitles {

// Online subtitle search via the OpenSubtitles REST API v1
// (api.opensubtitles.com/api/v1). Research (2026-12-11): every request
// needs an Api-Key header identifying the application plus a descriptive
// User-Agent; without a key the API returns 403. LightPlay therefore
// ships NO key (a shipped key would be extracted and abused, and faking
// one is dishonest): the user pastes their own free consumer key once,
// stored in settings, and search/download then work with their quota.
// Search is by moviehash (exact-file fingerprint) and/or title query;
// download is POST /download {file_id} -> temporary link -> .srt file
// loaded through the normal subtitle path. Subtitles stay optional/off
// by default per user spec; nothing is fetched without explicit action.

inline constexpr std::string_view kOpenSubtitlesBaseUrl =
    "https://api.opensubtitles.com/api/v1";
inline constexpr std::string_view kOpenSubtitlesUserAgent = "LightPlay v0.1.0";

// OpenSubtitles moviehash: fileSize + sum of little-endian uint64 words
// of the first and last 64 KiB. head/tail must each be 65536 bytes
// (files smaller than 128 KiB have no valid hash -> returns "").
// Result is 16 lowercase hex digits, zero-padded.
[[nodiscard]] std::string movieHash(std::uint64_t fileSize,
                                    const std::uint8_t* head,
                                    std::size_t headBytes,
                                    const std::uint8_t* tail,
                                    std::size_t tailBytes);

// GET /subtitles URL. languages is a comma list ("ar,en"); empty query
// and empty hash yield "" (nothing to search). Values are percent-
// encoded. order_by=download_count keeps the best match first.
[[nodiscard]] std::string searchUrl(std::string_view query,
                                    std::string_view languages,
                                    std::string_view movieHashHex);

[[nodiscard]] std::string percentEncode(std::string_view value);

} // namespace lightplay::subtitles
