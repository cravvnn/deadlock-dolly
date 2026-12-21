#pragma once
#include <cmath>
#include <cstdint>
#include <initializer_list>

#include "dolly_video.hpp"

namespace dolly::shutter {

inline constexpr std::uint32_t kMaxEngineFps = 3840;
inline constexpr std::uint32_t kMaxMovieFps = 10000;
inline constexpr std::uint32_t kSamples[] = {1, 4, 8, 16, 32};
inline constexpr std::uint32_t kAngles[] = {90, 180, 360};
inline constexpr std::uint32_t kDefaultAngle = 180;

struct Plan {
    std::uint32_t samples = 1, sub_steps = 1, sharp = 0;
    constexpr bool active() const noexcept { return sub_steps > 1; }
};

constexpr bool valid_samples(std::uint32_t a) noexcept {
    return a == 1 || a == 4 || a == 8 || a == 16 || a == 32;
}
constexpr bool valid_angle(std::uint32_t deg) noexcept {
    return deg == 90 || deg == 180 || deg == 360;
}
constexpr Plan plan(std::uint32_t samples, std::uint32_t angle) noexcept {
    if (!valid_samples(samples) || !valid_angle(angle) || samples == 1)
        return {};
    const std::uint32_t sub_steps = angle == 360 ? samples : angle == 180 ? samples * 2 : samples * 4;
    return {samples, sub_steps, samples / 2};
}
inline double engine_fps(std::uint32_t fps, double speed, std::uint32_t sub_steps) noexcept {
    if (!(speed > 0) || !std::isfinite(speed))
        return HUGE_VAL;
    return double(fps) * double(sub_steps ? sub_steps : 1) / speed;
}
inline std::uint32_t limit_samples(std::uint32_t fps, double speed, std::uint32_t samples,
                                   std::uint32_t angle) noexcept {
    if (!valid_angle(angle))
        return 1;
    for (std::uint32_t a : {32u, 16u, 8u, 4u}) {
        if (a > samples)
            continue;
        const std::uint32_t sub = plan(a, angle).sub_steps;
        if (engine_fps(fps, speed, sub) <= double(kMaxEngineFps) + 1e-6 &&
            double(fps) * double(sub) <= double(kMaxMovieFps) + 1e-6)
            return a;
    }
    return 1;
}
constexpr bool accumulates(video::Plate p) noexcept {
    return p == video::Plate::Unspecified || p == video::Plate::Color || p == video::Plate::World;
}
constexpr bool needs_accumulator(const Plan& p, video::Plate plate) noexcept {
    return p.active() && accumulates(plate);
}

// Wire codes (DLYMED01 reserved bits 11..13 / 14..15, EditorConfig.flags 8..10 / 11..12).
constexpr std::uint32_t samples_code(std::uint32_t a) noexcept {
    return a == 4 ? 1u : a == 8 ? 2u : a == 16 ? 3u : a == 32 ? 4u : 0u;
}
constexpr std::uint32_t angle_code(std::uint32_t deg) noexcept {
    return deg == 90 ? 1u : deg == 360 ? 2u : 0u;
}
constexpr std::uint32_t samples_from_code(std::uint32_t code) noexcept {
    return code == 0 ? 1u : code <= 4 ? 2u << code : 0u;
}
constexpr std::uint32_t angle_from_code(std::uint32_t code) noexcept {
    return code == 0 ? 180u : code == 1 ? 90u : code == 2 ? 360u : 0u;
}

struct Step {
    bool open = false;
    bool blend = false;
    bool sharp = false;
    bool resolve = false;
    bool close = false;   // i == S - 1: submit the output frame
};
constexpr Step schedule(const Plan& p, std::uint32_t index) noexcept {
    Step step;
    if (!p.active() || index >= p.sub_steps)
        return step;
    step.open = index == 0;
    step.blend = index < p.samples;
    step.sharp = index == p.sharp;
    step.resolve = index + 1 == p.samples;
    step.close = index + 1 == p.sub_steps;
    return step;
}
constexpr bool keep_open_frame(std::uint32_t index, bool sharp_taken) noexcept {
    return index > 0 && sharp_taken;
}

}
