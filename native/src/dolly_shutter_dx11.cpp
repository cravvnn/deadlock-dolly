#include "dolly_shutter_dx11.hpp"
#include "dolly_dx11_state_scope.hpp"

#include <d3dcompiler.h>

#include <cstring>

namespace shutter_dx11 {
namespace {

// The exact piecewise sRGB transfer the Post-FX shader uses. Texel loads only.
constexpr char kShaders[] = R"(
cbuffer Params : register(b0) { float4 g; }
Texture2D t0 : register(t0);
struct VOut { float4 pos : SV_Position; };
VOut vs_main(uint vid : SV_VertexID) {
    VOut o;
    float2 uv = float2((vid << 1) & 2, vid & 2);
    o.pos = float4(uv * float2(2, -2) + float2(-1, 1), 0, 1);
    return o;
}
float3 to_linear(float3 c) {
    c = saturate(c);
    return c <= 0.04045 ? c / 12.92 : pow((c + 0.055) / 1.055, 2.4);
}
float3 to_display(float3 c) {
    c = max(c, 0.0);
    return c <= 0.0031308 ? c * 12.92 : 1.055 * pow(c, 1.0 / 2.4) - 0.055;
}
float4 ps_add(VOut i) : SV_Target {
    float4 c = t0.Load(int3(i.pos.xy, 0));
    return float4(to_linear(c.rgb), c.a) * g.x;
}
float4 ps_resolve(VOut i) : SV_Target {
    float4 s = t0.Load(int3(i.pos.xy, 0)) * g.x;
    return float4(saturate(to_display(s.rgb)), saturate(s.a));
}
)";

bool compile(const char* entry, const char* target, Microsoft::WRL::ComPtr<ID3DBlob>& code) {
    Microsoft::WRL::ComPtr<ID3DBlob> errors;
    return SUCCEEDED(D3DCompile(kShaders, sizeof(kShaders) - 1, "shutter", nullptr, nullptr, entry,
                                target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors));
}

// The back buffer's typeless group and its UNORM (never _SRGB) view.
bool formats(DXGI_FORMAT format, DXGI_FORMAT& typeless, DXGI_FORMAT& unorm) {
    switch (format) {
    case DXGI_FORMAT_R8G8B8A8_UNORM:
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
    case DXGI_FORMAT_R8G8B8A8_TYPELESS:
        typeless = DXGI_FORMAT_R8G8B8A8_TYPELESS;
        unorm = DXGI_FORMAT_R8G8B8A8_UNORM;
        return true;
    case DXGI_FORMAT_B8G8R8A8_UNORM:
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
    case DXGI_FORMAT_B8G8R8A8_TYPELESS:
        typeless = DXGI_FORMAT_B8G8R8A8_TYPELESS;
        unorm = DXGI_FORMAT_B8G8R8A8_UNORM;
        return true;
    default:
        return false;
    }
}

bool sum_format_ok(ID3D11Device* device, DXGI_FORMAT format) {
    UINT support = 0;
    constexpr UINT need = D3D11_FORMAT_SUPPORT_RENDER_TARGET | D3D11_FORMAT_SUPPORT_BLENDABLE |
                          D3D11_FORMAT_SUPPORT_SHADER_LOAD;
    return SUCCEEDED(device->CheckFormatSupport(format, &support)) && (support & need) == need;
}

} // namespace

bool Accumulator::fail(const char* message) {
    error_ = message;
    return false;
}

void Accumulator::release() {
    source_view_.Reset();
    sum_view_.Reset();
    sum_target_.Reset();
    resolved_target_.Reset();
    source_.Reset();
    sum_.Reset();
    resolved_.Reset();
    constants_.Reset();
    no_depth_.Reset();
    raster_.Reset();
    opaque_blend_.Reset();
    add_blend_.Reset();
    resolve_ps_.Reset();
    add_ps_.Reset();
    vs_.Reset();
    device_.Reset();
    desc_ = {};
    samples_ = 0;
    float32_ = false;
}

std::size_t Accumulator::vram_bytes() const {
    if (!resolved_)
        return 0;
    const std::uint64_t pixels = std::uint64_t(desc_.Width) * desc_.Height;
    return std::size_t(pixels * (float32_ ? kFloat32BytesPerPixel : kHalfBytesPerPixel));
}

bool Accumulator::prepare(ID3D11Device* device, const D3D11_TEXTURE2D_DESC& back_buffer,
                          std::uint32_t samples, bool allow_float32) {
    release();
    error_ = "";
    DXGI_FORMAT typeless{}, unorm{};
    if (!device)
        return fail("motion blur: no device");
    if (samples < 2 || (samples & (samples - 1)) != 0)
        return fail("motion blur: samples must be a power of two");
    if (!formats(back_buffer.Format, typeless, unorm) || !back_buffer.Width ||
        !back_buffer.Height || back_buffer.ArraySize != 1)
        return fail("motion blur: unsupported back buffer");
    device_ = device;
    Ptr<ID3DBlob> code;
    if (!compile("vs_main", "vs_5_0", code) ||
        FAILED(device->CreateVertexShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr,
                                          &vs_))) {
        release();
        return fail("motion blur: vertex shader");
    }
    code.Reset();
    if (!compile("ps_add", "ps_5_0", code) ||
        FAILED(device->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr,
                                         &add_ps_))) {
        release();
        return fail("motion blur: add shader");
    }
    code.Reset();
    if (!compile("ps_resolve", "ps_5_0", code) ||
        FAILED(device->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr,
                                         &resolve_ps_))) {
        release();
        return fail("motion blur: resolve shader");
    }
    D3D11_BLEND_DESC add{};
    add.RenderTarget[0].BlendEnable = TRUE;
    add.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE;
    add.RenderTarget[0].DestBlend = D3D11_BLEND_ONE;
    add.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    add.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
    add.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ONE;
    add.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    add.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    D3D11_BLEND_DESC opaque{};
    opaque.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    D3D11_RASTERIZER_DESC raster{};
    raster.FillMode = D3D11_FILL_SOLID;
    raster.CullMode = D3D11_CULL_NONE;
    raster.DepthClipEnable = TRUE;
    D3D11_DEPTH_STENCIL_DESC depth{};
    depth.DepthEnable = FALSE;
    depth.StencilEnable = FALSE;
    D3D11_BUFFER_DESC constants{};
    constants.ByteWidth = 16;
    constants.Usage = D3D11_USAGE_DYNAMIC;
    constants.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    constants.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(device->CreateBlendState(&add, &add_blend_)) ||
        FAILED(device->CreateBlendState(&opaque, &opaque_blend_)) ||
        FAILED(device->CreateRasterizerState(&raster, &raster_)) ||
        FAILED(device->CreateDepthStencilState(&depth, &no_depth_)) ||
        FAILED(device->CreateBuffer(&constants, nullptr, &constants_))) {
        release();
        return fail("motion blur: pipeline state");
    }

    D3D11_TEXTURE2D_DESC plain{};
    plain.Width = back_buffer.Width;
    plain.Height = back_buffer.Height;
    plain.MipLevels = 1;
    plain.ArraySize = 1;
    plain.SampleDesc = {1, 0};
    plain.Usage = D3D11_USAGE_DEFAULT;

    // Swap-chain buffers are not shader-readable: copy (or MSAA-resolve) into
    // this typeless texture and read its raw encoded bytes through UNORM.
    auto source = plain;
    source.Format = typeless;
    source.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SHADER_RESOURCE_VIEW_DESC source_view{};
    source_view.Format = unorm;
    source_view.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    source_view.Texture2D.MipLevels = 1;
    if (FAILED(device->CreateTexture2D(&source, nullptr, &source_)) ||
        FAILED(device->CreateShaderResourceView(source_.Get(), &source_view, &source_view_))) {
        release();
        return fail("motion blur: source copy");
    }

    float32_ = allow_float32 && sum_format_ok(device, DXGI_FORMAT_R32G32B32A32_FLOAT);
    const DXGI_FORMAT sum_format =
        float32_ ? DXGI_FORMAT_R32G32B32A32_FLOAT : DXGI_FORMAT_R16G16B16A16_FLOAT;
    if (!float32_ && !sum_format_ok(device, sum_format)) {
        release();
        return fail("motion blur: no blendable float target");
    }
    auto sum = plain;
    sum.Format = sum_format;
    sum.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(device->CreateTexture2D(&sum, nullptr, &sum_)) ||
        FAILED(device->CreateRenderTargetView(sum_.Get(), nullptr, &sum_target_)) ||
        FAILED(device->CreateShaderResourceView(sum_.Get(), nullptr, &sum_view_))) {
        release();
        return fail("motion blur: sum target");
    }

    auto resolved = plain;
    resolved.Format = typeless;
    resolved.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    D3D11_RENDER_TARGET_VIEW_DESC resolved_target{};
    resolved_target.Format = unorm;
    resolved_target.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
    if (FAILED(device->CreateTexture2D(&resolved, nullptr, &resolved_)) ||
        FAILED(device->CreateRenderTargetView(resolved_.Get(), &resolved_target,
                                              &resolved_target_))) {
        release();
        return fail("motion blur: resolved target");
    }
    desc_ = back_buffer;
    samples_ = samples;
    return true;
}

bool Accumulator::draw(ID3D11DeviceContext* context, ID3D11PixelShader* shader,
                       ID3D11ShaderResourceView* input, ID3D11RenderTargetView* output,
                       ID3D11BlendState* blend, float gain) {
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(context->Map(constants_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
        return fail("motion blur: constants");
    const float values[4] = {gain, 0.0f, 0.0f, 0.0f};
    std::memcpy(mapped.pData, values, sizeof(values));
    context->Unmap(constants_.Get(), 0);

    dx11_state::StateScope scope(context);
    ID3D11RenderTargetView* targets[] = {output};
    ID3D11ShaderResourceView* no_views[dx11_state::kStateScopeSrvSlots] = {};
    // Unbind every PS input first so the output is never also bound as an SRV.
    context->PSSetShaderResources(0, dx11_state::kStateScopeSrvSlots, no_views);
    context->OMSetRenderTargets(1, targets, nullptr);
    const float factor[4] = {0, 0, 0, 0};
    context->OMSetBlendState(blend, factor, 0xffffffffu);
    context->OMSetDepthStencilState(no_depth_.Get(), 0);
    D3D11_VIEWPORT viewport{0.0f, 0.0f, float(desc_.Width), float(desc_.Height), 0.0f, 1.0f};
    context->RSSetViewports(1, &viewport);
    context->RSSetState(raster_.Get());
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context->IASetInputLayout(nullptr);
    ID3D11Buffer* no_buffer = nullptr;
    UINT zero = 0;
    context->IASetVertexBuffers(0, 1, &no_buffer, &zero, &zero);
    context->IASetIndexBuffer(nullptr, DXGI_FORMAT_UNKNOWN, 0);
    context->VSSetShader(vs_.Get(), nullptr, 0);
    context->GSSetShader(nullptr, nullptr, 0);
    context->HSSetShader(nullptr, nullptr, 0);
    context->DSSetShader(nullptr, nullptr, 0);
    context->PSSetShader(shader, nullptr, 0);
    ID3D11Buffer* constants = constants_.Get();
    context->PSSetConstantBuffers(0, 1, &constants);
    context->PSSetShaderResources(0, 1, &input);
    context->Draw(3, 0);
    // Leave no view of our textures bound when the scope restores.
    context->PSSetShaderResources(0, 1, no_views);
    return true;
}

bool Accumulator::add(ID3D11DeviceContext* context, ID3D11Texture2D* back_buffer, bool first) {
    error_ = "";
    if (!resolved_ || !context || !back_buffer)
        return fail("motion blur: not prepared");
    D3D11_TEXTURE2D_DESC desc{};
    back_buffer->GetDesc(&desc);
    if (desc.Width != desc_.Width || desc.Height != desc_.Height || desc.Format != desc_.Format ||
        desc.SampleDesc.Count != desc_.SampleDesc.Count)
        return fail("motion blur: the back buffer changed");
    if (desc.SampleDesc.Count > 1) {
        DXGI_FORMAT typeless = DXGI_FORMAT_UNKNOWN, unorm = DXGI_FORMAT_UNKNOWN;
        const DXGI_FORMAT resolve_fmt =
            (formats(desc.Format, typeless, unorm) && desc.Format == typeless) ? unorm : desc.Format;
        context->ResolveSubresource(source_.Get(), 0, back_buffer, 0, resolve_fmt);
    } else {
        context->CopyResource(source_.Get(), back_buffer);
    }
    if (first) {
        const float zero[4] = {0, 0, 0, 0};
        context->ClearRenderTargetView(sum_target_.Get(), zero);
    }
    return draw(context, add_ps_.Get(), source_view_.Get(), sum_target_.Get(), add_blend_.Get(),
                1.0f / float(samples_));
}

bool Accumulator::resolve(ID3D11DeviceContext* context, std::uint32_t count) {
    error_ = "";
    if (!resolved_ || !context)
        return fail("motion blur: not prepared");
    if (!count || count > samples_)
        return fail("motion blur: nothing to resolve");
    return draw(context, resolve_ps_.Get(), sum_view_.Get(), resolved_target_.Get(),
                opaque_blend_.Get(), float(samples_) / float(count));
}

} // namespace shutter_dx11
