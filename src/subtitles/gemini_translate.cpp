#include "lightplay/subtitles/gemini_translate.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include "lightplay/security/security.hpp"
namespace lightplay::subtitles {
namespace {
bool finitePos(double v) { return std::isfinite(v) && v > 0.0; }
std::string trim(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r' || s.front() == '\n')) s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n')) s.remove_suffix(1);
    return std::string(s);
}
// Minimal JSON string reader at pos (s[pos]=='"'); handles escapes and
// \uXXXX incl. surrogate pairs -> UTF-8. Returns false on malformed.
bool readJsonString(std::string_view s, std::size_t& pos, std::string& out) {
    if (pos >= s.size() || s[pos] != '"') return false;
    ++pos; out.clear();
    auto hex4 = [&](std::uint32_t& v) {
        if (pos + 4 > s.size()) return false;
        v = 0;
        for (int i = 0; i < 4; ++i) {
            char c = s[pos++]; v <<= 4;
            if (c >= '0' && c <= '9') v |= std::uint32_t(c - '0');
            else if (c >= 'a' && c <= 'f') v |= std::uint32_t(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') v |= std::uint32_t(c - 'A' + 10);
            else return false;
        }
        return true;
    };
    auto utf8 = [&](std::uint32_t cp) {
        if (cp < 0x80) out += char(cp);
        else if (cp < 0x800) { out += char(0xC0 | (cp >> 6)); out += char(0x80 | (cp & 0x3F)); }
        else if (cp < 0x10000) { out += char(0xE0 | (cp >> 12)); out += char(0x80 | ((cp >> 6) & 0x3F)); out += char(0x80 | (cp & 0x3F)); }
        else { out += char(0xF0 | (cp >> 18)); out += char(0x80 | ((cp >> 12) & 0x3F)); out += char(0x80 | ((cp >> 6) & 0x3F)); out += char(0x80 | (cp & 0x3F)); }
    };
    while (pos < s.size()) {
        char c = s[pos++];
        if (c == '"') return true;
        if (out.size() > 8192) return false;  // bounded string
        if (c != '\\') { out += c; continue; }
        if (pos >= s.size()) return false;
        char e = s[pos++];
        switch (e) {
            case '"': out += '"'; break;
            case '\\': out += '\\'; break;
            case '/': out += '/'; break;
            case 'b': out += '\b'; break;
            case 'f': out += '\f'; break;
            case 'n': out += '\n'; break;
            case 'r': out += '\r'; break;
            case 't': out += '\t'; break;
            case 'u': {
                std::uint32_t cp = 0;
                if (!hex4(cp)) return false;
                if (cp >= 0xD800 && cp <= 0xDBFF && pos + 1 < s.size() && s[pos] == '\\' && s[pos + 1] == 'u') {
                    pos += 2; std::uint32_t lo = 0;
                    if (!hex4(lo) || lo < 0xDC00 || lo > 0xDFFF) return false;
                    cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                }
                utf8(cp);
                break;
            }
            default: return false;
        }
    }
    return false;
}
bool readJsonNumber(std::string_view s, std::size_t& pos, double& out) {
    std::size_t start = pos;
    if (pos < s.size() && (s[pos] == '-' || s[pos] == '+')) ++pos;
    bool any = false;
    while (pos < s.size() && ((s[pos] >= '0' && s[pos] <= '9') || s[pos] == '.' || s[pos] == 'e' || s[pos] == 'E' || s[pos] == '-' || s[pos] == '+')) { ++pos; any = true; }
    if (!any) return false;
    try { out = std::stod(std::string(s.substr(start, pos - start))); } catch (...) { return false; }
    return std::isfinite(out);
}
std::uint16_t u16(const std::uint8_t* p) { return std::uint16_t(p[0] | (p[1] << 8)); }
std::uint32_t u32(const std::uint8_t* p) { return std::uint32_t(p[0]) | (std::uint32_t(p[1]) << 8) | (std::uint32_t(p[2]) << 16) | (std::uint32_t(p[3]) << 24); }
} // namespace

std::vector<ChunkPlan> planChunks(double duration, double chunk, double overlap) {
    std::vector<ChunkPlan> out;
    if (!finitePos(duration) || !finitePos(chunk)) return out;
    overlap = std::clamp(std::isfinite(overlap) ? overlap : 0.0, 0.0, chunk / 2.0);
    double start = 0.0;
    while (start < duration && out.size() < 10000) {
        double len = std::min(chunk, duration - start);
        out.push_back({start, len});
        if (start + len >= duration) break;
        start += len - overlap;
    }
    return out;
}
bool validGeminiModel(std::string_view m) {
    if (m.empty() || m.size() > 64) return false;
    for (char c : m) {
        bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '.' || c == '_';
        if (!ok) return false;
    }
    return m.rfind("gemini", 0) == 0;
}
std::string geminiEndpoint(std::string_view model) {
    if (!validGeminiModel(model)) return {};
    return "https://generativelanguage.googleapis.com/v1beta/models/" +
           std::string(model) + ":generateContent";
}
std::string base64Encode(const std::uint8_t* data, std::size_t bytes) {
    if (data == nullptr) return {};
    static constexpr char kT[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out; out.reserve((bytes + 2) / 3 * 4);
    for (std::size_t i = 0; i < bytes; i += 3) {
        std::uint32_t v = std::uint32_t(data[i]) << 16;
        if (i + 1 < bytes) v |= std::uint32_t(data[i + 1]) << 8;
        if (i + 2 < bytes) v |= data[i + 2];
        out += kT[(v >> 18) & 63]; out += kT[(v >> 12) & 63];
        out += (i + 1 < bytes) ? kT[(v >> 6) & 63] : '=';
        out += (i + 2 < bytes) ? kT[v & 63] : '=';
    }
    return out;
}
std::string jsonEscape(std::string_view v) {
    std::string out; out.reserve(v.size() + 8);
    for (unsigned char c : v) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20 || c == 0x7F) { char b[8]; std::snprintf(b, sizeof b, "\\u%04x", static_cast<unsigned int>(c)); out += b; }
                else out += char(c);
        }
    }
    return out;
}
StyleProfile styleProfileFromExamples(std::string_view text) {
    if (text.size() > 256u << 10) text = text.substr(0, 256u << 10);
    StyleProfile p;
    std::vector<std::string> lines;
    std::size_t pos = 0;
    while (pos <= text.size() && lines.size() < 40) {
        std::size_t nl = text.find('\n', pos);
        std::string line = trim(text.substr(pos, nl == std::string_view::npos ? std::string_view::npos : nl - pos));
        // Skip SRT indices/timestamps; keep actual subtitle text lines.
        bool digits = !line.empty() && std::all_of(line.begin(), line.end(), [](char c){ return c >= '0' && c <= '9'; });
        if (!line.empty() && !digits && line.find("-->") == std::string::npos && line.size() <= 200)
            lines.push_back(line);
        if (nl == std::string_view::npos) break;
        pos = nl + 1;
    }
    if (lines.empty()) return p;
    std::size_t total = 0;
    p.promptBlock = "Match this Arabic subtitle style exactly (wording register, punctuation, line length, names spelling). Examples:\n";
    for (const auto& l : lines) { total += l.size(); p.promptBlock += "- " + l + "\n"; }
    p.examples = lines.size();
    p.averageChars = double(total) / double(lines.size());
    return p;
}
std::string buildGeminiPrompt(double chunkLength, const StyleProfile& style) {
    char head[1024];
    std::snprintf(head, sizeof head,
        "Transcribe the speech in this %.0f-second audio clip and translate it to Arabic subtitles (text only). "
        "Return ONLY a JSON array, no prose, of objects {\"start\":seconds,\"end\":seconds,\"source\":\"original speech\",\"arabic\":\"Arabic translation\"}. "
        "Times are relative to the clip start, precise to 0.1s, in order, non-overlapping. One cue per sentence/phrase, "
        "max 42 Arabic characters per line, max 2 lines per cue. Translate meaning faithfully, keep names consistent, "
        "do not invent speech during silence/music, skip non-speech sounds. ", chunkLength);
    std::string out = head;
    out += style.promptBlock;
    return out;
}
std::string buildGeminiRequestJson(std::string_view prompt, const std::uint8_t* wav, std::size_t wavBytes) {
    if (wav == nullptr || wavBytes == 0) return {};
    return "{\"contents\":[{\"parts\":[{\"text\":\"" + jsonEscape(prompt) +
           "\"},{\"inlineData\":{\"mimeType\":\"audio/wav\",\"data\":\"" +
           base64Encode(wav, wavBytes) +
           "\"}}]}],\"generationConfig\":{\"temperature\":0.2,\"responseMimeType\":\"application/json\"}}";
}
std::vector<SubtitleCue> parseCuesJson(std::string_view text) {
    if (text.size() > 4u << 20) return {};  // hostile/huge response cap
    std::vector<SubtitleCue> out;
    std::size_t pos = 0;
    while (pos < text.size() && out.size() < 2000) {
        std::size_t brace = text.find('{', pos);
        if (brace == std::string_view::npos) break;
        pos = brace + 1;
        SubtitleCue cue; bool haveStart = false, haveEnd = false, haveArabic = false;
        // Scan this object's key/value pairs until matching '}' (flat).
        while (pos < text.size() && text[pos] != '}') {
            std::size_t q = text.find('"', pos);
            std::size_t close = text.find('}', pos);
            if (q == std::string_view::npos || (close != std::string_view::npos && close < q)) { pos = close == std::string_view::npos ? text.size() : close; break; }
            pos = q; std::string key;
            if (!readJsonString(text, pos, key)) return out;
            std::size_t colon = text.find(':', pos);
            if (colon == std::string_view::npos) return out;
            pos = colon + 1;
            while (pos < text.size() && (text[pos] == ' ' || text[pos] == '\t' || text[pos] == '\n' || text[pos] == '\r')) ++pos;
            if (pos < text.size() && text[pos] == '"') {
                std::string val;
                if (!readJsonString(text, pos, val)) return out;
                if (key == "arabic" || key == "text" || key == "translation") { cue.arabic = security::sanitizeSubtitleText(trim(val), 500); haveArabic = !cue.arabic.empty(); }
                else if (key == "source" || key == "original") cue.source = trim(val);
            } else {
                double num = 0.0;
                if (!readJsonNumber(text, pos, num)) {
                    // Skip unknown literal (true/false/null) to next , or }
                    while (pos < text.size() && text[pos] != ',' && text[pos] != '}') ++pos;
                } else if (key == "start" || key == "startSeconds") { cue.startSeconds = num; haveStart = true; }
                else if (key == "end" || key == "endSeconds") { cue.endSeconds = num; haveEnd = true; }
            }
        }
        if (pos < text.size() && text[pos] == '}') ++pos;
        if (haveStart && haveArabic) {
            if (!haveEnd || cue.endSeconds <= cue.startSeconds) cue.endSeconds = cue.startSeconds + 2.0;
            out.push_back(std::move(cue));
        }
    }
    return out;
}
std::vector<SubtitleCue> repairCues(std::vector<SubtitleCue> cues, double offset,
                                    double mediaDuration, double keepFrom) {
    std::vector<SubtitleCue> clean;
    for (auto& c : cues) {
        c.arabic = trim(c.arabic);
        if (c.arabic.empty() || !std::isfinite(c.startSeconds) || !std::isfinite(c.endSeconds)) continue;
        c.startSeconds += offset; c.endSeconds += offset;
        if (c.startSeconds < keepFrom - 0.001) continue;  // overlap repeat
        c.startSeconds = std::max(0.0, c.startSeconds);
        if (finitePos(mediaDuration)) {
            if (c.startSeconds >= mediaDuration) continue;
            c.endSeconds = std::min(c.endSeconds, mediaDuration);
        }
        if (c.endSeconds <= c.startSeconds) c.endSeconds = c.startSeconds + 0.8;
        c.endSeconds = std::min(c.endSeconds, c.startSeconds + 7.0);
        if (c.endSeconds - c.startSeconds < 0.8) c.endSeconds = c.startSeconds + 0.8;
        clean.push_back(std::move(c));
    }
    std::sort(clean.begin(), clean.end(), [](const SubtitleCue& a, const SubtitleCue& b){ return a.startSeconds < b.startSeconds; });
    std::vector<SubtitleCue> out;
    for (auto& c : clean) {
        if (!out.empty()) {
            auto& prev = out.back();
            if (c.arabic == prev.arabic && std::abs(c.startSeconds - prev.startSeconds) < 1.0) continue;
            if (c.startSeconds < prev.endSeconds + 0.08) {
                prev.endSeconds = std::max(prev.startSeconds + 0.4, c.startSeconds - 0.08);
                if (c.startSeconds < prev.endSeconds + 0.08) c.startSeconds = prev.endSeconds + 0.08;
                if (c.endSeconds <= c.startSeconds) c.endSeconds = c.startSeconds + 0.8;
            }
        }
        out.push_back(std::move(c));
    }
    return out;
}
namespace {
std::string srtTime(double s) {
    s = std::max(0.0, s);
    long long ms = std::llround(s * 1000.0);
    char b[32];
    std::snprintf(b, sizeof b, "%02lld:%02lld:%02lld,%03lld",
                  ms / 3600000, (ms / 60000) % 60, (ms / 1000) % 60, ms % 1000);
    return b;
}
std::string wrapArabic(const std::string& text) {
    // Wrap on spaces at ~42 bytes*? Arabic UTF-8 is 2 bytes/char, so a
    // 84-byte budget approximates 42 characters without decoding.
    if (text.size() <= 84) return text;
    std::size_t split = text.rfind(' ', 84);
    if (split == std::string::npos || split < 20) return text;
    return text.substr(0, split) + "\n" + text.substr(split + 1);
}
} // namespace
std::string renderSrt(const std::vector<SubtitleCue>& cues) {
    std::string out;
    const std::size_t n = std::min<std::size_t>(cues.size(), 10000);
    for (std::size_t i = 0; i < n; ++i) {
        out += std::to_string(i + 1) + "\n" + srtTime(cues[i].startSeconds) +
               " --> " + srtTime(cues[i].endSeconds) + "\n" +
               wrapArabic(security::sanitizeSubtitleText(cues[i].arabic)) + "\n\n";
    }
    return out;
}
std::vector<std::uint8_t> wavToMono16k(const std::uint8_t* wav, std::size_t bytes) {
    if (wav == nullptr || bytes < 44 || std::memcmp(wav, "RIFF", 4) != 0 ||
        std::memcmp(wav + 8, "WAVE", 4) != 0) return {};
    std::uint16_t format = 0, channels = 0, bits = 0;
    std::uint32_t rate = 0;
    const std::uint8_t* data = nullptr; std::size_t dataBytes = 0;
    for (std::size_t pos = 12; pos + 8 <= bytes;) {
        std::uint32_t size = u32(wav + pos + 4);
        const std::uint8_t* body = wav + pos + 8;
        if (pos + 8 + size > bytes) size = std::uint32_t(bytes - pos - 8);
        if (std::memcmp(wav + pos, "fmt ", 4) == 0 && size >= 16) {
            format = u16(body); channels = u16(body + 2); rate = u32(body + 4); bits = u16(body + 14);
            if (format == 0xFFFE && size >= 40) format = u16(body + 24);  // extensible subformat
        } else if (std::memcmp(wav + pos, "data", 4) == 0) {
            data = body; dataBytes = size;
        }
        pos += 8 + size + (size & 1);
    }
    if (data == nullptr || channels == 0 || channels > 8 || rate < 4000 || rate > 192000) return {};
    const std::size_t bytesPerSample = bits / 8;
    if (bytesPerSample == 0 || (format != 1 && format != 3) ||
        (format == 1 && bits != 8 && bits != 16 && bits != 24 && bits != 32) ||
        (format == 3 && bits != 32)) return {};
    const std::size_t frames = dataBytes / (bytesPerSample * channels);
    if (frames == 0) return {};
    auto sample = [&](std::size_t frame, std::uint16_t ch) -> double {
        const std::uint8_t* p = data + (frame * channels + ch) * bytesPerSample;
        if (format == 3 && bits == 32) { float f; std::memcpy(&f, p, 4); return std::isfinite(f) ? std::clamp(double(f), -1.0, 1.0) : 0.0; }
        if (bits == 16) return double(std::int16_t(u16(p))) / 32768.0;
        if (bits == 24) { std::int32_t v = p[0] | (p[1] << 8) | (p[2] << 16); if (v & 0x800000) v -= 0x1000000; return v / 8388608.0; }
        if (bits == 32) return double(std::int32_t(u32(p))) / 2147483648.0;
        if (bits == 8) return (double(p[0]) - 128.0) / 128.0;
        return 0.0;
    };
    const std::size_t outFrames = std::size_t(double(frames) * 16000.0 / double(rate));
    if (outFrames == 0 || outFrames > 16000u * 3600u) return {};  // <=1 h per call
    std::vector<std::uint8_t> out(44 + outFrames * 2);
    auto put32 = [&](std::size_t at, std::uint32_t v){ for (int i = 0; i < 4; ++i) out[at + i] = std::uint8_t(v >> (8 * i)); };
    auto put16 = [&](std::size_t at, std::uint16_t v){ out[at] = std::uint8_t(v); out[at + 1] = std::uint8_t(v >> 8); };
    std::memcpy(out.data(), "RIFF", 4); put32(4, std::uint32_t(36 + outFrames * 2));
    std::memcpy(out.data() + 8, "WAVEfmt ", 8); put32(16, 16); put16(20, 1); put16(22, 1);
    put32(24, 16000); put32(28, 32000); put16(32, 2); put16(34, 16);
    std::memcpy(out.data() + 36, "data", 4); put32(40, std::uint32_t(outFrames * 2));
    for (std::size_t i = 0; i < outFrames; ++i) {
        double srcPos = double(i) * double(rate) / 16000.0;
        std::size_t f0 = std::min(frames - 1, std::size_t(srcPos));
        std::size_t f1 = std::min(frames - 1, f0 + 1);
        double frac = srcPos - double(f0);
        double mono0 = 0.0, mono1 = 0.0;
        for (std::uint16_t ch = 0; ch < channels; ++ch) { mono0 += sample(f0, ch); mono1 += sample(f1, ch); }
        double v = (mono0 * (1.0 - frac) + mono1 * frac) / double(channels);
        auto s = std::int16_t(std::clamp(v, -1.0, 1.0) * 32767.0);
        out[44 + i * 2] = std::uint8_t(std::uint16_t(s));
        out[45 + i * 2] = std::uint8_t(std::uint16_t(s) >> 8);
    }
    return out;
}
double estimatedUploadMegabytes(double durationSeconds) {
    if (!finitePos(durationSeconds)) return 0.0;
    // 16 kHz mono PCM16 = 32 KB/s; base64 x4/3. Overlap adds ~2%.
    return durationSeconds * 32000.0 * 4.0 / 3.0 * 1.02 / 1e6;
}
} // namespace lightplay::subtitles
