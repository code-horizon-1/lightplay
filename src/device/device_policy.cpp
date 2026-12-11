#include "lightplay/device/device_policy.hpp"
#include <algorithm>
#include <cmath>
namespace lightplay::device {
Decision DevicePolicy::onEvent(Event e, std::int64_t nowMs) noexcept {
    switch (e) {
    case Event::AudioLost:
    case Event::AudioChanged:
        pausedByDevice_ = true;
        // Circuit breaker: max ~1 reopen/sec, 5 per 30 s, then stay
        // paused (loose USB / Bluetooth flapping must not spin CPU).
        if (nowMs - windowStartMs_ > 30000) { windowStartMs_ = nowMs; attempts_ = 0; }
        if (attempts_ >= 5) return {Action::StayPaused, 0};
        if (nowMs - lastAttemptMs_ < 1000)
            return {Action::PauseMute, std::uint32_t(1000 - (nowMs - lastAttemptMs_))};
        lastAttemptMs_ = nowMs;
        ++attempts_;
        return {Action::PauseMute, std::uint32_t(250u << std::min<std::size_t>(attempts_ - 1, 3))};
    case Event::AudioStable:
        // Stable endpoint alone never auto-resumes at full gain.
        return pausedByDevice_ ? Decision{Action::StayPaused, 0} : Decision{};
    case Event::UserResume:
        if (suspended_) return {Action::StayPaused, 0};
        pausedByDevice_ = false;
        attempts_ = 0;
        return {Action::RampResume, 300};
    case Event::Suspend:
        suspended_ = true; pausedByDevice_ = true;
        return {Action::PauseMute, 0};
    case Event::Resume:
        suspended_ = false;  // stay paused: never blast audio on wake
        return {Action::StayPaused, 0};
    case Event::ScreenLost:
        return {Action::ClampWindow, 0};
    case Event::Tick:
        return {};
    }
    return {};
}
Rect clampToScreen(Rect win, Rect screen) noexcept {
    if (screen.w <= 0 || screen.h <= 0) return win;
    win.w = std::clamp(win.w, 1, screen.w);
    win.h = std::clamp(win.h, 1, screen.h);
    win.x = std::clamp(win.x, screen.x, screen.x + screen.w - win.w);
    win.y = std::clamp(win.y, screen.y, screen.y + screen.h - win.h);
    return win;
}
std::string endpointKey(const std::string& friendlyName) {
    std::string out;
    for (unsigned char c : friendlyName) {
        if (out.size() >= 64) break;
        if (c < 0x20 || c == 0x7F) continue;
        out += char(c);
    }
    return out.empty() ? std::string("default") : out;
}
double clampAudioDelayMs(double ms) noexcept {
    return std::isfinite(ms) ? std::clamp(ms, -2000.0, 2000.0) : 0.0;
}
}  // namespace lightplay::device
