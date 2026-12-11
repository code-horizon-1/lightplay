#pragma once
#include <string>
#include <string_view>
#include <vector>
namespace lightplay::net {
// Signed auto-update design (research 2026-12-11, docs/UPDATES_AND_AI.md):
// WinSparkle 0.9.4 (latest stable, Jul 2026) reads a Sparkle appcast
// over HTTPS and REQUIRES an EdDSA (Ed25519) signature per enclosure
// (winsparkle-tool sign; public key embedded in the app) - separate
// from Authenticode, which SignPath Foundation provides free to public
// OSS (OSI licence, MFA, prior release, manual approval per release).
// Until the maintainer generates the Ed25519 keypair, gets SignPath
// approval and CI ships WinSparkle.dll (workflow untouched here), the
// app does an honest check-only flow: fetch appcast, compare versions,
// show the signed-download link; it never downloads/runs an installer
// whose signature it cannot verify. No resident process, no silent
// background checks: explicit menu action only (internet budget).
struct AppcastItem {
    std::string version;
    std::string url;          // enclosure download URL (https only)
    std::string edSignature;  // sparkle:edSignature, may be empty
    std::string sha256;       // optional sparkle:sha256 / sha256 attr
    long long lengthBytes = 0;
};
// Parse first <item> enclosure from a Sparkle appcast. Empty on junk.
[[nodiscard]] AppcastItem parseAppcast(std::string_view xml);
// -1/0/1 dotted-numeric compare ("0.10.0" > "0.9.9"); junk = 0 parts.
[[nodiscard]] int compareVersions(std::string_view a, std::string_view b);
[[nodiscard]] bool isUpdateAvailable(std::string_view current,
                                     const AppcastItem& item);
// Media library (in-app): classify/filter/sort local media paths.
// Thumbnails are NOT generated here (Explorer thumbnail provider is a
// separate COM DLL + installer registration, design in docs); the
// library is a zero-cost index over folders the user already opened.
[[nodiscard]] bool isLibraryMediaPath(std::string_view path);
[[nodiscard]] std::vector<std::string> filterLibrary(
    const std::vector<std::string>& paths, std::string_view query);
} // namespace lightplay::net
