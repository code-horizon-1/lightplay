#include "lightplay/net/ytdlp_resolver.hpp"

#include <algorithm>
#include <cctype>
#include "lightplay/security/security.hpp"

namespace lightplay::net {
namespace {

std::string lower(std::string_view s) {
    std::string out(s);
    std::transform(out.begin(), out.end(), out.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}

bool startsWith(std::string_view s, std::string_view prefix) {
    return s.size() >= prefix.size() && s.substr(0, prefix.size()) == prefix;
}

// Path component only (query/fragment stripped), lowercased.
std::string urlPathLower(std::string_view url) {
    const std::size_t scheme = url.find("://");
    std::string_view rest = scheme == std::string_view::npos
                                ? url
                                : url.substr(scheme + 3);
    const std::size_t slash = rest.find('/');
    std::string_view path = slash == std::string_view::npos
                                ? std::string_view{}
                                : rest.substr(slash);
    const std::size_t cut = path.find_first_of("?#");
    if (cut != std::string_view::npos) {
        path = path.substr(0, cut);
    }
    return lower(path);
}

bool endsWith(std::string_view s, std::string_view suffix) {
    return s.size() >= suffix.size() &&
           s.substr(s.size() - suffix.size()) == suffix;
}

} // namespace

YtDlpPin ytDlpPin() noexcept {
    // Pinned 2026-12-11 from the official release SHA2-256SUMS
    // (github.com/yt-dlp/yt-dlp/releases/download/2026.12.06/).
    // Refresh procedure: bump version+URL+hash together, never alone.
    return {"2026.12.06",
            "https://github.com/yt-dlp/yt-dlp/releases/download/"
            "2026.12.06/yt-dlp.exe",
            "ac8abef21e2c2a6a341cff7969b05497aad40390b22beb5ab1bd1cdcf8792df5"};
}

bool isDirectStreamUrl(std::string_view url) {
    if (security::hasControlChars(url) || url.find(' ') != std::string_view::npos)
        return false;
    const std::string u = lower(url);
    if (startsWith(u, "rtsp://") || startsWith(u, "rtmp://") ||
        startsWith(u, "udp://")) {
        return true;
    }
    if (!startsWith(u, "http://") && !startsWith(u, "https://")) {
        return false;
    }
    const std::string path = urlPathLower(url);
    static constexpr std::string_view kDirect[] = {
        ".m3u8", ".mpd",  ".mp4", ".m4v",  ".webm", ".mkv",  ".mov",
        ".avi",  ".ts",   ".mp3", ".m4a",  ".aac",  ".ogg",  ".opus",
        ".flac", ".wav",  ".flv", ".wmv",  ".mpg",  ".mpeg", ".3gp",
    };
    for (const std::string_view suffix : kDirect) {
        if (endsWith(path, suffix)) {
            return true;
        }
    }
    return false;
}

bool needsResolver(std::string_view url) {
    if (security::hasControlChars(url) ||
        url.find(' ') != std::string_view::npos)
        return false;
    const std::string u = lower(url);
    return (startsWith(u, "http://") || startsWith(u, "https://")) &&
           !isDirectStreamUrl(url);
}

std::string ytdlFormatForHeight(int maxHeight) {
    const int h = std::clamp(maxHeight, 144, 1080);
    const std::string hs = std::to_string(h);
    return "bestvideo[height<=?" + hs + "][vcodec^=avc1]+bestaudio/"
           "best[height<=?" + hs + "]/best";
}

double estimatedMegabytesPerHour(int maxHeight) {
    // Typical delivered bitrates (video+audio), MB/hour = Mbps*450.
    if (maxHeight <= 360) return 0.6 * 450.0;    // ~270 MB/h
    if (maxHeight <= 480) return 1.0 * 450.0;    // ~450 MB/h
    if (maxHeight <= 720) return 2.5 * 450.0;    // ~1.1 GB/h
    return 5.0 * 450.0;                          // 1080p ~2.25 GB/h
}

std::string sha256FromSums(std::string_view sumsBody,
                           std::string_view fileName) {
    std::size_t pos = 0;
    while (pos < sumsBody.size()) {
        const std::size_t eol = sumsBody.find('\n', pos);
        std::string_view line = sumsBody.substr(
            pos, eol == std::string_view::npos ? std::string_view::npos
                                               : eol - pos);
        pos = eol == std::string_view::npos ? sumsBody.size() : eol + 1;
        // GNU format: "<64 hex><space><space-or-*><name>"
        if (line.size() > 66 && line[64] == ' ' &&
            (line[65] == ' ' || line[65] == '*') &&
            line.substr(66) == fileName) {
            const std::string hash = lower(line.substr(0, 64));
            const bool hex = std::all_of(hash.begin(), hash.end(), [](char c) {
                return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
            });
            if (hex) {
                return hash;
            }
        }
    }
    return {};
}

bool sha256Matches(std::string_view actualHex, std::string_view expectedHex) {
    if (actualHex.size() != 64 || expectedHex.size() != 64) {
        return false;
    }
    return security::constantTimeEqual(lower(actualHex), lower(expectedHex));
}

} // namespace lightplay::net
