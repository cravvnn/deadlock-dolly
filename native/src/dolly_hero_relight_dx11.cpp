#include "dolly_hero_relight_dx11.hpp"
#include "dolly_dx11_device_sentinel.hpp"
#include "dolly_light_mount.hpp"
#include "dolly_player_capture.hpp"
#include "dolly_shader_cache.hpp"

#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <mutex>

namespace dolly::hero_relight {

using Microsoft::WRL::ComPtr;

namespace {

constexpr float kPi = 3.14159265358979323846f;
constexpr float kDegToRad = kPi / 180.0f;
constexpr std::uint32_t kIdleReclaimFrames = 120;

struct RelightLightGPU {
    float pos_radius[4];      // xyz, radius
    float dir_cos_outer[4];   // xyz, cos_outer
    float color_intensity[4]; // rgb, intensity
    float params[4];          // cos_inner, light_type, target_slot (0 = all), natural_falloff
};

struct RelightConstants {
    float inv_view_proj[16];
    float camera_pos[4];
    float screen_info[4]; // w, h, 1/w, 1/h
    float meta[4];        // light_count, depth_max_x, depth_max_y, 0
    RelightLightGPU lights[kMaxIsolationLights];
};
static_assert(sizeof(RelightConstants) % 16 == 0, "RelightConstants 16-byte aligned");

struct RelightViewData {
    float inv_view_proj[16];
    float camera_pos[4]; // xyz, valid (1.0 when built from a valid calibration buffer)
};
constexpr std::uint32_t kCalibMaxCandidates = 16;
constexpr std::uint32_t kCalibStride = 1024;
constexpr std::uint32_t kCalibMinBytes = 464;

struct ViewBuildConstants {
    std::uint32_t count, width, height, stride;
    std::uint32_t vp_x, vp_y, pad0, pad1;
};

const char* kRelightViewCsHlsl = R"(
struct ViewData {
    row_major float4x4 invViewProj;
    float4 cameraPos;
};

cbuffer BuildConstants : register(b0) {
    uint count;
    uint width;
    uint height;
    uint stride;
    uint vpX;
    uint vpY;
    uint pad0;
    uint pad1;
};

ByteAddressBuffer candidates : register(t0);
RWStructuredBuffer<ViewData> outView : register(u0);

float At(uint base, uint offset) { return asfloat(candidates.Load(base + offset)); }

bool Near(float a, float b, float tolerance) {
    return abs(a - b) <= tolerance * max(1.0, max(abs(a), abs(b)));
}

float4x4 LoadMatrix(uint base) {
    float4x4 m;
    [unroll] for (uint r = 0; r < 4; ++r)
        [unroll] for (uint c = 0; c < 4; ++c)
            m[r][c] = At(base, r * 16 + c * 4);
    return m;
}

float4x4 Inverse(float4x4 m) {
    float a00 = m[0][0], a01 = m[0][1], a02 = m[0][2], a03 = m[0][3];
    float a10 = m[1][0], a11 = m[1][1], a12 = m[1][2], a13 = m[1][3];
    float a20 = m[2][0], a21 = m[2][1], a22 = m[2][2], a23 = m[2][3];
    float a30 = m[3][0], a31 = m[3][1], a32 = m[3][2], a33 = m[3][3];
    float b00 = a00 * a11 - a01 * a10, b01 = a00 * a12 - a02 * a10;
    float b02 = a00 * a13 - a03 * a10, b03 = a01 * a12 - a02 * a11;
    float b04 = a01 * a13 - a03 * a11, b05 = a02 * a13 - a03 * a12;
    float b06 = a20 * a31 - a21 * a30, b07 = a20 * a32 - a22 * a30;
    float b08 = a20 * a33 - a23 * a30, b09 = a21 * a32 - a22 * a31;
    float b10 = a21 * a33 - a23 * a31, b11 = a22 * a33 - a23 * a32;
    float det = b00 * b11 - b01 * b10 + b02 * b09 + b03 * b08 - b04 * b07 + b05 * b06;
    float inv = abs(det) > 1e-30 ? 1.0 / det : 0.0;
    float4x4 r;
    r[0][0] = (a11 * b11 - a12 * b10 + a13 * b09) * inv;
    r[0][1] = (a02 * b10 - a01 * b11 - a03 * b09) * inv;
    r[0][2] = (a31 * b05 - a32 * b04 + a33 * b03) * inv;
    r[0][3] = (a22 * b04 - a21 * b05 - a23 * b03) * inv;
    r[1][0] = (a12 * b08 - a10 * b11 - a13 * b07) * inv;
    r[1][1] = (a00 * b11 - a02 * b08 + a03 * b07) * inv;
    r[1][2] = (a32 * b02 - a30 * b05 - a33 * b01) * inv;
    r[1][3] = (a20 * b05 - a22 * b02 + a23 * b01) * inv;
    r[2][0] = (a10 * b10 - a11 * b08 + a13 * b06) * inv;
    r[2][1] = (a01 * b08 - a00 * b10 - a03 * b06) * inv;
    r[2][2] = (a30 * b04 - a31 * b02 + a33 * b00) * inv;
    r[2][3] = (a21 * b02 - a20 * b04 - a23 * b00) * inv;
    r[3][0] = (a11 * b07 - a10 * b09 - a12 * b06) * inv;
    r[3][1] = (a00 * b09 - a01 * b07 + a02 * b06) * inv;
    r[3][2] = (a31 * b01 - a30 * b03 - a32 * b00) * inv;
    r[3][3] = (a20 * b03 - a21 * b01 + a22 * b00) * inv;
    return r;
}

bool ValidView(uint b) {
    if (!Near(At(b, 320), float(vpX), 1e-4) || !Near(At(b, 324), float(vpY), 1e-4) ||
        abs(At(b, 328) - float(width)) > 0.5 || abs(At(b, 332) - float(height)) > 0.5)
        return false;
    if (!Near(At(b, 140), 0.0, 1e-4) || !Near(At(b, 156), 0.0, 1e-4) ||
        !Near(At(b, 172), 0.0, 1e-4) || !Near(At(b, 188), 1.0, 1e-4))
        return false;
    static const uint zeros[8] = {1, 3, 4, 7, 8, 9, 12, 13};
    [unroll] for (uint z = 0; z < 8; ++z)
        if (!Near(At(b, 192 + zeros[z] * 4), 0.0, 1e-4))
            return false;
    if (!(abs(At(b, 248)) > 1e-6) || !(abs(At(b, 192)) > 1e-6) || !(abs(At(b, 212)) > 1e-6))
        return false;
    [unroll] for (uint i = 0; i < 3; ++i)
        [unroll] for (uint j = 0; j < 3; ++j) {
            float d = 0.0;
            [unroll] for (uint k = 0; k < 3; ++k)
                d += At(b, 128 + k * 16 + i * 4) * At(b, 128 + k * 16 + j * 4);
            if (!Near(d, i == j ? 1.0 : 0.0, 1e-3))
                return false;
        }
    return true;
}

[numthreads(1, 1, 1)]
void BuildViewCS() {
    for (uint i = 0; i < count; ++i) {
        uint b = i * stride;
        if (!ValidView(b))
            continue;
        float4x4 V = LoadMatrix(b + 128);
        float4x4 P = LoadMatrix(b + 192);
        ViewData o;
        o.invViewProj = Inverse(mul(P, transpose(V)));
        o.cameraPos = float4(At(b, 416), At(b, 420), At(b, 424), 1.0);
        outView[0] = o;
        return;
    }
}
)";

const char* kRelightHlsl = R"(
Texture2D<uint> heroMatte : register(t0);
Texture2D<float> depthTex : register(t1);
struct ViewData {
    row_major float4x4 invViewProj;
    float4 cameraPos;
};
StructuredBuffer<ViewData> gpuView : register(t2);

struct RelightLight {
    float4 posRadius;
    float4 dirCosOuter;
    float4 colorIntensity;
    float4 params;
};

cbuffer RelightCB : register(b0) {
    row_major float4x4 invViewProj;
    float4 cameraPos;
    float4 screenInfo;
    float4 meta;
    RelightLight lights[16];
};

struct VSOut {
    float4 pos : SV_Position;
    float2 uv  : TEXCOORD0;
};

VSOut VSMain(uint id : SV_VertexID) {
    VSOut o;
    float2 p = float2((id == 1) ? 3.0 : -1.0, (id == 2) ? -3.0 : 1.0);
    o.pos = float4(p, 0.0, 1.0);
    o.uv = float2((p.x + 1.0) * 0.5, (1.0 - p.y) * 0.5);
    return o;
}

float3 WorldFromDepth(int2 px, float d, float4x4 ivp) {
    float2 uv = (float2(px) + 0.5) * screenInfo.zw;
    float4 ndc = float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, d, 1.0);
    float4 wp = mul(ivp, ndc);
    return wp.xyz / max(abs(wp.w), 1e-6);
}

float3 NormalFromDepth(int2 px, uint slot, float dC, float3 pC, float4x4 ivp, float3 camPos) {
    int2 maxP = int2(int(meta.y), int(meta.z));
    int2 pL = int2(max(px.x - 1, 0), px.y);
    int2 pR = int2(min(px.x + 1, maxP.x), px.y);
    int2 pU = int2(px.x, max(px.y - 1, 0));
    int2 pD = int2(px.x, min(px.y + 1, maxP.y));
    bool okL = heroMatte.Load(int3(pL, 0)) == slot;
    bool okR = heroMatte.Load(int3(pR, 0)) == slot;
    bool okU = heroMatte.Load(int3(pU, 0)) == slot;
    bool okD = heroMatte.Load(int3(pD, 0)) == slot;
    float dL = okL ? depthTex.Load(int3(pL, 0)) : dC;
    float dR = okR ? depthTex.Load(int3(pR, 0)) : dC;
    float dU = okU ? depthTex.Load(int3(pU, 0)) : dC;
    float dD = okD ? depthTex.Load(int3(pD, 0)) : dC;
    float3 viewVec = camPos - pC;
    float vLen2 = dot(viewVec, viewVec);
    float3 viewDir = (vLen2 > 1e-6) ? viewVec * rsqrt(vLen2) : float3(0.0, 0.0, 1.0);
    if ((!okL && !okR) || (!okU && !okD))
        return viewDir;
    bool useR = okR && (!okL || abs(dR - dC) < abs(dL - dC));
    bool useD = okD && (!okU || abs(dD - dC) < abs(dU - dC));
    float3 dpdx = useR ? (WorldFromDepth(pR, dR, ivp) - pC) : (pC - WorldFromDepth(pL, dL, ivp));
    float3 dpdy = useD ? (WorldFromDepth(pD, dD, ivp) - pC) : (pC - WorldFromDepth(pU, dU, ivp));
    float3 n = cross(dpdy, dpdx);
    float len2 = dot(n, n);
    if (len2 < 1e-8 || any(isnan(n)) || any(isinf(n)))
        return viewDir;
    n *= rsqrt(len2);
    if (dot(n, viewDir) < 0.0)
        n = -n;
    // Softly bias noisy depth-derivative normals toward the view hemisphere so
    // character shading stays smooth and never facets or flickers at glancing angles.
    float3 smoothN = n * 0.78 + viewDir * 0.22;
    float sLen2 = dot(smoothN, smoothN);
    return (sLen2 > 1e-6) ? smoothN * rsqrt(sLen2) : viewDir;
}

float4 PSMain(VSOut inp) : SV_Target {
    int2 maxP = int2(int(meta.y), int(meta.z));
    int2 px = clamp(int2(inp.uv * screenInfo.xy), int2(0, 0), maxP);
    uint slot = heroMatte.Load(int3(px, 0));
    if (slot == 0u)
        discard;

    float dC = depthTex.Load(int3(px, 0));
    if (dC <= 1e-6 || isnan(dC) || isinf(dC))
        discard;

    float4x4 ivp = invViewProj;
    float3 camPos = cameraPos.xyz;
    if (meta.w > 0.5) {
        ViewData vd = gpuView[0];
        if (vd.cameraPos.w < 0.5)
            discard;
        ivp = vd.invViewProj;
        camPos = vd.cameraPos.xyz;
    }

    float3 worldPos = WorldFromDepth(px, dC, ivp);
    if (any(isnan(worldPos)) || any(isinf(worldPos)))
        discard;
    float3 N = NormalFromDepth(px, slot, dC, worldPos, ivp, camPos);
    float3 viewVec = camPos - worldPos;
    float vLen2 = dot(viewVec, viewVec);
    float3 V = (vLen2 > 1e-6) ? viewVec * rsqrt(vLen2) : float3(0.0, 0.0, 1.0);

    int count = min(int(meta.x + 0.5), 16);
    float3 accum = float3(0.0, 0.0, 0.0);

    [loop] for (int i = 0; i < count; ++i) {
        uint targetSlot = uint(lights[i].params.z + 0.5);
        if (targetSlot != 0u && targetSlot != slot)
            continue;

        int ltype = int(lights[i].params.y + 0.5);
        float3 L;
        float atten = 1.0;

        if (ltype == 2 || ltype == 3) {
            // Directional / Ortho
            float3 dVec = -lights[i].dirCosOuter.xyz;
            float dLen2 = dot(dVec, dVec);
            L = (dLen2 > 1e-6) ? dVec * rsqrt(dLen2) : float3(0.0, 0.0, 1.0);
            atten = 1.0;
        } else {
            float3 toL = lights[i].posRadius.xyz - worldPos;
            float dist = length(toL);
            float rad = max(lights[i].posRadius.w, 16.0);
            if (dist >= rad)
                continue;
            L = toL / max(dist, 1e-3);
            float fall = 1.0 - saturate(dist / rad);
            atten = (lights[i].params.w > 0.5)
                        ? (fall * fall) / (1.0 + (dist / 100.0) * (dist / 100.0))
                        : (fall * fall);
            if (ltype == 1 || ltype == 4) {
                // Spot / Barn cone falloff
                float3 sDir = lights[i].dirCosOuter.xyz;
                float sLen2 = dot(sDir, sDir);
                float3 spotDir = (sLen2 > 1e-6) ? sDir * rsqrt(sLen2) : float3(1.0, 0.0, 0.0);
                float cosAngle = dot(-L, spotDir);
                float cosOuter = lights[i].dirCosOuter.w;
                float cosInner = max(lights[i].params.x, cosOuter + 1e-4);
                atten *= smoothstep(cosOuter, cosInner, cosAngle);
            }
        }

        if (atten <= 1e-4)
            continue;

        float ndotl = saturate(dot(N, L));
        float wrap = saturate((dot(N, L) + 0.30) / 1.30);
        float3 hSum = L + V;
        float hLen2 = dot(hSum, hSum);
        float3 H = (hLen2 > 1e-6) ? hSum * rsqrt(hLen2) : V;
        float spec = pow(saturate(dot(N, H)), 24.0) * 0.16;
        float rim = pow(1.0 - saturate(dot(N, V)), 3.0) * (0.25 + 0.75 * ndotl) * 0.18;
        float3 col = max(lights[i].colorIntensity.rgb, float3(0.0, 0.0, 0.0)) *
                     max(lights[i].colorIntensity.w, 0.0) * atten;
        accum += col * (wrap * 0.24 + spec + rim);
    }

    if (any(isnan(accum)) || any(isinf(accum)))
        discard;
    if (max(accum.r, max(accum.g, accum.b)) <= 1e-5)
        discard;

    // Filmic soft shoulder so high Sandbox intensities never blow out to solid white
    // when composited additively onto the post-tonemap backbuffer.
    float3 rolled = (accum / (1.0 + accum)) * 0.85;
    return float4(saturate(rolled), 0.0);
}
)";

std::mutex gLightsMutex;
std::array<IsolationLight, kMaxIsolationLights> gLights{};
std::atomic<std::uint32_t> gLightCount{0};

struct GpuState {
    ID3D11Device* device = nullptr;
    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11PixelShader> ps;
    ComPtr<ID3D11ComputeShader> view_cs;
    ComPtr<ID3D11Buffer> view_cb;
    ComPtr<ID3D11Buffer> view_candidates;
    ComPtr<ID3D11ShaderResourceView> view_candidates_srv;
    ComPtr<ID3D11Buffer> view_buf;
    ComPtr<ID3D11UnorderedAccessView> view_uav;
    ComPtr<ID3D11ShaderResourceView> view_srv;
    ComPtr<ID3D11Buffer> cb;
    ComPtr<ID3D11BlendState> blend_add;
    ComPtr<ID3D11RasterizerState> rast;
    ComPtr<ID3D11DepthStencilState> dss_off;
    ComPtr<ID3D11Texture2D> depth_copy;
    ComPtr<ID3D11ShaderResourceView> depth_srv;
    std::uint32_t depth_w = 0;
    std::uint32_t depth_h = 0;
    DXGI_FORMAT depth_fmt = DXGI_FORMAT_UNKNOWN;
    std::uint32_t idle_frames = 0;
};

std::mutex gGpuMutex;
GpuState gGpu{};

void release_gpu_locked() noexcept {
    gGpu.vs.Reset();
    gGpu.ps.Reset();
    gGpu.view_cs.Reset();
    gGpu.view_cb.Reset();
    gGpu.view_candidates.Reset();
    gGpu.view_candidates_srv.Reset();
    gGpu.view_buf.Reset();
    gGpu.view_uav.Reset();
    gGpu.view_srv.Reset();
    gGpu.cb.Reset();
    gGpu.blend_add.Reset();
    gGpu.rast.Reset();
    gGpu.dss_off.Reset();
    gGpu.depth_copy.Reset();
    gGpu.depth_srv.Reset();
    gGpu.depth_w = 0;
    gGpu.depth_h = 0;
    gGpu.depth_fmt = DXGI_FORMAT_UNKNOWN;
    gGpu.device = nullptr;
    gGpu.idle_frames = 0;
}

bool ensure_view_builder_locked(ID3D11Device* device) noexcept {
    if (gGpu.view_cs && gGpu.view_cb && gGpu.view_candidates && gGpu.view_candidates_srv &&
        gGpu.view_buf && gGpu.view_uav && gGpu.view_srv)
        return true;
    ComPtr<ID3DBlob> cs_blob, err;
    if (FAILED(D3DCompile(kRelightViewCsHlsl, std::strlen(kRelightViewCsHlsl),
                          "dolly_hero_relight_view.hlsl", nullptr, nullptr, "BuildViewCS",
                          "cs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &cs_blob, &err)))
        return false;
    if (FAILED(device->CreateComputeShader(cs_blob->GetBufferPointer(), cs_blob->GetBufferSize(),
                                           nullptr, &gGpu.view_cs)))
        return false;
    D3D11_BUFFER_DESC cb{};
    cb.ByteWidth = sizeof(ViewBuildConstants);
    cb.Usage = D3D11_USAGE_DEFAULT;
    cb.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    if (FAILED(device->CreateBuffer(&cb, nullptr, &gGpu.view_cb)))
        return false;
    D3D11_BUFFER_DESC raw{};
    raw.ByteWidth = kCalibStride * kCalibMaxCandidates;
    raw.Usage = D3D11_USAGE_DEFAULT;
    raw.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    raw.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
    if (FAILED(device->CreateBuffer(&raw, nullptr, &gGpu.view_candidates)))
        return false;
    D3D11_SHADER_RESOURCE_VIEW_DESC rsv{};
    rsv.Format = DXGI_FORMAT_R32_TYPELESS;
    rsv.ViewDimension = D3D11_SRV_DIMENSION_BUFFEREX;
    rsv.BufferEx.NumElements = raw.ByteWidth / 4;
    rsv.BufferEx.Flags = D3D11_BUFFEREX_SRV_FLAG_RAW;
    if (FAILED(device->CreateShaderResourceView(gGpu.view_candidates.Get(), &rsv,
                                                &gGpu.view_candidates_srv)))
        return false;
    D3D11_BUFFER_DESC vd{};
    vd.ByteWidth = sizeof(RelightViewData);
    vd.Usage = D3D11_USAGE_DEFAULT;
    vd.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
    vd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
    vd.StructureByteStride = sizeof(RelightViewData);
    RelightViewData zero{};
    D3D11_SUBRESOURCE_DATA init{&zero, 0, 0};
    if (FAILED(device->CreateBuffer(&vd, &init, &gGpu.view_buf)) ||
        FAILED(device->CreateUnorderedAccessView(gGpu.view_buf.Get(), nullptr, &gGpu.view_uav)) ||
        FAILED(device->CreateShaderResourceView(gGpu.view_buf.Get(), nullptr, &gGpu.view_srv)))
        return false;
    return true;
}

// Zero-stall GPU view selection: copies calibration buffers on GPU and runs
// BuildViewCS, avoiding all CPU staging readbacks / Map(D3D11_MAP_READ).
ID3D11ShaderResourceView* build_gpu_view_locked(ID3D11Device* device, ID3D11DeviceContext* ctx,
                                                const depth::SceneFrame& frame,
                                                std::uint32_t fallback_w,
                                                std::uint32_t fallback_h) noexcept {
    if (!ensure_view_builder_locked(device))
        return nullptr;
    depth::ProjectionBuffer bufs[kCalibMaxCandidates]{};
    const std::size_t n = frame.calibration(bufs, kCalibMaxCandidates);
    std::uint32_t used = 0;
    for (std::size_t i = 0; i < n && used < kCalibMaxCandidates; ++i) {
        if (!bufs[i].buffer)
            continue;
        D3D11_BUFFER_DESC src_desc{};
        bufs[i].buffer->GetDesc(&src_desc);
        if (bufs[i].offset >= src_desc.ByteWidth)
            continue;
        const std::uint32_t avail = src_desc.ByteWidth - bufs[i].offset;
        const std::uint32_t sz =
            (std::min)(kCalibStride, bufs[i].bytes ? (std::min)(bufs[i].bytes, avail) : avail);
        if (sz < kCalibMinBytes)
            continue;
        const D3D11_BOX box{bufs[i].offset, 0, 0, bufs[i].offset + sz, 1, 1};
        ctx->CopySubresourceRegion(gGpu.view_candidates.Get(), 0, used * kCalibStride, 0, 0,
                                   bufs[i].buffer, 0, &box);
        ++used;
    }
    const depth::DepthViewportRect calib_vp = frame.view_viewport();
    const std::uint32_t vp_w = calib_vp.vp_w ? calib_vp.vp_w : fallback_w;
    const std::uint32_t vp_h = calib_vp.vp_h ? calib_vp.vp_h : fallback_h;
    const std::uint32_t vp_x = calib_vp.vp_x;
    const std::uint32_t vp_y = calib_vp.vp_y;
    const ViewBuildConstants c{used, vp_w, vp_h, kCalibStride, vp_x, vp_y, 0u, 0u};
    ctx->UpdateSubresource(gGpu.view_cb.Get(), 0, nullptr, &c, 0, 0);
    ID3D11ShaderResourceView* srvs[1] = {gGpu.view_candidates_srv.Get()};
    ID3D11UnorderedAccessView* uavs[1] = {gGpu.view_uav.Get()};
    ID3D11Buffer* cbs[1] = {gGpu.view_cb.Get()};
    ctx->CSSetShader(gGpu.view_cs.Get(), nullptr, 0);
    ctx->CSSetConstantBuffers(0, 1, cbs);
    ctx->CSSetShaderResources(0, 1, srvs);
    ctx->CSSetUnorderedAccessViews(0, 1, uavs, nullptr);
    ctx->Dispatch(1, 1, 1);
    ID3D11ShaderResourceView* null_srv[1] = {nullptr};
    ID3D11UnorderedAccessView* null_uav[1] = {nullptr};
    ctx->CSSetShaderResources(0, 1, null_srv);
    ctx->CSSetUnorderedAccessViews(0, 1, null_uav, nullptr);
    ctx->CSSetShader(nullptr, nullptr, 0);
    return gGpu.view_srv.Get();
}

bool ensure_shaders_locked(ID3D11Device* device) noexcept {
    if (gGpu.device == device && gGpu.vs && gGpu.ps && gGpu.cb && gGpu.blend_add && gGpu.rast &&
        gGpu.dss_off)
        return true;
    release_gpu_locked();
    gGpu.device = device;

    ComPtr<ID3DBlob> vs_blob, ps_blob, err;
    const std::size_t len = std::strlen(kRelightHlsl);
    if (FAILED(D3DCompile(kRelightHlsl, len, "dolly_hero_relight.hlsl", nullptr, nullptr, "VSMain",
                          "vs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &vs_blob, &err)))
        return false;
    err.Reset();
    if (FAILED(D3DCompile(kRelightHlsl, len, "dolly_hero_relight.hlsl", nullptr, nullptr, "PSMain",
                          "ps_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &ps_blob, &err)))
        return false;
    if (FAILED(device->CreateVertexShader(vs_blob->GetBufferPointer(), vs_blob->GetBufferSize(),
                                          nullptr, &gGpu.vs)) ||
        FAILED(device->CreatePixelShader(ps_blob->GetBufferPointer(), ps_blob->GetBufferSize(),
                                         nullptr, &gGpu.ps))) {
        release_gpu_locked();
        return false;
    }

    D3D11_BUFFER_DESC cbd{};
    cbd.ByteWidth = sizeof(RelightConstants);
    cbd.Usage = D3D11_USAGE_DYNAMIC;
    cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(device->CreateBuffer(&cbd, nullptr, &gGpu.cb))) {
        release_gpu_locked();
        return false;
    }

    D3D11_BLEND_DESC bd{};
    bd.RenderTarget[0].BlendEnable = TRUE;
    bd.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE;
    bd.RenderTarget[0].DestBlend = D3D11_BLEND_ONE;
    bd.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    bd.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ZERO;
    bd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ONE;
    bd.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_RED |
                                               D3D11_COLOR_WRITE_ENABLE_GREEN |
                                               D3D11_COLOR_WRITE_ENABLE_BLUE;
    if (FAILED(device->CreateBlendState(&bd, &gGpu.blend_add))) {
        release_gpu_locked();
        return false;
    }

    D3D11_RASTERIZER_DESC rd{};
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_NONE;
    rd.DepthClipEnable = FALSE;
    if (FAILED(device->CreateRasterizerState(&rd, &gGpu.rast))) {
        release_gpu_locked();
        return false;
    }

    D3D11_DEPTH_STENCIL_DESC dsd{};
    dsd.DepthEnable = FALSE;
    dsd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
    if (FAILED(device->CreateDepthStencilState(&dsd, &gGpu.dss_off))) {
        release_gpu_locked();
        return false;
    }
    return true;
}

DXGI_FORMAT typeless_for_depth(DXGI_FORMAT f, DXGI_FORMAT& srv_fmt) noexcept {
    switch (f) {
    case DXGI_FORMAT_D32_FLOAT:
    case DXGI_FORMAT_R32_TYPELESS:
    case DXGI_FORMAT_R32_FLOAT:
        srv_fmt = DXGI_FORMAT_R32_FLOAT;
        return DXGI_FORMAT_R32_TYPELESS;
    case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
    case DXGI_FORMAT_R32G8X24_TYPELESS:
    case DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS:
        srv_fmt = DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
        return DXGI_FORMAT_R32G8X24_TYPELESS;
    case DXGI_FORMAT_D24_UNORM_S8_UINT:
    case DXGI_FORMAT_R24G8_TYPELESS:
    case DXGI_FORMAT_R24_UNORM_X8_TYPELESS:
        srv_fmt = DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
        return DXGI_FORMAT_R24G8_TYPELESS;
    default:
        srv_fmt = DXGI_FORMAT_UNKNOWN;
        return DXGI_FORMAT_UNKNOWN;
    }
}

ID3D11ShaderResourceView* copy_depth_srv_locked(ID3D11Device* device, ID3D11DeviceContext* ctx,
                                                ID3D11Texture2D* src) noexcept {
    if (!src)
        return nullptr;
    D3D11_TEXTURE2D_DESC td{};
    src->GetDesc(&td);
    DXGI_FORMAT srv_fmt = DXGI_FORMAT_UNKNOWN;
    const DXGI_FORMAT tex_fmt = typeless_for_depth(td.Format, srv_fmt);
    if (tex_fmt == DXGI_FORMAT_UNKNOWN || td.SampleDesc.Count != 1u)
        return nullptr;
    if (!gGpu.depth_copy || !gGpu.depth_srv || gGpu.depth_w != td.Width ||
        gGpu.depth_h != td.Height || gGpu.depth_fmt != tex_fmt) {
        gGpu.depth_copy.Reset();
        gGpu.depth_srv.Reset();
        D3D11_TEXTURE2D_DESC ctd = td;
        ctd.Format = tex_fmt;
        ctd.MipLevels = 1;
        ctd.ArraySize = 1;
        ctd.Usage = D3D11_USAGE_DEFAULT;
        ctd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        ctd.CPUAccessFlags = 0;
        ctd.MiscFlags = 0;
        if (FAILED(device->CreateTexture2D(&ctd, nullptr, &gGpu.depth_copy))) {
            dx11::device_sentinel().check_alive(device, "hero_relight_depth");
            return nullptr;
        }
        D3D11_SHADER_RESOURCE_VIEW_DESC sd{};
        sd.Format = srv_fmt;
        sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        sd.Texture2D.MipLevels = 1;
        if (FAILED(device->CreateShaderResourceView(gGpu.depth_copy.Get(), &sd, &gGpu.depth_srv))) {
            dx11::device_sentinel().check_alive(device, "hero_relight_depth");
            gGpu.depth_copy.Reset();
            return nullptr;
        }
        gGpu.depth_w = td.Width;
        gGpu.depth_h = td.Height;
        gGpu.depth_fmt = tex_fmt;
    }
    ctx->CopySubresourceRegion(gGpu.depth_copy.Get(), 0, 0, 0, 0, src, 0, nullptr);
    return gGpu.depth_srv.Get();
}

bool render_impl_locked(ID3D11Device* device, ID3D11DeviceContext* ctx,
                        ID3D11RenderTargetView* target, ID3D11ShaderResourceView* hero_matte_srv,
                        ID3D11ShaderResourceView* depth_srv, ID3D11ShaderResourceView* gpu_view_srv,
                        std::uint32_t width, std::uint32_t height, const float inv_view_proj[16],
                        const float cam_pos[3], const IsolationLight* lights,
                        std::uint32_t light_count) noexcept {
    gGpu.idle_frames = 0;
    if (!ensure_shaders_locked(device))
        return false;

    RelightConstants cb{};
    if (inv_view_proj)
        std::memcpy(cb.inv_view_proj, inv_view_proj, sizeof(cb.inv_view_proj));
    if (cam_pos) {
        cb.camera_pos[0] = cam_pos[0];
        cb.camera_pos[1] = cam_pos[1];
        cb.camera_pos[2] = cam_pos[2];
    }
    cb.camera_pos[3] = 1.0f;
    cb.screen_info[0] = static_cast<float>(width);
    cb.screen_info[1] = static_cast<float>(height);
    cb.screen_info[2] = 1.0f / static_cast<float>(width);
    cb.screen_info[3] = 1.0f / static_cast<float>(height);

    const std::uint32_t n = std::min<std::uint32_t>(light_count, kMaxIsolationLights);
    std::uint32_t emitted = 0;
    for (std::uint32_t i = 0; i < n; ++i) {
        const auto& l = lights[i];
        // SpecificHero with no live matched slot in this frame illuminates nobody.
        if (l.isolation_mode == light_mount_wire::kIsoSpecificHero && l.target_slot == 0)
            continue;
        auto& dst = cb.lights[emitted++];
        dst.pos_radius[0] = l.position[0];
        dst.pos_radius[1] = l.position[1];
        dst.pos_radius[2] = l.position[2];
        dst.pos_radius[3] = l.radius;
        dst.dir_cos_outer[0] = l.direction[0];
        dst.dir_cos_outer[1] = l.direction[1];
        dst.dir_cos_outer[2] = l.direction[2];
        dst.dir_cos_outer[3] = l.cos_outer;
        dst.color_intensity[0] = l.color[0];
        dst.color_intensity[1] = l.color[1];
        dst.color_intensity[2] = l.color[2];
        dst.color_intensity[3] = l.intensity;
        dst.params[0] = l.cos_inner;
        dst.params[1] = static_cast<float>(l.light_type);
        dst.params[2] = (l.isolation_mode == light_mount_wire::kIsoSpecificHero)
                            ? static_cast<float>(l.target_slot)
                            : 0.0f;
        dst.params[3] = l.natural_falloff ? 1.0f : 0.0f;
    }
    if (emitted == 0)
        return true;

    cb.meta[0] = static_cast<float>(emitted);
    cb.meta[1] = static_cast<float>(width - 1u);
    cb.meta[2] = static_cast<float>(height - 1u);
    cb.meta[3] = gpu_view_srv ? 1.0f : 0.0f;

    D3D11_MAPPED_SUBRESOURCE mapped{};
    const HRESULT map_hr = ctx->Map(gGpu.cb.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped);
    if (FAILED(map_hr)) {
        dx11::device_sentinel().check_result(map_hr, device, "hero_relight_cb");
        return false;
    }
    std::memcpy(mapped.pData, &cb, sizeof(cb));
    ctx->Unmap(gGpu.cb.Get(), 0);

    // Size viewport to the actual render target so FSR/render-scale < 100%
    // still covers the full backbuffer while sampling matte/depth in UV space.
    float vp_w = static_cast<float>(width);
    float vp_h = static_cast<float>(height);
    ComPtr<ID3D11Resource> rt_res;
    target->GetResource(&rt_res);
    if (rt_res) {
        ComPtr<ID3D11Texture2D> rt_tex;
        if (SUCCEEDED(rt_res.As(&rt_tex)) && rt_tex) {
            D3D11_TEXTURE2D_DESC rt_desc{};
            rt_tex->GetDesc(&rt_desc);
            if (rt_desc.Width > 0 && rt_desc.Height > 0) {
                vp_w = static_cast<float>(rt_desc.Width);
                vp_h = static_cast<float>(rt_desc.Height);
            }
        }
    }
    D3D11_VIEWPORT vp{};
    vp.Width = vp_w;
    vp.Height = vp_h;
    vp.MinDepth = 0.0f;
    vp.MaxDepth = 1.0f;
    ctx->RSSetViewports(1, &vp);
    ctx->RSSetState(gGpu.rast.Get());
    ctx->OMSetDepthStencilState(gGpu.dss_off.Get(), 0);
    const float blend_factor[4] = {0, 0, 0, 0};
    ctx->OMSetBlendState(gGpu.blend_add.Get(), blend_factor, 0xFFFFFFFFu);
    ctx->OMSetRenderTargets(1, &target, nullptr);
    ctx->IASetInputLayout(nullptr);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->VSSetShader(gGpu.vs.Get(), nullptr, 0);
    ctx->PSSetShader(gGpu.ps.Get(), nullptr, 0);
    ID3D11Buffer* cbs[1] = {gGpu.cb.Get()};
    ctx->PSSetConstantBuffers(0, 1, cbs);
    ID3D11ShaderResourceView* srvs[3] = {hero_matte_srv, depth_srv, gpu_view_srv};
    ctx->PSSetShaderResources(0, 3, srvs);
    ctx->Draw(3, 0);
    ID3D11ShaderResourceView* nulls[3] = {nullptr, nullptr, nullptr};
    ctx->PSSetShaderResources(0, 3, nulls);
    return true;
}

}  // namespace

std::uint32_t collect_isolation_lights(const scene_sandbox::Config& config,
                                       IsolationLight* out,
                                       std::uint32_t capacity) noexcept {
    if (!out || capacity == 0)
        return 0;
    const std::uint32_t cap = std::min<std::uint32_t>(capacity, kMaxIsolationLights);
    const std::uint32_t n = std::min<std::uint32_t>(config.count, scene_sandbox::kMaxItems);
    std::uint32_t count = 0;
    for (std::uint32_t i = 0; i < n && count < cap; ++i) {
        const auto& item = config.items[i];
        if (!item.is_light || !item.visible() || !item.hero_isolation() ||
            !(item.intensity > 0.001f))
            continue;
        IsolationLight l{};
        for (int a = 0; a < 3; ++a) {
            l.position[a] = item.position[a];
            l.color[a] = std::clamp(item.color[a], 0.0f, 1.0f);
        }
        light_mount::forward_from_angles(item.angles, l.direction);
        l.radius = std::clamp(item.radius, scene_sandbox::kRadiusMin, scene_sandbox::kRadiusMax);
        l.intensity = std::clamp(item.intensity, 0.0f, scene_sandbox::kIntensityMax);
        const float outer_deg = std::clamp(item.outer_cone, 1.0f, 89.5f);
        const float inner_deg = std::clamp(item.inner_cone, 0.0f, outer_deg);
        l.cos_outer = std::cos(outer_deg * kDegToRad);
        l.cos_inner = std::cos(inner_deg * kDegToRad);
        l.light_type = item.light_type;
        l.isolation_mode = item.isolation_mode ? item.isolation_mode : 1u;
        l.target_uid = item.isolation_target_uid;
        l.target_slot = 0;
        l.natural_falloff = item.natural_falloff();
        out[count++] = l;
    }
    return count;
}

void submit_lights(const IsolationLight* lights, std::uint32_t count) noexcept {
    const std::uint32_t clamped =
        lights ? std::min<std::uint32_t>(count, kMaxIsolationLights) : 0u;
    std::lock_guard<std::mutex> lock(gLightsMutex);
    for (std::uint32_t i = 0; i < clamped; ++i)
        gLights[i] = lights[i];
    gLightCount.store(clamped, std::memory_order_release);
}

void clear_lights() noexcept {
    gLightCount.store(0, std::memory_order_release);
}

bool wants_render() noexcept {
    return gLightCount.load(std::memory_order_acquire) > 0;
}

std::uint32_t active_light_count() noexcept {
    return gLightCount.load(std::memory_order_acquire);
}

bool render_explicit(ID3D11Device* device, ID3D11DeviceContext* ctx,
                     ID3D11RenderTargetView* target, ID3D11ShaderResourceView* hero_matte_srv,
                     ID3D11ShaderResourceView* depth_srv, std::uint32_t width, std::uint32_t height,
                     const float inv_view_proj[16], const float cam_pos[3],
                     const IsolationLight* lights, std::uint32_t light_count) noexcept {
    if (!device || !ctx || !target || !hero_matte_srv || !depth_srv || width == 0 || height == 0 ||
        !inv_view_proj || !cam_pos || !lights || light_count == 0)
        return false;
    if (!dx11::device_sentinel().check_alive(device, "hero_relight"))
        return false;

    std::lock_guard<std::mutex> lock(gGpuMutex);
    return render_impl_locked(device, ctx, target, hero_matte_srv, depth_srv, nullptr, width,
                              height, inv_view_proj, cam_pos, lights, light_count);
}

bool render(ID3D11Device* device, ID3D11DeviceContext* ctx,
            ID3D11RenderTargetView* target, const depth::SceneFrame* frame) noexcept {
    std::array<IsolationLight, kMaxIsolationLights> local{};
    std::uint32_t count = 0;
    {
        std::lock_guard<std::mutex> lock(gLightsMutex);
        count = gLightCount.load(std::memory_order_acquire);
        for (std::uint32_t i = 0; i < count; ++i)
            local[i] = gLights[i];
    }
    if (count == 0) {
        std::lock_guard<std::mutex> lock(gGpuMutex);
        if (gGpu.device && ++gGpu.idle_frames >= kIdleReclaimFrames)
            release_gpu_locked();
        return false;
    }
    if (!device || !ctx || !target || !frame)
        return false;
    if (!dx11::device_sentinel().check_alive(device, "hero_relight"))
        return false;
    ID3D11Texture2D* depth_tex = frame->texture();
    if (!depth_tex)
        return false;

    std::uint32_t mw = 0, mh = 0;
    ID3D11ShaderResourceView* matte_srv = player_capture::hero_matte_srv(mw, mh);
    if (!matte_srv || mw == 0 || mh == 0)
        return false;

    for (std::uint32_t i = 0; i < count; ++i) {
        if (local[i].isolation_mode == light_mount_wire::kIsoSpecificHero) {
            local[i].target_slot = player_capture::hero_matte_slot_for_uid(local[i].target_uid);
        } else {
            local[i].target_slot = 0;
        }
    }

    std::lock_guard<std::mutex> lock(gGpuMutex);
    if (!ensure_shaders_locked(device))
        return false;
    ID3D11ShaderResourceView* depth_srv = copy_depth_srv_locked(device, ctx, depth_tex);
    if (!depth_srv)
        return false;
    ID3D11ShaderResourceView* gpu_view_srv =
        build_gpu_view_locked(device, ctx, *frame, gGpu.depth_w, gGpu.depth_h);
    if (!gpu_view_srv)
        return false;
    return render_impl_locked(device, ctx, target, matte_srv, depth_srv, gpu_view_srv, mw, mh,
                              nullptr, nullptr, local.data(), count);
}

void release_gpu() noexcept {
    std::lock_guard<std::mutex> lock(gGpuMutex);
    release_gpu_locked();
}

}  // namespace dolly::hero_relight
