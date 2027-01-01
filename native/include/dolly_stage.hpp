#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>
#include "dolly_speed_curve.hpp"

// Stage mode: a live, unpaused local map (Hideout or Midtown) with no replay.
// The session identity travels in the existing ControlHeader.demo_name /
// Status.demo_name text as "stage:<map>", so the bridge ABI, the mapping size
// and every header flag bit stay unchanged. An older DLL sees a name without a
// ".dem" suffix and refuses the camera (fault 12), which is the safe failure.
namespace dolly::stage {
inline constexpr char kPrefix[] = "stage:";
inline constexpr std::size_t kPrefixBytes = sizeof(kPrefix) - 1;
inline constexpr std::size_t kMaxMapBytes = 64;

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

inline const char* map_name(const char* name) noexcept {
    return is_name(name) ? name + kPrefixBytes : nullptr;
}

inline bool session_admitted(bool demo_ok, bool demo_playing) noexcept {
    return demo_ok && !demo_playing;
}

inline bool hides_local_hero(bool stage_session, bool faulted, bool admitted, bool lease_active,
                             bool capture_active) noexcept {
    return stage_session && !faulted && admitted && (lease_active || capture_active);
}

inline const char* game_ui_label(bool stage) noexcept {
    return stage ? "Play hero" : "Heroes / game UI";
}

inline std::uint32_t step_fps(std::uint32_t recorder_fps, std::uint32_t editor_fps,
                              std::uint32_t shutter_sub_steps = 1) noexcept {
    if (recorder_fps)
        return recorder_fps;
    if (!editor_fps)
        return 0;
    const std::uint32_t mult = (shutter_sub_steps > 1 && shutter_sub_steps <= 128)
                                   ? shutter_sub_steps
                                   : 1u;
    return editor_fps * mult;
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
    double advance_mapped(double current, double now, const speed_curve::Map& map,
                          std::uint32_t fps) noexcept {
        if (fps) {
            if (!fixed) {
                base = current;
                steps = 0;
                fixed = true;
            } else {
                ++steps;
            }
            return map.shot_time(map.out_time(base) + double(steps) / double(fps));
        }
        if (fixed) {
            base = current;
            anchor = now;
            fixed = false;
        }
        const double elapsed = now - anchor;
        return map.shot_time(map.out_time(base) + (elapsed > 0 ? elapsed : 0));
    }
};

inline constexpr double kWeatherTickInterval = 1.0 / 64.0;

struct WeatherClock {
    double anchor = -1;
    double elapsed = 0;
    std::uint64_t session = 0;

    void reset() noexcept {
        anchor = -1;
        elapsed = 0;
        session = 0;
    }
    double wall(double now, std::uint64_t next_session, double speed = 1.0) noexcept {
        if (!(now == now) || now > 1e300 || now < -1e300)
            return 0;
        if (!(speed >= 0.05 && speed <= 4.0))
            speed = 1.0;
        if (next_session != 0 && next_session != session) {
            if (session != 0)
                anchor = -1;
            session = next_session;
        }
        if (anchor < 0 || now < anchor) {
            anchor = now;
            elapsed = 0;
        }
        elapsed += (now - anchor) * speed;
        anchor = now;
        return elapsed > 0 ? elapsed : 0;
    }
};

inline double weather_time(double shot_phase, double wall_time) noexcept {
    if (shot_phase == shot_phase && shot_phase >= 0 && shot_phase < 1e300)
        return shot_phase;
    return wall_time == wall_time && wall_time > 0 && wall_time < 1e300 ? wall_time : 0;
}

inline std::uint64_t session_key(const char* name) noexcept {
    if (!name || !*name)
        return 0;
    std::uint64_t hash = 1469598103934665603ull;
    for (const char* c = name; *c; ++c)
        hash = (hash ^ std::uint8_t(*c)) * 1099511628211ull;
    return hash ? hash : 1;
}
}
