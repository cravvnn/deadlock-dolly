#pragma once
// DX11 drawing for the Post-FX suite. One Renderer draws the shot's grade onto
// a presented back buffer, in this order (dolly/B-14 design):
//
//   scene copy (back buffer -> SRV)
//     A  bright prefilter           half res, 13 taps, soft knee
//     B  dual-Kawase bloom chain    1/4 .. 1/32 down, additive up to 1/4
//     C  anamorphic streak          quarter res, horizontal only
//     D  composite, full res:
//          1 lens warp (fisheye / panini, analytical auto-zoom)
//          2 anamorphic flare + lens dirt
//          3 vignette
//          4 film halation
//          5 3D LUT
//          6 grain
//
// Stages A..C run only when halation or the flare is on; with only the LUT,
// grain, vignette or warp on the suite is one full-screen pass. Nothing is
// drawn (no GPU work) when every effect is off. Every render target is made on
// first use and dropped after kIdleReclaimFrames frames with every effect off.
// The pass saves and restores every piece of context state it changes. Do not
// wrap this header in a namespace named `dolly`.

#include <d3d11.h>
#include <wrl/client.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

#include "dolly_cube_lut.hpp"
#include "dolly_post_fx_wire.hpp"
#include "dolly_wave2_wire.hpp"

namespace post_fx {

constexpr std::uint32_t kIdleReclaimFrames = 120;
constexpr std::uint32_t kDirtWidth = 1024, kDirtHeight = 576;
constexpr std::uint32_t kBloomLevels = 5; // 1/2 (prefilter), 1/4, 1/8, 1/16, 1/32

// A LUT ready for upload: half-float RGBA texels (red fastest) and its domain.
// Built off the Present thread and handed over by pointer; `id` changes with
// the content so the renderer re-uploads only when it must.
struct LutTexels {
    std::uint64_t id = 0;
    int size = 0;
    std::vector<std::uint16_t> rgba16f;
    float domain_min[3]{0.0f, 0.0f, 0.0f};
    float domain_max[3]{1.0f, 1.0f, 1.0f};
};
std::shared_ptr<const LutTexels> make_lut_texels(const CubeLut& lut, std::uint64_t id);

// The procedural lens dirt (soft discs in three size bands, some ringed, faint
// smears and fine specks), 0..255 per texel, deterministic for `seed`.
std::vector<std::uint8_t> generate_dirt(std::uint32_t width, std::uint32_t height,
                                        std::uint32_t seed = 11);

// Per-frame inputs beside the shot's settings.
struct FrameInputs {
    // The rendered horizontal field of view (degrees); warp is skipped outside 1..170.
    float horizontal_fov_deg = 90.0f;
    // Deterministic grain seed: the shot clock's frame while a shot plays.
    std::uint32_t grain_frame = 0;
    // False while a layered export records: warp would misalign the layers.
    bool allow_warp = true;
};

class Renderer {
public:
    // Draws the grade onto `back_buffer`. Returns true when it drew, false when
    // nothing was drawn (every effect off) or the pass could not run (the back
    // buffer is then unchanged and last_error() says why).
    bool render(ID3D11Device* device, ID3D11DeviceContext* context, ID3D11Texture2D* back_buffer,
                const Settings& settings, const FrameInputs& frame,
                const std::shared_ptr<const LutTexels>& lut);
    // L3-16: half-res radial depth-occluded crepuscular god rays (compatible with fixed-step export).
    bool render_god_rays(ID3D11Device* device, ID3D11DeviceContext* context,
                         ID3D11Texture2D* back_buffer, ID3D11ShaderResourceView* depth_srv,
                         const wave2::PostFxExt& ext);
    // L3-04: non-recorded live focus peaking & zebra viewfinder overlay (never call during capture).
    bool render_viewfinder(ID3D11Device* device, ID3D11DeviceContext* context,
                           ID3D11Texture2D* back_buffer, ID3D11ShaderResourceView* depth_srv,
                           const wave2::PostFxExt& ext, float near_clip = 4.0f,
                           float far_clip = 24000.0f);
    // One Present with every effect off: after kIdleReclaimFrames in a row the
    // render targets, LUT and dirt textures are dropped (true on that frame).
    bool note_idle_frame();
    // Drop the render targets and textures, keep the compiled shaders.
    void release_resources();
    // Drop everything (device loss, resize, shutdown).
    void release();
    bool holds_resources() const;
    // Bytes held in GPU textures (targets, scene copy, LUT, dirt).
    std::size_t vram_bytes() const;
    const char* last_error() const { return error_; }

private:
    template <typename T> using Ptr = Microsoft::WRL::ComPtr<T>;
    struct Target {
        Ptr<ID3D11Texture2D> texture;
        Ptr<ID3D11RenderTargetView> rtv;
        Ptr<ID3D11ShaderResourceView> srv;
        std::uint32_t width = 0, height = 0;
    };

    bool ensure_shaders(ID3D11Device* device);
    bool ensure_scene(ID3D11Device* device, const D3D11_TEXTURE2D_DESC& desc);
    bool ensure_bloom(ID3D11Device* device, std::uint32_t width, std::uint32_t height);
    bool ensure_dirt(ID3D11Device* device);
    bool ensure_lut(ID3D11Device* device, const std::shared_ptr<const LutTexels>& lut);
    bool make_target(ID3D11Device* device, Target& t, std::uint32_t width, std::uint32_t height);
    bool fail(const char* message);

    Ptr<ID3D11Device> device_;
    Ptr<ID3D11VertexShader> vs_;
    Ptr<ID3D11PixelShader> prefilter_ps_, down_ps_, up_ps_, streak_ps_, composite_ps_;
    Ptr<ID3D11PixelShader> god_rays_ps_, viewfinder_ps_;
    Ptr<ID3D11RasterizerState> raster_;
    Ptr<ID3D11DepthStencilState> no_depth_;
    Ptr<ID3D11SamplerState> linear_;
    Ptr<ID3D11Buffer> constants_;

    Ptr<ID3D11Texture2D> scene_;
    Ptr<ID3D11ShaderResourceView> scene_view_;
    D3D11_TEXTURE2D_DESC desc_{};
    Target down_[kBloomLevels];     // 1/2 .. 1/32
    Target up_[kBloomLevels - 2];   // 1/16, 1/8, 1/4 (index by level - 2)
    Target streak_[2];              // 1/4 ping-pong
    std::uint32_t bloom_width_ = 0, bloom_height_ = 0;
    Ptr<ID3D11Texture2D> dirt_;
    Ptr<ID3D11ShaderResourceView> dirt_view_;
    Ptr<ID3D11Texture3D> lut_;
    Ptr<ID3D11ShaderResourceView> lut_view_;
    std::uint64_t lut_id_ = 0;
    int lut_size_ = 0;
    float lut_domain_min_[3]{0, 0, 0}, lut_domain_max_[3]{1, 1, 1};
    std::uint32_t idle_frames_ = 0;
    const char* error_ = "";
};

} // namespace post_fx
