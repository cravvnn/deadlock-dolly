#include "dolly_object_picker.hpp"
#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>
using namespace dolly;
void require(bool value, const char* message) {
    if (!value)
        throw std::runtime_error(message);
}
int main() {
    try {
        const CameraPose pose = {100, 200, 300, 0, 0, 0, 16.0 / 9.0};  // yaw 0 faces +X
        VisualizationView view{pose, 90, 1600, 900, 1};
        std::array<double, 3> dir{};

        // Center of screen must look straight down camera forward (+X for yaw 0).
        require(object_screen_ray(view, 800, 450, dir), "Center ray");
        require(std::abs(dir[0] - 1) < 1e-9 && std::abs(dir[1]) < 1e-9 && std::abs(dir[2]) < 1e-9,
                "Center ray is +X at yaw 0");

        // Right of center leans toward camera right. In Source coordinates yaw 0
        // faces +X and the camera's right is -Y, matching the verified
        // projection basis in dolly_visualization.
        require(object_screen_ray(view, 1600, 450, dir), "Right ray");
        require(dir[1] < -0.5 && std::abs(dir[2]) < 1e-9, "Right ray leans -Y");

        // Above center leans toward camera up (+Z for pitch 0). A 90-degree
        // horizontal FOV on 16:9 is a narrower vertical FOV, so the vertical
        // component is positive but smaller than the forward component.
        require(object_screen_ray(view, 800, 0, dir), "Top ray");
        require(dir[2] > 0.3 && dir[0] > 0.5, "Top ray leans +Z");

        // Non-finite and invalid-view rejection.
        require(!object_screen_ray(view, std::numeric_limits<double>::infinity(), 0, dir),
                "Reject nonfinite screen point");
        VisualizationView bad = view;
        bad.horizontal_fov = 0;
        require(!object_screen_ray(bad, 800, 450, dir), "Reject invalid FOV");

        // Fixed-distance placement.
        std::array<double, 3> point{};
        require(object_place_view(view, 800, 450, PlaceMode::Distance, 500, 0, point),
                "Place at center");
        require(std::abs(point[0] - 600) < 1e-6 && std::abs(point[1] - 200) < 1e-6 &&
                    std::abs(point[2] - 300) < 1e-6,
                "Center place is 500 units ahead");
        require(!object_place_view(view, 800, 450, PlaceMode::Distance, 0, 0, point),
                "Reject zero distance");
        require(!object_place_view(view, 800, 450, PlaceMode::Distance, -5, 0, point),
                "Reject negative distance");

        // Ground/plane placement. Camera at z=300 looking level never hits z=0.
        const std::array<double, 3> level{1, 0, 0};
        require(!object_place_on_plane({100, 200, 300}, level, 0, point), "Level ray misses plane");
        const std::array<double, 3> down{1, 0, -1};
        require(object_place_on_plane({0, 0, 100}, down, 0, point), "Downward ray hits plane");
        require(std::abs(point[2]) < 1e-9 && std::abs(point[0] - 100) < 1e-6,
                "Plane hit lands at the ray/plane crossing");
        // Ray above the plane pointing further up can never cross it.
        const std::array<double, 3> upward{1, 0, 1};
        require(!object_place_on_plane({0, 0, 100}, upward, 0, point),
                "Ray pointing away from the plane is rejected");
        // Ray below the plane pointing further down also misses it.
        const std::array<double, 3> downward2{1, 0, -1};
        require(!object_place_on_plane({0, 0, 100}, downward2, 200, point),
                "Ray behind the plane is rejected");

        // Grid snap: nearest multiple per axis; a bad step leaves it untouched.
        std::array<double, 3> snap{17.0, -9.0, 31.5};
        require(object_snap_point(snap, 16.0), "Snap point");
        require(snap[0] == 16.0 && snap[1] == -16.0 && snap[2] == 32.0, "Snap rounds to grid");
        std::array<double, 3> unsnapped{17.0, -9.0, 31.5};
        require(!object_snap_point(unsnapped, 0.0), "Reject zero snap step");
        require(unsnapped[0] == 17.0 && unsnapped[2] == 31.5, "Rejected snap leaves point unchanged");
        std::array<double, 3> nan_snap{std::numeric_limits<double>::quiet_NaN(), 0, 0};
        require(!object_snap_point(nan_snap, 16.0), "Reject nonfinite snap point");

        // Angle snap wraps into [-180, 180); a bad step is returned unchanged.
        require(std::abs(object_snap_angle(7.0, 15.0) - 0.0) < 1e-9, "Angle snaps down");
        require(std::abs(object_snap_angle(8.0, 15.0) - 15.0) < 1e-9, "Angle snaps up");
        require(std::abs(object_snap_angle(359.0, 45.0)) < 1e-9, "Angle wraps 360 to 0");
        require(object_snap_angle(30.0, 0.0) == 30.0, "Reject zero angle step");
        require(std::isnan(object_snap_angle(std::numeric_limits<double>::quiet_NaN(), 15.0)),
                "Nonfinite angle is unchanged (NaN stays NaN)");

        // Unified placement mode: distance always resolves; ground hits the
        // plane when aimed at it and falls back to distance when it misses.
        std::array<double, 3> mode_point{};
        require(object_place_view(view, 800, 450, PlaceMode::Distance, 500, 0, mode_point),
                "Distance mode places");
        require(std::abs(mode_point[0] - 600) < 1e-6, "Distance mode is 500 ahead as before");
        const CameraPose high_pose = {0, 0, 500, 0, 0, 0, 16.0 / 9.0};
        VisualizationView down_view{high_pose, 90, 1600, 900, 1};
        require(object_place_view(down_view, 800, 900, PlaceMode::Ground, 500, 0, mode_point),
                "Ground mode places on a plane");
        require(std::abs(mode_point[2]) < 1e-6, "Ground mode lands on the plane");
        // Looking level never crosses the plane, so ground falls back to ahead.
        const CameraPose level_pose = {0, 0, 500, 0, 0, 0, 16.0 / 9.0};
        VisualizationView level_view{level_pose, 90, 1600, 900, 1};
        require(object_place_view(level_view, 800, 450, PlaceMode::Ground, 500, 0, mode_point),
                "Ground mode falls back when the ray misses");
        require(std::abs(mode_point[2] - 500) < 1e-6, "Ground fallback is the distance point");

        // --- Gizmo math ---
        VisualizationView gview{pose, 90, 1600, 900, 1};
        // Camera axes at yaw 0: right is -Y, up is +Z (Source convention).
        std::array<double, 3> right{}, up{};
        object_camera_axes(pose, right, up);
        require(std::abs(right[0]) < 1e-9 && std::abs(right[1] + 1.0) < 1e-9, "Camera right at yaw 0");
        require(std::abs(up[2] - 1.0) < 1e-9, "Camera up at yaw 0");

        // Point 600 units ahead of the camera (camera at 100,200,300 faces +X).
        const std::array<double, 3> ahead{700, 200, 300};
        // Move in the view plane: a rightward drag moves the object toward camera
        // right; an upward drag (negative screen y) moves it toward camera up.
        std::array<double, 3> delta{};
        require(object_move_in_view_plane(gview, ahead, 100, 0, delta), "Move right drag");
        require(delta[1] < -1.0 && std::abs(delta[2]) < 1e-6, "Right drag moves -Y");
        require(object_move_in_view_plane(gview, ahead, 0, -100, delta), "Move up drag");
        require(delta[2] > 1.0, "Up drag moves +Z");
        // A zero drag does not move.
        require(object_move_in_view_plane(gview, ahead, 0, 0, delta), "Zero drag");
        require(std::abs(delta[0]) + std::abs(delta[1]) + std::abs(delta[2]) < 1e-9,
                "Zero drag is no movement");

        // --- Axis-constrained gizmo move ---
        // At yaw 0 the world +X axis points straight at the camera, so its
        // projected span collapses and the axis drag is rejected rather than
        // producing an unbounded world step.
        require(!object_move_along_axis(gview, ahead, {1, 0, 0}, 120, 0, delta),
                "Grazing camera-facing axis is rejected");
        // +Y projects to screen-left (camera right is -Y): a rightward drag
        // moves the object -Y, strictly on Y.
        require(object_move_along_axis(gview, ahead, {0, 1, 0}, 100, 0, delta), "Axis Y drag");
        require(delta[1] < -1 && std::abs(delta[0]) < 1e-9 && std::abs(delta[2]) < 1e-9,
                "Y axis drag moves only -Y");
        // +Z projects to screen-up: an upward drag moves +Z, strictly on Z.
        require(object_move_along_axis(gview, ahead, {0, 0, 1}, 0, -100, delta), "Axis Z drag");
        require(delta[2] > 1 && std::abs(delta[0]) < 1e-9 && std::abs(delta[1]) < 1e-9,
                "Z axis drag moves only +Z");
        // A drag perpendicular to the projected axis is ignored on that axis.
        require(object_move_along_axis(gview, ahead, {0, 1, 0}, 0, -100, delta), "Axis Y vertical");
        require(std::abs(delta[1]) < 0.01, "Perpendicular drag does not slide along Y");
        // The signed world step is the least-squares projection of the mouse
        // delta onto the axis's screen direction, in world units.
        {
            VisualizationPoint base{}, tip{};
            require(project_visualization_point(gview, ahead, base), "Axis base projects");
            const std::array<double, 3> y_tip{ahead[0], ahead[1] + 50, ahead[2]};
            require(project_visualization_point(gview, y_tip, tip), "Axis tip projects");
            const double sx = (double(tip.x) - double(base.x)) / 50.0;
            const double sy = (double(tip.y) - double(base.y)) / 50.0;
            const double expected = (80.0 * sx + 30.0 * sy) / (sx * sx + sy * sy);
            require(object_move_along_axis(gview, ahead, {0, 1, 0}, 80, 30, delta),
                    "Axis Y mixed drag");
            require(std::abs(delta[1] - expected) < 1e-6,
                    "Axis move is not the exact screen-projected world step");
            // The axis is normalized: a scaled axis vector gives the same step.
            std::array<double, 3> scaled{};
            require(object_move_along_axis(gview, ahead, {0, 2.5, 0}, 80, 30, scaled),
                    "Scaled axis drag");
            require(std::abs(scaled[1] - delta[1]) < 1e-6 && std::abs(scaled[2]) < 1e-9,
                    "Axis move depends on direction, not length");
        }
        // Shift fine precision: 0.2x the mouse travel is 0.2x the world step.
        {
            std::array<double, 3> full{}, fine{};
            require(object_move_along_axis(gview, ahead, {0, 0, 1}, 100, -80, full) &&
                        object_move_along_axis(gview, ahead, {0, 0, 1},
                                               100 * kGizmoFineScale, -80 * kGizmoFineScale,
                                               fine),
                    "Fine axis drags");
            require(full[2] > 1 && std::abs(fine[2] - full[2] * kGizmoFineScale) < 1e-6,
                    "Shift fine precision scales the axis step by 0.2");
            require(std::abs(kGizmoFineScale - 0.2) < 1e-12, "Fine precision factor is 0.2x");
        }
        // Non-finite and degenerate inputs are rejected.
        require(!object_move_along_axis(gview, ahead, {0, 0, 0}, 10, 10, delta),
                "Zero axis rejected");
        require(!object_move_along_axis(gview, ahead, {0, 0, 1},
                                        std::numeric_limits<double>::quiet_NaN(), 0, delta),
                "Nonfinite axis drag rejected");
        {
            VisualizationView behind{pose, 90, 1600, 900, 1};
            const std::array<double, 3> behind_origin{50, 200, 300};
            require(!object_move_along_axis(behind, behind_origin, {0, 0, 1}, 10, 10, delta),
                    "Origin behind the camera rejected");
        }

        // Rotate: drag right increases yaw, wraps at 360.
        require(std::abs(object_rotate_from_drag(0, 100) - 50.0) < 1e-9, "Rotate right");
        require(std::abs(object_rotate_from_drag(0, -100) + 50.0) < 1e-9, "Rotate left");
        require(std::abs(object_rotate_from_drag(350, 40)) < 360.0, "Rotate wraps");
        require(object_rotate_from_drag(30, std::numeric_limits<double>::quiet_NaN()) == 30,
                "Nonfinite rotate drag keeps yaw");

        // Scale: drag up grows, drag down shrinks, clamped.
        require(object_scale_from_drag(1.0, -200, 0.05, 20) > 1.0, "Drag up grows");
        require(object_scale_from_drag(1.0, 200, 0.05, 20) < 1.0, "Drag down shrinks");
        require(object_scale_from_drag(1.0, -100000, 0.05, 20) == 20.0, "Scale clamps high");
        require(object_scale_from_drag(1.0, 100000, 0.05, 20) == 0.05, "Scale clamps low");

        // Modal world-axis rotation: Z adds to yaw only; X / Y turn the
        // orientation and round-trip through Source angles.
        {
            const auto close = [](double a, double b) { return std::abs(a - b) < 1e-6; };
            double out[3]{};
            const double level[3]{0, 30, 0};
            require(object_rotate_about_world_axis(level, {0, 0, 1}, 45, out) &&
                        close(out[0], 0) && close(out[1], 75) && close(out[2], 0),
                    "World Z turns the yaw only");
            require(object_rotate_about_world_axis(level, {0, 0, -1}, 45, out) &&
                        close(out[1], -15),
                    "A downward axis turns the other way");
            const double ahead[3]{0, 0, 0};
            require(object_rotate_about_world_axis(ahead, {1, 0, 0}, 30, out) &&
                        close(out[0], 0) && close(out[1], 0) && close(std::abs(out[2]), 30),
                    "World X rolls an object facing +X");
            require(object_rotate_about_world_axis(ahead, {0, 1, 0}, 20, out) &&
                        close(std::abs(out[0]), 20) && close(out[1], 0) && close(out[2], 0),
                    "World Y pitches an object facing +X");
            double back[3]{};
            const double tilted[3]{10, 40, -5};
            require(object_rotate_about_world_axis(tilted, {1, 0, 0}, 25, out) &&
                        object_rotate_about_world_axis(out, {1, 0, 0}, -25, back) &&
                        close(back[0], 10) && close(back[1], 40) && close(back[2], -5),
                    "A world-axis turn and its inverse round-trip");
            require(!object_rotate_about_world_axis(level, {0, 0, 0}, 10, out) &&
                        out[1] == 30,
                    "A zero axis is rejected and keeps the angles");
            // Scale from pointer distance.
            require(close(object_scale_from_distance(1, 100, 200, 48, 1, 0.05, 20), 2.0),
                    "Twice the distance doubles the scale");
            require(close(object_scale_from_distance(1, 100, 100, 48, 1, 0.05, 20), 1.0),
                    "No pointer travel keeps the scale");
            require(close(object_scale_from_distance(1, 0, 48, 48, 1, 0.05, 20), 2.0),
                    "A start on the centre uses the reference length");
            require(object_scale_from_distance(1, 100, 0, 48, 1, 0.05, 20) == 0.05,
                    "The scale clamps low");
            require(close(object_scale_from_distance(1, 100, 200, 48, 0.2, 0.05, 20),
                          std::pow(2.0, 0.2)),
                    "Fine scales by the rate");
        }

        // --- Wheel push / pull ---
        const auto near = [](double a, double b) { return std::abs(a - b) < 1e-9; };
        // The per-notch step grows with distance between 16 and 200 u.
        require(near(object_wheel_step(50, false, false), 16), "Near step floors at 16 u");
        require(near(object_wheel_step(380, false, false), 38), "Step is 10 % of the distance");
        require(near(object_wheel_step(9000, false, false), 200), "Far step caps at 200 u");
        require(near(object_wheel_step(380, true, false), 38 * kGizmoFineScale),
                "Shift scales the step by 0.2");
        require(near(object_wheel_step(380, false, true), 32), "Snap rounds the step to 16 u");
        require(near(object_wheel_step(380, true, true), 16), "Snapped fine step is one cell");
        require(object_wheel_step(std::numeric_limits<double>::quiet_NaN(), false, false) == 0,
                "Non-finite distance has no step");
        {
            const std::array<double, 3> camera{0, 0, 0};
            std::array<double, 3> held{400, 0, 0};
            // Wheel up pushes away along the camera ray.
            require(object_push_pull(camera, held, 1, false, false, 1.0e6), "Push applies");
            require(near(held[0], 440) && near(held[1], 0) && near(held[2], 0),
                    "Push moves 10 % further along the ray");
            // Wheel down pulls closer, never inside 32 u.
            held = {300, 400, 0}; // 500 u away
            require(object_push_pull(camera, held, -1, false, false, 1.0e6), "Pull applies");
            require(near(std::hypot(held[0], held[1]), 450) && near(held[0] / held[1], 0.75),
                    "Pull stays on the ray");
            held = {40, 0, 0};
            require(object_push_pull(camera, held, -5, false, false, 1.0e6), "Deep pull applies");
            require(near(held[0], kWheelNearLimit), "Pull clamps at 32 u in front of the camera");
            // The editor box shortens the ray instead of bending it.
            held = {900, 900, 0};
            require(object_push_pull(camera, held, 40, false, false, 1000), "Boxed push applies");
            require(near(held[0], 1000) && near(held[1], 1000), "Push stops at the position limit");
            // Shift fine and grid snap shape the step.
            held = {380, 0, 0};
            require(object_push_pull(camera, held, 1, true, false, 1.0e6), "Fine push applies");
            require(near(held[0], 380 + 38 * kGizmoFineScale), "Fine push is 0.2x");
            held = {380, 0, 0};
            require(object_push_pull(camera, held, 1, false, true, 1.0e6), "Snapped push applies");
            require(near(held[0], 412), "Snapped push moves one 32 u step");
            // Degenerate input leaves the point alone.
            held = {0, 0, 0};
            require(!object_push_pull(camera, held, 1, false, false, 1.0e6),
                    "A point on the camera is rejected");
            held = {100, 0, 0};
            require(!object_push_pull(camera, held, 0, false, false, 1.0e6), "Zero wheel is a no-op");
            require(!object_push_pull(camera, held, std::numeric_limits<double>::infinity(), false,
                                      false, 1.0e6),
                    "Non-finite wheel rejected");
            require(near(held[0], 100), "Rejected push leaves the point unchanged");
        }
        // Tile-drag Distance depth: same step, clamped to 48..4000 u.
        require(near(object_place_distance_step(600, 1, false), 660), "Distance push");
        require(near(object_place_distance_step(600, -1, false), 540), "Distance pull");
        require(near(object_place_distance_step(600, 1, true), 600 + 60 * kGizmoFineScale),
                "Distance fine push");
        require(near(object_place_distance_step(60, -10, false), kPlaceDistanceMin),
                "Distance clamps at 48 u");
        require(near(object_place_distance_step(3990, 10, false), kPlaceDistanceMax),
                "Distance clamps at 4000 u");
        require(near(object_place_distance_step(std::numeric_limits<double>::quiet_NaN(), 0, false),
                     kPlaceDistanceDefault),
                "Non-finite distance restarts at 600 u");

        // --- Client-side drop physics ---
        // Started above the floor, the object falls, bounces, and settles.
        DropState drop{1000.0, 0.0, false};
        bool moving = true;
        int steps = 0;
        while (moving && steps < 100000) {
            moving = object_drop_step(drop, 1.0 / 60.0, 1200.0, 0.0, 0.4);
            ++steps;
        }
        require(!moving && drop.resting, "Drop settles");
        require(std::abs(drop.z) < 1e-6, "Drop rests on the floor");
        require(steps > 10 && steps < 100000, "Drop took a finite number of steps");
        // Resting state is idempotent.
        require(!object_drop_step(drop, 1.0 / 60.0, 1200.0, 0.0, 0.4), "Resting drop does not move");
        // A huge dt cannot tunnel far below the floor.
        DropState fast{100.0, -5000.0, false};
        object_drop_step(fast, 10.0, 1200.0, 0.0, 0.5);
        require(fast.z >= 0.0, "Clamped dt prevents tunneling below the floor");
        // Zero restitution stops on first contact.
        DropState flat{100.0, 0.0, false};
        object_drop_step(flat, 1.0 / 60.0, 1200.0, 0.0, 0.0);
        for (int i = 0; i < 100000 && !flat.resting; ++i)
            object_drop_step(flat, 1.0 / 60.0, 1200.0, 0.0, 0.0);
        require(flat.resting && flat.velocity == 0, "Zero restitution settles immediately");
        // Non-finite inputs are rejected.
        DropState nonfinite_drop{0, 0, false};
        require(!object_drop_step(nonfinite_drop, std::numeric_limits<double>::quiet_NaN(), 1200, 0,
                                  0.4),
                "Nonfinite dt rejected");

        std::cout << "Object picker tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
