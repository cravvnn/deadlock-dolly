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

// Whether the local hero stays hidden from this stage frame. A stage session
// that is admitted and not faulted hides it while its camera lease holds the
// view, and also while a recording or capture pass is armed, so the frames
// between a take's preparation and its first armed camera never show the
// hero. Without either (Stop, release, Play hero with no take) it reappears.
inline bool hides_local_hero(bool stage_session, bool faulted, bool admitted, bool lease_active,
                             bool capture_active) noexcept {
    return stage_session && !faulted && admitted && (lease_active || capture_active);
}

// The in-game label of the Game UI action: a Stage session hands control to
// the playable hero, a Replay session to the game's replay UI.
inline const char* game_ui_label(bool stage) noexcept {
    return stage ? "Play hero" : "Heroes / game UI";
}

// The fixed-step rate the stage clock follows: the native recorder's while it
// records, else the Stage export rate Dolly published (a standalone Players
// pass), else 0 for real time.
inline std::uint32_t step_fps(std::uint32_t recorder_fps, std::uint32_t editor_fps) noexcept {
    return recorder_fps ? recorder_fps : editor_fps;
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
    // The same clock through a speed curve (gain baked into `map`): output
    // seconds advance at the wall / fixed-step rate and the phase is the shot
    // time they map to, in closed form from the rebased `base` (no drift).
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

// The Stage weather clock. A live map has no replay clock (its demo time stays
// 0), so weather, lens rain and particles follow this session wall clock while
// editing or walking the hero, and the shot phase while a shot plays or
// exports, so fixed-step frames step them deterministically.
inline constexpr double kWeatherTickInterval = 1.0 / 64.0;

// Seconds since the Stage session began (QPC seconds in, finite, monotonic,
// never negative), scaled by the Stage timescale `speed` (0.05..4; anything
// else counts as 1). Each frame adds its own QPC step times the speed it was
// rendered at, so a timescale change never jumps the weather. `session` names
// the Stage (a hash of "stage:<map>"); 0 keeps the current one (the frames
// before the first camera command). A new session, or time running backwards,
// starts again from 0.
struct WeatherClock {
    double anchor = -1;    // the last QPC sample
    double elapsed = 0;    // scaled seconds since the session began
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

// The weather time of a Stage frame: the shot phase while a shot plays (or
// exports), else the session wall clock.
inline double weather_time(double shot_phase, double wall_time) noexcept {
    if (shot_phase == shot_phase && shot_phase >= 0 && shot_phase < 1e300)
        return shot_phase;
    return wall_time == wall_time && wall_time > 0 && wall_time < 1e300 ? wall_time : 0;
}

// FNV-1a of a Stage name (0 for none).
inline std::uint64_t session_key(const char* name) noexcept {
    if (!name || !*name)
        return 0;
    std::uint64_t hash = 1469598103934665603ull;
    for (const char* c = name; *c; ++c)
        hash = (hash ^ std::uint8_t(*c)) * 1099511628211ull;
    return hash ? hash : 1;
}
} // namespace dolly::stage
