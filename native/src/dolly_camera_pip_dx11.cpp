#include "dolly_camera_pip_dx11.hpp"
#include "dolly_dx11_state_scope.hpp"

#include <d3dcompiler.h>

#include <algorithm>

namespace pip_dx11 {
namespace {

constexpr char kShaders[] = R"(
cbuffer Params : register(b0) { float4 g; }
Texture2D t0 : register(t0);
SamplerState s0 : register(s0);
struct VOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; };
VOut vs_main(uint vid : SV_VertexID) {
    VOut o;
    float2 uv = float2((vid << 1) & 2, vid & 2);
    o.uv = uv;
    o.pos = float4(uv * float2(2, -2) + float2(-1, 1), 0, 1);
    return o;
}
float4 ps_downsample(VOut i) : SV_Target {
    float3 sum = 0;
    [unroll] for (int y = 0; y < 4; ++y)
        [unroll] for (int x = 0; x < 4; ++x)
            sum += t0.SampleLevel(s0, i.uv + (float2(x, y) - 1.5) * g.xy, 0).rgb;
    sum *= 1.0 / 16.0;
    if (g.z > 0.5)
        sum = pow(saturate(sum), 1.0 / 2.2);
    return float4(saturate(sum), 1.0);
}
float4 ps_copy(VOut i) : SV_Target {
    return t0.Load(int3(i.pos.xy, 0));
}
)";

bool compile(const char* entry, const char* target, Microsoft::WRL::ComPtr<ID3DBlob>& code) {
    Microsoft::WRL::ComPtr<ID3DBlob> errors;
    return SUCCEEDED(D3DCompile(kShaders, sizeof(kShaders) - 1, "camera_pip", nullptr, nullptr,
                                entry, target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors));
}

std::size_t bytes_per_pixel(DXGI_FORMAT format) noexcept {
    return is_float_hdr(format) ? 8 : 4;
}

bool same_desc(const D3D11_TEXTURE2D_DESC& a, const D3D11_TEXTURE2D_DESC& b) noexcept {
    return a.Width == b.Width && a.Height == b.Height && a.Format == b.Format &&
           a.SampleDesc.Count == b.SampleDesc.Count && a.SampleDesc.Quality == b.SampleDesc.Quality;
}

}

DXGI_FORMAT typed_format(DXGI_FORMAT format) noexcept {
    switch (format) {
    case DXGI_FORMAT_R8G8B8A8_TYPELESS:
        return DXGI_FORMAT_R8G8B8A8_UNORM;
    case DXGI_FORMAT_R8G8B8A8_UNORM:
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
    case DXGI_FORMAT_B8G8R8A8_UNORM:
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
    case DXGI_FORMAT_B8G8R8X8_UNORM:
    case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB:
    case DXGI_FORMAT_R10G10B10A2_UNORM:
    case DXGI_FORMAT_R16G16B16A16_FLOAT:
        return format;
    case DXGI_FORMAT_B8G8R8A8_TYPELESS:
        return DXGI_FORMAT_B8G8R8A8_UNORM;
    case DXGI_FORMAT_B8G8R8X8_TYPELESS:
        return DXGI_FORMAT_B8G8R8X8_UNORM;
    case DXGI_FORMAT_R10G10B10A2_TYPELESS:
        return DXGI_FORMAT_R10G10B10A2_UNORM;
    case DXGI_FORMAT_R16G16B16A16_TYPELESS:
        return DXGI_FORMAT_R16G16B16A16_FLOAT;
    default:
        return DXGI_FORMAT_UNKNOWN;
    }
}

DXGI_FORMAT typeless_format(DXGI_FORMAT format) noexcept {
    switch (typed_format(format)) {
    case DXGI_FORMAT_R8G8B8A8_UNORM:
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
        return DXGI_FORMAT_R8G8B8A8_TYPELESS;
    case DXGI_FORMAT_B8G8R8A8_UNORM:
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
        return DXGI_FORMAT_B8G8R8A8_TYPELESS;
    case DXGI_FORMAT_B8G8R8X8_UNORM:
    case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB:
        return DXGI_FORMAT_B8G8R8X8_TYPELESS;
    case DXGI_FORMAT_R10G10B10A2_UNORM:
        return DXGI_FORMAT_R10G10B10A2_TYPELESS;
    case DXGI_FORMAT_R16G16B16A16_FLOAT:
        return DXGI_FORMAT_R16G16B16A16_TYPELESS;
    default:
        return DXGI_FORMAT_UNKNOWN;
    }
}

DXGI_FORMAT read_format(DXGI_FORMAT format) noexcept {
    switch (typeless_format(format)) {
    case DXGI_FORMAT_R8G8B8A8_TYPELESS:
        return DXGI_FORMAT_R8G8B8A8_UNORM;
    case DXGI_FORMAT_B8G8R8A8_TYPELESS:
        return DXGI_FORMAT_B8G8R8A8_UNORM;
    case DXGI_FORMAT_B8G8R8X8_TYPELESS:
        return DXGI_FORMAT_B8G8R8X8_UNORM;
    case DXGI_FORMAT_R10G10B10A2_TYPELESS:
        return DXGI_FORMAT_R10G10B10A2_UNORM;
    case DXGI_FORMAT_R16G16B16A16_TYPELESS:
        return DXGI_FORMAT_R16G16B16A16_FLOAT;
    default:
        return DXGI_FORMAT_UNKNOWN;
    }
}

bool is_float_hdr(DXGI_FORMAT format) noexcept {
    return typeless_format(format) == DXGI_FORMAT_R16G16B16A16_TYPELESS;
}

bool Resources::fail(const char* message) noexcept {
    error_ = message;
    return false;
}

bool Resources::bind_device(ID3D11Device* device) noexcept {
    if (!device)
        return fail("camera pip: no device");
    if (device_.Get() != device) {
        release();
        device_ = device;
    }
    return true;
}

bool Resources::shaders_ready() const noexcept {
    return vs_ && downsample_ps_ && copy_back_ps_ && linear_ && params_ && opaque_ && raster_ &&
           no_depth_;
}

void Resources::release_shaders() noexcept {
    no_depth_.Reset();
    raster_.Reset();
    opaque_.Reset();
    params_.Reset();
    linear_.Reset();
    copy_back_ps_.Reset();
    downsample_ps_.Reset();
    vs_.Reset();
}

bool Resources::ensure_shaders() noexcept {
    if (shaders_ready())
        return true;
    release_shaders();
    // Test hook: step N (1-based, in creation order) fails once.
    unsigned step = 0;
    const auto ok = [&](HRESULT result) {
        ++step;
        if (inject_failure_step_ && step == inject_failure_step_) {
            inject_failure_step_ = 0;
            return false;
        }
        return SUCCEEDED(result);
    };
    const auto give_up = [&](const char* message) {
        release_shaders();
        return fail(message);
    };
    Microsoft::WRL::ComPtr<ID3DBlob> vs, down, copy;
    if (!compile("vs_main", "vs_5_0", vs) || !compile("ps_downsample", "ps_5_0", down) ||
        !compile("ps_copy", "ps_5_0", copy))
        return give_up("camera pip: shader compile failed");
    if (!ok(device_->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), nullptr,
                                        &vs_)) ||
        !ok(device_->CreatePixelShader(down->GetBufferPointer(), down->GetBufferSize(), nullptr,
                                       &downsample_ps_)) ||
        !ok(device_->CreatePixelShader(copy->GetBufferPointer(), copy->GetBufferSize(), nullptr,
                                       &copy_back_ps_)))
        return give_up("camera pip: shader creation failed");
    D3D11_SAMPLER_DESC sampler{};
    sampler.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampler.MaxLOD = D3D11_FLOAT32_MAX;
    D3D11_BUFFER_DESC buffer{};
    buffer.ByteWidth = 16;
    buffer.Usage = D3D11_USAGE_DYNAMIC;
    buffer.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    buffer.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    D3D11_BLEND_DESC blend{};
    blend.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    D3D11_RASTERIZER_DESC raster{};
    raster.FillMode = D3D11_FILL_SOLID;
    raster.CullMode = D3D11_CULL_NONE;
    raster.DepthClipEnable = TRUE;
    D3D11_DEPTH_STENCIL_DESC depth{};
    if (!ok(device_->CreateSamplerState(&sampler, &linear_)) ||
        !ok(device_->CreateBuffer(&buffer, nullptr, &params_)) ||
        !ok(device_->CreateBlendState(&blend, &opaque_)) ||
        !ok(device_->CreateRasterizerState(&raster, &raster_)) ||
        !ok(device_->CreateDepthStencilState(&depth, &no_depth_)))
        return give_up("camera pip: state creation failed");
    return shaders_ready() || give_up("camera pip: incomplete pass state");
}

bool Resources::ensure_frozen(const D3D11_TEXTURE2D_DESC& bb) noexcept {
    const bool msaa = bb.SampleDesc.Count > 1;
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = bb.Width;
    desc.Height = bb.Height;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = msaa ? typed_format(bb.Format) : bb.Format;
    desc.SampleDesc = msaa ? DXGI_SAMPLE_DESC{1, 0} : bb.SampleDesc;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = msaa ? D3D11_BIND_SHADER_RESOURCE : 0;
    if (frozen_ && same_desc(frozen_desc_, desc))
        return true;
    frozen_.Reset();
    frozen_srv_.Reset();
    frozen_valid_ = false;
    if (desc.Format == DXGI_FORMAT_UNKNOWN)
        return fail("camera pip: unsupported back buffer format");
    if (FAILED(device_->CreateTexture2D(&desc, nullptr, &frozen_)) ||
        (msaa && FAILED(device_->CreateShaderResourceView(frozen_.Get(), nullptr, &frozen_srv_)))) {
        frozen_.Reset();
        frozen_srv_.Reset();
        return fail("camera pip: frozen copy allocation failed");
    }
    frozen_desc_ = desc;
    return true;
}

bool Resources::ensure_source(const D3D11_TEXTURE2D_DESC& bb) noexcept {
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = bb.Width;
    desc.Height = bb.Height;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = typeless_format(bb.Format);
    desc.SampleDesc = {1, 0};
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    if (source_ && same_desc(source_desc_, desc))
        return true;
    source_.Reset();
    source_srv_.Reset();
    if (desc.Format == DXGI_FORMAT_UNKNOWN)
        return fail("camera pip: unsupported back buffer format");
    D3D11_SHADER_RESOURCE_VIEW_DESC view{};
    view.Format = read_format(bb.Format);
    view.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    view.Texture2D.MipLevels = 1;
    if (FAILED(device_->CreateTexture2D(&desc, nullptr, &source_)) ||
        FAILED(device_->CreateShaderResourceView(source_.Get(), &view, &source_srv_))) {
        source_.Reset();
        source_srv_.Reset();
        return fail("camera pip: source copy allocation failed");
    }
    source_desc_ = desc;
    return true;
}

bool Resources::ensure_output(unsigned width, unsigned height) noexcept {
    if (out_ && out_w_ == width && out_h_ == height)
        return true;
    out_.Reset();
    out_srv_.Reset();
    out_rtv_.Reset();
    has_frame_ = false;
    out_w_ = out_h_ = 0;
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = width;
    desc.Height = height;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc = {1, 0};
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(device_->CreateTexture2D(&desc, nullptr, &out_)) ||
        FAILED(device_->CreateShaderResourceView(out_.Get(), nullptr, &out_srv_)) ||
        FAILED(device_->CreateRenderTargetView(out_.Get(), nullptr, &out_rtv_))) {
        out_.Reset();
        out_srv_.Reset();
        out_rtv_.Reset();
        return fail("camera pip: output allocation failed");
    }
    out_w_ = width;
    out_h_ = height;
    return true;
}

bool Resources::draw(ID3D11DeviceContext* context, ID3D11PixelShader* shader,
                     ID3D11ShaderResourceView* input, ID3D11RenderTargetView* output, float width,
                     float height) noexcept {
    dx11_state::StateScope scope(context);
    ID3D11ShaderResourceView* none[1] = {nullptr};
    context->PSSetShaderResources(0, 1, none);
    context->OMSetRenderTargets(1, &output, nullptr);
    context->IASetInputLayout(nullptr);
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context->VSSetShader(vs_.Get(), nullptr, 0);
    context->GSSetShader(nullptr, nullptr, 0);
    context->HSSetShader(nullptr, nullptr, 0);
    context->DSSetShader(nullptr, nullptr, 0);
    context->PSSetShader(shader, nullptr, 0);
    ID3D11Buffer* params = params_.Get();
    context->PSSetConstantBuffers(0, 1, &params);
    ID3D11SamplerState* sampler = linear_.Get();
    context->PSSetSamplers(0, 1, &sampler);
    context->PSSetShaderResources(0, 1, &input);
    context->RSSetState(raster_.Get());
    const D3D11_VIEWPORT viewport{0, 0, width, height, 0, 1};
    context->RSSetViewports(1, &viewport);
    const float factor[4]{};
    context->OMSetBlendState(opaque_.Get(), factor, 0xffffffffu);
    context->OMSetDepthStencilState(no_depth_.Get(), 0);
    context->Draw(3, 0);
    context->PSSetShaderResources(0, 1, none);
    ID3D11RenderTargetView* no_target = nullptr;
    context->OMSetRenderTargets(1, &no_target, nullptr);
    return true;
}

bool Resources::snapshot(ID3D11Device* device, ID3D11DeviceContext* context,
                         ID3D11Texture2D* back_buffer) {
    error_ = "";
    if (!context || !back_buffer || !bind_device(device))
        return fail("camera pip: no back buffer");
    D3D11_TEXTURE2D_DESC bb{};
    back_buffer->GetDesc(&bb);
    if (!bb.Width || !bb.Height || bb.ArraySize != 1 || typed_format(bb.Format) == DXGI_FORMAT_UNKNOWN)
        return fail("camera pip: unsupported back buffer");
    if (!ensure_frozen(bb))
        return false;
    if (bb.SampleDesc.Count > 1)
        context->ResolveSubresource(frozen_.Get(), 0, back_buffer, 0, frozen_desc_.Format);
    else
        context->CopyResource(frozen_.Get(), back_buffer);
    frozen_valid_ = true;
    return true;
}

bool Resources::restore(ID3D11DeviceContext* context, ID3D11Texture2D* back_buffer,
                        ID3D11RenderTargetView* back_buffer_target) {
    if (!context || !back_buffer || !frozen_ || !frozen_valid_)
        return fail("camera pip: nothing to restore");
    D3D11_TEXTURE2D_DESC bb{};
    back_buffer->GetDesc(&bb);
    if (bb.Width != frozen_desc_.Width || bb.Height != frozen_desc_.Height)
        return fail("camera pip: back buffer changed size");
    if (bb.SampleDesc.Count <= 1) {
        context->CopyResource(back_buffer, frozen_.Get());
        return true;
    }
    if (!back_buffer_target || !ensure_shaders())
        return fail("camera pip: no MSAA copy-back target");
    return draw(context, copy_back_ps_.Get(), frozen_srv_.Get(), back_buffer_target,
                float(bb.Width), float(bb.Height));
}

bool Resources::capture(ID3D11Device* device, ID3D11DeviceContext* context,
                        ID3D11Texture2D* back_buffer, unsigned out_width, unsigned out_height) {
    error_ = "";
    if (!context || !back_buffer || !bind_device(device))
        return fail("camera pip: no back buffer");
    if (!out_width || !out_height || out_width > 4096 || out_height > 4096)
        return fail("camera pip: bad output size");
    D3D11_TEXTURE2D_DESC bb{};
    back_buffer->GetDesc(&bb);
    if (!bb.Width || !bb.Height || bb.ArraySize != 1 || typeless_format(bb.Format) == DXGI_FORMAT_UNKNOWN)
        return fail("camera pip: unsupported back buffer");
    if (!ensure_shaders() || !ensure_source(bb) || !ensure_output(out_width, out_height))
        return false;
    if (bb.SampleDesc.Count > 1)
        context->ResolveSubresource(source_.Get(), 0, back_buffer, 0, typed_format(bb.Format));
    else
        context->CopyResource(source_.Get(), back_buffer);
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(context->Map(params_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
        return fail("camera pip: constant upload failed");
    float* g = static_cast<float*>(mapped.pData);
    g[0] = .25f / float(out_width);
    g[1] = .25f / float(out_height);
    g[2] = is_float_hdr(bb.Format) ? 1.0f : 0.0f;
    g[3] = 0.0f;
    context->Unmap(params_.Get(), 0);
    draw(context, downsample_ps_.Get(), source_srv_.Get(), out_rtv_.Get(), float(out_width),
         float(out_height));
    has_frame_ = true;
    return true;
}

bool Resources::capture_thumbnail(ID3D11Device* device, ID3D11DeviceContext* context,
                                  ID3D11Texture2D* back_buffer, unsigned out_width,
                                  unsigned out_height, bool srgb,
                                  ID3D11ShaderResourceView** out_srv) {
    error_ = "";
    if (out_srv)
        *out_srv = nullptr;
    if (!out_srv || !context || !back_buffer || !bind_device(device))
        return fail("cut thumb: no back buffer");
    if (!out_width || !out_height || out_width > 4096 || out_height > 4096)
        return fail("cut thumb: bad output size");
    D3D11_TEXTURE2D_DESC bb{};
    back_buffer->GetDesc(&bb);
    if (!bb.Width || !bb.Height || bb.ArraySize != 1 ||
        typeless_format(bb.Format) == DXGI_FORMAT_UNKNOWN)
        return fail("cut thumb: unsupported back buffer");
    if (!ensure_shaders() || !ensure_source(bb))
        return false;
    D3D11_TEXTURE2D_DESC td{};
    td.Width = out_width;
    td.Height = out_height;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_TYPELESS;
    td.SampleDesc = {1, 0};
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    Ptr<ID3D11Texture2D> tex;
    Ptr<ID3D11RenderTargetView> rtv;
    Ptr<ID3D11ShaderResourceView> srv;
    D3D11_RENDER_TARGET_VIEW_DESC rtv_desc{};
    rtv_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    rtv_desc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
    D3D11_SHADER_RESOURCE_VIEW_DESC srv_desc{};
    srv_desc.Format = srgb ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM;
    srv_desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    srv_desc.Texture2D.MipLevels = 1;
    if (FAILED(device_->CreateTexture2D(&td, nullptr, &tex)) ||
        FAILED(device_->CreateRenderTargetView(tex.Get(), &rtv_desc, &rtv)) ||
        FAILED(device_->CreateShaderResourceView(tex.Get(), &srv_desc, &srv)))
        return fail("cut thumb: output allocation failed");
    if (bb.SampleDesc.Count > 1)
        context->ResolveSubresource(source_.Get(), 0, back_buffer, 0, typed_format(bb.Format));
    else
        context->CopyResource(source_.Get(), back_buffer);
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(context->Map(params_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
        return fail("cut thumb: constant upload failed");
    float* g = static_cast<float*>(mapped.pData);
    g[0] = .25f / float(out_width);
    g[1] = .25f / float(out_height);
    g[2] = is_float_hdr(bb.Format) ? 1.0f : 0.0f;
    g[3] = 0.0f;
    context->Unmap(params_.Get(), 0);
    draw(context, downsample_ps_.Get(), source_srv_.Get(), rtv.Get(), float(out_width),
         float(out_height));
    *out_srv = srv.Detach();
    return true;
}

void Resources::release_transient() noexcept {
    frozen_srv_.Reset();
    frozen_.Reset();
    source_srv_.Reset();
    source_.Reset();
    frozen_desc_ = {};
    source_desc_ = {};
    frozen_valid_ = false;
}

void Resources::release_textures() noexcept {
    release_transient();
    out_rtv_.Reset();
    out_srv_.Reset();
    out_.Reset();
    out_w_ = out_h_ = 0;
    has_frame_ = false;
}

void Resources::release() noexcept {
    release_textures();
    release_shaders();
    device_.Reset();
}

std::size_t Resources::transient_bytes() const noexcept {
    std::size_t total = 0;
    if (frozen_)
        total += std::size_t(frozen_desc_.Width) * frozen_desc_.Height *
                 bytes_per_pixel(frozen_desc_.Format) * (std::max)(1u, frozen_desc_.SampleDesc.Count);
    if (source_)
        total += std::size_t(source_desc_.Width) * source_desc_.Height *
                 bytes_per_pixel(source_desc_.Format);
    return total;
}

std::size_t Resources::vram_bytes() const noexcept {
    return transient_bytes() + (out_ ? std::size_t(out_w_) * out_h_ * 4 : 0);
}

}
