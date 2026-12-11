#pragma once
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>
namespace lightplay::archive {
// Clean-room ZIP central-directory listing (no extraction, no Qt).
// Used for archive-as-playlist: entries are played through libmpv's
// archive:// protocol (libarchive inside mpv), so nothing is unpacked
// to disk and RAM stays bounded regardless of archive size: only the
// EOCD tail (<=64 KiB) and the central directory (capped) are read.
struct ZipEntry {
    std::string name;              // UTF-8 as stored (flag bit 11) or raw bytes
    std::uint64_t uncompressedSize = 0;
    bool encrypted = false;
    bool isDirectory = false;
};
// Returns false on any structural problem (not a zip, truncated,
// multi-disk, central directory over the safety cap). Never throws.
[[nodiscard]] bool listZipEntries(const std::filesystem::path& path,
                                  std::vector<ZipEntry>& out);
}  // namespace lightplay::archive
