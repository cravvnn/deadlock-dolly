#pragma once
// Sub-frame motion blur (B-18): the pure plan math shared with dolly/shutter.py.
// No Windows headers; the same cases run in native/tests/motion_blur_tests.cpp
// and tests/test_motion_blur.py.
//
//   angle 360: S = A     angle 180: S = 2A     angle 90: S = 4A     m = A / 2
//
// A = sub-frames blended (the user's "samples"), S = engine frames per output
// frame (sub_steps), m = the sharp sub-frame that carries depth, camera and phase.
// A fixed-step take with motion blur runs the engine at fps x S / speed and
// blends the first A of every S admitted Presents. A = 1 is off: S = 1, m = 0,
// and the recorder never enters the sub-frame path.
#include <cmath>
#include <cstdint>
#include <initializer_list>

#include "dolly_video.hpp"

namespace dolly::shutter {

// Highest engine rate (fps x S / speed) a motion-blur take may ask for.
// Provisional until in-game gate G1 confirms the engine holds the step.
inline constexpr std::uint32_t kMaxEngineFps = 3840;
// Movie WAV audio rejects frame rates above 10,000 fps (dolly_sound_capture_win.cpp).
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
// {1, 1, 0} for samples 1 or any invalid input.
constexpr Plan plan(std::uint32_t samples, std::uint32_t angle) noexcept {
    if (!valid_samples(samples) || !valid_angle(angle) || samples == 1)
        return {};
    const std::uint32_t sub_steps = angle == 360 ? samples : angle == 180 ? samples * 2 : samples * 4;
    return {samples, sub_steps, samples / 2};
}
// Engine frames per second the take asks the game for.
inline double engine_fps(std::uint32_t fps, double speed, std::uint32_t sub_steps) noexcept {
    if (!(speed > 0) || !std::isfinite(speed))
        return HUGE_VAL;
    return double(fps) * double(sub_steps ? sub_steps : 1) / speed;
}
// Largest preset <= samples whose engine rate fits kMaxEngineFps and whose
// movie rate fps x S fits kMaxMovieFps; 1 when none does.
// `speed` is the slowest speed of the take (a speed curve's minimum).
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
// Plates whose sub-frames are blended. Effects black / white and Depth stay
// sharp frames from the sharp sub-frame so the Effects alpha stays exact.
constexpr bool accumulates(video::Plate p) noexcept {
    return p == video::Plate::Unspecified || p == video::Plate::Color || p == video::Plate::World;
}
// Whether the recorder needs the DX11 accumulator for this take.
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
// 0 for a code outside 0..4.
constexpr std::uint32_t samples_from_code(std::uint32_t code) noexcept {
    return code == 0 ? 1u : code <= 4 ? 2u << code : 0u;
}
// 0 for a code outside 0..2.
constexpr std::uint32_t angle_from_code(std::uint32_t code) noexcept {
    return code == 0 ? 180u : code == 1 ? 90u : code == 2 ? 360u : 0u;
}

// What the recorder does on sub-frame `index` (0..S-1) of an output frame.
struct Step {
    bool open = false;    // i == 0: reset the frame, sample the audio start
    bool blend = false;   // i < A: add this sub-frame to the sum
    bool sharp = false;   // i == m: depth, camera, phase; sharp plates copy here
    bool resolve = false; // i == A - 1: resolve the sum into the staging slot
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
// End of the shot with an output frame left open at sub-frame `index`: keep it
// (resolving the samples it has) only once its sharp sub-frame was taken. The
// rule does not depend on the plate, so every take of a layered run has the
// same length.
constexpr bool keep_open_frame(std::uint32_t index, bool sharp_taken) noexcept {
    return index > 0 && sharp_taken;
}

} // namespace dolly::shutter
