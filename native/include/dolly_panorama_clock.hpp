#pragma once
// Fixed-step Panorama UI clock synchronization.
//
// Source 2's panorama.dll and panoramauiclient.dll drive CSS animations, HUD
// flashes, cooldown pulses, and transitions from tier0.dll!Plat_FloatTime()
// (wall-clock seconds) rather than host_framerate. During fixed-step export
// (when rendering runs slower than real time or at high FPS / slow-motion),
// wall-clock time advances far faster than video time, causing HUD elements to
// flash rapidly in the output.
//
// Patching both modules' PE IAT entries for Plat_FloatTime lets Panorama step
// deterministically by 1 / host_framerate per rendered frame while fixed-step
// export is active, and seamlessly pass through monotonic wall-clock time
// otherwise, with zero hardcoded game RVAs.

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace dolly::panorama_clock {

struct ClockState {
    bool active = false;
    double virtual_time = 0.0;
    double monotonic_floor = 0.0;

    static double clamp_dt(double dt_seconds) noexcept {
        if (!std::isfinite(dt_seconds) || dt_seconds <= 0.0)
            return 1.0 / 60.0;
        return std::clamp(dt_seconds, 1.0e-5, 0.25);
    }

    static double compute_frame_dt(double host_framerate, std::uint32_t video_fps,
                                   std::uint32_t shutter_sub_steps = 1u) noexcept {
        if (std::isfinite(host_framerate) && host_framerate >= 1.0 && host_framerate <= 100000.0)
            return clamp_dt(1.0 / host_framerate);
        const std::uint32_t fps = video_fps ? video_fps : 60u;
        const std::uint32_t sub = shutter_sub_steps ? shutter_sub_steps : 1u;
        return clamp_dt(1.0 / (static_cast<double>(fps) * static_cast<double>(sub)));
    }

    double sample(double real_now) noexcept {
        if (active)
            return virtual_time;
        if (!std::isfinite(real_now))
            return monotonic_floor;
        if (real_now < monotonic_floor)
            return monotonic_floor;
        monotonic_floor = real_now;
        return real_now;
    }

    void step_fixed_frame(double real_now, double dt_seconds) noexcept {
        const double dt = clamp_dt(dt_seconds);
        const double safe_real = std::isfinite(real_now) ? real_now : monotonic_floor;
        if (!active) {
            active = true;
            virtual_time = std::max(safe_real, monotonic_floor) + dt;
            monotonic_floor = virtual_time;
            return;
        }
        virtual_time += dt;
        if (virtual_time > monotonic_floor)
            monotonic_floor = virtual_time;
    }

    void end_fixed_step(double real_now) noexcept {
        if (!active)
            return;
        if (virtual_time > monotonic_floor)
            monotonic_floor = virtual_time;
        if (std::isfinite(real_now) && real_now > monotonic_floor)
            monotonic_floor = real_now;
        active = false;
    }

    bool needs_floor(double real_now) const noexcept {
        return active || (std::isfinite(real_now) && real_now < monotonic_floor);
    }
};

struct Diagnostics {
    bool installed = false;
    bool active = false;
    std::uint32_t patched_modules = 0;
    std::uint64_t stepped_frames = 0;
    double last_dt = 0.0;
};

bool install() noexcept;
void uninstall() noexcept;
void set_fixed_step_hint(bool stage_fixed_step, double host_framerate,
                         std::uint32_t stage_fps) noexcept;
void on_present_frame(bool video_fixed_step, std::uint32_t video_step_fps) noexcept;
void reset_for_session_end() noexcept;
Diagnostics diagnostics() noexcept;

}  // namespace dolly::panorama_clock
