#pragma once
// DX11 drawing for the shot's atmosphere: the sky swap and the RGBA fog layer.
//
// The sky pass writes only pixels the game left at the far depth plane (reversed-Z: raw
// depth <= 1e-6, the same test the weather passes use), looking the sky up along each
// pixel's view ray, so geometry, heroes and effects keep their exact values. The fog pass
// blends the fog colour over the frame by distance and height (see atmosphere::fog_amount);
// it never runs while the fog opacity is 0, and leaves pixels nearer than its start exactly
// as they were. Neither pass hooks the game: both read the copied scene depth and draw onto
// the presented back buffer, and both save and restore every piece of context state they
// change. Do not wrap this header in a namespace named `dolly`.

#include "dolly_atmosphere.hpp"
#include "dolly_env_render_dx11.hpp"

#include <d3d11.h>
#include <wrl/client.h>

#include <cstdint>
#include <string>
#include <vector>

namespace atmosphere {

struct PackedPanorama {
    std::uint32_t width = 0, height = 0;
    std::vector<std::uint16_t> texels;
};

struct SkyParams {
    float yaw_degrees = 0.0f; // turns the sky about world up
    float exposure = 1.0f;
    float tint[3] = {kSkyTintDefault[0], kSkyTintDefault[1], kSkyTintDefault[2]};
    // Write display (gamma) values into a non-sRGB target; off for *_SRGB targets, which
    // encode in hardware.
    bool encode_srgb = true;
};

struct FogParams {
    float color[3] = {kFogColorDefault[0], kFogColorDefault[1], kFogColorDefault[2]};
    float alpha = 0.0f;
    float start = kFogStartDefault;
    float end = kFogEndDefault;
    // Clear indoors: when set and `air_srv` carries the map's openness grid, distance fog
    // attenuates to 0 under roofs while keeping the far sky fogged.
    bool clear_indoors = false;
    ID3D11ShaderResourceView* air_srv = nullptr;
    float grid_origin[2] = {0.0f, 0.0f};
    float grid_inv_span[2] = {0.0f, 0.0f};
};

// Whether a render target format stores display values as is (UNORM / float) and the
// sky must encode, or is an sRGB format the hardware encodes.
bool format_needs_encode(DXGI_FORMAT format) noexcept;

// Decodes a .png or .jpg (Windows Imaging Component) or .hdr file into linear RGBA. `hdr`
// is set for a Radiance file (scene-referred: the sky pass tone-maps it).
bool load_image_file(const std::wstring& path, Image& out, bool& hdr, std::string* error = nullptr);

// Downsamples (to at most 4096 x 2048) and packs a linear RGBA panorama into
// half-float texels off the Present thread.
bool pack_panorama_half(const Image& image, PackedPanorama& out, std::string* error = nullptr);

class RendererDX11 {
public:
    bool initialize(ID3D11Device* device, std::string* error = nullptr);
    void shutdown();
    // Brings the shaders' bytecode into the process cache (embedded at build time). Safe on
    // any thread.
    static void precompile() noexcept;
    bool ready() const noexcept { return static_cast<bool>(sky_ps_); }

    // The sky image: an equirectangular panorama (procedural, .png / .jpg / .hdr) or the
    // stock sky's BC6H cube. `hdr` panoramas and the stock cube are tone-mapped.
    bool set_panorama(ID3D11DeviceContext* ctx, const Image& image, bool hdr,
                      std::string* error = nullptr);
    bool set_panorama_packed(const PackedPanorama& packed, bool hdr,
                             std::string* error = nullptr);
    bool set_cube(const Cube& cube, std::string* error = nullptr);
    void clear_sky();
    bool has_sky() const noexcept { return sky_kind_ != 0; }

    // Draws into `out` over its whole size (`camera.width` x `camera.height`); `depth` is the
    // frame's scene depth (may be smaller than the output: upscaling).
    bool render_sky(ID3D11DeviceContext* ctx, ID3D11ShaderResourceView* depth,
                    ID3D11RenderTargetView* out, const dolly::env::EnvCamera& camera,
                    const SkyParams& params);
    bool render_fog(ID3D11DeviceContext* ctx, ID3D11ShaderResourceView* depth,
                    ID3D11RenderTargetView* out, const dolly::env::EnvCamera& camera,
                    const FogParams& params);

private:
    template <typename T> using Ptr = Microsoft::WRL::ComPtr<T>;
    bool draw(ID3D11DeviceContext* ctx, ID3D11ShaderResourceView* depth,
              ID3D11RenderTargetView* out, const dolly::env::EnvCamera& camera,
              ID3D11PixelShader* ps, ID3D11BlendState* blend, const float extra[12],
              bool encode_srgb = false, ID3D11ShaderResourceView* air_srv = nullptr);

    Ptr<ID3D11Device> device_;
    Ptr<ID3D11VertexShader> vs_;
    Ptr<ID3D11PixelShader> sky_ps_, fog_ps_;
    Ptr<ID3D11BlendState> opaque_, over_;
    Ptr<ID3D11RasterizerState> raster_;
    Ptr<ID3D11DepthStencilState> no_depth_;
    Ptr<ID3D11SamplerState> wrap_, clamp_;
    Ptr<ID3D11Buffer> constants_;
    Ptr<ID3D11ShaderResourceView> panorama_, cube_;
    std::uint32_t sky_kind_ = 0; // 0 none, 1 panorama, 2 cube
    bool sky_hdr_ = false;
};

} // namespace atmosphere
