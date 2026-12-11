#pragma once
// Camera-preview PiP (B-16): the lock-free handoff between the overlay's
// Present thread (which schedules captures) and the game's view callback
// (which renders the preview camera for the hidden frames of a burst).
//
// Present publishes the preview target and its burst id; the view callback
// reads it, renders that camera into the engine's view setup only, and
// reports back which burst it rendered and how many PiP / main frames it
// produced. Nothing here touches the engine, a cvar or the GPU.

#include "dolly_camera_pip.hpp"
#include "dolly_path.hpp"

#include <cstdint>

namespace dolly::camera_pip {

struct PipCameraTarget {
    CameraPose pose{};        // the preview camera (framing channel in pose[6])
    double lens_scale = 0.0;  // captured lens (0: the pinned main lens)
    double time = 0.0;        // shot time the camera was evaluated at (cinema shake / look-at)
    bool apply_cinema = false; // shape with the shot's Look-At / Shake / Rack Focus
    std::uint32_t burst_id = 0;
};

// ---- Present thread ----
// The view callback renders `target` from its next view until clear_target().
void publish_target(const PipCameraTarget& target) noexcept;
void clear_target() noexcept;
// Whether the PiP window is open (the viewer worker polls faster then).
void set_open(bool open) noexcept;
bool is_open() noexcept;
// A resize or device loss dropped the burst: the view callback must also
// drop its exposure hold on its next view.
void note_abort() noexcept;

// ---- view callback (game thread) ----
// The active target, if Present asked for the PiP camera.
bool override_target(PipCameraTarget& out) noexcept;
// Every manual-camera view reports whether it rendered the PiP camera.
void note_view(bool pip, std::uint32_t burst_id) noexcept;
// The pinned main lens the view callback re-fits framing against.
void publish_lens_basis(double pinned_fov, double pinned_aspect, bool aspect_channel) noexcept;
// The horizontal FOV the last PiP view rendered.
void publish_rendered_fov(double fov) noexcept;
// Every main manual view: what produced its pose (Anim Camera Lock's camera
// path before cinema shaping, or not locked), for the same-view mirror test.
void publish_main_source(const MainViewSource& source) noexcept;
bool take_abort() noexcept;

// ---- either thread ----
std::uint32_t rendered_burst() noexcept;
std::uint64_t rendered_frames() noexcept;
std::uint64_t main_frames() noexcept;
bool lens_basis(double& pinned_fov, double& pinned_aspect, bool& aspect_channel) noexcept;
double rendered_fov() noexcept;
MainViewSource main_source() noexcept;

} // namespace dolly::camera_pip
