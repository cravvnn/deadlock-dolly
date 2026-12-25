#pragma once
// Optical Sub-Frame Sampling, Thin-Lens Principal-Point Shear, Off-Axis
// Frustum Tiling, and PerViewConstantBuffer_t Shadow Patching (Drop 3: C2-1 + C2-2).
//
// Deliberately outside `namespace dolly` to avoid bridge_win.cpp anonymous-namespace
// ambiguity under MSVC.

#include "dolly_optical_still_wire.hpp"

#include <cstddef>
#include <cstdint>

struct ID3D11DeviceContext;
struct ID3D11Resource;

namespace optical_sampler {

struct Sample3D {
    float t = 0.5f;   // Stratified shutter time in [0, 1)
    float u = 0.0f;   // Normalized aperture horizontal offset in [-1, 1]
    float v = 0.0f;   // Normalized aperture vertical offset in [-1, 1]
    float jx = 0.0f;  // Sub-pixel horizontal jitter in [-0.5, 0.5] px
    float jy = 0.0f;  // Sub-pixel vertical jitter in [-0.5, 0.5] px
    bool is_sharp = false;
};

struct FrustumTransform {
    float scale_x = 1.0f;
    float scale_y = 1.0f;
    float offset_x = 0.0f;
    float offset_y = 0.0f;
};

struct ActiveFrameParams {
    bool active = false;
    bool tiled = false;
    bool preserve_shear = false;
    bool suppress_post_dof = false;
    bool suppress_post_fx = false;
    bool freeze_weather = false;
    bool is_sharp_subframe = true;
    // World-space origin shift applied in on_view (Source units along camera right/up).
    float origin_right_shift = 0.0f;
    float origin_up_shift = 0.0f;
    float focus_distance = 0.0f;
    float fov_overscan = 1.0f;
    // Projection matrix patch applied to PerViewConstantBuffer_t on Unmap/UpdateSubresource.
    float proj_scale_x = 1.0f;
    float proj_scale_y = 1.0f;
    float proj_offset_x = 0.0f;
    float proj_offset_y = 0.0f;
    // Principal-point shear due to aperture shift & sub-pixel jitter (multiplied by s_w).
    // Applied as: P'[0][2] = S_x * P[0][2] + s_w * (O_x + shear_x),
    //             P'[1][2] = S_y * P[1][2] + s_w * (O_y + shear_y).
    float aperture_shear_x = 0.0f;
    float aperture_shear_y = 0.0f;
    float jitter_px_x = 0.0f;
    float jitter_px_y = 0.0f;
    // Tile global coordinates for tile-invariant weather/precip/atmosphere shaders.
    float tile_origin_px[2]{0.0f, 0.0f};
    float tile_size_px[2]{0.0f, 0.0f};
    float full_size_px[2]{0.0f, 0.0f};
};

// Pure deterministic quasi-Monte Carlo samplers (CPU-testable with zero D3D dependency).
float halton(std::uint32_t index, std::uint32_t base) noexcept;
std::uint32_t owen_scramble_u32(std::uint32_t x, std::uint32_t seed) noexcept;
float sobol_owen(std::uint32_t index, std::uint32_t dim, std::uint32_t seed) noexcept;
void concentric_polygon_disk(float u1, float u2, std::uint32_t blades, float rotation_deg,
                             float anamorphic_squeeze, float& out_u, float& out_v) noexcept;
Sample3D evaluate_sample(const optical_still_wire::Config& cfg, std::uint32_t sample_idx) noexcept;
float world_aperture_radius(float focal_length_mm, float fstop, float world_scale) noexcept;
FrustumTransform compute_tile_frustum(float full_w, float full_h, float x0, float y0, float x1,
                                      float y1, float pad_l, float pad_r, float pad_t,
                                      float pad_b) noexcept;

// Compute active per-frame camera + projection shear parameters from wire config.
ActiveFrameParams build_frame_params(const optical_still_wire::Config& cfg,
                                     std::uint32_t sample_idx, float fov_x_deg,
                                     float aspect) noexcept;

// Inspect and patch a CPU copy of PerViewConstantBuffer_t in place.
// Fail-closed: verifies viewport, affine V, perspective P, and (for viewProj at
// +0..63) checks that cbv[0..63] matches mul(P, transpose(V)) before overwriting!
// Returns true iff a matching PerViewConstantBuffer_t was patched.
bool patch_per_view_cbv(void* cbv_bytes, std::size_t size,
                        const ActiveFrameParams& params) noexcept;

// Runtime global state shared between media_worker, bridge_win, depth_hooks,
// weather_runtime, and overlay_win.
void publish_config(const optical_still_wire::Config& cfg) noexcept;
void clear_config() noexcept;
optical_still_wire::Config current_config() noexcept;
void set_runtime_sample(std::uint32_t sample_idx, float fov_x_deg, float aspect) noexcept;
ActiveFrameParams active_frame_params() noexcept;
bool cbv_patch_armed() noexcept;
bool off_axis_shear_active() noexcept;
void tile_global_info(float out_xywh[4]) noexcept;

// Shadow-buffer CBV intercept hooks invoked by dolly_depth_hooks_win.cpp:
//  - on_map_discard(): replaces write-combined GPU pointer with CPU shadow buffer
//    so Unmap NEVER reads write-combined memory!
//  - on_unmap(): patches CPU shadow buffer if it matches PerViewConstantBuffer_t,
//    copies once into the real mapped GPU pointer, then lets original Unmap run.
//  - on_update_subresource(): patches a stack/scratch copy before forwarding.
void* on_map_discard(ID3D11DeviceContext* ctx, ID3D11Resource* res, unsigned sub,
                     void* gpu_ptr, std::size_t byte_width) noexcept;
void on_unmap(ID3D11DeviceContext* ctx, ID3D11Resource* res, unsigned sub) noexcept;
const void* on_update_subresource(ID3D11Resource* res, const void* src,
                                  std::size_t byte_width, void* scratch,
                                  std::size_t scratch_bytes) noexcept;
std::uint64_t patched_cbv_count() noexcept;
void reset_stats() noexcept;

}  // namespace optical_sampler
