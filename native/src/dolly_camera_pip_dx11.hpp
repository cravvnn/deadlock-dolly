#pragma once
// Camera-preview PiP (B-16): the Present-thread DX11 resources.
//
//   snapshot(): the finished main frame -> frozen copy (CopyResource for a
//               single-sample back buffer, ResolveSubresource for MSAA)
//   restore():  frozen copy -> back buffer (CopyResource, or a full-screen
//               copy pass through the back buffer's RTV for MSAA)
//   capture():  back buffer -> (single-sample source copy) -> 16-tap GPU
//               downsample -> output (RGBA8, gamma-encoded; scRGB FP16 is
//               converted with pow(saturate(rgb), 1 / 2.2))
//
// No CPU readback and no synchronisation with the GPU. The full-size frozen
// and source copies exist only around bursts; release_transient() drops them
// (after 120 idle Presents), release_textures() also drops the output (PiP
// closed, resize), release() drops everything (device loss). Every pass
// saves and restores the context state it touches. Do not wrap this header
// in a namespace named `dolly`.

#include <d3d11.h>
#include <wrl/client.h>

#include <cstddef>
#include <cstdint>

namespace pip_dx11 {

// The single-sample typed format a back buffer format is read and resolved
// as (typeless groups map to UNORM); DXGI_FORMAT_UNKNOWN when unsupported.
DXGI_FORMAT typed_format(DXGI_FORMAT format) noexcept;
// The typeless group of a supported format (UNKNOWN when unsupported).
DXGI_FORMAT typeless_format(DXGI_FORMAT format) noexcept;
// The non-sRGB view format the downsample reads (raw encoded values).
DXGI_FORMAT read_format(DXGI_FORMAT format) noexcept;
bool is_float_hdr(DXGI_FORMAT format) noexcept;

class Resources {
public:
    // Freeze the finished main frame.
    bool snapshot(ID3D11Device* device, ID3D11DeviceContext* context,
                  ID3D11Texture2D* back_buffer);
    // Put the frozen main frame back. `back_buffer_target` is an RTV of the
    // back buffer, used only when it is multisampled.
    bool restore(ID3D11DeviceContext* context, ID3D11Texture2D* back_buffer,
                 ID3D11RenderTargetView* back_buffer_target);
    // Downsample the back buffer's current image into the output texture.
    bool capture(ID3D11Device* device, ID3D11DeviceContext* context,
                 ID3D11Texture2D* back_buffer, unsigned out_width, unsigned out_height);

    ID3D11ShaderResourceView* output() const noexcept { return out_srv_.Get(); }
    bool has_frame() const noexcept { return has_frame_; }
    bool has_snapshot() const noexcept { return frozen_ != nullptr && frozen_valid_; }
    unsigned output_width() const noexcept { return out_w_; }
    unsigned output_height() const noexcept { return out_h_; }
    // Frozen + source copies (idle reclaim): the output survives.
    void release_transient() noexcept;
    // Every texture (PiP closed, resize, suspend): shaders survive.
    void release_textures() noexcept;
    // Everything, including shaders and the device reference.
    void release() noexcept;
    std::size_t vram_bytes() const noexcept;
    std::size_t transient_bytes() const noexcept;
    const char* last_error() const noexcept { return error_; }
    // Whether every shader, state and buffer the passes bind exists.
    bool shaders_ready() const noexcept;
    // Test hook: the `step`-th pass object creation (1-based) fails once.
    void inject_creation_failure_for_test(unsigned step) noexcept { inject_failure_step_ = step; }

private:
    template <typename T> using Ptr = Microsoft::WRL::ComPtr<T>;
    bool fail(const char* message) noexcept;
    bool bind_device(ID3D11Device* device) noexcept;
    bool ensure_shaders() noexcept;
    void release_shaders() noexcept;
    bool ensure_frozen(const D3D11_TEXTURE2D_DESC& desc) noexcept;
    bool ensure_source(const D3D11_TEXTURE2D_DESC& desc) noexcept;
    bool ensure_output(unsigned width, unsigned height) noexcept;
    bool draw(ID3D11DeviceContext* context, ID3D11PixelShader* shader,
              ID3D11ShaderResourceView* input, ID3D11RenderTargetView* output, float width,
              float height) noexcept;

    Ptr<ID3D11Device> device_;
    Ptr<ID3D11VertexShader> vs_;
    Ptr<ID3D11PixelShader> downsample_ps_, copy_back_ps_;
    Ptr<ID3D11SamplerState> linear_;
    Ptr<ID3D11Buffer> params_;
    Ptr<ID3D11BlendState> opaque_;
    Ptr<ID3D11RasterizerState> raster_;
    Ptr<ID3D11DepthStencilState> no_depth_;
    Ptr<ID3D11Texture2D> frozen_, source_, out_;
    Ptr<ID3D11ShaderResourceView> frozen_srv_, source_srv_, out_srv_;
    Ptr<ID3D11RenderTargetView> out_rtv_;
    D3D11_TEXTURE2D_DESC frozen_desc_{}, source_desc_{};
    unsigned out_w_ = 0, out_h_ = 0;
    bool frozen_valid_ = false, has_frame_ = false;
    const char* error_ = "";
    unsigned inject_failure_step_ = 0;
};

} // namespace pip_dx11
