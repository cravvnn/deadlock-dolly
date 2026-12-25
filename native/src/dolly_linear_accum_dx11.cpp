#include "dolly_linear_accum_dx11.hpp"

#include "dolly_dx11_state_scope.hpp"
#include "dolly_hdr_tap.hpp"
#include "dolly_odt_hlsl.hpp"

#include <d3dcompiler.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>

namespace linear_accum_dx11 {
namespace {

constexpr char kShaderBody[] = R"(
cbuffer LinearAccumParams : register(b0) {
    float4 g_param;    // x: weight or inv_total_weight, y: odt_mode, z: lut_shaper, w: lut_size
    float4 g_lut_min;  // xyz: domain min, w: has_lut (0/1)
    float4 g_lut_inv;  // xyz: 1 / (domain max - domain min), w: 0
};
Texture2D t0 : register(t0);
Texture3D lut3 : register(t1);
SamplerState linear_clamp : register(s0);

struct VOut {
    float4 pos : SV_Position;
    float2 uv  : TEXCOORD0;
};

VOut vs_main(uint vid : SV_VertexID) {
    VOut o;
    float2 uv = float2((vid << 1) & 2, vid & 2);
    o.pos = float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
    o.uv = uv;
    return o;
}

float4 ps_add_hdr(VOut i) : SV_Target {
    float4 c = t0.SampleLevel(linear_clamp, i.uv, 0.0);
    float3 lin = odt_sanitize_linear(c.rgb);
    float w = max(g_param.x, 0.0);
    return float4(lin * w, w);
}

float4 ps_resolve_hdr(VOut i) : SV_Target {
    float4 s = t0.Load(int3(i.pos.xy, 0));
    float inv_w = g_param.x;
    float3 lin = odt_sanitize_linear(s.rgb * inv_w);
    return float4(lin, 1.0);
}

float4 ps_resolve_sdr(VOut i) : SV_Target {
    float3 lin = odt_sanitize_linear(t0.Load(int3(i.pos.xy, 0)).rgb);
    float mode = g_param.y;
    float3 out_srgb;
    if (mode > 2.5 && g_lut_min.w > 0.5 && g_param.w >= 2.0) {
        float3 shaped = odt_shape_for_lut(lin, g_param.z);
        float n = g_param.w;
        float3 uvw = saturate((shaped - g_lut_min.xyz) * g_lut_inv.xyz) * ((n - 1.0) / n) + 0.5 / n;
        out_srgb = saturate(lut3.SampleLevel(linear_clamp, uvw, 0.0).rgb);
    } else {
        out_srgb = saturate(odt_apply(lin, mode));
    }
    return float4(out_srgb, 1.0);
}
)";

struct Constants {
    float param[4]{};
    float lut_min[4]{};
    float lut_inv[4]{};
};
static_assert(sizeof(Constants) == 48, "LinearAccumParams layout");

bool compile_shader(const char* entry, const char* target,
                    Microsoft::WRL::ComPtr<ID3DBlob>& code) noexcept {
    try {
        std::string src;
        src.reserve(sizeof(odt_hlsl::kOdtHelpers) + sizeof(kShaderBody));
        src.append(odt_hlsl::kOdtHelpers);
        src.append(kShaderBody);
        Microsoft::WRL::ComPtr<ID3DBlob> errors;
        return SUCCEEDED(D3DCompile(src.data(), src.size(), "linear_accum", nullptr, nullptr, entry,
                                    target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors));
    } catch (...) {
        return false;
    }
}

bool sdr_formats(DXGI_FORMAT format, DXGI_FORMAT& typeless, DXGI_FORMAT& unorm) noexcept {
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

bool format_ok(ID3D11Device* device, DXGI_FORMAT format, bool need_blend) noexcept {
    UINT support = 0;
    const UINT need = D3D11_FORMAT_SUPPORT_RENDER_TARGET | D3D11_FORMAT_SUPPORT_SHADER_LOAD |
                      (need_blend ? D3D11_FORMAT_SUPPORT_BLENDABLE : 0u);
    return SUCCEEDED(device->CheckFormatSupport(format, &support)) && (support & need) == need;
}

}  // namespace

bool Accumulator::fail(const char* message) noexcept {
    error_ = message;
    return false;
}

void Accumulator::release() noexcept {
    resolved_sdr_rtv_.Reset();
    resolved_sdr_.Reset();
    staging_hdr_.Reset();
    resolved_hdr_srv_.Reset();
    resolved_hdr_rtv_.Reset();
    resolved_hdr_.Reset();
    accum_srv_.Reset();
    accum_rtv_.Reset();
    accum_.Reset();
    constants_.Reset();
    linear_clamp_.Reset();
    no_depth_.Reset();
    raster_.Reset();
    opaque_blend_.Reset();
    add_blend_.Reset();
    resolve_sdr_ps_.Reset();
    resolve_hdr_ps_.Reset();
    add_ps_.Reset();
    vs_.Reset();
    device_.Reset();
    width_ = height_ = 0;
    sdr_format_ = DXGI_FORMAT_UNKNOWN;
}

std::size_t Accumulator::vram_bytes() const noexcept {
    if (!prepared())
        return 0;
    const std::uint64_t pixels = std::uint64_t(width_) * height_;
    // RGBA32F (16 B) + RGBA16F (8 B) + SDR UNORM (4 B) + optional RGBA16F staging (8 B).
    return std::size_t(pixels * (staging_hdr_ ? 36ull : 28ull));
}

bool Accumulator::prepare(ID3D11Device* device, std::uint32_t width, std::uint32_t height,
                          DXGI_FORMAT sdr_backbuffer_format) {
    release();
    error_ = "";
    if (!device || width == 0 || height == 0 || width > 8192 || height > 8192)
        return fail("linear shutter: invalid dimensions");
    DXGI_FORMAT typeless = DXGI_FORMAT_UNKNOWN, unorm = DXGI_FORMAT_UNKNOWN;
    if (!sdr_formats(sdr_backbuffer_format, typeless, unorm))
        return fail("linear shutter: unsupported SDR back buffer format");
    if (!format_ok(device, DXGI_FORMAT_R32G32B32A32_FLOAT, true) ||
        !format_ok(device, DXGI_FORMAT_R16G16B16A16_FLOAT, false))
        return fail("linear shutter: device lacks float32/float16 render target support");

    device_ = device;
    Ptr<ID3DBlob> code;
    if (!compile_shader("vs_main", "vs_5_0", code) ||
        FAILED(device->CreateVertexShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr,
                                          &vs_))) {
        release();
        return fail("linear shutter: vertex shader");
    }
    code.Reset();
    if (!compile_shader("ps_add_hdr", "ps_5_0", code) ||
        FAILED(device->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr,
                                         &add_ps_))) {
        release();
        return fail("linear shutter: add shader");
    }
    code.Reset();
    if (!compile_shader("ps_resolve_hdr", "ps_5_0", code) ||
        FAILED(device->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr,
                                         &resolve_hdr_ps_))) {
        release();
        return fail("linear shutter: HDR resolve shader");
    }
    code.Reset();
    if (!compile_shader("ps_resolve_sdr", "ps_5_0", code) ||
        FAILED(device->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr,
                                         &resolve_sdr_ps_))) {
        release();
        return fail("linear shutter: ODT SDR resolve shader");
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

    D3D11_SAMPLER_DESC sampler{};
    sampler.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sampler.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampler.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampler.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampler.MaxLOD = D3D11_FLOAT32_MAX;

    D3D11_BUFFER_DESC cb{};
    cb.ByteWidth = sizeof(Constants);
    cb.Usage = D3D11_USAGE_DYNAMIC;
    cb.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cb.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;

    if (FAILED(device->CreateBlendState(&add, &add_blend_)) ||
        FAILED(device->CreateBlendState(&opaque, &opaque_blend_)) ||
        FAILED(device->CreateRasterizerState(&raster, &raster_)) ||
        FAILED(device->CreateDepthStencilState(&depth, &no_depth_)) ||
        FAILED(device->CreateSamplerState(&sampler, &linear_clamp_)) ||
        FAILED(device->CreateBuffer(&cb, nullptr, &constants_))) {
        release();
        return fail("linear shutter: pipeline state");
    }

    D3D11_TEXTURE2D_DESC base{};
    base.Width = width;
    base.Height = height;
    base.MipLevels = 1;
    base.ArraySize = 1;
    base.SampleDesc = {1, 0};
    base.Usage = D3D11_USAGE_DEFAULT;
    base.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;

    auto acc = base;
    acc.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
    if (FAILED(device->CreateTexture2D(&acc, nullptr, &accum_)) ||
        FAILED(device->CreateRenderTargetView(accum_.Get(), nullptr, &accum_rtv_)) ||
        FAILED(device->CreateShaderResourceView(accum_.Get(), nullptr, &accum_srv_))) {
        release();
        return fail("linear shutter: RGBA32F accumulator target");
    }

    auto hdr = base;
    hdr.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    if (FAILED(device->CreateTexture2D(&hdr, nullptr, &resolved_hdr_)) ||
        FAILED(device->CreateRenderTargetView(resolved_hdr_.Get(), nullptr, &resolved_hdr_rtv_)) ||
        FAILED(device->CreateShaderResourceView(resolved_hdr_.Get(), nullptr,
                                                &resolved_hdr_srv_))) {
        release();
        return fail("linear shutter: RGBA16F resolved target");
    }

    auto sdr = base;
    sdr.Format = typeless;
    D3D11_RENDER_TARGET_VIEW_DESC rtv{};
    rtv.Format = unorm;
    rtv.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
    if (FAILED(device->CreateTexture2D(&sdr, nullptr, &resolved_sdr_)) ||
        FAILED(device->CreateRenderTargetView(resolved_sdr_.Get(), &rtv, &resolved_sdr_rtv_))) {
        release();
        return fail("linear shutter: SDR resolved target");
    }

    width_ = width;
    height_ = height;
    sdr_format_ = sdr_backbuffer_format;
    return true;
}

bool Accumulator::add_hdr(ID3D11DeviceContext* context, ID3D11ShaderResourceView* hdr_srv,
                          float weight, bool first) {
    error_ = "";
    if (!prepared() || !context || !hdr_srv || !(weight > 0.0f) || !std::isfinite(weight))
        return fail("linear shutter: invalid add_hdr call");

    if (first) {
        const float zero[4] = {0.0f, 0.0f, 0.0f, 0.0f};
        context->ClearRenderTargetView(accum_rtv_.Get(), zero);
    }

    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(context->Map(constants_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
        return fail("linear shutter: map constants");
    Constants c{};
    c.param[0] = weight;
    std::memcpy(mapped.pData, &c, sizeof(c));
    context->Unmap(constants_.Get(), 0);

    dx11_state::StateScope scope(context);
    ID3D11ShaderResourceView* no_views[dx11_state::kStateScopeSrvSlots] = {};
    context->PSSetShaderResources(0, dx11_state::kStateScopeSrvSlots, no_views);
    ID3D11RenderTargetView* target = accum_rtv_.Get();
    context->OMSetRenderTargets(1, &target, nullptr);
    const float factor[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    context->OMSetBlendState(add_blend_.Get(), factor, 0xffffffffu);
    context->OMSetDepthStencilState(no_depth_.Get(), 0);
    const D3D11_VIEWPORT vp{0.0f, 0.0f, float(width_), float(height_), 0.0f, 1.0f};
    context->RSSetViewports(1, &vp);
    context->RSSetState(raster_.Get());
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context->IASetInputLayout(nullptr);
    ID3D11Buffer* no_vb = nullptr;
    UINT zero_u = 0;
    context->IASetVertexBuffers(0, 1, &no_vb, &zero_u, &zero_u);
    context->IASetIndexBuffer(nullptr, DXGI_FORMAT_UNKNOWN, 0);
    context->VSSetShader(vs_.Get(), nullptr, 0);
    context->GSSetShader(nullptr, nullptr, 0);
    context->HSSetShader(nullptr, nullptr, 0);
    context->DSSetShader(nullptr, nullptr, 0);
    context->PSSetShader(add_ps_.Get(), nullptr, 0);
    ID3D11Buffer* cb = constants_.Get();
    context->PSSetConstantBuffers(0, 1, &cb);
    ID3D11SamplerState* smp = linear_clamp_.Get();
    context->PSSetSamplers(0, 1, &smp);
    context->PSSetShaderResources(0, 1, &hdr_srv);
    context->Draw(3, 0);
    context->PSSetShaderResources(0, 1, no_views);
    return true;
}

bool Accumulator::resolve(ID3D11DeviceContext* context, float total_weight, std::uint32_t odt_mode,
                          std::uint32_t lut_shaper, ID3D11ShaderResourceView* lut_srv, int lut_size,
                          const float* lut_min, const float* lut_max) {
    error_ = "";
    if (!prepared() || !context || !(total_weight > 0.0f) || !std::isfinite(total_weight))
        return fail("linear shutter: invalid resolve call");

    Constants c{};
    c.param[0] = 1.0f / total_weight;
    c.param[1] = float(std::min<std::uint32_t>(odt_mode, odt_hlsl::kOdtMax));
    c.param[2] = float(std::min<std::uint32_t>(lut_shaper, odt_hlsl::kShaperMax));
    c.param[3] = float(lut_size >= 2 ? lut_size : 0);
    c.lut_min[3] = (lut_srv && lut_size >= 2) ? 1.0f : 0.0f;
    for (int i = 0; i < 3; ++i) {
        const float lo = lut_min ? lut_min[i] : 0.0f;
        const float hi = lut_max ? lut_max[i] : 1.0f;
        c.lut_min[i] = lo;
        const float span = hi - lo;
        c.lut_inv[i] = span > 1e-6f ? (1.0f / span) : 1.0f;
    }

    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(context->Map(constants_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
        return fail("linear shutter: map constants");
    std::memcpy(mapped.pData, &c, sizeof(c));
    context->Unmap(constants_.Get(), 0);

    dx11_state::StateScope scope(context);
    ID3D11ShaderResourceView* no_views[dx11_state::kStateScopeSrvSlots] = {};
    const float factor[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    const D3D11_VIEWPORT vp{0.0f, 0.0f, float(width_), float(height_), 0.0f, 1.0f};
    ID3D11Buffer* no_vb = nullptr;
    UINT zero_u = 0;
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context->IASetInputLayout(nullptr);
    context->IASetVertexBuffers(0, 1, &no_vb, &zero_u, &zero_u);
    context->IASetIndexBuffer(nullptr, DXGI_FORMAT_UNKNOWN, 0);
    context->OMSetBlendState(opaque_blend_.Get(), factor, 0xffffffffu);
    context->OMSetDepthStencilState(no_depth_.Get(), 0);
    context->RSSetViewports(1, &vp);
    context->RSSetState(raster_.Get());
    context->VSSetShader(vs_.Get(), nullptr, 0);
    context->GSSetShader(nullptr, nullptr, 0);
    context->HSSetShader(nullptr, nullptr, 0);
    context->DSSetShader(nullptr, nullptr, 0);
    ID3D11Buffer* cb = constants_.Get();
    context->PSSetConstantBuffers(0, 1, &cb);
    ID3D11SamplerState* smp = linear_clamp_.Get();
    context->PSSetSamplers(0, 1, &smp);

    // Pass 1: Normalize RGBA32F sum -> RGBA16F scene-linear Beauty HDR.
    context->PSSetShaderResources(0, dx11_state::kStateScopeSrvSlots, no_views);
    ID3D11RenderTargetView* hdr_rtv = resolved_hdr_rtv_.Get();
    context->OMSetRenderTargets(1, &hdr_rtv, nullptr);
    ID3D11ShaderResourceView* acc_srv = accum_srv_.Get();
    context->PSSetShaderResources(0, 1, &acc_srv);
    context->PSSetShader(resolve_hdr_ps_.Get(), nullptr, 0);
    context->Draw(3, 0);

    // Pass 2: Apply selected ODT -> SDR UNORM output.
    context->PSSetShaderResources(0, dx11_state::kStateScopeSrvSlots, no_views);
    ID3D11RenderTargetView* sdr_rtv = resolved_sdr_rtv_.Get();
    context->OMSetRenderTargets(1, &sdr_rtv, nullptr);
    ID3D11ShaderResourceView* srvs[2] = {resolved_hdr_srv_.Get(), lut_srv};
    context->PSSetShaderResources(0, 2, srvs);
    context->PSSetShader(resolve_sdr_ps_.Get(), nullptr, 0);
    context->Draw(3, 0);
    context->PSSetShaderResources(0, 2, no_views);
    return true;
}

bool Accumulator::ensure_hdr_staging(ID3D11Device* device) noexcept {
    if (staging_hdr_)
        return true;
    if (!device || width_ == 0 || height_ == 0)
        return false;
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = width_;
    desc.Height = height_;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    desc.SampleDesc = {1, 0};
    desc.Usage = D3D11_USAGE_STAGING;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    return SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &staging_hdr_));
}

bool Accumulator::readback_hdr(ID3D11Device* device, ID3D11DeviceContext* context,
                               dolly::hdr_tap::TapPoint tap_point, bool require_hdr_proof,
                               bool session_already_proven, dolly::hdr_tap::CapturedFrame& out) {
    out = dolly::hdr_tap::CapturedFrame{};
    error_ = "";
    if (!prepared() || !device || !context)
        return fail("linear shutter: not prepared for HDR readback");
    if (!ensure_hdr_staging(device))
        return fail("linear shutter: could not create RGBA16F staging texture");
    context->CopyResource(staging_hdr_.Get(), resolved_hdr_.Get());
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(context->Map(staging_hdr_.Get(), 0, D3D11_MAP_READ, 0, &mapped)) || !mapped.pData)
        return fail("linear shutter: could not map RGBA16F staging texture");
    const std::size_t row_bytes = std::size_t(width_) * 8u;
    if (mapped.RowPitch < row_bytes) {
        context->Unmap(staging_hdr_.Get(), 0);
        return fail("linear shutter: invalid RGBA16F row pitch");
    }
    out.width = width_;
    out.height = height_;
    out.format = static_cast<std::uint32_t>(DXGI_FORMAT_R16G16B16A16_FLOAT);
    out.tap_point = tap_point;
    out.rgba16f.resize(std::size_t(width_) * std::size_t(height_) * 4u);
    auto* dst = reinterpret_cast<std::uint8_t*>(out.rgba16f.data());
    const auto* src = static_cast<const std::uint8_t*>(mapped.pData);
    for (std::uint32_t y = 0; y < height_; ++y) {
        std::memcpy(dst + std::size_t(y) * row_bytes, src + std::size_t(y) * mapped.RowPitch,
                    row_bytes);
    }
    context->Unmap(staging_hdr_.Get(), 0);
    out.proof = dolly::hdr_tap::analyze_rgba16f_proof(out.rgba16f.data(), width_, height_,
                                                      session_already_proven);
    if (require_hdr_proof && !out.proof.proven_hdr) {
        out = dolly::hdr_tap::CapturedFrame{};
        return fail("linear shutter: resolved RGBA16F failed >1.0 scene-linear proof");
    }
    return true;
}

}  // namespace linear_accum_dx11
