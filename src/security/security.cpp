#include "lightplay/security/security.hpp"
#include <algorithm>
#include <cctype>
#include <limits>
#include <cmath>
#include <cstdio>
namespace lightplay::security {
namespace {
std::string lower(std::string_view s) {
    std::string o(s);
    std::transform(o.begin(), o.end(), o.begin(),
                   [](unsigned char c) { return char(std::tolower(c)); });
    return o;
}
bool startsWith(std::string_view s, std::string_view p) {
    return s.size() >= p.size() && s.substr(0, p.size()) == p;
}
std::string_view trim(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t' ||
                          s.front() == '\r' || s.front() == '\n'))
        s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' ||
                          s.back() == '\r' || s.back() == '\n'))
        s.remove_suffix(1);
    return s;
}
int hexVal(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}
bool validHostUrl(std::string_view url, bool httpsOnly) {
    if (url.empty() || url.size() > 8192 || hasControlChars(url)) return false;
    for (char c : url)
        if (c == ' ' || c == '"' || c == '<' || c == '>') return false;
    const std::string u = lower(url);
    std::size_t schemeEnd = 0;
    if (startsWith(u, "https://")) schemeEnd = 8;
    else if (!httpsOnly && startsWith(u, "http://")) schemeEnd = 7;
    else return false;
    std::string_view rest = url.substr(schemeEnd);
    const std::size_t slash = rest.find_first_of("/?#");
    std::string_view host = rest.substr(0, slash);
    if (host.empty()) return false;
    // Strip userinfo for host validation; credentials in update/
    // subtitle URLs are a phishing/confusion vector, reject them.
    if (host.find('@') != std::string_view::npos) return false;
    // Optional :port must be numeric 1..65535.
    if (const std::size_t colon = host.rfind(':');
        colon != std::string_view::npos && host.find(']') == std::string_view::npos) {
        const std::string_view port = host.substr(colon + 1);
        if (port.empty() || port.size() > 5) return false;
        long p = 0;
        for (char c : port) {
            if (c < '0' || c > '9') return false;
            p = p * 10 + (c - '0');
        }
        if (p < 1 || p > 65535) return false;
        host = host.substr(0, colon);
    }
    if (host.empty()) return false;
    for (char c : host) {
        const bool ok = std::isalnum(static_cast<unsigned char>(c)) ||
                        c == '.' || c == '-' || c == '_' || c == '[' ||
                        c == ']' || c == ':';
        if (!ok) return false;
    }
    return true;
}
}  // namespace

bool hasControlChars(std::string_view s) noexcept {
    for (unsigned char c : s)
        if (c < 0x20 || c == 0x7F) return true;
    return false;
}

bool isSafeMediaTarget(std::string_view t) {
    if (hasControlChars(t)) return false;  // even at the edges: trim
    // must not launder a control-char target into a "safe" one
    t = trim(t);
    if (t.empty() || t.size() > 8192 || hasControlChars(t)) return false;
    if (t.front() == '-') return false;  // option injection
    if (startsWith(lower(t), "lavfi=") || startsWith(lower(t), "lavfi:"))
        return false;  // filter-graph protocol injection
    // Windows drive C:\ or C:/ and UNC \\server\share are local paths.
    if (t.size() >= 3 && std::isalpha(static_cast<unsigned char>(t[0])) &&
        t[1] == ':' && (t[2] == '\\' || t[2] == '/'))
        return true;
    if (startsWith(t, "\\\\")) return true;
    const std::size_t colon = t.find(':');
    const std::size_t slash = t.find_first_of("/\\");
    const bool hasScheme = colon != std::string_view::npos &&
                           (slash == std::string_view::npos || colon < slash);
    if (!hasScheme) return true;  // plain relative/absolute local path
    const std::string scheme = lower(t.substr(0, colon));
    for (char c : scheme) {
        const bool ok = std::isalnum(static_cast<unsigned char>(c)) ||
                        c == '+' || c == '-' || c == '.';
        if (!ok) return true;  // not a scheme: local filename with colon
    }
    if (scheme.empty() || !std::isalpha(static_cast<unsigned char>(scheme[0])))
        return false;
    if (scheme == "http" || scheme == "https")
        return validHostUrl(t, scheme == "https");
    if (scheme == "rtsp" || scheme == "rtmp" || scheme == "udp")
        return startsWith(lower(t), scheme + "://") && t.size() > scheme.size() + 3;
    if (scheme == "archive") return startsWith(lower(t), "archive://");
    return false;  // lavfi/fd/memory/avdevice/file/smb/data/... rejected
}

bool isHttpsUrl(std::string_view url) { return validHostUrl(trim(url), true); }

bool validProxyUrl(std::string_view url) {
    url = trim(url);
    if (url.empty()) return true;
    if (url.size() > 2048 || hasControlChars(url)) return false;
    for (char c : url)
        if (c == ' ') return false;
    const std::string u = lower(url);
    std::size_t off = 0;
    if (startsWith(u, "http://")) off = 7;
    else if (startsWith(u, "https://")) off = 8;
    else if (startsWith(u, "socks5://")) off = 9;
    else return false;
    std::string_view rest = url.substr(off);
    if (rest.empty() || rest.find_first_of("/?#") != std::string_view::npos)
        return false;  // proxy = [user:pass@]host[:port] only
    if (const std::size_t at = rest.rfind('@'); at != std::string_view::npos)
        rest = rest.substr(at + 1);
    if (rest.empty()) return false;
    if (const std::size_t colon = rest.rfind(':');
        colon != std::string_view::npos) {
        const std::string_view port = rest.substr(colon + 1);
        if (port.empty() || port.size() > 5) return false;
        long p = 0;
        for (char c : port) {
            if (c < '0' || c > '9') return false;
            p = p * 10 + (c - '0');
        }
        if (p < 1 || p > 65535) return false;
        rest = rest.substr(0, colon);
    }
    if (rest.empty()) return false;
    for (char c : rest) {
        const bool ok = std::isalnum(static_cast<unsigned char>(c)) ||
                        c == '.' || c == '-' || c == '_' || c == '[' ||
                        c == ']' || c == ':';
        if (!ok) return false;
    }
    return true;
}

std::string percentDecode(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (std::size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '%' && i + 2 < s.size()) {
            const int hi = hexVal(s[i + 1]), lo = hexVal(s[i + 2]);
            if (hi >= 0 && lo >= 0) {
                out += char(hi * 16 + lo);
                i += 2;
                continue;
            }
        }
        out += s[i];
    }
    return out;
}

std::string unwrapLightPlayProtocol(std::string_view arg) {
    const std::string a = lower(arg.substr(0, std::min<std::size_t>(arg.size(), 12)));
    if (a != "lightplay://") return {};
    std::string target = percentDecode(trim(arg.substr(12)));
    // No nesting, no option injection, allow-listed targets only.
    if (startsWith(lower(target), "lightplay:") ||
        !isSafeMediaTarget(target))
        return {};
    return target;
}

std::string archiveEntryUrl(std::string_view archiveAbsPath,
                            std::string_view entry) {
    if (archiveAbsPath.empty() || entry.empty() || entry.size() > 4096 ||
        hasControlChars(entry) || hasControlChars(archiveAbsPath))
        return {};
    if (entry.front() == '/' || entry.front() == '\\') return {};
    // Reject .. components (zip-slip style entry names).
    std::size_t pos = 0;
    while (pos <= entry.size()) {
        const std::size_t sep = entry.find_first_of("/\\", pos);
        const std::string_view part = entry.substr(
            pos, sep == std::string_view::npos ? std::string_view::npos
                                               : sep - pos);
        if (part == "..") return {};
        if (sep == std::string_view::npos) break;
        pos = sep + 1;
    }
    auto escape = [](std::string_view s) {
        std::string o;
        for (char c : s) {
            if (c == '%') o += "%25";
            else if (c == '|') o += "%7C";
            else if (c == '~') o += "%7E";
            else o += c;
        }
        return o;
    };
    return "archive://" + escape(archiveAbsPath) + "|" + escape(entry);
}

std::vector<std::string> parsePlaylist(std::string_view text,
                                       std::size_t maxEntries) {
    std::vector<std::string> out;
    if (text.size() > 16u << 20) text = text.substr(0, 16u << 20);
    std::size_t pos = 0;
    while (pos <= text.size() && out.size() < maxEntries) {
        const std::size_t nl = text.find('\n', pos);
        std::string_view line = trim(text.substr(
            pos, nl == std::string_view::npos ? std::string_view::npos
                                              : nl - pos));
        pos = nl == std::string_view::npos ? text.size() + 1 : nl + 1;
        if (line.empty() || line.front() == '#' ||
            (line.front() == '[' && line.back() == ']'))
            continue;  // #EXT* / [playlist] headers ignored
        if (line.size() > 8192) continue;
        const std::string ll = lower(line.substr(0, std::min<std::size_t>(line.size(), 16)));
        if (startsWith(ll, "file") && line.find('=') != std::string_view::npos) {
            // PLS FileN=<entry>; reject other PLS keys (Title/Length).
            const std::size_t eq = line.find('=');
            bool digits = eq > 4;
            for (std::size_t i = 4; i < eq; ++i)
                digits = digits && line[i] >= '0' && line[i] <= '9';
            if (!digits) continue;
            line = trim(line.substr(eq + 1));
        } else if (line.find('=') != std::string_view::npos &&
                   (startsWith(ll, "title") || startsWith(ll, "length") ||
                    startsWith(ll, "numberofentries") ||
                    startsWith(ll, "version") || startsWith(ll, "[playlist]"))) {
            continue;
        }
        if (!line.empty() && isSafeMediaTarget(line))
            out.emplace_back(line);
    }
    return out;
}

std::string sanitizeSubtitleText(std::string_view text, std::size_t maxChars) {
    std::string out;
    out.reserve(std::min(text.size(), maxChars));
    for (std::size_t i = 0; i < text.size() && out.size() < maxChars;) {
        const char c = text[i];
        if (c == '<') {  // HTML/script tag
            const std::size_t end = text.find('>', i);
            if (end == std::string_view::npos) break;
            i = end + 1;
            continue;
        }
        if (c == '{' && i + 1 < text.size() && text[i + 1] == '\\') {
            const std::size_t end = text.find('}', i);  // ASS override
            if (end == std::string_view::npos) break;
            i = end + 1;
            continue;
        }
        if (c == '\x1b' && i + 1 < text.size() && text[i + 1] == '[') {
            i += 2;  // ANSI CSI sequence: skip to final byte
            while (i < text.size() &&
                   !(text[i] >= '@' && text[i] <= '~'))
                ++i;
            if (i < text.size()) ++i;
            continue;
        }
        if (c == '{' || c == '}') {  // lone ASS braces never survive
            ++i;
            continue;
        }
        if (c == '\t') {
            out += ' ';
            ++i;
            continue;
        }
        if ((static_cast<unsigned char>(c) < 0x20 && c != '\n') ||
            static_cast<unsigned char>(c) == 0x7F) {
            ++i;
            continue;
        }
        out += c;
        ++i;
    }
    // Trim trailing partial UTF-8 only if the cap actually cut input.
    if (out.size() >= maxChars) {
        while (!out.empty() &&
               (static_cast<unsigned char>(out.back()) & 0xC0) == 0x80)
            out.pop_back();
        if (!out.empty() && static_cast<unsigned char>(out.back()) >= 0xC0)
            out.pop_back();
    }
    return std::string(trim(out));
}

bool validApiKey(std::string_view key) noexcept {
    if (key.empty() || key.size() > 512) return false;
    for (unsigned char c : key)
        if (c <= 0x20 || c == 0x7F) return false;
    return true;
}

std::string redactSecrets(std::string_view text,
                          const std::vector<std::string_view>& secrets) {
    std::string out(text);
    for (const std::string_view secret : secrets) {
        if (secret.size() < 4) continue;
        std::size_t pos = 0;
        while ((pos = out.find(secret, pos)) != std::string::npos) {
            out.replace(pos, secret.size(), "***");
            pos += 3;
        }
    }
    return out;
}

bool constantTimeEqual(std::string_view a, std::string_view b) noexcept {
    if (a.size() != b.size()) return false;
    unsigned diff = 0;
    for (std::size_t i = 0; i < a.size(); ++i)
        diff |= static_cast<unsigned char>(a[i]) ^
                static_cast<unsigned char>(b[i]);
    return diff == 0;
}

bool samePathLexical(std::string_view a, std::string_view b) {
    auto norm = [](std::string_view p) {
        std::string s = lower(trim(p));
        std::replace(s.begin(), s.end(), '\\', '/');
        std::vector<std::string> parts;
        std::size_t pos = 0;
        bool absolute = startsWith(s, "/");
        while (pos <= s.size()) {
            const std::size_t sep = s.find('/', pos);
            const std::string part = s.substr(
                pos, sep == std::string::npos ? std::string::npos : sep - pos);
            if (part == "..") {
                if (!parts.empty() && parts.back() != "..") parts.pop_back();
                else if (!absolute) parts.push_back(part);
            } else if (!part.empty() && part != ".") {
                parts.push_back(part);
            }
            if (sep == std::string::npos) break;
            pos = sep + 1;
        }
        std::string o = absolute ? "/" : "";
        for (std::size_t i = 0; i < parts.size(); ++i) {
            if (i) o += '/';
            o += parts[i];
        }
        return o;
    };
    return norm(a) == norm(b);
}

bool validCacheCounts(double duration, double hopMs, std::uint64_t events,
                      std::uint64_t gain, std::uint64_t peaks) noexcept {
    if (!std::isfinite(duration) || duration <= 0.0 ||
        duration > 7.0 * 86400.0 || !std::isfinite(hopMs) || hopMs < 1.0 ||
        hopMs > 1000.0)
        return false;
    const double maxGain = duration * 1000.0 / hopMs + 1024.0;
    const double maxPeaks = duration * 50.0 + 1024.0;  // 50/s waveform
    return events <= 200000 && gain <= 2000000 && peaks <= 2000000 &&
           static_cast<double>(gain) <= maxGain &&
           static_cast<double>(peaks) <= maxPeaks &&
           static_cast<double>(events) <= duration * 10.0 + 1024.0;
}

std::string safeNumber(double value, double lo, double hi, int decimals) {
    if (std::isnan(value)) value = 0.0;
    if (value == std::numeric_limits<double>::infinity()) value = hi;
    if (value == -std::numeric_limits<double>::infinity()) value = lo;
    if (!std::isfinite(lo) || !std::isfinite(hi) || lo > hi) { lo = -1.0; hi = 1.0; }
    value = std::clamp(value, lo, hi);
    decimals = std::clamp(decimals, 0, 6);
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.*f", decimals, value);
    return buf;
}
}  // namespace lightplay::security
