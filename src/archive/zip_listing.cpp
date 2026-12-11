#include "lightplay/archive/zip_listing.hpp"
#include <algorithm>
#include <cstring>
#include <fstream>
namespace lightplay::archive {
namespace {
std::uint16_t u16(const std::uint8_t* p) {
    return static_cast<std::uint16_t>(p[0] | (p[1] << 8));
}
std::uint32_t u32(const std::uint8_t* p) {
    return static_cast<std::uint32_t>(p[0]) |
           (static_cast<std::uint32_t>(p[1]) << 8) |
           (static_cast<std::uint32_t>(p[2]) << 16) |
           (static_cast<std::uint32_t>(p[3]) << 24);
}
std::uint64_t u64(const std::uint8_t* p) {
    return static_cast<std::uint64_t>(u32(p)) |
           (static_cast<std::uint64_t>(u32(p + 4)) << 32);
}
bool readAt(std::ifstream& f, std::uint64_t off, std::uint8_t* dst,
            std::size_t n) {
    f.clear();
    f.seekg(static_cast<std::streamoff>(off), std::ios::beg);
    return f.good() &&
           f.read(reinterpret_cast<char*>(dst),
                  static_cast<std::streamsize>(n)).good();
}
constexpr std::uint64_t kMaxCentralDir = 64ull << 20;  // 64 MiB cap
constexpr std::size_t kMaxEntries = 100000;
}  // namespace
bool listZipEntries(const std::filesystem::path& path, std::vector<ZipEntry>& out) {
    out.clear();
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f) return false;
    const std::uint64_t fileSize = static_cast<std::uint64_t>(f.tellg());
    if (fileSize < 22) return false;
    const std::size_t tailSize =
        static_cast<std::size_t>(std::min<std::uint64_t>(fileSize, 22 + 65535));
    std::vector<std::uint8_t> tail(tailSize);
    if (!readAt(f, fileSize - tailSize, tail.data(), tailSize)) return false;
    // Find End Of Central Directory, scanning backwards; comment length
    // must match exactly so a signature inside a comment is rejected.
    std::size_t eocd = SIZE_MAX;
    for (std::size_t i = tailSize - 22 + 1; i-- > 0;) {
        if (u32(&tail[i]) == 0x06054b50u &&
            i + 22 + u16(&tail[i + 20]) == tailSize) { eocd = i; break; }
    }
    if (eocd == SIZE_MAX) return false;
    const std::uint8_t* e = &tail[eocd];
    if (u16(e + 4) != 0 || u16(e + 6) != 0) return false;  // multi-disk
    std::uint64_t count = u16(e + 10);
    std::uint64_t cdSize = u32(e + 12);
    std::uint64_t cdOffset = u32(e + 16);
    if (count == 0xFFFF || cdSize == 0xFFFFFFFFull ||
        cdOffset == 0xFFFFFFFFull) {
        // ZIP64: locator sits 20 bytes before EOCD.
        const std::uint64_t eocdAbs = fileSize - tailSize + eocd;
        if (eocdAbs < 20) return false;
        std::uint8_t loc[20];
        if (!readAt(f, eocdAbs - 20, loc, sizeof(loc)) ||
            u32(loc) != 0x07064b50u) return false;
        if (u64(loc + 8) > fileSize || fileSize - u64(loc + 8) < 56)
            return false;  // hostile ZIP64 locator offset
        std::uint8_t rec[56];
        if (!readAt(f, u64(loc + 8), rec, sizeof(rec)) ||
            u32(rec) != 0x06064b50u) return false;
        count = u64(rec + 32);
        cdSize = u64(rec + 40);
        cdOffset = u64(rec + 48);
    }
    if (count > kMaxEntries || count * 46 > cdSize ||
        cdSize > kMaxCentralDir ||
        cdOffset > fileSize || cdSize > fileSize - cdOffset) return false;
    std::vector<std::uint8_t> cd(static_cast<std::size_t>(cdSize));
    if (cdSize > 0 && !readAt(f, cdOffset, cd.data(), cd.size()))
        return false;
    std::size_t pos = 0;
    for (std::uint64_t i = 0; i < count; ++i) {
        if (pos + 46 > cd.size() || u32(&cd[pos]) != 0x02014b50u)
            return false;
        const std::uint8_t* h = &cd[pos];
        const std::uint16_t flags = u16(h + 8);
        std::uint64_t usize = u32(h + 24);
        const std::size_t nameLen = u16(h + 28);
        const std::size_t extraLen = u16(h + 30);
        const std::size_t commentLen = u16(h + 32);
        if (pos + 46 + nameLen + extraLen + commentLen > cd.size())
            return false;
        // ZIP64 extra field (0x0001) carries real sizes when 0xFFFFFFFF.
        if (usize == 0xFFFFFFFFull) {
            std::size_t xp = pos + 46 + nameLen;
            const std::size_t xEnd = xp + extraLen;
            while (xp + 4 <= xEnd) {
                const std::uint16_t tag = u16(&cd[xp]);
                const std::size_t len = u16(&cd[xp + 2]);
                if (xp + 4 + len > xEnd) return false;
                if (tag == 0x0001 && len >= 8) usize = u64(&cd[xp + 4]);
                xp += 4 + len;
            }
        }
        for (std::size_t k = 0; k < nameLen; ++k) {
            const auto ch = cd[pos + 46 + k];
            if (ch < 0x20 || ch == 0x7F) return false;  // control/NUL name
        }
        ZipEntry entry;
        entry.name.assign(reinterpret_cast<const char*>(&cd[pos + 46]),
                          nameLen);
        entry.uncompressedSize = usize;
        entry.encrypted = (flags & 0x1) != 0;
        entry.isDirectory =
            !entry.name.empty() && entry.name.back() == '/';
        out.push_back(std::move(entry));
        pos += 46 + nameLen + extraLen + commentLen;
    }
    return true;
}
}  // namespace lightplay::archive
