#pragma once
// W3-2: Pre-Tonemap 5-Stage "True Lens Fill" Optical DOF DX11 Engine.
//
// Operates strictly in scene-linear RGBA16F HDR before Deadlock's tonemapper,
// weather, and ODT so specular highlights bloom into true polygonal / anamorphic /
// cat's-eye bokeh discs and disoccluded background edges are filled via a 4-level
// Pull-Push pyramid with zero dark haloing.
//
// Lazy VRAM allocation: zero GPU memory until enabled; note_idle_frame() reclaims
// all textures to 0 B after 120 idle frames; release() frees synchronously on resize.

#include "dolly_optical_dof_wire.hpp"

#include <d3d11.h>
#include <wrl/client.h>

#include <cstddef>
#include <cstdint>

namespace optical_dof_dx11 {

inline constexpr std::uint32_t kIdleReclaimFrames = 120;

struct DepthInputs {
    bool has_projection = false;
    bool reversed_z = true;
    float inv_z[4]{0.0f, 0.0f, 0.0f, 0.0f};
    float vp_min = 0.0f;
    float vp_max = 1.0f;
    float focus_override = 0.0f;
    bool focus_override_active = false;
};

class Engine {
public:
    Engine() noexcept = default;
    ~Engine() noexcept { release(); }

    Engine(const Engine&) = delete;
    Engine& operator=(const Engine&) = delete;

    // Render 5-stage Optical DOF on scene-linear HDR SRV + depth SRV.
    // Returns the RGBA16F linear output SRV on success, or nullptr on failure / disabled.
    ID3D11ShaderResourceView* render(ID3D11Device* device, ID3D11DeviceContext* context,
                                     ID3D11ShaderResourceView* hdr_srv,
                                     ID3D11ShaderResourceView* depth_srv,
                                     std::uint32_t width, std::uint32_t height,
                                     const optical_dof::Settings& settings,
                                     const DepthInputs& depth_inputs) noexcept;

    ID3D11ShaderResourceView* output_srv() const noexcept { return out_srv_.Get(); }
    ID3D11Texture2D* output_texture() const noexcept { return out_tex_.Get(); }
    std::uint32_t width() const noexcept { return width_; }
    std::uint32_t height() const noexcept { return height_; }
    std::size_t vram_bytes() const noexcept { return vram_bytes_; }

    // Call once per frame while Optical DOF is inactive. Releases all intermediate
    // and output textures after kIdleReclaimFrames (120) consecutive idle frames.
    bool note_idle_frame() noexcept;

    void release_surfaces() noexcept;
    void release() noexcept;

private:
    static constexpr int kPyramidLevels = 4;
    static constexpr int kMipLevels = 4;

    bool ensure_shaders(ID3D11Device* device) noexcept;
    bool ensure_surfaces(ID3D11Device* device, std::uint32_t width, std::uint32_t height) noexcept;

    Microsoft::WRL::ComPtr<ID3D11Device> device_;
    Microsoft::WRL::ComPtr<ID3D11VertexShader> vs_full_;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> ps_coc_;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> ps_tile_minmax_;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> ps_tile_dilate_;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> ps_prefilter_bg_;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> ps_prefilter_fg_;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> ps_mip_down_;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> ps_bg_gather_;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> ps_tent_smooth_;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> ps_pull_;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> ps_push_;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> ps_fg_gather_;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> ps_composite_;
    Microsoft::WRL::ComPtr<ID3D11Buffer> cb_;
    Microsoft::WRL::ComPtr<ID3D11SamplerState> samp_point_;
    Microsoft::WRL::ComPtr<ID3D11SamplerState> samp_linear_;

    // Stage 1: Full-res R16F signed CoC
    Microsoft::WRL::ComPtr<ID3D11Texture2D> coc_tex_;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> coc_rtv_;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> coc_srv_;

    // Stage 2: 1/16 tile min/max & dilated RG16F
    Microsoft::WRL::ComPtr<ID3D11Texture2D> tile_tex_;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> tile_rtv_;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> tile_srv_;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> tile_dil_tex_;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> tile_dil_rtv_;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> tile_dil_srv_;
    std::uint32_t tile_w_ = 0;
    std::uint32_t tile_h_ = 0;

    // Stage 2C: Half-res CoC-masked premultiplied HDR mip pyramids (1/2..1/16)
    Microsoft::WRL::ComPtr<ID3D11Texture2D> bg_mip_tex_;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> bg_mip_srv_;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> bg_mip_rtv_[kMipLevels];
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> bg_mip_lvl_srv_[kMipLevels];
    Microsoft::WRL::ComPtr<ID3D11Texture2D> fg_mip_tex_;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> fg_mip_srv_;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> fg_mip_rtv_[kMipLevels];
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> fg_mip_lvl_srv_[kMipLevels];
    std::uint32_t mip_w_[kMipLevels]{};
    std::uint32_t mip_h_[kMipLevels]{};
    int mip_levels_ = 0;

    // Stage 3: BG gather + 4-level Pull-Push pyramid (RGBA16F)
    Microsoft::WRL::ComPtr<ID3D11Texture2D> bg_tex_;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> bg_rtv_;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> bg_srv_;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> pull_tex_[kPyramidLevels];
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> pull_rtv_[kPyramidLevels];
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> pull_srv_[kPyramidLevels];
    Microsoft::WRL::ComPtr<ID3D11Texture2D> push_tex_[kPyramidLevels];
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> push_rtv_[kPyramidLevels];
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> push_srv_[kPyramidLevels];
    std::uint32_t pyr_w_[kPyramidLevels]{};
    std::uint32_t pyr_h_[kPyramidLevels]{};
    Microsoft::WRL::ComPtr<ID3D11Texture2D> bg_fill_tex_;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> bg_fill_rtv_;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> bg_fill_srv_;

    // Stage 4: FG gather (RGBA16F premultiplied)
    Microsoft::WRL::ComPtr<ID3D11Texture2D> fg_tex_;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> fg_rtv_;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> fg_srv_;

    // Stage 5: Linear HDR composite output (RGBA16F)
    Microsoft::WRL::ComPtr<ID3D11Texture2D> out_tex_;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> out_rtv_;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> out_srv_;

    std::uint32_t width_ = 0;
    std::uint32_t height_ = 0;
    std::size_t vram_bytes_ = 0;
    std::uint32_t idle_frames_ = 0;
};

}  // namespace optical_dof_dx11
