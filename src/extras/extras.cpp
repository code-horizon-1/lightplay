#include "lightplay/extras/extras.hpp"
#include <algorithm>
#include <cctype>
#include <cstdio>
namespace lightplay::extras {
const char* sharpenShaderSource() {
    // Adaptive unsharp mask at MAIN (after RGB conversion, before scale):
    // detail = center - cross-neighbour average, clamped so flat areas and
    // film grain are not amplified into halos. 5 taps, GPU only.
    return
"//!HOOK MAIN\n"
"//!BIND HOOKED\n"
"//!DESC LightPlay clean-room adaptive sharpen (optional)\n"
"vec4 hook() {\n"
"    vec4 c = HOOKED_texOff(0);\n"
"    vec3 avg = 0.25 * (HOOKED_texOff(vec2(1.0, 0.0)).rgb\n"
"                     + HOOKED_texOff(vec2(-1.0, 0.0)).rgb\n"
"                     + HOOKED_texOff(vec2(0.0, 1.0)).rgb\n"
"                     + HOOKED_texOff(vec2(0.0, -1.0)).rgb);\n"
"    vec3 detail = c.rgb - avg;\n"
"    float amount = 0.55 * smoothstep(0.01, 0.12, length(detail));\n"
"    c.rgb = clamp(c.rgb + amount * detail, 0.0, 1.0);\n"
"    return c;\n"
"}\n";
}
bool shaderSourceLooksValid(const std::string& s) {
    return s.find("//!HOOK MAIN") != std::string::npos &&
           s.find("//!BIND HOOKED") != std::string::npos &&
           s.find("vec4 hook()") != std::string::npos &&
           s.find("http") == std::string::npos && s.size() < 8192;
}
const char* thumbnailProviderClsid() { return "{436F3ACB-76A8-4C56-B937-60B274B4D8AA}"; }
const std::vector<std::string>& thumbnailExtensions() {
    static const std::vector<std::string> exts = {
        ".mp4",".mkv",".avi",".mov",".wmv",".flv",".webm",".m4v",
        ".mpg",".mpeg",".ts",".m2ts",".vob",".3gp",".ogv",".rmvb"};
    return exts;
}
bool isThumbnailExtension(const std::string& pathOrExt) {
    std::string ext = pathOrExt;
    if (ext.empty() || ext.back() == ' ' || ext.back() == '.') return false;
    const auto dot = ext.find_last_of('.');
    if (dot == std::string::npos) return false;
    const auto slash = ext.find_last_of("/\\");
    if (slash != std::string::npos && dot < slash) return false;  // dot in dir name
    // ".mp4" alone is an extension query (API accepts path OR extension).
    ext = ext.substr(dot);
    std::transform(ext.begin(), ext.end(), ext.begin(),
                   [](unsigned char c){ return char(std::tolower(c)); });
    const auto& all = thumbnailExtensions();
    return std::find(all.begin(), all.end(), ext) != all.end();
}
std::string crashDumpFileName(int y,int mo,int d,int h,int mi,int se,long pid) {
    char buf[64];
    std::snprintf(buf, sizeof(buf), "LightPlay-crash-%04d%02d%02d-%02d%02d%02d-%ld.dmp",
                  y, mo, d, h, mi, se, pid);
    return buf;
}
} // namespace lightplay::extras
