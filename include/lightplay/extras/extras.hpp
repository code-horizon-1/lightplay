#pragma once
#include <string>
#include <vector>
namespace lightplay::extras {
// Clean-room mpv .hook sharpen/upscale shader (no FSR/Anime4K code or
// weights). Optional, OFF by default: zero GPU/CPU cost when disabled.
[[nodiscard]] const char* sharpenShaderSource();
[[nodiscard]] bool shaderSourceLooksValid(const std::string& source);
// Explorer thumbnail provider identity + extensions (Windows COM DLL).
[[nodiscard]] const char* thumbnailProviderClsid();
[[nodiscard]] const std::vector<std::string>& thumbnailExtensions();
[[nodiscard]] bool isThumbnailExtension(const std::string& pathOrExt);
// Local-only crash dump file name; never uploaded by the app.
[[nodiscard]] std::string crashDumpFileName(int year,int month,int day,int hour,int minute,int second,long pid);
} // namespace lightplay::extras
