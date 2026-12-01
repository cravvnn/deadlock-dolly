#pragma once
#include <algorithm>
#include <cmath>
#include "dolly_path.hpp"
namespace dolly {
// Engine uses Z up; yaw0 looks +X, positive pitch looks down. Integrate from
// real rendered-frame time, independently of replay ticks or demo_timescale.
struct FlightInput {
    double forward = 0, right = 0, up = 0, pitch = 0, yaw = 0, roll = 0, mouse_x = 0, mouse_y = 0;
};
// A pitch the flight controls accept: signed, and short of straight up/down.
inline double flight_pitch(double pitch) noexcept {
    return std::clamp(std::remainder(pitch, 360.0), -89.9, 89.9);
}
inline void integrate_flight(CameraPose& p, const FlightInput& in, double dt, double speed,
                             double sensitivity, bool invert_y = false) noexcept {
    if (!std::isfinite(dt) || dt < 0 || dt > .1)
        return; // discard suspension/Alt-Tab backlog
    dt = std::min(dt, .05);
    constexpr double rad = 3.14159265358979323846 / 180;
    p[3] = std::clamp(flight_pitch(p[3]) + in.pitch * 75 * dt +
                          in.mouse_y * sensitivity * (invert_y ? -1 : 1),
                      -89.9, 89.9);
    p[4] = std::remainder(p[4] + in.yaw * 75 * dt - in.mouse_x * sensitivity, 360.0);
    p[5] = std::remainder(p[5] + in.roll * 60 * dt, 360.0);
    double pitch = p[3] * rad, yaw = p[4] * rad;
    double x = std::cos(pitch) * std::cos(yaw) * in.forward + std::sin(yaw) * in.right;
    double y = std::cos(pitch) * std::sin(yaw) * in.forward - std::cos(yaw) * in.right;
    double z = -std::sin(pitch) * in.forward + in.up;
    double norm = std::sqrt(x * x + y * y + z * z);
    if (norm > 1) {
        x /= norm;
        y /= norm;
        z /= norm;
    }
    p[0] += x * speed * dt;
    p[1] += y * speed * dt;
    p[2] += z * speed * dt;
}
// F8 viewport orbit: the middle mouse turns the paused manual camera around a
// pivot (the selected character's torso, a selected prop or light, or a point
// ahead), Shift + middle mouse pans it with the pivot and the wheel dollies
// along the arm. The overlay turns pointer motion into an OrbitStep and the
// camera owner applies it to its live manual pose in the frame it renders, so
// the pose simply stays where the gesture left it (no snap-back, no project
// edit). Orbit is rigid: the pivot keeps its place on screen, while `aim`
// eases the view onto it. Roll and framing are never touched.
inline constexpr double kOrbitPitchLimit = 82.0;
inline constexpr double kOrbitMinDistance = 24.0;
inline constexpr double kOrbitMaxDistance = 2048.0;
inline constexpr double kOrbitDegreesPerPixel = .3;  // at layout scale 1
inline constexpr double kOrbitZoomStep = .85;        // arm length per wheel notch
inline constexpr double kOrbitFallbackDistance = 160.0;
struct OrbitStep {
    double pivot[3]{};      // pivot before this step's pan
    bool has_pivot = false;
    double yaw = 0, pitch = 0;  // degrees about the pivot (yaw about world Z)
    double pan[3]{};            // world translation of the camera and the pivot
    double zoom = 1;            // arm length multiplier
    double aim = 0;             // 0..1 blend of the view toward the pivot
    bool empty() const noexcept {
        return yaw == 0 && pitch == 0 && pan[0] == 0 && pan[1] == 0 && pan[2] == 0 &&
               zoom == 1 && aim == 0;
    }
};
// Combine two steps the camera has not consumed yet (several overlay frames
// per game frame): turns and pans add, zooms multiply, aims compound, and the
// first pivot stays the base the pans move.
inline void orbit_merge(OrbitStep& into, const OrbitStep& next) noexcept {
    if (!into.has_pivot && next.has_pivot) {
        for (int axis = 0; axis < 3; ++axis)
            into.pivot[axis] = next.pivot[axis] - into.pan[axis];
        into.has_pivot = true;
    }
    into.yaw += next.yaw;
    into.pitch += next.pitch;
    for (int axis = 0; axis < 3; ++axis)
        into.pan[axis] += next.pan[axis];
    into.zoom *= next.zoom;
    into.aim = 1 - (1 - std::clamp(into.aim, 0.0, 1.0)) * (1 - std::clamp(next.aim, 0.0, 1.0));
}
// World units per screen pixel at `depth` for a horizontal FOV and width.
inline double orbit_pan_units(double depth, double horizontal_fov, double width) noexcept {
    if (!std::isfinite(depth) || !std::isfinite(horizontal_fov) || !std::isfinite(width) ||
        horizontal_fov <= 1 || horizontal_fov >= 179 || width < 1)
        return 0;
    constexpr double rad = 3.14159265358979323846 / 180;
    return 2 * std::max(depth, kOrbitMinDistance) * std::tan(horizontal_fov * rad * .5) / width;
}
// Grab-pan: the scene follows the pointer, so the camera moves against it
// along its own right / up axes (`units` world units per pixel).
inline void orbit_pan_vector(const CameraPose& pose, double dx, double dy, double units,
                             double out[3]) noexcept {
    constexpr double rad = 3.14159265358979323846 / 180;
    const double sp = std::sin(pose[3] * rad), cp = std::cos(pose[3] * rad);
    const double sy = std::sin(pose[4] * rad), cy = std::cos(pose[4] * rad);
    const double sr = std::sin(pose[5] * rad), cr = std::cos(pose[5] * rad);
    const double right[3] = {-sr * sp * cy + cr * sy, -sr * sp * sy - cr * cy, -sr * cp};
    const double up[3] = {cr * sp * cy + sr * sy, cr * sp * sy - sr * cy, cr * cp};
    for (int axis = 0; axis < 3; ++axis)
        out[axis] = (-dx * right[axis] + dy * up[axis]) * units;
}
// Wheel notches -> arm multiplier (forward/up rolls dolly in). `rate` is the
// Ctrl 0.25x / Shift 2.5x pace.
inline double orbit_zoom_factor(double notches, double rate) noexcept {
    if (!std::isfinite(notches) || !std::isfinite(rate))
        return 1;
    return std::pow(kOrbitZoomStep, std::clamp(notches * rate, -40.0, 40.0));
}
// Pitch / yaw that look from `from` at `to` (Source: positive pitch looks down).
inline bool orbit_look_at(const double from[3], const double to[3], double& pitch,
                          double& yaw) noexcept {
    const double dx = to[0] - from[0], dy = to[1] - from[1], dz = to[2] - from[2];
    const double flat = std::sqrt(dx * dx + dy * dy);
    if (!std::isfinite(flat) || !std::isfinite(dz) || flat + std::abs(dz) < 1e-6)
        return false;
    constexpr double deg = 180 / 3.14159265358979323846;
    pitch = -std::atan2(dz, flat) * deg;
    yaw = flat > 1e-9 ? std::atan2(dy, dx) * deg : yaw;
    return true;
}
// A pitch step toward `limit` stops there; one already past it never jumps back.
inline double orbit_pitch(double pitch, double delta, double limit = kOrbitPitchLimit) noexcept {
    const double next = pitch + delta;
    if (delta > 0)
        return std::min(next, std::max(pitch, limit));
    if (delta < 0)
        return std::max(next, std::min(pitch, -limit));
    return pitch;
}
// Apply one step to the live manual pose: pan, rigid orbit, dolly, then aim.
// False (and `pose` untouched) for a non-finite step or result.
inline bool orbit_apply(CameraPose& pose, const OrbitStep& step,
                        double min_distance = kOrbitMinDistance,
                        double max_distance = kOrbitMaxDistance) noexcept {
    for (double value : {step.yaw, step.pitch, step.pan[0], step.pan[1], step.pan[2], step.zoom,
                         step.aim, step.pivot[0], step.pivot[1], step.pivot[2]})
        if (!std::isfinite(value))
            return false;
    for (double value : pose)
        if (!std::isfinite(value))
            return false;
    if (step.zoom <= 0)
        return false;
    constexpr double rad = 3.14159265358979323846 / 180;
    CameraPose p = pose;
    double pivot[3] = {step.pivot[0], step.pivot[1], step.pivot[2]};
    for (int axis = 0; axis < 3; ++axis) {
        p[std::size_t(axis)] += step.pan[axis];
        pivot[axis] += step.pan[axis];
    }
    if (step.has_pivot && (step.yaw != 0 || step.pitch != 0)) {
        const double pitch0 = flight_pitch(p[3]), yaw0 = p[4];
        const double pitch1 = orbit_pitch(pitch0, step.pitch);
        const double yaw1 = std::remainder(yaw0 + step.yaw, 360.0);
        const auto basis = [&](double pitch, double yaw, double f[3], double r[3], double u[3]) {
            const double sp = std::sin(pitch * rad), cp = std::cos(pitch * rad);
            const double sy = std::sin(yaw * rad), cy = std::cos(yaw * rad);
            f[0] = cp * cy, f[1] = cp * sy, f[2] = -sp;
            r[0] = sy, r[1] = -cy, r[2] = 0;
            u[0] = sp * cy, u[1] = sp * sy, u[2] = cp;
        };
        double f0[3], r0[3], u0[3], f1[3], r1[3], u1[3];
        basis(pitch0, yaw0, f0, r0, u0);
        basis(pitch1, yaw1, f1, r1, u1);
        const double o[3] = {p[0] - pivot[0], p[1] - pivot[1], p[2] - pivot[2]};
        const double lf = o[0] * f0[0] + o[1] * f0[1] + o[2] * f0[2];
        const double lr = o[0] * r0[0] + o[1] * r0[1] + o[2] * r0[2];
        const double lu = o[0] * u0[0] + o[1] * u0[1] + o[2] * u0[2];
        for (int axis = 0; axis < 3; ++axis)
            p[std::size_t(axis)] = pivot[axis] + lf * f1[axis] + lr * r1[axis] + lu * u1[axis];
        p[3] = pitch1;
        p[4] = yaw1;
    }
    if (step.has_pivot && step.zoom != 1) {
        const double o[3] = {p[0] - pivot[0], p[1] - pivot[1], p[2] - pivot[2]};
        const double distance = std::sqrt(o[0] * o[0] + o[1] * o[1] + o[2] * o[2]);
        if (distance > 1e-6) {
            double next = distance * step.zoom;
            // Clamp toward the range, never across it from outside.
            if (step.zoom < 1)
                next = std::max(next, std::min(distance, min_distance));
            else
                next = std::min(next, std::max(distance, max_distance));
            for (int axis = 0; axis < 3; ++axis)
                p[std::size_t(axis)] = pivot[axis] + o[axis] * (next / distance);
        }
    }
    if (step.has_pivot && step.aim > 0) {
        const double aim = std::min(step.aim, 1.0);
        double pitch = p[3], yaw = p[4];
        const double from[3] = {p[0], p[1], p[2]};
        if (orbit_look_at(from, pivot, pitch, yaw)) {
            p[3] = flight_pitch(p[3] + (pitch - p[3]) * aim);
            p[4] = std::remainder(p[4] + std::remainder(yaw - p[4], 360.0) * aim, 360.0);
        }
    }
    for (double value : p)
        if (!std::isfinite(value))
            return false;
    pose = p;
    return true;
}
// The game's own view field of view, as the camera code may use it. A game
// cinematic can animate the rendered value to a fraction of a degree; Dolly
// supplies its own lens, so that frame keeps the last usable game value.
// A non-finite value is never accepted and leaves the kept value alone.
inline bool game_fov_usable(float fov) noexcept {
    return std::isfinite(fov) && fov > 1 && fov < 179;
}
inline float steady_game_fov(float rendered, float& last_usable) noexcept {
    if (game_fov_usable(rendered))
        last_usable = rendered;
    return std::isfinite(rendered) ? last_usable : rendered;
}
}
