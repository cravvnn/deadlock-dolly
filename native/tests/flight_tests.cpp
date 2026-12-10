#include "dolly_flight.hpp"
#include "dolly_editor.hpp"
#include <limits>
#include <stdexcept>
#include <cmath>
#include <iostream>
using namespace dolly;
static void require(bool condition) {
    if (!condition)
        throw std::runtime_error("Native flight integration invariant failed");
}
static bool near_value(double a, double b) {
    return std::abs(a - b) < 1e-7;
}
int main() {
    EditorCameraList cameras{};
    std::memcpy(cameras.magic, "DLYCAMS1", 8);
    cameras.abi = 1;
    cameras.revision = 7;
    cameras.total = 40;
    cameras.first = 32;
    cameras.count = 8;
    cameras.flags = 3;
    for (unsigned i = 0; i < cameras.count; ++i)
        cameras.rows[i] = {double(i + 32), 16.0 / 9, 0, 0, 0};
    require(valid_editor_camera_list(cameras));
    require(valid_editor_camera_action(cameras, EditorAction::DeleteCamera, 39, 7));
    require(!valid_editor_camera_action(cameras, EditorAction::DeleteCamera, 39, 6));
    require(!valid_editor_camera_action(cameras, EditorAction::DeleteCamera, 31, 7));
    require(!valid_editor_camera_action(cameras, EditorAction::DeleteCamera, 40, 7));
    require(!valid_editor_camera_action(cameras, EditorAction::DeleteCamera, 32.5, 7));
    CameraPose position_request{7, 2, 1234.125, 32, 0, 0, 0};
    require(valid_editor_position_action(cameras, 32, position_request));
    position_request[0]=6; require(!valid_editor_position_action(cameras,32,position_request));
    position_request[0]=7;position_request[1]=.5;
    require(!valid_editor_position_action(cameras,32,position_request));
    position_request[1]=3; require(!valid_editor_position_action(cameras,32,position_request));
    position_request[1]=0;position_request[2]=1e8+1;
    require(!valid_editor_position_action(cameras,32,position_request));
    position_request[2]=0;position_request[3]=33;
    require(!valid_editor_position_action(cameras,32,position_request));
    position_request[3]=32;cameras.rows[0].source=1;
    require(!valid_editor_position_action(cameras,32,position_request));
    cameras.rows[0].source=0;position_request[2]=std::numeric_limits<double>::quiet_NaN();
    require(!valid_editor_position_action(cameras,32,position_request));
    require(valid_editor_camera_action(cameras, EditorAction::CameraPage, 0, 7));
    require(!valid_editor_camera_action(cameras, EditorAction::CameraPage, 40, 7));
    require(valid_editor_camera_action(cameras, EditorAction::UndoShot, 0, 7));
    require(valid_editor_camera_action(cameras, EditorAction::RedoShot, 0, 7));
    cameras.flags = 0;
    require(!valid_editor_camera_action(cameras, EditorAction::UndoShot, 0, 7));
    require(!valid_editor_camera_action(cameras, EditorAction::RedoShot, 0, 7));
    cameras.rows[1].time = cameras.rows[0].time;
    require(!valid_editor_camera_list(cameras));
    cameras.rows[1].time = 33;
    cameras.rows[0].aspect = std::numeric_limits<double>::quiet_NaN();
    require(!valid_editor_camera_list(cameras));
    CameraPose start = {100, 200, 300, 0, 0, 0, 16.0 / 9};
    FlightInput input{};
    input.forward = 1;
    CameraPose at60 = start, at120 = start;
    for (int i = 0; i < 60; ++i)
        integrate_flight(at60, input, 1.0 / 60, 400, .08);
    for (int i = 0; i < 120; ++i)
        integrate_flight(at120, input, 1.0 / 120, 400, .08);
    require(near_value(at60[0], 500));
    for (int i = 0; i < 7; ++i)
        require(near_value(at60[i], at120[i]));
    // World Z is up; right is -Y at yaw0, +X at yaw90.
    CameraPose right = start;
    input = {};
    input.right = 1;
    integrate_flight(right, input, .025, 400, .08);
    require(near_value(right[1], 190));
    right = start;
    right[4] = 90;
    integrate_flight(right, input, .025, 400, .08);
    require(near_value(right[0], 110));
    CameraPose rise = start;
    input = {};
    input.up = 1;
    integrate_flight(rise, input, .025, 400, .08);
    require(near_value(rise[2], 310));
    // Diagonal travel has the same speed; mouse sensitivity is independent of dt.
    CameraPose diagonal = start;
    input.forward = 1;
    integrate_flight(diagonal, input, .025, 400, .08);
    double distance = std::hypot(diagonal[0] - 100, diagonal[2] - 300);
    require(near_value(distance, 10));
    input = {};
    input.mouse_x = 10;
    input.mouse_y = 20;
    CameraPose mouseA = start, mouseB = start;
    integrate_flight(mouseA, input, .01, 400, .08);
    integrate_flight(mouseB, input, .02, 400, .08);
    require(near_value(mouseA[3], 1.6) && near_value(mouseA[4], -.8));
    require(near_value(mouseA[3], mouseB[3]) && near_value(mouseA[4], mouseB[4]));
    CameraPose inverted = start;
    integrate_flight(inverted, input, .01, 400, .08, true);
    require(near_value(inverted[3], -1.6));
    // A suspend/refocus backlog is discarded, and pitching cannot cross poles.
    CameraPose stalled = start;
    input.forward = 1;
    integrate_flight(stalled, input, 4, 400, .08);
    require(stalled == start);
    input = {};
    input.mouse_y = 100000;
    integrate_flight(stalled, input, .01, 400, .08);
    require(near_value(stalled[3], 89.9));
    // A pitch the game reports just under 360 is a view slightly above level,
    // not one past straight down.
    CameraPose wrapped = start;
    wrapped[3] = 435.1;
    input = {};
    integrate_flight(wrapped, input, .01, 400, .08);
    require(near_value(wrapped[3], 75.1));
    input.mouse_y = -100;
    integrate_flight(wrapped, input, .01, 400, .08);
    require(near_value(wrapped[3], 67.1));
    require(near_value(flight_pitch(359.3), -.7) && near_value(flight_pitch(95), 89.9) &&
            near_value(flight_pitch(-95), -89.9));
    // A game cinematic zooms the rendered view to a fraction of a degree. The
    // camera keeps the last usable game value; only a non-finite one is refused.
    float kept = 90.0f;
    require(steady_game_fov(65.05f, kept) == 65.05f && kept == 65.05f);
    require(steady_game_fov(2.02f, kept) == 2.02f && kept == 2.02f);
    require(steady_game_fov(0.18f, kept) == 2.02f && kept == 2.02f);
    require(steady_game_fov(0.0f, kept) == 2.02f && steady_game_fov(-4.0f, kept) == 2.02f);
    require(steady_game_fov(179.0f, kept) == 2.02f && steady_game_fov(1.0f, kept) == 2.02f);
    require(std::isnan(steady_game_fov(std::numeric_limits<float>::quiet_NaN(), kept)));
    require(std::isinf(steady_game_fov(std::numeric_limits<float>::infinity(), kept)));
    require(kept == 2.02f && steady_game_fov(70.0f, kept) == 70.0f);
    float fresh = 90.0f;
    require(steady_game_fov(0.18f, fresh) == 90.0f);
    // Projection and authored bank are not silently changed by translation.
    require(near_value(at60[5], start[5]) && near_value(at60[6], start[6]));
    // F8 middle-mouse orbit / pan / dolly around a pivot.
    {
        const auto local = [](const CameraPose& pose, const double pivot[3], double out[3]) {
            constexpr double rad = 3.14159265358979323846 / 180;
            const double sp = std::sin(pose[3] * rad), cp = std::cos(pose[3] * rad);
            const double sy = std::sin(pose[4] * rad), cy = std::cos(pose[4] * rad);
            const double f[3] = {cp * cy, cp * sy, -sp}, r[3] = {sy, -cy, 0},
                         u[3] = {sp * cy, sp * sy, cp};
            const double o[3] = {pivot[0] - pose[0], pivot[1] - pose[1], pivot[2] - pose[2]};
            out[0] = o[0] * f[0] + o[1] * f[1] + o[2] * f[2];
            out[1] = o[0] * r[0] + o[1] * r[1] + o[2] * r[2];
            out[2] = o[0] * u[0] + o[1] * u[1] + o[2] * u[2];
        };
        const auto distance = [](const CameraPose& pose, const double pivot[3]) {
            return std::sqrt((pose[0] - pivot[0]) * (pose[0] - pivot[0]) +
                             (pose[1] - pivot[1]) * (pose[1] - pivot[1]) +
                             (pose[2] - pivot[2]) * (pose[2] - pivot[2]));
        };
        const double pivot[3] = {100, 50, 40};
        // Camera 200 u back from the pivot, looking at it, slightly off-centre.
        CameraPose camera{-100, 50, 90, 14, 3, 7, 1.25};
        double before[3]{}, after[3]{};
        local(camera, pivot, before);
        const double arm = distance(camera, pivot);
        OrbitStep turn{};
        std::copy(pivot, pivot + 3, turn.pivot);
        turn.has_pivot = true;
        turn.yaw = 37;
        turn.pitch = 11;
        CameraPose orbited = camera;
        require(orbit_apply(orbited, turn));
        local(orbited, pivot, after);
        // Rigid orbit: the arm length and the pivot's place in view never move,
        // and roll and framing are untouched.
        require(std::abs(distance(orbited, pivot) - arm) < 1e-7);
        for (int axis = 0; axis < 3; ++axis)
            require(std::abs(after[axis] - before[axis]) < 1e-7);
        require(near_value(orbited[3], 25) && near_value(orbited[4], 40) &&
                near_value(orbited[5], 7) && near_value(orbited[6], 1.25));
        // A full turn in small steps comes back to the start.
        CameraPose around = camera;
        OrbitStep slice = turn;
        slice.pitch = 0;
        slice.yaw = 360.0 / 72;
        for (int step = 0; step < 72; ++step)
            require(orbit_apply(around, slice));
        for (int axis = 0; axis < 5; ++axis)
            require(std::abs(std::remainder(around[std::size_t(axis)] - camera[std::size_t(axis)],
                                            axis >= 3 ? 360.0 : 1e9)) < 1e-6);
        // Elevation stops at +/-82 and never flips; a pose already past the
        // limit does not jump back.
        OrbitStep over = turn;
        over.yaw = 0;
        over.pitch = 500;
        CameraPose high = camera;
        require(orbit_apply(high, over) && near_value(high[3], kOrbitPitchLimit));
        require(std::abs(distance(high, pivot) - arm) < 1e-7);
        over.pitch = -500;
        require(orbit_apply(high, over) && near_value(high[3], -kOrbitPitchLimit));
        require(near_value(orbit_pitch(86, 2), 86) && near_value(orbit_pitch(86, -2), 84) &&
                near_value(orbit_pitch(80, 5), 82) && near_value(orbit_pitch(-80, -5), -82));
        // Aim eases the view onto the pivot; aim 1 centres it exactly.
        OrbitStep aim{};
        std::copy(pivot, pivot + 3, aim.pivot);
        aim.has_pivot = true;
        aim.aim = 1;
        CameraPose centred = camera;
        require(orbit_apply(centred, aim));
        local(centred, pivot, after);
        require(std::abs(after[1]) < 1e-6 && std::abs(after[2]) < 1e-6 && after[0] > 0);
        require(near_value(centred[0], camera[0]) && near_value(centred[5], camera[5]));
        aim.aim = .5;
        CameraPose half = camera;
        require(orbit_apply(half, aim));
        require(half[3] > std::min(camera[3], centred[3]) - 1e-9 &&
                half[3] < std::max(camera[3], centred[3]) + 1e-9);
        // Dolly along the arm, clamped to 24 .. 2048 u, pivot still in place.
        OrbitStep zoom{};
        std::copy(pivot, pivot + 3, zoom.pivot);
        zoom.has_pivot = true;
        zoom.zoom = orbit_zoom_factor(1, 1);
        CameraPose closer = camera;
        require(orbit_apply(closer, zoom) && std::abs(distance(closer, pivot) - arm * .85) < 1e-6);
        local(closer, pivot, after);
        require(std::abs(after[1] / after[0] - before[1] / before[0]) < 1e-9);
        zoom.zoom = orbit_zoom_factor(40, 2.5);
        require(orbit_apply(closer, zoom) &&
                std::abs(distance(closer, pivot) - kOrbitMinDistance) < 1e-6);
        zoom.zoom = orbit_zoom_factor(-40, 2.5);
        require(orbit_apply(closer, zoom) &&
                std::abs(distance(closer, pivot) - kOrbitMaxDistance) < 1e-6);
        require(near_value(orbit_zoom_factor(1, .25), std::pow(.85, .25)) &&
                orbit_zoom_factor(std::numeric_limits<double>::quiet_NaN(), 1) == 1);
        // Grab-pan: dragging right moves the camera left (-right), dragging
        // down moves it up, by the pixel scale at the pivot's depth; angles stay.
        const double units = orbit_pan_units(200, 90, 1920);
        require(near_value(units, 2 * 200.0 / 1920));
        require(near_value(orbit_pan_units(1, 90, 1920), 2 * kOrbitMinDistance / 1920));
        CameraPose level{0, 0, 0, 0, 0, 0, 1};
        double pan[3]{};
        orbit_pan_vector(level, 10, 0, 1, pan);
        require(near_value(pan[1], 10) && near_value(pan[0], 0) && near_value(pan[2], 0));
        orbit_pan_vector(level, 0, 10, 1, pan);
        require(near_value(pan[2], 10));
        OrbitStep slide{};
        std::copy(pivot, pivot + 3, slide.pivot);
        slide.has_pivot = true;
        orbit_pan_vector(camera, 30, -12, units, slide.pan);
        CameraPose panned = camera;
        require(orbit_apply(panned, slide));
        for (int axis = 0; axis < 3; ++axis)
            require(near_value(panned[std::size_t(axis)], camera[std::size_t(axis)] + slide.pan[axis]));
        require(near_value(panned[3], camera[3]) && near_value(panned[4], camera[4]));
        // Merge: two unconsumed frames equal applying both, and the second
        // frame's pivot (already panned) is not panned twice.
        OrbitStep first = slide, second{};
        for (int axis = 0; axis < 3; ++axis)
            second.pivot[axis] = pivot[axis] + slide.pan[axis];
        second.has_pivot = true;
        second.yaw = 20;
        OrbitStep merged{};
        orbit_merge(merged, first);
        orbit_merge(merged, second);
        CameraPose one = camera, two = camera;
        require(orbit_apply(one, merged));
        require(orbit_apply(two, first) && orbit_apply(two, second));
        for (int axis = 0; axis < 5; ++axis)
            require(std::abs(one[std::size_t(axis)] - two[std::size_t(axis)]) < 1e-9);
        // A late pivot after a pure pan is rebased to the pan's start.
        OrbitStep late{};
        late.pan[0] = 5;
        orbit_merge(late, second);
        require(late.has_pivot && near_value(late.pivot[0], second.pivot[0] - 5) &&
                near_value(late.yaw, 20));
        // Bad steps leave the pose alone.
        OrbitStep broken = turn;
        broken.yaw = std::numeric_limits<double>::quiet_NaN();
        CameraPose untouched = camera;
        require(!orbit_apply(untouched, broken) && untouched == camera);
        broken = turn;
        broken.zoom = 0;
        require(!orbit_apply(untouched, broken) && untouched == camera);
        require(OrbitStep{}.empty() && !turn.empty());
    }
    {
        // editor_enqueue() rejects a pose on any action outside
        // editor_action_accepts_pose() before its own checks. Every action
        // the rail sends with a pose must stay admitted, or the request is
        // silently dropped (camera ease and the Anim clipboard once were).
        const EditorAction posed[] = {
            EditorAction::SetCameraEase, EditorAction::SceneAnimClipboard,
            EditorAction::SetFramingGuide, EditorAction::SetCameraLookAt,
            EditorAction::SetDofFocusTarget, EditorAction::SetCameraShake,
            EditorAction::SceneAnimTimeline, EditorAction::SceneAnimClip,
            EditorAction::SceneAnimPoseKey, EditorAction::SceneAnimMoveKey,
            EditorAction::SceneAnimFxAdd, EditorAction::SceneAnimFxEdit,
            EditorAction::SceneAnimCamera, EditorAction::SceneAnimCut,
            EditorAction::SceneSandboxAttach, EditorAction::SetFogColor,
            EditorAction::SetCameraTime, EditorAction::SetCameraRoll,
            EditorAction::UndoShot, EditorAction::RedoShot,
            EditorAction::SetCameraCurveValue, EditorAction::SetCameraPositionTangents,
            EditorAction::ClearCameraCurvePreview, EditorAction::PrepareCinematic,
            EditorAction::ObjectTransform, EditorAction::SceneSandboxRigPoseLib,
            EditorAction::SetPostFxToggle, EditorAction::SetPostFxScalar,
            EditorAction::SetFxHidden, EditorAction::SetFxSolo,
            EditorAction::SetLoopRange, EditorAction::SetDemoMarker,
            EditorAction::SceneAnimSpeed};
        for (EditorAction action : posed)
            require(editor_action_accepts_pose(action));
        // Plain value actions never take a pose.
        require(!editor_action_accepts_pose(EditorAction::PlayPause) &&
                !editor_action_accepts_pose(EditorAction::SetFogOpacity) &&
                !editor_action_accepts_pose(EditorAction::SetLensMotionReaction) &&
                !editor_action_accepts_pose(EditorAction::SetWetGround) &&
                !editor_action_accepts_pose(EditorAction::SceneAnimFxFavorite) &&
                !editor_action_accepts_pose(EditorAction::ReShade) &&
                !editor_action_accepts_pose(EditorAction::SetFxHideAll) &&
                !editor_action_accepts_pose(EditorAction::ResetFxFilter) &&
                !editor_action_accepts_pose(EditorAction::SetLoopIn) &&
                !editor_action_accepts_pose(EditorAction::ToggleLoopRegion) &&
                !editor_action_accepts_pose(EditorAction::RemoveDemoMarker) &&
                !editor_action_accepts_pose(EditorAction::DismissDemoResume));
    }
    std::cout << "Native flight integration tests passed.\n";
}
