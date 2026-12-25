#pragma once
// DX11 scene-linear RGBA32F GPU shutter accumulator with simultaneous
// Beauty HDR EXR (RGBA16F) and ODT-tonemapped SDR (BGRA/RGBA UNORM) resolve
// (W3-1). Do not wrap this header in a namespace named `dolly`.

#include <d3d11.h>
#include <wrl/client.h>

#include <cstddef>
#include <cstdint>

namespace dolly::hdr_tap {
enum class TapPoint : std::uint32_t;
struct CapturedFrame;
}  // namespace dolly::hdr_tap

namespace linear_accum_dx11 {

class Accumulator {
public:
    bool prepare(ID3D11Device* device, std::uint32_t width, std::uint32_t height,
                 DXGI_FORMAT sdr_backbuffer_format);
    bool add_hdr(ID3D11DeviceContext* context, ID3D11ShaderResourceView* hdr_srv, float weight,
                 bool first);
    bool resolve(ID3D11DeviceContext* context, float total_weight, std::uint32_t odt_mode,
                 std::uint32_t lut_shaper = 0, ID3D11ShaderResourceView* lut_srv = nullptr,
                 int lut_size = 0, const float* lut_min = nullptr, const float* lut_max = nullptr);
    bool readback_hdr(ID3D11Device* device, ID3D11DeviceContext* context,
                      dolly::hdr_tap::TapPoint tap_point, bool require_hdr_proof,
                      bool session_already_proven, dolly::hdr_tap::CapturedFrame& out);

    ID3D11Texture2D* resolved_sdr() const noexcept { return resolved_sdr_.Get(); }
    ID3D11Texture2D* resolved_hdr() const noexcept { return resolved_hdr_.Get(); }
    ID3D11ShaderResourceView* resolved_hdr_srv() const noexcept { return resolved_hdr_srv_.Get(); }
    std::uint32_t width() const noexcept { return width_; }
    std::uint32_t height() const noexcept { return height_; }
    bool prepared() const noexcept { return resolved_sdr_ != nullptr && resolved_hdr_ != nullptr; }
    std::size_t vram_bytes() const noexcept;
    void release() noexcept;
    const char* last_error() const noexcept { return error_; }

private:
    template <typename T> using Ptr = Microsoft::WRL::ComPtr<T>;
    bool fail(const char* message) noexcept;
    bool ensure_hdr_staging(ID3D11Device* device) noexcept;

    Ptr<ID3D11Device> device_;
    Ptr<ID3D11VertexShader> vs_;
    Ptr<ID3D11PixelShader> add_ps_, resolve_hdr_ps_, resolve_sdr_ps_;
    Ptr<ID3D11BlendState> add_blend_, opaque_blend_;
    Ptr<ID3D11RasterizerState> raster_;
    Ptr<ID3D11DepthStencilState> no_depth_;
    Ptr<ID3D11SamplerState> linear_clamp_;
    Ptr<ID3D11Buffer> constants_;

    Ptr<ID3D11Texture2D> accum_;
    Ptr<ID3D11RenderTargetView> accum_rtv_;
    Ptr<ID3D11ShaderResourceView> accum_srv_;

    Ptr<ID3D11Texture2D> resolved_hdr_;
    Ptr<ID3D11RenderTargetView> resolved_hdr_rtv_;
    Ptr<ID3D11ShaderResourceView> resolved_hdr_srv_;
    Ptr<ID3D11Texture2D> staging_hdr_;

    Ptr<ID3D11Texture2D> resolved_sdr_;
    Ptr<ID3D11RenderTargetView> resolved_sdr_rtv_;

    std::uint32_t width_ = 0, height_ = 0;
    DXGI_FORMAT sdr_format_ = DXGI_FORMAT_UNKNOWN;
    const char* error_ = "";
};

}  // namespace linear_accum_dx11
