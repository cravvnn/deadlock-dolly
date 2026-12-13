#pragma once
// Live Post-FX in the game overlay: the editor's DLYPFX01 block, the rendered
// view, and the per-Present grade that draws right after lens rain.
//
// Threads: the bridge worker polls the editor block and builds the LUT (a
// built-in preset or the user's `.cube`, read from disk only here, never on
// Present); the game's view thread publishes the rendered FOV and shot clock;
// the game's Present thread draws. Every entry point is noexcept and costs
// nothing while every effect is off.

#include <cstddef>
#include <cstdint>

struct ID3D11Device;
struct ID3D11DeviceContext;
struct ID3D11RenderTargetView;
struct ID3D11Texture2D;

namespace post_fx {
struct Settings;
}

namespace dolly::post_fx_runtime {

// Bridge worker: accept a newly published Post-FX block from the shared mapping
// and, when the LUT choice changed, build its table off the Present thread.
void poll_editor_block(const unsigned char* memory) noexcept;

// View thread: the rendered horizontal FOV (degrees) for the lens warp, the
// authored shot time while a shot plays (negative otherwise) and whether the
// replay is paused. `replay_time` is the replay / Stage clock; grain advances
// with the shot clock during exports (so every render of a shot gets the same
// grain) and with the replay clock live, and holds while paused.
void publish_view(float horizontal_fov_deg, double shot_phase, bool paused,
                  double replay_time = -1.0) noexcept;

// Present thread: whether the grade has anything to draw this frame. While
// every effect is off it counts idle frames and drops the render targets after
// 120 of them; it never touches the device otherwise.
bool wants_render() noexcept;

// Present thread, inside a device-state scope after lens rain and before
// ReShade and capture. Draws only where video::post_fx_allowed() (the live
// view, Color, and World without the clean plate). `layered_export` is true
// while an export also records extra layers or depth: the lens warp is skipped
// so the Color take stays aligned with them.
// `is_pip_capture`: a camera-preview PiP frame (B-16): the film grain holds its
// live frame counter (no extra step) and a `fov_override` above 1 degree is
// the preview camera's horizontal FOV for the lens warp.
void render(ID3D11Device* device, ID3D11DeviceContext* context, ID3D11RenderTargetView* target,
            bool layered_export = false, bool is_pip_capture = false,
            float fov_override = 0.0f) noexcept;

// Present thread, strictly AFTER video capture and cut thumbnails: draws the
// non-recorded Live Focus Peaking & Zebra viewfinder overlay (L3-04).
void render_viewfinder(ID3D11Device* device, ID3D11DeviceContext* context,
                       ID3D11RenderTargetView* target) noexcept;

// Present thread: changes whenever the editor publishes new Post-FX settings.
std::uint32_t settings_generation() noexcept;

// Present thread, the recorder's resolve hook (video::set_resolve_hook): draws
// only the film grain once on a resolved motion-blur frame (B-18), seeded by
// the take's output frame. While a take accumulates sub-frames, render() leaves
// grain out so it is never averaged away. A no-op where Post-FX is not allowed
// or grain is off.
void render_resolved(ID3D11Device* device, ID3D11DeviceContext* context,
                     ID3D11Texture2D* resolved, double phase, std::uint64_t output_frame) noexcept;

// The shot's Post-FX as last published by the editor, for the in-game Look
// drawer. False before the editor has published any.
bool panel_settings(::post_fx::Settings& out) noexcept;

// The custom LUT's load error for the drawer, copied NUL-terminated into `out`.
// False (and `out` empty) when it loaded or no custom LUT is chosen.
bool lut_error(char* out, std::size_t size) noexcept;

// Present thread: drop every GPU resource (device loss, resize, shutdown).
void release() noexcept;

} // namespace dolly::post_fx_runtime
