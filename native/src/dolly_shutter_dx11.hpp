#pragma once
// DX11 sub-frame accumulation for fixed-step motion blur (B-18).
//
//   add(): back buffer -> source copy (MSAA resolved) -> exact sRGB decode,
//          weight 1 / samples, additive into a float sum (linear light)
//   resolve(): sum x samples / count -> exact sRGB encode -> resolved()
//
// Texel loads only (no sampler, no filtering): the pass never moves a pixel.
// The source and resolved textures are the back buffer's typeless group read
// and written through UNORM views, so the encode and decode are always this
// pass's own piecewise sRGB functions, never hardware conversion. Every
// resource is made in prepare(); add() and resolve() allocate nothing. The
// accumulator never keeps a back-buffer pointer or view between calls. Every
// call saves and restores the context state it touches. Do not wrap this
// header in a namespace named `dolly`.

#include <d3d11.h>
#include <wrl/client.h>

#include <cstddef>
#include <cstdint>

namespace shutter_dx11 {

class Accumulator {
public:
    bool prepare(ID3D11Device* device, const D3D11_TEXTURE2D_DESC& back_buffer,
                 std::uint32_t samples, bool allow_float32 = true);
    bool add(ID3D11DeviceContext* context, ID3D11Texture2D* back_buffer, bool first,
             float weight = -1.0f);
    bool resolve(ID3D11DeviceContext* context, std::uint32_t count, float total_weight = -1.0f);
    ID3D11Texture2D* resolved() const { return resolved_.Get(); }
    void release();
    bool prepared() const { return resolved_ != nullptr; }
    std::size_t vram_bytes() const;
    bool float32() const { return float32_; }
    std::uint32_t samples() const { return samples_; }
    const char* last_error() const { return error_; }

    static constexpr std::uint64_t kFloat32BytesPerPixel = 24;
    static constexpr std::uint64_t kHalfBytesPerPixel = 16;

private:
    template <typename T> using Ptr = Microsoft::WRL::ComPtr<T>;
    bool fail(const char* message);
    bool draw(ID3D11DeviceContext* context, ID3D11PixelShader* shader,
              ID3D11ShaderResourceView* input, ID3D11RenderTargetView* output,
              ID3D11BlendState* blend, float gain);

    Ptr<ID3D11Device> device_;
    Ptr<ID3D11VertexShader> vs_;
    Ptr<ID3D11PixelShader> add_ps_, resolve_ps_;
    Ptr<ID3D11BlendState> add_blend_, opaque_blend_;
    Ptr<ID3D11RasterizerState> raster_;
    Ptr<ID3D11DepthStencilState> no_depth_;
    Ptr<ID3D11Buffer> constants_;
    Ptr<ID3D11Texture2D> source_, sum_, resolved_;
    Ptr<ID3D11ShaderResourceView> source_view_, sum_view_;
    Ptr<ID3D11RenderTargetView> sum_target_, resolved_target_;
    D3D11_TEXTURE2D_DESC desc_{};
    std::uint32_t samples_ = 0;
    bool float32_ = false;
    const char* error_ = "";
};

}
