#include "lightplay/subtitles/opensubtitles.hpp"

#include <cstdio>
#include <cstring>

namespace lightplay::subtitles {
namespace {
constexpr std::size_t kHashChunkBytes = 65536;

std::uint64_t sumWords(const std::uint8_t* data) {
    std::uint64_t sum = 0;
    for (std::size_t i = 0; i < kHashChunkBytes; i += 8) {
        std::uint64_t word = 0;
        std::memcpy(&word, data + i, 8);  // little-endian hosts (x86_64)
        sum += word;                      // wraps mod 2^64 by design
    }
    return sum;
}
} // namespace

std::string movieHash(std::uint64_t fileSize, const std::uint8_t* head,
                      std::size_t headBytes, const std::uint8_t* tail,
                      std::size_t tailBytes) {
    if (head == nullptr || tail == nullptr ||
        headBytes < kHashChunkBytes || tailBytes < kHashChunkBytes ||
        fileSize < 2 * kHashChunkBytes) {
        return {};
    }
    const std::uint64_t hash = fileSize + sumWords(head) + sumWords(tail);
    char buf[17];
    std::snprintf(buf, sizeof(buf), "%016llx",
                  static_cast<unsigned long long>(hash));
    return buf;
}

std::string percentEncode(std::string_view value) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(value.size());
    for (const unsigned char c : value) {
        const bool unreserved = (c >= 'A' && c <= 'Z') ||
                                (c >= 'a' && c <= 'z') ||
                                (c >= '0' && c <= '9') || c == '-' ||
                                c == '_' || c == '.' || c == '~' || c == ',';
        if (unreserved) {
            out += static_cast<char>(c);
        } else {
            out += '%';
            out += kHex[c >> 4];
            out += kHex[c & 0xF];
        }
    }
    return out;
}

std::string searchUrl(std::string_view query, std::string_view languages,
                      std::string_view movieHashHex) {
    if (query.size() > 512 || languages.size() > 64) return {};
    for (char c : languages) {
        const bool ok = (c >= 'a' && c <= 'z') || c == '-' || c == ',';
        if (!ok) return {};
    }
    if (!movieHashHex.empty()) {
        if (movieHashHex.size() != 16) return {};
        for (char c : movieHashHex) {
            const bool ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
            if (!ok) return {};
        }
    }
    if (query.empty() && movieHashHex.empty()) {
        return {};
    }
    std::string url(kOpenSubtitlesBaseUrl);
    url += "/subtitles?order_by=download_count&order_direction=desc";
    if (!languages.empty()) {
        url += "&languages=" + percentEncode(languages);
    }
    if (!movieHashHex.empty()) {
        url += "&moviehash=" + percentEncode(movieHashHex);
    }
    if (!query.empty()) {
        url += "&query=" + percentEncode(query);
    }
    return url;
}

} // namespace lightplay::subtitles
