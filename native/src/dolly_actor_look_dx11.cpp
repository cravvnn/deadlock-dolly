#include "dolly_actor_look_dx11.hpp"
#include "dolly_dx11_device_sentinel.hpp"
#include "dolly_player_capture.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <mutex>
#include <string>

namespace dolly::actor_look_dx11 {

using Microsoft::WRL::ComPtr;

namespace {

constexpr std::uint32_t kIdleReclaimFrames = 120;
constexpr std::uint32_t kCalibMaxCandidates = 16;
constexpr std::uint32_t kCalibStride = 1024;
constexpr std::uint32_t kCalibMinBytes = 464;

struct ActorLookGpuRow {
    std::uint32_t flags;
    std::uint32_t preset;
    std::uint32_t toon_bands;
    std::uint32_t pad0;
    float tint_rgba[4];      // rgb, tint_strength
    float emissive_rgba[4];  // rgb, emissive_strength
    float rim_rgba[4];       // rgb, rim_strength
    float surface_params[4]; // rim_power, roughness_bias, metallic, outline_width
    float grade_params[4];   // exposure, saturation, contrast, 0
    float shadow_tint[4];    // rgb, 0
};
static_assert(sizeof(ActorLookGpuRow) == 112, "ActorLookGpuRow must be 7x float4 = 112 bytes");

struct ActorLookConstants {
    float inv_view_proj[16];
    float camera_pos[4];
    float rt_info[4];    // rt_w, rt_h, 1/rt_w, 1/rt_h
    float matte_info[4]; // m_w, m_h, 1/m_w, 1/m_h
    float depth_info[4]; // d_w, d_h, 1/d_w, 1/d_h
    float meta[4];       // use_gpu_view, time_seconds, active_slots, is_linear_target
    ActorLookGpuRow slots[kMaxMatteSlots];
};
static_assert(sizeof(ActorLookConstants) % 16 == 0, "ActorLookConstants 16-byte aligned");
static_assert(sizeof(ActorLookConstants) <= 65536, "ActorLookConstants fits D3D11 cbuffer");

struct ActorLookViewData {
    float inv_view_proj[16];
    float camera_pos[4]; // xyz, valid (1.0 when built from a valid calibration buffer)
};

struct ViewBuildConstants {
    std::uint32_t count, width, height, stride;
    std::uint32_t vp_x, vp_y, pad0, pad1;
};

const char* kActorLookViewCsHlsl = R"(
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
    ViewData invalid;
    invalid.invViewProj = (float4x4)0;
    invalid.cameraPos = float4(0.0, 0.0, 0.0, 0.0);
    outView[0] = invalid;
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

const char* kActorLookHlslPart1 = R"(
Texture2D<float4> colorCopy : register(t0);
Texture2D<uint>   heroMatte : register(t1);
Texture2D<float>  depthTex  : register(t2);

struct ViewData {
    row_major float4x4 invViewProj;
    float4 cameraPos;
};
StructuredBuffer<ViewData> gpuView : register(t3);

struct ActorLookGpuRow {
    uint4  header;        // x=flags, y=preset, z=toon_bands, w=pad0
    float4 tintRgba;      // xyz=tint_rgb, w=tint_strength
    float4 emissiveRgba;  // xyz=emissive_rgb, w=emissive_strength
    float4 rimRgba;       // xyz=rim_rgb, w=rim_strength
    float4 surfaceParams; // x=rim_power, y=roughness_bias, z=metallic, w=outline_width
    float4 gradeParams;   // x=exposure, y=saturation, z=contrast, w=0
    float4 shadowTint;    // xyz=shadow_tint_rgb, w=0
};

cbuffer ActorLookCB : register(b0) {
    row_major float4x4 invViewProj;
    float4 cameraPos;
    float4 rtInfo;
    float4 matteInfo;
    float4 depthInfo;
    float4 meta;
    ActorLookGpuRow slotRows[64];
};

static const uint FLAG_ENABLED       = 1u;
static const uint FLAG_UNLIT         = 2u;
static const uint FLAG_OUTLINE       = 4u;
static const uint FLAG_CEL           = 8u;
static const uint FLAG_FRESNEL_RIM   = 16u;
static const uint FLAG_HOLOGRAM_SCAN = 32u;
static const float kPi               = 3.14159265359;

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

float3 SafeNormalize(float3 v, float3 fallback) {
    float l2 = dot(v, v);
    return (l2 > 1e-8) ? v * rsqrt(l2) : fallback;
}

float3 WorldFromDepth(int2 dPx, float d, float4x4 ivp) {
    float2 uv = (float2(dPx) + 0.5) * depthInfo.zw;
    float4 ndc = float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, d, 1.0);
    float4 wp = mul(ivp, ndc);
    float denom = (abs(wp.w) > 1e-6) ? wp.w : 1.0;
    return wp.xyz / denom;
}

float3 WorldFromNdc(float3 ndcPos, float4x4 ivp) {
    float4 wp = mul(ivp, float4(ndcPos, 1.0));
    float denom = (abs(wp.w) > 1e-6) ? wp.w : 1.0;
    return wp.xyz / denom;
}

int2 MatteFromDepthPx(int2 dPx) {
    float2 uv = (float2(dPx) + 0.5) * depthInfo.zw;
    int2 maxM = int2(max(int(matteInfo.x) - 1, 0), max(int(matteInfo.y) - 1, 0));
    return clamp(int2(uv * matteInfo.xy), int2(0, 0), maxM);
}

// 5-tap cross-bilateral depth normal rejecting cross-silhouette jumps.
float3 NormalFromDepth(int2 dPx, uint slot, float dC, float3 pC, float4x4 ivp, float3 viewDir) {
    int2 maxD = int2(max(int(depthInfo.x) - 1, 0), max(int(depthInfo.y) - 1, 0));
    int2 pL = int2(max(dPx.x - 1, 0), dPx.y);
    int2 pR = int2(min(dPx.x + 1, maxD.x), dPx.y);
    int2 pU = int2(dPx.x, max(dPx.y - 1, 0));
    int2 pD = int2(dPx.x, min(dPx.y + 1, maxD.y));

    bool okL = (pL.x != dPx.x) && (heroMatte.Load(int3(MatteFromDepthPx(pL), 0)) == slot);
    bool okR = (pR.x != dPx.x) && (heroMatte.Load(int3(MatteFromDepthPx(pR), 0)) == slot);
    bool okU = (pU.y != dPx.y) && (heroMatte.Load(int3(MatteFromDepthPx(pU), 0)) == slot);
    bool okD = (pD.y != dPx.y) && (heroMatte.Load(int3(MatteFromDepthPx(pD), 0)) == slot);

    float dL = okL ? depthTex.Load(int3(pL, 0)) : dC;
    float dR = okR ? depthTex.Load(int3(pR, 0)) : dC;
    float dU = okU ? depthTex.Load(int3(pU, 0)) : dC;
    float dD = okD ? depthTex.Load(int3(pD, 0)) : dC;

    if ((!okL && !okR) || (!okU && !okD))
        return viewDir;

    float3 dpdx;
    if (okL && okR) {
        float dl = abs(dL - dC);
        float dr = abs(dR - dC);
        float mn = min(dl, dr);
        float mx = max(dl, dr);
        if (mx <= mn * 2.5 + 1e-4) {
            dpdx = (WorldFromDepth(pR, dR, ivp) - WorldFromDepth(pL, dL, ivp)) * 0.5;
        } else if (dr < dl) {
            dpdx = WorldFromDepth(pR, dR, ivp) - pC;
        } else {
            dpdx = pC - WorldFromDepth(pL, dL, ivp);
        }
    } else if (okR) {
        dpdx = WorldFromDepth(pR, dR, ivp) - pC;
    } else {
        dpdx = pC - WorldFromDepth(pL, dL, ivp);
    }

    float3 dpdy;
    if (okU && okD) {
        float du = abs(dU - dC);
        float dd = abs(dD - dC);
        float mn = min(du, dd);
        float mx = max(du, dd);
        if (mx <= mn * 2.5 + 1e-4) {
            dpdy = (WorldFromDepth(pD, dD, ivp) - WorldFromDepth(pU, dU, ivp)) * 0.5;
        } else if (dd < du) {
            dpdy = WorldFromDepth(pD, dD, ivp) - pC;
        } else {
            dpdy = pC - WorldFromDepth(pU, dU, ivp);
        }
    } else if (okD) {
        dpdy = WorldFromDepth(pD, dD, ivp) - pC;
    } else {
        dpdy = pC - WorldFromDepth(pU, dU, ivp);
    }

    float3 n = cross(dpdy, dpdx);
    float len2 = dot(n, n);
    if (len2 < 1e-10 || any(isnan(n)) || any(isinf(n)))
        return viewDir;
    n *= rsqrt(len2);
    if (dot(n, viewDir) < 0.0)
        n = -n;
    return SafeNormalize(n * 0.94 + viewDir * 0.06, viewDir);
}

// GGX microfacet specular (Trowbridge-Reitz + Schlick-GGX + Schlick Fresnel).
float3 EvalGgxSpecular(float3 N, float3 V, float3 L, float rough, float3 F0) {
    float NdotL = saturate(dot(N, L));
    float NdotV = max(saturate(dot(N, V)), 1e-4);
    if (NdotL <= 1e-4)
        return float3(0.0, 0.0, 0.0);
    float3 H = SafeNormalize(L + V, V);
    float NdotH = saturate(dot(N, H));
    float VdotH = saturate(dot(V, H));

    float a = rough * rough;
    float a2 = max(a * a, 0.0012);
    float denom = (NdotH * NdotH) * (a2 - 1.0) + 1.0;
    float D = a2 / (kPi * denom * denom);

    float k = ((rough + 1.0) * (rough + 1.0)) * 0.125;
    float gV = NdotV / (NdotV * (1.0 - k) + k);
    float gL = NdotL / (NdotL * (1.0 - k) + k);
    float G = gV * gL;

    float3 F = F0 + (1.0 - F0) * pow(max(1.0 - VdotH, 0.0), 5.0);
    return (D * G * F) / max(4.0 * NdotV * NdotL, 0.02) * NdotL;
}

// Procedural studio reflection dome with overhead softboxes, horizon bounce,
// and roughness-dependent blur so Chrome and Gold read as true metals.
float3 EvalStudioDome(float3 R, float3 camRight, float3 camUp, float rough) {
    float rUp = clamp(dot(R, camUp), -1.0, 1.0);
    float rRight = clamp(dot(R, camRight), -1.0, 1.0);

    float skyMask = smoothstep(-0.08 - rough * 0.35, 0.14 + rough * 0.45, rUp);
    float3 groundCol = lerp(float3(0.04, 0.045, 0.065), float3(0.11, 0.10, 0.12),
                            saturate(1.0 + rUp));
    float3 skyCol = lerp(float3(0.32, 0.38, 0.48), float3(0.12, 0.16, 0.25),
                         saturate(rUp * 1.15));
    float3 dome = lerp(groundCol, skyCol, skyMask);

    // Crisp photographer's horizon rim band.
    float horizonSharp = lerp(11.0, 2.4, rough);
    float horizon = exp(-abs(rUp) * horizonSharp);
    dome += float3(0.55, 0.58, 0.64) * horizon * (1.0 - rough * 0.55);

    // Primary upper-left studio softbox strip.
    float sb1u = smoothstep(0.18 - rough * 0.3, 0.62 + rough * 0.1, rUp) *
                 smoothstep(0.95 + rough * 0.1, 0.72 - rough * 0.2, rUp);
    float sb1r = smoothstep(-0.88 - rough * 0.2, -0.58 + rough * 0.1, rRight) *
                 smoothstep(0.28 + rough * 0.25, -0.04 - rough * 0.1, rRight);
    float sb1 = sb1u * sb1r;
    dome += float3(1.55, 1.50, 1.44) * sb1 * lerp(1.0, 0.38, rough);

    // Cool right-hand studio rim strip.
    float sb2u = smoothstep(-0.10 - rough * 0.25, 0.22, rUp) *
                 smoothstep(0.75 + rough * 0.2, 0.48, rUp);
    float sb2r = smoothstep(0.32 - rough * 0.2, 0.58, rRight) *
                 smoothstep(0.98, 0.78 - rough * 0.15, rRight);
    dome += float3(0.72, 0.88, 1.15) * (sb2u * sb2r) * lerp(0.95, 0.32, rough);

    return dome;
}

)";

const char* kActorLookHlslPart2 = R"(
float EvalOutlineEdge(int2 mPx, int2 dPx, uint slot, float outlineWidth, float dC, float3 worldPos,
                      float3 N, float distToCam, float4x4 ivp, bool hasValidDepth) {
    if (outlineWidth <= 0.01)
        return 0.0;
    int2 maxM = int2(max(int(matteInfo.x) - 1, 0), max(int(matteInfo.y) - 1, 0));
    int2 maxD = int2(max(int(depthInfo.x) - 1, 0), max(int(depthInfo.y) - 1, 0));
    float creaseScale = max(distToCam * 0.009, 1.4);

    static const int2 dirs[8] = {
        int2( 1,  0), int2(-1,  0), int2( 0,  1), int2( 0, -1),
        int2( 1,  1), int2(-1,  1), int2( 1, -1), int2(-1, -1)
    };
    static const float dirLen[8] = {
        1.0, 1.0, 1.0, 1.0, 1.41421356, 1.41421356, 1.41421356, 1.41421356
    };

    float silEdge = 0.0;
    float creaseEdge = 0.0;
    int maxR = min(int(ceil(outlineWidth)), 3);

    [loop] for (int r = 1; r <= maxR; ++r) {
        [unroll] for (int k = 0; k < 8; ++k) {
            float distPx = float(r) * dirLen[k];
            if (distPx > outlineWidth + 0.45)
                continue;
            float cov = saturate((outlineWidth + 0.45 - distPx) / 0.85);
            int2 nm = clamp(mPx + dirs[k] * r, int2(0, 0), maxM);
            uint nSlot = heroMatte.Load(int3(nm, 0));
            if (nSlot != slot) {
                silEdge = max(silEdge, cov);
            } else if (hasValidDepth && r <= 2) {
                int2 nd = clamp(dPx + dirs[k] * r, int2(0, 0), maxD);
                float dN = depthTex.Load(int3(nd, 0));
                if (dN > 1e-6 && !isnan(dN) && !isinf(dN)) {
                    float3 pN = WorldFromDepth(nd, dN, ivp);
                    float planeJump = abs(dot(pN - worldPos, N));
                    float crease = smoothstep(creaseScale, creaseScale * 2.6, planeJump);
                    creaseEdge = max(creaseEdge, crease * cov);
                }
            }
        }
    }
    return saturate(max(silEdge, creaseEdge * 0.88));
}

float4 PSMain(VSOut inp) : SV_Target {
    int2 maxRt = int2(max(int(rtInfo.x) - 1, 0), max(int(rtInfo.y) - 1, 0));
    int2 rtPx = clamp(int2(inp.pos.xy), int2(0, 0), maxRt);
    float2 uv = (float2(rtPx) + 0.5) * rtInfo.zw;

    int2 maxM = int2(max(int(matteInfo.x) - 1, 0), max(int(matteInfo.y) - 1, 0));
    int2 mPx = clamp(int2(uv * matteInfo.xy), int2(0, 0), maxM);

    uint slot = heroMatte.Load(int3(mPx, 0));
    if (slot == 0u || slot >= 64u)
        discard;

    ActorLookGpuRow cfg = slotRows[slot];
    uint flags = cfg.header.x;
    if ((flags & FLAG_ENABLED) == 0u)
        discard;

    float4 srcSample = colorCopy.Load(int3(rtPx, 0));
    float3 baseSrgb = max(srcSample.rgb, float3(0.0, 0.0, 0.0));
    bool isLinearRt = (meta.w > 0.5);
    float3 lin = isLinearRt ? baseSrgb : pow(baseSrgb, 2.2);

    float4x4 ivp = invViewProj;
    float3 camPos = cameraPos.xyz;
    bool hasView = true;
    if (meta.x > 0.5) {
        ViewData vd = gpuView[0];
        if (vd.cameraPos.w < 0.5) {
            hasView = false;
        } else {
            ivp = vd.invViewProj;
            camPos = vd.cameraPos.xyz;
        }
    }

    int2 maxD = int2(max(int(depthInfo.x) - 1, 0), max(int(depthInfo.y) - 1, 0));
    int2 dPx = clamp(int2(uv * depthInfo.xy), int2(0, 0), maxD);
    float dC = depthTex.Load(int3(dPx, 0));
    bool hasDepth = hasView && (dC > 1e-6) && !isnan(dC) && !isinf(dC);

    float3 worldPos = float3(0.0, 0.0, 0.0);
    float3 V = float3(0.0, 0.0, 1.0);
    float3 N = float3(0.0, 0.0, 1.0);
    float3 camRight = float3(1.0, 0.0, 0.0);
    float3 camUp = float3(0.0, 1.0, 0.0);
    float distToCam = 120.0;

    if (hasDepth) {
        worldPos = WorldFromDepth(dPx, dC, ivp);
        if (!any(isnan(worldPos)) && !any(isinf(worldPos))) {
            float3 viewVec = camPos - worldPos;
            distToCam = max(length(viewVec), 1.0);
            V = SafeNormalize(viewVec, float3(0.0, 0.0, 1.0));
            N = NormalFromDepth(dPx, slot, dC, worldPos, ivp, V);

            float3 pC = WorldFromNdc(float3(0.0, 0.0, 0.5), ivp);
            float3 pR = WorldFromNdc(float3(0.25, 0.0, 0.5), ivp);
            float3 pU = WorldFromNdc(float3(0.0, 0.25, 0.5), ivp);
            camRight = SafeNormalize(pR - pC, float3(1.0, 0.0, 0.0));
            camUp = SafeNormalize(pU - pC, float3(0.0, 1.0, 0.0));
        } else {
            hasDepth = false;
            worldPos = float3(0.0, 0.0, 0.0);
        }
    }

    float origLuma = dot(lin, float3(0.2126, 0.7152, 0.0722));
    float3 tintLin = pow(max(cfg.tintRgba.rgb, float3(0.0, 0.0, 0.0)), 2.2);
    float tintStrength = saturate(cfg.tintRgba.w);
    float3 emissiveLin = pow(max(cfg.emissiveRgba.rgb, float3(0.0, 0.0, 0.0)), 2.2);
    float emissiveStrength = max(cfg.emissiveRgba.w, 0.0);
    float3 rimLin = pow(max(cfg.rimRgba.rgb, float3(0.0, 0.0, 0.0)), 2.2);
    float rimStrength = max(cfg.rimRgba.w, 0.0);
    float rimPower = clamp(cfg.surfaceParams.x, 1.0, 8.0);
    float roughnessBias = clamp(cfg.surfaceParams.y, -1.0, 1.0);
    float metallic = saturate(cfg.surfaceParams.z);
    float outlineWidth = clamp(cfg.surfaceParams.w, 0.0, 3.0);
    float exposure = clamp(cfg.gradeParams.x, -2.0, 2.0);
    float saturation = clamp(cfg.gradeParams.y, 0.0, 2.0);
    float contrast = clamp(cfg.gradeParams.z, 0.5, 2.0);
    float3 shadowTintLin = pow(max(cfg.shadowTint.rgb, float3(0.0, 0.0, 0.0)), 2.2);

    bool isUnlit = (flags & FLAG_UNLIT) != 0u;
    bool isCel = (flags & FLAG_CEL) != 0u && cfg.header.z >= 2u;
    bool isRim = (flags & FLAG_FRESNEL_RIM) != 0u && rimStrength > 1e-4;
    bool isHolo = (flags & FLAG_HOLOGRAM_SCAN) != 0u;
    bool isOutline = (flags & FLAG_OUTLINE) != 0u && outlineWidth > 0.01;

    // 1. Unlit flattening (removes shading gradients into clean graphic albedo).
    if (isUnlit) {
        float3 flatHue = lin / max(origLuma, 0.06) * 0.28;
        lin = lerp(lin, min(flatHue, float3(1.2, 1.2, 1.2)), 0.88);
    }

    // 2. Albedo tint (multiplicative at low strength, luma-preserving recolor at high strength).
    if (tintStrength > 1e-4) {
        float3 mulTint = lin * tintLin;
        float recolorScale = isUnlit ? 0.34 : (0.14 + origLuma * 1.45);
        float3 recolorTint = tintLin * recolorScale;
        float3 targetTint = lerp(mulTint, recolorTint, smoothstep(0.15, 0.78, tintStrength));
        lin = lerp(lin, targetTint, tintStrength);
    }

    // 3. Per-hero exposure, contrast around 0.18 mid-gray, and luma-preserving saturation.
    if (abs(exposure) > 1e-4)
        lin *= exp2(exposure);
    if (abs(contrast - 1.0) > 1e-4)
        lin = max(float3(0.0, 0.0, 0.0), (lin - 0.18) * contrast + 0.18);
    float luma = dot(lin, float3(0.2126, 0.7152, 0.0722));
    if (abs(saturation - 1.0) > 1e-4)
        lin = max(float3(0.0, 0.0, 0.0), lerp(float3(luma, luma, luma), lin, saturation));

    // Studio 3-point key / fill / back directions anchored in camera space.
    float3 Lkey = SafeNormalize(-camRight * 0.56 + camUp * 0.64 + V * 0.52, V);
    float3 Lfill = SafeNormalize(camRight * 0.72 - camUp * 0.22 + V * 0.66, V);
    float3 Lback = SafeNormalize(camRight * 0.25 + camUp * 0.76 - V * 0.60, camUp);
    float rough = clamp(0.45 + roughnessBias * 0.45, 0.04, 0.98);

    // 4. Quantized NPR Cel / Toon Ramp.
    if (!isUnlit && isCel) {
        float bands = clamp(float(cfg.header.z), 2.0, 6.0);
        float ndotl = saturate(dot(N, Lkey) * 0.55 + 0.45);
        float lumSignal = saturate(pow(max(origLuma * 2.2, 0.0), 0.55));
        float signal = hasDepth ? (ndotl * 0.72 + lumSignal * 0.28) : lumSignal;

        float scaled = signal * bands;
        float baseBand = floor(scaled);
        float fracBand = frac(scaled);
        float stepW = smoothstep(0.42, 0.58, fracBand);
        float quantized = saturate((baseBand + stepW) / bands);

        float3 baseAlbedo = lin / max(luma, 0.08) * clamp(luma, 0.12, 0.65);
        float shadowMix = 1.0 - smoothstep(0.18, 0.55, quantized);
        float3 litCel = baseAlbedo * (0.38 + 0.95 * quantized);
        float3 shadowCol = lerp(baseAlbedo * 0.35, shadowTintLin * 0.85, 0.72);
        lin = lerp(litCel, shadowCol, shadowMix);

        // Crisp stylized specular cel highlight on top lit curve.
        float3 H = SafeNormalize(Lkey + V, V);
        float celSpec = smoothstep(0.86, 0.90, saturate(dot(N, H))) * (1.0 - rough * 0.6);
        lin += float3(0.42, 0.40, 0.36) * celSpec;
    }

    // 5. PBR Roughness & Metallic Response (studio GGX + reflection dome + chalky clay).
    if (!isUnlit && !isCel && (metallic > 0.01 || abs(roughnessBias) > 0.02)) {
        if (roughnessBias > 0.12 && metallic < 0.15) {
            // Matte Clay: flatten glossy hotspots into soft, chalky sculptural diffuse.
            float clayAmt = saturate((roughnessBias - 0.12) / 0.88);
            float wrapKey = saturate((dot(N, Lkey) + 0.35) / 1.35);
            float wrapFill = saturate((dot(N, Lfill) + 0.45) / 1.45);
            float hemi = saturate(dot(N, camUp) * 0.5 + 0.5);
            float3 clayLight = float3(0.95, 0.91, 0.86) * (wrapKey * 0.78) +
                               float3(0.55, 0.60, 0.68) * (wrapFill * 0.24) +
                               shadowTintLin * ((1.0 - wrapKey) * 0.38 + (1.0 - hemi) * 0.15);
            float3 clayAlbedo = lerp(lin, tintLin * 0.52, tintStrength * 0.65);
            lin = lerp(lin, clayAlbedo * clayLight, clayAmt * 0.88);
        }

        float metalSpecMask = saturate(metallic + max(0.0, -roughnessBias) * 0.85);
        if (metalSpecMask > 0.01) {
            float3 baseAlbedo = max(lerp(lin, tintLin * 0.78, metallic * tintStrength),
                                    float3(0.02, 0.02, 0.02));
            float3 F0 = lerp(float3(0.04, 0.04, 0.04), baseAlbedo, metallic);
            float NdotV = saturate(dot(N, V));
            float3 Fview = F0 + (1.0 - F0) * pow(max(1.0 - NdotV, 0.0), 5.0);

            float3 spec = EvalGgxSpecular(N, V, Lkey, rough, F0) * float3(1.45, 1.38, 1.30) +
                          EvalGgxSpecular(N, V, Lfill, rough, F0) * float3(0.65, 0.74, 0.88) +
                          EvalGgxSpecular(N, V, Lback, rough, F0) * float3(0.85, 0.90, 1.00);

            float3 R = reflect(-V, N);
            float3 envCol = EvalStudioDome(R, camRight, camUp, rough);
            float envStrength = saturate(metallic * 0.92 + max(0.0, -roughnessBias) * 0.45);
            float3 diffusePart = lin * (1.0 - metallic * 0.86);
            float3 metalTintShade = shadowTintLin * 0.22 * metallic;
            lin = diffusePart + metalTintShade + envCol * Fview * envStrength +
                  spec * (0.45 + 0.55 * metalSpecMask);
        }
    }

    // 6. Fresnel Rim Light.
    if (isRim) {
        float fresnel = pow(max(1.0 - saturate(dot(N, V)), 0.0), rimPower);
        lin += rimLin * rimStrength * fresnel;
    }

    // 7. Hologram Scanlines & Translucent Core Lift.
    if (isHolo) {
        float t = meta.y;
        float scanPhase = float(rtPx.y) * 0.62 + dot(worldPos, camUp) * 0.08 - t * 14.0;
        float scanBand = 0.48 + 0.52 * sin(scanPhase * kPi);
        float majorSweep = pow(0.5 + 0.5 * sin(uv.y * 14.0 - t * 3.0), 6.0);
        float edgeGlow = pow(max(1.0 - saturate(dot(N, V)), 0.0), 1.85);
        float3 holoBase = max(tintLin, float3(0.03, 0.35, 0.55));
        // Translucent dark-cyan interior core with blazing Fresnel edge & scanlines.
        float coreWeight = 0.34 + 0.66 * edgeGlow;
        lin = lin * coreWeight * scanBand +
              holoBase * (0.04 + 0.68 * edgeGlow + 0.28 * majorSweep * scanBand);
    }

    // 8. Emissive / Glow.
    if (emissiveStrength > 1e-4) {
        float emMod = isUnlit ? 1.0
                              : (isHolo ? (0.18 + 0.82 * pow(max(1.0 - saturate(dot(N, V)), 0.0), 1.6))
                                        : (0.42 + 0.58 * saturate(luma * 1.4 + 0.2)));
        lin += emissiveLin * emissiveStrength * emMod;
    }

    // Soft C1-continuous filmic shoulder above 0.85 so bright metallic/hologram
    // highlights roll off cleanly without harsh clipping.
    float3 over = max(lin - 0.85, float3(0.0, 0.0, 0.0));
    float3 outLin = min(lin, float3(0.85, 0.85, 0.85)) + over / (1.0 + over * 1.15);

    float3 outCol = isLinearRt ? saturate(outLin) : pow(saturate(outLin), 1.0 / 2.2);

    // 9. Crisp Silhouette & Internal Crease Ink Outline (applied post-shade).
    if (isOutline) {
        float edge = EvalOutlineEdge(mPx, dPx, slot, outlineWidth, dC, worldPos, N, distToCam,
                                     ivp, hasDepth);
        float3 inkCol = isLinearRt ? (shadowTintLin * 0.06) : (cfg.shadowTint.rgb * 0.16);
        outCol = lerp(outCol, inkCol, edge * 0.96);
    }

    if (any(isnan(outCol)) || any(isinf(outCol)))
        return srcSample;
    return float4(saturate(outCol), srcSample.a);
}
)";

std::mutex gConfigMutex;
actor_look_wire::Config gConfig{};
std::atomic<std::uint32_t> gActiveCount{0};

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
    ComPtr<ID3D11BlendState> blend_opaque;
    ComPtr<ID3D11RasterizerState> rast;
    ComPtr<ID3D11DepthStencilState> dss_off;
    ComPtr<ID3D11Texture2D> color_copy;
    ComPtr<ID3D11ShaderResourceView> color_srv;
    std::uint32_t color_w = 0;
    std::uint32_t color_h = 0;
    DXGI_FORMAT color_fmt = DXGI_FORMAT_UNKNOWN;
    ComPtr<ID3D11Texture2D> depth_copy;
    ComPtr<ID3D11ShaderResourceView> depth_srv;
    std::uint32_t depth_w = 0;
    std::uint32_t depth_h = 0;
    DXGI_FORMAT depth_fmt = DXGI_FORMAT_UNKNOWN;
    std::uint32_t idle_frames = 0;
};

std::mutex gGpuMutex;
GpuState gGpu{};

// RAII DX11 state backup so render/render_explicit never leaks pipeline state.
struct PipelineGuard {
    ID3D11DeviceContext* ctx = nullptr;
    ID3D11VertexShader* vs = nullptr;
    ID3D11PixelShader* ps = nullptr;
    ID3D11ComputeShader* cs = nullptr;
    ID3D11InputLayout* il = nullptr;
    D3D11_PRIMITIVE_TOPOLOGY topo = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
    ID3D11RasterizerState* rs = nullptr;
    ID3D11DepthStencilState* dss = nullptr;
    UINT stencil_ref = 0;
    ID3D11BlendState* bs = nullptr;
    float blend_factor[4]{};
    UINT sample_mask = 0xFFFFFFFFu;
    ID3D11RenderTargetView* rtvs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT]{};
    ID3D11DepthStencilView* dsv = nullptr;
    ID3D11Buffer* ps_cb0 = nullptr;
    ID3D11ShaderResourceView* ps_srvs[4]{};
    ID3D11Buffer* cs_cb0 = nullptr;
    ID3D11ShaderResourceView* cs_srv0 = nullptr;
    ID3D11UnorderedAccessView* cs_uav0 = nullptr;
    D3D11_VIEWPORT vps[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE]{};
    UINT vp_count = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;

    explicit PipelineGuard(ID3D11DeviceContext* c) noexcept : ctx(c) {
        if (!ctx)
            return;
        ctx->VSGetShader(&vs, nullptr, nullptr);
        ctx->PSGetShader(&ps, nullptr, nullptr);
        ctx->CSGetShader(&cs, nullptr, nullptr);
        ctx->IAGetInputLayout(&il);
        ctx->IAGetPrimitiveTopology(&topo);
        ctx->RSGetState(&rs);
        ctx->RSGetViewports(&vp_count, vps);
        ctx->OMGetDepthStencilState(&dss, &stencil_ref);
        ctx->OMGetBlendState(&bs, blend_factor, &sample_mask);
        ctx->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, rtvs, &dsv);
        ctx->PSGetConstantBuffers(0, 1, &ps_cb0);
        ctx->PSGetShaderResources(0, 4, ps_srvs);
        ctx->CSGetConstantBuffers(0, 1, &cs_cb0);
        ctx->CSGetShaderResources(0, 1, &cs_srv0);
        ctx->CSGetUnorderedAccessViews(0, 1, &cs_uav0);
    }

    ~PipelineGuard() noexcept {
        if (!ctx)
            return;
        ctx->OMSetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, rtvs, dsv);
        ctx->OMSetBlendState(bs, blend_factor, sample_mask);
        ctx->OMSetDepthStencilState(dss, stencil_ref);
        ctx->RSSetState(rs);
        ctx->RSSetViewports(vp_count, vps);
        ctx->IASetInputLayout(il);
        ctx->IASetPrimitiveTopology(topo);
        ctx->VSSetShader(vs, nullptr, 0);
        ctx->PSSetShader(ps, nullptr, 0);
        ctx->PSSetConstantBuffers(0, 1, &ps_cb0);
        ctx->PSSetShaderResources(0, 4, ps_srvs);
        ctx->CSSetShader(cs, nullptr, 0);
        ctx->CSSetConstantBuffers(0, 1, &cs_cb0);
        ctx->CSSetShaderResources(0, 1, &cs_srv0);
        ctx->CSSetUnorderedAccessViews(0, 1, &cs_uav0, nullptr);

        if (vs) vs->Release();
        if (ps) ps->Release();
        if (cs) cs->Release();
        if (il) il->Release();
        if (rs) rs->Release();
        if (dss) dss->Release();
        if (bs) bs->Release();
        for (auto*& rtv : rtvs) {
            if (rtv) rtv->Release();
        }
        if (dsv) dsv->Release();
        if (ps_cb0) ps_cb0->Release();
        for (auto*& srv : ps_srvs) {
            if (srv) srv->Release();
        }
        if (cs_cb0) cs_cb0->Release();
        if (cs_srv0) cs_srv0->Release();
        if (cs_uav0) cs_uav0->Release();
    }
};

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
    gGpu.blend_opaque.Reset();
    gGpu.rast.Reset();
    gGpu.dss_off.Reset();
    gGpu.color_copy.Reset();
    gGpu.color_srv.Reset();
    gGpu.color_w = 0;
    gGpu.color_h = 0;
    gGpu.color_fmt = DXGI_FORMAT_UNKNOWN;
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
    if (FAILED(D3DCompile(kActorLookViewCsHlsl, std::strlen(kActorLookViewCsHlsl),
                          "dolly_actor_look_view.hlsl", nullptr, nullptr, "BuildViewCS", "cs_5_0",
                          D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &cs_blob, &err)))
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
    vd.ByteWidth = sizeof(ActorLookViewData);
    vd.Usage = D3D11_USAGE_DEFAULT;
    vd.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
    vd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
    vd.StructureByteStride = sizeof(ActorLookViewData);
    ActorLookViewData zero{};
    D3D11_SUBRESOURCE_DATA init{&zero, 0, 0};
    if (FAILED(device->CreateBuffer(&vd, &init, &gGpu.view_buf)) ||
        FAILED(device->CreateUnorderedAccessView(gGpu.view_buf.Get(), nullptr, &gGpu.view_uav)) ||
        FAILED(device->CreateShaderResourceView(gGpu.view_buf.Get(), nullptr, &gGpu.view_srv)))
        return false;
    return true;
}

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
    if (gGpu.device == device && gGpu.vs && gGpu.ps && gGpu.cb && gGpu.blend_opaque && gGpu.rast &&
        gGpu.dss_off)
        return true;
    release_gpu_locked();
    gGpu.device = device;

    ComPtr<ID3DBlob> vs_blob, ps_blob, err;
    std::string hlsl_src;
    hlsl_src.reserve(std::strlen(kActorLookHlslPart1) + std::strlen(kActorLookHlslPart2));
    hlsl_src.append(kActorLookHlslPart1);
    hlsl_src.append(kActorLookHlslPart2);
    if (FAILED(D3DCompile(hlsl_src.data(), hlsl_src.size(), "dolly_actor_look.hlsl", nullptr,
                          nullptr, "VSMain", "vs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &vs_blob,
                          &err)))
        return false;
    err.Reset();
    if (FAILED(D3DCompile(hlsl_src.data(), hlsl_src.size(), "dolly_actor_look.hlsl", nullptr,
                          nullptr, "PSMain", "ps_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &ps_blob,
                          &err)))
        return false;
    if (FAILED(device->CreateVertexShader(vs_blob->GetBufferPointer(), vs_blob->GetBufferSize(),
                                          nullptr, &gGpu.vs)) ||
        FAILED(device->CreatePixelShader(ps_blob->GetBufferPointer(), ps_blob->GetBufferSize(),
                                         nullptr, &gGpu.ps))) {
        release_gpu_locked();
        return false;
    }

    D3D11_BUFFER_DESC cbd{};
    cbd.ByteWidth = sizeof(ActorLookConstants);
    cbd.Usage = D3D11_USAGE_DYNAMIC;
    cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(device->CreateBuffer(&cbd, nullptr, &gGpu.cb))) {
        release_gpu_locked();
        return false;
    }

    D3D11_BLEND_DESC bd{};
    bd.RenderTarget[0].BlendEnable = FALSE;
    bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    if (FAILED(device->CreateBlendState(&bd, &gGpu.blend_opaque))) {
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

DXGI_FORMAT concrete_color_format(DXGI_FORMAT tex_fmt, DXGI_FORMAT rtv_fmt) noexcept {
    if (rtv_fmt != DXGI_FORMAT_UNKNOWN)
        return rtv_fmt;
    switch (tex_fmt) {
    case DXGI_FORMAT_R8G8B8A8_TYPELESS:
        return DXGI_FORMAT_R8G8B8A8_UNORM;
    case DXGI_FORMAT_B8G8R8A8_TYPELESS:
        return DXGI_FORMAT_B8G8R8A8_UNORM;
    case DXGI_FORMAT_R10G10B10A2_TYPELESS:
        return DXGI_FORMAT_R10G10B10A2_UNORM;
    case DXGI_FORMAT_R16G16B16A16_TYPELESS:
        return DXGI_FORMAT_R16G16B16A16_FLOAT;
    default:
        return tex_fmt;
    }
}

bool is_linear_color_format(DXGI_FORMAT fmt) noexcept {
    switch (fmt) {
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
    case DXGI_FORMAT_R16G16B16A16_FLOAT:
    case DXGI_FORMAT_R11G11B10_FLOAT:
    case DXGI_FORMAT_R32G32B32A32_FLOAT:
        return true;
    default:
        return false;
    }
}

ID3D11ShaderResourceView* copy_target_color_locked(ID3D11Device* device, ID3D11DeviceContext* ctx,
                                                   ID3D11RenderTargetView* target,
                                                   std::uint32_t& out_w, std::uint32_t& out_h,
                                                   bool& out_linear) noexcept {
    ComPtr<ID3D11Resource> rt_res;
    target->GetResource(&rt_res);
    if (!rt_res)
        return nullptr;
    ComPtr<ID3D11Texture2D> rt_tex;
    if (FAILED(rt_res.As(&rt_tex)) || !rt_tex)
        return nullptr;

    D3D11_TEXTURE2D_DESC td{};
    rt_tex->GetDesc(&td);
    D3D11_RENDER_TARGET_VIEW_DESC rtvd{};
    target->GetDesc(&rtvd);
    const DXGI_FORMAT fmt = concrete_color_format(td.Format, rtvd.Format);
    if (td.Width == 0 || td.Height == 0 || fmt == DXGI_FORMAT_UNKNOWN)
        return nullptr;

    if (!gGpu.color_copy || !gGpu.color_srv || gGpu.color_w != td.Width ||
        gGpu.color_h != td.Height || gGpu.color_fmt != fmt) {
        gGpu.color_copy.Reset();
        gGpu.color_srv.Reset();
        D3D11_TEXTURE2D_DESC ctd{};
        ctd.Width = td.Width;
        ctd.Height = td.Height;
        ctd.MipLevels = 1;
        ctd.ArraySize = 1;
        ctd.Format = fmt;
        ctd.SampleDesc.Count = 1;
        ctd.SampleDesc.Quality = 0;
        ctd.Usage = D3D11_USAGE_DEFAULT;
        ctd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(device->CreateTexture2D(&ctd, nullptr, &gGpu.color_copy))) {
            dx11::device_sentinel().check_alive(device, "actor_look_color");
            return nullptr;
        }
        D3D11_SHADER_RESOURCE_VIEW_DESC sd{};
        sd.Format = fmt;
        sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        sd.Texture2D.MipLevels = 1;
        if (FAILED(device->CreateShaderResourceView(gGpu.color_copy.Get(), &sd,
                                                    &gGpu.color_srv))) {
            dx11::device_sentinel().check_alive(device, "actor_look_color");
            gGpu.color_copy.Reset();
            return nullptr;
        }
        gGpu.color_w = td.Width;
        gGpu.color_h = td.Height;
        gGpu.color_fmt = fmt;
    }

    const UINT src_sub = (rtvd.ViewDimension == D3D11_RTV_DIMENSION_TEXTURE2D)
                             ? rtvd.Texture2D.MipSlice
                             : 0u;
    if (td.SampleDesc.Count > 1u) {
        ctx->ResolveSubresource(gGpu.color_copy.Get(), 0, rt_tex.Get(), src_sub, fmt);
    } else {
        ctx->CopySubresourceRegion(gGpu.color_copy.Get(), 0, 0, 0, 0, rt_tex.Get(), src_sub,
                                   nullptr);
    }
    out_w = td.Width;
    out_h = td.Height;
    out_linear = is_linear_color_format(fmt);
    return gGpu.color_srv.Get();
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
            dx11::device_sentinel().check_alive(device, "actor_look_depth");
            return nullptr;
        }
        D3D11_SHADER_RESOURCE_VIEW_DESC sd{};
        sd.Format = srv_fmt;
        sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        sd.Texture2D.MipLevels = 1;
        if (FAILED(device->CreateShaderResourceView(gGpu.depth_copy.Get(), &sd,
                                                    &gGpu.depth_srv))) {
            dx11::device_sentinel().check_alive(device, "actor_look_depth");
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

void query_srv_dims(ID3D11ShaderResourceView* srv, std::uint32_t fallback_w,
                    std::uint32_t fallback_h, std::uint32_t& out_w,
                    std::uint32_t& out_h) noexcept {
    out_w = fallback_w;
    out_h = fallback_h;
    if (!srv)
        return;
    ComPtr<ID3D11Resource> res;
    srv->GetResource(&res);
    if (!res)
        return;
    ComPtr<ID3D11Texture2D> tex;
    if (SUCCEEDED(res.As(&tex)) && tex) {
        D3D11_TEXTURE2D_DESC td{};
        tex->GetDesc(&td);
        if (td.Width > 0 && td.Height > 0) {
            out_w = td.Width;
            out_h = td.Height;
        }
    }
}

ActorLookGpuRow pack_gpu_row(const actor_look_wire::Row& raw) noexcept {
    const actor_look_wire::Row r = actor_look_wire::clamp_row(raw);
    ActorLookGpuRow g{};
    g.flags = r.flags;
    g.preset = r.preset;
    g.toon_bands = r.toon_bands;
    g.pad0 = 0;
    g.tint_rgba[0] = r.tint_rgb[0];
    g.tint_rgba[1] = r.tint_rgb[1];
    g.tint_rgba[2] = r.tint_rgb[2];
    g.tint_rgba[3] = r.tint_strength;
    g.emissive_rgba[0] = r.emissive_rgb[0];
    g.emissive_rgba[1] = r.emissive_rgb[1];
    g.emissive_rgba[2] = r.emissive_rgb[2];
    g.emissive_rgba[3] = r.emissive_strength;
    g.rim_rgba[0] = r.rim_rgb[0];
    g.rim_rgba[1] = r.rim_rgb[1];
    g.rim_rgba[2] = r.rim_rgb[2];
    g.rim_rgba[3] = r.rim_strength;
    g.surface_params[0] = r.rim_power;
    g.surface_params[1] = r.roughness_bias;
    g.surface_params[2] = r.metallic;
    g.surface_params[3] = r.outline_width;
    g.grade_params[0] = r.exposure;
    g.grade_params[1] = r.saturation;
    g.grade_params[2] = r.contrast;
    g.grade_params[3] = 0.0f;
    g.shadow_tint[0] = r.shadow_tint_rgb[0];
    g.shadow_tint[1] = r.shadow_tint_rgb[1];
    g.shadow_tint[2] = r.shadow_tint_rgb[2];
    g.shadow_tint[3] = 0.0f;
    return g;
}

bool render_impl_locked(ID3D11Device* device, ID3D11DeviceContext* ctx,
                        ID3D11RenderTargetView* target, ID3D11ShaderResourceView* hero_matte_srv,
                        ID3D11ShaderResourceView* depth_srv, ID3D11ShaderResourceView* gpu_view_srv,
                        std::uint32_t matte_w, std::uint32_t matte_h, const float inv_view_proj[16],
                        const float cam_pos[3], const ResolvedSlot* slots,
                        std::uint32_t slot_count, float time_seconds) noexcept {
    gGpu.idle_frames = 0;
    if (!ensure_shaders_locked(device))
        return false;

    ActorLookConstants cb{};
    // First pass: apply All-Heroes fallback (slot == 0) across hero slots 1..63.
    for (std::uint32_t i = 0; i < slot_count; ++i) {
        if (slots[i].slot == 0u && (slots[i].row.flags & actor_look_wire::kFlagEnabled) != 0u) {
            const ActorLookGpuRow gpu_row = pack_gpu_row(slots[i].row);
            for (std::uint32_t s = 1; s < kMaxMatteSlots; ++s)
                cb.slots[s] = gpu_row;
        }
    }
    // Second pass: specific slot overrides win over All-Heroes fallback.
    for (std::uint32_t i = 0; i < slot_count; ++i) {
        const std::uint32_t s = slots[i].slot;
        if (s >= 1u && s < kMaxMatteSlots &&
            (slots[i].row.flags & actor_look_wire::kFlagEnabled) != 0u) {
            cb.slots[s] = pack_gpu_row(slots[i].row);
        }
    }
    // World slot 0 is ALWAYS disabled so map/world pixels are discarded bit-for-bit.
    cb.slots[0] = ActorLookGpuRow{};

    std::uint32_t active_slots = 0;
    for (std::uint32_t s = 1; s < kMaxMatteSlots; ++s)
        if ((cb.slots[s].flags & actor_look_wire::kFlagEnabled) != 0u)
            ++active_slots;
    if (active_slots == 0)
        return true;

    std::uint32_t rt_w = 0, rt_h = 0;
    bool rt_linear = false;
    ID3D11ShaderResourceView* color_srv =
        copy_target_color_locked(device, ctx, target, rt_w, rt_h, rt_linear);
    if (!color_srv || rt_w == 0 || rt_h == 0)
        return false;

    std::uint32_t d_w = matte_w, d_h = matte_h;
    query_srv_dims(depth_srv, matte_w, matte_h, d_w, d_h);
    std::uint32_t m_w = matte_w, m_h = matte_h;
    query_srv_dims(hero_matte_srv, matte_w, matte_h, m_w, m_h);

    if (inv_view_proj)
        std::memcpy(cb.inv_view_proj, inv_view_proj, sizeof(cb.inv_view_proj));
    if (cam_pos) {
        cb.camera_pos[0] = cam_pos[0];
        cb.camera_pos[1] = cam_pos[1];
        cb.camera_pos[2] = cam_pos[2];
    }
    cb.camera_pos[3] = 1.0f;
    cb.rt_info[0] = static_cast<float>(rt_w);
    cb.rt_info[1] = static_cast<float>(rt_h);
    cb.rt_info[2] = 1.0f / static_cast<float>(rt_w);
    cb.rt_info[3] = 1.0f / static_cast<float>(rt_h);
    cb.matte_info[0] = static_cast<float>(m_w);
    cb.matte_info[1] = static_cast<float>(m_h);
    cb.matte_info[2] = 1.0f / static_cast<float>(m_w);
    cb.matte_info[3] = 1.0f / static_cast<float>(m_h);
    cb.depth_info[0] = static_cast<float>(d_w);
    cb.depth_info[1] = static_cast<float>(d_h);
    cb.depth_info[2] = 1.0f / static_cast<float>(d_w);
    cb.depth_info[3] = 1.0f / static_cast<float>(d_h);
    cb.meta[0] = gpu_view_srv ? 1.0f : 0.0f;
    cb.meta[1] = std::isfinite(time_seconds) ? time_seconds : 0.0f;
    cb.meta[2] = static_cast<float>(active_slots);
    cb.meta[3] = rt_linear ? 1.0f : 0.0f;

    D3D11_MAPPED_SUBRESOURCE mapped{};
    const HRESULT map_hr = ctx->Map(gGpu.cb.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped);
    if (FAILED(map_hr)) {
        dx11::device_sentinel().check_result(map_hr, device, "actor_look_cb");
        return false;
    }
    std::memcpy(mapped.pData, &cb, sizeof(cb));
    ctx->Unmap(gGpu.cb.Get(), 0);

    PipelineGuard guard(ctx);

    D3D11_VIEWPORT vp{};
    vp.Width = static_cast<float>(rt_w);
    vp.Height = static_cast<float>(rt_h);
    vp.MinDepth = 0.0f;
    vp.MaxDepth = 1.0f;
    ctx->RSSetViewports(1, &vp);
    ctx->RSSetState(gGpu.rast.Get());
    ctx->OMSetDepthStencilState(gGpu.dss_off.Get(), 0);
    const float blend_factor[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    ctx->OMSetBlendState(gGpu.blend_opaque.Get(), blend_factor, 0xFFFFFFFFu);
    ctx->OMSetRenderTargets(1, &target, nullptr);
    ctx->IASetInputLayout(nullptr);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->VSSetShader(gGpu.vs.Get(), nullptr, 0);
    ctx->PSSetShader(gGpu.ps.Get(), nullptr, 0);
    ID3D11Buffer* cbs[1] = {gGpu.cb.Get()};
    ctx->PSSetConstantBuffers(0, 1, cbs);
    ID3D11ShaderResourceView* srvs[4] = {color_srv, hero_matte_srv, depth_srv, gpu_view_srv};
    ctx->PSSetShaderResources(0, 4, srvs);
    ctx->Draw(3, 0);
    ID3D11ShaderResourceView* nulls[4] = {nullptr, nullptr, nullptr, nullptr};
    ctx->PSSetShaderResources(0, 4, nulls);
    return true;
}

}  // namespace

void update_config(const actor_look_wire::Config& config) noexcept {
    std::lock_guard<std::mutex> lock(gConfigMutex);
    gConfig = config;
    gActiveCount.store(gConfig.enabled_count(), std::memory_order_release);
}

void clear() noexcept {
    std::lock_guard<std::mutex> lock(gConfigMutex);
    gConfig = actor_look_wire::Config{};
    gActiveCount.store(0, std::memory_order_release);
}

bool wants_render() noexcept {
    return gActiveCount.load(std::memory_order_acquire) > 0;
}

std::uint32_t active_count() noexcept {
    return gActiveCount.load(std::memory_order_acquire);
}

bool render_explicit(ID3D11Device* device, ID3D11DeviceContext* ctx,
                     ID3D11RenderTargetView* target, ID3D11ShaderResourceView* hero_matte_srv,
                     ID3D11ShaderResourceView* depth_srv, std::uint32_t width,
                     std::uint32_t height, const float inv_view_proj[16], const float cam_pos[3],
                     const ResolvedSlot* slots, std::uint32_t slot_count,
                     float time_seconds) noexcept {
    if (!device || !ctx || !target || !hero_matte_srv || !depth_srv || width == 0 || height == 0 ||
        !inv_view_proj || !cam_pos || !slots || slot_count == 0)
        return false;
    if (!dx11::device_sentinel().check_alive(device, "actor_look"))
        return false;

    std::lock_guard<std::mutex> lock(gGpuMutex);
    return render_impl_locked(device, ctx, target, hero_matte_srv, depth_srv, nullptr, width,
                              height, inv_view_proj, cam_pos, slots, slot_count, time_seconds);
}

bool render(ID3D11Device* device, ID3D11DeviceContext* ctx, ID3D11RenderTargetView* target,
            const depth::SceneFrame* frame, float time_seconds) noexcept {
    actor_look_wire::Config local{};
    {
        std::lock_guard<std::mutex> lock(gConfigMutex);
        local = gConfig;
    }
    if (!local.active()) {
        std::lock_guard<std::mutex> lock(gGpuMutex);
        if (gGpu.device && ++gGpu.idle_frames >= kIdleReclaimFrames)
            release_gpu_locked();
        return false;
    }
    if (!device || !ctx || !target || !frame)
        return false;
    if (!dx11::device_sentinel().check_alive(device, "actor_look"))
        return false;
    ID3D11Texture2D* depth_tex = frame->texture();
    if (!depth_tex)
        return false;

    std::uint32_t mw = 0, mh = 0;
    ID3D11ShaderResourceView* matte_srv = player_capture::hero_matte_srv(mw, mh);
    if (!matte_srv || mw == 0 || mh == 0)
        return false;

    std::array<ResolvedSlot, actor_look_wire::kMaxSlots> resolved{};
    std::uint32_t resolved_count = 0;
    const std::uint32_t n =
        (std::min)(local.count, static_cast<std::uint32_t>(actor_look_wire::kMaxSlots));
    for (std::uint32_t i = 0; i < n; ++i) {
        const auto& r = local.rows[i];
        if ((r.flags & actor_look_wire::kFlagEnabled) == 0u)
            continue;
        if (r.uid == actor_look_wire::kUidAllHeroes) {
            resolved[resolved_count++] = ResolvedSlot{0u, r};
        } else {
            const std::uint8_t slot = player_capture::hero_matte_slot_for_uid(r.uid);
            if (slot != 0u && slot < kMaxMatteSlots)
                resolved[resolved_count++] = ResolvedSlot{static_cast<std::uint32_t>(slot), r};
        }
    }
    if (resolved_count == 0)
        return true;

    std::lock_guard<std::mutex> lock(gGpuMutex);
    if (!ensure_shaders_locked(device))
        return false;
    ID3D11ShaderResourceView* depth_srv = copy_depth_srv_locked(device, ctx, depth_tex);
    if (!depth_srv)
        return false;
    PipelineGuard cs_guard(ctx);
    ID3D11ShaderResourceView* gpu_view_srv =
        build_gpu_view_locked(device, ctx, *frame, gGpu.depth_w, gGpu.depth_h);
    if (!gpu_view_srv)
        return false;
    return render_impl_locked(device, ctx, target, matte_srv, depth_srv, gpu_view_srv, mw, mh,
                              nullptr, nullptr, resolved.data(), resolved_count, time_seconds);
}

void release_gpu() noexcept {
    std::lock_guard<std::mutex> lock(gGpuMutex);
    release_gpu_locked();
}

}  // namespace dolly::actor_look_dx11
