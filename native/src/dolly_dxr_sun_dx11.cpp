#include "dolly_dxr_sun_dx11.hpp"
#include "dolly_dx11_device_sentinel.hpp"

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
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <vector>

namespace dolly::dxr_sun_dx11 {

using Microsoft::WRL::ComPtr;

namespace {

constexpr float kPi = 3.14159265358979323846f;
constexpr float kDegToRad = kPi / 180.0f;
constexpr std::uint32_t kIdleReclaimFrames = 180;
constexpr std::uint32_t kCalibMaxCandidates = 16;
constexpr std::uint32_t kCalibStride = 1024;
constexpr std::uint32_t kCalibMinBytes = 464;

struct SunViewData {
    float view_proj[16];
    float inv_view_proj[16];
    float camera_pos[4];  // xyz, valid
};

struct ViewBuildConstants {
    std::uint32_t count, width, height, stride;
    std::uint32_t vp_x, vp_y, pad0, pad1;
};

struct SunPassConstants {
    float view_proj[16];
    float inv_view_proj[16];
    float camera_pos[4];     // xyz, use_gpu_view
    float screen_info[4];    // w, h, 1/w, 1/h
    float sun_dir[4];        // xyz normalized, reverse_z
    float sun_tangent[4];    // xyz, sin_half_angle
    float sun_bitangent[4];  // xyz, bias
    float sun_color[4];      // rgb, sun_intensity
    float shadow_tint[4];    // rgb, shadow_darkness
    float params0[4];        // bounce_lift, ray_distance, contact_thickness, flags
    float params1[4];        // frame_index, soft_penumbra, has_dxr_vis, 0
    float rt_info[4];        // rt_w, rt_h, 1/rt_w, 1/rt_h
    float matte_info[4];     // matte_w, matte_h, has_matte, 0
};
static_assert(sizeof(SunPassConstants) % 16 == 0, "SunPassConstants 16-byte aligned");

const char* kSunViewCsHlsl = R"(
struct ViewData {
    row_major float4x4 viewProj;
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
    invalid.viewProj = (float4x4)0;
    invalid.invViewProj = (float4x4)0;
    invalid.cameraPos = float4(0.0, 0.0, 0.0, 0.0);
    outView[0] = invalid;
    for (uint i = 0; i < count; ++i) {
        uint b = i * stride;
        if (!ValidView(b))
            continue;
        float4x4 V = LoadMatrix(b + 128);
        float4x4 P = LoadMatrix(b + 192);
        float4x4 VP = mul(P, transpose(V));
        ViewData o;
        o.viewProj = VP;
        o.invViewProj = Inverse(VP);
        o.cameraPos = float4(At(b, 416), At(b, 420), At(b, 424), 1.0);
        outView[0] = o;
        return;
    }
}
)";

const char* kSunDx11Hlsl = R"(
Texture2D<float> gDepth : register(t0);
Texture2D<float2> gVisIn : register(t1);
Texture2D<float4> gScene : register(t2);
struct ViewData {
    row_major float4x4 viewProj;
    row_major float4x4 invViewProj;
    float4 cameraPos;
};
StructuredBuffer<ViewData> gGpuView : register(t3);
Texture2D<uint> gHeroMatte : register(t4);
SamplerState gPointClamp : register(s0);
SamplerState gLinearClamp : register(s1);

cbuffer SunPassCB : register(b0) {
    row_major float4x4 viewProj;
    row_major float4x4 invViewProj;
    float4 cameraPos;      // xyz, useGpuView
    float4 screenInfo;     // depthW, depthH, 1/depthW, 1/depthH
    float4 sunDir;         // xyz normalized, reverseZ
    float4 sunTangent;     // xyz, sinHalfAngle
    float4 sunBitangent;   // xyz, bias
    float4 sunColor;       // rgb, sunIntensity
    float4 shadowTint;     // rgb, shadowDarkness
    float4 params0;        // bounceLift, rayDistance, contactThickness, flags
    float4 params1;        // frameIndex, softPenumbra, hasDxrVis, 0
    float4 rtInfo;         // rtW, rtH, 1/rtW, 1/rtH
    float4 matteInfo;      // matteW, matteH, hasMatte, 0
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

float CopyDepthPS(VSOut inp) : SV_Target {
    int2 maxPx = int2(int(screenInfo.x) - 1, int(screenInfo.y) - 1);
    int2 px = clamp(int2(inp.uv * screenInfo.xy), int2(0, 0), maxPx);
    return gDepth.Load(int3(px, 0));
}

bool IsSkyDepth(float d) {
    if (isnan(d) || isinf(d)) return true;
    return (sunDir.w > 0.5) ? (d <= 1e-6) : (d >= 0.99999);
}

float3 WorldFromDepthUv(float2 uv, float d, float4x4 ivp) {
    float4 ndc = float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, d, 1.0);
    float4 wp = mul(ivp, ndc);
    return wp.xyz / max(abs(wp.w), 1e-6);
}

float3 NormalFromDepth(int2 px, float dC, float3 pC, float4x4 ivp, float3 cam) {
    int2 maxP = int2(int(screenInfo.x) - 1, int(screenInfo.y) - 1);
    int2 pL = int2(max(px.x - 1, 0), px.y);
    int2 pR = int2(min(px.x + 1, maxP.x), px.y);
    int2 pU = int2(px.x, max(px.y - 1, 0));
    int2 pD = int2(px.x, min(px.y + 1, maxP.y));

    float dL = gDepth.Load(int3(pL, 0));
    float dR = gDepth.Load(int3(pR, 0));
    float dU = gDepth.Load(int3(pU, 0));
    float dD = gDepth.Load(int3(pD, 0));

    float3 viewVec = cam - pC;
    float vLen2 = dot(viewVec, viewVec);
    float3 viewDir = (vLen2 > 1e-6) ? viewVec * rsqrt(vLen2) : float3(0.0, 0.0, 1.0);

    bool okL = !IsSkyDepth(dL);
    bool okR = !IsSkyDepth(dR);
    bool okU = !IsSkyDepth(dU);
    bool okD = !IsSkyDepth(dD);
    if ((!okL && !okR) || (!okU && !okD))
        return viewDir;

    bool useR = okR && (!okL || abs(dR - dC) < abs(dL - dC));
    bool useD = okD && (!okU || abs(dD - dC) < abs(dU - dC));
    float2 uvL = (float2(pL) + 0.5) * screenInfo.zw;
    float2 uvR = (float2(pR) + 0.5) * screenInfo.zw;
    float2 uvU = (float2(pU) + 0.5) * screenInfo.zw;
    float2 uvD = (float2(pD) + 0.5) * screenInfo.zw;

    float3 dpdx = useR ? (WorldFromDepthUv(uvR, dR, ivp) - pC) : (pC - WorldFromDepthUv(uvL, dL, ivp));
    float3 dpdy = useD ? (WorldFromDepthUv(uvD, dD, ivp) - pC) : (pC - WorldFromDepthUv(uvU, dU, ivp));
    float3 n = cross(dpdy, dpdx);
    float len2 = dot(n, n);
    if (len2 < 1e-10 || any(isnan(n)) || any(isinf(n)))
        return viewDir;
    n *= rsqrt(len2);
    if (dot(n, viewDir) < 0.0)
        n = -n;
    return n;
}

float IGN(float2 px, float frameIdx) {
    float2 p = px + float2(frameIdx * 5.588238, frameIdx * 5.588238);
    return frac(52.9829189 * frac(dot(p, float2(0.06711056, 0.00583715))));
}

// Pass 1: World-Space Depth Sun Raymarch (24 IGN-jittered steps) + Contact AO.
float2 DepthSunRaymarchPS(VSOut inp) : SV_Target {
    int2 maxPx = int2(int(screenInfo.x) - 1, int(screenInfo.y) - 1);
    int2 px = clamp(int2(inp.uv * screenInfo.xy), int2(0, 0), maxPx);
    float dC = gDepth.Load(int3(px, 0));
    if (IsSkyDepth(dC))
        return float2(1.0, 1.0);

    float4x4 vp = viewProj;
    float4x4 ivp = invViewProj;
    float3 cam = cameraPos.xyz;
    if (cameraPos.w > 0.5) {
        ViewData vd = gGpuView[0];
        if (vd.cameraPos.w < 0.5)
            return float2(1.0, 1.0);
        vp = vd.viewProj;
        ivp = vd.invViewProj;
        cam = vd.cameraPos.xyz;
    }

    float2 uvC = (float2(px) + 0.5) * screenInfo.zw;
    float3 P = WorldFromDepthUv(uvC, dC, ivp);
    float3 N = NormalFromDepth(px, dC, P, ivp, cam);
    float3 sDir = normalize(sunDir.xyz);
    float ndotl = dot(N, sDir);

    float bias = max(sunBitangent.w, 0.5);
    float rayDist = min(max(params0.y, 64.0), 1400.0);
    float thickness = max(params0.z, 8.0);
    float jitter = IGN(float2(px), params1.x);

    float vis = 1.0;
    if (ndotl <= 0.01) {
        vis = 0.0;
    } else {
        // Optional soft penumbra disk perturbation driven by softness_deg.
        float sinHalf = (params1.y > 0.5) ? sunTangent.w : 0.0;
        float angle = jitter * 6.2831853;
        float rad = sqrt(frac(jitter * 1.6180339)) * sinHalf * 0.75;
        float3 marchDir = normalize(sDir + (sunTangent.xyz * cos(angle) + sunBitangent.xyz * sin(angle)) * rad);

        float3 origin = P + N * (bias * 1.15) + marchDir * (bias * 0.5);
        float marchRange = min(rayDist, 950.0);
        const int kSteps = 32;
        [loop] for (int i = 0; i < kSteps; ++i) {
            float u = (float(i) + 0.35 + 0.65 * jitter) / float(kSteps);
            float dist = bias * 1.5 + marchRange * (0.28 * u + 0.72 * u * u);
            float3 Q = origin + marchDir * dist;

            float4 clipQ = mul(vp, float4(Q, 1.0));
            if (clipQ.w <= 1e-4)
                continue;
            float3 ndcQ = clipQ.xyz / clipQ.w;
            float2 uvQ = float2(ndcQ.x * 0.5 + 0.5, 0.5 - ndcQ.y * 0.5);
            if (any(uvQ < 0.002) || any(uvQ > 0.998))
                break;

            float dS = gDepth.SampleLevel(gPointClamp, uvQ, 0);
            if (IsSkyDepth(dS))
                continue;

            float3 wSurf = WorldFromDepthUv(uvQ, dS, ivp);
            float camDistQ = length(Q - cam);
            float camDistS = length(wSurf - cam);
            float dz = camDistQ - camDistS;
            float minZ = max(bias * 0.85, dist * 0.012);
            float maxZ = max(thickness * 3.2, 48.0) + dist * 0.62;
            if (dz > minZ && dz < maxZ) {
                // Soft penumbra attenuation based on distance along ray & occlusion depth.
                float edgeFade = smoothstep(maxZ, maxZ * 0.40, dz);
                float softAtten = lerp(1.0, 0.90, saturate(sinHalf * 8.0) * u);
                vis = min(vis, saturate(1.0 - edgeFade * softAtten));
                if (vis < 0.02)
                    break;
            }
        }
    }

    // Local depth-based contact AO (4 cardinal taps at 3 px radius).
    float ao = 1.0;
    float camDistP = length(P - cam);
    static const float2 kDirs[4] = {
        float2( 3.0,  0.0), float2(-3.0,  0.0),
        float2( 0.0,  3.0), float2( 0.0, -3.0)
    };
    float occ = 0.0;
    [unroll] for (int k = 0; k < 4; ++k) {
        float2 uvT = saturate(uvC + kDirs[k] * screenInfo.zw);
        float dT = gDepth.SampleLevel(gPointClamp, uvT, 0);
        if (!IsSkyDepth(dT)) {
            float3 wT = WorldFromDepthUv(uvT, dT, ivp);
            float3 diff = wT - P;
            float dLen = length(diff);
            if (dLen > 1.0 && dLen < thickness * 2.5) {
                float elev = dot(diff / dLen, N);
                if (elev > 0.25 && length(wT - cam) < camDistP)
                    occ += saturate((elev - 0.25) * 1.4) * (1.0 - dLen / (thickness * 2.5));
            }
        }
    }
    ao = saturate(1.0 - occ * 0.28);
    return float2(vis, ao);
}

// Pass 2: Edge-preserving 5x5 cross-bilateral filter on RG8 visibility map.
float2 BilateralVisPS(VSOut inp) : SV_Target {
    int2 maxPx = int2(int(screenInfo.x) - 1, int(screenInfo.y) - 1);
    int2 px = clamp(int2(inp.uv * screenInfo.xy), int2(0, 0), maxPx);
    float dC = gDepth.Load(int3(px, 0));
    float2 vC = gVisIn.Load(int3(px, 0));
    if (IsSkyDepth(dC))
        return float2(1.0, 1.0);

    // If DXR 1.1 produced crisp 1-spp hard shadows with soft penumbra off, keep edges crisp.
    float radiusScale = (params1.y > 0.5) ? 1.0 : 0.5;
    float depthTol = max(abs(dC) * 0.018, 0.0008);
    float2 sum = vC;
    float wSum = 1.0;

    static const int2 kOffsets[8] = {
        int2(-2,  0), int2( 2,  0), int2( 0, -2), int2( 0,  2),
        int2(-1, -1), int2( 1, -1), int2(-1,  1), int2( 1,  1)
    };
    static const float kSpatial[8] = {
        0.55, 0.55, 0.55, 0.55,
        0.75, 0.75, 0.75, 0.75
    };

    [unroll] for (int i = 0; i < 8; ++i) {
        int2 sp = clamp(px + kOffsets[i], int2(0, 0), maxPx);
        float dS = gDepth.Load(int3(sp, 0));
        if (IsSkyDepth(dS))
            continue;
        float dd = abs(dS - dC) / depthTol;
        float w = kSpatial[i] * radiusScale * exp(-dd * dd * 1.6);
        sum += gVisIn.Load(int3(sp, 0)) * w;
        wSum += w;
    }
    return saturate(sum / max(wSum, 1e-4));
}

// Pass 3: Differential Sun Modulation onto backbuffer.
float4 ModulateSunPS(VSOut inp) : SV_Target {
    int2 maxRtPx = int2(max(int(rtInfo.x) - 1, 0), max(int(rtInfo.y) - 1, 0));
    int2 rtPx = clamp(int2(inp.uv * rtInfo.xy), int2(0, 0), maxRtPx);
    float4 base = gScene.Load(int3(rtPx, 0));

    int2 maxPx = int2(max(int(screenInfo.x) - 1, 0), max(int(screenInfo.y) - 1, 0));
    int2 px = clamp(int2(inp.uv * screenInfo.xy), int2(0, 0), maxPx);
    float dC = gDepth.Load(int3(px, 0));
    float2 visAo = gVisIn.Load(int3(px, 0));
    float visSun = saturate(visAo.x);
    float aoContact = saturate(visAo.y);

    uint flags = uint(params0.w + 0.5);
    bool debugMask = (flags & 16u) != 0u;
    if (debugMask)
        return float4(visSun, visSun * aoContact, aoContact, 1.0);

    bool affectHeroes = (flags & 4u) != 0u;
    if (!affectHeroes && matteInfo.z > 0.5) {
        int2 maxMPx = int2(max(int(matteInfo.x) - 1, 0), max(int(matteInfo.y) - 1, 0));
        int2 mPx = clamp(int2(inp.uv * matteInfo.xy), int2(0, 0), maxMPx);
        if (gHeroMatte.Load(int3(mPx, 0)) > 0u)
            return base;
    }

    if (IsSkyDepth(dC))
        return base;

    float4x4 ivp = invViewProj;
    float3 cam = cameraPos.xyz;
    if (cameraPos.w > 0.5) {
        ViewData vd = gGpuView[0];
        if (vd.cameraPos.w < 0.5)
            return base;
        ivp = vd.invViewProj;
        cam = vd.cameraPos.xyz;
    }

    float2 uvC = (float2(px) + 0.5) * screenInfo.zw;
    float3 P = WorldFromDepthUv(uvC, dC, ivp);
    float3 N = NormalFromDepth(px, dC, P, ivp, cam);
    float3 sDir = normalize(sunDir.xyz);
    float ndotl = saturate(dot(N, sDir));
    float wrapNdotL = saturate((dot(N, sDir) + 0.25) / 1.25);

    float shadowDark = saturate(shadowTint.w);
    float sunPower = max(sunColor.w, 0.0);
    float bounceLift = saturate(params0.x);

    // Shadowed pixels darken smoothly toward shadow_tint_rgb + subtle sky bounce lift.
    float inShadow = 1.0 - visSun;
    float3 darkFloor = shadowTint.rgb * (1.0 - 0.72 * shadowDark) +
                       float3(bounceLift, bounceLift, bounceLift) * 0.24;
    float3 shadowMult = lerp(float3(1.0, 1.0, 1.0), saturate(darkFloor), inShadow * shadowDark);
    float aoMult = lerp(1.0, aoContact, shadowDark * 0.42);

    // Sun-lit surfaces receive warm directional sun lift proportional to ndotl * visSun.
    float3 directLift = base.rgb * sunColor.rgb * (sunPower * 0.58 * ndotl * visSun) +
                        sunColor.rgb * (sunPower * 0.065 * wrapNdotL * ndotl * visSun);

    float3 outRgb = base.rgb * shadowMult * aoMult + directLift;
    // Soft highlight compression preserves golden-hour warmth without hard clipping.
    float3 excess = max(outRgb - 0.86, float3(0.0, 0.0, 0.0));
    outRgb = outRgb - excess + excess / (1.0 + excess * 2.2);
    return float4(saturate(outRgb), base.a);
}
)";

bool invert_4x4(const float m[16], float out[16]) noexcept {
    const float a00 = m[0], a01 = m[1], a02 = m[2], a03 = m[3];
    const float a10 = m[4], a11 = m[5], a12 = m[6], a13 = m[7];
    const float a20 = m[8], a21 = m[9], a22 = m[10], a23 = m[11];
    const float a30 = m[12], a31 = m[13], a32 = m[14], a33 = m[15];

    const float b00 = a00 * a11 - a01 * a10;
    const float b01 = a00 * a12 - a02 * a10;
    const float b02 = a00 * a13 - a03 * a10;
    const float b03 = a01 * a12 - a02 * a11;
    const float b04 = a01 * a13 - a03 * a11;
    const float b05 = a02 * a13 - a03 * a12;
    const float b06 = a20 * a31 - a21 * a30;
    const float b07 = a20 * a32 - a22 * a30;
    const float b08 = a20 * a33 - a23 * a30;
    const float b09 = a21 * a32 - a22 * a31;
    const float b10 = a21 * a33 - a23 * a31;
    const float b11 = a22 * a33 - a23 * a32;

    const float det = b00 * b11 - b01 * b10 + b02 * b09 + b03 * b08 - b04 * b07 + b05 * b06;
    if (std::fabs(det) < 1e-30f)
        return false;
    const float inv = 1.0f / det;
    out[0] = (a11 * b11 - a12 * b10 + a13 * b09) * inv;
    out[1] = (a02 * b10 - a01 * b11 - a03 * b09) * inv;
    out[2] = (a31 * b05 - a32 * b04 + a33 * b03) * inv;
    out[3] = (a22 * b04 - a21 * b05 - a23 * b03) * inv;
    out[4] = (a12 * b08 - a10 * b11 - a13 * b07) * inv;
    out[5] = (a00 * b11 - a02 * b08 + a03 * b07) * inv;
    out[6] = (a32 * b02 - a30 * b05 - a33 * b01) * inv;
    out[7] = (a20 * b05 - a22 * b02 + a23 * b01) * inv;
    out[8] = (a10 * b10 - a11 * b08 + a13 * b06) * inv;
    out[9] = (a01 * b08 - a00 * b10 - a03 * b06) * inv;
    out[10] = (a30 * b04 - a31 * b02 + a33 * b00) * inv;
    out[11] = (a21 * b02 - a20 * b04 - a23 * b00) * inv;
    out[12] = (a11 * b07 - a10 * b09 - a12 * b06) * inv;
    out[13] = (a00 * b09 - a01 * b07 + a02 * b06) * inv;
    out[14] = (a31 * b01 - a30 * b03 - a32 * b00) * inv;
    out[15] = (a20 * b03 - a21 * b01 + a22 * b00) * inv;
    return true;
}

void build_sun_basis(const float sun_dir[3], float out_t[3], float out_b[3]) noexcept {
    const float up[3] = {std::fabs(sun_dir[2]) < 0.95f ? 0.0f : 1.0f, 0.0f,
                         std::fabs(sun_dir[2]) < 0.95f ? 1.0f : 0.0f};
    out_t[0] = up[1] * sun_dir[2] - up[2] * sun_dir[1];
    out_t[1] = up[2] * sun_dir[0] - up[0] * sun_dir[2];
    out_t[2] = up[0] * sun_dir[1] - up[1] * sun_dir[0];
    const float tl =
        std::sqrt(out_t[0] * out_t[0] + out_t[1] * out_t[1] + out_t[2] * out_t[2]);
    if (tl > 1e-5f) {
        out_t[0] /= tl;
        out_t[1] /= tl;
        out_t[2] /= tl;
    } else {
        out_t[0] = 1.0f;
        out_t[1] = 0.0f;
        out_t[2] = 0.0f;
    }
    out_b[0] = sun_dir[1] * out_t[2] - sun_dir[2] * out_t[1];
    out_b[1] = sun_dir[2] * out_t[0] - sun_dir[0] * out_t[2];
    out_b[2] = sun_dir[0] * out_t[1] - sun_dir[1] * out_t[0];
}

struct PendingGeometry {
    std::vector<float> positions;
    std::vector<std::uint32_t> indices;
    std::uint64_t generation = 0;
};

struct GpuState {
    ID3D11Device* device = nullptr;
    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11PixelShader> ps_copy_depth;
    ComPtr<ID3D11PixelShader> ps_raymarch;
    ComPtr<ID3D11PixelShader> ps_bilateral;
    ComPtr<ID3D11PixelShader> ps_modulate;
    ComPtr<ID3D11ComputeShader> view_cs;
    ComPtr<ID3D11Buffer> cb;
    ComPtr<ID3D11Buffer> view_cb;
    ComPtr<ID3D11Buffer> view_candidates;
    ComPtr<ID3D11ShaderResourceView> view_candidates_srv;
    ComPtr<ID3D11Buffer> view_buf;
    ComPtr<ID3D11UnorderedAccessView> view_uav;
    ComPtr<ID3D11ShaderResourceView> view_srv;
    ComPtr<ID3D11SamplerState> point_clamp;
    ComPtr<ID3D11SamplerState> linear_clamp;
    ComPtr<ID3D11RasterizerState> rast;
    ComPtr<ID3D11DepthStencilState> dss_off;

    ComPtr<ID3D11Texture2D> depth_copy;
    ComPtr<ID3D11ShaderResourceView> depth_srv;
    std::uint32_t depth_w = 0;
    std::uint32_t depth_h = 0;
    DXGI_FORMAT depth_fmt = DXGI_FORMAT_UNKNOWN;

    ComPtr<ID3D11Texture2D> vis_raw;
    ComPtr<ID3D11RenderTargetView> vis_raw_rtv;
    ComPtr<ID3D11ShaderResourceView> vis_raw_srv;
    ComPtr<ID3D11Texture2D> vis_filt;
    ComPtr<ID3D11RenderTargetView> vis_filt_rtv;
    ComPtr<ID3D11ShaderResourceView> vis_filt_srv;
    std::uint32_t vis_w = 0;
    std::uint32_t vis_h = 0;

    ComPtr<ID3D11Texture2D> scene_copy;
    ComPtr<ID3D11ShaderResourceView> scene_copy_srv;
    std::uint32_t scene_w = 0;
    std::uint32_t scene_h = 0;
    DXGI_FORMAT scene_fmt = DXGI_FORMAT_UNKNOWN;

    detail::Dxr11Bridge dxr;
    std::uint64_t uploaded_geom_gen = 0;
    std::uint32_t idle_frames = 0;
};

std::mutex gStateMutex;
dxr_sun_wire::Config gConfig{};
std::atomic<bool> gEnabled{false};
std::atomic<bool> gNeedsHeroMatte{false};
PendingGeometry gPendingGeom{};
BackendStatus gStatus{};

std::mutex gGpuMutex;
GpuState gGpu{};

void release_gpu_locked() noexcept {
    gGpu.dxr.release_gpu();
    gGpu.uploaded_geom_gen = 0;
    gGpu.vs.Reset();
    gGpu.ps_copy_depth.Reset();
    gGpu.ps_raymarch.Reset();
    gGpu.ps_bilateral.Reset();
    gGpu.ps_modulate.Reset();
    gGpu.view_cs.Reset();
    gGpu.cb.Reset();
    gGpu.view_cb.Reset();
    gGpu.view_candidates.Reset();
    gGpu.view_candidates_srv.Reset();
    gGpu.view_buf.Reset();
    gGpu.view_uav.Reset();
    gGpu.view_srv.Reset();
    gGpu.point_clamp.Reset();
    gGpu.linear_clamp.Reset();
    gGpu.rast.Reset();
    gGpu.dss_off.Reset();
    gGpu.depth_copy.Reset();
    gGpu.depth_srv.Reset();
    gGpu.depth_w = gGpu.depth_h = 0;
    gGpu.depth_fmt = DXGI_FORMAT_UNKNOWN;
    gGpu.vis_raw.Reset();
    gGpu.vis_raw_rtv.Reset();
    gGpu.vis_raw_srv.Reset();
    gGpu.vis_filt.Reset();
    gGpu.vis_filt_rtv.Reset();
    gGpu.vis_filt_srv.Reset();
    gGpu.vis_w = gGpu.vis_h = 0;
    gGpu.scene_copy.Reset();
    gGpu.scene_copy_srv.Reset();
    gGpu.scene_w = gGpu.scene_h = 0;
    gGpu.scene_fmt = DXGI_FORMAT_UNKNOWN;
    gGpu.device = nullptr;
    gGpu.idle_frames = 0;
}

bool ensure_shaders_locked(ID3D11Device* device) noexcept {
    if (gGpu.device == device && gGpu.vs && gGpu.ps_copy_depth && gGpu.ps_raymarch &&
        gGpu.ps_bilateral && gGpu.ps_modulate && gGpu.cb && gGpu.point_clamp &&
        gGpu.linear_clamp && gGpu.rast && gGpu.dss_off)
        return true;
    release_gpu_locked();
    gGpu.device = device;

    const std::size_t len = std::strlen(kSunDx11Hlsl);
    ComPtr<ID3DBlob> b_vs, b_cd, b_rm, b_bf, b_md, err;
    if (FAILED(D3DCompile(kSunDx11Hlsl, len, "dolly_dxr_sun_dx11.hlsl", nullptr, nullptr, "VSMain",
                          "vs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &b_vs, &err)) ||
        FAILED(D3DCompile(kSunDx11Hlsl, len, "dolly_dxr_sun_dx11.hlsl", nullptr, nullptr,
                          "CopyDepthPS", "ps_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &b_cd, &err)) ||
        FAILED(D3DCompile(kSunDx11Hlsl, len, "dolly_dxr_sun_dx11.hlsl", nullptr, nullptr,
                          "DepthSunRaymarchPS", "ps_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &b_rm,
                          &err)) ||
        FAILED(D3DCompile(kSunDx11Hlsl, len, "dolly_dxr_sun_dx11.hlsl", nullptr, nullptr,
                          "BilateralVisPS", "ps_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &b_bf,
                          &err)) ||
        FAILED(D3DCompile(kSunDx11Hlsl, len, "dolly_dxr_sun_dx11.hlsl", nullptr, nullptr,
                          "ModulateSunPS", "ps_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &b_md,
                          &err))) {
        release_gpu_locked();
        return false;
    }

    if (FAILED(device->CreateVertexShader(b_vs->GetBufferPointer(), b_vs->GetBufferSize(), nullptr,
                                          &gGpu.vs)) ||
        FAILED(device->CreatePixelShader(b_cd->GetBufferPointer(), b_cd->GetBufferSize(), nullptr,
                                         &gGpu.ps_copy_depth)) ||
        FAILED(device->CreatePixelShader(b_rm->GetBufferPointer(), b_rm->GetBufferSize(), nullptr,
                                         &gGpu.ps_raymarch)) ||
        FAILED(device->CreatePixelShader(b_bf->GetBufferPointer(), b_bf->GetBufferSize(), nullptr,
                                         &gGpu.ps_bilateral)) ||
        FAILED(device->CreatePixelShader(b_md->GetBufferPointer(), b_md->GetBufferSize(), nullptr,
                                         &gGpu.ps_modulate))) {
        release_gpu_locked();
        return false;
    }

    D3D11_BUFFER_DESC cbd{};
    cbd.ByteWidth = sizeof(SunPassConstants);
    cbd.Usage = D3D11_USAGE_DYNAMIC;
    cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(device->CreateBuffer(&cbd, nullptr, &gGpu.cb))) {
        release_gpu_locked();
        return false;
    }

    D3D11_SAMPLER_DESC sd{};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
    sd.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    if (FAILED(device->CreateSamplerState(&sd, &gGpu.point_clamp))) {
        release_gpu_locked();
        return false;
    }
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    if (FAILED(device->CreateSamplerState(&sd, &gGpu.linear_clamp))) {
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

bool ensure_vis_targets_locked(ID3D11Device* device, std::uint32_t w, std::uint32_t h) noexcept {
    if (gGpu.vis_raw && gGpu.vis_filt && gGpu.vis_w == w && gGpu.vis_h == h)
        return true;
    gGpu.vis_raw.Reset();
    gGpu.vis_raw_rtv.Reset();
    gGpu.vis_raw_srv.Reset();
    gGpu.vis_filt.Reset();
    gGpu.vis_filt_rtv.Reset();
    gGpu.vis_filt_srv.Reset();
    D3D11_TEXTURE2D_DESC td{};
    td.Width = w;
    td.Height = h;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(device->CreateTexture2D(&td, nullptr, &gGpu.vis_raw)) ||
        FAILED(device->CreateRenderTargetView(gGpu.vis_raw.Get(), nullptr, &gGpu.vis_raw_rtv)) ||
        FAILED(device->CreateShaderResourceView(gGpu.vis_raw.Get(), nullptr, &gGpu.vis_raw_srv)) ||
        FAILED(device->CreateTexture2D(&td, nullptr, &gGpu.vis_filt)) ||
        FAILED(device->CreateRenderTargetView(gGpu.vis_filt.Get(), nullptr, &gGpu.vis_filt_rtv)) ||
        FAILED(device->CreateShaderResourceView(gGpu.vis_filt.Get(), nullptr, &gGpu.vis_filt_srv)))
        return false;
    gGpu.vis_w = w;
    gGpu.vis_h = h;
    return true;
}

DXGI_FORMAT concrete_scene_format(DXGI_FORMAT tex_fmt, DXGI_FORMAT rtv_fmt) noexcept {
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

ID3D11ShaderResourceView* copy_scene_target_locked(ID3D11Device* device, ID3D11DeviceContext* ctx,
                                                   ID3D11RenderTargetView* target,
                                                   std::uint32_t& out_w,
                                                   std::uint32_t& out_h) noexcept {
    ComPtr<ID3D11Resource> res;
    target->GetResource(&res);
    ComPtr<ID3D11Texture2D> tex;
    if (!res || FAILED(res.As(&tex)) || !tex)
        return nullptr;
    D3D11_TEXTURE2D_DESC td{};
    tex->GetDesc(&td);
    if (td.SampleDesc.Count != 1u || td.Width == 0 || td.Height == 0)
        return nullptr;
    D3D11_RENDER_TARGET_VIEW_DESC rtvd{};
    target->GetDesc(&rtvd);
    const DXGI_FORMAT srv_fmt = concrete_scene_format(td.Format, rtvd.Format);
    if (srv_fmt == DXGI_FORMAT_UNKNOWN)
        return nullptr;

    if (!gGpu.scene_copy || !gGpu.scene_copy_srv || gGpu.scene_w != td.Width ||
        gGpu.scene_h != td.Height || gGpu.scene_fmt != srv_fmt) {
        gGpu.scene_copy.Reset();
        gGpu.scene_copy_srv.Reset();
        D3D11_TEXTURE2D_DESC cd{};
        cd.Width = td.Width;
        cd.Height = td.Height;
        cd.MipLevels = 1;
        cd.ArraySize = 1;
        cd.Format = srv_fmt;
        cd.SampleDesc.Count = 1;
        cd.SampleDesc.Quality = 0;
        cd.Usage = D3D11_USAGE_DEFAULT;
        cd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(device->CreateTexture2D(&cd, nullptr, &gGpu.scene_copy)))
            return nullptr;
        D3D11_SHADER_RESOURCE_VIEW_DESC sd{};
        sd.Format = srv_fmt;
        sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        sd.Texture2D.MipLevels = 1;
        if (FAILED(device->CreateShaderResourceView(gGpu.scene_copy.Get(), &sd,
                                                    &gGpu.scene_copy_srv))) {
            gGpu.scene_copy.Reset();
            return nullptr;
        }
        gGpu.scene_w = td.Width;
        gGpu.scene_h = td.Height;
        gGpu.scene_fmt = srv_fmt;
    }
    ctx->CopySubresourceRegion(gGpu.scene_copy.Get(), 0, 0, 0, 0, tex.Get(), 0, nullptr);
    out_w = td.Width;
    out_h = td.Height;
    return gGpu.scene_copy_srv.Get();
}

bool ensure_view_builder_locked(ID3D11Device* device) noexcept {
    if (gGpu.view_cs && gGpu.view_cb && gGpu.view_candidates && gGpu.view_candidates_srv &&
        gGpu.view_buf && gGpu.view_uav && gGpu.view_srv)
        return true;
    ComPtr<ID3DBlob> cs_blob, err;
    if (FAILED(D3DCompile(kSunViewCsHlsl, std::strlen(kSunViewCsHlsl), "dolly_dxr_sun_view.hlsl",
                          nullptr, nullptr, "BuildViewCS", "cs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3,
                          0, &cs_blob, &err)))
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
    vd.ByteWidth = sizeof(SunViewData);
    vd.Usage = D3D11_USAGE_DEFAULT;
    vd.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
    vd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
    vd.StructureByteStride = sizeof(SunViewData);
    SunViewData zero{};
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
            std::min<std::uint32_t>(kCalibStride, bufs[i].bytes ? std::min(bufs[i].bytes, avail) : avail);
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
    const ViewBuildConstants c{used, vp_w, vp_h, kCalibStride, calib_vp.vp_x,
                               calib_vp.vp_y, 0u, 0u};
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
        if (FAILED(device->CreateTexture2D(&ctd, nullptr, &gGpu.depth_copy)))
            return nullptr;
        D3D11_SHADER_RESOURCE_VIEW_DESC sd{};
        sd.Format = srv_fmt;
        sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        sd.Texture2D.MipLevels = 1;
        if (FAILED(device->CreateShaderResourceView(gGpu.depth_copy.Get(), &sd, &gGpu.depth_srv))) {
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

void sync_pending_geometry_locked() noexcept {
    std::uint64_t pending_gen = 0;
    std::vector<float> pos;
    std::vector<std::uint32_t> idx;
    {
        std::lock_guard<std::mutex> lock(gStateMutex);
        pending_gen = gPendingGeom.generation;
        if (pending_gen == gGpu.uploaded_geom_gen)
            return;
        pos = gPendingGeom.positions;
        idx = gPendingGeom.indices;
    }
    if (pos.empty() || idx.empty()) {
        gGpu.dxr.clear_geometry();
    } else {
        gGpu.dxr.upload_geometry(pos.data(), static_cast<std::uint32_t>(pos.size() / 3u),
                                 idx.data(), static_cast<std::uint32_t>(idx.size()));
    }
    gGpu.uploaded_geom_gen = pending_gen;
}

bool render_impl_locked(ID3D11Device* device, ID3D11DeviceContext* ctx,
                        ID3D11RenderTargetView* target, ID3D11ShaderResourceView* depth_srv,
                        ID3D11ShaderResourceView* gpu_view_srv, std::uint32_t width,
                        std::uint32_t height, const float inv_view_proj[16], const float cam_pos[3],
                        bool reverse_z, const dxr_sun_wire::Config& cfg,
                        std::uint32_t frame_index, const float* view_proj_in,
                        ID3D11ShaderResourceView* hero_matte_srv, std::uint32_t matte_w,
                        std::uint32_t matte_h) noexcept {
    gGpu.idle_frames = 0;
    if (!ensure_shaders_locked(device) || !ensure_vis_targets_locked(device, width, height))
        return false;

    std::uint32_t rt_w = width, rt_h = height;
    ID3D11ShaderResourceView* scene_srv = copy_scene_target_locked(device, ctx, target, rt_w, rt_h);
    if (!scene_srv)
        return false;

    float sun_dir[3]{};
    dxr_sun_wire::sun_direction_from_angles(cfg.azimuth_deg, cfg.elevation_deg, sun_dir);
    float sun_t[3]{}, sun_b[3]{};
    build_sun_basis(sun_dir, sun_t, sun_b);

    SunPassConstants cb{};
    if (inv_view_proj) {
        std::memcpy(cb.inv_view_proj, inv_view_proj, sizeof(cb.inv_view_proj));
        if (view_proj_in) {
            std::memcpy(cb.view_proj, view_proj_in, sizeof(cb.view_proj));
        } else {
            invert_4x4(inv_view_proj, cb.view_proj);
        }
    }
    if (cam_pos) {
        cb.camera_pos[0] = cam_pos[0];
        cb.camera_pos[1] = cam_pos[1];
        cb.camera_pos[2] = cam_pos[2];
    }
    cb.camera_pos[3] = gpu_view_srv ? 1.0f : 0.0f;
    cb.screen_info[0] = static_cast<float>(width);
    cb.screen_info[1] = static_cast<float>(height);
    cb.screen_info[2] = 1.0f / static_cast<float>(width);
    cb.screen_info[3] = 1.0f / static_cast<float>(height);
    cb.sun_dir[0] = sun_dir[0];
    cb.sun_dir[1] = sun_dir[1];
    cb.sun_dir[2] = sun_dir[2];
    cb.sun_dir[3] = reverse_z ? 1.0f : 0.0f;
    cb.sun_tangent[0] = sun_t[0];
    cb.sun_tangent[1] = sun_t[1];
    cb.sun_tangent[2] = sun_t[2];
    cb.sun_tangent[3] = std::sin(cfg.softness_deg * 0.5f * kDegToRad);
    cb.sun_bitangent[0] = sun_b[0];
    cb.sun_bitangent[1] = sun_b[1];
    cb.sun_bitangent[2] = sun_b[2];
    cb.sun_bitangent[3] = cfg.bias;
    cb.sun_color[0] = cfg.sun_color_rgb[0];
    cb.sun_color[1] = cfg.sun_color_rgb[1];
    cb.sun_color[2] = cfg.sun_color_rgb[2];
    cb.sun_color[3] = cfg.sun_intensity;
    cb.shadow_tint[0] = cfg.shadow_tint_rgb[0];
    cb.shadow_tint[1] = cfg.shadow_tint_rgb[1];
    cb.shadow_tint[2] = cfg.shadow_tint_rgb[2];
    cb.shadow_tint[3] = cfg.shadow_darkness;
    cb.params0[0] = cfg.bounce_lift;
    cb.params0[1] = cfg.ray_distance;
    cb.params0[2] = cfg.contact_thickness;
    cb.params0[3] = static_cast<float>(cfg.flags);
    cb.params1[0] = static_cast<float>(frame_index & 63u);
    cb.params1[1] = cfg.soft_penumbra() ? 1.0f : 0.0f;
    cb.params1[2] = 0.0f;
    cb.rt_info[0] = static_cast<float>(rt_w);
    cb.rt_info[1] = static_cast<float>(rt_h);
    cb.rt_info[2] = 1.0f / static_cast<float>(rt_w);
    cb.rt_info[3] = 1.0f / static_cast<float>(rt_h);
    const bool use_matte = (hero_matte_srv != nullptr) && matte_w > 0 && matte_h > 0;
    cb.matte_info[0] = use_matte ? static_cast<float>(matte_w) : 1.0f;
    cb.matte_info[1] = use_matte ? static_cast<float>(matte_h) : 1.0f;
    cb.matte_info[2] = use_matte ? 1.0f : 0.0f;
    cb.matte_info[3] = 0.0f;

    auto upload_cb = [&]() noexcept {
        D3D11_MAPPED_SUBRESOURCE mapped{};
        const HRESULT hr = ctx->Map(gGpu.cb.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped);
        if (FAILED(hr)) {
            dx11::device_sentinel().check_result(hr, device, "dxr_sun_cb");
            return false;
        }
        std::memcpy(mapped.pData, &cb, sizeof(cb));
        ctx->Unmap(gGpu.cb.Get(), 0);
        return true;
    };

    D3D11_VIEWPORT vp_vis{};
    vp_vis.Width = static_cast<float>(width);
    vp_vis.Height = static_cast<float>(height);
    vp_vis.MinDepth = 0.0f;
    vp_vis.MaxDepth = 1.0f;

    ctx->RSSetState(gGpu.rast.Get());
    ctx->OMSetDepthStencilState(gGpu.dss_off.Get(), 0);
    ctx->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFFu);
    ctx->IASetInputLayout(nullptr);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->VSSetShader(gGpu.vs.Get(), nullptr, 0);
    ID3D11Buffer* cbs[1] = {gGpu.cb.Get()};
    ID3D11SamplerState* samps[2] = {gGpu.point_clamp.Get(), gGpu.linear_clamp.Get()};
    ctx->PSSetConstantBuffers(0, 1, cbs);
    ctx->PSSetSamplers(0, 2, samps);

    // Attempt DXR 1.1 hardware inline raytracing when preferred, supported, and BLAS ready.
    bool used_dxr = false;
    double pass_ms = 0.0;
    ID3D11ShaderResourceView* raw_vis_srv = gGpu.vis_raw_srv.Get();

    if (cfg.prefer_dxr11() && gGpu.dxr.ensure_ready(device, width, height)) {
        sync_pending_geometry_locked();
        if (inv_view_proj && gGpu.dxr.has_geometry()) {
            if (!upload_cb())
                return false;
            // Convert/copy depth SRV into the DX11/DX12 shared R32_FLOAT texture.
            ID3D11RenderTargetView* sh_rtv = gGpu.dxr.shared_depth_rtv_d11();
            ctx->RSSetViewports(1, &vp_vis);
            ctx->OMSetRenderTargets(1, &sh_rtv, nullptr);
            ctx->PSSetShader(gGpu.ps_copy_depth.Get(), nullptr, 0);
            ID3D11ShaderResourceView* cd_srvs[5] = {depth_srv, nullptr, nullptr, nullptr, nullptr};
            ctx->PSSetShaderResources(0, 5, cd_srvs);
            ctx->Draw(3, 0);
            ID3D11RenderTargetView* null_rtv[1] = {nullptr};
            ctx->OMSetRenderTargets(1, null_rtv, nullptr);

            if (gGpu.dxr.dispatch_rays(ctx, inv_view_proj, cfg, reverse_z, frame_index)) {
                used_dxr = true;
                raw_vis_srv = gGpu.dxr.shared_vis_srv_d11();
                pass_ms = gGpu.dxr.last_dxr_ms();
            }
        }
    }

    const auto t0 = std::chrono::steady_clock::now();
    cb.params1[2] = used_dxr ? 1.0f : 0.0f;
    if (!upload_cb())
        return false;

    // Pass 1 (Fallback): World-Space Depth Sun Raymarch when DXR 1.1 is inactive.
    if (!used_dxr) {
        ID3D11RenderTargetView* rtv = gGpu.vis_raw_rtv.Get();
        ctx->RSSetViewports(1, &vp_vis);
        ctx->OMSetRenderTargets(1, &rtv, nullptr);
        ctx->PSSetShader(gGpu.ps_raymarch.Get(), nullptr, 0);
        ID3D11ShaderResourceView* srvs[4] = {depth_srv, nullptr, nullptr, gpu_view_srv};
        ctx->PSSetShaderResources(0, 4, srvs);
        ctx->Draw(3, 0);
        raw_vis_srv = gGpu.vis_raw_srv.Get();
    }

    // Pass 2: Edge-preserving bilateral filter (skipped in pure DXR debug-mask mode so
    // raw hardware RayQuery shadow mask pixels can be verified with exact accuracy).
    ID3D11ShaderResourceView* final_vis_srv = raw_vis_srv;
    if (!(used_dxr && cfg.debug_mask())) {
        ID3D11RenderTargetView* rtv_f = gGpu.vis_filt_rtv.Get();
        ctx->RSSetViewports(1, &vp_vis);
        ctx->OMSetRenderTargets(1, &rtv_f, nullptr);
        ctx->PSSetShader(gGpu.ps_bilateral.Get(), nullptr, 0);
        ID3D11ShaderResourceView* b_srvs[4] = {depth_srv, raw_vis_srv, nullptr, nullptr};
        ctx->PSSetShaderResources(0, 4, b_srvs);
        ctx->Draw(3, 0);
        final_vis_srv = gGpu.vis_filt_srv.Get();
    }

    // Pass 3: Differential Sun Modulation onto `target` backbuffer.
    D3D11_VIEWPORT vp_rt{};
    vp_rt.Width = static_cast<float>(rt_w);
    vp_rt.Height = static_cast<float>(rt_h);
    vp_rt.MinDepth = 0.0f;
    vp_rt.MaxDepth = 1.0f;
    ctx->RSSetViewports(1, &vp_rt);
    ctx->OMSetRenderTargets(1, &target, nullptr);
    ctx->PSSetShader(gGpu.ps_modulate.Get(), nullptr, 0);
    ID3D11ShaderResourceView* m_srvs[5] = {depth_srv, final_vis_srv, scene_srv, gpu_view_srv,
                                           use_matte ? hero_matte_srv : nullptr};
    ctx->PSSetShaderResources(0, 5, m_srvs);
    ctx->Draw(3, 0);

    ID3D11ShaderResourceView* nulls[5] = {nullptr, nullptr, nullptr, nullptr, nullptr};
    ctx->PSSetShaderResources(0, 5, nulls);

    if (!used_dxr) {
        const auto t1 = std::chrono::steady_clock::now();
        pass_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    }

    {
        std::lock_guard<std::mutex> lock(gStateMutex);
        gStatus.backend = used_dxr ? BackendKind::Dxr11 : BackendKind::DepthRaymarch;
        gStatus.last_ms = pass_ms;
        gStatus.dxr_supported = gGpu.dxr.dxr_supported();
        gStatus.wine_detected = gGpu.dxr.wine_detected();
        gStatus.has_geometry = gGpu.dxr.has_geometry();
        gStatus.triangle_count = gGpu.dxr.triangle_count();
        std::snprintf(gStatus.adapter_name, sizeof(gStatus.adapter_name), "%s",
                      gGpu.dxr.adapter_name());
        std::snprintf(gStatus.last_error, sizeof(gStatus.last_error), "%s",
                      gGpu.dxr.last_error());
    }
    return true;
}

}  // namespace

void update_config(const dxr_sun_wire::Config& config) noexcept {
    std::lock_guard<std::mutex> lock(gStateMutex);
    gConfig = config;
    gEnabled.store(config.enabled(), std::memory_order_release);
    gNeedsHeroMatte.store(config.enabled() && !config.affect_heroes(), std::memory_order_release);
    if (!config.enabled())
        gStatus.backend = BackendKind::Off;
}

void clear() noexcept {
    std::lock_guard<std::mutex> lock(gStateMutex);
    gConfig = dxr_sun_wire::Config{};
    gEnabled.store(false, std::memory_order_release);
    gNeedsHeroMatte.store(false, std::memory_order_release);
    gStatus.backend = BackendKind::Off;
}

bool wants_render() noexcept {
    return gEnabled.load(std::memory_order_acquire);
}

bool wants_hero_matte() noexcept {
    return gNeedsHeroMatte.load(std::memory_order_acquire);
}

BackendStatus backend_status() noexcept {
    std::lock_guard<std::mutex> lock(gStateMutex);
    return gStatus;
}

bool submit_proxy_geometry(const float* positions_xyz, std::uint32_t vertex_count,
                           const std::uint32_t* indices, std::uint32_t index_count) noexcept {
    if (!positions_xyz || !indices || vertex_count < 3 || index_count < 3 ||
        (index_count % 3u) != 0)
        return false;
    try {
        std::lock_guard<std::mutex> lock(gStateMutex);
        gPendingGeom.positions.assign(positions_xyz,
                                      positions_xyz + static_cast<std::size_t>(vertex_count) * 3u);
        gPendingGeom.indices.assign(indices, indices + index_count);
        ++gPendingGeom.generation;
        return true;
    } catch (...) {
        return false;
    }
}

void clear_proxy_geometry() noexcept {
    std::lock_guard<std::mutex> lock(gStateMutex);
    gPendingGeom.positions.clear();
    gPendingGeom.indices.clear();
    ++gPendingGeom.generation;
}

bool render_explicit(ID3D11Device* device, ID3D11DeviceContext* ctx,
                     ID3D11RenderTargetView* target, ID3D11ShaderResourceView* depth_srv,
                     std::uint32_t width, std::uint32_t height,
                     const float inv_view_proj[16], const float cam_pos[3], bool reverse_z,
                     const dxr_sun_wire::Config& config, std::uint32_t frame_index,
                     const float* view_proj, ID3D11ShaderResourceView* hero_matte_srv,
                     std::uint32_t matte_w, std::uint32_t matte_h) noexcept {
    if (!device || !ctx || !target || !depth_srv || width == 0 || height == 0 ||
        !inv_view_proj || !cam_pos)
        return false;
    if (!config.enabled())
        return true;
    if (!dx11::device_sentinel().check_alive(device, "dxr_sun_dx11"))
        return false;

    std::lock_guard<std::mutex> lock(gGpuMutex);
    return render_impl_locked(device, ctx, target, depth_srv, nullptr, width, height,
                              inv_view_proj, cam_pos, reverse_z, config, frame_index, view_proj,
                              hero_matte_srv, matte_w, matte_h);
}

bool render(ID3D11Device* device, ID3D11DeviceContext* ctx,
            ID3D11RenderTargetView* target, const depth::SceneFrame* frame,
            std::uint32_t frame_index, const float* explicit_inv_view_proj,
            const float* explicit_cam_pos, ID3D11ShaderResourceView* hero_matte_srv,
            std::uint32_t matte_w, std::uint32_t matte_h) noexcept {
    dxr_sun_wire::Config local{};
    {
        std::lock_guard<std::mutex> lock(gStateMutex);
        local = gConfig;
    }
    if (!local.enabled()) {
        std::lock_guard<std::mutex> lock(gGpuMutex);
        if (gGpu.device && ++gGpu.idle_frames >= kIdleReclaimFrames)
            release_gpu_locked();
        return false;
    }
    if (!device || !ctx || !target || !frame)
        return false;
    if (!dx11::device_sentinel().check_alive(device, "dxr_sun_dx11"))
        return false;
    ID3D11Texture2D* depth_tex = frame->texture();
    if (!depth_tex)
        return false;

    std::lock_guard<std::mutex> lock(gGpuMutex);
    if (!ensure_shaders_locked(device))
        return false;
    ID3D11ShaderResourceView* depth_srv = copy_depth_srv_locked(device, ctx, depth_tex);
    if (!depth_srv)
        return false;
    ID3D11ShaderResourceView* gpu_view_srv =
        explicit_inv_view_proj
            ? nullptr
            : build_gpu_view_locked(device, ctx, *frame, gGpu.depth_w, gGpu.depth_h);
    if (!explicit_inv_view_proj && !gpu_view_srv)
        return false;
    return render_impl_locked(device, ctx, target, depth_srv, gpu_view_srv, gGpu.depth_w,
                              gGpu.depth_h, explicit_inv_view_proj, explicit_cam_pos, true, local,
                              frame_index, nullptr, hero_matte_srv, matte_w, matte_h);
}

void release_gpu() noexcept {
    std::lock_guard<std::mutex> lock(gGpuMutex);
    release_gpu_locked();
}

}  // namespace dolly::dxr_sun_dx11
