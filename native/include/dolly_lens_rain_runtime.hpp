#pragma once
// Live lens rain in the game overlay: the editor's lens rain block, the rendered
// camera, and the per-Present lens pass that draws right after the weather.
//
// Threads: the bridge worker polls the editor block, the game's view thread publishes
// the replay clock and the rendered camera, and the game's Present thread simulates
// and draws. Every entry point is noexcept and does nothing while lens rain is off.

#include <cstdint>

struct ID3D11Device;
struct ID3D11DeviceContext;
struct ID3D11RenderTargetView;

namespace lens_rain {
struct Controls;
}

namespace dolly::lens_rain_runtime {

// Bridge worker: accept a newly published lens rain block from the shared mapping.
void poll_editor_block(const unsigned char* memory) noexcept;

// View thread: the replay clock and the camera this view rendered. `angles` are the
// game's pitch, yaw and roll in degrees. `shot_phase` is the authored shot time while a
// shot plays (negative otherwise): each playback restarts the lens at its first frame,
// so every render of a shot sees the same drops. The picture fills the back buffer
// (Dolly's framing control zooms the view; it never letterboxes). `velocity` (world
// units per second) and `angular_velocity` (pitch, yaw, roll degrees per second) are
// the authored camera's motion at this frame, measured on its path at (t - step, t);
// null (live free flight) lets the lens measure the bounded pose delta itself. They
// matter only with a Motion reaction above 0.
void publish_view(double replay_time, bool seeking, const float position[3], const float angles[3],
                  double shot_phase, const float* velocity = nullptr,
                  const float* angular_velocity = nullptr) noexcept;

// Any thread: the shot's Wet ground (0..1) from the lens rain block's ABI 2 extras,
// 0 when unpublished or off. The weather's env pass reads it every frame.
float wet_ground() noexcept;

// Present thread: whether the lens pass has anything to do this frame (lens rain on,
// or drops left to clear after it was turned off).
bool wants_render() noexcept;

// Present thread, inside a device-state scope after the weather pass and before
// ReShade and capture. Draws only for the Color and World plates (and outside a
// recording), using the weather's rain, wind and cover at the camera.
// `is_pip_capture`: a camera-preview PiP frame (B-16) composites the drops as
// they are, without advancing the drop simulation or its shot-start memory,
// so the preview camera never injects a fake camera jump into the lens.
void render(ID3D11Device* device, ID3D11DeviceContext* context,
            ID3D11RenderTargetView* target, bool is_pip_capture = false) noexcept;

// Present thread: changes whenever the editor publishes new lens rain settings
// (the camera-preview PiP recaptures on a change).
std::uint32_t settings_generation() noexcept;

// The shot's lens rain as last published by the editor, for the in-game Scene drawer.
// False before the editor has published any.
bool panel_settings(lens_rain::Controls& out) noexcept;

// Present thread: drop every GPU resource and the lens state (device loss, resize).
void release() noexcept;

} // namespace dolly::lens_rain_runtime
