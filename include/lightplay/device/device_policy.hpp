#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
namespace lightplay::device {
// Pure, testable policy for Windows device chaos (Bluetooth headset
// disconnect/switch, sleep/wake, display removal). The Qt/Win32 layer
// feeds events; this decides actions. Core rule (user's Bluetooth
// headset, 2026-12-11): on audio-device loss, pause+mute immediately
// and NEVER silently continue on loud speakers; resume only after a
// stable endpoint + gain ramp under the ceiling.
enum class Event { AudioLost, AudioChanged, AudioStable, Suspend, Resume,
                   ScreenLost, UserResume, Tick };
enum class Action { None, PauseMute, StayPaused, RampResume, ClampWindow };
struct Decision { Action action = Action::None; std::uint32_t retryDelayMs = 0; };
class DevicePolicy {
public:
    Decision onEvent(Event e, std::int64_t nowMs) noexcept;
    [[nodiscard]] bool pausedByDevice() const noexcept { return pausedByDevice_; }
    [[nodiscard]] std::size_t reopenAttempts() const noexcept { return attempts_; }
private:
    bool pausedByDevice_ = false;
    bool suspended_ = false;
    std::size_t attempts_ = 0;
    std::int64_t lastAttemptMs_ = -1000000;
    std::int64_t windowStartMs_ = 0;
};
// Clamp a window rect into a remaining screen rect (display unplug).
struct Rect { int x=0,y=0,w=0,h=0; };
[[nodiscard]] Rect clampToScreen(Rect win, Rect screen) noexcept;
// Per-endpoint audio-delay profile key: friendly name, sanitised,
// bounded (Bluetooth latency differs per headset).
[[nodiscard]] std::string endpointKey(const std::string& friendlyName);
[[nodiscard]] double clampAudioDelayMs(double ms) noexcept;
}  // namespace lightplay::device
