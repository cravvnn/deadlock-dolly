#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "dolly_crypto_dx11.hpp"

#include "dolly_player_material_matte.hpp"

#include <d3d11_1.h>
#include <d3dcompiler.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>

namespace dolly::crypto_dx11 {
namespace {

template <class T> void safe_release(T*& p) noexcept {
    if (p) {
        p->Release();
        p = nullptr;
    }
}

struct ParamsCB {
    std::uint32_t width;
    std::uint32_t height;
    std::uint32_t lut_count;
    std::uint32_t pad0;
    float sample_weight;
    float total_weight;
    float pad1[2];
};
static_assert(sizeof(ParamsCB) == 32, "16-byte aligned CB");

struct DrawCB {
    float uid_f;
    float weight;
    float pad0;
    float pad1;
};
static_assert(sizeof(DrawCB) == 16, "16-byte aligned DrawCB");

struct CsStateGuard {
    ID3D11DeviceContext* ctx = nullptr;
    ID3D11ComputeShader* cs = nullptr;
    ID3D11Buffer* cb0 = nullptr;
    ID3D11ShaderResourceView* srvs[2]{};
    ID3D11UnorderedAccessView* uavs[4]{};
    ID3D11RenderTargetView* rtvs[8]{};
    ID3D11DepthStencilView* dsv = nullptr;
    bool restore_om = false;

    CsStateGuard(ID3D11DeviceContext* c, bool save_om) noexcept : ctx(c), restore_om(save_om) {
        if (!ctx)
            return;
        ctx->CSGetShader(&cs, nullptr, nullptr);
        ctx->CSGetConstantBuffers(0, 1, &cb0);
        ctx->CSGetShaderResources(0, 2, srvs);
        ctx->CSGetUnorderedAccessViews(0, 4, uavs);
        if (restore_om)
            ctx->OMGetRenderTargets(8, rtvs, &dsv);
    }
    ~CsStateGuard() noexcept {
        if (!ctx)
            return;
        ID3D11ShaderResourceView* null_srvs[2]{};
        ID3D11UnorderedAccessView* null_uavs[4]{};
        ctx->CSSetShaderResources(0, 2, null_srvs);
        ctx->CSSetUnorderedAccessViews(0, 4, null_uavs, nullptr);
        ctx->CSSetShader(cs, nullptr, 0);
        ctx->CSSetConstantBuffers(0, 1, &cb0);
        ctx->CSSetShaderResources(0, 2, srvs);
        ctx->CSSetUnorderedAccessViews(0, 4, uavs, nullptr);
        if (restore_om)
            ctx->OMSetRenderTargets(8, rtvs, dsv);
        safe_release(cs);
        safe_release(cb0);
        for (auto*& s : srvs)
            safe_release(s);
        for (auto*& u : uavs)
            safe_release(u);
        for (auto*& r : rtvs)
            safe_release(r);
        safe_release(dsv);
    }
};

// Keep HLSL literals comfortably below MSVC's 16,380-byte C2026 limit.
const char* kCryptoShaderPartA = R"HLSL(
struct RankEntry {
    uint uid;
    float cov;
};

cbuffer ParamsCB : register(b0) {
    uint c_width;
    uint c_height;
    uint c_lut_count;
    uint c_pad0;
    float c_sample_weight;
    float c_total_weight;
    float2 c_pad1;
};

Texture2D<float2> t_id : register(t0);
StructuredBuffer<uint> t_uid_lut : register(t1);

RWStructuredBuffer<RankEntry> u_accum : register(u0);
RWTexture2D<float4> u_out0 : register(u1);
RWTexture2D<float4> u_out1 : register(u2);
RWTexture2D<float4> u_out2 : register(u3);

[numthreads(8, 8, 1)]
void CryptoClearCS(uint3 dtid : SV_DispatchThreadID) {
    if (dtid.x >= c_width || dtid.y >= c_height) return;
    uint base = (dtid.y * c_width + dtid.x) * 6u;
    [unroll]
    for (uint i = 0u; i < 6u; ++i) {
        RankEntry z;
        z.uid = 0u;
        z.cov = 0.0f;
        u_accum[base + i] = z;
    }
}

[numthreads(8, 8, 1)]
void CryptoDepositCS(uint3 dtid : SV_DispatchThreadID) {
    if (dtid.x >= c_width || dtid.y >= c_height) return;
    float2 sample_val = t_id.Load(int3(dtid.xy, 0));
    // C3: uid is stored as an exact normal float32 (1..65536 < 2^24) so real GPU
    // ROP flush-to-zero (FTZ) on subnormals never zeroes Cryptomatte IDs.
    uint uid = (sample_val.x >= 0.5f && sample_val.x <= 65536.5f) ? (uint)round(sample_val.x) : 0u;
    float w = sample_val.y * c_sample_weight;
    if (uid == 0u || !(w > 0.0f) || isnan(w) || isinf(w)) return;

    uint base = (dtid.y * c_width + dtid.x) * 6u;
    RankEntry r[6];
    uint min_idx = 0u;
    float min_cov = 3.4e38f;
    int empty_idx = -1;
    int match_idx = -1;

    [unroll]
    for (uint i = 0u; i < 6u; ++i) {
        r[i] = u_accum[base + i];
        if (r[i].uid == uid) {
            match_idx = (int)i;
        }
        if (r[i].uid == 0u && empty_idx < 0) {
            empty_idx = (int)i;
        }
        if (r[i].cov < min_cov) {
            min_cov = r[i].cov;
            min_idx = i;
        }
    }

    if (match_idx >= 0) {
        r[match_idx].cov += w;
        u_accum[base + (uint)match_idx] = r[match_idx];
    } else if (empty_idx >= 0) {
        RankEntry e;
        e.uid = uid;
        e.cov = w;
        u_accum[base + (uint)empty_idx] = e;
    } else if (w > min_cov) {
        RankEntry e;
        e.uid = uid;
        e.cov = w;
        u_accum[base + min_idx] = e;
    }
}
)HLSL";

const char* kCryptoShaderPartB = R"HLSL(
[numthreads(8, 8, 1)]
void CryptoResolveCS(uint3 dtid : SV_DispatchThreadID) {
    if (dtid.x >= c_width || dtid.y >= c_height) return;
    uint base = (dtid.y * c_width + dtid.x) * 6u;

    uint h_arr[6];
    float c_arr[6];
    uint count = 0u;

    [unroll]
    for (uint k = 0u; k < 6u; ++k) {
        h_arr[k] = 0u;
        c_arr[k] = 0.0f;
    }

    // Map each UID through uid_to_hash LUT and merge duplicate layer hashes.
    for (uint i = 0u; i < 6u; ++i) {
        RankEntry e = u_accum[base + i];
        if (e.uid == 0u || e.uid >= c_lut_count || !(e.cov > 0.0f)) continue;
        uint h = t_uid_lut[e.uid];
        if (h == 0u) continue;
        bool merged = false;
        for (uint j = 0u; j < count; ++j) {
            if (h_arr[j] == h) {
                c_arr[j] += e.cov;
                merged = true;
                break;
            }
        }
        if (!merged && count < 6u) {
            h_arr[count] = h;
            c_arr[count] = e.cov;
            ++count;
        }
    }

    // Deterministic descending insertion sort by coverage (tie-break by smaller hash).
    for (uint a = 1u; a < count; ++a) {
        uint kh = h_arr[a];
        float kc = c_arr[a];
        int b = (int)a - 1;
        while (b >= 0 && (c_arr[b] < kc || (c_arr[b] == kc && h_arr[b] > kh))) {
            h_arr[b + 1] = h_arr[b];
            c_arr[b + 1] = c_arr[b];
            --b;
        }
        h_arr[b + 1] = kh;
        c_arr[b + 1] = kc;
    }

    float inv_total = 1.0f / max(c_total_weight, 1e-6f);
    float sum_cov = 0.0f;
    [unroll]
    for (uint m = 0u; m < 6u; ++m) {
        c_arr[m] = (m < count) ? max(0.0f, c_arr[m] * inv_total) : 0.0f;
        sum_cov += c_arr[m];
    }
    if (sum_cov > 1.0f) {
        float renorm = 1.0f / sum_cov;
        [unroll]
        for (uint n = 0u; n < 6u; ++n) {
            c_arr[n] *= renorm;
        }
    }

    u_out0[dtid.xy] = float4(asfloat(h_arr[0]), c_arr[0], asfloat(h_arr[1]), c_arr[1]);
    u_out1[dtid.xy] = float4(asfloat(h_arr[2]), c_arr[2], asfloat(h_arr[3]), c_arr[3]);
    u_out2[dtid.xy] = float4(asfloat(h_arr[4]), c_arr[4], asfloat(h_arr[5]), c_arr[5]);
}
)HLSL";

const char* kSolidIdPs = R"HLSL(
cbuffer DrawCB : register(b0) {
    float4 c_id_val;
};
float4 CryptoSolidPS() : SV_Target0 {
    return c_id_val;
}
)HLSL";

}  // namespace

void DrawStateGuard::capture_ps_cb(ID3D11DeviceContext* c, unsigned slot) noexcept {
    cb_slot = slot;
    prev_cb = nullptr;
    prev_cb_first = 0u;
    prev_cb_count = 0u;
    has_cb1 = false;
    if (!c)
        return;
    ID3D11DeviceContext1* ctx1 = nullptr;
    if (SUCCEEDED(c->QueryInterface(__uuidof(ID3D11DeviceContext1),
                                    reinterpret_cast<void**>(&ctx1))) &&
        ctx1) {
        UINT first = 0u;
        UINT count = 0u;
        ctx1->PSGetConstantBuffers1(slot, 1u, &prev_cb, &first, &count);
        prev_cb_first = first;
        prev_cb_count = count;
        has_cb1 = true;
        ctx1->Release();
    } else {
        c->PSGetConstantBuffers(slot, 1u, &prev_cb);
    }
}

void DrawStateGuard::restore() noexcept {
    if (!active || !ctx)
        return;
    if (has_om_uav && uav_start < 8u) {
        UINT keep_counts[8] = {UINT(-1), UINT(-1), UINT(-1), UINT(-1),
                               UINT(-1), UINT(-1), UINT(-1), UINT(-1)};
        ctx->OMSetRenderTargetsAndUnorderedAccessViews(
            uav_start, prev_rtvs, prev_dsv, uav_start, 8u - uav_start, &prev_uavs[uav_start],
            keep_counts);
    } else {
        ctx->OMSetRenderTargets(8u, prev_rtvs, prev_dsv);
    }
    ctx->OMSetDepthStencilState(prev_ds, prev_stencil_ref);
    ctx->OMSetBlendState(prev_blend, prev_blend_factor, prev_sample_mask);
    ctx->PSSetShader(prev_ps, nullptr, 0u);
    if (has_cb1 && prev_cb && prev_cb_count > 0u) {
        ID3D11DeviceContext1* ctx1 = nullptr;
        if (SUCCEEDED(ctx->QueryInterface(__uuidof(ID3D11DeviceContext1),
                                          reinterpret_cast<void**>(&ctx1))) &&
            ctx1) {
            const UINT first = prev_cb_first;
            const UINT count = prev_cb_count;
            ctx1->PSSetConstantBuffers1(cb_slot, 1u, &prev_cb, &first, &count);
            ctx1->Release();
        } else {
            ctx->PSSetConstantBuffers(cb_slot, 1u, &prev_cb);
        }
    } else {
        ctx->PSSetConstantBuffers(cb_slot, 1u, &prev_cb);
    }

    for (auto*& rtv : prev_rtvs)
        safe_release(rtv);
    for (auto*& uav : prev_uavs)
        safe_release(uav);
    safe_release(prev_dsv);
    safe_release(prev_ds);
    safe_release(prev_blend);
    safe_release(prev_ps);
    safe_release(prev_cb);
    ctx = nullptr;
    uav_start = 8u;
    prev_cb_first = 0u;
    prev_cb_count = 0u;
    has_cb1 = false;
    has_om_uav = false;
    active = false;
}

void Accumulator::set_error(const char* msg) noexcept {
    if (!msg)
        msg = "Cryptomatte DX11 error";
    std::snprintf(error_, sizeof(error_), "%s", msg);
}

bool Accumulator::compile_shaders(ID3D11Device* device) noexcept {
    try {
        std::string cs_src(kCryptoShaderPartA);
        cs_src += kCryptoShaderPartB;

        auto compile_cs = [&](const char* entry, ID3D11ComputeShader** out) -> bool {
            ID3DBlob* blob = nullptr;
            ID3DBlob* err = nullptr;
            const HRESULT hr = D3DCompile(cs_src.data(), cs_src.size(), "dolly_crypto_accum.hlsl",
                                          nullptr, nullptr, entry, "cs_5_0",
                                          D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &blob, &err);
            if (FAILED(hr) || !blob) {
                if (err && err->GetBufferPointer()) {
                    set_error(static_cast<const char*>(err->GetBufferPointer()));
                } else {
                    set_error("Failed compiling Cryptomatte compute shader");
                }
                safe_release(blob);
                safe_release(err);
                return false;
            }
            safe_release(err);
            const HRESULT chr = device->CreateComputeShader(
                blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, out);
            safe_release(blob);
            if (FAILED(chr)) {
                set_error("CreateComputeShader failed for Cryptomatte");
                return false;
            }
            return true;
        };

        if (!compile_cs("CryptoClearCS", &clear_cs_) ||
            !compile_cs("CryptoDepositCS", &deposit_cs_) ||
            !compile_cs("CryptoResolveCS", &resolve_cs_)) {
            return false;
        }

        ID3DBlob* ps_blob = nullptr;
        ID3DBlob* ps_err = nullptr;
        const HRESULT hr = D3DCompile(kSolidIdPs, std::strlen(kSolidIdPs), "dolly_crypto_ps.hlsl",
                                      nullptr, nullptr, "CryptoSolidPS", "ps_5_0",
                                      D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &ps_blob, &ps_err);
        safe_release(ps_err);
        if (FAILED(hr) || !ps_blob) {
            safe_release(ps_blob);
            set_error("Failed compiling Cryptomatte fallback PS");
            return false;
        }
        const HRESULT phr = device->CreatePixelShader(
            ps_blob->GetBufferPointer(), ps_blob->GetBufferSize(), nullptr, &solid_ps_);
        safe_release(ps_blob);
        if (FAILED(phr)) {
            set_error("CreatePixelShader failed for Cryptomatte fallback");
            return false;
        }
        return true;
    } catch (...) {
        set_error("Out of memory compiling Cryptomatte shaders");
        return false;
    }
}

bool Accumulator::prepare(ID3D11Device* device,
                          std::uint32_t width,
                          std::uint32_t height) noexcept {
    if (!device || width == 0u || height == 0u || width > 16384u || height > 16384u) {
        set_error("Invalid Cryptomatte dimensions");
        return false;
    }
    if (ready_ && device_ == device && width_ == width && height_ == height)
        return true;
    release();

    if (!compile_shaders(device)) {
        release();
        return false;
    }

    // 1. Per-sample ID target (R32G32_FLOAT: id_u32_as_float, weight_f32).
    D3D11_TEXTURE2D_DESC id_desc{};
    id_desc.Width = width;
    id_desc.Height = height;
    id_desc.MipLevels = 1;
    id_desc.ArraySize = 1;
    id_desc.Format = DXGI_FORMAT_R32G32_FLOAT;
    id_desc.SampleDesc = {1, 0};
    id_desc.Usage = D3D11_USAGE_DEFAULT;
    id_desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(device->CreateTexture2D(&id_desc, nullptr, &id_tex_)) ||
        FAILED(device->CreateRenderTargetView(id_tex_, nullptr, &id_rtv_)) ||
        FAILED(device->CreateShaderResourceView(id_tex_, nullptr, &id_srv_))) {
        set_error("Failed creating Cryptomatte ID render target");
        release();
        return false;
    }

    // 2. Single-UID Rank-6 GPU accumulator buffer (width * height * 6 * 8 B).
    const std::uint64_t total_entries =
        static_cast<std::uint64_t>(width) * height * crypto::kRankCount;
    const std::uint64_t total_bytes = total_entries * 8ull;
    if (total_bytes > 0x7FFFFFFFull) {
        set_error("Cryptomatte accumulator exceeds DX11 2 GB structured buffer limit");
        release();
        return false;
    }
    D3D11_BUFFER_DESC acc_desc{};
    acc_desc.ByteWidth = static_cast<UINT>(total_bytes);
    acc_desc.Usage = D3D11_USAGE_DEFAULT;
    acc_desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
    acc_desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
    acc_desc.StructureByteStride = 8u;
    D3D11_UNORDERED_ACCESS_VIEW_DESC uav_desc{};
    uav_desc.Format = DXGI_FORMAT_UNKNOWN;
    uav_desc.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
    uav_desc.Buffer.FirstElement = 0;
    uav_desc.Buffer.NumElements = static_cast<UINT>(total_entries);
    if (FAILED(device->CreateBuffer(&acc_desc, nullptr, &accum_buf_)) ||
        FAILED(device->CreateUnorderedAccessView(accum_buf_, &uav_desc, &accum_uav_))) {
        set_error("Failed creating Cryptomatte Rank-6 GPU accumulator");
        release();
        return false;
    }

    // 3. Dynamic UID -> layer hash lookup table (65,537 uint32 entries).
    D3D11_BUFFER_DESC lut_desc{};
    lut_desc.ByteWidth = (crypto::kMaxUniqueIds + 1u) * sizeof(std::uint32_t);
    lut_desc.Usage = D3D11_USAGE_DYNAMIC;
    lut_desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    lut_desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    lut_desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
    lut_desc.StructureByteStride = sizeof(std::uint32_t);
    D3D11_SHADER_RESOURCE_VIEW_DESC lut_srv_desc{};
    lut_srv_desc.Format = DXGI_FORMAT_UNKNOWN;
    lut_srv_desc.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
    lut_srv_desc.Buffer.FirstElement = 0;
    lut_srv_desc.Buffer.NumElements = crypto::kMaxUniqueIds + 1u;
    if (FAILED(device->CreateBuffer(&lut_desc, nullptr, &lut_buf_)) ||
        FAILED(device->CreateShaderResourceView(lut_buf_, &lut_srv_desc, &lut_srv_))) {
        set_error("Failed creating Cryptomatte UID LUT buffer");
        release();
        return false;
    }

    // 4. Constant buffers.
    D3D11_BUFFER_DESC cb_desc{};
    cb_desc.ByteWidth = sizeof(ParamsCB);
    cb_desc.Usage = D3D11_USAGE_DYNAMIC;
    cb_desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cb_desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(device->CreateBuffer(&cb_desc, nullptr, &params_cb_))) {
        set_error("Failed creating Cryptomatte params CB");
        release();
        return false;
    }
    cb_desc.ByteWidth = sizeof(DrawCB);
    if (FAILED(device->CreateBuffer(&cb_desc, nullptr, &draw_cb_))) {
        set_error("Failed creating Cryptomatte draw CB");
        release();
        return false;
    }

    // 5. Three RGBA32F resolve output textures + one reusable staging texture.
    D3D11_TEXTURE2D_DESC out_desc{};
    out_desc.Width = width;
    out_desc.Height = height;
    out_desc.MipLevels = 1;
    out_desc.ArraySize = 1;
    out_desc.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
    out_desc.SampleDesc = {1, 0};
    out_desc.Usage = D3D11_USAGE_DEFAULT;
    out_desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
    for (std::uint32_t i = 0; i < crypto::kRankPairs; ++i) {
        if (FAILED(device->CreateTexture2D(&out_desc, nullptr, &out_tex_[i])) ||
            FAILED(device->CreateUnorderedAccessView(out_tex_[i], nullptr, &out_uav_[i]))) {
            set_error("Failed creating Cryptomatte RGBA32F output target");
            release();
            return false;
        }
    }
    D3D11_TEXTURE2D_DESC stg_desc = out_desc;
    stg_desc.Usage = D3D11_USAGE_STAGING;
    stg_desc.BindFlags = 0;
    stg_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    if (FAILED(device->CreateTexture2D(&stg_desc, nullptr, &staging_tex_))) {
        set_error("Failed creating Cryptomatte staging texture");
        release();
        return false;
    }

    // 6. Fixed render states for ID re-issue draws (opaque overwrite, depth read-only).
    D3D11_BLEND_DESC blend_desc{};
    blend_desc.RenderTarget[0].BlendEnable = FALSE;
    blend_desc.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    if (FAILED(device->CreateBlendState(&blend_desc, &opaque_blend_))) {
        set_error("Failed creating Cryptomatte blend state");
        release();
        return false;
    }

    auto make_ds = [&](bool enable, D3D11_COMPARISON_FUNC func,
                       ID3D11DepthStencilState** out) -> bool {
        D3D11_DEPTH_STENCIL_DESC dsd{};
        dsd.DepthEnable = enable ? TRUE : FALSE;
        dsd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
        dsd.DepthFunc = func;
        dsd.StencilEnable = FALSE;
        return SUCCEEDED(device->CreateDepthStencilState(&dsd, out));
    };
    if (!make_ds(true, D3D11_COMPARISON_GREATER_EQUAL, &ds_greater_eq_) ||
        !make_ds(true, D3D11_COMPARISON_LESS_EQUAL, &ds_less_eq_) ||
        !make_ds(true, D3D11_COMPARISON_EQUAL, &ds_equal_) ||
        !make_ds(false, D3D11_COMPARISON_ALWAYS, &ds_disabled_)) {
        set_error("Failed creating Cryptomatte depth-stencil states");
        release();
        return false;
    }

    device_ = device;
    width_ = width;
    height_ = height;
    ready_ = true;
    error_[0] = '\0';
    return true;
}

void Accumulator::release() noexcept {
    for (auto& kv : ps_cache_) {
        safe_release(kv.second.ps);
    }
    ps_cache_.clear();

    safe_release(ds_disabled_);
    safe_release(ds_equal_);
    safe_release(ds_less_eq_);
    safe_release(ds_greater_eq_);
    safe_release(opaque_blend_);

    safe_release(solid_ps_);
    safe_release(resolve_cs_);
    safe_release(deposit_cs_);
    safe_release(clear_cs_);

    safe_release(staging_tex_);
    for (std::uint32_t i = 0; i < crypto::kRankPairs; ++i) {
        safe_release(out_uav_[i]);
        safe_release(out_tex_[i]);
    }

    safe_release(draw_cb_);
    safe_release(params_cb_);
    safe_release(lut_srv_);
    safe_release(lut_buf_);
    safe_release(accum_uav_);
    safe_release(accum_buf_);
    safe_release(id_srv_);
    safe_release(id_rtv_);
    safe_release(id_tex_);

    device_ = nullptr;
    width_ = 0;
    height_ = 0;
    ready_ = false;
}

bool Accumulator::begin_frame(ID3D11DeviceContext* ctx) noexcept {
    if (!ready_ || !ctx)
        return false;
    CsStateGuard cs_guard(ctx, false);
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(ctx->Map(params_cb_, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
        return false;
    ParamsCB cb{};
    cb.width = width_;
    cb.height = height_;
    std::memcpy(mapped.pData, &cb, sizeof(cb));
    ctx->Unmap(params_cb_, 0);

    ID3D11UnorderedAccessView* uav = accum_uav_;
    ctx->CSSetShader(clear_cs_, nullptr, 0);
    ctx->CSSetConstantBuffers(0, 1, &params_cb_);
    ctx->CSSetUnorderedAccessViews(0, 1, &uav, nullptr);
    ctx->Dispatch((width_ + 7u) / 8u, (height_ + 7u) / 8u, 1u);
    return true;
}

bool Accumulator::begin_sample(ID3D11DeviceContext* ctx) noexcept {
    if (!ready_ || !ctx)
        return false;
    const float zeros[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    ctx->ClearRenderTargetView(id_rtv_, zeros);
    return true;
}

bool Accumulator::has_cached_ps(ID3D11PixelShader* original_ps,
                                std::uint64_t ps_tag) const noexcept {
    if (!original_ps)
        return true;
    const auto key = reinterpret_cast<std::uintptr_t>(original_ps);
    const auto it = ps_cache_.find(key);
    return it != ps_cache_.end() && it->second.tag == ps_tag;
}

ID3D11PixelShader* Accumulator::resolve_patched_ps(ID3D11Device* device,
                                                   ID3D11PixelShader* original_ps,
                                                   const void* ps_bytes,
                                                   std::size_t ps_size,
                                                   std::uint64_t ps_tag,
                                                   UINT& out_cb_slot) noexcept {
    out_cb_slot = 0u;
    if (!device || !original_ps)
        return solid_ps_;

    const auto key = reinterpret_cast<std::uintptr_t>(original_ps);
    if (auto it = ps_cache_.find(key); it != ps_cache_.end()) {
        if (it->second.tag == ps_tag) {
            if (it->second.valid && it->second.ps) {
                out_cb_slot = it->second.cb_slot;
                return it->second.ps;
            }
            return solid_ps_;
        }
        // COM pointer recycled with different content tag: evict stale entry.
        safe_release(it->second.ps);
        ps_cache_.erase(it);
    }

    if (!ps_bytes || ps_size < 36u)
        return solid_ps_;

    if (ps_cache_.size() >= kPsCacheLimit) {
        auto victim = ps_cache_.begin();
        safe_release(victim->second.ps);
        ps_cache_.erase(victim);
    }

    if (!player_capture::dxbc_ps_needs_custom_ps(ps_bytes, ps_size)) {
        CachedPs entry{};
        entry.tag = ps_tag;
        entry.valid = false;
        ps_cache_.emplace(key, entry);
        return solid_ps_;
    }

    UINT chosen_slot = 0u;
    const auto patched = player_capture::material_crypto_id(ps_bytes, ps_size, chosen_slot);
    CachedPs entry{};
    entry.tag = ps_tag;
    if (!patched.empty()) {
        ID3D11PixelShader* created = nullptr;
        if (SUCCEEDED(device->CreatePixelShader(patched.data(), patched.size(), nullptr, &created)) &&
            created) {
            entry.ps = created;
            entry.cb_slot = chosen_slot;
            entry.valid = true;
        }
    }
    ps_cache_.emplace(key, entry);
    if (entry.valid && entry.ps) {
        out_cb_slot = entry.cb_slot;
        return entry.ps;
    }
    return solid_ps_;
}

bool Accumulator::bind_draw(ID3D11Device* device,
                            ID3D11DeviceContext* ctx,
                            std::uint32_t uid,
                            float weight,
                            ID3D11PixelShader* original_ps,
                            const void* ps_bytes,
                            std::size_t ps_size,
                            DrawStateGuard& guard,
                            std::uint64_t ps_tag) noexcept {
    if (!ready_ || !device || !ctx || uid == 0u || uid > crypto::kMaxUniqueIds)
        return false;

    guard.ctx = ctx;
    guard.has_om_uav = false;
    guard.uav_start = 8u;
    ctx->OMGetRenderTargetsAndUnorderedAccessViews(8u, guard.prev_rtvs, &guard.prev_dsv, 0u, 8u,
                                                   guard.prev_uavs);
    unsigned highest_rtv = 0u;
    for (unsigned i = 0u; i < 8u; ++i) {
        if (guard.prev_rtvs[i])
            highest_rtv = i + 1u;
        if (guard.prev_uavs[i]) {
            if (!guard.has_om_uav) {
                guard.has_om_uav = true;
                guard.uav_start = i;
            }
        }
    }
    if (guard.has_om_uav && guard.uav_start < highest_rtv) {
        guard.uav_start = highest_rtv;
    }
    ctx->OMGetDepthStencilState(&guard.prev_ds, &guard.prev_stencil_ref);
    ctx->OMGetBlendState(&guard.prev_blend, guard.prev_blend_factor, &guard.prev_sample_mask);
    ctx->PSGetShader(&guard.prev_ps, nullptr, nullptr);

    auto release_unmodified = [&]() noexcept {
        for (auto*& rtv : guard.prev_rtvs)
            safe_release(rtv);
        for (auto*& uav : guard.prev_uavs)
            safe_release(uav);
        safe_release(guard.prev_dsv);
        safe_release(guard.prev_ds);
        safe_release(guard.prev_blend);
        safe_release(guard.prev_ps);
        safe_release(guard.prev_cb);
        guard.ctx = nullptr;
        guard.uav_start = 8u;
        guard.has_om_uav = false;
        guard.active = false;
    };

    // Match the game's active depth test direction (reversed-Z, Z-prepass EQUAL, or standard-Z)
    // while strictly disabling depth writes so game depth is never mutated.
    ID3D11DepthStencilState* use_ds = ds_greater_eq_;
    bool depth_exact_or_write = true;
    if (!guard.prev_dsv) {
        use_ds = ds_disabled_;
    } else if (guard.prev_ds) {
        D3D11_DEPTH_STENCIL_DESC dsd{};
        guard.prev_ds->GetDesc(&dsd);
        if (!dsd.DepthEnable || dsd.DepthFunc == D3D11_COMPARISON_ALWAYS ||
            dsd.DepthFunc == D3D11_COMPARISON_NEVER) {
            release_unmodified();
            return false;
        }
        depth_exact_or_write =
            (dsd.DepthFunc == D3D11_COMPARISON_EQUAL) ||
            (dsd.DepthWriteMask == D3D11_DEPTH_WRITE_MASK_ALL);
        if (!depth_exact_or_write) {
            // Skip depth-read-only non-EQUAL draws (e.g. skybox GREATER_EQUAL + dwr=0)
            // so sky remains clean background ID=0 while opaque G-buffer (dwr=1) and
            // Z-prepass-matched (EQUAL) geometry both rasterize into id_rtv_.
            release_unmodified();
            return false;
        }
        if (dsd.DepthFunc == D3D11_COMPARISON_EQUAL) {
            use_ds = ds_equal_;
        } else if (dsd.DepthFunc == D3D11_COMPARISON_LESS ||
                   dsd.DepthFunc == D3D11_COMPARISON_LESS_EQUAL) {
            use_ds = ds_less_eq_;
        } else {
            use_ds = ds_greater_eq_;
        }
    }

    // Reject darken decals, additive VFX, and non-Z-prepass translucent passes while
    // accepting Source 2's Z-prepass opaque premultiplied-over (`ONE, INV_SRC_ALPHA`).
    if (guard.prev_blend) {
        D3D11_BLEND_DESC bd{};
        guard.prev_blend->GetDesc(&bd);
        const auto& rt0 = bd.RenderTarget[0];
        if (rt0.BlendEnable != FALSE) {
            const bool premul_over =
                rt0.SrcBlend == D3D11_BLEND_ONE &&
                rt0.DestBlend == D3D11_BLEND_INV_SRC_ALPHA &&
                rt0.BlendOp == D3D11_BLEND_OP_ADD;
            if (!premul_over) {
                release_unmodified();
                return false;
            }
        }
    }

    UINT cb_slot = 0u;
    ID3D11PixelShader* use_ps =
        resolve_patched_ps(device, original_ps, ps_bytes, ps_size, ps_tag, cb_slot);
    guard.capture_ps_cb(ctx, cb_slot);
    guard.active = true;

    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(ctx->Map(draw_cb_, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
        guard.restore();
        return false;
    }
    DrawCB cb{};
    cb.uid_f = static_cast<float>(uid);
    cb.weight = std::isfinite(weight) && weight > 0.0f ? weight : 1.0f;
    std::memcpy(mapped.pData, &cb, sizeof(cb));
    ctx->Unmap(draw_cb_, 0);

    ID3D11RenderTargetView* rtv = id_rtv_;
    ctx->OMSetRenderTargets(1u, &rtv, guard.prev_dsv);
    ctx->OMSetDepthStencilState(use_ds, guard.prev_stencil_ref);
    const float blend_zero[4] = {0, 0, 0, 0};
    ctx->OMSetBlendState(opaque_blend_, blend_zero, 0xFFFFFFFFu);
    ctx->PSSetShader(use_ps, nullptr, 0u);
    ctx->PSSetConstantBuffers(cb_slot, 1u, &draw_cb_);
    return true;
}

bool Accumulator::deposit_sample(ID3D11DeviceContext* ctx, float sample_weight) noexcept {
    if (!ready_ || !ctx)
        return false;
    if (!std::isfinite(sample_weight) || sample_weight <= 0.0f)
        sample_weight = 1.0f;

    CsStateGuard cs_guard(ctx, true);

    // Ensure id_rtv_ is not bound as RTV before reading id_srv_ in CS.
    ID3D11RenderTargetView* null_rtv[8]{};
    ctx->OMSetRenderTargets(8u, null_rtv, nullptr);

    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(ctx->Map(params_cb_, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
        return false;
    ParamsCB cb{};
    cb.width = width_;
    cb.height = height_;
    cb.sample_weight = sample_weight;
    std::memcpy(mapped.pData, &cb, sizeof(cb));
    ctx->Unmap(params_cb_, 0);

    ctx->CSSetShader(deposit_cs_, nullptr, 0);
    ctx->CSSetConstantBuffers(0, 1, &params_cb_);
    ctx->CSSetShaderResources(0, 1, &id_srv_);
    ctx->CSSetUnorderedAccessViews(0, 1, &accum_uav_, nullptr);
    ctx->Dispatch((width_ + 7u) / 8u, (height_ + 7u) / 8u, 1u);
    return true;
}

bool Accumulator::resolve_layer(ID3D11DeviceContext* ctx,
                                crypto::LayerKind kind,
                                const std::vector<std::uint32_t>& uid_to_hash,
                                float total_weight,
                                crypto::LayerFrame& out) noexcept {
    if (!ready_ || !ctx)
        return false;
    if (!std::isfinite(total_weight) || total_weight <= 0.0f)
        total_weight = 1.0f;

    const std::uint32_t lut_count = static_cast<std::uint32_t>(
        std::min<std::size_t>(uid_to_hash.size(), crypto::kMaxUniqueIds + 1u));

    {
        CsStateGuard cs_guard(ctx, false);
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (FAILED(ctx->Map(lut_buf_, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
            return false;
        if (lut_count > 0u) {
            std::memcpy(mapped.pData, uid_to_hash.data(), lut_count * sizeof(std::uint32_t));
        } else {
            std::uint32_t zero = 0u;
            std::memcpy(mapped.pData, &zero, sizeof(zero));
        }
        ctx->Unmap(lut_buf_, 0);

        if (FAILED(ctx->Map(params_cb_, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
            return false;
        ParamsCB cb{};
        cb.width = width_;
        cb.height = height_;
        cb.lut_count = lut_count;
        cb.total_weight = total_weight;
        std::memcpy(mapped.pData, &cb, sizeof(cb));
        ctx->Unmap(params_cb_, 0);

        ID3D11ShaderResourceView* srvs[2] = {nullptr, lut_srv_};
        ID3D11UnorderedAccessView* uavs[4] = {accum_uav_, out_uav_[0], out_uav_[1], out_uav_[2]};
        ctx->CSSetShader(resolve_cs_, nullptr, 0);
        ctx->CSSetConstantBuffers(0, 1, &params_cb_);
        ctx->CSSetShaderResources(0, 2, srvs);
        ctx->CSSetUnorderedAccessViews(0, 4, uavs, nullptr);
        ctx->Dispatch((width_ + 7u) / 8u, (height_ + 7u) / 8u, 1u);
    }

    try {
        out.kind = kind;
        out.width = width_;
        out.height = height_;
        const std::size_t row_floats = static_cast<std::size_t>(width_) * 4u;
        const std::size_t row_bytes = row_floats * sizeof(float);

        for (std::uint32_t p = 0; p < crypto::kRankPairs; ++p) {
            ctx->CopyResource(staging_tex_, out_tex_[p]);
            D3D11_MAPPED_SUBRESOURCE stg{};
            if (FAILED(ctx->Map(staging_tex_, 0, D3D11_MAP_READ, 0, &stg))) {
                set_error("Map staging texture failed during Cryptomatte resolve");
                return false;
            }
            out.planes[p].resize(row_floats * height_);
            for (std::uint32_t y = 0; y < height_; ++y) {
                std::memcpy(out.planes[p].data() + static_cast<std::size_t>(y) * row_floats,
                            static_cast<const std::uint8_t*>(stg.pData) +
                                static_cast<std::size_t>(y) * stg.RowPitch,
                            row_bytes);
            }
            ctx->Unmap(staging_tex_, 0);
        }
    } catch (...) {
        set_error("Out of memory reading back Cryptomatte planes");
        return false;
    }
    return true;
}

}  // namespace dolly::crypto_dx11
