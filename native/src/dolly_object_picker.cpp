#include "dolly_object_picker.hpp"
#include "dolly_source_axes.hpp"
#include <algorithm>
#include <cmath>
#include <limits>

namespace dolly {
namespace {
constexpr double kPi = 3.14159265358979323846;
using Vec3 = std::array<double, 3>;

bool finite(const Vec3& v) noexcept {
    return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]);
}

// Same Source convention as dolly_visualization: Z up, yaw 0 faces +X, positive
// pitch looks down. Kept local so this unit owns no cross-module coupling.
struct Basis {
    Vec3 forward{}, right{}, up{};
};

Basis angle_vectors(const CameraPose& p) noexcept {
    const auto axes = source_axes(std::remainder(p[3], 360.0), std::remainder(p[4], 360.0),
                                  std::remainder(p[5], 360.0));
    return {axes.forward, axes.right, axes.up};
}

double dot(const Vec3& a, const Vec3& b) noexcept {
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

bool valid_view(const VisualizationView& view) noexcept {
    return std::isfinite(view.horizontal_fov) && view.horizontal_fov > 1 &&
           view.horizontal_fov < 179 && std::isfinite(view.width) && std::isfinite(view.height) &&
           view.width > 0 && view.height > 0 && view.width <= 65536 && view.height <= 65536;
}
} // namespace

bool object_screen_ray(const VisualizationView& view, double screen_x, double screen_y,
                       std::array<double, 3>& direction) noexcept {
    if (!valid_view(view) || !std::isfinite(screen_x) || !std::isfinite(screen_y))
        return false;
    const double tan_x = std::tan(view.horizontal_fov * kPi / 360);
    const double tan_y = tan_x / (view.width / view.height);
    if (!std::isfinite(tan_x) || !std::isfinite(tan_y) || tan_x <= 0 || tan_y <= 0)
        return false;
    // Normalized device coordinates in [-1, 1]; +x right, +y up, +z forward.
    const double ndc_x = (screen_x / view.width) * 2.0 - 1.0;
    const double ndc_y = 1.0 - (screen_y / view.height) * 2.0;
    const Basis basis = angle_vectors(view.pose);
    Vec3 dir{basis.forward[0] + basis.right[0] * ndc_x * tan_x + basis.up[0] * ndc_y * tan_y,
             basis.forward[1] + basis.right[1] * ndc_x * tan_x + basis.up[1] * ndc_y * tan_y,
             basis.forward[2] + basis.right[2] * ndc_x * tan_x + basis.up[2] * ndc_y * tan_y};
    const double length = std::sqrt(dot(dir, dir));
    if (!std::isfinite(length) || length <= 0)
        return false;
    direction = {dir[0] / length, dir[1] / length, dir[2] / length};
    return finite(direction);
}

bool object_place_distance(const std::array<double, 3>& origin,
                           const std::array<double, 3>& direction, double distance,
                           std::array<double, 3>& point) noexcept {
    if (!finite(origin) || !finite(direction) || !std::isfinite(distance) || distance <= 0)
        return false;
    point = {origin[0] + direction[0] * distance,
             origin[1] + direction[1] * distance,
             origin[2] + direction[2] * distance};
    return finite(point);
}

bool object_place_on_plane(const std::array<double, 3>& origin,
                           const std::array<double, 3>& direction, double plane_z,
                           std::array<double, 3>& point) noexcept {
    if (!finite(origin) || !finite(direction) || !std::isfinite(plane_z))
        return false;
    if (std::abs(direction[2]) < 1e-9)
        return false;  // Parallel to the plane.
    const double t = (plane_z - origin[2]) / direction[2];
    if (!std::isfinite(t) || t <= 0)
        return false;  // Behind the camera or degenerate.
    point = {origin[0] + direction[0] * t, origin[1] + direction[1] * t, plane_z};
    return finite(point);
}

bool object_place_view(const VisualizationView& view, double screen_x, double screen_y,
                       PlaceMode mode, double distance, double plane_z,
                       std::array<double, 3>& point) noexcept {
    std::array<double, 3> direction{};
    if (!object_screen_ray(view, screen_x, screen_y, direction))
        return false;
    const std::array<double, 3> origin{view.pose[0], view.pose[1], view.pose[2]};
    if (mode == PlaceMode::Ground && object_place_on_plane(origin, direction, plane_z, point))
        return true;
    // Distance mode, or a ground ray that misses the plane (parallel/behind).
    return object_place_distance(origin, direction, distance, point);
}

bool object_snap_point(std::array<double, 3>& point, double step) noexcept {
    if (!finite(point) || !std::isfinite(step) || step <= 0)
        return false;
    for (double& value : point)
        value = std::round(value / step) * step;
    return finite(point);
}

double object_snap_angle(double angle, double step) noexcept {
    if (!std::isfinite(angle) || !std::isfinite(step) || step <= 0)
        return angle;
    const double snapped = std::round(angle / step) * step;
    if (!std::isfinite(snapped))
        return angle;
    return std::remainder(snapped, 360.0);
}

void object_camera_axes(const CameraPose& pose, std::array<double, 3>& right,
                        std::array<double, 3>& up) noexcept {
    const Basis b = angle_vectors(pose);
    right = b.right;
    up = b.up;
}

bool object_move_in_view_plane(const VisualizationView& view,
                               const std::array<double, 3>& origin, double screen_dx,
                               double screen_dy, std::array<double, 3>& delta) noexcept {
    if (!valid_view(view) || !finite(origin) || !std::isfinite(screen_dx) ||
        !std::isfinite(screen_dy))
        return false;
    Vec3 right{}, up{};
    object_camera_axes(view.pose, right, up);
    const double probe = 50.0;
    VisualizationPoint base{}, rtip{}, utip{};
    const Vec3 rprobe{origin[0] + right[0] * probe, origin[1] + right[1] * probe,
                      origin[2] + right[2] * probe};
    const Vec3 uprobe{origin[0] + up[0] * probe, origin[1] + up[1] * probe,
                      origin[2] + up[2] * probe};
    if (!project_visualization_point(view, origin, base) ||
        !project_visualization_point(view, rprobe, rtip) ||
        !project_visualization_point(view, uprobe, utip))
        return false;
    // Screen basis: right axis projected (x), and screen-up is -y for the up axis.
    const double rx = double(rtip.x) - double(base.x), ry = double(rtip.y) - double(base.y);
    const double ux = double(utip.x) - double(base.x), uy = double(utip.y) - double(base.y);
    // Invert the 2x2 mapping [rx ux; ry uy] * (a, b) = (screen_dx, screen_dy) so a
    // grab-style drag moves the object with the cursor.
    const double det = rx * uy - ux * ry;
    if (!std::isfinite(det) || std::abs(det) < 1e-6)
        return false;
    // [rx ux; ry uy] * (a,b) = probe * (screen_dx, screen_dy).
    const double a = (probe * screen_dx * uy - probe * screen_dy * ux) / det;  // along right
    const double b = (rx * probe * screen_dy - ry * probe * screen_dx) / det;  // along up
    if (!std::isfinite(a) || !std::isfinite(b))
        return false;
    delta = {right[0] * a + up[0] * b, right[1] * a + up[1] * b, right[2] * a + up[2] * b};
    return finite(delta);
}

bool object_move_along_axis(const VisualizationView& view, const std::array<double, 3>& origin,
                            const std::array<double, 3>& axis, double screen_dx,
                            double screen_dy, std::array<double, 3>& delta) noexcept {
    if (!valid_view(view) || !finite(origin) || !finite(axis) || !std::isfinite(screen_dx) ||
        !std::isfinite(screen_dy))
        return false;
    const double length = std::sqrt(dot(axis, axis));
    if (!std::isfinite(length) || length < 1e-9)
        return false;
    const Vec3 unit{axis[0] / length, axis[1] / length, axis[2] / length};
    if (!finite(unit))
        return false;
    // A 50-unit probe keeps the projected span well above float noise without
    // pushing the tip far from the object.
    const double probe = 50.0;
    const Vec3 tip{origin[0] + unit[0] * probe, origin[1] + unit[1] * probe,
                   origin[2] + unit[2] * probe};
    VisualizationPoint base{}, end{};
    if (!project_visualization_point(view, origin, base) ||
        !project_visualization_point(view, tip, end))
        return false;
    const double span_x = double(end.x) - double(base.x);
    const double span_y = double(end.y) - double(base.y);
    const double span = std::sqrt(span_x * span_x + span_y * span_y);
    // The axis aimed at the camera collapses to a point; dragging an invisible
    // handle must never move the object by an unbounded amount.
    if (!std::isfinite(span) || span < 0.5)
        return false;
    const double sx = span_x / probe, sy = span_y / probe; // screen pixels per world unit
    const double denominator = sx * sx + sy * sy;
    if (!std::isfinite(denominator) || denominator <= 0)
        return false;
    double t = (screen_dx * sx + screen_dy * sy) / denominator;
    if (!std::isfinite(t))
        return false;
    t = std::clamp(t, -100000.0, 100000.0);
    delta = {unit[0] * t, unit[1] * t, unit[2] * t};
    return finite(delta);
}

double object_rotate_from_drag(double base_yaw, double screen_dx) noexcept {
    if (!std::isfinite(base_yaw) || !std::isfinite(screen_dx))
        return base_yaw;
    // ~0.5 degrees per pixel; positive drag turns right (increasing yaw).
    return std::remainder(base_yaw + screen_dx * 0.5, 360.0);
}

double object_scale_from_drag(double base_scale, double screen_dy, double min_scale,
                              double max_scale) noexcept {
    if (!std::isfinite(base_scale) || !std::isfinite(screen_dy) || base_scale <= 0)
        return base_scale;
    // Drag up (negative dy) grows the object.
    const double factor = std::exp(-screen_dy / 200.0);
    const double result = base_scale * factor;
    if (!std::isfinite(result))
        return base_scale;
    return std::clamp(result, min_scale, max_scale);
}

bool object_rotate_about_world_axis(const double angles[3], const std::array<double, 3>& axis,
                                    double degrees, double out[3]) noexcept {
    if (!angles || !out)
        return false;
    for (int index = 0; index < 3; ++index)
        out[index] = angles[index];
    const double length = std::sqrt(axis[0] * axis[0] + axis[1] * axis[1] + axis[2] * axis[2]);
    if (!std::isfinite(angles[0]) || !std::isfinite(angles[1]) || !std::isfinite(angles[2]) ||
        !std::isfinite(degrees) || !std::isfinite(length) || length < 1e-9)
        return false;
    const Vec3 k{axis[0] / length, axis[1] / length, axis[2] / length};
    if (std::abs(k[0]) < 1e-12 && std::abs(k[1]) < 1e-12) {
        out[1] = std::remainder(angles[1] + (k[2] > 0 ? degrees : -degrees), 360.0);
        return true;
    }
    const double theta = degrees * kPi / 180.0;
    const double c = std::cos(theta), s = std::sin(theta);
    const auto turn = [&](const Vec3& v) {
        const Vec3 cross{k[1] * v[2] - k[2] * v[1], k[2] * v[0] - k[0] * v[2],
                         k[0] * v[1] - k[1] * v[0]};
        const double dot = k[0] * v[0] + k[1] * v[1] + k[2] * v[2];
        Vec3 r{};
        for (int index = 0; index < 3; ++index)
            r[std::size_t(index)] = v[std::size_t(index)] * c + cross[std::size_t(index)] * s +
                                    k[std::size_t(index)] * dot * (1 - c);
        return r;
    };
    const SourceAxes axes = source_axes(angles[0], angles[1], angles[2]);
    const Vec3 forward = turn(axes.forward);
    const Vec3 left = turn(Vec3{-axes.right[0], -axes.right[1], -axes.right[2]});
    const Vec3 up = turn(axes.up);
    const double planar = std::sqrt(forward[0] * forward[0] + forward[1] * forward[1]);
    double pitch = std::atan2(-forward[2], planar), yaw = 0, roll = 0;
    if (planar > 1e-3) {
        yaw = std::atan2(forward[1], forward[0]);
        roll = std::atan2(left[2], up[2]);
    } else {
        yaw = std::atan2(-left[0], left[1]);
    }
    const double result[3]{pitch * 180.0 / kPi, yaw * 180.0 / kPi, roll * 180.0 / kPi};
    if (!std::isfinite(result[0]) || !std::isfinite(result[1]) || !std::isfinite(result[2]))
        return false;
    for (int index = 0; index < 3; ++index)
        out[index] = result[index];
    return true;
}

double object_scale_from_distance(double base_scale, double start_distance, double distance,
                                  double min_reference, double rate, double min_scale,
                                  double max_scale) noexcept {
    if (!std::isfinite(base_scale) || base_scale <= 0 || !std::isfinite(start_distance) ||
        !std::isfinite(distance) || !std::isfinite(min_reference) || !std::isfinite(rate))
        return base_scale;
    const double reference = std::max({start_distance, min_reference, 1.0});
    const double ratio = std::max(1.0 + (distance - start_distance) / reference, 0.01);
    const double result = base_scale * std::pow(ratio, rate > 0 ? rate : 1.0);
    if (!std::isfinite(result))
        return base_scale;
    return std::clamp(result, min_scale, max_scale);
}

double object_wheel_step(double distance, bool fine, bool snap) noexcept {
    return object_wheel_step_scaled(distance, fine ? kGizmoFineScale : 1.0, snap);
}

double object_wheel_step_scaled(double distance, double rate, bool snap) noexcept {
    if (!std::isfinite(distance))
        return 0.0;
    if (!std::isfinite(rate) || rate <= 0.0)
        rate = 1.0;
    double step = std::clamp(std::abs(distance) * kWheelStepRate, kWheelStepMin, kWheelStepMax);
    step *= rate;
    if (snap)
        step = std::max(kWheelSnapStep, std::round(step / kWheelSnapStep) * kWheelSnapStep);
    return step;
}

bool object_push_pull(const std::array<double, 3>& camera, std::array<double, 3>& point,
                      double wheel, bool fine, bool snap, double position_limit) noexcept {
    return object_push_pull_scaled(camera, point, wheel, fine ? kGizmoFineScale : 1.0, snap,
                                   position_limit);
}

bool object_push_pull_scaled(const std::array<double, 3>& camera, std::array<double, 3>& point,
                             double wheel, double rate, bool snap,
                             double position_limit) noexcept {
    if (!finite(camera) || !finite(point) || !std::isfinite(wheel) || wheel == 0.0 ||
        !std::isfinite(position_limit) || position_limit <= 0.0)
        return false;
    const Vec3 offset{point[0] - camera[0], point[1] - camera[1], point[2] - camera[2]};
    const double distance = std::sqrt(dot(offset, offset));
    if (!std::isfinite(distance) || distance <= 1e-6)
        return false;
    const Vec3 dir{offset[0] / distance, offset[1] / distance, offset[2] / distance};
    double target = distance + wheel * object_wheel_step_scaled(distance, rate, snap);
    // Stay on the ray inside the editor box: the farthest t keeping every
    // component within +/- limit.
    double far_limit = std::numeric_limits<double>::infinity();
    for (std::size_t axis = 0; axis < 3; ++axis) {
        if (std::abs(dir[axis]) < 1e-12)
            continue;
        const double bound = dir[axis] > 0 ? position_limit : -position_limit;
        far_limit = std::min(far_limit, (bound - camera[axis]) / dir[axis]);
    }
    target = std::min(target, far_limit);
    target = std::max(target, kWheelNearLimit);
    if (!std::isfinite(target))
        return false;
    for (std::size_t axis = 0; axis < 3; ++axis)
        point[axis] = std::clamp(camera[axis] + dir[axis] * target, -position_limit,
                                 position_limit);
    return finite(point);
}

double object_place_distance_step(double distance, double wheel, bool fine) noexcept {
    return object_place_distance_step_scaled(distance, wheel, fine ? kGizmoFineScale : 1.0, false);
}

double object_place_distance_step_scaled(double distance, double wheel, double rate,
                                         bool snap) noexcept {
    if (!std::isfinite(distance))
        distance = kPlaceDistanceDefault;
    distance = std::clamp(distance, kPlaceDistanceMin, kPlaceDistanceMax);
    if (!std::isfinite(wheel) || wheel == 0.0)
        return distance;
    const double next = distance + wheel * object_wheel_step_scaled(distance, rate, snap);
    return std::clamp(next, kPlaceDistanceMin, kPlaceDistanceMax);
}

bool object_drop_step(DropState& state, double dt, double gravity, double floor_z,
                      double restitution) noexcept {
    if (!std::isfinite(state.z) || !std::isfinite(state.velocity) ||
        !std::isfinite(dt) || !std::isfinite(gravity) || !std::isfinite(floor_z) ||
        !std::isfinite(restitution) || gravity <= 0)
        return false;
    if (state.resting)
        return false;
    // Bound dt so a long stall cannot integrate a huge step and tunnel.
    const double step = std::clamp(dt, 0.0, 0.05);
    state.velocity -= gravity * step;  // positive gravity accelerates downward
    state.z += state.velocity * step;
    if (state.z <= floor_z) {
        state.z = floor_z;
        if (std::abs(state.velocity) < 40.0 || restitution <= 0.0) {
            state.velocity = 0;
            state.resting = true;
            return false;
        }
        state.velocity = -state.velocity * std::clamp(restitution, 0.0, 1.0);
    }
    return true;
}

} // namespace dolly
