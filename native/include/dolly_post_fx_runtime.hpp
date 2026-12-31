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
struct ID3D11ShaderResourceView;
struct ID3D11Texture2D;

namespace post_fx {
struct Settings;
struct OpticsSettings;
}

namespace optical_dof {
struct Settings;
struct KeyframeTrack;
}

namespace dolly::depth {
struct SceneFrame;
}

namespace dolly::post_fx_runtime {

void poll_editor_block(const unsigned char* memory) noexcept;

void publish_view(float horizontal_fov_deg, double shot_phase, bool paused,
                  double replay_time = -1.0, double dof_time_s = -1.0) noexcept;

void publish_rack_focus(double distance, bool active) noexcept;

bool wants_render() noexcept;
bool wants_pre_tonemap() noexcept;
bool wants_optical_dof() noexcept;
bool wants_scene_depth() noexcept;

// Present thread, inside a device-state scope BEFORE weather_runtime::render()
// when Optical DOF is active. Returns the RGBA16F scene-linear Optical DOF SRV
// (owned by the runtime engine) or nullptr if inactive/unavailable.
ID3D11ShaderResourceView* render_optical_dof(ID3D11Device* device, ID3D11DeviceContext* context,
                                             ID3D11ShaderResourceView* linear_hdr_srv,
                                             std::uint32_t hdr_w, std::uint32_t hdr_h,
                                             const depth::SceneFrame* scene_sample) noexcept;

// Present thread, inside a device-state scope BEFORE weather_runtime::render()
// when Pre-Tonemap Post-FX (or Optical DOF) is active. Returns true if the
// linear HDR pass rendered and replaced the backbuffer so the post-weather SDR
// pass should not run a second time.
bool render_pre_tonemap(ID3D11Device* device, ID3D11DeviceContext* context,
                        ID3D11RenderTargetView* target,
                        ID3D11ShaderResourceView* linear_hdr_srv,
                        std::uint32_t hdr_w, std::uint32_t hdr_h,
                        bool layered_export = false, bool is_pip_capture = false,
                        float fov_override = 0.0f, bool force_optical_dof = false) noexcept;

// Present thread, inside a device-state scope after lens rain and before
// ReShade and capture. Draws only where video::post_fx_allowed() (the live
// view, Color, and World without the clean plate). `layered_export` is true
// while an export also records extra layers or depth: the lens warp is skipped
// so the Color take stays aligned with them.
// `is_pip_capture`: a camera-preview PiP frame (B-16): the film grain holds its
// live frame counter (no extra step) and a `fov_override` above 1 degree is
// the preview camera's horizontal FOV for the lens warp.
void render(ID3D11Device* device, ID3D11DeviceContext* context, ID3D11RenderTargetView* target,
            bool layered_export = false, bool is_pip_capture = false, float fov_override = 0.0f,
            const depth::SceneFrame* scene_sample = nullptr, bool skip_composite = false) noexcept;

void render_viewfinder(ID3D11Device* device, ID3D11DeviceContext* context,
                       ID3D11RenderTargetView* target,
                       const depth::SceneFrame* scene_sample = nullptr) noexcept;

std::uint32_t settings_generation() noexcept;

// Present thread, the recorder's resolve hook (video::set_resolve_hook): draws
// only the film grain once on a resolved motion-blur frame (B-18), seeded by
// the take's output frame. While a take accumulates sub-frames, render() leaves
// grain out so it is never averaged away. A no-op where Post-FX is not allowed
// or grain is off.
void render_resolved(ID3D11Device* device, ID3D11DeviceContext* context,
                     ID3D11Texture2D* resolved, double phase, std::uint64_t output_frame) noexcept;

// Present thread: upload/return the active 3D LUT SRV + domain for CustomLut ODT resolve.
bool active_lut_srv(ID3D11Device* device, ID3D11ShaderResourceView*& out_srv,
                    std::uint32_t& out_size, float out_min[3], float out_max[3]) noexcept;

bool panel_settings(::post_fx::Settings& out) noexcept;
bool panel_optics(::post_fx::OpticsSettings& out) noexcept;
bool panel_optical_dof(::optical_dof::Settings& out) noexcept;
bool panel_optical_dof_keyframes(::optical_dof::KeyframeTrack& out) noexcept;
bool live_rack_focus_distance(float& out_dist) noexcept;

bool lut_error(char* out, std::size_t size) noexcept;

void release() noexcept;

}
