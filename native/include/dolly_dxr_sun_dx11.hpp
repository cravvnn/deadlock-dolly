#pragma once
// C8-3 Opt-In DXR 1.1 Differential Sun Visibility & Adjustable Sun Shadows Renderer.
//
// Selects the best available backend automatically:
//   * BackendKind::Dxr11: Zero-readback DX11<->DX12 shared-texture + shared-fence
//     SM 6.5 RayQuery inline raytracing against submitted scene BLAS/TLAS geometry
//     (strictly gated on non-Wine Windows + D3D12_RAYTRACING_TIER_1_1).
//   * BackendKind::DepthRaymarch: World-space depth sun raymarch + bilateral denoise
//     fallback that runs on every DX11 GPU and WARP without requiring DXR hardware.

#include "dolly_depth_scene.hpp"
#include "dolly_dxr_sun_wire.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>

struct ID3D11Device;
struct ID3D11DeviceContext;
struct ID3D11RenderTargetView;
struct ID3D11ShaderResourceView;
struct ID3D11Texture2D;

namespace dolly::dxr_sun_dx11 {

enum class BackendKind : std::uint32_t {
    Off = 0,
    DepthRaymarch = 1,
    Dxr11 = 2,
};

struct BackendStatus {
    BackendKind backend = BackendKind::Off;
    double last_ms = 0.0;
    bool dxr_supported = false;
    bool wine_detected = false;
    bool has_geometry = false;
    std::uint32_t triangle_count = 0;
    char adapter_name[128]{};
    char last_error[128]{};
};

void update_config(const dxr_sun_wire::Config& config) noexcept;
void clear() noexcept;

bool wants_render() noexcept;
bool wants_hero_matte() noexcept;
BackendStatus backend_status() noexcept;

// Submit world-space triangle mesh geometry (float3 positions + uint32 indices)
// used to construct the DXR 1.1 BLAS/TLAS when running on DXR Tier 1.1 hardware.
bool submit_proxy_geometry(const float* positions_xyz, std::uint32_t vertex_count,
                           const std::uint32_t* indices, std::uint32_t index_count) noexcept;
void clear_proxy_geometry() noexcept;

// Live overlay pass: resolves camera matrices from SceneFrame on GPU (or optional
// overrides when DXR 1.1 is active), computes differential sun visibility, and
// modulates `target`.
bool render(ID3D11Device* device, ID3D11DeviceContext* ctx,
            ID3D11RenderTargetView* target, const depth::SceneFrame* frame,
            std::uint32_t frame_index,
            const float* explicit_inv_view_proj = nullptr,
            const float* explicit_cam_pos = nullptr,
            ID3D11ShaderResourceView* hero_matte_srv = nullptr,
            std::uint32_t matte_w = 0, std::uint32_t matte_h = 0) noexcept;

// Direct test/offline entry point accepting explicit depth SRV & camera matrices
// (supports both WARP DX11 depth raymarch and live hardware DXR 1.1 interop).
bool render_explicit(ID3D11Device* device, ID3D11DeviceContext* ctx,
                     ID3D11RenderTargetView* target, ID3D11ShaderResourceView* depth_srv,
                     std::uint32_t width, std::uint32_t height,
                     const float inv_view_proj[16], const float cam_pos[3], bool reverse_z,
                     const dxr_sun_wire::Config& config, std::uint32_t frame_index,
                     const float* view_proj = nullptr,
                     ID3D11ShaderResourceView* hero_matte_srv = nullptr,
                     std::uint32_t matte_w = 0, std::uint32_t matte_h = 0) noexcept;

void release_gpu() noexcept;

namespace detail {

// Internal dynamic-loaded D3D12 / DXR 1.1 bridge owned by dolly_dxr_sun_dx11.cpp.
class Dxr11Bridge {
public:
    Dxr11Bridge();
    ~Dxr11Bridge();
    Dxr11Bridge(const Dxr11Bridge&) = delete;
    Dxr11Bridge& operator=(const Dxr11Bridge&) = delete;

    bool ensure_ready(ID3D11Device* d11_dev, std::uint32_t width, std::uint32_t height) noexcept;
    bool upload_geometry(const float* positions_xyz, std::uint32_t vertex_count,
                         const std::uint32_t* indices, std::uint32_t index_count) noexcept;
    void clear_geometry() noexcept;

    ID3D11Texture2D* shared_depth_d11() const noexcept;
    ID3D11RenderTargetView* shared_depth_rtv_d11() const noexcept;
    ID3D11ShaderResourceView* shared_vis_srv_d11() const noexcept;

    // Synchronizes DX11 depth write -> DX12 RayQuery dispatch -> DX11 vis read via shared fence.
    bool dispatch_rays(ID3D11DeviceContext* d11_ctx, const float inv_view_proj[16],
                       const dxr_sun_wire::Config& cfg, bool reverse_z,
                       std::uint32_t frame_index) noexcept;

    bool dxr_supported() const noexcept;
    bool wine_detected() const noexcept;
    bool has_geometry() const noexcept;
    std::uint32_t triangle_count() const noexcept;
    double last_dxr_ms() const noexcept;
    const char* adapter_name() const noexcept;
    const char* last_error() const noexcept;
    void release_gpu() noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace detail

}  // namespace dolly::dxr_sun_dx11
