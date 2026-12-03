#pragma once
#include "dolly_path.hpp"
#include "dolly_visualization.hpp"
#include <array>
#include <cstdint>

namespace dolly {

// Pure placement math for the Object Picker. No engine access, no allocation,
// no clock, no D3D work. The native UI unit supplies a camera view and a screen
// point; these helpers turn them into a world placement. Rendering (proxy or
// engine model) is a different owner.

// Screen point (CSS pixels) -> normalized camera-space ray direction inside the
// view basis. ``view.horizontal_fov`` and viewport size come from the verified
// main-view callback. Returns false for non-finite or behind-camera input.
bool object_screen_ray(const VisualizationView& view, double screen_x, double screen_y,
                       std::array<double, 3>& direction) noexcept;

// Place a fixed distance along a ray from world ``origin``.
bool object_place_distance(const std::array<double, 3>& origin,
                           const std::array<double, 3>& direction, double distance,
                           std::array<double, 3>& point) noexcept;

// Intersect a ray with the horizontal plane at world Z ``plane_z``.
// A ray parallel to the plane, or one pointing away from it, is rejected.
bool object_place_on_plane(const std::array<double, 3>& origin,
                           const std::array<double, 3>& direction, double plane_z,
                           std::array<double, 3>& point) noexcept;

// Placement mode for the Object Picker. Distance places the object a fixed
// distance ahead of the camera (always valid); Ground intersects the aim ray
// with the horizontal plane at ``plane_z`` and falls back to Distance when the
// ray is parallel to, or pointing away from, the plane.
enum class PlaceMode : std::uint32_t { Distance = 0, Ground = 1 };

// Resolve a scene click into a world placement point using the selected mode.
// Returns false for a non-finite screen point or an invalid view.
bool object_place_view(const VisualizationView& view, double screen_x, double screen_y,
                       PlaceMode mode, double distance, double plane_z,
                       std::array<double, 3>& point) noexcept;

// Snap a world point to a grid of ``step`` world units per axis (nearest
// multiple). Returns false for a non-finite point or a non-positive step, in
// which case the point is left unchanged so a disabled snap never disturbs it.
bool object_snap_point(std::array<double, 3>& point, double step) noexcept;

// Snap an angle (degrees) to the nearest multiple of ``step``, wrapped into
// [-180, 180). A non-finite angle or non-positive step is returned unchanged.
double object_snap_angle(double angle, double step) noexcept;

// --- Gizmo math -----------------------------------------------------------
// Camera right/up world axes from a pose (Source convention, matching the
// projection basis). Always usable for a drag plane; unlike a fixed world axis
// these are never aimed straight at the camera.
void object_camera_axes(const CameraPose& pose, std::array<double, 3>& right,
                        std::array<double, 3>& up) noexcept;

// Move a world point in the camera-facing plane by a mouse drag. Screen pixels
// map to world units using the projected scale of the camera axes at ``origin``
// (one world unit at the object's depth). Fills ``delta`` with the world offset.
// Returns false when the axes are degenerate at this view.
bool object_move_in_view_plane(const VisualizationView& view,
                               const std::array<double, 3>& origin, double screen_dx,
                               double screen_dy, std::array<double, 3>& delta) noexcept;

// Constrain a drag to one world axis. Projects ``origin`` and ``origin + axis``
// into screen space, then returns the signed world-unit displacement along
// ``axis`` whose projected motion best matches the drag (the exact least-squares
// projection of the mouse delta onto the screen-projected axis). The axis is
// normalized, so ``delta`` is ``axis * t`` with t in world units. A degenerate
// grazing view (the axis projects to a sub-pixel point because it aims at the
// camera) is rejected; an extreme but finite t is clamped so a nearly grazing
// axis cannot fling the object across the map.
bool object_move_along_axis(const VisualizationView& view, const std::array<double, 3>& origin,
                            const std::array<double, 3>& axis, double screen_dx,
                            double screen_dy, std::array<double, 3>& delta) noexcept;

// Ctrl-drag fine precision for every sandbox gizmo gesture (axis move, free
// move, rotate and scale) and the wheel: the same travel moves 0.2x as far.
// Shift is the fast counterpart (2.5x). See dolly_scrub_math.hpp.
inline constexpr double kGizmoFineScale = 0.2;
inline constexpr double kGizmoFastScale = 2.5;

// Rotate yaw (degrees) from a horizontal drag; positive drag turns right.
double object_rotate_from_drag(double base_yaw, double screen_dx) noexcept;

// Scale from a vertical drag, exponential so it never goes negative; clamped to
// [min_scale, max_scale].
double object_scale_from_drag(double base_scale, double screen_dy, double min_scale,
                              double max_scale) noexcept;

// --- Modal (Blender-style) transforms ----------------------------------------
// Turn an orientation (Source pitch / yaw / roll degrees) by ``degrees`` about
// a world ``axis`` (right-handed), writing the new angles to ``out``. A turn
// about world Z adds straight to the yaw so the other two angles never wrap.
// Returns false (``out`` = ``angles``) for non-finite input or a zero axis.
bool object_rotate_about_world_axis(const double angles[3], const std::array<double, 3>& axis,
                                    double degrees, double out[3]) noexcept;
// Uniform scale following the pointer's distance from the object's projected
// centre: ``distance`` against the gesture's ``start_distance`` over a
// reference length (at least ``min_reference`` px, so a start on the centre
// stays controllable), raised to ``rate`` and clamped to [min, max].
double object_scale_from_distance(double base_scale, double start_distance, double distance,
                                  double min_reference, double rate, double min_scale,
                                  double max_scale) noexcept;

// --- Wheel push / pull ------------------------------------------------------
// Physics-gun style depth control while an object is held: every wheel notch
// moves it along the camera -> object ray. The step grows with distance so a
// far object travels quickly and a near one stays precise.
inline constexpr double kWheelStepRate = 0.10;   // fraction of the distance per notch
inline constexpr double kWheelStepMin = 16.0;    // world units per notch, at least
inline constexpr double kWheelStepMax = 200.0;   // world units per notch, at most
inline constexpr double kWheelSnapStep = 16.0;   // grid snap quantum for the step
inline constexpr double kWheelNearLimit = 32.0;  // never pulled closer than this
// Tile-drag Distance placement: per-session depth, clamped to this range.
inline constexpr double kPlaceDistanceDefault = 600.0;
inline constexpr double kPlaceDistanceMin = 48.0;
inline constexpr double kPlaceDistanceMax = 4000.0;

// World units one wheel notch moves an object ``distance`` away: clamp(distance
// * 0.10, 16, 200), times kGizmoFineScale with ``fine``; with ``snap`` the step
// rounds to the 16 u grid (never below one cell). Non-finite input returns 0.
double object_wheel_step(double distance, bool fine, bool snap) noexcept;
// The same step times an explicit modifier ``rate`` (kGizmoFineScale,
// kGizmoFastScale or 1); non-finite or non-positive rates count as 1.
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

// Tile-drag Distance depth after ``wheel`` notches: the same per-notch step as
// object_push_pull, clamped to [kPlaceDistanceMin, kPlaceDistanceMax]. A
// non-finite ``distance`` restarts from kPlaceDistanceDefault.
double object_place_distance_step(double distance, double wheel, bool fine) noexcept;
// With an explicit modifier ``rate``; ``snap`` rounds the step to the 16 u grid.
double object_place_distance_step_scaled(double distance, double wheel, double rate,
                                         bool snap) noexcept;

// --- Client-side drop physics ---------------------------------------------
// Dolly's own simple vertical drop, independent of the engine: a paused replay
// does not step the game's physics, so "dropping" is a presentation-side
// animation that carries a just-placed object down to a floor and lets it
// settle. Pure and deterministic; the editor never stores the in-flight state.
struct DropState {
    double z = 0;        // current height (world Z)
    double velocity = 0; // vertical velocity (world units / second)
    bool resting = false;
};

// Advance one step. ``gravity`` is positive-down (units/s^2), ``floor_z`` the
// rest height, ``restitution`` the bounce factor (0..1). Returns true while the
// object is still moving, false once it has come to rest. dt is clamped to a
// sane bound so a stalled frame cannot tunnel the object far below the floor.
bool object_drop_step(DropState& state, double dt, double gravity, double floor_z,
                      double restitution) noexcept;

} // namespace dolly
