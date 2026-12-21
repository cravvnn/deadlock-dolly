#pragma once
#include "dolly_path.hpp"
#include "dolly_visualization.hpp"
#include <array>
#include <cstdint>

namespace dolly {

bool object_screen_ray(const VisualizationView& view, double screen_x, double screen_y,
                       std::array<double, 3>& direction) noexcept;

bool object_place_distance(const std::array<double, 3>& origin,
                           const std::array<double, 3>& direction, double distance,
                           std::array<double, 3>& point) noexcept;

bool object_place_on_plane(const std::array<double, 3>& origin,
                           const std::array<double, 3>& direction, double plane_z,
                           std::array<double, 3>& point) noexcept;

enum class PlaceMode : std::uint32_t { Distance = 0, Ground = 1 };

bool object_place_view(const VisualizationView& view, double screen_x, double screen_y,
                       PlaceMode mode, double distance, double plane_z,
                       std::array<double, 3>& point) noexcept;

bool object_snap_point(std::array<double, 3>& point, double step) noexcept;

double object_snap_angle(double angle, double step) noexcept;

void object_camera_axes(const CameraPose& pose, std::array<double, 3>& right,
                        std::array<double, 3>& up) noexcept;

// Move a world point in the camera-facing plane by a mouse drag. Screen pixels
// map to world units using the projected scale of the camera axes at ``origin``
// (one world unit at the object's depth). Fills ``delta`` with the world offset.
// Returns false when the axes are degenerate at this view.
bool object_move_in_view_plane(const VisualizationView& view,
                               const std::array<double, 3>& origin, double screen_dx,
                               double screen_dy, std::array<double, 3>& delta) noexcept;

bool object_move_along_axis(const VisualizationView& view, const std::array<double, 3>& origin,
                            const std::array<double, 3>& axis, double screen_dx,
                            double screen_dy, std::array<double, 3>& delta) noexcept;

inline constexpr double kGizmoFineScale = 0.2;
inline constexpr double kGizmoFastScale = 2.5;

double object_rotate_from_drag(double base_yaw, double screen_dx) noexcept;

double object_scale_from_drag(double base_scale, double screen_dy, double min_scale,
                              double max_scale) noexcept;

// --- Modal (Blender-style) transforms ----------------------------------------
// Turn an orientation (Source pitch / yaw / roll degrees) by ``degrees`` about
// a world ``axis`` (right-handed), writing the new angles to ``out``. A turn
// about world Z adds straight to the yaw so the other two angles never wrap.
// Returns false (``out`` = ``angles``) for non-finite input or a zero axis.
bool object_rotate_about_world_axis(const double angles[3], const std::array<double, 3>& axis,
                                    double degrees, double out[3]) noexcept;
double object_scale_from_distance(double base_scale, double start_distance, double distance,
                                  double min_reference, double rate, double min_scale,
                                  double max_scale) noexcept;

inline constexpr double kWheelStepRate = 0.10;
inline constexpr double kWheelStepMin = 16.0;
inline constexpr double kWheelStepMax = 200.0;
inline constexpr double kWheelSnapStep = 16.0;
inline constexpr double kWheelNearLimit = 32.0;
inline constexpr double kPlaceDistanceDefault = 600.0;
inline constexpr double kPlaceDistanceMin = 48.0;
inline constexpr double kPlaceDistanceMax = 4000.0;

double object_wheel_step(double distance, bool fine, bool snap) noexcept;
double object_wheel_step_scaled(double distance, double rate, bool snap) noexcept;

// Push (``wheel`` > 0) or pull (``wheel`` < 0) ``point`` along the ray from
// ``camera`` through it by ``wheel`` notches. The result stays at least
// kWheelNearLimit from the camera and, by shortening the ray rather than
// bending it, inside +/- ``position_limit`` on every axis. Returns false (point
// unchanged) for non-finite input, a zero wheel, or a point on the camera.
bool object_push_pull(const std::array<double, 3>& camera, std::array<double, 3>& point,
                      double wheel, bool fine, bool snap, double position_limit) noexcept;
bool object_push_pull_scaled(const std::array<double, 3>& camera, std::array<double, 3>& point,
                             double wheel, double rate, bool snap,
                             double position_limit) noexcept;

double object_place_distance_step(double distance, double wheel, bool fine) noexcept;
double object_place_distance_step_scaled(double distance, double wheel, double rate,
                                         bool snap) noexcept;

struct DropState {
    double z = 0;
    double velocity = 0;
    bool resting = false;
};

bool object_drop_step(DropState& state, double dt, double gravity, double floor_z,
                      double restitution) noexcept;

}
