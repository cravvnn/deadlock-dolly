#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>

// Stage mode: a live, unpaused local map (Hideout or Midtown) with no replay.
// The session identity travels in the existing ControlHeader.demo_name /
// Status.demo_name text as "stage:<map>", so the bridge ABI, the mapping size
// and every header flag bit stay unchanged. An older DLL sees a name without a
// ".dem" suffix and refuses the camera (fault 12), which is the safe failure.
namespace dolly::stage {
inline constexpr char kPrefix[] = "stage:";
inline constexpr std::size_t kPrefixBytes = sizeof(kPrefix) - 1;
inline constexpr std::size_t kMaxMapBytes = 64;

// A strict sentinel: "stage:" then 1..64 characters of [a-z0-9_]. Anything
// else (paths, dots, upper case, spaces, a trailing ".dem") is not a stage.
inline bool is_name(const char* name) noexcept {
    if (!name || std::strncmp(name, kPrefix, kPrefixBytes) != 0)
        return false;
    const char* map = name + kPrefixBytes;
    std::size_t length = 0;
    for (; map[length]; ++length) {
        const char c = map[length];
        if (length >= kMaxMapBytes ||
            !((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_'))
            return false;
    }
    return length > 0;
}

// The map part of a valid sentinel, or nullptr.
inline const char* map_name(const char* name) noexcept {
    return is_name(name) ? name + kPrefixBytes : nullptr;
}

// A stage session is admitted only while the engine's demo player is readable
// and no replay plays: starting a replay (or loading one) ends the stage.
inline bool session_admitted(bool demo_ok, bool demo_playing) noexcept {
    return demo_ok && !demo_playing;
}

// The stage shot clock. Real time: the phase follows the QPC wall clock from
// the Play anchor. Fixed-step export: each admitted main view advances the
// phase by exactly speed / fps, so video, depth, the Players matte, camera
// export and the sandbox clips stay frame-locked to one counter.
struct Clock {
    double base = 0, anchor = 0;
    std::uint64_t steps = 0;
    bool fixed = false;

    void start(double phase, double now) noexcept {
        base = phase;
        anchor = now;
        steps = 0;
        fixed = false;
    }
    // `fps` is the active fixed-step export rate, 0 for real time. Switching
    // between the two rebases on the current phase so it never jumps.
    double advance(double current, double now, double speed, std::uint32_t fps) noexcept {
        if (fps) {
            if (!fixed) {
                base = current;
                steps = 0;
                fixed = true;
            } else {
                ++steps;
            }
            return base + double(steps) * speed / double(fps);
        }
        if (fixed) {
            base = current;
            anchor = now;
            fixed = false;
        }
        const double elapsed = now - anchor;
        return base + (elapsed > 0 ? elapsed : 0) * speed;
    }
};
} // namespace dolly::stage
