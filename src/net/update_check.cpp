#include "lightplay/net/update_check.hpp"
#include <algorithm>
#include <cctype>
#include "lightplay/security/security.hpp"
namespace lightplay::net {
namespace {
std::string attr(std::string_view xml, std::string_view name) {
    std::size_t pos = 0;
    while (true) {
        pos = xml.find(name, pos);
        if (pos == std::string_view::npos) return {};
        // Attribute-name boundary: reject xurl=/data-url= spoofs.
        if (pos == 0 || xml[pos - 1] == ' ' || xml[pos - 1] == '\t' ||
            xml[pos - 1] == '\n' || xml[pos - 1] == '<')
            break;
        pos += name.size();
    }
    if (pos == std::string_view::npos) return {};
    pos += name.size();
    while (pos < xml.size() && (xml[pos] == ' ' || xml[pos] == '=')) ++pos;
    if (pos >= xml.size() || (xml[pos] != '"' && xml[pos] != '\'')) return {};
    char quote = xml[pos++];
    std::size_t end = xml.find(quote, pos);
    if (end == std::string_view::npos) return {};
    return std::string(xml.substr(pos, end - pos));
}
std::string tagText(std::string_view xml, std::string_view tag) {
    std::string open = "<" + std::string(tag) + ">";
    std::size_t pos = xml.find(open);
    if (pos == std::string_view::npos) return {};
    pos += open.size();
    std::size_t end = xml.find('<', pos);
    if (end == std::string_view::npos) return {};
    std::string out(xml.substr(pos, end - pos));
    std::size_t b = out.find_first_not_of(" \t\r\n");
    std::size_t e = out.find_last_not_of(" \t\r\n");
    return b == std::string::npos ? std::string{} : out.substr(b, e - b + 1);
}
std::string lower(std::string_view s) {
    std::string out(s);
    std::transform(out.begin(), out.end(), out.begin(),
                   [](unsigned char c){ return char(std::tolower(c)); });
    return out;
}
} // namespace
AppcastItem parseAppcast(std::string_view xml) {
    AppcastItem item;
    std::size_t enc = xml.find("<enclosure");
    if (enc == std::string_view::npos) return item;
    std::string_view scope = xml.substr(enc, std::min<std::size_t>(xml.size() - enc, 4096));
    item.url = attr(scope, "url");
    item.version = attr(scope, "sparkle:version");
    if (item.version.empty()) item.version = tagText(xml, "sparkle:version");
    item.edSignature = attr(scope, "sparkle:edSignature");
    item.sha256 = attr(scope, "sparkle:sha256");
    if (item.sha256.empty()) item.sha256 = attr(scope, "sha256");
    std::string len = attr(scope, "length");
    if (!len.empty()) { try { item.lengthBytes = std::stoll(len); } catch (...) { item.lengthBytes = 0; } }
    if (item.lengthBytes < 0 || item.lengthBytes > (2LL << 30)) item.lengthBytes = 0;
    if (!security::isHttpsUrl(item.url)) item.url.clear();  // HTTPS+host only
    for (char c : item.version) {
        const bool ok = std::isdigit(static_cast<unsigned char>(c)) || c == '.';
        if (!ok) { item.version.clear(); break; }
    }
    return item;
}
int compareVersions(std::string_view a, std::string_view b) {
    auto parts = [](std::string_view v) {
        std::vector<long long> out;
        std::size_t pos = 0;
        while (pos <= v.size() && out.size() < 8) {
            std::size_t dot = v.find('.', pos);
            std::string part(v.substr(pos, dot == std::string_view::npos ? std::string_view::npos : dot - pos));
            long long n = 0;
            try { n = part.empty() ? 0 : std::stoll(part); } catch (...) { n = 0; }
            out.push_back(n);
            if (dot == std::string_view::npos) break;
            pos = dot + 1;
        }
        return out;
    };
    auto pa = parts(a), pb = parts(b);
    for (std::size_t i = 0; i < std::max(pa.size(), pb.size()); ++i) {
        long long x = i < pa.size() ? pa[i] : 0;
        long long y = i < pb.size() ? pb[i] : 0;
        if (x != y) return x < y ? -1 : 1;
    }
    return 0;
}
bool isUpdateAvailable(std::string_view current, const AppcastItem& item) {
    return !item.version.empty() && !item.url.empty() &&
           compareVersions(item.version, current) > 0;
}
bool isLibraryMediaPath(std::string_view path) {
    static constexpr std::string_view kExt[] = {
        ".mp4", ".mkv", ".avi", ".mov", ".wmv", ".flv", ".webm", ".m4v",
        ".mpg", ".mpeg", ".ts", ".m2ts", ".3gp", ".ogv", ".mp3", ".flac",
        ".aac", ".ogg", ".opus", ".wav", ".m4a", ".wma"};
    std::string p = lower(path);
    for (auto ext : kExt)
        if (p.size() > ext.size() && p.rfind(ext) == p.size() - ext.size()) return true;
    return false;
}
std::vector<std::string> filterLibrary(const std::vector<std::string>& paths,
                                       std::string_view query) {
    std::string q = lower(query);
    std::vector<std::string> out;
    for (const auto& p : paths) {
        if (!isLibraryMediaPath(p)) continue;
        if (q.empty() || lower(p).find(q) != std::string::npos) out.push_back(p);
    }
    std::sort(out.begin(), out.end(), [](const std::string& a, const std::string& b){
        return lower(a) < lower(b);
    });
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return out;
}
} // namespace lightplay::net
